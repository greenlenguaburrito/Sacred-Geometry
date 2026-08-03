// A2 — CPU Architect Client.
//
// Real evolutionary generator (sdf_genome.h): starts from a random SDF
// tree, mutates it once per generation, and uploads each variant as its
// own job folder sliced into the tile grid. Matches §2 A2's "async
// uploader: streams packaged folders to the server API without blocking
// further local generation" — generation and upload run on separate
// threads connected by a small queue, so a slow/stuck POST never stalls
// the next mutation.
//
// Self-validation: before a generated shader is queued for upload, it's
// wrapped in the same compute-shader harness gpu-client uses
// (shared/shader_harness.h) and compiled to SPIR-V via glslangValidator
// (shared/spirv_compile.h) — this doesn't need Vulkan itself, just the
// compiler, so cpu-client can catch a codegen bug locally instead of
// uploading a shader that only fails later at render time. A generation
// that fails this check is logged and skipped, not uploaded.
//
// Auth: pass --wallet-key <path> (a chain/wallet-cli-generated keyfile) to
// sign real requests via wallet_signer.h -- shells out to wallet-cli
// rather than hand-rolling ed25519 in C++ (see server/src/auth.rs's
// RENDER_POOL_AUTH_DEV_MODE doc comment for why that's the real gap this
// closes, not the wallet format itself). Without --wallet-key, uploads
// carry empty public_key_hex/signature and only work against a server run
// with RENDER_POOL_AUTH_DEV_MODE=1 -- the same as before this existed.

// wallet_id.h pulls in <windows.h>, which #defines min/max macros that
// collide with std::min below unless this is set first.
#define NOMINMAX

#include "sdf_genome.h"
#include "shader_harness.h"
#include "spirv_compile.h"
#include "json_min.h"
#include "http_client.h"
#include "wallet_id.h"
#include "wallet_signer.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <optional>
#include <queue>
#include <random>
#include <sstream>
#include <string>
#include <thread>

namespace {

std::wstring to_wstring_ascii(const std::string& s) {
    return std::wstring(s.begin(), s.end());
}

// Slices an arbitrary resolution into tileSize x tileSize tiles, ceiling-
// dividing so a resolution that doesn't divide evenly still gets full
// coverage (the last row/column of tiles is just clipped to the real
// width/height instead of overshooting it).
std::string build_tiles_json(int width, int height, int tileSize) {
    std::ostringstream j;
    j << "[";
    bool first = true;
    for (int y1 = 0; y1 < height; y1 += tileSize) {
        int y2 = std::min(y1 + tileSize, height);
        for (int x1 = 0; x1 < width; x1 += tileSize) {
            int x2 = std::min(x1 + tileSize, width);
            if (!first) j << ",";
            first = false;
            j << "{\"x1\":" << x1 << ",\"y1\":" << y1 << ",\"x2\":" << x2 << ",\"y2\":" << y2 << "}";
        }
    }
    j << "]";
    return j.str();
}

// shader_complexity_estimate is meant to track real per-pixel raymarch
// cost — each generated SDF node is one more distance-function evaluation
// per ray step, so node count is a direct (if rough) proxy, rather than
// the flat 1.0 this used to send regardless of tree size. Clamped
// defensively against the server's own cap
// (config.rs::max_shader_complexity_estimate) so a pathological mutation
// gets its estimate capped rather than rejected outright.
double complexity_estimate_for(int nodeCount) {
    return std::min(static_cast<double>(nodeCount), 100.0);
}

std::string build_manifest_json(const std::string& wallet_address, const std::string& public_key_hex,
                                 const std::string& signature, const std::string& glslSource, int width, int height,
                                 int tileSize, double complexityEstimate) {
    std::ostringstream j;
    j << "{"
      << "\"wallet_address\":\"" << wallet_address << "\","
      << "\"public_key_hex\":\"" << public_key_hex << "\","
      << "\"signature\":\"" << signature << "\","
      << "\"client_version\":\"0.1.0\","
      << "\"resolution_width\":" << width << ","
      << "\"resolution_height\":" << height << ","
      << "\"tiles\":" << build_tiles_json(width, height, tileSize) << ","
      << "\"shader_complexity_estimate\":" << complexityEstimate << ","
      << "\"glsl_source\":\"" << json_min::escape(glslSource) << "\""
      << "}";
    return j.str();
}

// Thread-safe handoff between the generator and the uploader, per §2 A2's
// "CPU should never idle waiting on upload ACKs."
class UploadQueue {
public:
    void push(std::string manifestJson) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            queue_.push(std::move(manifestJson));
        }
        cv_.notify_one();
    }

    void close() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            closed_ = true;
        }
        cv_.notify_one();
    }

    // Blocks until an item is available or the queue is closed and empty.
    std::optional<std::string> pop() {
        std::unique_lock<std::mutex> lock(mutex_);
        cv_.wait(lock, [this] { return !queue_.empty() || closed_; });
        if (queue_.empty()) return std::nullopt;
        std::string item = std::move(queue_.front());
        queue_.pop();
        return item;
    }

private:
    std::mutex mutex_;
    std::condition_variable cv_;
    std::queue<std::string> queue_;
    bool closed_ = false;
};

void generator_thread_main(UploadQueue& queue, const std::string& wallet_address, int count, unsigned int seed,
                            int width, int height, int tileSize, const std::string& walletCliPath,
                            const std::string& walletKeyPath) {
    std::mt19937 rng(seed);
    std::unique_ptr<sdf_genome::Node> genome = sdf_genome::random_tree(rng, 2);

    for (int i = 0; i < count; i++) {
        if (i > 0) {
            sdf_genome::mutate(genome, rng);
        }

        std::string glsl = sdf_genome::build_shader_source(genome.get());

        SpirvCompileResult compileResult =
            compile_compute_shader_to_spirv(build_compute_shader_source(glsl));
        if (!compileResult.ok) {
            std::cerr << "cpu-client: generation " << i << " failed self-validation, skipping upload:\n"
                      << compileResult.error << "\n";
            continue;
        }

        // §3 upload.rs signs over the raw glsl_source bytes -- sign the
        // exact same string that's about to be JSON-escaped into the
        // manifest below, not the escaped form.
        std::string public_key_hex, signature;
        if (!walletKeyPath.empty()) {
            std::string error;
            auto signed_req = wallet_signer::sign(walletCliPath, walletKeyPath, glsl, error);
            if (!signed_req) {
                std::cerr << "cpu-client: generation " << i << " failed to sign, skipping upload: " << error << "\n";
                continue;
            }
            public_key_hex = signed_req->public_key_hex;
            signature = signed_req->signature;
        }

        int nodeCount = sdf_genome::count_nodes(genome.get());
        double complexity = complexity_estimate_for(nodeCount);
        std::cout << "cpu-client: generation " << i << " (" << nodeCount
                  << " nodes, complexity " << complexity << ") compiled clean, queueing for upload at "
                  << width << "x" << height << "\n";
        queue.push(build_manifest_json(wallet_address, public_key_hex, signature, glsl, width, height, tileSize,
                                        complexity));

        std::this_thread::sleep_for(std::chrono::milliseconds(300));
    }

    queue.close();
}

void uploader_thread_main(UploadQueue& queue, const std::wstring& host, int port) {
    while (auto manifest = queue.pop()) {
        HttpResponse resp = http_post_json(host, port, L"/upload", *manifest);
        if (resp.network_error) {
            std::cerr << "cpu-client: upload failed — could not reach server\n";
            continue;
        }
        std::cout << "cpu-client: upload -> " << resp.status_code << " " << resp.body << "\n";
    }
}

} // namespace

int main(int argc, char** argv) {
    std::wstring host = L"127.0.0.1";
    int port = 8080;
    std::string wallet_address = wallet_id::generate_default_wallet_address();
    int count = 5;
    unsigned int seed = std::random_device{}();
    // Defaults stay modest so a plain run doesn't accidentally queue a
    // 4096-tile max-resolution job on someone's dev machine. Pass
    // --width/--height 16384 to actually hit the server's real ceiling
    // (config.rs::max_resolution_dimension); --tile-size controls how
    // finely that gets sliced for distribution (payout no longer depends
    // on tile count — see payout::create_payout_ledger).
    int width = 1024;
    int height = 1024;
    int tileSize = 256;
    // Path to a chain/wallet-cli-generated keyfile ("wallet-cli generate
    // --out <path>"). Empty means unsigned requests, same as before this
    // existed (only works against RENDER_POOL_AUTH_DEV_MODE=1).
    std::string walletKeyPath;
    std::string walletCliPath = "wallet-cli.exe";

    for (int i = 1; i + 1 < argc; i += 2) {
        std::string flag = argv[i];
        std::string value = argv[i + 1];
        if (flag == "--host") host = to_wstring_ascii(value);
        else if (flag == "--port") port = std::atoi(value.c_str());
        else if (flag == "--wallet") wallet_address = value;
        else if (flag == "--count") count = std::atoi(value.c_str());
        else if (flag == "--seed") seed = static_cast<unsigned int>(std::strtoul(value.c_str(), nullptr, 10));
        else if (flag == "--width") width = std::atoi(value.c_str());
        else if (flag == "--height") height = std::atoi(value.c_str());
        else if (flag == "--tile-size") tileSize = std::atoi(value.c_str());
        else if (flag == "--wallet-key") walletKeyPath = value;
        else if (flag == "--wallet-cli") walletCliPath = value;
    }

    if (width <= 0 || height <= 0 || tileSize <= 0) {
        std::cerr << "cpu-client: --width/--height/--tile-size must all be positive\n";
        return 1;
    }

    if (!walletKeyPath.empty()) {
        std::string error;
        auto address = wallet_signer::get_address(walletCliPath, walletKeyPath, error);
        if (!address) {
            std::cerr << "cpu-client: could not resolve wallet address from --wallet-key: " << error << "\n";
            return 1;
        }
        wallet_address = *address;
    }

    std::cout << "cpu-client: generating " << count << " shader variants (seed " << seed << ") as wallet "
              << wallet_address << " at " << width << "x" << height << " (tile size " << tileSize << ")"
              << (walletKeyPath.empty() ? " [unsigned]" : " [signed]") << "...\n";

    UploadQueue queue;
    std::thread generator(generator_thread_main, std::ref(queue), wallet_address, count, seed, width, height,
                           tileSize, walletCliPath, walletKeyPath);
    std::thread uploader(uploader_thread_main, std::ref(queue), host, port);

    generator.join();
    uploader.join();

    std::cout << "cpu-client: done.\n";
    return 0;
}
