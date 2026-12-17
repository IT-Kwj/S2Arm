// 改写语义代数（runtime/rewriter/rewrite_gen.h）与装载时就地补改（android/native/module.c s2a_module_gen_upgrade / s2a_module_map_mem）。
// 期望值全按 A64 编码手算（不跑被测实现）：
//   autiasp d50323bf / paciasp d503233f / pacibsp d503237f → nop d503201f；retaa d65f0bff / retab d65f0fff → ret d65f03c0；
//   braa x1, x2 d71f0822 → br x1 d61f0020；blraaz x3 d63f087f → blr x3 d63f0060；
//   ldraa x0, [x1, #8] f8201420 → ldr x0, [x1, #8] f9400420；ldraa x0, [x1, #-4096] f8600420 单条普通取数表达不了（要补丁岛）；
//   bti c d503245f、nop、ret、add 不是指针认证指令，原样。
#include "module.h"
#include "../../runtime/rewriter/rewrite_gen.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

#define NOP 0xd503201fu
#define AUTIASP 0xd50323bfu
#define PACIASP 0xd503233fu
#define PACIBSP 0xd503237fu
#define BTI_C 0xd503245fu
#define RET 0xd65f03c0u
#define RETAA 0xd65f0bffu
#define RETAB 0xd65f0fffu
#define BRAA_X1_X2 0xd71f0822u
#define BR_X1 0xd61f0020u
#define BLRAAZ_X3 0xd63f087fu
#define BLR_X3 0xd63f0060u
#define LDRAA_8 0xf8201420u
#define LDR_8 0xf9400420u
#define LDRAA_FAR 0xf8600420u
#define ADD 0x91000420u   // add x0, x1, #1

static uint32_t rd(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static void wr(uint8_t *p, uint32_t w) { p[0] = (uint8_t)w; p[1] = (uint8_t)(w >> 8); p[2] = (uint8_t)(w >> 16); p[3] = (uint8_t)(w >> 24); }

static void words(void) {
    static const uint32_t cases[][3] = {   // 原字、期望回值、期望新字
        {AUTIASP, 1, NOP}, {PACIASP, 1, NOP}, {PACIBSP, 1, NOP}, {RETAA, 1, RET}, {RETAB, 1, RET},
        {BRAA_X1_X2, 1, BR_X1}, {BLRAAZ_X3, 1, BLR_X3}, {LDRAA_8, 1, LDR_8}, {LDRAA_FAR, 2, LDRAA_FAR},
        {BTI_C, 0, BTI_C}, {NOP, 0, NOP}, {RET, 0, RET}, {ADD, 0, ADD},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        uint32_t nw = cases[i][0]; const char *kind = "";
        int r = s2a_pac_word(cases[i][0], &nw, &kind);
        if (r != (int)cases[i][1] || (r == 1 && nw != cases[i][2]))
            fprintf(stderr, "字 %08x：期望回 %u 新字 %08x，实得回 %d 新字 %08x\n", cases[i][0], cases[i][1], cases[i][2], r, nw);
        CHECK(r == (int)cases[i][1]);
        if (r == 1) CHECK(nw == cases[i][2]);
    }
}

static const char head[] = "# BUILD_ID\t00\n# TARGET\tandroid\n# REWRITE_ABI\tandroid-sp-safe-v1\n";
static const char body[] = "# PATCH_OFF\t0x8000\n# KEY_PAGE_OFF\t0x4000\n# KEY_PAGE_SIZE\t0x4000\n# TEXT_END\t0x1000\n# RO_OFF\t0x1000\n"
                           "# DATA_OFF\t0x2000\n# KEY_K18_IDX\t0\n# KEY_KTLS_IDX\t1\n# KEY_KTLR_IDX\t2\n# KEY_KGATE_IDX\t3\n";

static int layout(const char *gen_line, struct s2a_module_layout *l, char *err, size_t n) {
    char text[1024];
    snprintf(text, sizeof text, "%s%s%s", head, gen_line, body);
    return s2a_module_layout_mem(text, strlen(text), "t", l, err, n);
}

static void header(void) {
    struct s2a_module_layout l; char err[256];
    CHECK(!layout("", &l, err, sizeof err) && l.rewrite_gen == 1);                                // 12-06 以前的改写器：没有这一行
    CHECK(!layout("# REWRITE_GEN\t2\n", &l, err, sizeof err) && l.rewrite_gen == 2);
    CHECK(layout("# REWRITE_GEN\t3\n", &l, err, sizeof err) == ENOEXEC);                           // 比本 App 新：拒装
    CHECK(layout("# REWRITE_GEN\t2\n# REWRITE_GEN\t2\n", &l, err, sizeof err) == EINVAL);          // 重复
    CHECK(layout("# REWRITE_GEN\t0\n", &l, err, sizeof err) == EINVAL);
}

static void upgrade(void) {
    struct s2a_module_layout l; char err[512];
    CHECK(!layout("", &l, err, sizeof err));
    uint8_t text[0x1000], patch[64], patch2[64];
    for (size_t i = 0; i < sizeof text; i += 4) wr(text + i, ADD);
    for (size_t i = 0; i < sizeof patch; i += 4) { wr(patch + i, ADD); wr(patch2 + i, ADD); }
    wr(text + 0x100, PACIASP); wr(text + 0x104, AUTIASP); wr(text + 0x108, RETAA); wr(text + 0x10c, BRAA_X1_X2); wr(text + 0x110, LDRAA_8);
    wr(text + 0x114, BTI_C);
    wr(text + 0xffc, AUTIASP);   // 代码段最后一个字
    wr(patch + 8, PACIBSP);      // 旧改写器搬进补丁岛的原指令
    wr(patch2 + 4, RETAB);
    CHECK(!s2a_module_gen_upgrade("t", &l, text, patch, sizeof patch, patch2, sizeof patch2, err, sizeof err));
    CHECK(rd(text + 0x100) == NOP && rd(text + 0x104) == NOP && rd(text + 0x108) == RET && rd(text + 0x10c) == BR_X1);
    CHECK(rd(text + 0x110) == LDR_8 && rd(text + 0x114) == BTI_C && rd(text + 0xffc) == NOP && rd(text + 0x118) == ADD);
    CHECK(rd(patch + 8) == NOP && rd(patch2 + 4) == RET && rd(patch) == ADD);

    // 已是当前代：一个字不动
    CHECK(!layout("# REWRITE_GEN\t2\n", &l, err, sizeof err));
    wr(text + 0x100, AUTIASP);
    CHECK(!s2a_module_gen_upgrade("t", &l, text, patch, sizeof patch, NULL, 0, err, sizeof err) && rd(text + 0x100) == AUTIASP);

    // 要补丁岛的 ldraa：手机上补不了，拒装、原因写明
    CHECK(!layout("", &l, err, sizeof err));
    wr(patch + 16, LDRAA_FAR);
    CHECK(s2a_module_gen_upgrade("t", &l, text, patch, sizeof patch, NULL, 0, err, sizeof err) == ENOEXEC);
    CHECK(strstr(err, "ldraa") && strstr(err, "重新出"));

    // NRO 头 [4, 0x80) 是数据（同改写器 pac_strip）：头里的 PAC 形字不动，0x80 起照改
    uint8_t nro[0x1000];
    for (size_t i = 0; i < sizeof nro; i += 4) wr(nro + i, ADD);
    memcpy(nro + 0x10, "NRO0", 4);
    wr(nro + 0x40, AUTIASP); wr(nro + 0x80, AUTIASP); wr(nro, AUTIASP);
    CHECK(!s2a_module_gen_upgrade("t", &l, nro, NULL, 0, NULL, 0, err, sizeof err));
    CHECK(rd(nro + 0x40) == AUTIASP && rd(nro + 0x80) == NOP && rd(nro) == NOP);
}

// 接线：s2a_module_map_mem 装一个代数 1 的近布局模块，装好的代码页上 autiasp 已是 nop、补丁岛里的 pacibsp 已是 nop，文件字节没动
static void mapped(void) {
    char fx[1024]; snprintf(fx, sizeof fx, "%s%s", head, body);
    size_t sz = 0x8000 + 0x40;
    uint8_t *img = calloc(1, sz);
    for (size_t i = 0; i < 0x1000; i += 4) wr(img + i, ADD);
    wr(img + 0x200, AUTIASP);
    wr(img + 0x8000 + 0x10, PACIBSP);
    static const uint64_t slots[S2A_KEY_N] = {0x188, 0x198, 0x1a8, 0x1b8};
    struct s2a_module m; char err[512] = "";
    int e = s2a_module_map_mem("t", fx, strlen(fx), img, sz, slots, &m, err, sizeof err);
    if (e) fprintf(stderr, "映射失败 %d：%s\n", e, err);
    CHECK(!e);
    if (!e) {
        CHECK(rd(m.base + 0x200) == NOP && rd(m.base + 0x8000 + 0x10) == NOP && rd(m.base + 0x204) == ADD);
        s2a_module_unmap(&m);
    }
    CHECK(rd(img + 0x200) == AUTIASP && rd(img + 0x8000 + 0x10) == PACIBSP);   // 只改私有拷贝
    free(img);
}

int main(void) {
    words();
    header();
    upgrade();
    mapped();
    if (failures) { fprintf(stderr, "rewrite_gen_test：%d 处失败\n", failures); return 1; }
    puts("rewrite_gen_test：全过（13 个字 + 表头 5 例 + 补改 4 组 + 映射接线）");
    return 0;
}
