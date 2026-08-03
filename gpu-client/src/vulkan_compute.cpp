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

    ready_ = true;
}

VulkanComputeRenderer::~VulkanComputeRenderer() {
    if (device_ != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(device_);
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

    SpirvCompileResult spirv = compile_compute_shader_to_spirv(build_compute_shader_source(userGlslSource));
    if (!spirv.ok) {
        result.error = "shader compile failed: " + spirv.error;
        return result;
    }

    VkShaderModuleCreateInfo shaderInfo{};
    shaderInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    shaderInfo.codeSize = spirv.spirv.size() * sizeof(uint32_t);
    shaderInfo.pCode = spirv.spirv.data();

    VkShaderModule shaderModule = VK_NULL_HANDLE;
    if (vkCreateShaderModule(device_, &shaderInfo, nullptr, &shaderModule) != VK_SUCCESS) {
        result.error = "vkCreateShaderModule failed";
        return result;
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

    VkDescriptorSetLayout descriptorSetLayout = VK_NULL_HANDLE;
    if (vkCreateDescriptorSetLayout(device_, &dslInfo, nullptr, &descriptorSetLayout) != VK_SUCCESS) {
        result.error = "vkCreateDescriptorSetLayout failed";
        vkDestroyShaderModule(device_, shaderModule, nullptr);
        return result;
    }

    VkPushConstantRange pushRange{};
    pushRange.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    pushRange.offset = 0;
    pushRange.size = sizeof(PushConstants);

    VkPipelineLayoutCreateInfo layoutInfo{};
    layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layoutInfo.setLayoutCount = 1;
    layoutInfo.pSetLayouts = &descriptorSetLayout;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &pushRange;

    VkPipelineLayout pipelineLayout = VK_NULL_HANDLE;
    if (vkCreatePipelineLayout(device_, &layoutInfo, nullptr, &pipelineLayout) != VK_SUCCESS) {
        result.error = "vkCreatePipelineLayout failed";
        vkDestroyDescriptorSetLayout(device_, descriptorSetLayout, nullptr);
        vkDestroyShaderModule(device_, shaderModule, nullptr);
        return result;
    }

    VkPipelineShaderStageCreateInfo stageInfo{};
    stageInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stageInfo.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    stageInfo.module = shaderModule;
    stageInfo.pName = "main";

    VkComputePipelineCreateInfo pipelineInfo{};
    pipelineInfo.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    pipelineInfo.stage = stageInfo;
    pipelineInfo.layout = pipelineLayout;

    VkPipeline pipeline = VK_NULL_HANDLE;
    if (vkCreateComputePipelines(device_, VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &pipeline) != VK_SUCCESS) {
        result.error = "vkCreateComputePipelines failed (shader compiled, but the pipeline itself was rejected)";
        vkDestroyPipelineLayout(device_, pipelineLayout, nullptr);
        vkDestroyDescriptorSetLayout(device_, descriptorSetLayout, nullptr);
        vkDestroyShaderModule(device_, shaderModule, nullptr);
        return result;
    }

    // Output buffers: host-visible + host-coherent so we can map/read
    // directly without a staging-buffer copy — fine at this data volume (a
    // few KB per tile). A throughput-focused rewrite would use device-local
    // memory plus an explicit copy instead.
    VkDeviceSize colorBufferSize = static_cast<VkDeviceSize>(pixelCount) * sizeof(float) * 4;
    VkDeviceSize stepsBufferSize = static_cast<VkDeviceSize>(pixelCount) * sizeof(int32_t);

    auto createHostBuffer = [&](VkDeviceSize size, VkBuffer& buffer, VkDeviceMemory& memory) -> bool {
        VkBufferCreateInfo bufInfo{};
        bufInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bufInfo.size = size;
        bufInfo.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        bufInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

        if (vkCreateBuffer(device_, &bufInfo, nullptr, &buffer) != VK_SUCCESS) return false;

        VkMemoryRequirements memReq;
        vkGetBufferMemoryRequirements(device_, buffer, &memReq);

        bool found = false;
        uint32_t memTypeIndex = findMemoryType(
            memReq.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, found);
        if (!found) return false;

        VkMemoryAllocateInfo allocInfo{};
        allocInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        allocInfo.allocationSize = memReq.size;
        allocInfo.memoryTypeIndex = memTypeIndex;

        if (vkAllocateMemory(device_, &allocInfo, nullptr, &memory) != VK_SUCCESS) return false;
        if (vkBindBufferMemory(device_, buffer, memory, 0) != VK_SUCCESS) return false;
        return true;
    };

    VkBuffer colorBuffer = VK_NULL_HANDLE, stepsBuffer = VK_NULL_HANDLE;
    VkDeviceMemory colorMemory = VK_NULL_HANDLE, stepsMemory = VK_NULL_HANDLE;

    bool buffersOk = createHostBuffer(colorBufferSize, colorBuffer, colorMemory) &&
                      createHostBuffer(stepsBufferSize, stepsBuffer, stepsMemory);

    if (!buffersOk) {
        result.error = "failed to create/allocate output buffers";
        if (colorBuffer != VK_NULL_HANDLE) vkDestroyBuffer(device_, colorBuffer, nullptr);
        if (colorMemory != VK_NULL_HANDLE) vkFreeMemory(device_, colorMemory, nullptr);
        if (stepsBuffer != VK_NULL_HANDLE) vkDestroyBuffer(device_, stepsBuffer, nullptr);
        if (stepsMemory != VK_NULL_HANDLE) vkFreeMemory(device_, stepsMemory, nullptr);
        vkDestroyPipeline(device_, pipeline, nullptr);
        vkDestroyPipelineLayout(device_, pipelineLayout, nullptr);
        vkDestroyDescriptorSetLayout(device_, descriptorSetLayout, nullptr);
        vkDestroyShaderModule(device_, shaderModule, nullptr);
        return result;
    }

    VkDescriptorPoolSize poolSize{};
    poolSize.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    poolSize.descriptorCount = 2;

    VkDescriptorPoolCreateInfo descPoolInfo{};
    descPoolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    descPoolInfo.maxSets = 1;
    descPoolInfo.poolSizeCount = 1;
    descPoolInfo.pPoolSizes = &poolSize;

    VkDescriptorPool descriptorPool = VK_NULL_HANDLE;
    if (vkCreateDescriptorPool(device_, &descPoolInfo, nullptr, &descriptorPool) != VK_SUCCESS) {
        result.error = "vkCreateDescriptorPool failed";
        vkDestroyBuffer(device_, colorBuffer, nullptr);
        vkFreeMemory(device_, colorMemory, nullptr);
        vkDestroyBuffer(device_, stepsBuffer, nullptr);
        vkFreeMemory(device_, stepsMemory, nullptr);
        vkDestroyPipeline(device_, pipeline, nullptr);
        vkDestroyPipelineLayout(device_, pipelineLayout, nullptr);
        vkDestroyDescriptorSetLayout(device_, descriptorSetLayout, nullptr);
        vkDestroyShaderModule(device_, shaderModule, nullptr);
        return result;
    }

    VkDescriptorSetAllocateInfo dsAllocInfo{};
    dsAllocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    dsAllocInfo.descriptorPool = descriptorPool;
    dsAllocInfo.descriptorSetCount = 1;
    dsAllocInfo.pSetLayouts = &descriptorSetLayout;

    VkDescriptorSet descriptorSet = VK_NULL_HANDLE;
    if (vkAllocateDescriptorSets(device_, &dsAllocInfo, &descriptorSet) != VK_SUCCESS) {
        result.error = "vkAllocateDescriptorSets failed";
        vkDestroyDescriptorPool(device_, descriptorPool, nullptr);
        vkDestroyBuffer(device_, colorBuffer, nullptr);
        vkFreeMemory(device_, colorMemory, nullptr);
        vkDestroyBuffer(device_, stepsBuffer, nullptr);
        vkFreeMemory(device_, stepsMemory, nullptr);
        vkDestroyPipeline(device_, pipeline, nullptr);
        vkDestroyPipelineLayout(device_, pipelineLayout, nullptr);
        vkDestroyDescriptorSetLayout(device_, descriptorSetLayout, nullptr);
        vkDestroyShaderModule(device_, shaderModule, nullptr);
        return result;
    }

    VkDescriptorBufferInfo colorBufInfo{colorBuffer, 0, colorBufferSize};
    VkDescriptorBufferInfo stepsBufInfo{stepsBuffer, 0, stepsBufferSize};

    VkWriteDescriptorSet writes[2]{};
    writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[0].dstSet = descriptorSet;
    writes[0].dstBinding = 0;
    writes[0].descriptorCount = 1;
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    writes[0].pBufferInfo = &colorBufInfo;
    writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[1].dstSet = descriptorSet;
    writes[1].dstBinding = 1;
    writes[1].descriptorCount = 1;
    writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    writes[1].pBufferInfo = &stepsBufInfo;

    vkUpdateDescriptorSets(device_, 2, writes, 0, nullptr);

    VkCommandBufferAllocateInfo cbAllocInfo{};
    cbAllocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cbAllocInfo.commandPool = commandPool_;
    cbAllocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbAllocInfo.commandBufferCount = 1;

    VkCommandBuffer cmd = VK_NULL_HANDLE;
    if (vkAllocateCommandBuffers(device_, &cbAllocInfo, &cmd) != VK_SUCCESS) {
        result.error = "vkAllocateCommandBuffers failed";
        vkDestroyDescriptorPool(device_, descriptorPool, nullptr);
        vkDestroyBuffer(device_, colorBuffer, nullptr);
        vkFreeMemory(device_, colorMemory, nullptr);
        vkDestroyBuffer(device_, stepsBuffer, nullptr);
        vkFreeMemory(device_, stepsMemory, nullptr);
        vkDestroyPipeline(device_, pipeline, nullptr);
        vkDestroyPipelineLayout(device_, pipelineLayout, nullptr);
        vkDestroyDescriptorSetLayout(device_, descriptorSetLayout, nullptr);
        vkDestroyShaderModule(device_, shaderModule, nullptr);
        return result;
    }

    VkCommandBufferBeginInfo beginInfo{};
    beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &beginInfo);

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineLayout, 0, 1, &descriptorSet, 0, nullptr);

    PushConstants pc{};
    pc.tileOriginX = tileX1;
    pc.tileOriginY = tileY1;
    pc.tileSizeX = tileW;
    pc.tileSizeY = tileH;
    pc.resolutionX = static_cast<float>(resolutionWidth);
    pc.resolutionY = static_cast<float>(resolutionHeight);
    vkCmdPushConstants(cmd, pipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(PushConstants), &pc);

    uint32_t groupCountX = (static_cast<uint32_t>(tileW) + 7) / 8;
    uint32_t groupCountY = (static_cast<uint32_t>(tileH) + 7) / 8;
    vkCmdDispatch(cmd, groupCountX, groupCountY, 1);

    vkEndCommandBuffer(cmd);

    VkSubmitInfo submitInfo{};
    submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submitInfo.commandBufferCount = 1;
    submitInfo.pCommandBuffers = &cmd;

    vkQueueSubmit(computeQueue_, 1, &submitInfo, VK_NULL_HANDLE);
    vkQueueWaitIdle(computeQueue_);

    void* colorData = nullptr;
    vkMapMemory(device_, colorMemory, 0, colorBufferSize, 0, &colorData);
    void* stepsData = nullptr;
    vkMapMemory(device_, stepsMemory, 0, stepsBufferSize, 0, &stepsData);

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

    vkUnmapMemory(device_, colorMemory);
    vkUnmapMemory(device_, stepsMemory);

    vkFreeCommandBuffers(device_, commandPool_, 1, &cmd);
    vkDestroyDescriptorPool(device_, descriptorPool, nullptr);
    vkDestroyBuffer(device_, colorBuffer, nullptr);
    vkFreeMemory(device_, colorMemory, nullptr);
    vkDestroyBuffer(device_, stepsBuffer, nullptr);
    vkFreeMemory(device_, stepsMemory, nullptr);
    vkDestroyPipeline(device_, pipeline, nullptr);
    vkDestroyPipelineLayout(device_, pipelineLayout, nullptr);
    vkDestroyDescriptorSetLayout(device_, descriptorSetLayout, nullptr);
    vkDestroyShaderModule(device_, shaderModule, nullptr);

    result.ok = true;
    return result;
}
