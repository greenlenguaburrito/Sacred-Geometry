// A4 — GPU Worker Client.
//
// Two execution engines, chosen with --engine (default: vulkan):
//
//   vulkan (default) — real headless GPU execution. The GLSL the server
//   hands back for a task is compiled to SPIR-V (glslangValidator) and run
//   as an actual Vulkan compute shader (vulkan_compute.h) — genuine GPU
//   execution of whatever shader was actually assigned, not a stand-in.
//   BUILD STATUS: written without a C++ compiler or the Vulkan SDK
//   available to check it against — see vulkan_compute.h's doc comment.
//
//   software — the original scaffold fallback: a hand-written C++
//   raymarcher that mirrors shared/fixed_test_shader.h's math directly, for
//   machines without a working Vulkan setup. It always renders that one
//   fixed shader regardless of what glsl_source the server actually sent —
//   fine for exercising the queue/consensus machinery, not a real renderer.
//
// Auth: pass --wallet-key <path> (a chain/wallet-cli-generated keyfile) to
// sign real requests -- see cpu-client/src/main.cpp's doc comment for why
// this shells out to wallet-cli rather than hand-rolling ed25519 in C++.
// Without --wallet-key, requests carry empty public_key_hex/signature and
// only work against RENDER_POOL_AUTH_DEV_MODE=1, same as before this
// existed.

#include "fixed_test_shader.h"
#include "json_min.h"
#include "base64_min.h"
#include "http_client.h"
#include "wallet_id.h"
#include "wallet_signer.h"
#include "vulkan_compute.h"

#include <windows.h>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {

std::wstring to_wstring_ascii(const std::string& s) {
    return std::wstring(s.begin(), s.end());
}

struct SignedFields {
    std::string public_key_hex;
    std::string signature;
};

// Empty fields (unsigned request) when walletKeyPath is empty. gpu-client
// has no "skip and try the next one" concept for a single register/
// submit/report-failure call the way cpu-client does per-generation, so a
// signing failure here fails the whole process closed rather than
// silently sending an unsigned request.
SignedFields sign_or_empty(const std::string& walletCliPath, const std::string& walletKeyPath,
                           const std::string& message) {
    if (walletKeyPath.empty()) return {};
    std::string error;
    auto signed_req = wallet_signer::sign(walletCliPath, walletKeyPath, message, error);
    if (!signed_req) {
        std::cerr << "gpu-client: failed to sign request, exiting: " << error << "\n";
        std::exit(1);
    }
    return {signed_req->public_key_hex, signed_req->signature};
}

struct Vec3 {
    double x = 0, y = 0, z = 0;
    Vec3() {}
    Vec3(double x_, double y_, double z_) : x(x_), y(y_), z(z_) {}
    Vec3 operator+(const Vec3& o) const { return Vec3(x + o.x, y + o.y, z + o.z); }
    Vec3 operator-(const Vec3& o) const { return Vec3(x - o.x, y - o.y, z - o.z); }
    Vec3 operator*(double s) const { return Vec3(x * s, y * s, z * s); }
};

double dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 cross(const Vec3& a, const Vec3& b) {
    return Vec3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x);
}
double length(const Vec3& a) { return std::sqrt(dot(a, a)); }
Vec3 normalize(const Vec3& a) {
    double l = length(a);
    return l > 0.0 ? a * (1.0 / l) : a;
}

double sdSphere(const Vec3& p, double r) { return length(p) - r; }
double sceneSDF(const Vec3& p) { return sdSphere(p, 1.0); }

Vec3 rayDir(double u, double v, const Vec3& camPos, const Vec3& lookAt) {
    Vec3 forward = normalize(lookAt - camPos);
    Vec3 right = normalize(cross(Vec3(0, 1, 0), forward));
    Vec3 up = cross(forward, right);
    return normalize(right * u + up * v + forward * 1.5);
}

struct PixelResult {
    float r = 0, g = 0, b = 0;
    int steps = 0;
};

PixelResult renderPixel(int px, int py, int width, int height) {
    using namespace fixed_test_shader;
    double u = (px + 0.5 - 0.5 * width) / height;
    double v = (py + 0.5 - 0.5 * height) / height;

    Vec3 camPos(0, 0, -3);
    Vec3 rd = rayDir(u, v, camPos, Vec3(0, 0, 0));

    double dO = 0.0;
    int steps = 0;
    for (int i = 0; i < kMaxRaymarchSteps; i++) {
        steps = i;
        Vec3 p = camPos + rd * dO;
        double dS = sceneSDF(p);
        dO += dS;
        if (dO > kMaxDist || dS < kSurfaceDist) break;
    }

    PixelResult result;
    result.steps = steps;
    if (dO < kMaxDist) {
        Vec3 p = camPos + rd * dO;
        double e = 0.001;
        Vec3 n = normalize(Vec3(sceneSDF(p + Vec3(e, 0, 0)) - sceneSDF(p - Vec3(e, 0, 0)),
                                 sceneSDF(p + Vec3(0, e, 0)) - sceneSDF(p - Vec3(0, e, 0)),
                                 sceneSDF(p + Vec3(0, 0, e)) - sceneSDF(p - Vec3(0, 0, e))));
        double light = dot(n, normalize(Vec3(1, 1, -1)));
        light = light < 0.0 ? 0.0 : (light > 1.0 ? 1.0 : light);
        result.r = result.g = result.b = static_cast<float>(light);
    }
    return result;
}

} // namespace

int main(int argc, char** argv) {
    std::wstring host = L"127.0.0.1";
    int port = 8080;
    // Randomized per-process by default (wallet_id.h) rather than a fixed
    // literal — running several gpu-client instances unflagged (e.g. one
    // per physical GPU) must not have them collide on the same worker
    // identity. Pass --wallet explicitly for a stable, reusable identity
    // across restarts.
    std::string wallet_address = wallet_id::generate_default_wallet_address();
    std::string engine = "vulkan";
    std::string walletKeyPath;
    std::string walletCliPath = "wallet-cli.exe";

    for (int i = 1; i + 1 < argc; i += 2) {
        std::string flag = argv[i];
        std::string value = argv[i + 1];
        if (flag == "--host") host = to_wstring_ascii(value);
        else if (flag == "--port") port = std::atoi(value.c_str());
        else if (flag == "--wallet") wallet_address = value;
        else if (flag == "--engine") engine = value;
        else if (flag == "--wallet-key") walletKeyPath = value;
        else if (flag == "--wallet-cli") walletCliPath = value;
    }

    if (engine != "vulkan" && engine != "software") {
        std::cerr << "gpu-client: unknown --engine \"" << engine << "\" (expected vulkan or software)\n";
        return 1;
    }

    if (!walletKeyPath.empty()) {
        std::string error;
        auto address = wallet_signer::get_address(walletCliPath, walletKeyPath, error);
        if (!address) {
            std::cerr << "gpu-client: could not resolve wallet address from --wallet-key: " << error << "\n";
            return 1;
        }
        wallet_address = *address;
    }

    // Constructed unconditionally so its constructor's Vulkan init attempt
    // (or lack thereof, if --engine software) has already run before we
    // touch the network — cheap, and means a bad Vulkan setup is reported
    // immediately rather than after registering with the server.
    VulkanComputeRenderer vulkanRenderer;
    if (engine == "vulkan" && !vulkanRenderer.isReady()) {
        std::cerr << "gpu-client: --engine vulkan requested but Vulkan init failed: " << vulkanRenderer.initError()
                  << "\n"
                  << "gpu-client: is the Vulkan SDK / a Vulkan-capable driver installed? "
                     "Falling back with --engine software still works for exercising the queue/consensus path.\n";
        return 1;
    }
    if (engine == "vulkan") {
        std::cout << "gpu-client: using --engine vulkan (real GPU compute execution)\n";
    } else {
        std::cout << "gpu-client: using --engine software (fixed-shader-only fallback, no GPU required)\n";
    }

    // §7.5 capability probe: a real implementation times a benchmark render
    // and reports the result. This scaffold reports a fixed mid-tier score.
    const double benchmark_score = 500.0;

    // §3 worker.rs::register signs over "register:{client_version}".
    SignedFields regSigned = sign_or_empty(walletCliPath, walletKeyPath, "register:0.1.0");
    std::ostringstream reg;
    reg << "{"
        << "\"wallet_address\":\"" << wallet_address << "\","
        << "\"public_key_hex\":\"" << regSigned.public_key_hex << "\","
        << "\"signature\":\"" << regSigned.signature << "\","
        << "\"client_version\":\"0.1.0\","
        << "\"benchmark_score\":" << benchmark_score << "}";

    HttpResponse regResp = http_post_json(host, port, L"/worker/register", reg.str());
    if (!regResp.ok()) {
        std::cerr << "gpu-client: registration failed (" << regResp.status_code << "): " << regResp.body << "\n";
        return 1;
    }
    std::cout << "gpu-client: registered as " << wallet_address << " (benchmark score " << benchmark_score << ")\n";

    const int maxIdlePolls = 30;
    int idlePolls = 0;

    while (idlePolls < maxIdlePolls) {
        std::string pollBody = "{\"wallet_address\":\"" + wallet_address + "\",\"client_version\":\"0.1.0\"}";

        HttpResponse pollResp = http_post_json(host, port, L"/worker/poll", pollBody);
        if (pollResp.network_error) {
            std::cerr << "gpu-client: failed to reach server\n";
            return 1;
        }
        if (!pollResp.ok() || json_min::is_null_body(pollResp.body)) {
            idlePolls++;
            Sleep(1000);
            continue;
        }

        std::string task_id = json_min::extract_string_field(pollResp.body, "task_id");
        // NOTE: extract_string_field unescapes \n etc. back to real
        // characters (needed for glsl_source to compile at all — see
        // json_min.h) but is still a naive scan for the *closing* quote —
        // safe here only because fixed_test_shader.h's GLSL contains no
        // literal `"` character to be mis-parsed as the string's end. A
        // real JSON library replaces this once architect shaders can
        // contain arbitrary text.
        std::string glsl_source = json_min::extract_string_field(pollResp.body, "glsl_source");
        long x1 = 0, y1 = 0, x2 = 0, y2 = 0;
        bool have_bounds = json_min::extract_int_field(pollResp.body, "x1", x1) &&
                            json_min::extract_int_field(pollResp.body, "y1", y1) &&
                            json_min::extract_int_field(pollResp.body, "x2", x2) &&
                            json_min::extract_int_field(pollResp.body, "y2", y2);

        if (task_id.empty() || glsl_source.empty() || !have_bounds) {
            std::cerr << "gpu-client: could not parse poll response: " << pollResp.body << "\n";
            idlePolls++;
            Sleep(1000);
            continue;
        }
        idlePolls = 0;

        std::cout << "gpu-client: rendering task " << task_id << " tile (" << x1 << "," << y1 << ")-(" << x2 << ","
                  << y2 << ") via --engine " << engine << "\n";

        std::vector<float> pixels;
        long long totalSteps = 0;

        if (engine == "vulkan") {
            VulkanComputeRenderer::RenderResult renderResult = vulkanRenderer.renderTile(
                glsl_source, fixed_test_shader::kResolutionWidth, fixed_test_shader::kResolutionHeight,
                static_cast<int>(x1), static_cast<int>(y1), static_cast<int>(x2), static_cast<int>(y2));

            if (!renderResult.ok) {
                std::cerr << "gpu-client: Vulkan render failed for task " << task_id << ": " << renderResult.error
                          << "\n";

                // §3 worker.rs::report_failure signs over "failure:{task_id}".
                SignedFields failSigned = sign_or_empty(walletCliPath, walletKeyPath, "failure:" + task_id);
                std::ostringstream failBody;
                failBody << "{"
                         << "\"task_id\":\"" << task_id << "\","
                         << "\"worker_wallet\":\"" << wallet_address << "\","
                         << "\"public_key_hex\":\"" << failSigned.public_key_hex << "\","
                         << "\"signature\":\"" << failSigned.signature << "\","
                         << "\"client_version\":\"0.1.0\","
                         << "\"error_message\":\"" << json_min::escape(renderResult.error) << "\""
                         << "}";
                HttpResponse failResp = http_post_json(host, port, L"/worker/report-failure", failBody.str());
                std::cerr << "gpu-client: reported failure -> " << failResp.status_code << " " << failResp.body
                          << "\n";
                continue;
            }
            pixels = std::move(renderResult.pixelsRgb);
            totalSteps = renderResult.totalSteps;
        } else {
            pixels.reserve(static_cast<size_t>(x2 - x1) * static_cast<size_t>(y2 - y1) * 3);
            for (long py = y1; py < y2; py++) {
                for (long px = x1; px < x2; px++) {
                    PixelResult pr = renderPixel(static_cast<int>(px), static_cast<int>(py),
                                                  fixed_test_shader::kResolutionWidth,
                                                  fixed_test_shader::kResolutionHeight);
                    pixels.push_back(pr.r);
                    pixels.push_back(pr.g);
                    pixels.push_back(pr.b);
                    totalSteps += pr.steps;
                }
            }
        }

        std::string pixelsB64 = base64_min::encode_floats(pixels);

        // §3 worker.rs::submit signs over "{task_id}:{pixels_base64}".
        SignedFields submitSigned = sign_or_empty(walletCliPath, walletKeyPath, task_id + ":" + pixelsB64);
        std::ostringstream submitBody;
        submitBody << "{"
                   << "\"task_id\":\"" << task_id << "\","
                   << "\"worker_wallet\":\"" << wallet_address << "\","
                   << "\"public_key_hex\":\"" << submitSigned.public_key_hex << "\","
                   << "\"signature\":\"" << submitSigned.signature << "\","
                   << "\"client_version\":\"0.1.0\","
                   << "\"pixels_base64\":\"" << pixelsB64 << "\","
                   << "\"step_count\":" << totalSteps << "}";

        HttpResponse submitResp = http_post_json(host, port, L"/worker/submit", submitBody.str());
        std::cout << "gpu-client: submit -> " << submitResp.status_code << " " << submitResp.body << "\n";
    }

    std::cout << "gpu-client: idle for " << maxIdlePolls << " polls, exiting.\n";
    return 0;
}
