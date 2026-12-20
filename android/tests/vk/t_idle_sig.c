// SPDX-License-Identifier: Apache-2.0
// Drive production allocation and collection with memory types that Lavapipe
// doesn't necessarily offer. Incoherent data only appears on invalidation.
#include <vulkan/vulkan.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
static uint8_t host[16384], gpu[16384];
static unsigned reject_cached, skipped;
static unsigned chosen, invalidations, bad, calls, ok_last, fail_invalidate;
static uint64_t signature;
static VkDeviceSize mapped;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %d %s\n", __LINE__, #x); ++bad; } } while (0)
VkResult vkCreateBuffer(VkDevice d, const VkBufferCreateInfo *bi, const VkAllocationCallbacks *a, VkBuffer *buf) {
    CHECK(bi->size == sizeof host); *buf = (VkBuffer)(uintptr_t)1; return VK_SUCCESS;
}
void vkGetBufferMemoryRequirements(VkDevice d, VkBuffer b, VkMemoryRequirements *req) {
    *req = (VkMemoryRequirements){sizeof host + 256, 256, 7};
}
VkResult vkAllocateMemory(VkDevice d, const VkMemoryAllocateInfo *ai, const VkAllocationCallbacks *a, VkDeviceMemory *m) {
    if (reject_cached && ai->memoryTypeIndex == 2) { skipped++; return VK_ERROR_OUT_OF_DEVICE_MEMORY; }
    chosen = ai->memoryTypeIndex; *m = (VkDeviceMemory)(uintptr_t)(1 + chosen); return VK_SUCCESS;
}
VkResult vkBindBufferMemory(VkDevice d, VkBuffer b, VkDeviceMemory m, VkDeviceSize off) { return VK_SUCCESS; }
__attribute__((noinline)) VkResult vkMapMemory(VkDevice d, VkDeviceMemory m, VkDeviceSize off, VkDeviceSize len, VkMemoryMapFlags flags, void **out) {
    CHECK(off == 0); mapped = len; *out = host; return VK_SUCCESS;
}
VkResult vkInvalidateMappedMemoryRanges(VkDevice d, uint32_t count, const VkMappedMemoryRange *range) {
    CHECK(mapped == VK_WHOLE_SIZE && count == 1 && range->offset == 0 && range->size == VK_WHOLE_SIZE);
    CHECK(range->sType == VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE && range->memory == (VkDeviceMemory)(uintptr_t)(1 + chosen));
    ++invalidations;
    if (fail_invalidate) return VK_ERROR_MEMORY_MAP_FAILED;
    memcpy(host, gpu, sizeof host);
    return VK_SUCCESS;
}
#include "../../native/nvn/backend_vulkan.c"
void nvn_plat_log(int level, const char *c, const char *msg) { (void)level; (void)c; (void)msg; }
void s2a_idle_note_sig(uint64_t sig, int ok) { calls++; signature = sig; ok_last = ok; }
static uint64_t reference(uint32_t w, uint32_t h) {
    uint32_t dim[2] = {w,h};
    uint64_t hash = 1469598103934665603ULL;
    for (size_t i=0; i<sizeof dim; i++) hash = (hash ^ ((uint8_t *)dim)[i]) * 1099511628211ULL;
    for (size_t i=0; i<w*h*4; i++) hash = (hash ^ gpu[i]) * 1099511628211ULL;
    return hash;
}
int main(void) {
    static struct s2a_vk_device dev;
    g.dev = &dev;
    const unsigned visible = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, coherent = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    const unsigned cached = VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    dev.memory.memoryTypeCount = 4;
    dev.memory.memoryTypes[0].propertyFlags = visible | coherent;
    dev.memory.memoryTypes[1].propertyFlags = cached;
    dev.memory.memoryTypes[3].propertyFlags = visible | cached | coherent; // incompatible typeBits
    for (unsigned mode=0; mode<3; ++mode) {
        dev.memory.memoryTypes[2].propertyFlags = mode == 0 ? visible | cached : mode == 1 ? visible | cached | coherent : 0;
        struct isig_slot *s = &g_isig.s[mode];
        CHECK(isig_slot_open(s));
        CHECK(chosen == (mode == 2 ? 0u : 2u));
        for (unsigned x=1; x<=64; ++x) {
            unsigned y = x == 64 ? 64 : 1 + x * 13 % 64;
            for (unsigned k=0; k<sizeof gpu; k++) gpu[k] = (uint8_t)((k * 139u + x) ^ (k >> 7));
            if (!mode) memset(host, 0, sizeof host); else memcpy(host, gpu, sizeof host);
            unsigned prev = calls, inv = invalidations;
            s->w=x; s->h=y; s->seq=2; s->pending=1;
            g.wsi_done=1; idle_sig_collect();
            CHECK(calls == prev && inv == invalidations && s->pending);
            g.wsi_done=2; idle_sig_collect();
            CHECK(calls == prev+1 && ok_last && !s->pending && !s->seq);
            CHECK(inv + !mode == invalidations);
            CHECK(signature == reference(x,y));
        }
        if (!mode) {
            fail_invalidate=1; s->seq=1; s->pending=1; idle_sig_collect();
            CHECK(!ok_last && !signature && !s->pending && !s->seq);
            fail_invalidate=0;
        }
    }
    reject_cached = 1;
    dev.memory.memoryTypes[2].propertyFlags = visible | cached;
    struct isig_slot fallback = {0};
    CHECK(isig_slot_open(&fallback) && skipped == 1 && chosen == 0 && fallback.flags == (visible | coherent));
    CHECK(calls == 193 && invalidations == 65 && g_isig.reported == 193);
    // 缩略链每级尺寸要等于 Vulkan 的 mip 尺寸 max(1, d0 >> l)（期望按规范手写）：1600x900 的源第 0 级 800x450，
    //   往下 400x225、200x112、100x56、50x28，到两边 ≤ 64 共 5 级。原先对半向上取整得 113 / 57 / 29，缩放拷贝与拷回越界（#3323）
    {
        static const uint32_t want_w[5] = {800, 400, 200, 100, 50}, want_h[5] = {450, 225, 112, 56, 28};
        CHECK(isig_levels(800, 450) == 5);
        uint32_t x = 800, y = 450;
        for (int l = 1; l < 5; l++) { x = isig_half(x); y = isig_half(y); CHECK(x == want_w[l] && y == want_h[l]); }
        CHECK(isig_half(1) == 1 && isig_half(3) == 1 && isig_levels(64, 64) == 1 && isig_levels(65, 1) == 2);
    }
    printf("idle-sig 192 hashes + invalidate failure, calls=%u invalidations=%u errors=%u\n",calls,invalidations,bad);
    return bad != 0;
}
