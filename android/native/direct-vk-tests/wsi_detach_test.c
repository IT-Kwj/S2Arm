// 切后台（surfaceDestroyed）/ 回前台：Vulkan 客体直连的宿主交换链由桥接层拆、重建，客体句柄不变。
// 真 direct_vk.c + 真 wsi_lease.c，假驱动只记账（每条宿主交换链属于哪个窗口、窗口死了还有没有人碰它）。
// 场景照 Switch 游戏：客体不会因切后台销毁 surface / 交换链，切后台前客机已冻结（不调任何 Vulkan）。
// 期望值手写：
//   ① 撤销在别的线程（UI 线程）上做：s2a_android_vk_window_revoked 回 NULL，s2a_wsi_revoke 回 0、远小于 1 秒的期限；
//      回来时这个窗口上已经没有活着的宿主交换链与宿主 surface，窗口引用全部还清（0）；这期间客体分配器一次都没被调用（客机冻结），
//      驱动在撤销线程上释放的客体块进隔离（quarantined_frees +1、隔离区现存 1）。
//   ② 撤销前 acquire、撤销后才 present 的那一帧：丢帧、回 VK_SUCCESS，只提交一个等客体信号量的空 submit，宿主不 present。
//   ③ 回前台（新窗口代）：客体下一次 acquire 在新窗口上重建宿主 surface 与交换链，present 落到新窗口的交换链上。
//   ③' 回前台重建后，撤销时进隔离的那一块在客体线程上交还客体分配器恰好 1 次，隔离区现存回到 0（不随来回次数累积）。
//   ④ 来回 3 次都成立；客体的 surface / 交换链句柄始终不变。
//   ⑤ 收尾：客体销毁交换链与 surface 后，宿主交换链 0 条、宿主 surface 0 个。
// 负对照（run_wsi_detach.py）：把 s2a_android_vk_window_revoked 换成什么都不做（改前的行为：只有客体销毁 surface 才还窗口），
//   ① 的 revoke 必须超时（ETIMEDOUT）、本测红。
#include "../direct_vk.c"
#include <assert.h>
#include <pthread.h>

#define CHECK(c, ...) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); exit(1); } } while (0)

// ---- 假窗口与租约 ----
struct fake_window { int refs, dead, id; };
static struct fake_window windows[8];
static void retain(void *w) { ((struct fake_window *)w)->refs++; }
static void release_w(void *w) { ((struct fake_window *)w)->refs--; }
static const struct s2a_wsi_window_ops ops = {retain, release_w};
static s2a_wsi_lease *lease;
static struct s2a_wsi_api api;
static const struct s2a_wsi_api *window_of(void *token) { (void)token; return &api; }

// ---- 假驱动 ----
struct fake_surface { struct fake_window *window; int live; };
struct fake_chain { struct fake_surface *surface; int live; void *block; };
static struct fake_surface surfaces[16]; static unsigned nsurfaces;
static struct fake_chain chains[16]; static unsigned nchains;
static unsigned presents_on[8], empty_submits, copy_submits;
static const VkAllocationCallbacks *swapchain_alloc_seen;
static int live_chains_on(struct fake_window *w) {
    int n = 0; for (unsigned j = 0; j < nchains; j++) n += chains[j].live && chains[j].surface->window == w; return n;
}
static int live_surfaces(void) { int n = 0; for (unsigned j = 0; j < nsurfaces; j++) n += surfaces[j].live; return n; }
static int live_chains(void) { int n = 0; for (unsigned j = 0; j < nchains; j++) n += chains[j].live; return n; }
static void touch(struct fake_chain *c, const char *what) {
    CHECK(c->live && !c->surface->window->dead, "%s 碰了死窗口 / 已销毁的宿主交换链", what);
}
static VKAPI_ATTR VkResult VKAPI_CALL create_android_surface(VkInstance i, const VkAndroidSurfaceCreateInfoKHR *ci,
    const VkAllocationCallbacks *a, VkSurfaceKHR *out) {
    (void)i; (void)a; struct fake_window *w = (struct fake_window *)ci->window;
    CHECK(!w->dead, "在死窗口上建 surface");
    surfaces[nsurfaces] = (struct fake_surface){w, 1}; w->refs++;
    *out = (VkSurfaceKHR)(uintptr_t)&surfaces[nsurfaces++]; return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL destroy_surface_fake(VkInstance i, VkSurfaceKHR s, const VkAllocationCallbacks *a) {
    (void)i; (void)a; struct fake_surface *f = (struct fake_surface *)(uintptr_t)s;
    CHECK(f->live, "重复销毁宿主 surface"); f->live = 0; f->window->refs--;
}
static VKAPI_ATTR VkResult VKAPI_CALL caps(VkPhysicalDevice p, VkSurfaceKHR s, VkSurfaceCapabilitiesKHR *out) {
    (void)p; struct fake_surface *f = (struct fake_surface *)(uintptr_t)s;
    CHECK(f >= surfaces && f < surfaces + 16 && f->live && !f->window->dead, "问死 surface 的能力（或客体句柄漏到驱动）");
    *out = (VkSurfaceCapabilitiesKHR){.minImageCount = 3, .maxImageCount = 8, .currentExtent = {2400, 1080},
        .maxImageArrayLayers = 1, .supportedTransforms = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR,
        .currentTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR, .supportedCompositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
        .supportedUsageFlags = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT};
    return VK_SUCCESS;
}
static VKAPI_ATTR VkResult VKAPI_CALL create_swapchain_fake(VkDevice d, const VkSwapchainCreateInfoKHR *ci,
    const VkAllocationCallbacks *a, VkSwapchainKHR *out) {
    (void)d; struct fake_surface *f = (struct fake_surface *)(uintptr_t)ci->surface;
    CHECK(f >= surfaces && f < surfaces + 16 && f->live && !f->window->dead, "宿主交换链建在死 surface 上（或客体句柄漏到驱动）");
    void *block = a ? a->pfnAllocation(a->pUserData, 64, 8, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT) : NULL;
    chains[nchains] = (struct fake_chain){f, 1, block}; swapchain_alloc_seen = a;
    *out = (VkSwapchainKHR)(uintptr_t)&chains[nchains++]; return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL destroy_swapchain_fake(VkDevice d, VkSwapchainKHR s, const VkAllocationCallbacks *a) {
    (void)d; struct fake_chain *c = (struct fake_chain *)(uintptr_t)s;
    touch(c, "销毁宿主交换链"); c->live = 0;
    if (a && c->block) a->pfnFree(a->pUserData, c->block);
}
static VKAPI_ATTR VkResult VKAPI_CALL swapchain_images(VkDevice d, VkSwapchainKHR s, uint32_t *n, VkImage *images) {
    (void)d; touch((struct fake_chain *)(uintptr_t)s, "取宿主图");
    if (images) for (uint32_t j = 0; j < *n && j < 3; j++) images[j] = (VkImage)(uintptr_t)(0x100 + j);
    *n = 3; return VK_SUCCESS;
}
static unsigned next_host;
static VKAPI_ATTR VkResult VKAPI_CALL acquire_fake(VkDevice d, VkSwapchainKHR s, uint64_t ns, VkSemaphore sem, VkFence f, uint32_t *index) {
    (void)d; (void)ns; (void)sem; (void)f; touch((struct fake_chain *)(uintptr_t)s, "宿主 acquire");
    *index = next_host++ % 3; return VK_SUCCESS;
}
static VKAPI_ATTR VkResult VKAPI_CALL present_fake(VkQueue q, const VkPresentInfoKHR *info) {
    (void)q; struct fake_chain *c = (struct fake_chain *)(uintptr_t)info->pSwapchains[0];
    touch(c, "宿主 present"); presents_on[c->surface->window->id]++;
    if (info->pResults) info->pResults[0] = VK_SUCCESS;
    return VK_SUCCESS;
}
static VKAPI_ATTR VkResult VKAPI_CALL submit_fake(VkQueue q, uint32_t n, const VkSubmitInfo *s, VkFence f) {
    (void)q; (void)f; for (uint32_t j = 0; j < n; j++) { if (s[j].commandBufferCount) copy_submits++; else empty_submits++; }
    return VK_SUCCESS;
}
static uint64_t handles = 0x1000;
static VKAPI_ATTR VkResult VKAPI_CALL ok_create(VkDevice d, const void *ci, const VkAllocationCallbacks *a, uint64_t *out) {
    (void)d; (void)ci; (void)a; *out = handles++; return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL ok_destroy(VkDevice d, uint64_t h, const VkAllocationCallbacks *a) { (void)d; (void)h; (void)a; }
static VKAPI_ATTR VkResult VKAPI_CALL alloc_cmds(VkDevice d, const VkCommandBufferAllocateInfo *ai, VkCommandBuffer *out) {
    (void)d; for (uint32_t j = 0; j < ai->commandBufferCount; j++) out[j] = (VkCommandBuffer)(uintptr_t)handles++; return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL mem_props(VkPhysicalDevice p, VkPhysicalDeviceMemoryProperties *m) {
    (void)p; memset(m, 0, sizeof *m); m->memoryTypeCount = 1; m->memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
}
static VKAPI_ATTR void VKAPI_CALL image_reqs(VkDevice d, VkImage i, VkMemoryRequirements *r) {
    (void)d; (void)i; *r = (VkMemoryRequirements){.size = 4096, .alignment = 256, .memoryTypeBits = 1};
}
static VKAPI_ATTR VkResult VKAPI_CALL ok_bind(VkDevice d, VkImage i, VkDeviceMemory m, VkDeviceSize o) { (void)d; (void)i; (void)m; (void)o; return VK_SUCCESS; }
static VKAPI_ATTR void VKAPI_CALL format_props(VkPhysicalDevice p, VkFormat f, VkFormatProperties *out) {
    (void)p; (void)f; out->optimalTilingFeatures = VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
}
static VKAPI_ATTR VkResult VKAPI_CALL ok_wait(VkDevice d, uint32_t n, const VkFence *f, VkBool32 all, uint64_t ns) { (void)d; (void)n; (void)f; (void)all; (void)ns; return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL ok_status(VkDevice d, VkFence f) { (void)d; (void)f; return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL ok_reset(VkDevice d, uint32_t n, const VkFence *f) { (void)d; (void)n; (void)f; return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL ok_cmd_reset(VkCommandBuffer c, VkCommandBufferResetFlags f) { (void)c; (void)f; return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL ok_begin(VkCommandBuffer c, const VkCommandBufferBeginInfo *b) { (void)c; (void)b; return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL ok_end(VkCommandBuffer c) { (void)c; return VK_SUCCESS; }
static VKAPI_ATTR void VKAPI_CALL ok_cmd(void) {}

static PFN_vkVoidFunction dispatch(const char *name) {
    static const struct { const char *n; PFN_vkVoidFunction f; } t[] = {
        {"vkGetPhysicalDeviceSurfaceCapabilitiesKHR", (PFN_vkVoidFunction)caps},
        {"vkCreateSwapchainKHR", (PFN_vkVoidFunction)create_swapchain_fake},
        {"vkDestroySwapchainKHR", (PFN_vkVoidFunction)destroy_swapchain_fake},
        {"vkGetSwapchainImagesKHR", (PFN_vkVoidFunction)swapchain_images},
        {"vkAcquireNextImageKHR", (PFN_vkVoidFunction)acquire_fake},
        {"vkQueuePresentKHR", (PFN_vkVoidFunction)present_fake},
        {"vkQueueSubmit", (PFN_vkVoidFunction)submit_fake},
        {"vkCreateSemaphore", (PFN_vkVoidFunction)ok_create}, {"vkCreateFence", (PFN_vkVoidFunction)ok_create},
        {"vkCreateCommandPool", (PFN_vkVoidFunction)ok_create}, {"vkCreateImage", (PFN_vkVoidFunction)ok_create},
        {"vkAllocateMemory", (PFN_vkVoidFunction)ok_create},
        {"vkDestroySemaphore", (PFN_vkVoidFunction)ok_destroy}, {"vkDestroyFence", (PFN_vkVoidFunction)ok_destroy},
        {"vkDestroyCommandPool", (PFN_vkVoidFunction)ok_destroy}, {"vkDestroyImage", (PFN_vkVoidFunction)ok_destroy},
        {"vkFreeMemory", (PFN_vkVoidFunction)ok_destroy},
        {"vkAllocateCommandBuffers", (PFN_vkVoidFunction)alloc_cmds},
        {"vkGetPhysicalDeviceMemoryProperties", (PFN_vkVoidFunction)mem_props},
        {"vkGetImageMemoryRequirements", (PFN_vkVoidFunction)image_reqs},
        {"vkBindImageMemory", (PFN_vkVoidFunction)ok_bind},
        {"vkGetPhysicalDeviceFormatProperties", (PFN_vkVoidFunction)format_props},
        {"vkWaitForFences", (PFN_vkVoidFunction)ok_wait}, {"vkGetFenceStatus", (PFN_vkVoidFunction)ok_status},
        {"vkResetFences", (PFN_vkVoidFunction)ok_reset}, {"vkResetCommandBuffer", (PFN_vkVoidFunction)ok_cmd_reset},
        {"vkBeginCommandBuffer", (PFN_vkVoidFunction)ok_begin}, {"vkEndCommandBuffer", (PFN_vkVoidFunction)ok_end},
        {"vkCmdPipelineBarrier", (PFN_vkVoidFunction)ok_cmd}, {"vkCmdClearColorImage", (PFN_vkVoidFunction)ok_cmd},
        {"vkCmdBlitImage", (PFN_vkVoidFunction)ok_cmd},
        {"vkCreateAndroidSurfaceKHR", (PFN_vkVoidFunction)create_android_surface},
        {"vkDestroySurfaceKHR", (PFN_vkVoidFunction)destroy_surface_fake},
    };
    for (unsigned j = 0; j < sizeof t / sizeof *t; j++) if (!strcmp(name, t[j].n)) return t[j].f;
    fprintf(stderr, "假驱动缺 %s\n", name); abort();
}
static PFN_vkVoidFunction VKAPI_CALL iproc(VkInstance i, const char *n) { (void)i; return dispatch(n); }
static PFN_vkVoidFunction VKAPI_CALL dproc(VkDevice d, const char *n) { (void)d; return dispatch(n); }
static void nop(void) {}
static void on_error(const char *what, VkResult r) { fprintf(stderr, "[test] bridge error %s %d\n", what, r); }
static void on_fatal(const char *what) { fprintf(stderr, "[test] bridge fatal %s\n", what); abort(); }

// ---- 客体分配器：经 host.guest_call 进来；记下是不是在撤销线程上被调用 ----
static _Thread_local int on_ui_thread;
static unsigned guest_calls_on_ui;
static void *guest_alloc(void *u, size_t size, size_t align, VkSystemAllocationScope s) { (void)u; (void)s; void *p = NULL; return posix_memalign(&p, align < 8 ? 8 : align, size) ? NULL : p; }
static void *guest_realloc(void *u, void *o, size_t size, size_t align, VkSystemAllocationScope s) { (void)u; (void)align; (void)s; return realloc(o, size); }
static void *guest_freed[64]; static unsigned nguest_freed, guest_frees_on_ui;
static void guest_free(void *u, void *p) {
    (void)u; if (on_ui_thread) guest_frees_on_ui++;
    if (nguest_freed < 64) guest_freed[nguest_freed++] = p;
    free(p);
}
static unsigned guest_freed_count(void *p) { unsigned n = 0; for (unsigned j = 0; j < nguest_freed; j++) n += guest_freed[j] == p; return n; }
static uint64_t guest_call(void *fn, const uint64_t a[6]) {
    if (on_ui_thread) guest_calls_on_ui++;
    if (fn == (void *)guest_alloc) return (uint64_t)(uintptr_t)guest_alloc((void *)(uintptr_t)a[0], a[1], a[2], (VkSystemAllocationScope)a[3]);
    if (fn == (void *)guest_realloc) return (uint64_t)(uintptr_t)guest_realloc((void *)(uintptr_t)a[0], (void *)(uintptr_t)a[1], a[2], a[3], (VkSystemAllocationScope)a[4]);
    if (fn == (void *)guest_free) { guest_free((void *)(uintptr_t)a[0], (void *)(uintptr_t)a[1]); return 0; }
    abort();
}
static const VkAllocationCallbacks guest_allocator = {NULL, guest_alloc, guest_realloc, guest_free, NULL, NULL};

// ---- UI 线程：照 window.cpp AndroidWindow::release 的顺序 ----
static int revoke_rc; static const char *revoke_why; static double revoke_ms;
static void *ui_revoke(void *unused) {
    (void)unused; on_ui_thread = 1;
    uint64_t t0 = wsi_now_ns();
    revoke_why = s2a_android_vk_window_revoked();
    revoke_rc = s2a_wsi_revoke(lease, 1000);
    revoke_ms = (double)(wsi_now_ns() - t0) / 1e6;
    return NULL;
}
static void home(void) {
    pthread_t t; assert(!pthread_create(&t, NULL, ui_revoke, NULL)); assert(!pthread_join(t, NULL));
}
static void offer(int id) {
    windows[id] = (struct fake_window){0, 0, id};
    s2a_wsi_offer(lease, &windows[id]);
    int32_t insets[4] = {0};
    s2a_wsi_update(lease, 2400, 1080, VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR, insets, 120.0f);
    s2a_wsi_set_foreground(lease, 1);
}
static VkQueue queue = (VkQueue)(uintptr_t)0x77;
static VkSemaphore sem = (VkSemaphore)(uintptr_t)0x88;
static uint32_t guest_acquire(VkSwapchainKHR chain) {
    uint32_t index = UINT32_MAX;
    VkResult r = vi_acquire(device, chain, 2000000000ull, sem, VK_NULL_HANDLE, &index);
    CHECK(r == VK_SUCCESS && index < S2A_VI_IMAGES, "acquire → %d index %u", r, index);
    return index;
}
static VkResult guest_present(VkSwapchainKHR chain, uint32_t index) {
    VkPresentInfoKHR info = {.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .waitSemaphoreCount = 1, .pWaitSemaphores = &sem,
        .swapchainCount = 1, .pSwapchains = &chain, .pImageIndices = &index};
    return vi_present(queue, &info);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    lease = s2a_wsi_create(1, &ops); assert(lease);
    s2a_wsi_api_fill(lease, &api);
    host = (struct s2a_direct_vk_host){.instance_proc = iproc, .device_proc = dproc, .symbol = dispatch, .wrap = NULL,
        .error = on_error, .fatal = on_fatal, .block_begin = nop, .block_end = nop, .window = window_of, .guest_call = guest_call};
    instance = (VkInstance)(uintptr_t)1; device = (VkDevice)(uintptr_t)2; wsi_physical = (VkPhysicalDevice)(uintptr_t)3;
    vi_enabled = 1; maintenance_device = 1;
    offer(1);

    VkViSurfaceCreateInfoNN si = {.sType = VK_STRUCTURE_TYPE_VI_SURFACE_CREATE_INFO_NN, .window = (void *)0x5};
    VkSurfaceKHR gs = VK_NULL_HANDLE;
    CHECK(create_vi_surface_admitted(instance, &si, NULL, &gs) == VK_SUCCESS && gs == GUEST_SURFACE, "客体 surface");
    VkSwapchainCreateInfoKHR ci = {.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, .surface = gs, .minImageCount = S2A_VI_IMAGES,
        .imageFormat = VK_FORMAT_B8G8R8A8_UNORM, .imageExtent = {1280, 720}, .imageArrayLayers = 1,
        .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR, .compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
        .presentMode = VK_PRESENT_MODE_FIFO_KHR};
    VkSwapchainKHR chain = VK_NULL_HANDLE;
    CHECK(vi_create(device, &ci, &guest_allocator, &chain) == VK_SUCCESS, "客体建链");
    CHECK(swapchain_alloc_seen != NULL, "宿主交换链没走客体分配器（夹具前提）");
    CHECK(guest_present(chain, guest_acquire(chain)) == VK_SUCCESS && presents_on[1] == 1, "窗口 1 上屏一帧");

    for (int round = 1; round <= 3; round++) {
        int old = round, fresh = round + 1;
        // 切后台前最后 acquire 了一张图还没 present（客机冻结在它渲染途中）
        uint32_t held = guest_acquire(chain);
        uint64_t quarantined0 = atomic_load(&quarantined_frees);
        unsigned guest_ui0 = guest_calls_on_ui;
        void *old_block = NULL;   // 撤销要拆的那条宿主交换链的客体块
        for (unsigned j = 0; j < nchains; j++) if (chains[j].live && chains[j].surface->window == &windows[old]) old_block = chains[j].block;
        CHECK(old_block != NULL, "第 %d 轮：窗口 %d 上应有一条带客体块的宿主交换链（夹具前提）", round, old);
        const unsigned old_freed0 = guest_freed_count(old_block);
        home();
        // ①
        CHECK(revoke_why == NULL, "第 %d 轮：撤销回了原因 %s", round, revoke_why);
        CHECK(revoke_rc == 0 && revoke_ms < 500, "第 %d 轮：s2a_wsi_revoke → %d，用了 %.1f ms（期望 0、远小于 1000 ms）", round, revoke_rc, revoke_ms);
        CHECK(live_chains_on(&windows[old]) == 0, "第 %d 轮：撤销返回时窗口 %d 上还有宿主交换链", round, old);
        CHECK(windows[old].refs == 0, "第 %d 轮：撤销返回时窗口 %d 还有 %d 个引用（宿主 surface / 租约没还干净）", round, old, windows[old].refs);
        CHECK(guest_calls_on_ui == guest_ui0, "第 %d 轮：撤销线程上调用了客体分配器 %u 次（客机已冻结，应 0 次）", round, guest_calls_on_ui - guest_ui0);
        CHECK(atomic_load(&quarantined_frees) == quarantined0 + 1, "第 %d 轮：撤销线程上释放的客体块应进隔离 1 个 → %llu", round,
              (unsigned long long)(atomic_load(&quarantined_frees) - quarantined0));
        CHECK(atomic_load(&deferred_count) == 1 && guest_freed_count(old_block) == old_freed0,
              "第 %d 轮：撤销后隔离区现存应 1 条、客体块还没交还 → 现存 %zu、已交还 %u 次", round,
              atomic_load(&deferred_count), guest_freed_count(old_block) - old_freed0);
        windows[old].dead = 1;   // surfaceDestroyed 返回后系统销毁窗口：再碰就是 touch() 里的红
        // ②
        unsigned empty0 = empty_submits, presents0 = presents_on[old];
        CHECK(guest_present(chain, held) == VK_SUCCESS, "第 %d 轮：撤销后交上来的那一帧应回成功（丢帧）", round);
        CHECK(empty_submits == empty0 + 1 && presents_on[old] == presents0, "第 %d 轮：丢帧应只交 1 个空 submit、不上屏", round);
        // ③
        offer(fresh);
        unsigned before = presents_on[fresh];
        CHECK(guest_present(chain, guest_acquire(chain)) == VK_SUCCESS, "第 %d 轮：回前台 present", round);
        CHECK(presents_on[fresh] == before + 1 && live_chains_on(&windows[fresh]) == 1,
              "第 %d 轮：回前台应在窗口 %d 上重建一条宿主交换链并上屏 → 上屏 %u、交换链 %d", round, fresh, presents_on[fresh] - before, live_chains_on(&windows[fresh]));
        // ③'
        CHECK(atomic_load(&deferred_count) == 0, "第 %d 轮：回前台后隔离区现存应回到 0 → %zu", round, atomic_load(&deferred_count));
        CHECK(guest_freed_count(old_block) == old_freed0 + 1 && guest_frees_on_ui == 0,
              "第 %d 轮：撤销时隔离的客体块应在客体线程上交还客体分配器 1 次 → %u 次（撤销线程上 %u 次）", round,
              guest_freed_count(old_block) - old_freed0, guest_frees_on_ui);
        // 客体问能力：拿到的是新窗口的结果（客体句柄换成当前宿主 surface）
        VkSurfaceCapabilitiesKHR c;
        CHECK(surface_capabilities(wsi_physical, gs, &c) == VK_SUCCESS && c.minImageCount == S2A_VI_IMAGES, "第 %d 轮：客体问能力", round);
        printf("ok 第 %d 轮：撤销 %.1f ms、丢 1 帧、窗口 %d 重建并上屏\n", round, revoke_ms, fresh);
    }
    // ⑤
    CHECK(vi_destroy(device, chain, &guest_allocator) == VK_SUCCESS, "客体销毁交换链");
    destroy_surface_admitted(instance, gs, NULL);
    CHECK(live_chains() == 0 && live_surfaces() == 0, "收尾：宿主交换链 %d 条、surface %d 个（期望 0 / 0）", live_chains(), live_surfaces());
    CHECK(windows[4].refs == 1, "收尾：窗口 4 只剩租约自己的引用 → %d", windows[4].refs);
    CHECK(atomic_load(&deferred_count) == 0 && atomic_load(&deferred_released) == 3,
          "收尾：隔离区现存 %zu（期望 0）、累计交还 %llu 条（期望 3：每轮一块）", atomic_load(&deferred_count),
          (unsigned long long)atomic_load(&deferred_released));
    puts("PASS 切后台拆宿主交换链并归还窗口、回前台重建，来回 3 次；客体句柄不变、撤销线程不调客体分配器、隔离的客体块回前台交还（现存回 0）");
    return 0;
}
