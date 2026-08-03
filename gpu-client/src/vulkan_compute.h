#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include <vulkan/vulkan.h>

// Real headless Vulkan compute pipeline: compiles an architect's GLSL
// (wrapped via shader_harness.h) to SPIR-V via glslangValidator and
// dispatches it as an actual GPU compute shader, one invocation per pixel
// in the assigned tile. No GLSL interpreter, no CPU-side reimplementation
// of shader math — the architect's own shader code runs on the GPU.
//
// BUILD/VERIFICATION STATUS: this was authored without a C++ compiler or
// the Vulkan SDK available to the person writing it — it follows the
// standard headless-compute call sequence (instance -> physical device ->
// logical device+queue -> shader module -> descriptor/pipeline layout ->
// compute pipeline -> host-visible SSBOs -> command buffer -> dispatch ->
// map+read), but it has never been compiled or run against a real driver.
// Treat this as a structured first draft that needs a real build+debug
// pass, not verified-working code. Not every Vulkan call's return value is
// checked (only the ones whose failure would otherwise dereference a null
// handle) — a hardening pass should check all of them.
class VulkanComputeRenderer {
public:
    VulkanComputeRenderer();
    ~VulkanComputeRenderer();

    VulkanComputeRenderer(const VulkanComputeRenderer&) = delete;
    VulkanComputeRenderer& operator=(const VulkanComputeRenderer&) = delete;

    bool isReady() const { return ready_; }
    const std::string& initError() const { return initError_; }

    struct RenderResult {
        bool ok = false;
        std::string error;
        std::vector<float> pixelsRgb; // tileSizeX*tileSizeY*3 floats, row-major, alpha dropped
        int64_t totalSteps = 0;
    };

    // userGlslSource must define `mainImage` per shader_harness.h's
    // documented contract. Recompiles and rebuilds the whole pipeline on
    // every call — correctness-first, not throughput-first; caching a
    // compiled pipeline per distinct glsl_source is the natural follow-up
    // once this is proven to actually work.
    RenderResult renderTile(const std::string& userGlslSource, int resolutionWidth, int resolutionHeight, int tileX1,
                             int tileY1, int tileX2, int tileY2);

private:
    bool ready_ = false;
    std::string initError_;

    VkInstance instance_ = VK_NULL_HANDLE;
    VkPhysicalDevice physicalDevice_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue computeQueue_ = VK_NULL_HANDLE;
    uint32_t computeQueueFamily_ = 0;
    VkCommandPool commandPool_ = VK_NULL_HANDLE;

    uint32_t findMemoryType(uint32_t typeFilter, VkMemoryPropertyFlags properties, bool& found) const;
};
