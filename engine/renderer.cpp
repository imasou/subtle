#include "renderer.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

#include <algorithm>
#include <bit>
#include <cstring>
#include <stdexcept>

namespace {

constexpr uint32_t meshVert[] =
#include "mesh.vert.inc"
    ;
constexpr uint32_t meshFrag[] =
#include "mesh.frag.inc"
    ;
constexpr uint32_t spriteVert[] =
#include "sprite.vert.inc"
    ;
constexpr uint32_t spriteFrag[] =
#include "sprite.frag.inc"
    ;

constexpr uint32_t maxTextures = 4096;
constexpr VkFormat depthFormat = VK_FORMAT_D32_SFLOAT;
constexpr VkDeviceSize spriteOffset = 256; // Globals sit in front of the sprites

struct MeshPush {
    glm::mat4 model;
    glm::vec4 color;
    VkDeviceAddress globals, vertices, bones; // bones may be 0
    uint32_t texture;
};
struct SpritePush {
    VkDeviceAddress globals, sprites;
};
static_assert(sizeof(MeshPush) <= 128, "128 bytes is all Vulkan guarantees for push constants");
static_assert(sizeof(Vertex) == 40 && sizeof(Sprite) == 56 && sizeof(Globals) == 88, "must match common.glsl");

void check(VkResult result, const char* what) {
    if (result < 0) throw std::runtime_error(std::string(what) + " failed (VkResult " + std::to_string(result) + ")");
}

// shortcut: full pipeline barriers, narrow the stages if GPU profiling shows stalls
void transition(VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkImageLayout to,
                VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT, uint32_t mip = 0,
                uint32_t mipCount = VK_REMAINING_MIP_LEVELS) {
    VkImageMemoryBarrier2 barrier{
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
        .oldLayout = from,
        .newLayout = to,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = image,
        .subresourceRange = {aspect, mip, mipCount, 0, 1},
    };
    VkDependencyInfo info{
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &barrier};
    vkCmdPipelineBarrier2(cmd, &info);
}

} // namespace

Renderer::Renderer(SDL_Window* window) : window(window) {
    createDevice();
    createDescriptors();

    VkCommandPoolCreateInfo poolInfo{.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                     .flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT,
                                     .queueFamilyIndex = queueFamily};
    check(vkCreateCommandPool(device, &poolInfo, nullptr, &uploadPool), "vkCreateCommandPool");
    for (Frame& frame : frames) {
        check(vkCreateCommandPool(device, &poolInfo, nullptr, &frame.pool), "vkCreateCommandPool");
        VkCommandBufferAllocateInfo cmdInfo{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                            .commandPool = frame.pool,
                                            .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                            .commandBufferCount = 1};
        check(vkAllocateCommandBuffers(device, &cmdInfo, &frame.cmd), "vkAllocateCommandBuffers");
        VkSemaphoreCreateInfo semaphoreInfo{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        check(vkCreateSemaphore(device, &semaphoreInfo, nullptr, &frame.acquired), "vkCreateSemaphore");
        VkFenceCreateInfo fenceInfo{.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
                                    .flags = VK_FENCE_CREATE_SIGNALED_BIT};
        check(vkCreateFence(device, &fenceInfo, nullptr, &frame.done), "vkCreateFence");
    }

    uint32_t count = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(gpu, surface, &count, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(count);
    check(vkGetPhysicalDeviceSurfaceFormatsKHR(gpu, surface, &count, formats.data()), "surface formats");
    auto srgb = std::ranges::find_if(formats, [](VkSurfaceFormatKHR f) {
        return (f.format == VK_FORMAT_B8G8R8A8_SRGB || f.format == VK_FORMAT_R8G8B8A8_SRGB) &&
               f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    });
    if (srgb == formats.end()) throw std::runtime_error("No sRGB swapchain format available");
    surfaceFormat = *srgb;

    meshPipeline = createPipeline(meshVert, meshFrag, false);
    spritePipeline = createPipeline(spriteVert, spriteFrag, true);
}

Renderer::~Renderer() {
    vkDeviceWaitIdle(device);
    for (Mesh& mesh : meshes) {
        destroyBuffer(mesh.vertices);
        destroyBuffer(mesh.indices);
    }
    for (Image& texture : textures) destroyImage(texture);
    for (Frame& frame : frames) {
        destroyBuffer(frame.data);
        vkDestroyFence(device, frame.done, nullptr);
        vkDestroySemaphore(device, frame.acquired, nullptr);
        vkDestroyCommandPool(device, frame.pool, nullptr);
    }
    vkDestroyCommandPool(device, uploadPool, nullptr);
    vkDestroyPipeline(device, meshPipeline, nullptr);
    vkDestroyPipeline(device, spritePipeline, nullptr);
    vkDestroyPipelineLayout(device, pipelineLayout, nullptr);
    vkDestroyDescriptorPool(device, descriptorPool, nullptr);
    vkDestroyDescriptorSetLayout(device, setLayout, nullptr);
    vkDestroySampler(device, smoothSampler, nullptr);
    vkDestroySampler(device, pixelSampler, nullptr);
    destroySwapchainViews();
    vkDestroySwapchainKHR(device, swapchain, nullptr);
    vmaDestroyAllocator(allocator);
    vkDestroyDevice(device, nullptr);
    SDL_Vulkan_DestroySurface(instance, surface, nullptr);
    vkDestroyInstance(instance, nullptr);
}

void Renderer::createDevice() {
    VkApplicationInfo app{
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .pEngineName = "subtle", .apiVersion = VK_API_VERSION_1_3};
    VkInstanceCreateInfo instanceInfo{.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    instanceInfo.ppEnabledExtensionNames = SDL_Vulkan_GetInstanceExtensions(&instanceInfo.enabledExtensionCount);
#ifndef NDEBUG
    const char* validation = "VK_LAYER_KHRONOS_validation";
    uint32_t layerCount = 0;
    vkEnumerateInstanceLayerProperties(&layerCount, nullptr);
    std::vector<VkLayerProperties> layers(layerCount);
    vkEnumerateInstanceLayerProperties(&layerCount, layers.data());
    if (std::ranges::any_of(layers, [&](auto& l) { return !strcmp(l.layerName, validation); })) {
        instanceInfo.enabledLayerCount = 1;
        instanceInfo.ppEnabledLayerNames = &validation;
    }
#endif
    check(vkCreateInstance(&instanceInfo, nullptr, &instance), "vkCreateInstance");
    if (!SDL_Vulkan_CreateSurface(window, instance, nullptr, &surface)) throw std::runtime_error(SDL_GetError());

    uint32_t gpuCount = 0;
    vkEnumeratePhysicalDevices(instance, &gpuCount, nullptr);
    std::vector<VkPhysicalDevice> gpus(gpuCount);
    vkEnumeratePhysicalDevices(instance, &gpuCount, gpus.data());
    int best = -1; // a graphics card first, a software driver last
    for (VkPhysicalDevice candidate : gpus) {
        VkPhysicalDeviceProperties properties;
        vkGetPhysicalDeviceProperties(candidate, &properties);
        if (properties.apiVersion < VK_API_VERSION_1_3) continue;
        int rank = properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU     ? 3
                   : properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 2
                   : properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU            ? 0
                                                                                     : 1;
        if (rank <= best) continue;

        uint32_t familyCount = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(candidate, &familyCount, nullptr);
        std::vector<VkQueueFamilyProperties> families(familyCount);
        vkGetPhysicalDeviceQueueFamilyProperties(candidate, &familyCount, families.data());
        for (uint32_t i = 0; i < familyCount; i++) {
            VkBool32 canPresent = false;
            vkGetPhysicalDeviceSurfaceSupportKHR(candidate, i, surface, &canPresent);
            if (canPresent && (families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) {
                gpu = candidate;
                queueFamily = i;
                best = rank;
                break;
            }
        }
    }
    if (!gpu) throw std::runtime_error("No GPU with Vulkan 1.3 can draw to this window");

    VkPhysicalDeviceVulkan13Features features13{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
                                                .shaderDemoteToHelperInvocation = true, // `discard`
                                                .synchronization2 = true,
                                                .dynamicRendering = true};
    VkPhysicalDeviceVulkan12Features features12{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
                                                .pNext = &features13,
                                                .shaderSampledImageArrayNonUniformIndexing = true,
                                                .descriptorBindingSampledImageUpdateAfterBind = true,
                                                .descriptorBindingUpdateUnusedWhilePending = true,
                                                .descriptorBindingPartiallyBound = true,
                                                .runtimeDescriptorArray = true,
                                                .scalarBlockLayout = true,
                                                .bufferDeviceAddress = true};
    VkPhysicalDeviceFeatures2 features{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
                                       .pNext = &features12,
                                       .features = {.samplerAnisotropy = true,
                                                    .shaderSampledImageArrayDynamicIndexing = true}};
    float priority = 1;
    VkDeviceQueueCreateInfo queueInfo{.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                      .queueFamilyIndex = queueFamily,
                                      .queueCount = 1,
                                      .pQueuePriorities = &priority};
    const char* extension = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    VkDeviceCreateInfo deviceInfo{.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                  .pNext = &features,
                                  .queueCreateInfoCount = 1,
                                  .pQueueCreateInfos = &queueInfo,
                                  .enabledExtensionCount = 1,
                                  .ppEnabledExtensionNames = &extension};
    check(vkCreateDevice(gpu, &deviceInfo, nullptr, &device), "vkCreateDevice");
    vkGetDeviceQueue(device, queueFamily, 0, &queue);

    VmaAllocatorCreateInfo allocatorInfo{.flags = VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT,
                                         .physicalDevice = gpu,
                                         .device = device,
                                         .instance = instance,
                                         .vulkanApiVersion = VK_API_VERSION_1_3};
    check(vmaCreateAllocator(&allocatorInfo, &allocator), "vmaCreateAllocator");
}

// One descriptor set holds every texture; shaders pick one by index.
void Renderer::createDescriptors() {
    VkDescriptorSetLayoutBinding binding{.binding = 0,
                                         .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                         .descriptorCount = maxTextures,
                                         .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT};
    VkDescriptorBindingFlags bindingFlags = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT |
                                            VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT |
                                            VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT;
    VkDescriptorSetLayoutBindingFlagsCreateInfo flagsInfo{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO,
        .bindingCount = 1,
        .pBindingFlags = &bindingFlags};
    VkDescriptorSetLayoutCreateInfo layoutInfo{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                               .pNext = &flagsInfo,
                                               .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT,
                                               .bindingCount = 1,
                                               .pBindings = &binding};
    check(vkCreateDescriptorSetLayout(device, &layoutInfo, nullptr, &setLayout), "vkCreateDescriptorSetLayout");

    VkDescriptorPoolSize poolSize{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, maxTextures};
    VkDescriptorPoolCreateInfo poolInfo{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                        .flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT,
                                        .maxSets = 1,
                                        .poolSizeCount = 1,
                                        .pPoolSizes = &poolSize};
    check(vkCreateDescriptorPool(device, &poolInfo, nullptr, &descriptorPool), "vkCreateDescriptorPool");
    VkDescriptorSetAllocateInfo setInfo{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                        .descriptorPool = descriptorPool,
                                        .descriptorSetCount = 1,
                                        .pSetLayouts = &setLayout};
    check(vkAllocateDescriptorSets(device, &setInfo, &textureSet), "vkAllocateDescriptorSets");

    VkPushConstantRange range{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(MeshPush)};
    VkPipelineLayoutCreateInfo pipelineInfo{.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                            .setLayoutCount = 1,
                                            .pSetLayouts = &setLayout,
                                            .pushConstantRangeCount = 1,
                                            .pPushConstantRanges = &range};
    check(vkCreatePipelineLayout(device, &pipelineInfo, nullptr, &pipelineLayout), "vkCreatePipelineLayout");

    VkPhysicalDeviceProperties properties;
    vkGetPhysicalDeviceProperties(gpu, &properties);
    VkSamplerCreateInfo samplerInfo{.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
                                    .magFilter = VK_FILTER_LINEAR,
                                    .minFilter = VK_FILTER_LINEAR,
                                    .mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR,
                                    .anisotropyEnable = true,
                                    .maxAnisotropy = std::min(8.f, properties.limits.maxSamplerAnisotropy),
                                    .maxLod = VK_LOD_CLAMP_NONE};
    check(vkCreateSampler(device, &samplerInfo, nullptr, &smoothSampler), "vkCreateSampler");
    samplerInfo.magFilter = samplerInfo.minFilter = VK_FILTER_NEAREST;
    samplerInfo.anisotropyEnable = false;
    check(vkCreateSampler(device, &samplerInfo, nullptr, &pixelSampler), "vkCreateSampler");
}

VkPipeline Renderer::createPipeline(std::span<const uint32_t> vert, std::span<const uint32_t> frag, bool isSprite) {
    auto makeModule = [&](std::span<const uint32_t> code) {
        VkShaderModuleCreateInfo info{.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                      .codeSize = code.size_bytes(),
                                      .pCode = code.data()};
        VkShaderModule module;
        check(vkCreateShaderModule(device, &info, nullptr, &module), "vkCreateShaderModule");
        return module;
    };
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0] = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                 .stage = VK_SHADER_STAGE_VERTEX_BIT,
                 .module = makeModule(vert),
                 .pName = "main"};
    stages[1] = stages[0];
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = makeModule(frag);

    VkPipelineRenderingCreateInfo rendering{.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
                                            .colorAttachmentCount = 1,
                                            .pColorAttachmentFormats = &surfaceFormat.format,
                                            .depthAttachmentFormat = depthFormat};
    VkPipelineVertexInputStateCreateInfo vertexInput{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo assembly{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkPipelineViewportStateCreateInfo viewport{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
    // No culling, so mirrored transforms and single-sided planes just work.
    VkPipelineRasterizationStateCreateInfo raster{.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                  .cullMode = VK_CULL_MODE_NONE,
                                                  .lineWidth = 1};
    VkPipelineMultisampleStateCreateInfo multisample{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    VkPipelineDepthStencilStateCreateInfo depthStencil{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
        .depthTestEnable = !isSprite,
        .depthWriteEnable = !isSprite,
        .depthCompareOp = VK_COMPARE_OP_LESS};
    VkPipelineColorBlendAttachmentState blendAttachment{
        .blendEnable = isSprite,
        .srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA,
        .dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
        .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE,
        .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
        .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT |
                          VK_COLOR_COMPONENT_A_BIT};
    VkPipelineColorBlendStateCreateInfo blend{.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                              .attachmentCount = 1,
                                              .pAttachments = &blendAttachment};
    VkDynamicState dynamics[]{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic{.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
                                             .dynamicStateCount = 2,
                                             .pDynamicStates = dynamics};
    VkGraphicsPipelineCreateInfo info{.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                      .pNext = &rendering,
                                      .stageCount = 2,
                                      .pStages = stages,
                                      .pVertexInputState = &vertexInput,
                                      .pInputAssemblyState = &assembly,
                                      .pViewportState = &viewport,
                                      .pRasterizationState = &raster,
                                      .pMultisampleState = &multisample,
                                      .pDepthStencilState = &depthStencil,
                                      .pColorBlendState = &blend,
                                      .pDynamicState = &dynamic,
                                      .layout = pipelineLayout};
    VkPipeline pipeline;
    check(vkCreateGraphicsPipelines(device, nullptr, 1, &info, nullptr, &pipeline), "vkCreateGraphicsPipelines");
    for (auto& stage : stages) vkDestroyShaderModule(device, stage.module, nullptr);
    return pipeline;
}

void Renderer::destroySwapchainViews() {
    for (VkImageView view : swapViews) vkDestroyImageView(device, view, nullptr);
    for (VkSemaphore semaphore : rendered) vkDestroySemaphore(device, semaphore, nullptr);
    swapViews.clear();
    rendered.clear();
    destroyImage(depth);
}

bool Renderer::createSwapchain(int width, int height) {
    vkDeviceWaitIdle(device);
    VkSurfaceCapabilitiesKHR caps;
    check(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu, surface, &caps), "surface capabilities");
    VkExtent2D size = caps.currentExtent;
    if (size.width == UINT32_MAX) // Wayland: the swapchain decides the size
        size = {std::clamp(uint32_t(width), caps.minImageExtent.width, caps.maxImageExtent.width),
                std::clamp(uint32_t(height), caps.minImageExtent.height, caps.maxImageExtent.height)};
    if (size.width == 0 || size.height == 0) return false;

    uint32_t imageCount = caps.minImageCount + 1;
    if (caps.maxImageCount) imageCount = std::min(imageCount, caps.maxImageCount);
    canScreenshot = caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    VkImageUsageFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (canScreenshot) usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    auto alpha = caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR ? VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR
                                                                                  : VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
    VkSwapchainKHR old = swapchain;
    VkSwapchainCreateInfoKHR info{.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
                                  .surface = surface,
                                  .minImageCount = imageCount,
                                  .imageFormat = surfaceFormat.format,
                                  .imageColorSpace = surfaceFormat.colorSpace,
                                  .imageExtent = size,
                                  .imageArrayLayers = 1,
                                  .imageUsage = usage,
                                  .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
                                  .preTransform = caps.currentTransform,
                                  .compositeAlpha = alpha,
                                  .presentMode = VK_PRESENT_MODE_FIFO_KHR, // vsync
                                  .clipped = true,
                                  .oldSwapchain = old};
    check(vkCreateSwapchainKHR(device, &info, nullptr, &swapchain), "vkCreateSwapchainKHR");
    destroySwapchainViews();
    vkDestroySwapchainKHR(device, old, nullptr);
    extent = size;
    requestedSize = {width, height};

    vkGetSwapchainImagesKHR(device, swapchain, &imageCount, nullptr);
    swapImages.resize(imageCount);
    check(vkGetSwapchainImagesKHR(device, swapchain, &imageCount, swapImages.data()), "vkGetSwapchainImagesKHR");
    for (VkImage image : swapImages) {
        VkImageViewCreateInfo viewInfo{.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                       .image = image,
                                       .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                       .format = surfaceFormat.format,
                                       .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        check(vkCreateImageView(device, &viewInfo, nullptr, &swapViews.emplace_back()), "vkCreateImageView");
        VkSemaphoreCreateInfo semaphoreInfo{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        check(vkCreateSemaphore(device, &semaphoreInfo, nullptr, &rendered.emplace_back()), "vkCreateSemaphore");
    }
    depth = createImage(depthFormat, extent.width, extent.height, 1, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                        VK_IMAGE_ASPECT_DEPTH_BIT);
    return true;
}

Renderer::Buffer Renderer::createBuffer(VkDeviceSize size, VkBufferUsageFlags usage, VmaAllocationCreateFlags flags) {
    VkBufferCreateInfo info{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = usage};
    VmaAllocationCreateInfo allocInfo{.flags = flags, .usage = VMA_MEMORY_USAGE_AUTO};
    Buffer buffer{.size = size};
    VmaAllocationInfo result;
    check(vmaCreateBuffer(allocator, &info, &allocInfo, &buffer.handle, &buffer.allocation, &result),
          "vmaCreateBuffer");
    buffer.mapped = result.pMappedData;
    if (usage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT) {
        VkBufferDeviceAddressInfo addressInfo{.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO,
                                              .buffer = buffer.handle};
        buffer.address = vkGetBufferDeviceAddress(device, &addressInfo);
    }
    return buffer;
}

void Renderer::destroyBuffer(Buffer& buffer) {
    vmaDestroyBuffer(allocator, buffer.handle, buffer.allocation);
    buffer = {};
}

Renderer::Image Renderer::createImage(VkFormat format, uint32_t width, uint32_t height, uint32_t mips,
                                      VkImageUsageFlags usage, VkImageAspectFlags aspect) {
    VkImageCreateInfo info{.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                           .imageType = VK_IMAGE_TYPE_2D,
                           .format = format,
                           .extent = {width, height, 1},
                           .mipLevels = mips,
                           .arrayLayers = 1,
                           .samples = VK_SAMPLE_COUNT_1_BIT,
                           .usage = usage};
    VmaAllocationCreateInfo allocInfo{.usage = VMA_MEMORY_USAGE_AUTO};
    Image image;
    check(vmaCreateImage(allocator, &info, &allocInfo, &image.handle, &image.allocation, nullptr), "vmaCreateImage");
    VkImageViewCreateInfo viewInfo{.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                   .image = image.handle,
                                   .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                   .format = format,
                                   .subresourceRange = {aspect, 0, mips, 0, 1}};
    check(vkCreateImageView(device, &viewInfo, nullptr, &image.view), "vkCreateImageView");
    return image;
}

void Renderer::destroyImage(Image& image) {
    vkDestroyImageView(device, image.view, nullptr);
    vmaDestroyImage(allocator, image.handle, image.allocation);
    image = {};
}

// shortcut: waits for the GPU on every upload, batch them if loading during play stutters
template <class F> void Renderer::submitNow(F&& record) {
    VkCommandBufferAllocateInfo allocInfo{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                          .commandPool = uploadPool,
                                          .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                          .commandBufferCount = 1};
    VkCommandBuffer cmd;
    check(vkAllocateCommandBuffers(device, &allocInfo, &cmd), "vkAllocateCommandBuffers");
    VkCommandBufferBeginInfo begin{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                   .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    check(vkBeginCommandBuffer(cmd, &begin), "vkBeginCommandBuffer");
    record(cmd);
    check(vkEndCommandBuffer(cmd), "vkEndCommandBuffer");
    VkCommandBufferSubmitInfo cmdInfo{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = cmd};
    VkSubmitInfo2 submit{
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2, .commandBufferInfoCount = 1, .pCommandBufferInfos = &cmdInfo};
    check(vkQueueSubmit2(queue, 1, &submit, nullptr), "vkQueueSubmit2");
    check(vkQueueWaitIdle(queue), "vkQueueWaitIdle");
    vkFreeCommandBuffers(device, uploadPool, 1, &cmd);
}

Renderer::Buffer Renderer::uploadBuffer(const void* data, VkDeviceSize size, VkBufferUsageFlags usage) {
    Buffer staging =
        createBuffer(size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT);
    check(vmaCopyMemoryToAllocation(allocator, data, staging.allocation, 0, size), "upload");
    Buffer buffer = createBuffer(size, usage | VK_BUFFER_USAGE_TRANSFER_DST_BIT, 0);
    submitNow([&](VkCommandBuffer cmd) {
        VkBufferCopy copy{.size = size};
        vkCmdCopyBuffer(cmd, staging.handle, buffer.handle, 1, &copy);
        // Makes the copy visible to the draws that read the buffer later.
        VkMemoryBarrier2 barrier{.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                                 .srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                                 .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                 .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                 .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT};
        VkDependencyInfo dependency{
            .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &barrier};
        vkCmdPipelineBarrier2(cmd, &dependency);
    });
    destroyBuffer(staging);
    return buffer;
}

uint32_t Renderer::createMesh(std::span<const Vertex> vertices, std::span<const uint32_t> indices) {
    meshes.push_back({
        .vertices = uploadBuffer(vertices.data(), vertices.size_bytes(),
                                 VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT),
        .indices = uploadBuffer(indices.data(), indices.size_bytes(), VK_BUFFER_USAGE_INDEX_BUFFER_BIT),
        .indexCount = uint32_t(indices.size()),
    });
    return uint32_t(meshes.size() - 1);
}

uint32_t Renderer::createTexture(const void* rgba, uint32_t width, uint32_t height, bool pixelated) {
    if (textures.size() == maxTextures) throw std::runtime_error("Too many textures");
    uint32_t mips = pixelated ? 1 : uint32_t(std::bit_width(std::max(width, height)));
    VkDeviceSize size = VkDeviceSize(width) * height * 4;
    Buffer staging =
        createBuffer(size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT);
    check(vmaCopyMemoryToAllocation(allocator, rgba, staging.allocation, 0, size), "upload");
    Image image = createImage(
        VK_FORMAT_R8G8B8A8_SRGB, width, height, mips,
        VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
        VK_IMAGE_ASPECT_COLOR_BIT);

    submitNow([&](VkCommandBuffer cmd) {
        constexpr auto color = VK_IMAGE_ASPECT_COLOR_BIT;
        constexpr auto src = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        transition(cmd, image.handle, VK_IMAGE_LAYOUT_UNDEFINED, dst);
        VkBufferImageCopy copy{.imageSubresource = {color, 0, 0, 1}, .imageExtent = {width, height, 1}};
        vkCmdCopyBufferToImage(cmd, staging.handle, image.handle, dst, 1, &copy);
        // Each mip level is a half-size blit of the one above it.
        for (uint32_t mip = 1; mip < mips; mip++) {
            transition(cmd, image.handle, dst, src, color, mip - 1, 1);
            auto corner = [&](uint32_t level) {
                return VkOffset3D{int32_t(std::max(width >> level, 1u)), int32_t(std::max(height >> level, 1u)), 1};
            };
            VkImageBlit blit{.srcSubresource = {color, mip - 1, 0, 1},
                             .srcOffsets = {{}, corner(mip - 1)},
                             .dstSubresource = {color, mip, 0, 1},
                             .dstOffsets = {{}, corner(mip)}};
            vkCmdBlitImage(cmd, image.handle, src, image.handle, dst, 1, &blit, VK_FILTER_LINEAR);
        }
        if (mips > 1)
            transition(cmd, image.handle, src, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, color, 0, mips - 1);
        transition(cmd, image.handle, dst, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, color, mips - 1, 1);
    });
    destroyBuffer(staging);

    uint32_t index = uint32_t(textures.size());
    textures.push_back(image);
    VkDescriptorImageInfo imageInfo{pixelated ? pixelSampler : smoothSampler, image.view,
                                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet write{.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                               .dstSet = textureSet,
                               .dstArrayElement = index,
                               .descriptorCount = 1,
                               .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                               .pImageInfo = &imageInfo};
    vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
    return index;
}

bool Renderer::draw(Globals globals, glm::vec3 background, std::span<const MeshDraw> meshDraws,
                    std::span<const glm::mat4> bones, std::span<const Sprite> sprites, const std::string& screenshotPath) {
    int width = 0, height = 0;
    SDL_GetWindowSizeInPixels(window, &width, &height);
    bool ready = width > 0 && height > 0;
    if (ready && requestedSize != glm::ivec2(width, height)) ready = createSwapchain(width, height);
    if (!ready) {
        SDL_Delay(10); // nothing to show, and no vsync to slow the loop down
        return false;
    }

    Frame& frame = frames[frameIndex];
    check(vkWaitForFences(device, 1, &frame.done, true, UINT64_MAX), "vkWaitForFences");
    uint32_t imageIndex;
    VkResult acquired = vkAcquireNextImageKHR(device, swapchain, UINT64_MAX, frame.acquired, nullptr, &imageIndex);
    if (acquired == VK_ERROR_OUT_OF_DATE_KHR) {
        requestedSize = {};
        return false;
    }
    check(acquired, "vkAcquireNextImageKHR");
    check(vkResetFences(device, 1, &frame.done), "vkResetFences");

    VkDeviceSize boneOffset = spriteOffset + sprites.size_bytes(), dataSize = boneOffset + bones.size_bytes();
    if (frame.data.size < dataSize) {
        destroyBuffer(frame.data);
        frame.data = createBuffer(std::max<VkDeviceSize>(dataSize * 2, 64 * 1024),
                                  VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                                  VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
                                      VMA_ALLOCATION_CREATE_MAPPED_BIT);
    }
    globals.screen = {extent.width, extent.height};
    memcpy(frame.data.mapped, &globals, sizeof globals);
    if (!sprites.empty())
        memcpy(static_cast<char*>(frame.data.mapped) + spriteOffset, sprites.data(), sprites.size_bytes());
    if (!bones.empty())
        memcpy(static_cast<char*>(frame.data.mapped) + boneOffset, bones.data(), bones.size_bytes());
    check(vmaFlushAllocation(allocator, frame.data.allocation, 0, dataSize), "vmaFlushAllocation");

    VkCommandBuffer cmd = frame.cmd;
    check(vkResetCommandPool(device, frame.pool, 0), "vkResetCommandPool");
    VkCommandBufferBeginInfo begin{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                   .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    check(vkBeginCommandBuffer(cmd, &begin), "vkBeginCommandBuffer");
    VkImage target = swapImages[imageIndex];
    transition(cmd, target, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    transition(cmd, depth.handle, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
               VK_IMAGE_ASPECT_DEPTH_BIT);

    VkRenderingAttachmentInfo colorAttachment{
        .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
        .imageView = swapViews[imageIndex],
        .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        .clearValue = {.color = {.float32 = {background.r, background.g, background.b, 1}}}};
    VkRenderingAttachmentInfo depthAttachment{.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                              .imageView = depth.view,
                                              .imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
                                              .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
                                              .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
                                              .clearValue = {.depthStencil = {1, 0}}};
    VkRenderingInfo rendering{.sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                              .renderArea = {{}, extent},
                              .layerCount = 1,
                              .colorAttachmentCount = 1,
                              .pColorAttachments = &colorAttachment,
                              .pDepthAttachment = &depthAttachment};
    vkCmdBeginRendering(cmd, &rendering);
    // Negative height flips Vulkan's y-down clip space to the usual y-up.
    VkViewport viewport{0, float(extent.height), float(extent.width), -float(extent.height), 0, 1};
    VkRect2D scissor{{}, extent};
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &scissor);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout, 0, 1, &textureSet, 0, nullptr);

    constexpr VkShaderStageFlags pushStages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    // shortcut: one draw call per mesh, switch to instancing past roughly ten thousand visible objects
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, meshPipeline);
    for (const MeshDraw& draw : meshDraws) {
        const Mesh& mesh = meshes[draw.mesh];
        VkDeviceAddress skin = draw.firstBone == UINT32_MAX
                                   ? 0 : frame.data.address + boneOffset + draw.firstBone * sizeof(glm::mat4);
        MeshPush push{draw.transform, draw.color, frame.data.address, mesh.vertices.address, skin, draw.texture};
        vkCmdPushConstants(cmd, pipelineLayout, pushStages, 0, sizeof push, &push);
        vkCmdBindIndexBuffer(cmd, mesh.indices.handle, 0, VK_INDEX_TYPE_UINT32);
        vkCmdDrawIndexed(cmd, mesh.indexCount, 1, 0, 0, 0);
    }
    if (!sprites.empty()) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, spritePipeline);
        SpritePush push{frame.data.address, frame.data.address + spriteOffset};
        vkCmdPushConstants(cmd, pipelineLayout, pushStages, 0, sizeof push, &push);
        vkCmdDraw(cmd, 6, uint32_t(sprites.size()), 0, 0);
    }
    vkCmdEndRendering(cmd);

    VkImageLayout layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    Buffer pixels;
    if (!screenshotPath.empty() && canScreenshot) {
        pixels = createBuffer(VkDeviceSize(extent.width) * extent.height * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                              VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT);
        transition(cmd, target, layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        VkBufferImageCopy copy{.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                               .imageExtent = {extent.width, extent.height, 1}};
        vkCmdCopyImageToBuffer(cmd, target, layout, pixels.handle, 1, &copy);
    }
    transition(cmd, target, layout, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    check(vkEndCommandBuffer(cmd), "vkEndCommandBuffer");

    VkSemaphoreSubmitInfo wait{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
                               .semaphore = frame.acquired,
                               .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT};
    VkSemaphoreSubmitInfo signal = wait;
    signal.semaphore = rendered[imageIndex];
    VkCommandBufferSubmitInfo cmdInfo{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, .commandBuffer = cmd};
    VkSubmitInfo2 submit{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
                         .waitSemaphoreInfoCount = 1,
                         .pWaitSemaphoreInfos = &wait,
                         .commandBufferInfoCount = 1,
                         .pCommandBufferInfos = &cmdInfo,
                         .signalSemaphoreInfoCount = 1,
                         .pSignalSemaphoreInfos = &signal};
    check(vkQueueSubmit2(queue, 1, &submit, frame.done), "vkQueueSubmit2");
    VkPresentInfoKHR present{.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
                             .waitSemaphoreCount = 1,
                             .pWaitSemaphores = &rendered[imageIndex],
                             .swapchainCount = 1,
                             .pSwapchains = &swapchain,
                             .pImageIndices = &imageIndex};
    VkResult presented = vkQueuePresentKHR(queue, &present);
    if (presented == VK_ERROR_OUT_OF_DATE_KHR)
        requestedSize = {}; // rebuild on the next frame
    else
        check(presented, "vkQueuePresentKHR");
    frameIndex = (frameIndex + 1) % frames.size();

    if (pixels.handle) {
        saveScreenshot(pixels, screenshotPath);
        destroyBuffer(pixels);
    } else if (!screenshotPath.empty()) {
        SDL_Log("Screenshots are not supported on this display");
    }
    return true;
}

void Renderer::saveScreenshot(Buffer& pixels, const std::string& path) {
    check(vkQueueWaitIdle(queue), "vkQueueWaitIdle");
    check(vmaInvalidateAllocation(allocator, pixels.allocation, 0, VK_WHOLE_SIZE), "vmaInvalidateAllocation");
    auto format = surfaceFormat.format == VK_FORMAT_B8G8R8A8_SRGB ? SDL_PIXELFORMAT_BGRA32 : SDL_PIXELFORMAT_RGBA32;
    SDL_Surface* image = SDL_CreateSurfaceFrom(int(extent.width), int(extent.height), format, pixels.mapped,
                                               int(extent.width) * 4);
    if (!image || !SDL_SavePNG(image, path.c_str())) SDL_Log("Screenshot failed: %s", SDL_GetError());
    SDL_DestroySurface(image);
}
