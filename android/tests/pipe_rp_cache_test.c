// SPDX-License-Identifier: Apache-2.0
// 真后端的三个表，驱动换成带会合点的桩。只有所有建造者同时进入 vkCreate* 才放行。
#define _POSIX_C_SOURCE 200809L
#ifdef __APPLE__
// 本用例不执行 DQ 线程，声明只供编译已裁剪的 Linux 线程代码。
#include <pthread.h>
#include <time.h>
typedef pthread_mutex_t pthread_spinlock_t;
extern int pthread_spin_init(pthread_spinlock_t *, int);
extern int pthread_spin_lock(pthread_spinlock_t *);
extern int pthread_spin_unlock(pthread_spinlock_t *);
extern int pthread_condattr_setclock(pthread_condattr_t *, clockid_t);
extern int pthread_getcpuclockid(pthread_t, clockid_t *);
#endif
#include <stdlib.h>
static int fail_alloc;
static void *test_alloc(size_t size) { return fail_alloc ? NULL : malloc(size); }
#undef _POSIX_C_SOURCE  // glibc 的 _GNU_SOURCE 会重设它，由后端按自己的值定义
#define malloc test_alloc
#include "backend_vulkan.c"
#undef malloc
#undef vkCreateRenderPass
#undef vkDestroyRenderPass
#undef vkCreateDescriptorSetLayout
#undef vkDestroyDescriptorSetLayout
#undef vkDestroyPipelineLayout
#undef vkDestroyPipeline

enum { RP, DS, PL, KINDS, THREADS = 12, LIMIT = 16384 };
static unsigned made[KINDS], gone[KINDS], entered[KINDS], serial, bad, poison, racing;
static unsigned live[LIMIT];
static pthread_mutex_t spy_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t spy_cv = PTHREAD_COND_INITIALIZER;
static int fails;
#define EXPECT(ok, name) do { if (!(ok)) { puts("FAIL: " name); fails++; } } while (0)

static void check_unlocked(unsigned kind) {
    if (racing) return;  // 其它线程可能正查表。单线程验锁，并发档用会合点反证。
    pthread_mutex_t *mu = kind == DS ? &g_dlay_mu : &g_playout_mu;
    if (kind == RP) mu = &g_pipe_pass_mu;
    if (pthread_mutex_trylock(mu)) { puts("FAIL: driver under cache mutex"); fails++; }
    else pthread_mutex_unlock(mu);
}

static uintptr_t issue(unsigned kind) {
    check_unlocked(kind);
    pthread_mutex_lock(&spy_mu);
    if (racing) {
        entered[kind]++;
        pthread_cond_broadcast(&spy_cv);
        while (entered[kind] < THREADS) pthread_cond_wait(&spy_cv, &spy_mu);
    }
    unsigned id = ++serial;
    if (id >= LIMIT) abort();
    if (!poison) { live[id] = kind + 1; made[kind]++; }
    pthread_mutex_unlock(&spy_mu);
    return id;
}
static void retire(unsigned kind, uintptr_t id) {
    check_unlocked(kind);
    pthread_mutex_lock(&spy_mu);
    if (id >= LIMIT || live[id] != kind + 1) bad++;
    else { live[id] = 0; gone[kind]++; }
    pthread_mutex_unlock(&spy_mu);
}
#define FAKE_OBJECT(type, kind) \
VKAPI_ATTR VkResult VKAPI_CALL vkCreate##type(VkDevice d, const Vk##type##CreateInfo *ci, const VkAllocationCallbacks *a, Vk##type *out) { \
    *out = (Vk##type)issue(kind); return poison ? VK_ERROR_OUT_OF_HOST_MEMORY : VK_SUCCESS; \
} \
VKAPI_ATTR void VKAPI_CALL vkDestroy##type(VkDevice d, Vk##type o, const VkAllocationCallbacks *a) { retire(kind, (uintptr_t)o); }
FAKE_OBJECT(RenderPass, RP)
FAKE_OBJECT(DescriptorSetLayout, DS)
FAKE_OBJECT(PipelineLayout, PL)
VKAPI_ATTR void VKAPI_CALL vkDestroyPipeline(VkDevice d, VkPipeline p, const VkAllocationCallbacks *a) { abort(); }
void nvn_plat_log(int level, const char *cls, const char *text) { (void)level; (void)cls; (void)text; }
VkFormat nvn_vk_tex_format(uint32_t n) { return (VkFormat)n; }

static nvn_gpu_pipe_desc desc(unsigned tag) {
    nvn_gpu_pipe_desc d = {0};
    d.cfmt[0] = VK_FORMAT_R8G8B8A8_UNORM;
    d.cfmt[3] = tag;
    d.dfmt = VK_FORMAT_D32_SFLOAT;
    d.samples = 1;
    return d;
}
struct answer { VkRenderPass rp; struct dset_lay *ds; struct pipe_lay *pl; int rc; };
static struct answer answers[THREADS];
static void *worker(void *ctx) {
    struct answer *r = ctx;
    unsigned rev = (unsigned)(r - answers) & 1u;
    nvn_gpu_pipe_desc d = desc(VK_FORMAT_R16_SFLOAT);
    d.prim = rev;
    int oom;
    r->rp = pipe_pass_get(&d, &oom);
    const VkDescriptorSetLayoutBinding b[] = {
        {rev, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, NULL},
        {1u - rev, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, NULL},
    };
    r->ds = dlay_get(b, 2, &oom);
    if (!r->ds) abort();
    const VkPushConstantRange pr[] = {
        {VK_SHADER_STAGE_VERTEX_BIT, 0, 16}, {VK_SHADER_STAGE_FRAGMENT_BIT, 16, 16}
    };
    const VkPushConstantRange ranges[] = {pr[rev], pr[1u - rev]};
    VkResult vr;
    r->pl = playout_get(0, 1, &r->ds->dsl, 2, ranges, &vr);
    r->rc = r->rp && r->ds && r->pl && !oom && vr == VK_SUCCESS;
    return NULL;
}
static void finish(void) {
    pipe_pass_close();
    playout_close();
    dlay_close();
    EXPECT(!bad && g_dslt_n == 0, "no duplicate or poisoned destroy and no stale descriptor counts");
    for (unsigned k = 0; k < KINDS; k++) EXPECT(made[k] == gone[k], "close reclaims each owned handle");
    EXPECT(g_dlay_made == g_dlay_gone && g_playout_made == g_playout_gone, "layout owner counters balanced");
}
int main(void) {
    g.d = (VkDevice)(uintptr_t)1;
    nvn_gpu_pipe_desc d = desc(VK_FORMAT_R16_SFLOAT);
    int oom;
    VkResult vr;
    fail_alloc = 1;
    EXPECT(!pipe_pass_get(&d, &oom) && oom, "pass cache allocation failure");
    fail_alloc = 0;
    poison = 1;
    EXPECT(!pipe_pass_get(&d, &oom) && !oom, "failed render pass creation not cached");
    EXPECT(!dlay_get(NULL, 0, &oom) && !oom, "descriptor driver failure");
    EXPECT(!playout_get(0, 0, NULL, 0, NULL, &vr) && vr == VK_ERROR_OUT_OF_HOST_MEMORY, "layout driver failure");
    poison = 0;
    VkRenderPass p = pipe_pass_get(&d, &oom);
    EXPECT(p && pipe_pass_get(&d, &oom) == p, "reuse same pass");
    d.samples = 0;
    d.sfmt = VK_FORMAT_S8_UINT;
    EXPECT(pipe_pass_get(&d, &oom) == p, "implicit one sample and depth takes precedence");
    d.dfmt = 0;
    VkRenderPass stencil = pipe_pass_get(&d, &oom);
    EXPECT(stencil && stencil != p, "different depth stencil");
    d.sfmt = 0;
    EXPECT(pipe_pass_get(&d, &oom) != stencil, "stencil only distinct from absent");
    d = desc(VK_FORMAT_R16_SFLOAT);
    d.cfmt[2] = d.cfmt[3]; d.cfmt[3] = 0;
    EXPECT(pipe_pass_get(&d, &oom) != p, "color slot holes");
    d = desc(VK_FORMAT_R32_SFLOAT);
    EXPECT(pipe_pass_get(&d, &oom) != p, "color format");
    d = desc(VK_FORMAT_R16_SFLOAT); d.samples = 4;
    EXPECT(pipe_pass_get(&d, &oom) != p, "sample count");
    d.samples = 1;
    g.pass_overlap = 1;
    EXPECT(pipe_pass_get(&d, &oom) != p, "pass overlap");
    g.pass_overlap = 0;
    EXPECT(pipe_pass_get(&d, &oom) == p, "original pass remains");
    nvn_gpu_pipe_desc empty = {0};
    EXPECT(pipe_pass_get(&empty, &oom) != p, "zero attachment dummy");
    struct nvn_gpu_pipe_s *probe = calloc(1, sizeof *probe);
    probe->pass = p;
    destroy_pipe_objects(probe);
    EXPECT(live[(uintptr_t)p] && pipe_pass_get(&d, &oom) == p, "discarded probe only borrowed the pass");
    EXPECT(dlay_get(NULL, 0, &oom) && playout_get(0, 0, NULL, 0, NULL, &vr), "retry failed layouts");
    if (fails) return 1;
    // 超过桶数，强制颜色槽撞桶；同时跨过两种布局表的多次扩容。
    struct answer saved[128];
    for (int lap = 0; lap < 2; lap++) for (unsigned i = 0; i < 128; i++) {
        nvn_gpu_pipe_desc key = {0};
        for (unsigned bit = 0; bit < 7; bit++)
            if (i & (1u << bit)) key.cfmt[bit] = VK_FORMAT_R8_UNORM;
        const VkDescriptorSetLayoutBinding b = {i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
        struct dset_lay *ds = dlay_get(&b, 1, &oom);
        struct pipe_lay *pl = ds ? playout_get(0, 1, &ds->dsl, 0, NULL, &vr) : NULL;
        VkRenderPass rp = pipe_pass_get(&key, &oom);
        EXPECT(ds && pl && rp, "grow beyond initial buckets");
        if (!lap) {
            saved[i] = (struct answer){rp, ds, pl, 1};
            for (unsigned j = 0; j < i; j++)
                EXPECT(rp != saved[j].rp && ds != saved[j].ds && pl != saved[j].pl, "different full keys");
        } else {
            EXPECT(rp == saved[i].rp && ds == saved[i].ds && pl == saved[i].pl, "find after collisions and growth");
        }
    }
    finish();
    for (int round = 0; round < 8; round++) {
        const uint64_t ds = g_dlay_made, pl = g_playout_made;
        const uint64_t asks = g_playout_ask, hits = g_playout_hit;
        const uint64_t drains = atomic_load(&g_dq_drain_calls);
        memset(entered, 0, sizeof entered);
        racing = 1;
        pthread_t th[THREADS];
        for (int i = 0; i < THREADS; i++) if (pthread_create(&th[i], NULL, worker, &answers[i])) abort();
        for (int i = 0; i < THREADS; i++) pthread_join(th[i], NULL);
        racing = 0;
        for (int i = 0; i < THREADS; i++) {
            EXPECT(answers[i].rc && answers[i].rp == answers[0].rp, "one render pass winner");
            EXPECT(answers[i].ds == answers[0].ds, "one descriptor layout winner");
            EXPECT(answers[i].pl == answers[0].pl, "one pipeline layout winner");
        }
        for (int k = 0; k < KINDS; k++) EXPECT(entered[k] == THREADS && made[k] == gone[k] + 1, "all losers retired");
        EXPECT(atomic_load(&g_dq_drain_calls) == drains, "unpublished losers never drain DQ");
        EXPECT(g_dlay_made == ds + 1 && g_dlay_ask == THREADS && g_dlay_hit == THREADS - 1, "descriptor winner counted once");
        EXPECT(g_playout_made == pl + 1 && g_playout_ask == asks + THREADS && g_playout_hit == hits + THREADS - 1, "pipeline layout winner counted once");
        finish();
    }
    printf("pipe_rp_cache: 8 x 12 workers, created/destroyed %u/%u %u/%u %u/%u, failures=%d\n",
           made[RP], gone[RP], made[DS], gone[DS], made[PL], gone[PL], fails);
    return !!fails;
}
