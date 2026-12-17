// 管线预热进度（S2Arm 10-30，维护者 批：首次进游戏的加载页界面归真机线，进度接口归画面线）。纯 C，不要 GPU：nvn_mtl.m 接线，graphics/nvn/tests/t_nvn_warm.c 单测。
//   加载页的「什么时候停止等待」归前端（真机 / 原生线，10-30 对齐）：nvn_mtl.m 每 50 ms 调前端实现的 s2a_front_warm_tick(done, total)，返回 1 = 现在进游戏
//   （剩下的转后台）、0 = 继续等；开始时调一次 (0, total)，整张清单编完时必调一次 (total, total)（前端据此记「本包已完整预热」）。没链前端时弱定义返回 −1，
//   用下面的护栏兜底（Mac、单测）。
//   宿主读 s2a_warm_progress（任何线程，读的是原子量和一个小环，O(1)，不碰出图线程）；玩家点「先开始玩」调 s2a_warm_play_now：剩下的清单转后台继续，
//   之后首遇的管线按现有的首遇路径（后台编、编好前这笔绘制跳过，同 #800 B 的近似顶替）。
//   预热缺省编完整张清单（去掉 10-26 的 15 秒硬上限）；护栏：长时间没有进展（DM_PSO_PREPARE_STALL_MS，缺省 20 秒）或总时长超过宽松上限
//   （DM_PSO_PREPARE_MAX_MS，缺省 30 秒；11-22 #502 起只管没有前端的宿主，有加载页前端时只由玩家「先开始玩」或前端的无进展护栏放行；0 = 不设）就交还宿主（剩下的转后台 DM_PSO_BG_THREADS 路 utility）
#pragma once
#include <stdint.h>

#include "s2a_warm.h"   // 宿主读的进度：s2a_warm_state、WARM_* / WARM_WHY_*、s2a_warm_progress（公开接口）
void s2a_warm_cloud_arrived(const char *path);  // ios/cloud_seed.m：云端管线种子写好时调（path = 写下的 pso_cloud.tsv）

// 云端管线种子按需建（11-29 #1842：0.6.11 把全体玩家的并集种子整张交给后台预热，iPad 上一款大型开放世界游戏（01007EF00011E000）8.7 万行 → 后台 2 路编 231 秒、常驻渲染管线 3 万条，
//   进程实占约 5.3 GB（0.6.10 约 3.9 GB）、系统压缩内存翻倍，30% 的 300 帧窗口 p95 超过 100 ms）：云端种子不再进整张预热，只当按程序查的表——
//   游戏登记一对着色器（顶点 + 片元，prog 登记在首次用它绘制之前）时，表里这一对的管线行才交给后台建，每行只建一次；没登记过的一行都不建。
//   这里只放下标：键 = 这一对的 64 位指纹（warm_od_hash），nvn_mtl.m 持 WarmTask 与锁
#include <stdlib.h>
//   分阶段登记的游戏（12-16 一款大型 3D 游戏：30357 次 ProgramSetShaders 全是 n = 1，顶点、片元各登记成一个程序，绘制时才绑成一对）一对都凑不出，
//   按对查 0 命中（云端种子 6535 条管线行，一局只交出 9 行）。另按单个阶段记账（sk / srow / sbit，warm_od_build_stage）：一行的顶点、片元都登记过了才交出去，
//   每行仍只交一次；整对一次登记的老路径不变
typedef struct { uint64_t *key; long *row; long n; uint8_t *claimed; long rows; uint64_t *sk; long *srow; uint8_t *sbit, *have, *need; long sn; } warm_od;
static inline uint64_t warm_od_hash(const char *vk, const char *fk) {   // FNV-1a，「顶点键|片元键」
    uint64_t h = 1469598103934665603ull; const char *p;
    for (p = vk ? vk : ""; *p; p++) { h ^= (uint8_t)*p; h *= 1099511628211ull; }
    h ^= '|'; h *= 1099511628211ull;
    for (p = fk ? fk : ""; *p; p++) { h ^= (uint8_t)*p; h *= 1099511628211ull; }
    return h;
}
static inline uint64_t warm_od_hash1(const char *k) {   // 单个阶段的键：FNV-1a；0 留给「没有」
    if (!k || !*k) return 0;
    uint64_t h = 1469598103934665603ull; for (const char *p = k; *p; p++) { h ^= (uint8_t)*p; h *= 1099511628211ull; }
    return h ? h : 1;
}
// 建下标：keys[i] = 第 i 行的键（不是管线行的传 0，不进表）。0 = 好，-1 = 内存不够
static inline int warm_od_build(warm_od *o, const uint64_t *keys, long rows) {
    long n = 0; for (long i = 0; i < rows; i++) n += keys[i] != 0;
    o->key = (uint64_t *)malloc((size_t)(n ? n : 1) * sizeof *o->key); o->row = (long *)malloc((size_t)(n ? n : 1) * sizeof *o->row);
    o->claimed = (uint8_t *)calloc((size_t)(rows ? rows : 1), 1); o->n = 0; o->rows = rows;
    if (!o->key || !o->row || !o->claimed) return -1;
    for (long i = 0; i < rows; i++) if (keys[i]) {   // 按键插入排序（同键按行号先后），查用二分
        long j = o->n++;
        while (j > 0 && o->key[j - 1] > keys[i]) { o->key[j] = o->key[j - 1]; o->row[j] = o->row[j - 1]; j--; }
        o->key[j] = keys[i]; o->row[j] = i;
    }
    return 0;
}
// 游戏登记了 key 这一对：表里这一对还没交出去的行记进 out（最多 cap 行）并标成已交，返回条数；没有这一对 / 都交过了返回 0
static inline long warm_od_bump(warm_od *o, uint64_t key, long *out, long cap) {
    if (!o->n || !key) return 0;
    long lo = 0, hi = o->n;
    while (lo < hi) { long m = (lo + hi) / 2; if (o->key[m] < key) lo = m + 1; else hi = m; }
    long got = 0;
    for (long i = lo; i < o->n && o->key[i] == key && got < cap; i++) { long r = o->row[i]; if (!o->claimed[r]) { o->claimed[r] = 1; out[got++] = r; } }
    return got;
}
// 按阶段的下标（warm_od_build 之后调）：vk[i] / fk[i] = 第 i 行顶点 / 片元的单阶段键（warm_od_hash1；没有 = 0）。只收 warm_od_build 收进表的行（键非 0），
//   need[i] = 这行要登记齐的阶段（1 顶点、2 片元）。0 = 好，-1 = 内存不够
typedef struct { uint64_t k; long r; uint8_t b; } warm_od_se;
static inline int warm_od_se_cmp(const void *a, const void *b) {
    const warm_od_se *x = (const warm_od_se *)a, *y = (const warm_od_se *)b;
    return x->k < y->k ? -1 : x->k > y->k ? 1 : x->r < y->r ? -1 : x->r > y->r ? 1 : (int)x->b - (int)y->b;
}
static inline int warm_od_build_stage(warm_od *o, const uint64_t *keys, const uint64_t *vk, const uint64_t *fk) {
    long rows = o->rows, m = 0;
    o->have = (uint8_t *)calloc((size_t)(rows ? rows : 1), 1); o->need = (uint8_t *)calloc((size_t)(rows ? rows : 1), 1);
    for (long i = 0; i < rows; i++) if (keys[i]) m += (vk[i] != 0) + (fk[i] != 0);
    warm_od_se *e = (warm_od_se *)malloc((size_t)(m ? m : 1) * sizeof *e);
    o->sk = (uint64_t *)malloc((size_t)(m ? m : 1) * sizeof *o->sk); o->srow = (long *)malloc((size_t)(m ? m : 1) * sizeof *o->srow); o->sbit = (uint8_t *)malloc((size_t)(m ? m : 1));
    if (!o->have || !o->need || !e || !o->sk || !o->srow || !o->sbit) { free(e); return -1; }
    long j = 0;
    for (long i = 0; i < rows; i++) if (keys[i]) {
        if (vk[i]) { e[j].k = vk[i]; e[j].r = i; e[j].b = 1; j++; o->need[i] |= 1; }
        if (fk[i]) { e[j].k = fk[i]; e[j].r = i; e[j].b = 2; j++; o->need[i] |= 2; }
    }
    qsort(e, (size_t)m, sizeof *e, warm_od_se_cmp);
    for (long i = 0; i < m; i++) { o->sk[i] = e[i].k; o->srow[i] = e[i].r; o->sbit[i] = e[i].b; }
    o->sn = m; free(e); return 0;
}
// 游戏登记了单个阶段 key（这个程序只有顶点或只有片元）：表里用到它的行记下「这一阶段到了」；两个阶段都到齐、还没交出去的行记进 out（最多 cap 行）并标成已交。
//   返回条数；= cap 时可能还有没交的，同一 key 再调接着交（记账幂等）
static inline long warm_od_stage(warm_od *o, uint64_t key, long *out, long cap) {
    if (!o->sn || !key) return 0;
    long lo = 0, hi = o->sn;
    while (lo < hi) { long m = (lo + hi) / 2; if (o->sk[m] < key) lo = m + 1; else hi = m; }
    long got = 0;
    for (long i = lo; i < o->sn && o->sk[i] == key; i++) {
        long r = o->srow[i]; o->have[r] |= o->sbit[i];
        if (got < cap && !o->claimed[r] && o->need[r] && (o->have[r] & o->need[r]) == o->need[r]) { o->claimed[r] = 1; out[got++] = r; }
    }
    return got;
}
static inline void warm_od_free(warm_od *o) {
    free(o->key); free(o->row); free(o->claimed); free(o->sk); free(o->srow); free(o->sbit); free(o->have); free(o->need);
    o->key = NULL; o->row = NULL; o->claimed = NULL; o->sk = NULL; o->srow = NULL; o->sbit = o->have = o->need = NULL; o->n = o->rows = o->sn = 0;
}
// 首装放行后的后台顺序（真首装，后台一局里编不完整张清单）：截断（首帧前台等那一段）之后 WARM_WIN_ROWS 行是窗口，窗内先编精确的——头 WARM_WIN_MESH 条网格（开场就要、单条最重）、
//   图形 / 计算照清单序、其余网格；着色器库行（kind 0）不进窗，和窗外的行一起排在窗口之后。窗外的先建基础那一遍（照旧）和它之后的精确遍，离内存上限余量 < WARM_ROLL_MIN 时不跑
//   （那一遍会把几万行的着色器库装进来），余量回来再接着；没轮到的首遇照旧跳过 / 等精确、后台建基础（nvn_hybrid.inc）
enum { WARM_WIN_ROWS = 1540, WARM_WIN_MESH = 42 };
#define WARM_ROLL_MIN (1536ull << 20)
// kind[i]：清单行种类（0 库 / 1 图形 / 2 计算 / 4 网格）；窗口 = [w0, w0 + WARM_WIN_ROWS) 截到 n。out 里按上面顺序放行号（至多 WARM_WIN_ROWS 个），返回个数
static inline long warm_win_order(const uint8_t *kind, long n, long w0, long *out) {
    long e = w0 + WARM_WIN_ROWS < n ? w0 + WARM_WIN_ROWS : n, m = 0, mesh = 0;
    for (long i = w0; i < e && mesh < WARM_WIN_MESH; i++) if (kind[i] == 4) { out[m++] = i; mesh++; }
    for (long i = w0; i < e; i++) if (kind[i] == 1 || kind[i] == 2) out[m++] = i;
    mesh = 0;
    for (long i = w0; i < e; i++) if (kind[i] == 4 && ++mesh > WARM_WIN_MESH) out[m++] = i;
    return m;
}
// 窗外的后台活低余量不跑：1 = 可以跑
static inline int warm_roll_ok(int has_avail, uint64_t avail) { return !has_avail || avail >= WARM_ROLL_MIN; }
void s2a_warm_play_now(void);                // 玩家点了「先开始玩」：加载页结束，剩下的转后台

// 加载页该不该交还宿主：优先玩家；其次长时间没进展（idle = 距上次完成数变化）；最后总时长。0 = 继续等
static inline int warm_hold_why(uint64_t el_ns, uint64_t idle_ns, int play, uint64_t lim_ns, uint64_t stall_ns) {
    if (play) return WARM_WHY_PLAYER;
    if (stall_ns && idle_ns >= stall_ns) return WARM_WHY_STALL;
    if (lim_ns && el_ns >= lim_ns) return WARM_WHY_LIMIT;
    return WARM_WHY_NONE;
}

// 速率的滑动窗口：每隔 ≥ WARM_RING_GAP_NS 记一个 (时刻, 完成数) 样本，环里留最近 WARM_RING_N 个
#define WARM_RING_N 32
#define WARM_RING_GAP_NS 100000000ull    // 0.1 秒
#define WARM_RATE_WIN_NS 2000000000ull   // 2 秒
typedef struct { uint64_t t[WARM_RING_N]; long d[WARM_RING_N]; int n, h; } warm_ring;   // h：下一个写入位置
static inline void warm_ring_add(warm_ring *r, uint64_t t, long d) {
    if (r->n) { int last = (r->h + WARM_RING_N - 1) % WARM_RING_N; if (t < r->t[last] + WARM_RING_GAP_NS) return; }
    r->t[r->h] = t; r->d[r->h] = d; r->h = (r->h + 1) % WARM_RING_N; if (r->n < WARM_RING_N) r->n++;
}
// now 时刻完成 done 行：取窗口内最早的样本，(done − 它的完成数) / 间隔秒数；窗口里没有样本时用窗口之前最新的那个；没有样本或间隔为 0 返回 0
static inline double warm_ring_rate(const warm_ring *r, uint64_t now, long done, uint64_t win_ns) {
    int best = -1;
    for (int k = 0; k < r->n; k++) {
        int i = (r->h + WARM_RING_N - r->n + k) % WARM_RING_N;   // 从最老到最新
        if (r->t[i] > now) break;
        best = i; if (now - r->t[i] <= win_ns) break;   // 第一个落进窗口的就是窗口内最早的
    }
    if (best < 0 || now <= r->t[best]) return 0;
    return (double)(done - r->d[best]) * 1e9 / (double)(now - r->t[best]);
}
