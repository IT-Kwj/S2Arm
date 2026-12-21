// B′ GL 直通上屏（由 backend_vulkan.c include）：GL 款把每帧画到平台原生缓冲（安卓 AHardwareBuffer / 鸿蒙 OH_NativeBuffer），
//   这里把它导入成只给上屏合成用的贴图，并在上屏合成段里接上两边的同步：
//   ① 先等 GL 侧交来的同步 fd（EGL_ANDROID_native_fence_sync 导出的那个），再读这张图；
//   ② 合成段对这张图做外部队列族的「取得 / 交还」（VK_EXT_queue_family_foreign）：段首从 FOREIGN 取得、段末交还 FOREIGN；
//   ③ 合成段完成时发一个可导出成同步 fd 的信号量，交给 GL 侧在复用这张缓冲前等（GL 侧不交同步就不许交图，见 vk_device.h）；
//     导不出（没有扩展 / 建信号量或导出失败）时，取完成 fd 那一步在主机上等合成段做完再回 -1：-1 一律表示「已读完、可直接复用」。
// 布局：段与段之间按 GENERAL 静止（同全后端约定）。第一次取得时 Vulkan 里这张图还是 UNDEFINED（导入时的初始布局），
//   按 UNDEFINED 取得（最坏第一帧内容被丢、看着是黑的一帧）；之后每帧都按上一帧交还时的 GENERAL 取得，内容保留。
#if defined(__ANDROID__)
#include <android/hardware_buffer.h>
#include <vulkan/vulkan_android.h>
#elif defined(__OHOS__)
#include <native_buffer/native_buffer.h>
#include <vulkan/vulkan_ohos.h>
#endif
#include <poll.h>
#include <unistd.h>

#if defined(__ANDROID__) || defined(__OHOS__)
// 查原生缓冲的宽高（导入建图要知道尺寸；Vulkan 的属性查询不给尺寸）
static int ni_extent(void *native, uint32_t *w, uint32_t *h) {
#if defined(__ANDROID__)
    AHardwareBuffer_Desc d; memset(&d, 0, sizeof d);
    AHardwareBuffer_describe((const AHardwareBuffer *)native, &d);
    *w = d.width; *h = d.height;
#else
    OH_NativeBuffer_Config d; memset(&d, 0, sizeof d);
    OH_NativeBuffer_GetConfig((OH_NativeBuffer *)native, &d);
    *w = (uint32_t)d.width; *h = (uint32_t)d.height;
#endif
    return *w && *h;
}
#endif

nvn_gpu_rc nvn_gpu_tex_import_native(void *native, nvn_gpu_tex *out, nvn_gpu_err *err) {
    if (out) *out = NULL;
    if (!native || !out) return fail(err, NVN_GPU_E_ARG, "导入原生缓冲：参数为空");
#if !defined(__ANDROID__) && !defined(__OHOS__)
    return fail(err, NVN_GPU_E_UNSUPPORTED, "导入原生缓冲：本平台没有（只在安卓 / 鸿蒙）");
#else
    if (!g.d || !g.dev) return fail(err, NVN_GPU_E_STOPPED, "会话未打开");
    if (!g.dev->native_image_import_enabled)
        return fail(err, NVN_GPU_E_UNSUPPORTED, "导入原生缓冲：设备没有原生缓冲导入扩展或 VK_EXT_queue_family_foreign");
    uint32_t w = 0, h = 0;
    if (!ni_extent(native, &w, &h)) return fail(err, NVN_GPU_E_ARG, "导入原生缓冲：取不到宽高");
#if defined(__ANDROID__)
    static PFN_vkGetAndroidHardwareBufferPropertiesANDROID get_props;
    if (!get_props) get_props = (PFN_vkGetAndroidHardwareBufferPropertiesANDROID)vkGetDeviceProcAddr(g.d, "vkGetAndroidHardwareBufferPropertiesANDROID");
    VkAndroidHardwareBufferFormatPropertiesANDROID fmtp = {.sType = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_FORMAT_PROPERTIES_ANDROID};
    VkAndroidHardwareBufferPropertiesANDROID props = {.sType = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID, .pNext = &fmtp};
    const VkExternalMemoryHandleTypeFlagBits htype = VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID;
    VkResult pr = get_props ? get_props(g.d, (const struct AHardwareBuffer *)native, &props) : VK_ERROR_EXTENSION_NOT_PRESENT;
#else
    static PFN_vkGetNativeBufferPropertiesOHOS get_props;
    if (!get_props) get_props = (PFN_vkGetNativeBufferPropertiesOHOS)vkGetDeviceProcAddr(g.d, "vkGetNativeBufferPropertiesOHOS");
    VkNativeBufferFormatPropertiesOHOS fmtp = {.sType = VK_STRUCTURE_TYPE_NATIVE_BUFFER_FORMAT_PROPERTIES_OHOS};
    VkNativeBufferPropertiesOHOS props = {.sType = VK_STRUCTURE_TYPE_NATIVE_BUFFER_PROPERTIES_OHOS, .pNext = &fmtp};
    const VkExternalMemoryHandleTypeFlagBits htype = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OHOS_NATIVE_BUFFER_BIT_OHOS;
    VkResult pr = get_props ? get_props(g.d, (const struct OH_NativeBuffer *)native, &props) : VK_ERROR_EXTENSION_NOT_PRESENT;
#endif
    if (pr != VK_SUCCESS) return fail(err, NVN_GPU_E_UNSUPPORTED, "导入原生缓冲：属性查询失败（%d）", (int)pr);
    // 只收 RGBA8 不带 sRGB（GL 侧缓冲就按 R8G8B8A8_UNORM 建、不开 sRGB 视图；颜色与 Mac 的对照列进验收表）
    if (fmtp.format != VK_FORMAT_R8G8B8A8_UNORM)
        return fail(err, NVN_GPU_E_UNSUPPORTED, "导入原生缓冲：格式 %d 不是 R8G8B8A8_UNORM（外部格式 %llu）", (int)fmtp.format,
                    (unsigned long long)fmtp.externalFormat);

    struct nvn_gpu_tex_s *t = calloc(1, sizeof *t);
    if (!t) return fail(err, NVN_GPU_E_OOM, "导入原生缓冲：贴图对象分配失败");
    VkExternalMemoryImageCreateInfo emi = {.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, .handleTypes = htype};
    VkImageCreateInfo ci; memset(&ci, 0, sizeof ci);
    ci.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO; ci.pNext = &emi;
    ci.imageType = VK_IMAGE_TYPE_2D; ci.format = VK_FORMAT_R8G8B8A8_UNORM;
    ci.extent = (VkExtent3D){w, h, 1}; ci.mipLevels = 1; ci.arrayLayers = 1; ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    // 上屏合成只读它：缩放拷贝当源（TRANSFER_SRC，外部缓冲恒可）或单遍 / 放大合成里采样（SAMPLED，GL 侧缓冲带 GPU_SAMPLED_IMAGE）
    ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE; ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(g.d, &ci, NULL, &t->image) != VK_SUCCESS) { free(t); return fail(err, NVN_GPU_E_UNSUPPORTED, "导入原生缓冲：vkCreateImage 拒绝（%ux%u）", w, h); }
    uint32_t type = s2a_vk_memory_type(g.dev, props.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, NULL);
    if (type == UINT32_MAX) type = s2a_vk_memory_type(g.dev, props.memoryTypeBits, 0, NULL);
    VkMemoryDedicatedAllocateInfo ded = {.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .image = t->image};
#if defined(__ANDROID__)
    VkImportAndroidHardwareBufferInfoANDROID imp = {.sType = VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID, .pNext = &ded,
                                                     .buffer = (struct AHardwareBuffer *)native};
#else
    VkImportNativeBufferInfoOHOS imp = {.sType = VK_STRUCTURE_TYPE_IMPORT_NATIVE_BUFFER_INFO_OHOS, .pNext = &ded, .buffer = (struct OH_NativeBuffer *)native};
#endif
    VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &imp, .allocationSize = props.allocationSize, .memoryTypeIndex = type};
    if (type == UINT32_MAX || vkAllocateMemory(g.d, &ai, NULL, &t->memory) != VK_SUCCESS || vkBindImageMemory(g.d, t->image, t->memory, 0) != VK_SUCCESS) {
        if (t->memory) vkFreeMemory(g.d, t->memory, NULL);
        vkDestroyImage(g.d, t->image, NULL); free(t);
        return fail(err, NVN_GPU_E_OOM, "导入原生缓冲：显存导入 / 绑定失败（%ux%u，类型位 0x%x）", w, h, props.memoryTypeBits);
    }
    VkImageViewCreateInfo vi; memset(&vi, 0, sizeof vi);
    vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO; vi.image = t->image; vi.viewType = VK_IMAGE_VIEW_TYPE_2D; vi.format = ci.format;
    vi.subresourceRange = (VkImageSubresourceRange){VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (vkCreateImageView(g.d, &vi, NULL, &t->view) != VK_SUCCESS) {
        vkFreeMemory(g.d, t->memory, NULL); vkDestroyImage(g.d, t->image, NULL); free(t);
        return fail(err, NVN_GPU_E_OOM, "导入原生缓冲：默认视图创建失败");
    }
    t->mem_size = props.allocationSize; t->mem_type = type; t->memory_dedicated = 1;   // 释放走 vkFreeMemory，不进显存池 / tip 池
    t->format = t->sample_format = ci.format; t->aspect = VK_IMAGE_ASPECT_COLOR_BIT; t->usage = ci.usage;
    t->fb_image_flags = 0; t->fb_image_known = 1;
    t->layout = VK_IMAGE_LAYOUT_GENERAL;   // 只作诊断；真正的首帧布局见 ext_native
    t->w = w; t->h = h; t->depth = 1; t->levels = 1; t->layers = 1; t->samples = 1;
    t->nvn_format = NVN_FORMAT_RGBA8; t->target = NVN_TEXTURE_TARGET_2D;
    t->original_desc.target = NVN_TEXTURE_TARGET_2D; t->original_desc.format = NVN_FORMAT_RGBA8;
    t->original_desc.width = w; t->original_desc.height = h; t->original_desc.depth = 1; t->original_desc.levels = 1;
    t->original_usage = NVN_GPU_TEX_SAMPLED;
    t->ext_native = 1;   // 1 = 导入了、还没取得过（首次按 UNDEFINED 取得）；2 = 取得过（之后按 GENERAL）
    // 不进待转布局表（newimg 会把它从 UNDEFINED 转 GENERAL、丢掉 GL 画的内容）：布局全由上屏合成段的取得 / 交还管
    pthread_mutex_lock(&g_mu);
    const int closing = atomic_load_explicit(&g.closing, memory_order_acquire);
    if (!closing) { t->all_next = g.texs; g.texs = t; }
    pthread_mutex_unlock(&g_mu);
    if (closing) {
        vkDestroyImageView(g.d, t->view, NULL); vkFreeMemory(g.d, t->memory, NULL); vkDestroyImage(g.d, t->image, NULL); free(t);
        return fail(err, NVN_GPU_E_STOPPED, "会话正在关闭");
    }
    *out = t;
    return rc(NVN_GPU_OK);
#endif
}

// 段内：外部贴图在本段里第一次被读之前调（上屏合成段首）。src = FOREIGN、dst = 本队列族；布局见文件头。
static void ni_acquire(struct nvn_gpu_cmd_s *c, struct nvn_gpu_tex_s *t) {
    VkImageMemoryBarrier b; memset(&b, 0, sizeof b);
    b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b.oldLayout = t->ext_native == 1 ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_GENERAL;
    b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_FOREIGN_EXT; b.dstQueueFamilyIndex = g.dev->queue_family;
    b.image = t->image; b.subresourceRange = (VkImageSubresourceRange){VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    b.srcAccessMask = 0; b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(c->cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                         VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
}   // ext_native 1 → 2 在合成段提交成功后才改（段录了又放弃时，下一帧仍按 UNDEFINED 取得）
// 段内：本段最后一次读完之后调（上屏合成段尾、结束命令缓冲前），交还 FOREIGN，GL 侧下次写之前要等本段的完成信号（ni_done）。
static void ni_release(struct nvn_gpu_cmd_s *c, struct nvn_gpu_tex_s *t) {
    image_barrier(c, t, VK_IMAGE_LAYOUT_GENERAL);   // 本段动过布局的话先回静止布局
    VkImageMemoryBarrier b; memset(&b, 0, sizeof b);
    b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b.oldLayout = b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    b.srcQueueFamilyIndex = g.dev->queue_family; b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_FOREIGN_EXT;
    b.image = t->image; b.subresourceRange = (VkImageSubresourceRange){VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    b.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT; b.dstAccessMask = 0;
    vkCmdPipelineBarrier(c->cb, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, NULL, 0, NULL, 1, &b);
}

// 每张交换链图一把等待信号量（导入 GL 侧的同步 fd）、一把完成信号量（导出给 GL 侧）：同一张图再次被取到时，上一次用它的呈现段
//   必已完成（呈现引擎要等 rendered[idx]，那是同一批提交发的），两把信号量上的等待 / 发出都已结束，可以再导入 / 再导出。
static VkSemaphore ni_sem(VkSemaphore **arr, uint32_t n, uint32_t idx, int exportable) {
    if (!*arr) { *arr = calloc(n, sizeof **arr); if (!*arr) return VK_NULL_HANDLE; }
    if (!(*arr)[idx]) {
        VkExportSemaphoreCreateInfo ex = {.sType = VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO,
                                          .handleTypes = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT};
        VkSemaphoreCreateInfo sci = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = exportable ? &ex : NULL};
        if (vkCreateSemaphore(g.d, &sci, NULL, &(*arr)[idx]) != VK_SUCCESS) (*arr)[idx] = VK_NULL_HANDLE;
    }
    return (*arr)[idx];
}
// 把 fd 临时导入成等待信号量的载荷。0 = 成功（fd 归驱动）；失败时 fd 仍归调用方，由它在主机上等（ni_host_wait），不跳过等待。
static int ni_import_wait(VkSemaphore sem, int fd) {
    static PFN_vkImportSemaphoreFdKHR imp;
    if (!imp) imp = (PFN_vkImportSemaphoreFdKHR)vkGetDeviceProcAddr(g.d, "vkImportSemaphoreFdKHR");
    VkImportSemaphoreFdInfoKHR ii = {.sType = VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_FD_INFO_KHR, .semaphore = sem,
                                     .flags = VK_SEMAPHORE_IMPORT_TEMPORARY_BIT, .handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT, .fd = fd};
    if (sem && imp && imp(g.d, &ii) == VK_SUCCESS) return 0;   // 成功：fd 归驱动
    return -1;   // 失败：fd 仍归调用方（它在主机上等这个 fd，不跳过等待）
}
// 导出完成信号量成同步 fd（要在发它的那批已提交之后调）；-1 = 没有。
static int ni_export_done(VkSemaphore sem) {
    static PFN_vkGetSemaphoreFdKHR get;
    if (!get) get = (PFN_vkGetSemaphoreFdKHR)vkGetDeviceProcAddr(g.d, "vkGetSemaphoreFdKHR");
    VkSemaphoreGetFdInfoKHR gi = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR, .semaphore = sem,
                                  .handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT};
    int fd = -1;
    if (!sem || !get || get(g.d, &gi, &fd) != VK_SUCCESS) return -1;
    return fd;
}
// 设备不能把同步 fd 导入成信号量（没有扩展 / 这一次导入失败）时：在主机上等它发出（同步 fd 发出即可读），再合成。不跳过等待——没同步就读 GL 侧缓冲会读到半帧。
//   上限 2 秒：GL 侧一帧画不完 2 秒已经是卡死，报红一次、照常合成（不让上屏线程永远挂住）。fd 用完关掉。
static void ni_host_wait(int fd) {
    struct pollfd p = {.fd = fd, .events = POLLIN};
    int r;
    do r = poll(&p, 1, 2000); while (r < 0 && errno == EINTR);
    if (r == 0) { static int warned; if (!warned++) nvn_plat_log(NVN_PLAT_LOG_RED, "present", "GL 侧同步 fd 2 秒没发出：照常合成（只报第一次）"); }
    close(fd);
}
