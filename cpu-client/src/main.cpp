// A2 — CPU Architect Client (vertical-slice scaffold).
//
// The real evolutionary GLSL generator (master_plan_1.md §2 A2) isn't built
// yet — see fixed_test_shader.h's doc comment for why that's blocked on A4
// having real GLSL execution, not just a scaffolding gap. The tile slicer
// piece IS real: this packages the one fixed shader as a job folder sliced
// into a kTileGridCols x kTileGridRows grid (still §6's "one shader", now
// several tiles) and uploads it in one manifest.
//
// Auth note: this client does not sign requests (no ed25519 in C++ here —
// see server/src/auth.rs's RENDER_POOL_AUTH_DEV_MODE doc comment for why).
// Run the server with RENDER_POOL_AUTH_DEV_MODE=1 for this client to work.

#include "fixed_test_shader.h"
#include "json_min.h"
#include "http_client.h"
#include "wallet_id.h"

#include <cstdlib>
#include <iostream>
#include <sstream>
#include <string>

namespace {

std::wstring to_wstring_ascii(const std::string& s) {
    return std::wstring(s.begin(), s.end());
}

// §2 A2: "client-side slicer: splits a script into ... a fixed spatial tile
// grid." Divides the full resolution evenly into kTileGridCols x
// kTileGridRows tiles (static_asserts in fixed_test_shader.h guarantee no
// remainder pixels to account for).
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

std::string build_manifest_json(const std::string& wallet_address) {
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
      << "\"glsl_source\":\"" << json_min::escape(kGlslSource) << "\""
      << "}";
    return j.str();
}

} // namespace

int main(int argc, char** argv) {
    std::wstring host = L"127.0.0.1";
    int port = 8080;
    // Randomized per-process by default (wallet_id.h), same reasoning as
    // gpu-client: multiple unflagged instances on one machine shouldn't
    // share an identity (and therefore a §7.7 rate-limit bucket).
    std::string wallet_address = wallet_id::generate_default_wallet_address();

    for (int i = 1; i + 1 < argc; i += 2) {
        std::string flag = argv[i];
        std::string value = argv[i + 1];
        if (flag == "--host") host = to_wstring_ascii(value);
        else if (flag == "--port") port = std::atoi(value.c_str());
        else if (flag == "--wallet") wallet_address = value;
    }

    std::cout << "cpu-client: uploading fixed test shader ("
              << fixed_test_shader::kResolutionWidth << "x" << fixed_test_shader::kResolutionHeight << ", "
              << (fixed_test_shader::kTileGridCols * fixed_test_shader::kTileGridRows) << " tiles) as wallet "
              << wallet_address << "...\n";

    HttpResponse resp = http_post_json(host, port, L"/upload", build_manifest_json(wallet_address));

    if (resp.network_error) {
        std::cerr << "cpu-client: failed to reach the server (is it running? "
                     "see README re: RENDER_POOL_AUTH_DEV_MODE)\n";
        return 1;
    }

    std::cout << "cpu-client: server responded " << resp.status_code << ": " << resp.body << "\n";
    return resp.ok() ? 0 : 1;
}
