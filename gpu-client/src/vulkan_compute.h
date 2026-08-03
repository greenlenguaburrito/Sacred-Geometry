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
// Verified working end-to-end against real AMD GPU hardware (see README) —
// this is no longer the "never compiled" first draft it started as.
//
// Caches the compiled pipeline (shader module, descriptor set/layout,
// pipeline layout, pipeline, command buffer) keyed by glsl_source, and
// reuses output buffers across calls when the new tile fits within
// already-allocated capacity — only a shader change or a bigger tile
// triggers real Vulkan object creation. Output buffers live in
// device-local memory with an explicit staging-buffer copy for readback,
// rather than a single host-visible buffer the shader writes directly —
// the standard pattern once correctness (not just "does it compile") is
// the thing being optimized around.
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
    // documented contract.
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
    // Allocated once, reused (reset + re-recorded) on every call — not tied
    // to the shader cache below, since recording is per-call regardless.
    VkCommandBuffer commandBuffer_ = VK_NULL_HANDLE;

    // Shader-dependent objects, recreated only when glsl_source changes.
    // Cache size is 1 — holds exactly one compiled shader at a time, keyed
    // by exact string equality. Fine when a worker processes runs of tiles
    // from the same shader consecutively (the common case, since one
    // folder's tasks are queued together), but if polls happen to
    // interleave tiles from multiple concurrently-uploaded shaders, this
    // thrashes: every switch recompiles and rebuilds the whole pipeline,
    // losing most of the caching benefit. Not a correctness issue — just a
    // known scope limit on how much this cache can help; an LRU of a few
    // entries would be the fix if interleaving turns out to be common.
    std::string cachedGlslSource_;
    VkShaderModule cachedShaderModule_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout cachedDescriptorSetLayout_ = VK_NULL_HANDLE;
    VkPipelineLayout cachedPipelineLayout_ = VK_NULL_HANDLE;
    VkPipeline cachedPipeline_ = VK_NULL_HANDLE;
    VkDescriptorPool cachedDescriptorPool_ = VK_NULL_HANDLE;
    VkDescriptorSet cachedDescriptorSet_ = VK_NULL_HANDLE;

    // Capacity-dependent buffers, reused whenever a tile's pixel count fits
    // within what's already allocated. Device-local (shader writes here) +
    // host-visible staging (readback copies here) pairs, per output.
    VkBuffer cachedColorBufferDevice_ = VK_NULL_HANDLE;
    VkDeviceMemory cachedColorMemoryDevice_ = VK_NULL_HANDLE;
    VkBuffer cachedColorBufferStaging_ = VK_NULL_HANDLE;
    VkDeviceMemory cachedColorMemoryStaging_ = VK_NULL_HANDLE;
    VkBuffer cachedStepsBufferDevice_ = VK_NULL_HANDLE;
    VkDeviceMemory cachedStepsMemoryDevice_ = VK_NULL_HANDLE;
    VkBuffer cachedStepsBufferStaging_ = VK_NULL_HANDLE;
    VkDeviceMemory cachedStepsMemoryStaging_ = VK_NULL_HANDLE;
    uint32_t cachedBufferCapacityPixels_ = 0;

    uint32_t findMemoryType(uint32_t typeFilter, VkMemoryPropertyFlags properties, bool& found) const;
    bool createBuffer(VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags properties, VkBuffer& buffer,
                       VkDeviceMemory& memory);

    bool ensureShaderPipeline(const std::string& userGlslSource, std::string& error);
    bool ensureBuffers(uint32_t pixelCount, std::string& error);
    void destroyShaderCache();
    void destroyBufferCache();
};
