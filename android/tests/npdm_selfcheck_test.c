// 起局按 NPDM 停 32 位款（#3323；android/native/runtime/platform/selfcheck_android.inc s2a_selfcheck_npdm）的宿主单测。
//   期望按 NPDM 格式（switchbrew：META +0x0C 位 0 = AArch64、位 1–3 = 地址空间类型 0 32 位 / 1 36 位 / 2 32 位无保留区 / 3 39 位）逐条写死，
//   不跑被测实现推：布局只支持 AArch64 + 类型 1 / 3，其余停局并给对应原因开头。由 npdm_selfcheck_test.sh 编译运行。
#include "../native/runtime/platform/selfcheck_android.inc"
int s2a_window_ok(void) { return 1; }
void s2a_window_get(uint64_t *base, uint64_t *size) { *base = 0; *size = 0; }
const s2a_host_api_v1 *s2a_host_get(void) { return NULL; }

static int fails;
static void npdm(const char *path, const char *magic, uint8_t flags) {
    uint8_t m[0x80] = {0}; memcpy(m, magic, 4); m[0x0C] = flags;
    FILE *f = fopen(path, "wb"); fwrite(m, 1, sizeof m, f); fclose(f);
}
// want_ok：1 放行；0 停局且原因以 want_why 开头
static void check(const char *dir, const char *magic, uint8_t flags, int want_ok, const char *want_why) {
    char p[512]; snprintf(p, sizeof p, "%s/main.npdm", dir); npdm(p, magic, flags);
    int ok = s2a_selfcheck_npdm(p);
    const char *why = s2a_selfcheck_hint();
    if (ok != want_ok || (!want_ok && strncmp(why, want_why, strlen(want_why)))) {
        printf("【红】NPDM 标志 %#04x 魔数 %.4s：期望 %s%s → 真结果 %s（%s）\n", flags, magic, want_ok ? "放行" : "停局：", want_ok ? "" : want_why,
               ok ? "放行" : "停局", why);
        fails++;
    } else printf("期望 %s → 真结果 一致：NPDM 标志 %#04x 魔数 %.4s\n", want_ok ? "放行" : want_why, flags, magic);
}

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    const char *d = argv[1];
    check(d, "META", 0x07, 1, NULL);                    // AArch64 + 39 位
    check(d, "META", 0x03, 1, NULL);                    // AArch64 + 36 位
    check(d, "META", 0x04, 0, S2A_NPDM_AARCH32_WHY);    // AArch32 + 32 位无保留区（#3323 那款即此）
    check(d, "META", 0x00, 0, S2A_NPDM_AARCH32_WHY);    // AArch32 + 32 位
    check(d, "META", 0x06, 0, S2A_NPDM_AARCH32_WHY);    // AArch32 + 39 位：指令集单独停
    check(d, "META", 0x01, 0, S2A_NPDM_AS32_WHY);       // AArch64 + 32 位
    check(d, "META", 0x05, 0, S2A_NPDM_AS32_WHY);       // AArch64 + 32 位无保留区
    check(d, "META", 0x09, 0, "unsupported game: NPDM address space type 4 is undefined");
    check(d, "XXXX", 0x04, 1, NULL);                    // 不是 META：不拦，交给装模块时报具名原因
    char p[512]; snprintf(p, sizeof p, "%s/none.npdm", d);
    int ok = s2a_selfcheck_npdm(p);
    if (ok != 1) { printf("【红】读不到 NPDM：期望 放行 → 真结果 停局\n"); fails++; } else printf("期望 放行 → 真结果 一致：读不到 NPDM\n");
    printf("%s：%d 条不符（共 10 条）\n", fails ? "【红】NPDM 停局" : "NPDM 停局全对", fails);
    return fails != 0;
}
