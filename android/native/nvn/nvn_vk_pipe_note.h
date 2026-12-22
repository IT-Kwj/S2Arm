// 建图形管线时的致命注记补充：管线状态摘要（只给 backend_vulkan.c 的 pipe_fatal_note 用；纯格式化，单测 android/tests/nvn_vk_pipe_note_test.c 直接调）。
// 为什么要：Mali 族「驱动建图形管线时崩」（libGLES_mali.so，doing=pipe）一类，同一对 vs / fs 在 G720 r44p1、G1-Ultra r54p1、G925 r49p1 上都崩，
//   但这几支着色器的 SPIR-V 本身（能力 / 装饰 / 执行模式 / 指令种类 / 接口 / spirv-val）和同款其余几千支分不出来。剩下能分的是建管线时一起交给驱动的状态，
//   原先致命行只有各阶段键，看不到。这里把状态压成一段短文本跟在注记后面（致命行 doing= 那段），下一张同类诊断卡就能比崩 / 不崩两边的状态。
// 格式（各字段十六进制，空格分隔，缺省值也照写、方便按列比）：
//   st prim=<NVN 图元> ms=<采样数> c=<槽>:<NVNformat>[b<src_rgb>.<dst_rgb>.<eq_rgb>/<src_a>.<dst_a>.<eq_a>],…（只列有格式的槽；b… 只在该槽开混合时有）
//      lo=<逻辑操作> z=<深度格式>/<模板格式> va=<个数>:<fmt>,…（只列有格式的属性） sp=<各阶段特化常量个数 vs/fs/gs/tcs/tes> ld=<late_depth> rd=<光栅丢弃>
//   超出 cap 就截断（snprintf 有界），返回写出的字节数（不含结尾 0）。
#pragma once
#include <stddef.h>
#include <stdio.h>
#include "nvn_backend.h"

static inline size_t nvk_pipe_state_note(char *b, size_t cap, const nvn_gpu_pipe_desc *d) {
    if (!b || !cap) return 0;
    b[0] = 0;
    size_t o = 0;
#define NVK_PN(...) do { if (o < cap) { int k_ = snprintf(b + o, cap - o, __VA_ARGS__); if (k_ > 0) o += (size_t)k_; if (o >= cap) o = cap - 1; } } while (0)
    NVK_PN("st prim=%x ms=%x c=", d->prim, d->samples);
    int first = 1;
    for (unsigned i = 0; i < 8; ++i) {
        if (!d->cfmt[i]) continue;
        NVK_PN("%s%u:%x", first ? "" : ",", i, d->cfmt[i]);
        first = 0;
        if ((d->color.blend_en >> i) & 1u) {
            const blend_st *bl = &d->blend[i];
            NVK_PN("b%x.%x.%x/%x.%x.%x", (unsigned)bl->src_rgb, (unsigned)bl->dst_rgb, (unsigned)bl->eq_rgb,
                   (unsigned)bl->src_a, (unsigned)bl->dst_a, (unsigned)bl->eq_a);
        }
    }
    if (first) NVK_PN("-");
    unsigned nva = 0;
    for (unsigned i = 0; i < NVN_VATTR_MAX; ++i) nva += d->attr[i].fmt != 0;
    NVK_PN(" lo=%x z=%x/%x va=%u:", (unsigned)d->color.logic_op, d->dfmt, d->sfmt, nva);
    first = 1;
    for (unsigned i = 0; i < NVN_VATTR_MAX; ++i) {
        if (!d->attr[i].fmt) continue;
        NVK_PN("%s%x", first ? "" : ",", (unsigned)d->attr[i].fmt);
        first = 0;
    }
    if (first) NVK_PN("-");
    NVK_PN(" sp=%u/%u/%u/%u/%u ld=%u rd=%u", d->st[0].nspec, d->st[1].nspec, d->st[2].nspec, d->st[3].nspec, d->st[4].nspec,
           (unsigned)d->late_depth, (unsigned)d->rast_discard);
#undef NVK_PN
    return o;
}
