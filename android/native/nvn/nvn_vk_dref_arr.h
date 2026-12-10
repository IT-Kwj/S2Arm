// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// Vulkan lowering: explicit-LOD depth-compare sampling of a 2D array, rewritten as a depth-compare gather plus bilinear weights.
//
// Why: ARM Mali-G720 drivers (r44p1, Dimensity 9300 family) read a null pointer inside vkCreateComputePipelines for some
// game compute shaders. The one crashing module we have the SPIR-V for contains OpImageSampleDrefExplicitLod on a
// 2D-array depth image; across one game's library that instruction occurs in 0 fragment modules, 1 vertex module and
// 7 compute modules (all 7 are one shader family), so it takes a rarely used path in the driver's compiler.
// This is a suspect, not a proven cause: the backend enables the rewrite by default only on Mali (vendorID 0x13B5).
//
// Shape rewritten (anything else is left as is):
//   %r = OpImageSampleDrefExplicitLod %float %si %coord %dref Lod %c0     ; %c0 an OpConstant float 0.0 / -0.0
//   with %si of OpTypeSampledImage(OpTypeImage float 2D depth=1 arrayed=1 MS=0 sampled=1) and %coord a float vector of >= 3.
// Replacement (same result id %r):
//   size = ivec2(OpImageQuerySizeLod(OpImage(%si), 0).xy)
//   f    = fract(%coord.xy * size - 0.5)                 ; the linear-filter weights of the 2x2 footprint
//   g    = OpImageDrefGather(%si, %coord, %dref)         ; the four compare results of that same footprint
//   %r   = mix(mix(g.w, g.z, f.x), mix(g.x, g.y, f.x), f.y)
// The comparison function, address modes / border, and the 2x2 footprint stay in the sampler and the hardware, as before.
// Equal to the original for a sampler with magFilter LINEAR at level 0 (within the device's subTexelPrecisionBits).
// Not equal for a NEAREST sampler (the original returns one texel's 0/1; this returns the bilinear blend of the four),
// for samplers with minLod > 0 or a LOD bias that moves sampling off level 0, and gather is not allowed with
// unnormalized-coordinate samplers. The shader cannot see the sampler, so those cases are documented, not handled.
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum { NVK_DA_FRACT = 10, NVK_DA_FMIX = 46 };   // GLSL.std.450

static int nvk_da_cap(uint32_t op) { return op == 17; }
// Function-body instructions without a <result type> <result id> pair (the rest of what a compute body can hold has one)
static int nvk_da_no_result(uint32_t op) {
    switch (op) {
    case 8: case 56: case 62: case 63: case 64: case 99: case 224: case 225: case 228: case 246: case 247: case 248:
    case 249: case 250: case 251: case 252: case 253: case 254: case 255: case 256: case 257: case 317: case 4416: return 1;
    default: return 0;
    }
}
// Coordinate operand: a float vector with at least 3 components (u, v, layer; glslang passes vec4 with the reference in .w).
static int nvk_da_coord(const uint32_t *w, const uint32_t *off, uint32_t bound, uint32_t t, uint32_t f32) {
    return t && t < bound && off[t] && (w[off[t]] & 65535) == 23 && (w[off[t]] >> 16) == 4 && w[off[t] + 2] == f32 && w[off[t] + 3] >= 3;
}
// NULL: unchanged (no such instruction, unsupported shape, malformed input, allocation failure); *count = rewritten sites.
// Input is never modified.
static uint32_t *nvn_vk_dref_arr(const uint32_t *w, uint32_t nw, uint32_t *onw, uint32_t *count) {
    *onw = nw; *count = 0;
    if (!w || nw < 5 || w[0] != 0x07230203 || !w[3] || w[3] > (1u << 22)) return NULL;
    const uint32_t bound = w[3];
    uint32_t *off = calloc(bound, sizeof *off);   // word offset of the instruction defining each id (types / constants / values)
    uint32_t *ty = calloc(bound, sizeof *ty);     // result type of each value id
    if (!off || !ty) { free(off); free(ty); return NULL; }
    uint32_t glsl = 0, cap_query = 0, f32 = 0, i32 = 0, v2f = 0, v4f = 0, v2i = 0, v3i = 0, half = 0, half2 = 0, izero = 0;
    uint32_t first_fn = 0, memmodel = 0, ntarget = 0;
    uint32_t *out = NULL;
    for (uint32_t p = 5; p < nw;) {
        const uint32_t wc = w[p] >> 16, op = w[p] & 65535;
        if (!wc || wc > nw - p) goto unchanged;
        const uint32_t *a = w + p + 1;
        if (op == 17 && wc == 2 && a[0] == 50) cap_query = 1;
        if (op == 11 && wc >= 3 && !memcmp(a + 1, "GLSL.std.450", 13)) glsl = a[0];
        if (op == 14 && !memmodel) memmodel = p;
        if (op == 54 && !first_fn) first_fn = p;
        if (op >= 19 && op <= 39 && wc >= 2 && a[0] < bound) off[a[0]] = p;           // types
        if ((op == 43 || op == 44) && wc >= 3 && a[1] < bound) { off[a[1]] = p; ty[a[1]] = a[0]; }   // constants
        if (op == 22 && wc == 3 && a[1] == 32) f32 = a[0];
        if (op == 21 && wc == 4 && a[1] == 32 && a[2] == 1) i32 = a[0];
        p += wc;
    }
    if (!memmodel || !first_fn || !f32) goto unchanged;
    // second pass: vectors / constants that depend on the scalar ids, result types of values, targets
    for (uint32_t p = 5; p < nw; p += w[p] >> 16) {
        const uint32_t wc = w[p] >> 16, op = w[p] & 65535; const uint32_t *a = w + p + 1;
        if (op == 23 && wc == 4) {
            if (a[1] == f32 && a[2] == 2) v2f = a[0];
            if (a[1] == f32 && a[2] == 4) v4f = a[0];
            if (i32 && a[1] == i32 && a[2] == 2) v2i = a[0];
            if (i32 && a[1] == i32 && a[2] == 3) v3i = a[0];
        }
        if (op == 43 && wc == 4 && a[0] == f32 && a[2] == 0x3f000000u) half = a[1];
        if (op == 43 && wc == 4 && i32 && a[0] == i32 && a[2] == 0) izero = a[1];
        if (p >= first_fn && wc >= 3 && !nvk_da_no_result(op) && a[1] < bound) ty[a[1]] = a[0];   // <type> <result> ...
        if (op == 59 && wc >= 4 && a[1] < bound) ty[a[1]] = a[0];
    }
    // targets
    for (uint32_t p = first_fn; p < nw; p += w[p] >> 16) {
        const uint32_t wc = w[p] >> 16, op = w[p] & 65535; const uint32_t *a = w + p + 1;
        if (op != 90) continue;
        if (wc != 8 || a[5] != 2 || a[0] != f32 || a[2] >= bound || a[3] >= bound || a[6] >= bound) continue;
        const uint32_t lod = a[6];
        if (!off[lod] || (w[off[lod]] & 65535) != 43 || (w[off[lod]] >> 16) != 4 || w[off[lod] + 1] != f32 ||
            (w[off[lod] + 3] & 0x7fffffffu) != 0) continue;
        const uint32_t st = ty[a[2]];
        if (!st || st >= bound || !off[st] || (w[off[st]] & 65535) != 27) continue;
        const uint32_t it = w[off[st] + 2];
        if (it >= bound || !off[it] || (w[off[it]] & 65535) != 25 || (w[off[it]] >> 16) < 9) continue;
        const uint32_t *im = w + off[it] + 1;   // result, sampled type, dim, depth, arrayed, ms, sampled, format
        if (im[1] != f32 || im[2] != 1 || im[3] != 1 || im[4] != 1 || im[5] != 0 || im[6] != 1) continue;
        if (!nvk_da_coord(w, off, bound, ty[a[3]], f32)) continue;
        ntarget++;
    }
    if (!ntarget) goto unchanged;
    {
        uint32_t next = bound;
        // ids and declarations to add (dependency order); each new declaration is at most 5 words
        uint32_t decl[64], nd = 0;
#define DA_EMIT(n, ...) do { const uint32_t t_[] = {__VA_ARGS__}; decl[nd++] = (uint32_t)(n) << 16 | t_[0]; \
                             for (unsigned k_ = 1; k_ < sizeof t_ / sizeof t_[0]; ++k_) decl[nd++] = t_[k_]; } while (0)
        if (!i32) { i32 = next++; DA_EMIT(4, 21, i32, 32, 1); }
        if (!v2f) { v2f = next++; DA_EMIT(4, 23, v2f, f32, 2); }
        if (!v4f) { v4f = next++; DA_EMIT(4, 23, v4f, f32, 4); }
        if (!v2i) { v2i = next++; DA_EMIT(4, 23, v2i, i32, 2); }
        if (!v3i) { v3i = next++; DA_EMIT(4, 23, v3i, i32, 3); }
        if (!half) { half = next++; DA_EMIT(4, 43, f32, half, 0x3f000000u); }
        if (!izero) { izero = next++; DA_EMIT(4, 43, i32, izero, 0); }
        half2 = next++; DA_EMIT(5, 44, v2f, half2, half, half);
#undef DA_EMIT
        const uint32_t new_glsl = glsl ? 0 : next++;
        if (!glsl) glsl = new_glsl;
        const uint32_t per = 17;   // new ids per site
        const uint64_t grow = (uint64_t)!cap_query * 2 + (new_glsl ? 6 : 0) + nd + (uint64_t)ntarget * 120;
        if ((uint64_t)next + (uint64_t)ntarget * per >= (1u << 22) || nw + grow > (1u << 26)) goto unchanged;
        out = malloc((nw + grow) * sizeof *out);
        if (!out) goto unchanged;
        uint32_t o = 0;
        memcpy(out, w, 5 * sizeof *out); o = 5;
        int cap_done = cap_query, glsl_done = !new_glsl, decl_done = 0;
        for (uint32_t p = 5; p < nw;) {
            const uint32_t wc = w[p] >> 16, op = w[p] & 65535; const uint32_t *a = w + p + 1;
            if (!cap_done && !nvk_da_cap(op)) { out[o++] = 2u << 16 | 17; out[o++] = 50; cap_done = 1; }
            if (!glsl_done && p == memmodel) {
                out[o++] = 6u << 16 | 11; out[o++] = new_glsl;
                memcpy(out + o, "GLSL.std.450\0\0\0", 16); o += 4; glsl_done = 1;
            }
            if (!decl_done && p == first_fn) { memcpy(out + o, decl, nd * sizeof *out); o += nd; decl_done = 1; }
            int hit = 0;
            if (op == 90 && p >= first_fn && wc == 8 && a[5] == 2 && a[0] == f32 && a[2] < bound && a[3] < bound && a[6] < bound) {
                const uint32_t lod = a[6], st = ty[a[2]];
                const uint32_t it = st && st < bound && off[st] && (w[off[st]] & 65535) == 27 ? w[off[st] + 2] : 0;
                const uint32_t *im = it && it < bound && off[it] && (w[off[it]] & 65535) == 25 ? w + off[it] + 1 : NULL;
                hit = off[lod] && (w[off[lod]] & 65535) == 43 && (w[off[lod]] >> 16) == 4 && w[off[lod] + 1] == f32 &&
                      (w[off[lod] + 3] & 0x7fffffffu) == 0 && im && im[1] == f32 && im[2] == 1 && im[3] == 1 && im[4] == 1 &&
                      im[5] == 0 && im[6] == 1 && nvk_da_coord(w, off, bound, ty[a[3]], f32);
                if (hit) {
                    const uint32_t r = a[1], si = a[2], co = a[3], dref = a[4];
                    const uint32_t img = next++, sz = next++, szxy = next++, szf = next++, cxy = next++, uv = next++, uvm = next++,
                                   fr = next++, g = next++, fx = next++, fy = next++, gx = next++, gy = next++, gz = next++,
                                   gw = next++, top = next++, bot = next++;
                    const uint32_t seq[] = {
                        4u << 16 | 100, it, img, si,                       // OpImage
                        5u << 16 | 103, v3i, sz, img, izero,               // OpImageQuerySizeLod
                        7u << 16 | 79, v2i, szxy, sz, sz, 0, 1,            // OpVectorShuffle .xy
                        4u << 16 | 111, v2f, szf, szxy,                    // OpConvertSToF
                        7u << 16 | 79, v2f, cxy, co, co, 0, 1,             // OpVectorShuffle coord.xy
                        5u << 16 | 133, v2f, uv, cxy, szf,                 // OpFMul
                        5u << 16 | 131, v2f, uvm, uv, half2,               // OpFSub 0.5
                        6u << 16 | 12, v2f, fr, glsl, NVK_DA_FRACT, uvm,   // fract
                        6u << 16 | 97, v4f, g, si, co, dref,               // OpImageDrefGather
                        5u << 16 | 81, f32, fx, fr, 0, 5u << 16 | 81, f32, fy, fr, 1,
                        5u << 16 | 81, f32, gx, g, 0, 5u << 16 | 81, f32, gy, g, 1,
                        5u << 16 | 81, f32, gz, g, 2, 5u << 16 | 81, f32, gw, g, 3,
                        8u << 16 | 12, f32, top, glsl, NVK_DA_FMIX, gw, gz, fx,   // row j0: (i0,j0)=w, (i1,j0)=z
                        8u << 16 | 12, f32, bot, glsl, NVK_DA_FMIX, gx, gy, fx,   // row j1: (i0,j1)=x, (i1,j1)=y
                        8u << 16 | 12, f32, r, glsl, NVK_DA_FMIX, top, bot, fy,
                    };
                    memcpy(out + o, seq, sizeof seq); o += sizeof seq / sizeof seq[0];
                    ++*count;
                }
            }
            if (!hit) { memcpy(out + o, w + p, wc * sizeof *out); o += wc; }
            p += wc;
        }
        out[3] = next;
        *onw = o;
    }
    free(off); free(ty);
    return out;
unchanged:
    free(off); free(ty); free(out);
    *count = 0; *onw = nw;
    return NULL;
}
