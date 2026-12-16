// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 对齐 Ryujinx TexturePass.InsertCoordGatherBias。只覆盖归一坐标的非多采样 2D / 2DArray，
// 不改变 Cube、Rect、投影或其他维度。尺寸取自同一个采样视图的第 0 级。
#pragma once
#include "spirv_result.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { S2A_GB_MAX_BOUND = 0x3fffff };
struct s2a_gb_index {
    const uint32_t **def;
    uint32_t bound, f32, f2, u32, u2, u3;
};

static inline const uint32_t *s2a_gb_def(const struct s2a_gb_index *s, uint32_t id,
                                          SpvOp op, unsigned words) {
    const uint32_t *p = id < s->bound ? s->def[id] : NULL;
    return p && (p[0] & 65535) == (unsigned)op && p[0] >> 16 == words ? p : NULL;
}

static inline uint32_t s2a_gb_type(const struct s2a_gb_index *s, uint32_t id) {
    const uint32_t *p = id < s->bound ? s->def[id] : NULL;
    return p && s2a_spv_result_word(p[0] & 65535) == 2 ? p[1] : 0;
}

// 识别本变换的计算链。按 ID 回溯，不要求调试信息存在，也不把任意 FAdd 当作已经改写。
static inline int s2a_gb_done(const struct s2a_gb_index *s, const uint32_t *g, int array) {
    uint32_t xy = g[4];
    if (array) {
        const uint32_t *join = s2a_gb_def(s, xy, SpvOpVectorShuffle, 8);
        if (!join || join[5] || join[6] != 1 || join[7] != 4) return 0;
        xy = join[3];
    }
    const uint32_t *add = s2a_gb_def(s, xy, SpvOpFAdd, 5);
    const uint32_t *div = add ? s2a_gb_def(s, add[4], SpvOpFDiv, 5) : NULL;
    const uint32_t *num = div ? s2a_gb_def(s, div[3], SpvOpConstantComposite, 5) : NULL;
    if (!num || num[3] != num[4]) return 0;
    const uint32_t *k = s2a_gb_def(s, num[3], SpvOpConstant, 4);
    if (!k || (k[3] & 0x807fffffu) || k[3] < (110u << 23) || k[3] > (122u << 23)) return 0;
    const uint32_t *conv = s2a_gb_def(s, div[4], SpvOpConvertUToF, 4);
    if (!conv) return 0;
    uint32_t size = conv[3];
    if (array) {
        const uint32_t *pick = s2a_gb_def(s, size, SpvOpVectorShuffle, 7);
        if (!pick || pick[5] || pick[6] != 1) return 0;
        size = pick[3];
    }
    const uint32_t *query = s2a_gb_def(s, size, SpvOpImageQuerySizeLod, 5);
    const uint32_t *img = query ? s2a_gb_def(s, query[3], SpvOpImage, 4) : NULL;
    const uint32_t *lod = query ? s2a_gb_def(s, query[4], SpvOpConstant, 4) : NULL;
    return img && img[3] == g[3] && lod && !lod[3];
}

static inline const uint32_t *s2a_gb_target(const struct s2a_gb_index *s, const uint32_t *g) {
    const uint32_t *si = s2a_gb_def(s, s2a_gb_type(s, g[3]), SpvOpTypeSampledImage, 3);
    if (!si || si[2] >= s->bound) return NULL;
    const uint32_t *img = s->def[si[2]];
    if (!img || (img[0] & 65535) != SpvOpTypeImage || (img[0] >> 16) < 9 ||
        img[3] != SpvDim2D || img[5] > 1 || img[6] || img[7] != 1) return NULL;
    const uint32_t *v = s2a_gb_def(s, s2a_gb_type(s, g[4]), SpvOpTypeVector, 4);
    if (!v || !s->f32 || v[2] != s->f32 || v[3] != 2 + img[5]) return NULL;
    return s2a_gb_done(s, g, img[5]) ? NULL : img;
}

// 正值为改写处数，调用方释放 *out。0 为原样沿用，负值为输入有误、超限或内存不足。
static inline int s2a_spirv_gather_bias(const uint32_t *w, size_t bytes, uint32_t precision,
                                         uint32_t **out, size_t *out_bytes, char *err, size_t err_cap) {
    struct s2a_gb_index s = {0};
    uint32_t *dst = NULL;
    const char *why = NULL;
    int count = 0;
    if (out) *out = NULL;
    if (out_bytes) *out_bytes = 0;
    if (err && err_cap) err[0] = 0;
#define GB_FAIL(msg) do { why = msg; goto done; } while (0)
    if (!w || !out || !out_bytes || bytes < 20 || (bytes & 3) || w[0] != SpvMagicNumber ||
        w[4] || !w[3] || w[3] > S2A_GB_MAX_BOUND) GB_FAIL("invalid header");
    const size_t n = bytes / 4;
    int gather = 0, query = 0;
    size_t first_fn = n, annotations = n;
    for (size_t i = 5; i < n;) {
        uint32_t wc = w[i] >> 16, op = w[i] & 65535;
        if (!wc || wc > n - i) GB_FAIL("invalid instruction size");
        if (op == SpvOpCapability && wc == 2 && w[i+1] == SpvCapabilityImageQuery) query = 1;
        if (op == SpvOpDecorate && wc == 3 && w[i+2] == SpvDecorationNonUniform && annotations == n)
            annotations = i;
        if (op == SpvOpFunction && first_fn == n) first_fn = i;
        if (op == SpvOpImageGather || op == SpvOpImageDrefGather) {
            if (wc < 6 || first_fn == n) GB_FAIL("invalid gather");
            gather = 1;
        }
        i += wc;
    }
    if (!gather) return 0;

    s.bound = w[3];
    // 已带 NonUniform 的采样对象派生出新的 OpImage，尺寸查询也需在图像操作数上保留该修饰。
    if (annotations != n && annotations >= first_fn) GB_FAIL("late decoration");
    s.def = calloc(s.bound, sizeof *s.def + (annotations != n));
    if (!s.def) GB_FAIL("index allocation failed");
    uint8_t *nu = annotations != n ? (uint8_t *)(s.def + s.bound) : NULL;
    int arrays = 0, marks = 0;
    for (size_t i = 5; i < n; i += w[i] >> 16) {
        const uint32_t *p = w + i;
        const unsigned op = p[0] & 65535, wc = p[0] >> 16, r = s2a_spv_result_word(op);
        if (r) {
            if (r >= wc || !p[r] || p[r] >= s.bound || s.def[p[r]]) GB_FAIL("invalid result ID");
            s.def[p[r]] = p;
        }
        if (nu && op == SpvOpDecorate && wc == 3 && p[2] == SpvDecorationNonUniform && p[1] < s.bound)
            nu[p[1]] = 1;
        if (nu && op == SpvOpGroupDecorate && wc > 2 && p[1] < s.bound && nu[p[1]]) {
            for (unsigned k = 2; k < wc; k++) if (p[k] < s.bound) nu[p[k]] = 1;
        }
        if (op == SpvOpTypeFloat && wc == 3 && p[2] == 32) s.f32 = p[1];
        if (op == SpvOpTypeInt && wc == 4 && p[2] == 32 && !p[3]) s.u32 = p[1];
        if (op == SpvOpTypeVector && wc == 4) {
            if (p[2] == s.f32 && p[3] == 2) s.f2 = p[1];
            if (p[2] == s.u32 && p[3] == 2) s.u2 = p[1];
            if (p[2] == s.u32 && p[3] == 3) s.u3 = p[1];
        }
    }
    for (size_t i = first_fn; i < n; i += w[i] >> 16) {
        const uint32_t *p = w + i;
        const unsigned op = p[0] & 65535;
        if (op == SpvOpImageGather || op == SpvOpImageDrefGather) {
            if (!s2a_gb_type(&s, p[3]) || !s2a_gb_type(&s, p[4])) GB_FAIL("invalid gather operand");
            const uint32_t *img = s2a_gb_target(&s, p);
            if (img) { count++; arrays += img[5]; marks += nu && nu[p[3]]; }
        }
    }
    if (!count) goto done;
    // 每处 5 个结果 / 23 字，数组另有 3 次 shuffle / 22 字。声明至多 7 个 ID / 29 字。
    const size_t ids = (size_t)count * 5 + (size_t)arrays * 3 + 3 +
                       !s.u32 + !s.u2 + !s.f2 + (arrays && !s.u3);
    if (ids > S2A_GB_MAX_BOUND - s.bound) GB_FAIL("ID space exhausted");
    const size_t extra = 31 + (size_t)count * 23 + (size_t)arrays * 22 + (size_t)marks * 3;
    if (extra > SIZE_MAX / 4 - n) GB_FAIL("module too large");
    dst = malloc((n + extra) * sizeof *dst);
    if (!dst) GB_FAIL("output allocation failed");
    memcpy(dst, w, 20);
    size_t o = 5;
    uint32_t next = s.bound;
#define GB_EMIT(op, ...) do { \
        uint32_t inst[] = {0, __VA_ARGS__}; \
        inst[0] = ((uint32_t)(sizeof inst / 4) << 16) | SpvOp##op; \
        memcpy(dst + o, inst, sizeof inst); o += sizeof inst / 4; \
    } while (0)
    if (!query) GB_EMIT(Capability, SpvCapabilityImageQuery);
    size_t prefix = 5, mark = 0;
    if (marks) {
        memcpy(dst + o, w + prefix, (annotations - prefix) * 4);
        o += annotations - prefix;
        prefix = annotations;
        mark = o;
        o += (size_t)marks * 3;
    }
    memcpy(dst + o, w + prefix, (first_fn - prefix) * 4);
    o += first_fn - prefix;
    if (!s.u32) { s.u32 = next++; GB_EMIT(TypeInt, s.u32, 32, 0); }
    if (!s.u2) { s.u2 = next++; GB_EMIT(TypeVector, s.u2, s.u32, 2); }
    if (arrays && !s.u3) { s.u3 = next++; GB_EMIT(TypeVector, s.u3, s.u32, 3); }
    if (!s.f2) { s.f2 = next++; GB_EMIT(TypeVector, s.f2, s.f32, 2); }
    if (!precision) precision = 8;
    if (precision < 4) precision = 4;
    if (precision > 16) precision = 16;
    const uint32_t zero = next++, half_step = next++, numerator = next++;
    GB_EMIT(Constant, s.u32, zero, 0);
    GB_EMIT(Constant, s.f32, half_step, (126u - precision) << 23); // FP32 2^-(p+1)
    GB_EMIT(ConstantComposite, s.f2, numerator, half_step, half_step);
    for (size_t i = first_fn; i < n; i += w[i] >> 16) {
        const uint32_t *p = w + i;
        uint32_t op = p[0] & 65535, wc = p[0] >> 16;
        const uint32_t *img = (op == SpvOpImageGather || op == SpvOpImageDrefGather) ? s2a_gb_target(&s, p) : NULL;
        uint32_t coord = 0;
        if (img) {
            const int array = img[5];
            uint32_t image = next++, size = next++, xy = p[4];
            if (nu && nu[p[3]]) {
                dst[mark++] = (3u << 16) | SpvOpDecorate;
                dst[mark++] = image;
                dst[mark++] = SpvDecorationNonUniform;
            }
            GB_EMIT(Image, img[1], image, p[3]);
            GB_EMIT(ImageQuerySizeLod, array ? s.u3 : s.u2, size, image, zero);
            if (array) {
                const uint32_t sz2 = next++;
                GB_EMIT(VectorShuffle, s.u2, sz2, size, size, 0, 1);
                size = sz2;
                xy = next++;
                GB_EMIT(VectorShuffle, s.f2, xy, p[4], p[4], 0, 1);
            }
            const uint32_t szf = next++, bias = next++, sum = next++;
            GB_EMIT(ConvertUToF, s.f2, szf, size);
            GB_EMIT(FDiv, s.f2, bias, numerator, szf);
            GB_EMIT(FAdd, s.f2, sum, xy, bias);
            coord = sum;
            if (array) {
                coord = next++;
                GB_EMIT(VectorShuffle, s2a_gb_type(&s, p[4]), coord, sum, p[4], 0, 1, 4);
            }
        }
        memcpy(dst + o, p, wc * 4);
        if (coord) dst[o+4] = coord; // 包括 Dref、Component 和 Image Operands 在内的其余字原样保留。
        o += wc;
    }
#undef GB_EMIT
    dst[3] = next;
    *out = dst;
    *out_bytes = o * 4;
done:
    free(s.def);
    if (why) {
        free(dst);
        if (err && err_cap) snprintf(err, err_cap, "%s", why);
        return -1;
    }
    return count;
#undef GB_FAIL
}
