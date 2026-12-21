// lp_miss_tally.h：没取到的程序逐键记全、去重、超上限计数、分时窗口只打新增。期望值按调用手算。
#include "../native/gfx_plat/lp_miss_tally.h"
#include <stdlib.h>
static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; fprintf(stderr, "FAIL %s:%d ", __FILE__, __LINE__); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)
static char out[64][LPM_LINE + 256]; static int nout;
static void emit(const char *l) { if (nout < 64) snprintf(out[nout++], sizeof out[0], "%s", l); }
static int any(const char *needle) { for (int i = 0; i < nout; i++) if (strstr(out[i], needle)) return 1; return 0; }
static void key(uint8_t k[8], uint32_t v) { memset(k, 0, 8); k[0] = (uint8_t)(v >> 24); k[1] = (uint8_t)(v >> 16); k[2] = (uint8_t)(v >> 8); k[3] = (uint8_t)v; }
int main(void) {
    uint8_t k[8];
    // ① 7 个不同键（超过逐条打印的 6 条），其中一个重复记两次 → 汇总 7 个
    key(k, 0xa039399e); lpm_note(k, 0, "a039399e6336de1b _b.json has no SSBO window variant");
    for (uint32_t i = 0; i < 6; i++) { key(k, 0x10000000u + i); lpm_note(k, 1, "_b.spv int64_type_used: uses Int64"); }
    key(k, 0x10000000u); lpm_note(k, 1, "_b.spv int64_type_used: uses Int64");   // 重复
    CHECK(lpm_flush(emit) == 2, "① 汇总 1 行 + 明细 1 行（got %d 行）", nout);
    CHECK(any("没有 1 / 坏 6（逐个记下 7、超上限没记下 0）"), "① 汇总数：%s", out[0]);
    CHECK(any("〔原因0〕没有 _b.json has no SSBO window variant ×1"), "① 原因去掉打头键：%s", out[0]);
    CHECK(any("〔原因1〕坏 _b.spv int64_type_used: uses Int64 ×6"), "① 坏按原因计 6：%s", out[0]);
    CHECK(any("a039399e00000000 没有0") && any("1000000500000000 坏1"), "① 明细列全 7 键：%s", out[1]);
    // ② 没有新增 → 不打
    nout = 0; CHECK(lpm_flush(emit) == 0 && nout == 0, "② 无新增不打（got %d）", nout);
    // ③ 新增 1 个 → 明细只列新增
    key(k, 0x3a26262e); lpm_note(k, 1, "3a26262e00000000 unsupported physical memory operation or pool binding");
    nout = 0; lpm_flush(emit);
    CHECK(nout == 2 && strstr(out[1], "第 8 起") && strstr(out[1], "3a26262e00000000 坏2") && !strstr(out[1], "a039399e"), "③ 只列新增：%s", nout > 1 ? out[1] : "");
    // ④ 灌满上限：多出的只计数；明细分多行、每行不超 LPM_LINE + 余量
    for (uint32_t i = 0; i < LPM_CAP + 5; i++) { key(k, 0x20000000u + i); lpm_note(k, 1, "x"); }
    nout = 0; int ln = lpm_flush(emit);
    char want[160]; snprintf(want, sizeof want, "逐个记下 %d、超上限没记下 %d", LPM_CAP, 8 + 5);
    CHECK(any(want), "④ 上限计数 %s：%s", want, out[0]);
    snprintf(want, sizeof want, "坏 x ×%d", LPM_CAP + 5);
    CHECK(any(want), "④ 原因计数含没记下的：%s", out[0]);
    CHECK(ln > 2, "④ 明细分行（got %d）", ln);
    // ⑤ 原因截断在 UTF-8 边界（不出半个汉字）
    char longr[400] = ""; for (int i = 0; i < 60; i++) strcat(longr, "汉");
    char r[LPM_REASON_LEN]; lpm_reason_of(longr, r, sizeof r);
    CHECK(strlen(r) % 3 == 0 && strlen(r) <= LPM_REASON_LEN - 1, "⑤ 截在字符边界（长 %zu）", strlen(r));
    if (fails) { fprintf(stderr, "lp_miss_tally_test: %d 项红\n", fails); return 1; }
    puts("lp_miss_tally_test: 全过"); return 0;
}
