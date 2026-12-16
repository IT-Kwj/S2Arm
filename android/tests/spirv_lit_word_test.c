// 合成单测：s2a_spirv_sample_only_ex 的 skip_lit（spirv_sampler_use.h s2a_spirv_lit_word）。
//   函数体里的字面量（OpExtInst 指令号、OpCompositeExtract 下标、取图操作数掩码）撞上贴图变量 / 载入值的编号时：
//   开关开 → 能证明只按归一化坐标采样；开关关（旧口径）→ 证明不了。负对照：真 OpImageFetch、真 OpImageQueryLod，开关开着也证明不了。
//   编：cc -I android/native/gfx_plat android/tests/spirv_lit_word_test.c && ./a.out
//   先红：-DOLD_HEADER（只有旧的 s2a_spirv_sample_only，skip_lit 不起作用）时撞号三项变红。
#include <stdio.h>
#include <string.h>
#include "spirv_sampler_use.h"
#ifdef OLD_HEADER
#define s2a_spirv_sample_only_ex(w, b, s, bi, lit) ((void)(lit), s2a_spirv_sample_only(w, b, s, bi))
#endif

// 编号：2 = 载入的采样贴图（故意取 2，撞 Lod 掩码 / 下标 2）；32 = 贴图变量（撞 GLSL.std.450 的 32 号指令）
enum { X = 2, F = 3, IMG = 4, SI = 5, P = 6, V2 = 7, V4 = 8, VO = 9, FN = 10, E = 11, C = 12, CO = 13, R = 14, FUN = 15, L = 16,
       EI = 17, XE = 18, IM = 19, Q = 20, INT = 21, V2I = 22, CI = 23, VAR = 32, BOUND = 40 };
static uint32_t m[512]; static size_t n;
static void ins(unsigned op, unsigned cnt, ...) {
    __builtin_va_list ap; __builtin_va_start(ap, cnt);
    m[n++] = (cnt << 16) | op;
    for (unsigned i = 1; i < cnt; i++) m[n++] = __builtin_va_arg(ap, uint32_t);
    __builtin_va_end(ap);
}
// body：0 = 只采样；1 = 加 OpExtInst 32 号；2 = 加 OpCompositeExtract 下标 2；3 = 显式 LOD 采样（掩码 2）；4 = 真取纹素；5 = 真 QueryLod
static size_t build(int body) {
    n = 0;
    m[n++] = 0x07230203u; m[n++] = 0x00010300u; m[n++] = 0; m[n++] = BOUND; m[n++] = 0;
    ins(11, 6, E, 0x4c534c47u, 0x6474732eu, 0x3035342eu, 0);   // OpExtInstImport "GLSL.std.450"
    ins(71, 4, VAR, 34, 0); ins(71, 4, VAR, 33, 5);           // DescriptorSet 0 / Binding 5
    ins(22, 3, F, 32); ins(21, 4, INT, 32, 1);
    ins(25, 9, IMG, F, 1, 0, 0, 0, 1, 0);                    // OpTypeImage 2D sampled
    ins(27, 3, SI, IMG); ins(32, 4, P, 0, SI); ins(23, 4, V2, F, 2); ins(23, 4, V4, F, 4); ins(23, 4, V2I, INT, 2);
    ins(19, 2, VO); ins(33, 3, FN, VO); ins(43, 4, F, C, 0x3f000000u); ins(59, 4, P, VAR, 0);
    ins(54, 5, VO, FUN, 0, FN); ins(248, 2, L);
    ins(61, 4, SI, X, VAR); ins(80, 5, V2, CO, C, C);
    if (body == 3) ins(88, 7, V4, R, X, CO, 2, C);           // OpImageSampleExplicitLod … Lod(2) C
    else ins(87, 5, V4, R, X, CO);
    if (body == 1) ins(12, 6, F, EI, E, VAR, C);             // OpExtInst %E 32（InverseSqrt）
    if (body == 2) ins(81, 5, F, XE, R, X);                  // OpCompositeExtract %r 2
    if (body == 4) { ins(100, 4, IMG, IM, X); ins(80, 5, V2I, CI, INT, INT); ins(95, 5, V4, Q, IM, CI); }   // OpImage → OpImageFetch
    if (body == 5) ins(105, 5, V2, Q, X, CO);                // OpImageQueryLod
    ins(253, 1); ins(56, 1);
    return n * 4;
}
static int fails;
static void check(int ok, const char *what) { printf("%s %s\n", ok ? "ok  " : "FAIL", what); fails += !ok; }
int main(void) {
    size_t b;
    b = build(0); check(s2a_spirv_sample_only_ex(m, b, 0, 5, 0) && s2a_spirv_sample_only_ex(m, b, 0, 5, 1), "只采样：开关开 / 关都能证明");
    static const char *nm[] = {0, "OpExtInst 指令号 32 撞贴图变量", "OpCompositeExtract 下标 2 撞载入值", "取图操作数掩码 Lod=2 撞载入值"};
    for (int k = 1; k <= 3; k++) {
        b = build(k); char t[160];
        snprintf(t, sizeof t, "%s：开关开能证明", nm[k]); check(s2a_spirv_sample_only_ex(m, b, 0, 5, 1), t);
        snprintf(t, sizeof t, "%s：开关关证明不了（旧口径）", nm[k]); check(!s2a_spirv_sample_only_ex(m, b, 0, 5, 0), t);
    }
    printf("【负对照开始】\n");
    b = build(4); check(!s2a_spirv_sample_only_ex(m, b, 0, 5, 1) && !s2a_spirv_sample_only_ex(m, b, 0, 5, 0), "真 OpImageFetch：开关开 / 关都证明不了");
    b = build(5); check(!s2a_spirv_sample_only_ex(m, b, 0, 5, 1) && !s2a_spirv_sample_only_ex(m, b, 0, 5, 0), "真 OpImageQueryLod：开关开 / 关都证明不了");
    printf("【负对照结束】\n");
    printf(fails ? "红：%d 项\n" : "全绿\n", fails);
    return fails != 0;
}
