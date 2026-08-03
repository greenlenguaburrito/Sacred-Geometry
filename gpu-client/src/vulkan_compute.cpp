#include "vulkan_compute.h"
#include "shader_harness.h"
#include "spirv_compile.h"

namespace {
struct PushConstants {
    int32_t tileOriginX, tileOriginY;
    int32_t tileSizeX, tileSizeY;
    float resolutionX, resolutionY;
};
} // namespace

VulkanComputeRenderer::VulkanComputeRenderer() {
    VkApplicationInfo appInfo{};
    appInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    appInfo.pApplicationName = "render-pool-gpu-client";
    appInfo.applicationVersion = VK_MAKE_VERSION(0, 1, 0);
    appInfo.pEngineName = "none";
    appInfo.engineVersion = VK_MAKE_VERSION(0, 1, 0);
    appInfo.apiVersion = VK_API_VERSION_1_0;

    VkInstanceCreateInfo instInfo{};
    instInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    instInfo.pApplicationInfo = &appInfo;

    if (vkCreateInstance(&instInfo, nullptr, &instance_) != VK_SUCCESS) {
        initError_ = "vkCreateInstance failed (no Vulkan loader/driver found?)";
        return;
    }

    uint32_t deviceCount = 0;
    vkEnumeratePhysicalDevices(instance_, &deviceCount, nullptr);
    if (deviceCount == 0) {
        initError_ = "no Vulkan-capable physical devices found";
        return;
    }
    std::vector<VkPhysicalDevice> devices(deviceCount);
    vkEnumeratePhysicalDevices(instance_, &deviceCount, devices.data());

    bool foundDeviceAndQueue = false;
    for (VkPhysicalDevice dev : devices) {
        uint32_t queueFamilyCount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(dev, &queueFamilyCount, nullptr);
        std::vector<VkQueueFamilyProperties> queueFamilies(queueFamilyCount);
        vkGetPhysicalDeviceQueueFamilyProperties(dev, &queueFamilyCount, queueFamilies.data());

        for (uint32_t i = 0; i < queueFamilyCount; i++) {
            if (queueFamilies[i].queueFlags & VK_QUEUE_COMPUTE_BIT) {
                physicalDevice_ = dev;
                computeQueueFamily_ = i;
                foundDeviceAndQueue = true;
                break;
            }
        }
        if (foundDeviceAndQueue) break;
    }

    if (!foundDeviceAndQueue) {
        initError_ = "no physical device with a compute-capable queue family found";
        return;
    }

    float queuePriority = 1.0f;
    VkDeviceQueueCreateInfo queueInfo{};
    queueInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    queueInfo.queueFamilyIndex = computeQueueFamily_;
    queueInfo.queueCount = 1;
    queueInfo.pQueuePriorities = &queuePriority;

    VkPhysicalDeviceFeatures deviceFeatures{};

    VkDeviceCreateInfo deviceInfo{};
    deviceInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    deviceInfo.queueCreateInfoCount = 1;
    deviceInfo.pQueueCreateInfos = &queueInfo;
    deviceInfo.pEnabledFeatures = &deviceFeatures;

    if (vkCreateDevice(physicalDevice_, &deviceInfo, nullptr, &device_) != VK_SUCCESS) {
        initError_ = "vkCreateDevice failed";
        return;
    }

    vkGetDeviceQueue(device_, computeQueueFamily_, 0, &computeQueue_);

    VkCommandPoolCreateInfo poolInfo{};
    poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    poolInfo.queueFamilyIndex = computeQueueFamily_;

    if (vkCreateCommandPool(device_, &poolInfo, nullptr, &commandPool_) != VK_SUCCESS) {
        initError_ = "vkCreateCommandPool failed";
        return;
    }

    VkCommandBufferAllocateInfo cbAllocInfo{};
    cbAllocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cbAllocInfo.commandPool = commandPool_;
    cbAllocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbAllocInfo.commandBufferCount = 1;
    if (vkAllocateCommandBuffers(device_, &cbAllocInfo, &commandBuffer_) != VK_SUCCESS) {
        initError_ = "vkAllocateCommandBuffers failed";
        return;
    }

    ready_ = true;
}

VulkanComputeRenderer::~VulkanComputeRenderer() {
    if (device_ != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(device_);
        destroyBufferCache();
        destroyShaderCache();
        if (commandBuffer_ != VK_NULL_HANDLE) vkFreeCommandBuffers(device_, commandPool_, 1, &commandBuffer_);
        if (commandPool_ != VK_NULL_HANDLE) vkDestroyCommandPool(device_, commandPool_, nullptr);
        vkDestroyDevice(device_, nullptr);
    }
    if (instance_ != VK_NULL_HANDLE) vkDestroyInstance(instance_, nullptr);
}

uint32_t VulkanComputeRenderer::findMemoryType(uint32_t typeFilter, VkMemoryPropertyFlags properties,
                                                bool& found) const {
    VkPhysicalDeviceMemoryProperties memProps;
    vkGetPhysicalDeviceMemoryProperties(physicalDevice_, &memProps);

    for (uint32_t i = 0; i < memProps.memoryTypeCount; i++) {
        if ((typeFilter & (1u << i)) && (memProps.memoryTypes[i].propertyFlags & properties) == properties) {
            found = true;
            return i;
        }
    }
    found = false;
    return 0;
}

bool VulkanComputeRenderer::createBuffer(VkDeviceSize size, VkBufferUsageFlags usage,
                                          VkMemoryPropertyFlags properties, VkBuffer& buffer,
                                          VkDeviceMemory& memory) {
    VkBufferCreateInfo bufInfo{};
    bufInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bufInfo.size = size;
    bufInfo.usage = usage;
    bufInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    if (vkCreateBuffer(device_, &bufInfo, nullptr, &buffer) != VK_SUCCESS) return false;

    VkMemoryRequirements memReq;
    vkGetBufferMemoryRequirements(device_, buffer, &memReq);

    bool found = false;
    uint32_t memTypeIndex = findMemoryType(memReq.memoryTypeBits, properties, found);
    if (!found) return false;

    VkMemoryAllocateInfo allocInfo{};
    allocInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocInfo.allocationSize = memReq.size;
    allocInfo.memoryTypeIndex = memTypeIndex;

    if (vkAllocateMemory(device_, &allocInfo, nullptr, &memory) != VK_SUCCESS) return false;
    if (vkBindBufferMemory(device_, buffer, memory, 0) != VK_SUCCESS) return false;
    return true;
}

void VulkanComputeRenderer::destroyShaderCache() {
    if (cachedDescriptorPool_ != VK_NULL_HANDLE) {
        vkDestroyDescriptorPool(device_, cachedDescriptorPool_, nullptr);
        cachedDescriptorPool_ = VK_NULL_HANDLE;
        cachedDescriptorSet_ = VK_NULL_HANDLE; // freed implicitly with the pool
    }
    if (cachedPipeline_ != VK_NULL_HANDLE) {
        vkDestroyPipeline(device_, cachedPipeline_, nullptr);
        cachedPipeline_ = VK_NULL_HANDLE;
    }
    if (cachedPipelineLayout_ != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(device_, cachedPipelineLayout_, nullptr);
        cachedPipelineLayout_ = VK_NULL_HANDLE;
    }
    if (cachedDescriptorSetLayout_ != VK_NULL_HANDLE) {
        vkDestroyDescriptorSetLayout(device_, cachedDescriptorSetLayout_, nullptr);
        cachedDescriptorSetLayout_ = VK_NULL_HANDLE;
    }
    if (cachedShaderModule_ != VK_NULL_HANDLE) {
        vkDestroyShaderModule(device_, cachedShaderModule_, nullptr);
        cachedShaderModule_ = VK_NULL_HANDLE;
    }
    cachedGlslSource_.clear();
}

void VulkanComputeRenderer::destroyBufferCache() {
    auto destroyOne = [&](VkBuffer& buf, VkDeviceMemory& mem) {
        if (buf != VK_NULL_HANDLE) { vkDestroyBuffer(device_, buf, nullptr); buf = VK_NULL_HANDLE; }
        if (mem != VK_NULL_HANDLE) { vkFreeMemory(device_, mem, nullptr); mem = VK_NULL_HANDLE; }
    };
    destroyOne(cachedColorBufferDevice_, cachedColorMemoryDevice_);
    destroyOne(cachedColorBufferStaging_, cachedColorMemoryStaging_);
    destroyOne(cachedStepsBufferDevice_, cachedStepsMemoryDevice_);
    destroyOne(cachedStepsBufferStaging_, cachedStepsMemoryStaging_);
    cachedBufferCapacityPixels_ = 0;
}

bool VulkanComputeRenderer::ensureShaderPipeline(const std::string& userGlslSource, std::string& error) {
    if (cachedPipeline_ != VK_NULL_HANDLE && cachedGlslSource_ == userGlslSource) {
        return true; // cache hit — same shader as last call
    }

    destroyShaderCache();

    SpirvCompileResult spirv = compile_compute_shader_to_spirv(build_compute_shader_source(userGlslSource));
    if (!spirv.ok) {
        error = "shader compile failed: " + spirv.error;
        return false;
    }

    VkShaderModuleCreateInfo shaderInfo{};
    shaderInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    shaderInfo.codeSize = spirv.spirv.size() * sizeof(uint32_t);
    shaderInfo.pCode = spirv.spirv.data();
    if (vkCreateShaderModule(device_, &shaderInfo, nullptr, &cachedShaderModule_) != VK_SUCCESS) {
        error = "vkCreateShaderModule failed";
        return false;
    }

    VkDescriptorSetLayoutBinding bindings[2]{};
    bindings[0].binding = 0;
    bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    bindings[0].descriptorCount = 1;
    bindings[0].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    bindings[1].binding = 1;
    bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    bindings[1].descriptorCount = 1;
    bindings[1].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

    VkDescriptorSetLayoutCreateInfo dslInfo{};
    dslInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    dslInfo.bindingCount = 2;
    dslInfo.pBindings = bindings;
    if (vkCreateDescriptorSetLayout(device_, &dslInfo, nullptr, &cachedDescriptorSetLayout_) != VK_SUCCESS) {
        error = "vkCreateDescriptorSetLayout failed";
        destroyShaderCache();
        return false;
    }

    VkPushConstantRange pushRange{};
    pushRange.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    pushRange.offset = 0;
    pushRange.size = sizeof(PushConstants);

    VkPipelineLayoutCreateInfo layoutInfo{};
    layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layoutInfo.setLayoutCount = 1;
    layoutInfo.pSetLayouts = &cachedDescriptorSetLayout_;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &pushRange;
    if (vkCreatePipelineLayout(device_, &layoutInfo, nullptr, &cachedPipelineLayout_) != VK_SUCCESS) {
        error = "vkCreatePipelineLayout failed";
        destroyShaderCache();
        return false;
    }

    VkPipelineShaderStageCreateInfo stageInfo{};
    stageInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stageInfo.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    stageInfo.module = cachedShaderModule_;
    stageInfo.pName = "main";

    VkComputePipelineCreateInfo pipelineInfo{};
    pipelineInfo.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    pipelineInfo.stage = stageInfo;
    pipelineInfo.layout = cachedPipelineLayout_;
    if (vkCreateComputePipelines(device_, VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &cachedPipeline_) != VK_SUCCESS) {
        error = "vkCreateComputePipelines failed (shader compiled, but the pipeline itself was rejected)";
        destroyShaderCache();
        return false;
    }

    VkDescriptorPoolSize poolSize{};
    poolSize.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    poolSize.descriptorCount = 2;

    VkDescriptorPoolCreateInfo descPoolInfo{};
    descPoolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    descPoolInfo.maxSets = 1;
    descPoolInfo.poolSizeCount = 1;
    descPoolInfo.pPoolSizes = &poolSize;
    if (vkCreateDescriptorPool(device_, &descPoolInfo, nullptr, &cachedDescriptorPool_) != VK_SUCCESS) {
        error = "vkCreateDescriptorPool failed";
        destroyShaderCache();
        return false;
    }

    VkDescriptorSetAllocateInfo dsAllocInfo{};
    dsAllocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    dsAllocInfo.descriptorPool = cachedDescriptorPool_;
    dsAllocInfo.descriptorSetCount = 1;
    dsAllocInfo.pSetLayouts = &cachedDescriptorSetLayout_;
    if (vkAllocateDescriptorSets(device_, &dsAllocInfo, &cachedDescriptorSet_) != VK_SUCCESS) {
        error = "vkAllocateDescriptorSets failed";
        destroyShaderCache();
        return false;
    }

    cachedGlslSource_ = userGlslSource;
    return true;
}

bool VulkanComputeRenderer::ensureBuffers(uint32_t pixelCount, std::string& error) {
    if (cachedColorBufferDevice_ != VK_NULL_HANDLE && pixelCount <= cachedBufferCapacityPixels_) {
        return true; // existing buffers already cover this many pixels
    }

    destroyBufferCache();

    VkDeviceSize colorSize = static_cast<VkDeviceSize>(pixelCount) * sizeof(float) * 4;
    VkDeviceSize stepsSize = static_cast<VkDeviceSize>(pixelCount) * sizeof(int32_t);

    bool ok = createBuffer(colorSize, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, cachedColorBufferDevice_, cachedColorMemoryDevice_) &&
               createBuffer(colorSize, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                            cachedColorBufferStaging_, cachedColorMemoryStaging_) &&
               createBuffer(stepsSize, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, cachedStepsBufferDevice_, cachedStepsMemoryDevice_) &&
               createBuffer(stepsSize, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                            cachedStepsBufferStaging_, cachedStepsMemoryStaging_);

    if (!ok) {
        error = "failed to create/allocate device-local + staging output buffers";
        destroyBufferCache();
        return false;
    }

    cachedBufferCapacityPixels_ = pixelCount;
    return true;
}

VulkanComputeRenderer::RenderResult VulkanComputeRenderer::renderTile(const std::string& userGlslSource,
                                                                       int resolutionWidth, int resolutionHeight,
                                                                       int tileX1, int tileY1, int tileX2,
                                                                       int tileY2) {
    RenderResult result;

    if (!ready_) {
        result.error = "Vulkan renderer not initialized: " + initError_;
        return result;
    }

    const int tileW = tileX2 - tileX1;
    const int tileH = tileY2 - tileY1;
    const uint32_t pixelCount = static_cast<uint32_t>(tileW) * static_cast<uint32_t>(tileH);

    std::string setupError;
    if (!ensureShaderPipeline(userGlslSource, setupError) || !ensureBuffers(pixelCount, setupError)) {
        result.error = setupError;
        return result;
    }

    VkDeviceSize colorRange = static_cast<VkDeviceSize>(pixelCount) * sizeof(float) * 4;
    VkDeviceSize stepsRange = static_cast<VkDeviceSize>(pixelCount) * sizeof(int32_t);

    // Descriptor set is updated every call (not just on a shader-cache
    // miss) since the buffer *range* actually in use for this tile can be
    // smaller than the cached buffers' full capacity.
    VkDescriptorBufferInfo colorBufInfo{cachedColorBufferDevice_, 0, colorRange};
    VkDescriptorBufferInfo stepsBufInfo{cachedStepsBufferDevice_, 0, stepsRange};

    VkWriteDescriptorSet writes[2]{};
    writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[0].dstSet = cachedDescriptorSet_;
    writes[0].dstBinding = 0;
    writes[0].descriptorCount = 1;
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    writes[0].pBufferInfo = &colorBufInfo;
    writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[1].dstSet = cachedDescriptorSet_;
    writes[1].dstBinding = 1;
    writes[1].descriptorCount = 1;
    writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    writes[1].pBufferInfo = &stepsBufInfo;
    vkUpdateDescriptorSets(device_, 2, writes, 0, nullptr);

    vkResetCommandBuffer(commandBuffer_, 0);

    VkCommandBufferBeginInfo beginInfo{};
    beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(commandBuffer_, &beginInfo);

    vkCmdBindPipeline(commandBuffer_, VK_PIPELINE_BIND_POINT_COMPUTE, cachedPipeline_);
    vkCmdBindDescriptorSets(commandBuffer_, VK_PIPELINE_BIND_POINT_COMPUTE, cachedPipelineLayout_, 0, 1,
                             &cachedDescriptorSet_, 0, nullptr);

    PushConstants pc{};
    pc.tileOriginX = tileX1;
    pc.tileOriginY = tileY1;
    pc.tileSizeX = tileW;
    pc.tileSizeY = tileH;
    pc.resolutionX = static_cast<float>(resolutionWidth);
    pc.resolutionY = static_cast<float>(resolutionHeight);
    vkCmdPushConstants(commandBuffer_, cachedPipelineLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(PushConstants),
                        &pc);

    uint32_t groupCountX = (static_cast<uint32_t>(tileW) + 7) / 8;
    uint32_t groupCountY = (static_cast<uint32_t>(tileH) + 7) / 8;
    vkCmdDispatch(commandBuffer_, groupCountX, groupCountY, 1);

    // The compute shader's SSBO writes must complete before the transfer
    // stage reads the same buffers to copy them into staging memory.
    VkBufferMemoryBarrier barriers[2]{};
    barriers[0].sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
    barriers[0].srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    barriers[0].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    barriers[0].srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barriers[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barriers[0].buffer = cachedColorBufferDevice_;
    barriers[0].offset = 0;
    barriers[0].size = colorRange;
    barriers[1] = barriers[0];
    barriers[1].buffer = cachedStepsBufferDevice_;
    barriers[1].size = stepsRange;

    vkCmdPipelineBarrier(commandBuffer_, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0,
                          nullptr, 2, barriers, 0, nullptr);

    VkBufferCopy colorCopy{0, 0, colorRange};
    vkCmdCopyBuffer(commandBuffer_, cachedColorBufferDevice_, cachedColorBufferStaging_, 1, &colorCopy);
    VkBufferCopy stepsCopy{0, 0, stepsRange};
    vkCmdCopyBuffer(commandBuffer_, cachedStepsBufferDevice_, cachedStepsBufferStaging_, 1, &stepsCopy);

    vkEndCommandBuffer(commandBuffer_);

    VkSubmitInfo submitInfo{};
    submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submitInfo.commandBufferCount = 1;
    submitInfo.pCommandBuffers = &commandBuffer_;

    vkQueueSubmit(computeQueue_, 1, &submitInfo, VK_NULL_HANDLE);
    vkQueueWaitIdle(computeQueue_);

    void* colorData = nullptr;
    vkMapMemory(device_, cachedColorMemoryStaging_, 0, colorRange, 0, &colorData);
    void* stepsData = nullptr;
    vkMapMemory(device_, cachedStepsMemoryStaging_, 0, stepsRange, 0, &stepsData);

    result.pixelsRgb.resize(static_cast<size_t>(pixelCount) * 3);
    const float* colorFloats = static_cast<const float*>(colorData);
    for (uint32_t i = 0; i < pixelCount; i++) {
        result.pixelsRgb[i * 3 + 0] = colorFloats[i * 4 + 0];
        result.pixelsRgb[i * 3 + 1] = colorFloats[i * 4 + 1];
        result.pixelsRgb[i * 3 + 2] = colorFloats[i * 4 + 2];
    }

    const int32_t* stepsInts = static_cast<const int32_t*>(stepsData);
    int64_t totalSteps = 0;
    for (uint32_t i = 0; i < pixelCount; i++) {
        totalSteps += stepsInts[i];
    }
    result.totalSteps = totalSteps;

    vkUnmapMemory(device_, cachedColorMemoryStaging_);
    vkUnmapMemory(device_, cachedStepsMemoryStaging_);

    result.ok = true;
    return result;
}
