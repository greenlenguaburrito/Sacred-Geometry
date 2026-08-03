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
// Auth note: this client does not sign requests (no ed25519 in C++ here —
// see server/src/auth.rs's RENDER_POOL_AUTH_DEV_MODE doc comment for why).
// Run the server with RENDER_POOL_AUTH_DEV_MODE=1 for this client to work.

#include "fixed_test_shader.h"
#include "sdf_genome.h"
#include "shader_harness.h"
#include "spirv_compile.h"
#include "json_min.h"
#include "http_client.h"
#include "wallet_id.h"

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

std::string build_tiles_json() {
    using namespace fixed_test_shader;
    const int tile_w = kResolutionWidth / kTileGridCols;
    const int tile_h = kResolutionHeight / kTileGridRows;

    std::ostringstream j;
    j << "[";
    bool first = true;
    for (int row = 0; row < kTileGridRows; row++) {
        for (int col = 0; col < kTileGridCols; col++) {
            if (!first) j << ",";
            first = false;
            int x1 = col * tile_w;
            int y1 = row * tile_h;
            j << "{\"x1\":" << x1 << ",\"y1\":" << y1 << ",\"x2\":" << (x1 + tile_w) << ",\"y2\":" << (y1 + tile_h)
              << "}";
        }
    }
    j << "]";
    return j.str();
}

std::string build_manifest_json(const std::string& wallet_address, const std::string& glslSource) {
    using namespace fixed_test_shader;
    std::ostringstream j;
    j << "{"
      << "\"wallet_address\":\"" << wallet_address << "\","
      << "\"public_key_hex\":\"\","
      << "\"signature\":\"\","
      << "\"client_version\":\"0.1.0\","
      << "\"resolution_width\":" << kResolutionWidth << ","
      << "\"resolution_height\":" << kResolutionHeight << ","
      << "\"tiles\":" << build_tiles_json() << ","
      << "\"shader_complexity_estimate\":1.0,"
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

void generator_thread_main(UploadQueue& queue, const std::string& wallet_address, int count, unsigned int seed) {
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

        std::cout << "cpu-client: generation " << i << " (" << sdf_genome::count_nodes(genome.get())
                  << " nodes) compiled clean, queueing for upload\n";
        queue.push(build_manifest_json(wallet_address, glsl));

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

    for (int i = 1; i + 1 < argc; i += 2) {
        std::string flag = argv[i];
        std::string value = argv[i + 1];
        if (flag == "--host") host = to_wstring_ascii(value);
        else if (flag == "--port") port = std::atoi(value.c_str());
        else if (flag == "--wallet") wallet_address = value;
        else if (flag == "--count") count = std::atoi(value.c_str());
        else if (flag == "--seed") seed = static_cast<unsigned int>(std::strtoul(value.c_str(), nullptr, 10));
    }

    std::cout << "cpu-client: generating " << count << " shader variants (seed " << seed << ") as wallet "
              << wallet_address << "...\n";

    UploadQueue queue;
    std::thread generator(generator_thread_main, std::ref(queue), wallet_address, count, seed);
    std::thread uploader(uploader_thread_main, std::ref(queue), host, port);

    generator.join();
    uploader.join();

    std::cout << "cpu-client: done.\n";
    return 0;
}
