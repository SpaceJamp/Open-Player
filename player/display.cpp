#include "display.h"

#include <SDL3/SDL_vulkan.h>
#include <cuda.h>

#include "imgui.h"
#include "imgui_impl_vulkan.h"
#include "check.h"
#include "scale_shaders.h"  // generated: the resampling shaders as SPIR-V (scale.vert, scale.frag)

#include <algorithm>
#include <cstdio>
#include <cstring>
// CUDA and Vulkan share the frame buffer through an OS handle: a file descriptor on Linux, a Win32 handle on Windows
#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <vulkan/vulkan_win32.h>
static const char* const MEM_EXT = VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME;
static constexpr auto MEM_HANDLE = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
#else
#include <unistd.h>
static const char* const MEM_EXT = VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME;
static constexpr auto MEM_HANDLE = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
#endif

bool Display::init(SDL_Window* win) {
    win_ = win;
    Uint32 n_ext = 0;
    const char* const* exts = SDL_Vulkan_GetInstanceExtensions(&n_ext);
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "Open Player";
    app.apiVersion = VK_API_VERSION_1_1;  // 1.1: device UUIDs and external memory are core
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    ici.enabledExtensionCount = n_ext;
    ici.ppEnabledExtensionNames = exts;
    if (vkCreateInstance(&ici, nullptr, &inst_) != VK_SUCCESS) return fprintf(stderr, "no Vulkan\n"), false;
    if (!SDL_Vulkan_CreateSurface(win, inst_, nullptr, &surf_)) return fprintf(stderr, "%s\n", SDL_GetError()), false;

    int n_cuda = 0;
    cudaGetDeviceCount(&n_cuda);
    uint32_t n = 0;
    vkEnumeratePhysicalDevices(inst_, &n, nullptr);
    std::vector<VkPhysicalDevice> gpus(n);
    vkEnumeratePhysicalDevices(inst_, &n, gpus.data());
    int best_cuda = -1;
    for (VkPhysicalDevice g : gpus) {
        uint32_t nq = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(g, &nq, nullptr);
        std::vector<VkQueueFamilyProperties> qs(nq);
        vkGetPhysicalDeviceQueueFamilyProperties(g, &nq, qs.data());
        int fam = -1;
        for (uint32_t i = 0; i < nq && fam < 0; i++) {
            VkBool32 present = false;
            vkGetPhysicalDeviceSurfaceSupportKHR(g, i, surf_, &present);
            if (present && (qs[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) fam = i;  // graphics queues can blit
        }
        if (fam < 0) continue;
        VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
        VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &id};
        vkGetPhysicalDeviceProperties2(g, &p2);
        int cuda = -1;
        for (int c = 0; c < n_cuda && cuda < 0; c++) {
            CUdevice cd;  // driver API, not cudaGetDeviceProperties: see rtx_vsr.cpp
            CUuuid uuid;
            if (cuDeviceGet(&cd, c) == CUDA_SUCCESS && cuDeviceGetUuid(&uuid, cd) == CUDA_SUCCESS &&
                !memcmp(uuid.bytes, id.deviceUUID, VK_UUID_SIZE))
                cuda = c;
        }
        if (!gpu_ || (cuda >= 0 && best_cuda < 0)) gpu_ = g, qfam_ = fam, best_cuda = cuda;
    }
    if (!gpu_) return fprintf(stderr, "no Vulkan GPU can show this window\n"), false;
    cuda_device_ = std::max(best_cuda, 0);

    uint32_t n_dev_ext = 0;
    vkEnumerateDeviceExtensionProperties(gpu_, nullptr, &n_dev_ext, nullptr);
    std::vector<VkExtensionProperties> avail(n_dev_ext);
    vkEnumerateDeviceExtensionProperties(gpu_, nullptr, &n_dev_ext, avail.data());
    auto has = [&](const char* e) {
        return std::any_of(avail.begin(), avail.end(), [&](auto& a) { return !strcmp(a.extensionName, e); });
    };
    std::vector<const char*> dev_ext{VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    interop_ = best_cuda >= 0 && has(MEM_EXT);
    if (interop_) dev_ext.push_back(MEM_EXT);

    float prio = 1;
    VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = qfam_, qci.queueCount = 1, qci.pQueuePriorities = &prio;
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.queueCreateInfoCount = 1, dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = (uint32_t)dev_ext.size(), dci.ppEnabledExtensionNames = dev_ext.data();
    if (vkCreateDevice(gpu_, &dci, nullptr, &dev_) != VK_SUCCESS) return fprintf(stderr, "vkCreateDevice failed\n"), false;
    vkGetDeviceQueue(dev_, qfam_, 0, &queue_);

    VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, pci.queueFamilyIndex = qfam_;
    vkCreateCommandPool(dev_, &pci, nullptr, &pool_);
    VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cai.commandPool = pool_, cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, cai.commandBufferCount = 1;
    vkAllocateCommandBuffers(dev_, &cai, &cmd_);
    VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    vkCreateFence(dev_, &fci, nullptr, &fence_);
    VkSemaphoreCreateInfo sci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    vkCreateSemaphore(dev_, &sci, nullptr, &acquired_);

    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(gpu_, &props);
    snprintf(gpu_name_, sizeof gpu_name_, "%s", props.deviceName);
    fprintf(stderr, "display: %s, %s\n", props.deviceName,
            interop_ ? "CUDA writes into Vulkan memory directly" : "frames copied through the CPU (no CUDA/Vulkan sharing)");
    return true;
}

uint32_t Display::memory_type(uint32_t bits, VkMemoryPropertyFlags want, VkMemoryPropertyFlags avoid) {
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(gpu_, &mp);
    for (int pass = 0; pass < 2; pass++)  // first try without the flags to avoid, then take any match
        for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
            auto f = mp.memoryTypes[i].propertyFlags;
            if ((bits & (1u << i)) && (f & want) == want && (pass || !(f & avoid))) return i;
        }
    return UINT32_MAX;
}

bool Display::alloc(int max_w, int max_h) {
    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.imageType = VK_IMAGE_TYPE_2D, ii.format = VK_FORMAT_R8G8B8A8_UNORM;
    ii.extent = {(uint32_t)max_w, (uint32_t)max_h, 1}, ii.mipLevels = 1, ii.arrayLayers = 1;
    img_w_ = max_w, img_h_ = max_h;
    ii.samples = VK_SAMPLE_COUNT_1_BIT, ii.tiling = VK_IMAGE_TILING_OPTIMAL;
    ii.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    if (vkCreateImage(dev_, &ii, nullptr, &img_) != VK_SUCCESS) return false;
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(dev_, img_, &req);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size, ai.memoryTypeIndex = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (vkAllocateMemory(dev_, &ai, nullptr, &img_mem_) != VK_SUCCESS) return false;
    vkBindImageMemory(dev_, img_, img_mem_, 0);
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = img_, vi.viewType = VK_IMAGE_VIEW_TYPE_2D, vi.format = VK_FORMAT_R8G8B8A8_UNORM;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (vkCreateImageView(dev_, &vi, nullptr, &img_view_) != VK_SUCCESS) return false;
    if (set_) {  // --check allocates without drawing
        VkDescriptorImageInfo di{sampler_, img_view_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet wr{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        wr.dstSet = set_, wr.descriptorCount = 1, wr.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        wr.pImageInfo = &di;
        vkUpdateDescriptorSets(dev_, 1, &wr, 0, nullptr);
    }

    VkDeviceSize size = (VkDeviceSize)max_w * max_h * 4;
    auto make_buffer = [&](bool exported) {
        VkExternalMemoryBufferCreateInfo ebi{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO};
        ebi.handleTypes = MEM_HANDLE;
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, exported ? &ebi : nullptr};
        bi.size = size, bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        if (vkCreateBuffer(dev_, &bi, nullptr, &buf_) != VK_SUCCESS) return false;
        vkGetBufferMemoryRequirements(dev_, buf_, &req);
        VkExportMemoryAllocateInfo emi{VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO};
        emi.handleTypes = MEM_HANDLE;
        VkMemoryAllocateInfo bai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, exported ? &emi : nullptr};
        bai.allocationSize = req.size;
        // fallback: system memory, cached if offered. On WSL the uncached type took 43 ms per 1440p frame to fill
        // from the CPU (340 MB/s); the cached one takes 0.8 ms.
        const auto host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        bai.memoryTypeIndex = memory_type(req.memoryTypeBits, host | VK_MEMORY_PROPERTY_HOST_CACHED_BIT,
                                          VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (bai.memoryTypeIndex == UINT32_MAX)
            bai.memoryTypeIndex = memory_type(req.memoryTypeBits, host, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (exported) bai.memoryTypeIndex = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (bai.memoryTypeIndex == UINT32_MAX || vkAllocateMemory(dev_, &bai, nullptr, &buf_mem_) != VK_SUCCESS)
            return false;
        vkBindBufferMemory(dev_, buf_, buf_mem_, 0);
        if (!exported) {
            if (vkMapMemory(dev_, buf_mem_, 0, size, 0, &host_) != VK_SUCCESS) return false;
            VkPhysicalDeviceMemoryProperties mp;
            vkGetPhysicalDeviceMemoryProperties(gpu_, &mp);
            auto fl = mp.memoryTypes[bai.memoryTypeIndex].propertyFlags;
            fprintf(stderr, "display: frame buffer in memory type %u (%s%s%s)", bai.memoryTypeIndex,
                    fl & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT ? "device-local " : "system ",
                    fl & VK_MEMORY_PROPERTY_HOST_CACHED_BIT ? "cached" : "uncached",
                    fl & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT ? " coherent" : "");
            if (cudaMalloc(&dev_ptr_, size) != cudaSuccess) return false;
            // best: let the GPU write straight into Vulkan's mapped memory (no CPU copy at all)
            registered_ = cudaHostRegister(host_, size, cudaHostRegisterDefault) == cudaSuccess;
            fprintf(stderr, registered_ ? ", GPU writes into it directly\n" : ", copied in by the CPU\n");
            if (registered_) return true;
            cudaGetLastError();
            // else GPU -> CUDA-pinned memory (fast), then a plain memcpy into Vulkan's
            return cudaMallocHost(&pinned_, size) == cudaSuccess;
        }
#ifdef _WIN32
        auto get_handle = (PFN_vkGetMemoryWin32HandleKHR)vkGetDeviceProcAddr(dev_, "vkGetMemoryWin32HandleKHR");
        VkMemoryGetWin32HandleInfoKHR gi{VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR};
        gi.memory = buf_mem_, gi.handleType = MEM_HANDLE;
        HANDLE handle = nullptr;
        if (!get_handle || get_handle(dev_, &gi, &handle) != VK_SUCCESS) return false;
        cudaExternalMemoryHandleDesc hd{};
        hd.type = cudaExternalMemoryHandleTypeOpaqueWin32, hd.handle.win32.handle = handle, hd.size = req.size;
        bool imported = cudaImportExternalMemory(&ext_, &hd) == cudaSuccess;
        CloseHandle(handle);  // unlike an fd, CUDA never takes over a Win32 handle
        if (!imported) return false;
#else
        auto get_fd = (PFN_vkGetMemoryFdKHR)vkGetDeviceProcAddr(dev_, "vkGetMemoryFdKHR");
        VkMemoryGetFdInfoKHR gi{VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR};
        gi.memory = buf_mem_, gi.handleType = MEM_HANDLE;
        int fd = -1;
        if (!get_fd || get_fd(dev_, &gi, &fd) != VK_SUCCESS) return false;
        cudaExternalMemoryHandleDesc hd{};
        hd.type = cudaExternalMemoryHandleTypeOpaqueFd, hd.handle.fd = fd, hd.size = req.size;
        if (cudaImportExternalMemory(&ext_, &hd) != cudaSuccess) return close(fd), false;  // CUDA owns fd on success
#endif
        cudaExternalMemoryBufferDesc bd{};
        bd.size = size;
        return cudaExternalMemoryGetMappedBuffer((void**)&dev_ptr_, ext_, &bd) == cudaSuccess;
    };
    auto drop_buffer = [&] {
        if (ext_) cudaDestroyExternalMemory(ext_), ext_ = nullptr, dev_ptr_ = nullptr;
        vkDestroyBuffer(dev_, buf_, nullptr), vkFreeMemory(dev_, buf_mem_, nullptr);
        buf_ = VK_NULL_HANDLE, buf_mem_ = VK_NULL_HANDLE;
        cudaGetLastError();  // clear the failed import's error so later CUDA calls don't report it
    };
    if (interop_ && !make_buffer(true)) {
        fprintf(stderr, "display: CUDA/Vulkan sharing failed, copying frames through the CPU\n");
        drop_buffer();
        interop_ = false;
    }
    return interop_ || make_buffer(false);
}

bool Display::make_swapchain() {
    vkDeviceWaitIdle(dev_);
    VkSurfaceCapabilitiesKHR caps;
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu_, surf_, &caps);
    extent_ = caps.currentExtent;
    if (extent_.width == UINT32_MAX) {  // the window system lets us choose: use the window's pixel size
        int w, h;
        SDL_GetWindowSizeInPixels(win_, &w, &h);
        extent_ = {std::clamp((uint32_t)w, caps.minImageExtent.width, caps.maxImageExtent.width),
                   std::clamp((uint32_t)h, caps.minImageExtent.height, caps.maxImageExtent.height)};
    }
    if (!extent_.width || !extent_.height) return false;  // minimized

    uint32_t n = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(gpu_, surf_, &n, nullptr);
    std::vector<VkSurfaceFormatKHR> fmts(n);
    vkGetPhysicalDeviceSurfaceFormatsKHR(gpu_, surf_, &n, fmts.data());
    VkSurfaceFormatKHR fmt = fmts[0];
    for (auto f : fmts)  // UNORM, not SRGB: video is already gamma-encoded, so it must be stored as-is
        if (f.format == VK_FORMAT_B8G8R8A8_UNORM || f.format == VK_FORMAT_R8G8B8A8_UNORM) { fmt = f; break; }

    VkSwapchainCreateInfoKHR sci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    sci.surface = surf_;
    sci.minImageCount = caps.maxImageCount ? std::min(caps.minImageCount + 1, caps.maxImageCount) : caps.minImageCount + 1;
    sci.imageFormat = fmt.format, sci.imageColorSpace = fmt.colorSpace, sci.imageExtent = extent_;
    sci.imageArrayLayers = 1, sci.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE, sci.preTransform = caps.currentTransform;
    sci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    for (auto a : {VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR, VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR})
        if (caps.supportedCompositeAlpha & a) { sci.compositeAlpha = a; break; }
    sci.presentMode = VK_PRESENT_MODE_FIFO_KHR;  // vsync; always supported
    sci.clipped = VK_TRUE, sci.oldSwapchain = swap_;
    VkSwapchainKHR fresh;
    if (vkCreateSwapchainKHR(dev_, &sci, nullptr, &fresh) != VK_SUCCESS) return false;
    format_ = fmt.format;
    vkDestroySwapchainKHR(dev_, swap_, nullptr);
    swap_ = fresh;

    vkGetSwapchainImagesKHR(dev_, swap_, &n, nullptr);
    images_.resize(n);
    vkGetSwapchainImagesKHR(dev_, swap_, &n, images_.data());
    for (VkSemaphore s : done_) vkDestroySemaphore(dev_, s, nullptr);
    done_.resize(n);
    VkSemaphoreCreateInfo semi{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    for (auto& s : done_) vkCreateSemaphore(dev_, &semi, nullptr, &s);
    if (pass_) make_framebuffers();
    stale_ = false;
    return true;
}

void Display::make_framebuffers() {
    for (VkFramebuffer f : framebuffers_) vkDestroyFramebuffer(dev_, f, nullptr);
    for (VkImageView v : views_) vkDestroyImageView(dev_, v, nullptr);
    views_.resize(images_.size());
    framebuffers_.resize(images_.size());
    for (size_t i = 0; i < images_.size(); i++) {
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = images_[i], vi.viewType = VK_IMAGE_VIEW_TYPE_2D, vi.format = format_;
        vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCreateImageView(dev_, &vi, nullptr, &views_[i]);
        VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        fi.renderPass = pass_, fi.attachmentCount = 1, fi.pAttachments = &views_[i];
        fi.width = extent_.width, fi.height = extent_.height, fi.layers = 1;
        vkCreateFramebuffer(dev_, &fi, nullptr, &framebuffers_[i]);
    }
}

bool Display::init_drawing() {
    if (stale_ && !make_swapchain()) return false;  // the pass and the pipeline need the swapchain's format
    // classic render pass, not dynamic rendering: WSL's Vulkan driver (dzn) lacks it. It keeps the cleared image
    // (LOAD), draws the frame and the UI, and leaves the image ready to present.
    VkAttachmentDescription att{};
    att.format = format_, att.samples = VK_SAMPLE_COUNT_1_BIT;
    att.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att.initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, att.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sub{};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS, sub.colorAttachmentCount = 1, sub.pColorAttachments = &ref;
    VkRenderPassCreateInfo rpi{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rpi.attachmentCount = 1, rpi.pAttachments = &att, rpi.subpassCount = 1, rpi.pSubpasses = &sub;
    if (vkCreateRenderPass(dev_, &rpi, nullptr, &pass_) != VK_SUCCESS) return pass_ = VK_NULL_HANDLE, false;
    make_framebuffers();

    VkSamplerCreateInfo smi{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    smi.magFilter = smi.minFilter = VK_FILTER_LINEAR, smi.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    smi.addressModeU = smi.addressModeV = smi.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    VkDescriptorSetLayoutBinding bind{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT};
    VkDescriptorSetLayoutCreateInfo dli{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    dli.bindingCount = 1, dli.pBindings = &bind;
    VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1};
    VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dpi.maxSets = 1, dpi.poolSizeCount = 1, dpi.pPoolSizes = &ps;
    VkPushConstantRange push{VK_SHADER_STAGE_FRAGMENT_BIT, 0, 8 * sizeof(float)};  // scale.frag's Params
    if (vkCreateSampler(dev_, &smi, nullptr, &sampler_) != VK_SUCCESS ||
        vkCreateDescriptorSetLayout(dev_, &dli, nullptr, &set_layout_) != VK_SUCCESS ||
        vkCreateDescriptorPool(dev_, &dpi, nullptr, &desc_pool_) != VK_SUCCESS)
        return false;
    VkDescriptorSetAllocateInfo dai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    dai.descriptorPool = desc_pool_, dai.descriptorSetCount = 1, dai.pSetLayouts = &set_layout_;
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 1, pli.pSetLayouts = &set_layout_, pli.pushConstantRangeCount = 1, pli.pPushConstantRanges = &push;
    if (vkAllocateDescriptorSets(dev_, &dai, &set_) != VK_SUCCESS ||
        vkCreatePipelineLayout(dev_, &pli, nullptr, &pipe_layout_) != VK_SUCCESS)
        return false;

    VkShaderModuleCreateInfo vmi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO}, fmi = vmi;
    vmi.codeSize = sizeof SCALE_VERT, vmi.pCode = SCALE_VERT;
    fmi.codeSize = sizeof SCALE_FRAG, fmi.pCode = SCALE_FRAG;
    VkShaderModule vert = VK_NULL_HANDLE, frag = VK_NULL_HANDLE;
    vkCreateShaderModule(dev_, &vmi, nullptr, &vert), vkCreateShaderModule(dev_, &fmi, nullptr, &frag);
    VkPipelineShaderStageCreateInfo stages[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO},
                                                 {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT, stages[0].module = vert, stages[0].pName = "main";
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT, stages[1].module = frag, stages[1].pName = "main";
    VkPipelineVertexInputStateCreateInfo vin{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL, rs.cullMode = VK_CULL_MODE_NONE, rs.lineWidth = 1;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState blend{};
    blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT |
                           VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1, cb.pAttachments = &blend;
    VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    ds.dynamicStateCount = 2, ds.pDynamicStates = dyn;
    VkGraphicsPipelineCreateInfo gpi{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    gpi.stageCount = 2, gpi.pStages = stages, gpi.pVertexInputState = &vin, gpi.pInputAssemblyState = &ia;
    gpi.pViewportState = &vp, gpi.pRasterizationState = &rs, gpi.pMultisampleState = &ms, gpi.pColorBlendState = &cb;
    gpi.pDynamicState = &ds, gpi.layout = pipe_layout_, gpi.renderPass = pass_, gpi.subpass = 0;
    const bool ok = vert && frag &&
                    vkCreateGraphicsPipelines(dev_, VK_NULL_HANDLE, 1, &gpi, nullptr, &pipe_) == VK_SUCCESS;
    vkDestroyShaderModule(dev_, vert, nullptr), vkDestroyShaderModule(dev_, frag, nullptr);
    return ok;
}

bool Display::init_imgui() {
    ImGui_ImplVulkan_InitInfo ii{};
    ii.ApiVersion = VK_API_VERSION_1_1, ii.Instance = inst_, ii.PhysicalDevice = gpu_, ii.Device = dev_;
    ii.QueueFamily = qfam_, ii.Queue = queue_;
    ii.DescriptorPoolSize = 8;  // the backend makes its own pool; the font atlas is the only texture
    ii.MinImageCount = 2, ii.ImageCount = std::max<uint32_t>(2, (uint32_t)images_.size());
    ii.PipelineInfoMain.RenderPass = pass_;
    return imgui_ = pass_ && ImGui_ImplVulkan_Init(&ii);
}

uint8_t* Display::begin_frame() {
    vkWaitForFences(dev_, 1, &fence_, VK_TRUE, UINT64_MAX);  // the previous frame's copy out of buf_ is done
    return dev_ptr_;
}

void Display::barrier(VkImage img, VkImageLayout from, VkImageLayout to, VkAccessFlags src, VkAccessFlags dst) {
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcAccessMask = src, b.dstAccessMask = dst, b.oldLayout = from, b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img, b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    // shortcut: ALL_COMMANDS stages are coarser than needed; irrelevant next to the network's cost
    vkCmdPipelineBarrier(cmd_, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &b);
}

bool Display::present(int w, int h, cudaStream_t s, bool new_frame) {
    Uint64 t0 = SDL_GetTicksNS();
    size_t bytes = (size_t)w * h * 4;
    if (new_frame) {
        if (host_) cudaMemcpyAsync(registered_ ? host_ : pinned_, dev_ptr_, bytes, cudaMemcpyDeviceToHost, s);
        // shortcut: a CPU wait instead of exported semaphores; costs a little latency, not throughput
        cudaStreamSynchronize(s);
    }
    Uint64 tm = SDL_GetTicksNS();
    if (new_frame && pinned_) memcpy(host_, pinned_, bytes);  // ~2 ms per 4K frame on WSL; more threads don't help
    Uint64 t1 = SDL_GetTicksNS();
    last_copy_ms = (tm - t0) / 1e6, last_map_ms = (t1 - tm) / 1e6;
    last_present_ms = 0;
    if (stale_ && !make_swapchain()) return false;
    // the previous submit is done: cmd_ is free and its wait on acquired_ is over (redraws skip begin_frame)
    vkWaitForFences(dev_, 1, &fence_, VK_TRUE, UINT64_MAX);
    uint32_t idx;
    VkResult r = vkAcquireNextImageKHR(dev_, swap_, UINT64_MAX, acquired_, VK_NULL_HANDLE, &idx);
    if (r == VK_ERROR_OUT_OF_DATE_KHR) return stale_ = true, false;
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) return false;
    vkResetFences(dev_, 1, &fence_);

    VkImage target = images_[idx];
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkResetCommandBuffer(cmd_, 0);
    vkBeginCommandBuffer(cmd_, &bi);
    if (new_frame) {  // otherwise img_ still holds the last frame, ready to sample
        barrier(img_, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT);
        VkBufferImageCopy copy{};
        copy.bufferRowLength = w;
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent = {(uint32_t)w, (uint32_t)h, 1};
        vkCmdCopyBufferToImage(cmd_, buf_, img_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
        barrier(img_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);
        has_image_ = true;
    }

    barrier(target, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT);
    VkClearColorValue black{};
    VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(cmd_, target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &all);
    barrier(target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
    float fit = std::min(extent_.width / (float)w, extent_.height / (float)h);
    int dw = std::max(1, (int)(w * fit)), dh = std::max(1, (int)(h * fit));
    int x0 = (extent_.width - dw) / 2, y0 = (extent_.height - dh) / 2;
    barrier(target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
    VkRenderPassBeginInfo rbi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rbi.renderPass = pass_, rbi.framebuffer = framebuffers_[idx], rbi.renderArea.extent = extent_;
    vkCmdBeginRenderPass(cmd_, &rbi, VK_SUBPASS_CONTENTS_INLINE);  // ends in PRESENT_SRC layout
    if (has_image_) {
        VkViewport vp{(float)x0, (float)y0, (float)dw, (float)dh, 0, 1};
        VkRect2D sc{{x0, y0}, {(uint32_t)dw, (uint32_t)dh}};
        const float params[8] = {(float)w, (float)h, (float)dw, (float)dh, (float)x0, (float)y0, (float)img_w_, (float)img_h_};
        vkCmdBindPipeline(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_);
        vkCmdBindDescriptorSets(cmd_, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe_layout_, 0, 1, &set_, 0, nullptr);
        vkCmdSetViewport(cmd_, 0, 1, &vp), vkCmdSetScissor(cmd_, 0, 1, &sc);
        vkCmdPushConstants(cmd_, pipe_layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof params, params);
        vkCmdDraw(cmd_, 3, 1, 0, 0);
    }
    if (imgui_)
        if (ImDrawData* ui = ImGui::GetDrawData()) ImGui_ImplVulkan_RenderDrawData(ui, cmd_);
    vkCmdEndRenderPass(cmd_);
    vkEndCommandBuffer(cmd_);

    VkPipelineStageFlags wait = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.waitSemaphoreCount = 1, si.pWaitSemaphores = &acquired_, si.pWaitDstStageMask = &wait;
    si.commandBufferCount = 1, si.pCommandBuffers = &cmd_;
    si.signalSemaphoreCount = 1, si.pSignalSemaphores = &done_[idx];
    vkQueueSubmit(queue_, 1, &si, fence_);
    VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    pi.waitSemaphoreCount = 1, pi.pWaitSemaphores = &done_[idx];
    pi.swapchainCount = 1, pi.pSwapchains = &swap_, pi.pImageIndices = &idx;
    r = vkQueuePresentKHR(queue_, &pi);
    if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR) stale_ = true;
    last_present_ms = (SDL_GetTicksNS() - t1) / 1e6;
    return true;
}

Display::~Display() {
    if (dev_) {
        vkDeviceWaitIdle(dev_);
        if (imgui_) ImGui_ImplVulkan_Shutdown();
        vkDestroyPipeline(dev_, pipe_, nullptr), vkDestroyPipelineLayout(dev_, pipe_layout_, nullptr);
        vkDestroyDescriptorPool(dev_, desc_pool_, nullptr), vkDestroyDescriptorSetLayout(dev_, set_layout_, nullptr);
        vkDestroySampler(dev_, sampler_, nullptr), vkDestroyImageView(dev_, img_view_, nullptr);
        vkDestroyRenderPass(dev_, pass_, nullptr);
        for (VkFramebuffer f : framebuffers_) vkDestroyFramebuffer(dev_, f, nullptr);
        for (VkImageView v : views_) vkDestroyImageView(dev_, v, nullptr);
        cudaFree(dev_ptr_);  // mapped external buffers are freed with cudaFree too
        cudaFreeHost(pinned_);
        if (registered_) cudaHostUnregister(host_);
        if (ext_) cudaDestroyExternalMemory(ext_);
        vkDestroyBuffer(dev_, buf_, nullptr), vkFreeMemory(dev_, buf_mem_, nullptr);
        vkDestroyImage(dev_, img_, nullptr), vkFreeMemory(dev_, img_mem_, nullptr);
        for (VkSemaphore s : done_) vkDestroySemaphore(dev_, s, nullptr);
        vkDestroySemaphore(dev_, acquired_, nullptr);
        vkDestroyFence(dev_, fence_, nullptr);
        vkDestroyCommandPool(dev_, pool_, nullptr);
        vkDestroySwapchainKHR(dev_, swap_, nullptr);
        vkDestroyDevice(dev_, nullptr);
    }
    if (inst_) {
        if (surf_) SDL_Vulkan_DestroySurface(inst_, surf_, nullptr);
        vkDestroyInstance(inst_, nullptr);
    }
}

int display_selftest() {
    int fails = 0;
    check(sizeof SCALE_VERT > 20 && SCALE_VERT[0] == 0x07230203u);  // SPIR-V's magic number
    check(sizeof SCALE_FRAG > 20 && SCALE_FRAG[0] == 0x07230203u);
    return fails ? 1 : 0;
}
