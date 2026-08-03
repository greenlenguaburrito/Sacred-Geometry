#pragma once

#include <string>

// Wraps an architect's uploaded GLSL into a complete compute shader that
// dispatches one invocation per pixel in the assigned tile. This is the
// exact source text vulkan_compute.h compiles and runs — the architect's
// GLSL executes as real GPU shader code, not through an interpreter.
//
// Contract the architect's shader must satisfy (documented here since it's
// the thing that would need to move into A3's sandbox pass / an A2 codegen
// template once shader diversity is real, not just this one fixed shader):
//
//   void mainImage(out vec4 fragColor, out int fragSteps,
//                  in vec2 fragCoord, in vec2 resolution);
//
// `fragSteps` exists because step-count is meant to be compared exactly
// between two workers' consensus submissions (server/src/verify), and that
// number only exists inside whatever raymarch loop the architect's shader
// runs — there's no way for this harness to observe it independently.
// shared/fixed_test_shader.h's kGlslSource follows this contract.
inline std::string build_compute_shader_source(const std::string& userGlslSource) {
    return "#version 450\n"
           "layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;\n"
           "\n"
           "layout(std430, binding = 0) buffer OutColor { vec4 outColor[]; };\n"
           "layout(std430, binding = 1) buffer OutSteps { int outSteps[]; };\n"
           "\n"
           "layout(push_constant) uniform PushConstants {\n"
           "    ivec2 tileOrigin;\n"
           "    ivec2 tileSize;\n"
           "    vec2 resolution;\n"
           "} pc;\n"
           "\n"
           "// ---- begin architect shader (must define mainImage per the contract above) ----\n" +
           userGlslSource +
           "\n// ---- end architect shader ----\n"
           "\n"
           "void main() {\n"
           "    ivec2 localCoord = ivec2(gl_GlobalInvocationID.xy);\n"
           "    if (localCoord.x >= pc.tileSize.x || localCoord.y >= pc.tileSize.y) { return; }\n"
           "    ivec2 globalPixel = pc.tileOrigin + localCoord;\n"
           "    vec2 fragCoord = vec2(globalPixel) + vec2(0.5);\n"
           "\n"
           "    vec4 color;\n"
           "    int steps;\n"
           "    mainImage(color, steps, fragCoord, pc.resolution);\n"
           "\n"
           "    int idx = localCoord.y * pc.tileSize.x + localCoord.x;\n"
           "    outColor[idx] = color;\n"
           "    outSteps[idx] = steps;\n"
           "}\n";
}
