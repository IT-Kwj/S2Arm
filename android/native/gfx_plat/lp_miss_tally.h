// 出包预编库没取到的程序：逐键记全（键 8 字节 + 没有 / 坏 + 原因），由「程序累计」的分时窗口把新增的成批打出、原因按类计数。
// 逐条即时打印仍只打前几条（nvk_shader.c libpack_get 的 nm）；这里不限量：不同键记到 LPM_CAP 个，超出的只计数、照实写「没记下」。
//   12-21 之鉴：一局 995 个「坏」只逐条打了 6 条，证不了某个键在旧版上是不是也失败。
// 只依赖 libc，单测直接 include（android/tests/lp_miss_tally_test.c）。
#ifndef S2A_LP_MISS_TALLY_H
#define S2A_LP_MISS_TALLY_H
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum { LPM_CAP = 8192, LPM_REASONS = 48, LPM_REASON_LEN = 120, LPM_LINE = 900 };
struct lpm_ent { uint8_t key[8]; uint8_t bad, reason; };
static struct {
    pthread_mutex_t mu;
    struct lpm_ent e[LPM_CAP];
    uint32_t n, printed, dropped, dropped_printed, nr;
    char reason[LPM_REASONS][LPM_REASON_LEN];
    uint32_t rcount[LPM_REASONS][2];   // [原因][0 没有 / 1 坏]：不同键数
} g_lpm = { .mu = PTHREAD_MUTEX_INITIALIZER };

static int lpm_ishex(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }
// 原因文字：去掉打头的 16 位十六进制键（库给的原因常以键开头），截在 UTF-8 字符边界
static void lpm_reason_of(const char *why, char *out, size_t on) {
    const char *s = why ? why : "";
    int i = 0; while (i < 16 && lpm_ishex(s[i])) i++;
    if (i == 16 && s[16] == ' ') s += 17;
    size_t n = strlen(s); if (n > on - 1) { n = on - 1; while (n && ((unsigned char)s[n] & 0xC0) == 0x80) n--; }
    memcpy(out, s, n); out[n] = 0;
}
static void lpm_note(const uint8_t key[8], int bad, const char *why) {
    char r[LPM_REASON_LEN]; lpm_reason_of(why, r, sizeof r);
    pthread_mutex_lock(&g_lpm.mu);
    uint32_t ri = 0;
    while (ri < g_lpm.nr && strcmp(g_lpm.reason[ri], r)) ri++;
    if (ri == g_lpm.nr) {
        if (g_lpm.nr < LPM_REASONS - 1) memcpy(g_lpm.reason[g_lpm.nr++], r, sizeof r);
        else {   // 原因种类满了：并进最后一格「其它原因」
            ri = LPM_REASONS - 1;
            if (g_lpm.nr < LPM_REASONS) snprintf(g_lpm.reason[g_lpm.nr++], LPM_REASON_LEN, "其它原因（种类超过 %d）", LPM_REASONS - 1);
        }
    }
    bad = bad ? 1 : 0;
    for (uint32_t i = 0; i < g_lpm.n; i++)
        if (g_lpm.e[i].bad == bad && g_lpm.e[i].reason == ri && !memcmp(g_lpm.e[i].key, key, 8)) { pthread_mutex_unlock(&g_lpm.mu); return; }
    if (g_lpm.n < LPM_CAP) { struct lpm_ent *e = &g_lpm.e[g_lpm.n++]; memcpy(e->key, key, 8); e->bad = (uint8_t)bad; e->reason = (uint8_t)ri; }
    else g_lpm.dropped++;
    g_lpm.rcount[ri][bad]++;
    pthread_mutex_unlock(&g_lpm.mu);
}
// 有新增才打：先一行（过长就分行）汇总 = 累计不同键数 + 每类原因的键数；再把新增的键逐个列出（每行约 LPM_LINE 字节）。
//   全局读数 = 各窗口明细行的并集；最后一次汇总即局末数。返回打了几行。
static int lpm_flush(void (*emit)(const char *line)) {
    char b[LPM_LINE + LPM_REASON_LEN + 64]; int lines = 0;
    pthread_mutex_lock(&g_lpm.mu);
    if (g_lpm.n == g_lpm.printed && g_lpm.dropped == g_lpm.dropped_printed) { pthread_mutex_unlock(&g_lpm.mu); return 0; }
    uint32_t tot[2] = {0, 0};
    for (uint32_t r = 0; r < g_lpm.nr; r++) { tot[0] += g_lpm.rcount[r][0]; tot[1] += g_lpm.rcount[r][1]; }
    size_t o = (size_t)snprintf(b, sizeof b, "出包预编库没取到汇总：不同键 没有 %u / 坏 %u（逐个记下 %u、超上限没记下 %u）；按原因：",
                                tot[0], tot[1], g_lpm.n, g_lpm.dropped);
    for (uint32_t r = 0; r < g_lpm.nr; r++)
        for (int k = 0; k < 2; k++) {
            if (!g_lpm.rcount[r][k]) continue;
            char seg[LPM_REASON_LEN + 48];
            snprintf(seg, sizeof seg, "〔原因%u〕%s %s ×%u；", r, k ? "坏" : "没有", g_lpm.reason[r], g_lpm.rcount[r][k]);
            if (o + strlen(seg) > LPM_LINE) { emit(b); lines++; o = (size_t)snprintf(b, sizeof b, "出包预编库没取到汇总（续）："); }
            o += (size_t)snprintf(b + o, sizeof b - o, "%s", seg);
        }
    emit(b); lines++;
    uint32_t i = g_lpm.printed;
    while (i < g_lpm.n) {
        o = (size_t)snprintf(b, sizeof b, "出包预编库没取到明细 第 %u 起：", i + 1);
        while (i < g_lpm.n && o + 32 < LPM_LINE) {
            const struct lpm_ent *e = &g_lpm.e[i++];
            o += (size_t)snprintf(b + o, sizeof b - o, "%02x%02x%02x%02x%02x%02x%02x%02x %s%u；", e->key[0], e->key[1], e->key[2], e->key[3],
                                  e->key[4], e->key[5], e->key[6], e->key[7], e->bad ? "坏" : "没有", e->reason);
        }
        emit(b); lines++;
    }
    g_lpm.printed = g_lpm.n; g_lpm.dropped_printed = g_lpm.dropped;
    pthread_mutex_unlock(&g_lpm.mu);
    return lines;
}
#endif
