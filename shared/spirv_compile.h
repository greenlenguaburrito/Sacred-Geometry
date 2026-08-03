#pragma once

#include <cstdint>
#include <string>
#include <vector>

// Compiles GLSL to SPIR-V by shelling out to `glslangValidator` (Khronos'
// reference compiler, distributed with the Vulkan SDK) rather than
// embedding or hand-writing a compiler — see vulkan_compute.h's doc
// comment for why. Requires glslangValidator.exe to be on PATH.

struct SpirvCompileResult {
    bool ok = false;
    std::string error;
    std::vector<uint32_t> spirv;
};

SpirvCompileResult compile_compute_shader_to_spirv(const std::string& glslSource);
