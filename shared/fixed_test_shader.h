#pragma once

// Shared between cpu-client and gpu-client for the minimal vertical slice
// (master_plan_1.md §6: "one shader, one tile, one worker, no payout").
//
// A2's real evolutionary GLSL generator (spatial folding, modulo repetition,
// boolean ops) isn't built yet — this is one fixed, hand-written sphere-SDF
// shader so the queue -> render -> verify loop can be validated end-to-end
// first.
//
// gpu-client has two execution engines for it (main.cpp's --engine flag):
//   - vulkan (default): this exact GLSL runs as a real compute shader via
//     shader_harness.h + vulkan_compute.h — genuine GPU execution.
//   - software: a hand-written C++ raymarcher (main.cpp) that mirrors this
//     shader's math, for machines without a working Vulkan setup. Keep the
//     two in sync if you edit either one.
//
// `mainImage`'s signature (out vec4 fragColor, out int fragSteps, in vec2
// fragCoord, in vec2 resolution) is the contract shader_harness.h's compute
// wrapper calls into — see its doc comment for why fragSteps has to be an
// explicit out-param rather than something the harness infers.

namespace fixed_test_shader {

constexpr int kResolutionWidth = 64;
constexpr int kResolutionHeight = 64;
constexpr int kMaxRaymarchSteps = 64; // well under the §4 256-iteration cap
constexpr double kMaxDist = 20.0;
constexpr double kSurfaceDist = 0.001;

// Tile grid for cpu-client's slicer (§2 A2: "splits a script into ... a
// fixed spatial tile grid"). Still one shader — this only exercises A3's
// multi-tile-per-shader path and A4 assigning several distinct tiles out
// across however many workers are polling, not shader diversity (that's
// blocked on A4 having a real GLSL execution engine — see module doc
// comment above).
constexpr int kTileGridCols = 4;
constexpr int kTileGridRows = 4;
static_assert(kResolutionWidth % kTileGridCols == 0, "resolution must divide evenly into the tile grid");
static_assert(kResolutionHeight % kTileGridRows == 0, "resolution must divide evenly into the tile grid");

inline const char* kGlslSource = R"GLSL(
// Fixed sacred-geometry-style test shader: single sphere SDF, raymarched.
// Vertical-slice placeholder for the real CPU-side evolutionary generator (A2).
#define MAX_STEPS 64
#define MAX_DIST 20.0
#define SURF_DIST 0.001

float sdSphere(vec3 p, float r) {
    return length(p) - r;
}

float sceneSDF(vec3 p) {
    return sdSphere(p, 1.0);
}

vec3 rayDir(vec2 uv, vec3 camPos, vec3 lookAt) {
    vec3 forward = normalize(lookAt - camPos);
    vec3 right = normalize(cross(vec3(0.0, 1.0, 0.0), forward));
    vec3 up = cross(forward, right);
    return normalize(uv.x * right + uv.y * up + 1.5 * forward);
}

void mainImage(out vec4 fragColor, out int fragSteps, in vec2 fragCoord, in vec2 resolution) {
    vec2 uv = (fragCoord - 0.5 * resolution) / resolution.y;
    vec3 camPos = vec3(0.0, 0.0, -3.0);
    vec3 rd = rayDir(uv, camPos, vec3(0.0));

    float dO = 0.0;
    int steps = 0;
    for (int i = 0; i < MAX_STEPS; i++) {
        steps = i;
        vec3 p = camPos + rd * dO;
        float dS = sceneSDF(p);
        dO += dS;
        if (dO > MAX_DIST || dS < SURF_DIST) break;
    }
    fragSteps = steps;

    if (dO < MAX_DIST) {
        vec3 p = camPos + rd * dO;
        float e = 0.001;
        vec3 n = normalize(vec3(
            sceneSDF(p + vec3(e,0,0)) - sceneSDF(p - vec3(e,0,0)),
            sceneSDF(p + vec3(0,e,0)) - sceneSDF(p - vec3(0,e,0)),
            sceneSDF(p + vec3(0,0,e)) - sceneSDF(p - vec3(0,0,e))
        ));
        float light = clamp(dot(n, normalize(vec3(1.0, 1.0, -1.0))), 0.0, 1.0);
        fragColor = vec4(vec3(light), 1.0);
    } else {
        fragColor = vec4(0.0, 0.0, 0.0, 1.0);
    }
}
)GLSL";

} // namespace fixed_test_shader
