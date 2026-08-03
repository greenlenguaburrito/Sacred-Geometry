// A4 — GPU Worker Client (vertical-slice scaffold).
//
// Real headless Vulkan/OpenGL rendering (master_plan_1.md §2 A4) isn't
// built here — that needs an actual GPU pipeline and a GLSL
// compiler/interpreter, well beyond a scaffold pass. Instead this client
// implements a software raymarcher in plain C++ that reimplements the exact
// same math as shared/fixed_test_shader.h's fixed sphere-SDF shader, so the
// queue -> render -> verify loop (§6) can be validated end-to-end with a
// real (if CPU-rendered) image instead of dummy pixels.
//
// No redundant two-worker consensus here (single worker in this slice) —
// server/src/routes/worker.rs::submit accepts the assigned worker's
// submission directly. server/src/verify/mod.rs already implements and
// unit-tests the real epsilon/step-count comparison for when a second
// worker is wired in.
//
// Auth note: see cpu-client/src/main.cpp — no client-side signing yet,
// requires RENDER_POOL_AUTH_DEV_MODE=1 on the server.

#include "fixed_test_shader.h"
#include "json_min.h"
#include "base64_min.h"
#include "http_client.h"
#include "wallet_id.h"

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

    for (int i = 1; i + 1 < argc; i += 2) {
        std::string flag = argv[i];
        std::string value = argv[i + 1];
        if (flag == "--host") host = to_wstring_ascii(value);
        else if (flag == "--port") port = std::atoi(value.c_str());
        else if (flag == "--wallet") wallet_address = value;
    }

    // §7.5 capability probe: a real implementation times a benchmark render
    // and reports the result. This scaffold reports a fixed mid-tier score.
    const double benchmark_score = 500.0;

    std::ostringstream reg;
    reg << "{"
        << "\"wallet_address\":\"" << wallet_address << "\","
        << "\"public_key_hex\":\"\","
        << "\"signature\":\"\","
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
        long x1 = 0, y1 = 0, x2 = 0, y2 = 0;
        bool have_bounds = json_min::extract_int_field(pollResp.body, "x1", x1) &&
                            json_min::extract_int_field(pollResp.body, "y1", y1) &&
                            json_min::extract_int_field(pollResp.body, "x2", x2) &&
                            json_min::extract_int_field(pollResp.body, "y2", y2);

        if (task_id.empty() || !have_bounds) {
            std::cerr << "gpu-client: could not parse poll response: " << pollResp.body << "\n";
            idlePolls++;
            Sleep(1000);
            continue;
        }
        idlePolls = 0;

        std::cout << "gpu-client: rendering task " << task_id << " tile (" << x1 << "," << y1 << ")-(" << x2 << ","
                  << y2 << ")\n";

        std::vector<float> pixels;
        pixels.reserve(static_cast<size_t>(x2 - x1) * static_cast<size_t>(y2 - y1) * 3);
        long long totalSteps = 0;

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

        std::string pixelsB64 = base64_min::encode_floats(pixels);

        std::ostringstream submitBody;
        submitBody << "{"
                   << "\"task_id\":\"" << task_id << "\","
                   << "\"worker_wallet\":\"" << wallet_address << "\","
                   << "\"public_key_hex\":\"\","
                   << "\"signature\":\"\","
                   << "\"client_version\":\"0.1.0\","
                   << "\"pixels_base64\":\"" << pixelsB64 << "\","
                   << "\"step_count\":" << totalSteps << "}";

        HttpResponse submitResp = http_post_json(host, port, L"/worker/submit", submitBody.str());
        std::cout << "gpu-client: submit -> " << submitResp.status_code << " " << submitResp.body << "\n";
    }

    std::cout << "gpu-client: idle for " << maxIdlePolls << " polls, exiting.\n";
    return 0;
}
