// SPDX-License-Identifier: Apache-2.0
// Vulkan API doubles. Exercise the production free list under sanitizers without a driver JIT.
#include <assert.h>
#include "nvn_vk_bcdec.c"

struct fake_pool {
    void *sets[BC_REC_SETS_PER_POOL];
    uint32_t allocated;
};

static unsigned created, destroyed, alloc_calls;

VkResult vkCreateDescriptorPool(VkDevice dev, const VkDescriptorPoolCreateInfo *info,
                                const VkAllocationCallbacks *cb, VkDescriptorPool *out) {
    assert(info->maxSets == BC_REC_SETS_PER_POOL);
    assert(!info->flags);
    *out = (VkDescriptorPool)calloc(1, sizeof(struct fake_pool));
    assert(*out);
    created++;
    return VK_SUCCESS;
}

VkResult vkAllocateDescriptorSets(VkDevice dev, const VkDescriptorSetAllocateInfo *info, VkDescriptorSet *sets) {
    struct fake_pool *pool = (struct fake_pool *)info->descriptorPool;
    assert(info->descriptorSetCount == BC_REC_BATCH);
    assert(info->descriptorSetCount <= BC_REC_SETS_PER_POOL - pool->allocated);
    for (unsigned i = 0; i < info->descriptorSetCount; i++) {
        void *set = malloc(1);
        assert(set);
        pool->sets[pool->allocated++] = set;
        sets[i] = (VkDescriptorSet)set;
    }
    alloc_calls++;
    return VK_SUCCESS;
}

void vkDestroyDescriptorPool(VkDevice dev, VkDescriptorPool handle, const VkAllocationCallbacks *cb) {
    struct fake_pool *pool = (struct fake_pool *)handle;
    for (unsigned i = 0; i < pool->allocated; i++) free(pool->sets[i]);
    free(pool);
    destroyed++;
}

// Handle lifetime is exercised on the real Vulkan path in t_bc_desc_pool.c.
#define UNEXPECTED_RESOURCE(type, name) \
    void name(VkDevice dev, type handle, const VkAllocationCallbacks *cb) { abort(); }
UNEXPECTED_RESOURCE(VkImageView, vkDestroyImageView)
UNEXPECTED_RESOURCE(VkImage, vkDestroyImage)
UNEXPECTED_RESOURCE(VkDeviceMemory, vkFreeMemory)

enum { THREADS = 4, EACH = 130, ROUNDS = 25 };
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t ready = PTHREAD_COND_INITIALIZER;
static unsigned arrivals, active_count;
static VkDescriptorSet active[THREADS * EACH];

static void *borrow_return(void *ctx) {
    struct nvn_vk_bcdec *bc = ctx;
    struct nvn_vk_bcdec_rec rec[EACH] = {0};
    struct s2a_vk_device dev = {0};
    for (unsigned i = 0; i < EACH; i++) {
        assert(bc_rec_set_alloc(bc, dev.device, &rec[i]) == 0);
        pthread_mutex_lock(&mu);
        for (unsigned j = 0; j < active_count; j++) assert(active[j] != rec[i].ds);
        active[active_count++] = rec[i].ds;
        pthread_mutex_unlock(&mu);
    }
    pthread_mutex_lock(&mu);
    if (++arrivals == THREADS) pthread_cond_broadcast(&ready);
    while (arrivals < THREADS) pthread_cond_wait(&ready, &mu);
    pthread_mutex_unlock(&mu);
    for (unsigned i = 0; i < EACH; i++) {
        pthread_mutex_lock(&mu);
        unsigned j = 0;
        while (j < active_count && active[j] != rec[i].ds) j++;
        assert(j < active_count);
        active[j] = active[--active_count];
        pthread_mutex_unlock(&mu);
        nvn_vk_bcdec_rec_free(&dev, &rec[i]);
        assert(!rec[i].ds && !rec[i].pool_block);
    }
    return NULL;
}

int main(void) {
    struct nvn_vk_bcdec decoder = {0};
    const unsigned expected_calls = (THREADS * EACH + BC_REC_BATCH - 1) / BC_REC_BATCH;
    for (unsigned round = 0; round < ROUNDS; round++) {
        pthread_t threads[THREADS];
        arrivals = 0;
        for (unsigned i = 0; i < THREADS; i++) assert(!pthread_create(&threads[i], NULL, borrow_return, &decoder));
        for (unsigned i = 0; i < THREADS; i++) assert(!pthread_join(threads[i], NULL));
        assert(active_count == 0 && alloc_calls == expected_calls);
        for (struct nvn_vk_bcdec_pool *p = decoder.rec_pools; p; p = p->next)
            assert(!p->used && p->spare_count == ((struct fake_pool *)p->handle)->allocated);
    }
    while (decoder.rec_pools) {
        struct nvn_vk_bcdec_pool *pool = decoder.rec_pools;
        decoder.rec_pools = pool->next;
        bc_rec_pool_destroy(VK_NULL_HANDLE, pool);
    }
    assert(created == destroyed);
    printf("BC freelist concurrency: rounds=%u threads=%u borrows=%u driver_alloc_calls=%u pools=%u/%u\n",
           ROUNDS, THREADS, ROUNDS * THREADS * EACH, alloc_calls, created, destroyed);
    return 0;
}
