// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
#ifndef S2A_SPIRV_SAMPLER_USE_H
#define S2A_SPIRV_SAMPLER_USE_H
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
// 保守证明：单项 combined descriptor 只经 Load -> Image -> 不使用采样器的查询。
// 任意别的使用（含采样、gather、QueryLod、别名/函数参数）均不作此证明。
static inline int s2a_spirv_sampler_unused(const uint32_t *w, size_t bytes, unsigned set, unsigned binding) {
    if (!w || bytes < 20 || bytes % 4 || w[0] != 0x07230203u || !w[3] || w[3] > 65536) return 0;
    size_t words = bytes / 4;
    uint8_t *ids = calloc(w[3], 1);
    if (!ids) return 0;
    int result = 0; uint32_t var = 0, pointer = 0, sampled = 0, image = 0;
    for (size_t i = 5; i < words;) {
        unsigned n = w[i] >> 16, op = w[i] & 65535;
        if (!n || n > words - i) goto done;
        if (op == 71 && n == 4 && w[i + 1] < w[3]) {
            uint8_t *f = &ids[w[i + 1]];
            if (w[i + 2] == 34) *f |= w[i + 3] == set ? 1 : 4;
            if (w[i + 2] == 33) *f |= w[i + 3] == binding ? 2 : 8;
        }
        i += n;
    }
    for (size_t i = 5; i < words; i += w[i] >> 16) {
        unsigned n = w[i] >> 16, op = w[i] & 65535;
        if (op == 59 && n >= 4 && w[i + 2] < w[3] && ids[w[i + 2]] == 3 && w[i + 3] == 0) {
            if (var) goto done;
            var = w[i + 2]; pointer = w[i + 1];
        }
    }
    if (!var) goto done;
    for (size_t i = 5; i < words; i += w[i] >> 16)
        if ((w[i] & 65535) == 32 && (w[i] >> 16) == 4 && w[i + 1] == pointer && w[i + 2] == 0) sampled = w[i + 3];
    for (size_t i = 5; i < words; i += w[i] >> 16)
        if ((w[i] & 65535) == 27 && (w[i] >> 16) == 3 && w[i + 1] == sampled) image = w[i + 2];
    if (!image) goto done;
    for (uint32_t i = 0; i < w[3]; ++i) ids[i] = 0;
    int body = 0, loads = 0, queries = 0;
    for (size_t i = 5; i < words; i += w[i] >> 16) {
        unsigned n = w[i] >> 16, op = w[i] & 65535;
        if (op == 54) body = 1;
        if (body) for (unsigned j = 1; j < n; ++j) if (w[i + j] == var) {
            if (op != 61 || j != 3 || n != 4 || w[i + 1] != sampled || w[i + 2] >= w[3]) goto done;
            ids[w[i + 2]] |= 1; loads++;
        }
        if (op == 56) body = 0;
    }
    if (!loads) goto done;
    body = 0;
    for (size_t i = 5; i < words; i += w[i] >> 16) {
        unsigned n = w[i] >> 16, op = w[i] & 65535;
        if (op == 54) body = 1;
        if (body) for (unsigned j = 1; j < n; ++j) if (w[i + j] < w[3] && (ids[w[i + j]] & 1)) {
            if (op == 61 && j == 2) continue; // 定义位置不是使用。
            if (op != 100 || j != 3 || n != 4 || w[i + 1] != image || w[i + 2] >= w[3]) goto done;
            ids[w[i + 2]] |= 2;
        }
        if (op == 56) body = 0;
    }
    body = 0;
    for (size_t i = 5; i < words; i += w[i] >> 16) {
        unsigned n = w[i] >> 16, op = w[i] & 65535;
        if (op == 54) body = 1;
        if (body) for (unsigned j = 1; j < n; ++j) if (w[i + j] < w[3] && (ids[w[i + j]] & 2)) {
            if (op == 100 && j == 2) continue;
            if (j != 3 || !(op == 101 || op == 102 || op == 103 || op == 104 || op == 106 || op == 107)) goto done;
            queries++;
        }
        if (op == 56) body = 0;
    }
    result = queries > 0;
done:
    free(ids); return result;
}
// 内部分辨率（回放核心 rp_rscale.h）的保守证明：set / binding 这一项（组合采样贴图或分离的贴图）在函数体里只经
//   Load ->（SampledImage ->）ImageSample* / ImageGather / ImageDrefGather（含稀疏版）被读——都是归一化坐标，存储缩小了照样读得对。
//   任意别的使用（Image 取出图像再取纹素 / 查尺寸 / 查级、QueryLod、Fetch、Read、别名 / 函数参数 / Phi 等）都不作此证明。
//   没有任何读的项也算证明（读不到就谈不上读错）。找不到这一项的变量、或同一项有多个变量：0。
static inline int s2a_spirv_sample_op(unsigned op) {
    return (op >= 87 && op <= 94) || op == 96 || op == 97 || (op >= 305 && op <= 312) || op == 314 || op == 315;
}
// 指令第 j 个字（1 起）是字面量、不是结果号：s2a_spirv_sample_only_ex 的 skip_lit 用。只列函数体里会出现、而且字面量会撞上结果号的那些
//   （扩展指令号、取 / 插分量下标、换序分量、访存操作数、取图操作数掩码、结构化控制流 / 分支权重、OpSwitch 的 case 值、OpFunction 的控制字、OpLine）。
//   掩码后面跟的都是结果号，照常查。漏列只会多判「证明不了」（保守），不会多证明。
static inline int s2a_spirv_lit_word(unsigned op, unsigned j) {
    switch (op) {
    case 12: return j == 4;                        // OpExtInst 的指令号
    case 79: return j >= 5;                        // OpVectorShuffle 分量
    case 81: return j >= 4;                        // OpCompositeExtract 下标
    case 82: return j >= 5;                        // OpCompositeInsert 下标
    case 61: return j >= 4;                        // OpLoad 访存操作数
    case 62: case 63: return j >= 3;               // OpStore / OpCopyMemory 访存操作数
    case 87: case 88: case 91: case 92: case 95: case 98: return j == 5;   // 取图操作数掩码
    case 89: case 90: case 93: case 94: case 96: case 97: return j == 6;
    case 99: return j == 4;                        // OpImageWrite 掩码
    case 247: return j == 2;                       // OpSelectionMerge 控制字
    case 246: return j >= 3;                       // OpLoopMerge 控制字 / 参数
    case 251: return j >= 3 && (j - 3) % 2 == 0;   // OpSwitch 的 case 值
    case 54: return j == 3;                        // OpFunction 控制字
    case 8: return j >= 2;                         // OpLine
    case 250: return j >= 4;                       // OpBranchConditional 权重
    default: return 0;
    }
}
static inline int s2a_spirv_sample_only_ex(const uint32_t *w, size_t bytes, unsigned set, unsigned binding, int skip_lit);
static inline int s2a_spirv_sample_only(const uint32_t *w, size_t bytes, unsigned set, unsigned binding) {
    return s2a_spirv_sample_only_ex(w, bytes, set, binding, 0);
}
// skip_lit = 1：函数体里的字面量字（s2a_spirv_lit_word）不当结果号查——旧口径（0）把撞上变量 / 载入值编号的字面量
//   （最常见是 OpExtInst 的指令号，如 GLSL.std.450 的 32 号）当成「别的使用」判否。
static inline int s2a_spirv_sample_only_ex(const uint32_t *w, size_t bytes, unsigned set, unsigned binding, int skip_lit) {
    if (!w || bytes < 20 || bytes % 4 || w[0] != 0x07230203u || !w[3] || w[3] > 0x100000u) return 0;
    size_t words = bytes / 4;
    uint8_t *ids = calloc(w[3], 1);
    if (!ids) return 0;
    int result = 0; uint32_t var = 0;
    for (size_t i = 5; i < words;) {
        unsigned n = w[i] >> 16, op = w[i] & 65535;
        if (!n || n > words - i) goto done;
        if (op == 71 && n == 4 && w[i + 1] < w[3]) {
            uint8_t *f = &ids[w[i + 1]];
            if (w[i + 2] == 34) *f |= w[i + 3] == set ? 1 : 4;
            if (w[i + 2] == 33) *f |= w[i + 3] == binding ? 2 : 8;
        }
        i += n;
    }
    for (size_t i = 5; i < words; i += w[i] >> 16) {
        unsigned n = w[i] >> 16, op = w[i] & 65535;
        if (op == 59 && n >= 4 && w[i + 2] < w[3] && ids[w[i + 2]] == 3 && w[i + 3] == 0) {
            if (var) goto done;
            var = w[i + 2];
        }
    }
    if (!var) goto done;
    for (uint32_t i = 0; i < w[3]; ++i) ids[i] = 0;
    // 位 1 = 从这个变量 Load 出的值（采样贴图或图像），位 2 = 由它组成的 SampledImage
    for (int pass = 0; pass < 3; ++pass) {
        int body = 0;
        for (size_t i = 5; i < words; i += w[i] >> 16) {
            unsigned n = w[i] >> 16, op = w[i] & 65535;
            if (op == 54) body = 1;
            if (body) for (unsigned j = 1; j < n; ++j) {
                uint32_t id = w[i + j];
                if (skip_lit && s2a_spirv_lit_word(op, j)) continue;
                if (pass == 0) {
                    if (id != var) continue;
                    if (op != 61 || j != 3 || n < 4 || w[i + 2] >= w[3]) goto done;   // 只许 OpLoad（可带内存操作数）
                    ids[w[i + 2]] |= 1;
                } else {
                    const uint8_t want = pass == 1 ? 1 : 2;
                    if (id >= w[3] || !(ids[id] & want)) continue;
                    if ((op == 61 || op == 86) && j == 2) continue;   // 结果号是定义，不是使用
                    if (s2a_spirv_sample_op(op) && j == 3) continue;
                    if (pass == 1 && op == 86 && j == 3 && n == 5 && w[i + 2] < w[3]) { ids[w[i + 2]] |= 2; continue; }   // 分离的图像组成采样贴图
                    goto done;
                }
            }
            if (op == 56) body = 0;
        }
    }
    result = 1;
done:
    free(ids); return result;
}
// 内部分辨率（回放核心 rp_rscale.h）的取纹素倍率表：照 graphics/widen/shader/SpirvFetchScale.cs PatchY 的旧口径（不走尺寸表 ABI2）移植。
//   Vulkan 直连编译器不认尺寸表（DirectGpuAccessor.QueryHostSupportsTextureSizeTable = false），Ryujinx 给片元阶段的整数取图 / 尺寸查询插的是旧辅助函数：
//     TexelFetchScale(坐标分量, 缩放下标, 分量号)      = 坐标 × support.render_scale[1 + 缩放下标]（y 分量走 TexelFetchScaleY，读 render_scale_y）；
//     TextureSizeUnscale(尺寸分量, 缩放下标)           = 尺寸 ÷ |render_scale[1 + 缩放下标]|（y 走 TextureSizeUnscaleY）。
//   缩放下标是着色器自己的贴图描述符序号，回放不知道它对哪个绑定；这里从 SPIR-V 认出来：辅助函数 = 用非常量下标读支持缓冲第 5 / 11 个成员
//   （render_scale / render_scale_y）的函数；调用点的参数是局部变量指针，常量参数按「最近一次存进该指针的常量」读（Ryujinx GenerateCall）；
//   取图坐标向量由辅助函数结果拼成、尺寸分量来自尺寸查询结果的第几分量，顺着值追到 OpImageFetch / OpImageQuerySize 的图像，图像追到变量的 set / binding。
//   exact（返回 1）= 每次二维整数取图的坐标都经过辅助函数、每个取出的尺寸 x / y 分量都经过反缩放、下标与绑定一一对应、没有尺寸表辅助函数、没有写图像。
//   不 exact 时调用方一律按「证明不了」处理（缩放图被它读就退回原尺寸）。只分析片元阶段。
//   out[k] = {支持缓冲 render_scale 下标（1..72）, set, binding}；*n 为条数（最多 max）。
typedef struct { int index, set, binding; } s2a_fetch_scale;
typedef struct { int32_t binding, set, constv, storedv, img_binding, img_set, dim, hparams; uint32_t img_type; int32_t tkind, ta, tb; uint32_t torigin; uint16_t f; } s2a_fs_id;
enum { S2A_FS_INT = 1, S2A_FS_UNIFORM = 2, S2A_FS_HELPER = 4, S2A_FS_EXACT_HELPER = 8, S2A_FS_CONST = 16, S2A_FS_STORED = 32, S2A_FS_IMG = 64,
       S2A_FS_QUERIED = 128, S2A_FS_EXTRACTED = 256, S2A_FS_PENDING = 512, S2A_FS_DIM = 1024, S2A_FS_CNT_HELPER = 2048 };
enum { S2A_FT_NONE = 0, S2A_FT_FETCH_COMP, S2A_FT_FETCH_VEC, S2A_FT_SIZE_VEC, S2A_FT_SIZE_COMP };
static inline int s2a_fs_add(s2a_fetch_scale *out, int max, int *n, int index, int set, int binding) {
    for (int k = 0; k < *n; k++) {
        if (out[k].index == index && out[k].set == set && out[k].binding == binding) return 1;
        if (out[k].index == index || (out[k].set == set && out[k].binding == binding)) return 0;   // 一个下标两张图 / 一张图两个下标：认不准
    }
    if (*n >= max || index < 1 || index >= 73) return 0;
    out[*n].index = index; out[*n].set = set; out[*n].binding = binding; (*n)++;
    return 1;
}
static inline int s2a_spirv_fetch_scales_ex(const uint32_t *w, size_t bytes, int sup_set, int sup_binding, s2a_fetch_scale *out, int max, int *n_out, int *voff);
static inline int s2a_spirv_fetch_scales(const uint32_t *w, size_t bytes, int sup_set, int sup_binding, s2a_fetch_scale *out, int max, int *n_out) {
    return s2a_spirv_fetch_scales_ex(w, bytes, sup_set, sup_binding, out, max, n_out, NULL);
}
// voff 非空：顶点 / 几何阶段口径。Ryujinx 给非片元阶段插的辅助函数下标 = 1 + support.fragment_render_scale_count（第 4 个成员）+ 缩放下标，
//   这里认出「辅助函数里用常量下标读了第 4 个成员」的辅助函数（S2A_FS_CNT_HELPER），*voff = 1 表示用到的辅助函数全是带偏移的，
//   0 = 全不带（或一次没用），混用判不精确。out[k].index 仍是 1 + 缩放下标（不含偏移），偏移由调用方按片元项数加。
static inline int s2a_spirv_fetch_scales_ex(const uint32_t *w, size_t bytes, int sup_set, int sup_binding, s2a_fetch_scale *out, int max, int *n_out, int *voff) {
    *n_out = 0; if (voff) *voff = 0;
    int used_cnt = 0, used_plain = 0;
    if (!w || bytes < 20 || bytes % 4 || w[0] != 0x07230203u || !w[3] || w[3] > 0x100000u) return 0;
    const size_t words = bytes / 4; const uint32_t bound = w[3];
    s2a_fs_id *d = calloc(bound, sizeof *d);
    if (!d) return 0;
    for (uint32_t k = 0; k < bound; k++) { d[k].binding = d[k].set = -1; }
    int exact = 1, n = 0;
    uint32_t fn = 0; int fn_params = 0, fn_scale = 0, fn_exact = 0, fn_cnt = 0;
#define FS_ID(x) ((x) < bound)
    for (size_t i = 5; i < words;) {
        const uint32_t cnt = w[i] >> 16, op = w[i] & 0xffffu;
        if (!cnt || cnt > words - i) { exact = 0; goto done; }
        switch (op) {
        case 71: if (cnt >= 4 && FS_ID(w[i + 1])) { if (w[i + 2] == 33) d[w[i + 1]].binding = (int32_t)w[i + 3]; if (w[i + 2] == 34) d[w[i + 1]].set = (int32_t)w[i + 3]; } break;   // OpDecorate
        case 21: if (cnt >= 4 && FS_ID(w[i + 1]) && w[i + 2] == 32) d[w[i + 1]].f |= S2A_FS_INT; break;   // OpTypeInt 32
        case 25: if (cnt >= 9 && FS_ID(w[i + 1])) { d[w[i + 1]].dim = (int32_t)(w[i + 3] | (w[i + 5] ? 0x100u : 0) | (w[i + 6] ? 0x200u : 0)); d[w[i + 1]].f |= S2A_FS_DIM; } break;   // OpTypeImage
        case 27: if (cnt >= 3 && FS_ID(w[i + 1]) && FS_ID(w[i + 2]) && (d[w[i + 2]].f & S2A_FS_DIM)) { d[w[i + 1]].dim = d[w[i + 2]].dim; d[w[i + 1]].f |= S2A_FS_DIM; } break;   // OpTypeSampledImage
        case 43: if (cnt == 4 && FS_ID(w[i + 1]) && FS_ID(w[i + 2]) && (d[w[i + 1]].f & S2A_FS_INT)) { d[w[i + 2]].constv = (int32_t)w[i + 3]; d[w[i + 2]].f |= S2A_FS_CONST; } break;   // OpConstant
        case 59: if (cnt >= 4 && FS_ID(w[i + 2]) && w[i + 3] == 2) d[w[i + 2]].f |= S2A_FS_UNIFORM; break;   // OpVariable Uniform
        case 54: fn = w[i + 2]; fn_params = 0; fn_scale = 0; fn_exact = 0; fn_cnt = 0; break;   // OpFunction
        case 55: fn_params++; break;                                                // OpFunctionParameter
        case 65: case 66:                                                           // OpAccessChain / InBounds
            if (fn && cnt >= 6 && FS_ID(w[i + 3]) && FS_ID(w[i + 4]) && FS_ID(w[i + 5])) {
                const s2a_fs_id *b = &d[w[i + 3]], *m = &d[w[i + 4]];
                const int sup = (b->f & S2A_FS_UNIFORM) && b->binding == sup_binding && (b->set < 0 ? 0 : b->set) == sup_set;
                const int dyn = !(d[w[i + 5]].f & S2A_FS_CONST);
                if (sup && (m->f & S2A_FS_CONST) && dyn && cnt == 6 && (m->constv == 5 || m->constv == 11)) fn_scale = 1;   // render_scale / render_scale_y[非常量]
                if (sup && (m->f & S2A_FS_CONST) && dyn && cnt == 7 && m->constv == 12) { fn_scale = 1; fn_exact = 1; }     // 尺寸表 texture_sizes[i][axis]（直连不该有）
            }
            if (fn && cnt == 5 && FS_ID(w[i + 3]) && FS_ID(w[i + 4])) {   // support.fragment_render_scale_count（第 4 个成员，常量下标）
                const s2a_fs_id *b = &d[w[i + 3]], *m = &d[w[i + 4]];
                if ((b->f & S2A_FS_UNIFORM) && b->binding == sup_binding && (b->set < 0 ? 0 : b->set) == sup_set && (m->f & S2A_FS_CONST) && m->constv == 4) fn_cnt = 1;
            }
            break;
        case 56: if (fn && fn_scale && FS_ID(fn)) { d[fn].f |= S2A_FS_HELPER | (fn_exact ? S2A_FS_EXACT_HELPER : 0) | (fn_cnt ? S2A_FS_CNT_HELPER : 0); d[fn].hparams = fn_params; } fn = 0; break;   // OpFunctionEnd
        }
        i += cnt;
    }
    fn = 0;
    for (size_t i = 5; i < words; i += w[i] >> 16) {
        const uint32_t cnt = w[i] >> 16, op = w[i] & 0xffffu;
        if (op == 54) fn = w[i + 2];
        if (op == 56) fn = 0;
        if (fn && FS_ID(fn) && (d[fn].f & S2A_FS_HELPER)) continue;   // 辅助函数自己的函数体不看
        switch (op) {
        case 62:   // OpStore 指针 值
            if (cnt >= 3 && FS_ID(w[i + 1]) && FS_ID(w[i + 2])) {
                s2a_fs_id *p = &d[w[i + 1]]; const s2a_fs_id *v = &d[w[i + 2]];
                p->tkind = v->tkind; p->ta = v->ta; p->tb = v->tb; p->torigin = v->torigin;
                if (v->f & S2A_FS_CONST) { p->storedv = v->constv; p->f |= S2A_FS_STORED; } else p->f &= (uint16_t)~S2A_FS_STORED;
            }
            break;
        case 61:   // OpLoad 类型 结果 指针
            if (cnt >= 4 && FS_ID(w[i + 2]) && FS_ID(w[i + 3])) {
                s2a_fs_id *r = &d[w[i + 2]]; const s2a_fs_id *p = &d[w[i + 3]];
                if (p->tkind) { r->tkind = p->tkind; r->ta = p->ta; r->tb = p->tb; r->torigin = p->torigin; }
                if (p->binding >= 0) { r->img_binding = p->binding; r->img_set = p->set < 0 ? 0 : p->set; r->img_type = w[i + 1]; r->f |= S2A_FS_IMG; }
                else if (p->f & S2A_FS_IMG) { r->img_binding = p->img_binding; r->img_set = p->img_set; r->img_type = p->img_type; r->f |= S2A_FS_IMG; }
            }
            break;
        case 83: case 124:   // OpCopyObject / OpBitcast
            if (cnt >= 4 && FS_ID(w[i + 2]) && FS_ID(w[i + 3])) {
                s2a_fs_id *r = &d[w[i + 2]]; const s2a_fs_id *s = &d[w[i + 3]];
                if (s->tkind) { r->tkind = s->tkind; r->ta = s->ta; r->tb = s->tb; r->torigin = s->torigin; }
                if (s->f & S2A_FS_IMG) { r->img_binding = s->img_binding; r->img_set = s->img_set; r->img_type = s->img_type; r->f |= S2A_FS_IMG; }
            }
            break;
        case 128: case 130:   // OpIAdd / OpISub：缩放后的坐标再加偏移（偏移不缩放，同 Ryujinx）
            if (cnt >= 5 && FS_ID(w[i + 2]) && FS_ID(w[i + 3]) && FS_ID(w[i + 4])) {
                const s2a_fs_id *a = d[w[i + 3]].tkind == S2A_FT_FETCH_COMP ? &d[w[i + 3]] : d[w[i + 4]].tkind == S2A_FT_FETCH_COMP ? &d[w[i + 4]] : NULL;
                if (a) { s2a_fs_id *r = &d[w[i + 2]]; r->tkind = a->tkind; r->ta = a->ta; r->tb = a->tb; }
            }
            break;
        case 86: case 100:   // OpSampledImage / OpImage：图像来源跟着走
            if (cnt >= 4 && FS_ID(w[i + 2]) && FS_ID(w[i + 3]) && (d[w[i + 3]].f & S2A_FS_IMG)) {
                s2a_fs_id *r = &d[w[i + 2]]; r->img_binding = d[w[i + 3]].img_binding; r->img_set = d[w[i + 3]].img_set; r->img_type = w[i + 1]; r->f |= S2A_FS_IMG;
            }
            break;
        case 103: case 104:   // OpImageQuerySizeLod / OpImageQuerySize
            if (cnt >= 4 && FS_ID(w[i + 2]) && FS_ID(w[i + 3])) {
                if (!(d[w[i + 3]].f & S2A_FS_IMG)) { exact = 0; break; }
                s2a_fs_id *r = &d[w[i + 2]]; r->tkind = S2A_FT_SIZE_VEC; r->ta = d[w[i + 3]].img_set; r->tb = d[w[i + 3]].img_binding; r->f |= S2A_FS_QUERIED;
            }
            break;
        case 81:   // OpCompositeExtract：尺寸向量的分量
            if (cnt == 5 && FS_ID(w[i + 2]) && FS_ID(w[i + 3]) && d[w[i + 3]].tkind == S2A_FT_SIZE_VEC) {
                s2a_fs_id *r = &d[w[i + 2]];
                r->tkind = S2A_FT_SIZE_COMP; r->ta = d[w[i + 3]].ta; r->tb = d[w[i + 3]].tb | (int32_t)(w[i + 4] << 24); r->torigin = w[i + 2];
                d[w[i + 3]].f |= S2A_FS_EXTRACTED;
                if (w[i + 4] < 2) r->f |= S2A_FS_PENDING;   // 宽 / 高分量：必须经过反缩放
            }
            break;
        case 80: {   // OpCompositeConstruct：由取图缩放结果拼成的坐标向量
            int s = -1;
            for (uint32_t j = 3; j < cnt; j++) if (FS_ID(w[i + j]) && d[w[i + j]].tkind == S2A_FT_FETCH_COMP) { if (s >= 0 && s != d[w[i + j]].ta) exact = 0; s = d[w[i + j]].ta; }
            if (s >= 0 && FS_ID(w[i + 2])) { d[w[i + 2]].tkind = S2A_FT_FETCH_VEC; d[w[i + 2]].ta = s; }
            break; }
        case 57:   // OpFunctionCall 类型 结果 函数 参数…
            if (cnt >= 4 && FS_ID(w[i + 3]) && (d[w[i + 3]].f & S2A_FS_HELPER) && d[w[i + 3]].hparams == (int32_t)cnt - 4) {
                const int np = (int)cnt - 4;
                if (d[w[i + 3]].f & S2A_FS_EXACT_HELPER) { exact = 0; break; }
                if (d[w[i + 3]].f & S2A_FS_CNT_HELPER) used_cnt = 1; else used_plain = 1;
                if (np == 3) {   // 取图缩放：坐标分量、缩放下标、分量号
                    if (!FS_ID(w[i + 5]) || !FS_ID(w[i + 6]) || !(d[w[i + 5]].f & S2A_FS_STORED) || !(d[w[i + 6]].f & S2A_FS_STORED) || !FS_ID(w[i + 2])) { exact = 0; break; }
                    s2a_fs_id *r = &d[w[i + 2]]; r->tkind = S2A_FT_FETCH_COMP; r->ta = d[w[i + 5]].storedv; r->tb = d[w[i + 6]].storedv;
                } else if (np == 2) {   // 尺寸反缩放：尺寸分量、缩放下标
                    if (!FS_ID(w[i + 4]) || !FS_ID(w[i + 5]) || !(d[w[i + 5]].f & S2A_FS_STORED) || d[w[i + 4]].tkind != S2A_FT_SIZE_COMP) { exact = 0; break; }
                    const s2a_fs_id *a = &d[w[i + 4]];
                    if (FS_ID(a->torigin)) d[a->torigin].f &= (uint16_t)~S2A_FS_PENDING;
                    if (!s2a_fs_add(out, max, &n, 1 + d[w[i + 5]].storedv, a->ta, a->tb & 0xffffff)) exact = 0;
                } else exact = 0;
            }
            break;
        case 95: case 98:   // OpImageFetch / OpImageRead 类型 结果 图像 坐标
            if (cnt >= 5 && FS_ID(w[i + 3]) && FS_ID(w[i + 4])) {
                const s2a_fs_id *im = &d[w[i + 3]];
                if (!(im->f & S2A_FS_IMG)) { exact = 0; break; }
                const int dim = FS_ID(im->img_type) && (d[im->img_type].f & S2A_FS_DIM) ? d[im->img_type].dim : -1;
                if (dim < 0) { exact = 0; break; }
                if ((dim & 0xff) != 1) break;   // 不是二维：Ryujinx 不缩放，回放也不缩这种图
                if (d[w[i + 4]].tkind != S2A_FT_FETCH_VEC || !s2a_fs_add(out, max, &n, 1 + d[w[i + 4]].ta, im->img_set, im->img_binding)) exact = 0;
            }
            break;
        case 99: exact = 0; break;   // OpImageWrite：Ryujinx 不缩放写图像
        }
    }
    for (uint32_t k = 0; k < bound && exact; k++) {
        if (d[k].f & S2A_FS_PENDING) exact = 0;                                            // 宽 / 高分量没经过反缩放
        if ((d[k].f & S2A_FS_QUERIED) && !(d[k].f & S2A_FS_EXTRACTED)) exact = 0;          // 尺寸向量整个被用：认不出分量
    }
    if (used_cnt && (used_plain || !voff)) exact = 0;   // 片元口径见到带偏移的辅助函数 / 两种混用：认不准
    if (voff && exact) *voff = used_cnt;
#undef FS_ID
done:
    free(d);
    *n_out = exact ? n : 0;
    return exact;
}
#endif
