// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "../../../graphics/third_party/spirv_cross/spirv.h"

// Cross-lane shuffles that may read an inactive lane.
//
// Switch shaders come from a 32-lane SIMT machine where SHFL from an inactive
// lane is harmless. In Vulkan the value is undefined, and on Qualcomm Adreno a
// compute program with such shuffles in divergent control flow ran at a few
// frames per second and then lost the device (FE title, one program with 352
// shuffles under per-thread conditions: replacing them alone removed the loss).
//
// Every shuffle that can execute with part of the subgroup inactive is rewritten
// to read only active lanes:
//   %b   = Ballot(true)                      active lanes at this point
//   %src = source lane (Shuffle: index; Up: self-delta; Down: self+delta; Xor: self^mask)
//   %ok  = src < SubgroupSize (Up: delta <= self) && BallotBitExtract(%b, %src)
//   Shuffle: index' = ok ? index : BallotFindLSB(%b)   (always an active lane)
//   Up/Down/Xor: delta' = ok ? delta : 0              (reads itself)
//   %R   = ok ? shuffle(value, index') : value        (original result id kept)
// Shuffles in uniform control flow (entry function, outside every selection /
// loop construct, before any lane could have returned) are left alone: every
// lane is active there and an extra ballot would only cost time.
// Only scalar results are rewritten (Select on a vector needs a vector condition
// before SPIR-V 1.4); others are counted in *skipped and left as they were.
//
// Runs before nvn_vk_subgroup64: it uses SubgroupLocalInvocationId /
// SubgroupSize, which that pass maps to logical lanes 0..31 / 32.
//
// Returns 0 = nothing to guard, 1 = rewritten, -1 = shape not understood, -2 = out of memory.
// Input is immutable; *out is a complete module with all original result ids.

struct shg_buf { uint32_t *d; uint32_t n, cap; int err; };

static void shg_put(struct shg_buf *b, const uint32_t *w, uint32_t n) {
    if (b->err || !n) return;
    if (n > (1u << 24) - b->n) { b->err = -1; return; }
    if (b->n + n > b->cap) {
        uint32_t c = b->cap ? b->cap : 1024;
        while (c < b->n + n) c *= 2;
        uint32_t *p = (uint32_t *)realloc(b->d, (size_t)c * sizeof *p);
        if (!p) { b->err = -2; return; }
        b->d = p; b->cap = c;
    }
    memcpy(b->d + b->n, w, (size_t)n * sizeof *w);
    b->n += n;
}

static int shg_is_shuffle(uint32_t op) {
    return op == SpvOpGroupNonUniformShuffle || op == SpvOpGroupNonUniformShuffleXor ||
           op == SpvOpGroupNonUniformShuffleUp || op == SpvOpGroupNonUniformShuffleDown;
}

// Marks shuffles that can run with part of the subgroup inactive (1 per word offset in mark[]).
// Linear walk of the structured control flow: a construct is open from its merge
// instruction until its merge label; a return / kill inside a construct means
// some lanes may be gone for the rest of the function.
static int shg_classify(const uint32_t *w, uint32_t nw, uint32_t entry_fn, uint8_t *mark,
                        unsigned *guard, unsigned *uniform) {
    uint32_t stack[256]; int top = 0, in_fn = 0, entry = 0, gone = 0;
    for (uint32_t p = 5; p < nw;) {
        const uint32_t wc = w[p] >> 16, op = w[p] & 0xffff;
        if (op == SpvOpFunction) { in_fn = 1; entry = w[p + 2] == entry_fn; top = 0; gone = 0; }
        else if (op == SpvOpFunctionEnd) in_fn = 0;
        else if (in_fn && (op == SpvOpSelectionMerge || op == SpvOpLoopMerge)) {
            if (top == 256) return -1;
            stack[top++] = w[p + 1];
        } else if (in_fn && op == SpvOpLabel) {
            while (top && stack[top - 1] == w[p + 1]) top--;
        } else if (in_fn && top && (op == SpvOpReturn || op == SpvOpReturnValue || op == SpvOpKill ||
                                    op == SpvOpTerminateInvocation || op == SpvOpUnreachable)) {
            gone = 1;
        } else if (in_fn && op == SpvOpDemoteToHelperInvocation) {
            gone = 1;
        } else if (in_fn && shg_is_shuffle(op)) {
            const int divergent = !entry || top || gone;
            mark[p] = (uint8_t)divergent;
            if (divergent) (*guard)++; else (*uniform)++;
        }
        p += wc;
    }
    return 0;
}

static inline int nvn_vk_shuffle_guard(const uint32_t *w, uint32_t nw, uint32_t **out, uint32_t *words,
                                       unsigned *guarded, unsigned *uniform, unsigned *skipped) {
    *out = NULL; *words = nw; *guarded = *uniform = *skipped = 0;
    if (!w || nw < 5 || w[0] != SpvMagicNumber || !w[3] || w[3] > (1u << 22) || nw > (1u << 24)) return -1;
    const uint32_t bound = w[3];
    uint32_t *ty = (uint32_t *)calloc(bound, sizeof *ty);
    uint8_t *scalar = (uint8_t *)calloc(bound, 1), *mark = (uint8_t *)calloc(nw, 1), *is_type = (uint8_t *)calloc(bound, 1);
    if (!ty || !scalar || !mark || !is_type) { free(ty); free(scalar); free(mark); free(is_type); return -2; }
    uint32_t t_bool = 0, t_u32 = 0, t_v4u = 0, t_pin = 0, c_true = 0, v_lane = 0, v_size = 0, entry_fn = 0;
    uint32_t first_fn = 0, last_cap = 0, entry_at = 0, n_entry = 0;
    int has_ballot = 0, has_shuffle = 0, rc = 0, in_fn = 0;
    for (uint32_t p = 5; p < nw;) {
        const uint32_t *q = w + p, wc = q[0] >> 16, op = q[0] & 0xffff;
        if (!wc || p + wc > nw) { rc = -1; goto done; }
        if (op >= SpvOpTypeVoid && op <= SpvOpTypeForwardPointer && wc >= 2 && q[1] < bound) is_type[q[1]] = 1;
        if (op == SpvOpCapability) { last_cap = p + wc; if (q[1] == SpvCapabilityGroupNonUniformBallot) has_ballot = 1; }
        else if (op == SpvOpEntryPoint) { entry_at = p; n_entry++; entry_fn = q[2]; }
        else if (op == SpvOpTypeBool) { t_bool = q[1]; scalar[q[1]] = 1; }
        else if (op == SpvOpTypeInt) { scalar[q[1]] = 1; if (q[2] == 32 && q[3] == 0) t_u32 = q[1]; }
        else if (op == SpvOpTypeFloat) scalar[q[1]] = 1;
        else if (op == SpvOpTypeVector && t_u32 && q[2] == t_u32 && q[3] == 4) t_v4u = q[1];
        else if (op == SpvOpTypePointer && t_u32 && q[2] == SpvStorageClassInput && q[3] == t_u32) t_pin = q[1];
        else if (op == SpvOpConstantTrue && q[1] == t_bool && t_bool) c_true = q[2];
        else if (op == SpvOpDecorate && wc == 4 && q[2] == SpvDecorationBuiltIn) {
            if (q[3] == SpvBuiltInSubgroupLocalInvocationId) v_lane = q[1];
            if (q[3] == SpvBuiltInSubgroupSize) v_size = q[1];
        } else if (op == SpvOpFunction && !first_fn) first_fn = p;
        if (op == SpvOpFunction) in_fn = 1;
        if (shg_is_shuffle(op)) has_shuffle = 1;
        // result type: an instruction in a function body, a constant or a variable whose first operand is a type
        if (wc >= 3 && q[1] < bound && is_type[q[1]] && q[2] < bound &&
            (in_fn || (op >= SpvOpConstantTrue && op <= SpvOpSpecConstantOp) || op == SpvOpVariable || op == SpvOpUndef))
            ty[q[2]] = q[1];
        p += wc;
    }
    if (!has_shuffle) { rc = 0; goto done; }
    if (n_entry != 1 || !first_fn) { rc = -1; goto done; }   // one entry point per module (what the translator emits)
    if ((rc = shg_classify(w, nw, entry_fn, mark, guarded, uniform)) < 0) goto done;
    if (!*guarded) { rc = 0; goto done; }
    {
        struct shg_buf o = {0};
        uint32_t next = bound;
        const int add_lane = !v_lane, add_size = !v_size;
        if (add_lane) v_lane = next++;
        if (add_size) v_size = next++;
        shg_put(&o, w, 5);
        for (uint32_t p = 5; p < nw;) {
            const uint32_t *q = w + p, wc = q[0] >> 16, op = q[0] & 0xffff;
            if (p == last_cap && !has_ballot) {
                const uint32_t c[] = {(2u << 16) | SpvOpCapability, SpvCapabilityGroupNonUniformBallot};
                shg_put(&o, c, (uint32_t)(sizeof c / sizeof *c));
            }
            if (p == entry_at && (add_lane || add_size)) {   // new builtin inputs join the interface list
                uint32_t e[4] = {q[0] + ((uint32_t)(add_lane + add_size) << 16)};
                shg_put(&o, e, 1); shg_put(&o, q + 1, wc - 1);
                if (add_lane) shg_put(&o, &v_lane, 1);
                if (add_size) shg_put(&o, &v_size, 1);
                p += wc; continue;
            }
            if (p == first_fn) {   // missing types / constants / builtin inputs go just before the first function
                if (!t_bool) { t_bool = next++; const uint32_t c[] = {(2u << 16) | SpvOpTypeBool, t_bool}; shg_put(&o, c, (uint32_t)(sizeof c / sizeof *c)); }
                if (!t_u32) { t_u32 = next++; const uint32_t c[] = {(4u << 16) | SpvOpTypeInt, t_u32, 32, 0}; shg_put(&o, c, (uint32_t)(sizeof c / sizeof *c)); }
                if (!t_v4u) { t_v4u = next++; const uint32_t c[] = {(4u << 16) | SpvOpTypeVector, t_v4u, t_u32, 4}; shg_put(&o, c, (uint32_t)(sizeof c / sizeof *c)); }
                if (!c_true) { c_true = next++; const uint32_t c[] = {(3u << 16) | SpvOpConstantTrue, t_bool, c_true}; shg_put(&o, c, (uint32_t)(sizeof c / sizeof *c)); }
                if ((add_lane || add_size) && !t_pin) { t_pin = next++; const uint32_t c[] = {(4u << 16) | SpvOpTypePointer, t_pin, SpvStorageClassInput, t_u32}; shg_put(&o, c, (uint32_t)(sizeof c / sizeof *c)); }
                if (add_lane) { const uint32_t c[] = {(4u << 16) | SpvOpVariable, t_pin, v_lane, SpvStorageClassInput}; shg_put(&o, c, (uint32_t)(sizeof c / sizeof *c)); }
                if (add_size) { const uint32_t c[] = {(4u << 16) | SpvOpVariable, t_pin, v_size, SpvStorageClassInput}; shg_put(&o, c, (uint32_t)(sizeof c / sizeof *c)); }
            }
            if (mark[p] && wc == 6 && q[1] < bound && scalar[q[1]]) {
                const uint32_t T = q[1], R = q[2], S = q[3], V = q[4], X = q[5];
                const uint32_t xt = X < bound ? ty[X] : 0;
                if (!xt || !scalar[xt]) { (*skipped)++; shg_put(&o, q, wc); p += wc; continue; }
                uint32_t xu = X;
                if (xt != t_u32) { xu = next++; const uint32_t c[] = {(4u << 16) | SpvOpBitcast, t_u32, xu, X}; shg_put(&o, c, (uint32_t)(sizeof c / sizeof *c)); }
                const uint32_t size = next++, b = next++, act = next++, ok = next++, inr = next++, s = next++;
                uint32_t src = xu, lane = 0;
                { const uint32_t c[] = {(4u << 16) | SpvOpLoad, t_u32, size, v_size}; shg_put(&o, c, (uint32_t)(sizeof c / sizeof *c)); }
                if (op != SpvOpGroupNonUniformShuffle) {
                    lane = next++; src = next++;
                    const uint32_t c[] = {(4u << 16) | SpvOpLoad, t_u32, lane, v_lane,
                        (5u << 16) | (op == SpvOpGroupNonUniformShuffleXor ? SpvOpBitwiseXor : op == SpvOpGroupNonUniformShuffleUp ? SpvOpISub : SpvOpIAdd),
                        t_u32, src, lane, xu};
                    shg_put(&o, c, (uint32_t)(sizeof c / sizeof *c));
                }
                if (op == SpvOpGroupNonUniformShuffleUp) { const uint32_t c[] = {(5u << 16) | SpvOpULessThanEqual, t_bool, inr, xu, lane}; shg_put(&o, c, (uint32_t)(sizeof c / sizeof *c)); }
                else { const uint32_t c[] = {(5u << 16) | SpvOpULessThan, t_bool, inr, src, size}; shg_put(&o, c, (uint32_t)(sizeof c / sizeof *c)); }
                {
                    const uint32_t c[] = {
                        (5u << 16) | SpvOpGroupNonUniformBallot, t_v4u, b, S, c_true,
                        (6u << 16) | SpvOpGroupNonUniformBallotBitExtract, t_bool, act, S, b, src,
                        (5u << 16) | SpvOpLogicalAnd, t_bool, ok, inr, act};
                    shg_put(&o, c, (uint32_t)(sizeof c / sizeof *c));
                }
                uint32_t x2 = next++;
                if (op == SpvOpGroupNonUniformShuffle) {
                    const uint32_t l = next++;
                    const uint32_t c[] = {(5u << 16) | SpvOpGroupNonUniformBallotFindLSB, t_u32, l, S, b,
                                          (6u << 16) | SpvOpSelect, t_u32, x2, ok, xu, l};
                    shg_put(&o, c, (uint32_t)(sizeof c / sizeof *c));
                } else {
                    const uint32_t z = next++;   // zero of the operand's own type: X - X / X ^ X
                    const uint32_t c[] = {(5u << 16) | (op == SpvOpGroupNonUniformShuffleXor ? SpvOpBitwiseXor : SpvOpISub), xt, z, X, X,
                                          (6u << 16) | SpvOpSelect, xt, x2, ok, X, z};
                    shg_put(&o, c, (uint32_t)(sizeof c / sizeof *c));
                }
                const uint32_t c[] = {(6u << 16) | op, T, s, S, V, x2,
                                      (6u << 16) | SpvOpSelect, T, R, ok, s, V};
                shg_put(&o, c, (uint32_t)(sizeof c / sizeof *c));
                p += wc; continue;
            }
            if (mark[p]) (*skipped)++;
            shg_put(&o, q, wc);
            p += wc;
        }
        if ((add_lane || add_size) && !o.err) {   // BuiltIn decorations: insert before the first type declaration
            struct shg_buf d = {0};
            uint32_t at = 5, i;
            for (i = 5; i < o.n;) { const uint32_t op = o.d[i] & 0xffff, wc = o.d[i] >> 16; if (op >= SpvOpTypeVoid && op <= SpvOpTypeForwardPointer) break; i += wc; }
            at = i;
            shg_put(&d, o.d, at);
            if (add_lane) { const uint32_t c[] = {(4u << 16) | SpvOpDecorate, v_lane, SpvDecorationBuiltIn, SpvBuiltInSubgroupLocalInvocationId}; shg_put(&d, c, 4); }
            if (add_size) { const uint32_t c[] = {(4u << 16) | SpvOpDecorate, v_size, SpvDecorationBuiltIn, SpvBuiltInSubgroupSize}; shg_put(&d, c, 4); }
            shg_put(&d, o.d + at, o.n - at);
            free(o.d);
            o = d;
        }
        if (o.err) { free(o.d); rc = o.err; goto done; }
        o.d[3] = next;
        *out = o.d; *words = o.n;
        rc = *guarded > *skipped ? 1 : 0;
        if (!rc) { free(o.d); *out = NULL; *words = nw; }
    }
done:
    free(ty); free(scalar); free(mark); free(is_type);
    return rc;
}
