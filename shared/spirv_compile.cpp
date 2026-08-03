#include "spirv_compile.h"
#include "subprocess.h"

#include <windows.h>
#include <fstream>
#include <sstream>

namespace {

// GetTempFileNameA always creates the file with a `.tmp`-ish name we don't
// control; we let it pick a unique base name, delete that empty file, then
// reuse the unique base with our own extension so glslangValidator can key
// off it (it mostly doesn't care, but this keeps things readable on disk).
std::string get_temp_file_path(const char* prefix, const char* extension) {
    char tempDir[MAX_PATH];
    GetTempPathA(MAX_PATH, tempDir);
    char tempFile[MAX_PATH];
    GetTempFileNameA(tempDir, prefix, 0, tempFile);
    DeleteFileA(tempFile);
    return std::string(tempFile) + extension;
}

} // namespace

SpirvCompileResult compile_compute_shader_to_spirv(const std::string& glslSource) {
    SpirvCompileResult result;

    std::string srcPath = get_temp_file_path("gpu", ".comp");
    std::string outPath = get_temp_file_path("gpu", ".spv");

    {
        std::ofstream src(srcPath, std::ios::binary);
        if (!src) {
            result.error = "failed to write temp shader source file at " + srcPath;
            return result;
        }
        src << glslSource;
    }

    // vulkan1.0 target: nothing in shader_harness.h needs 1.1+ features
    // (push constants and SSBOs are core Vulkan 1.0), so target the widest
    // compatible baseline.
    std::ostringstream cmd;
    cmd << "glslangValidator.exe -V -S comp --target-env vulkan1.0 -o \"" << outPath << "\" \"" << srcPath << "\"";

    DWORD exitCode = 1;
    std::string output;
    bool launched = run_process_and_wait(cmd.str(), exitCode, output);

    DeleteFileA(srcPath.c_str());

    if (!launched) {
        result.error = output + " (is the Vulkan SDK installed with glslangValidator.exe on PATH?)";
        return result;
    }
    if (exitCode != 0) {
        result.error = "glslangValidator failed (exit " + std::to_string(exitCode) + "):\n" + output;
        DeleteFileA(outPath.c_str());
        return result;
    }

    std::ifstream spv(outPath, std::ios::binary | std::ios::ate);
    if (!spv) {
        result.error = "glslangValidator exited 0 but did not produce " + outPath;
        return result;
    }
    std::streamsize size = spv.tellg();
    spv.seekg(0, std::ios::beg);
    if (size <= 0 || size % 4 != 0) {
        result.error = "compiled SPIR-V file has an invalid size (" + std::to_string(size) + " bytes)";
        DeleteFileA(outPath.c_str());
        return result;
    }

    result.spirv.resize(static_cast<size_t>(size) / 4);
    spv.read(reinterpret_cast<char*>(result.spirv.data()), size);
    DeleteFileA(outPath.c_str());

    result.ok = true;
    return result;
}
