// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 独立宿主测试。可选目录参数供 standalone/gather-bias.sh 逐个调用 spirv-val。
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int allocations;
static void *count_malloc(size_t n) { allocations++; return malloc(n); }
static void *count_calloc(size_t n, size_t k) { allocations++; return calloc(n, k); }
#define malloc count_malloc
#define calloc count_calloc
#include "spirv_gather_bias.h"
#undef malloc
#undef calloc

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)
#define OP(op, n) (((n) << 16) | SpvOp##op)

static void save(const char *name, const uint32_t *w, size_t bytes) {
    FILE *f = fopen(name, "wb");
    CHECK(f && fwrite(w, 1, bytes, f) == bytes && fclose(f) == 0);
}

static const uint32_t *find(const uint32_t *w, size_t n, unsigned op) {
    for (size_t i = 5; i < n; i += w[i] >> 16) {
        CHECK(w[i] >> 16 && (w[i] >> 16) <= n - i);
        if ((w[i] & 65535) == op) return w + i;
    }
    return NULL;
}

static uint32_t *patch(const uint32_t *w, size_t bytes, unsigned bits, int expected, size_t *len) {
    uint32_t *out = NULL, *twice = NULL;
    char why[160];
    int n = s2a_spirv_gather_bias(w, bytes, bits, &out, len, why, sizeof why);
    if (n != expected) fprintf(stderr, "patch expected=%d got=%d %s\n", expected, n, why);
    CHECK(n == expected);
    if (n <= 0) { CHECK(!out && !*len); return NULL; }
    CHECK(out && *len > bytes && out[3] > w[3] && out[3] <= S2A_GB_MAX_BOUND);
    size_t again = 1;
    CHECK(s2a_spirv_gather_bias(out, *len, bits, &twice, &again, why, sizeof why) == 0);
    CHECK(!twice && !again);
    int caps = 0;
    for (size_t i = 5; i < *len / 4; i += out[i] >> 16)
        caps += out[i] == OP(Capability, 2) && out[i+1] == SpvCapabilityImageQuery;
    CHECK(caps == 1);
    return out;
}

static void fixture(const char *dir, const char *name, unsigned dim, int array, int dref, int offset) {
    const int target = dim == SpvDim2D;
    uint32_t w[] = {
        0x07230203, 0x00010300, 0, 20, 0,
        OP(Capability,2), SpvCapabilityShader,
        OP(Capability,2), SpvCapabilityImageGatherExtended,
        OP(MemoryModel,3), SpvAddressingModelLogical, SpvMemoryModelGLSL450,
        OP(EntryPoint,5), SpvExecutionModelGLCompute, 16, 0x6e69616d, 0,
        OP(ExecutionMode,6), 16, SpvExecutionModeLocalSize, 1, 1, 1,
        OP(Decorate,4), 11, SpvDecorationDescriptorSet, 0,
        OP(Decorate,4), 11, SpvDecorationBinding, 0,
        OP(TypeVoid,2), 1, OP(TypeFunction,3), 2, 1,
        OP(TypeFloat,3), 3, 32, OP(TypeVector,4), 4, 3, 4,
        OP(TypeInt,4), 6, 32, 1, OP(TypeVector,4), 5, 6, 2,
        OP(TypeVector,4), 7, 3, array || dim == SpvDimCube ? 3 : 2,
        OP(TypeImage,9), 8, 3, dim, dref, array, 0, 1, SpvImageFormatUnknown,
        OP(TypeSampledImage,3), 9, 8,
        OP(TypePointer,4), 10, SpvStorageClassUniformConstant, 9,
        OP(Variable,4), 10, 11, SpvStorageClassUniformConstant,
        OP(Constant,4), 6, 12, 0,
        OP(Constant,4), 3, 13, 0x3f000000,
        OP(ConstantComposite,5), 5, 14, 12, 12,
        OP(Undef,3), 7, 15,
        OP(Function,5), 1, 16, 0, 2, OP(Label,2), 17,
        OP(Load,4), 9, 18, 11,
        dref ? OP(ImageDrefGather,8) : OP(ImageGather,8), 4, 19, 18, 15, dref ? 13 : 12,
        SpvImageOperandsConstOffsetMask, 14, OP(Return,1), OP(FunctionEnd,1)
    };
    size_t words = sizeof w / 4;
    uint32_t *g = w + words - 10;
    if (!offset) {
        g[0] -= 2 << 16;
        memmove(g + 6, g + 8, 8);
        words -= 2;
    }
    uint32_t original[sizeof w / 4];
    memcpy(original, w, sizeof w);
    size_t bytes = 0;
    uint32_t *out = patch(w, words * 4, 8, target, &bytes);
    CHECK(!memcmp(original, w, sizeof w));
    if (out) {
        const uint32_t *a = find(out, bytes / 4, g[0] & 65535);
        CHECK(a && !memcmp(a, g, 16) && a[4] != g[4]);
        CHECK(!memcmp(a + 5, g + 5, ((g[0] >> 16) - 5) * 4));
        const uint32_t *q = find(out, bytes / 4, SpvOpImageQuerySizeLod);
        CHECK(q);
        const uint32_t *ty = NULL;
        for (size_t i = 5; i < bytes / 4; i += out[i] >> 16)
            if (out[i] == OP(TypeVector,4) && out[i+1] == q[1]) ty = out + i;
        CHECK(ty && ty[3] == 2u + array);
        if (array) {
            const uint32_t *join = a - 8;
            CHECK(join[0] == OP(VectorShuffle,8) && join[2] == a[4] && join[4] == g[4]);
            CHECK(join[5] == 0 && join[6] == 1 && join[7] == 4);
        }
    }
    if (dir) {
        char file[512];
        snprintf(file, sizeof file, "%s/%s.spv", dir, name); save(file, w, words * 4);
        if (out) { snprintf(file, sizeof file, "%s/%s.bias.spv", dir, name); save(file, out, bytes); }
    }
    free(out);
    if (!target) return;
    const unsigned inputs[] = {0, 1, 8, 16, UINT32_MAX}, effective[] = {8, 4, 8, 16, 16};
    for (unsigned i = 0; i < 5; i++) {
        out = patch(w, words * 4, inputs[i], 1, &bytes);
        const uint32_t *div = find(out, bytes / 4, SpvOpFDiv);
        CHECK(div);
        uint32_t scalar = 0, bits = 0;
        for (size_t j = 5; j < bytes / 4; j += out[j] >> 16)
            if (out[j] == OP(ConstantComposite,5) && out[j+2] == div[3]) scalar = out[j+3];
        for (size_t j = 5; j < bytes / 4; j += out[j] >> 16)
            if (out[j] == OP(Constant,4) && out[j+2] == scalar) bits = out[j+3];
        float value;
        memcpy(&value, &bits, 4);
        CHECK(value == 1.0f / (1u << (effective[i] + 1)));
        free(out);
    }
    g[4] = w[3];
    patch(w, words * 4, 8, -1, &bytes);
    g[4] = 15;
    w[3] = S2A_GB_MAX_BOUND;
    patch(w, words * 4, 8, -1, &bytes);
}

int main(int argc, char **argv) {
    if (argc == 5) {
        FILE *f = fopen(argv[1], "rb");
        CHECK(f && !fseek(f, 0, SEEK_END));
        long n = ftell(f);
        CHECK(n > 0 && n % 4 == 0);
        rewind(f);
        uint32_t *w = malloc((size_t)n);
        CHECK(w && fread(w, 1, (size_t)n, f) == (size_t)n && fclose(f) == 0);
        size_t len = 0;
        uint32_t *out = patch(w, (size_t)n, 8, atoi(argv[3]), &len);
        CHECK(out);
        save(argv[2], out, len);
        printf("%s patched=%s bytes=%ld->%zu bound=%u->%u idempotent=ok\n", argv[4], argv[3], n, len, w[3], out[3]);
        free(out); free(w);
        return 0;
    }
    CHECK(argc <= 2);
    const char *dir = argc == 2 ? argv[1] : NULL;
    uint32_t empty[] = {0x07230203, 0x00010300, 0, 1, 0, OP(Capability,2), SpvCapabilityShader};
    size_t len = 1;
    patch(empty, sizeof empty, 8, 0, &len);
    CHECK(allocations == 0);
    empty[5] = 0;
    patch(empty, sizeof empty, 8, -1, &len);
    empty[5] = OP(ImageGather,6);
    patch(empty, sizeof empty, 8, -1, &len);
    fixture(dir, "plain", SpvDim2D, 0, 0, 0);
    fixture(dir, "offset", SpvDim2D, 0, 0, 1);
    fixture(dir, "dref", SpvDim2D, 0, 1, 0);
    fixture(dir, "array", SpvDim2D, 1, 0, 0);
    fixture(dir, "array-dref", SpvDim2D, 1, 1, 1);
    fixture(dir, "cube", SpvDimCube, 0, 0, 0);
    puts("gather-bias host PASS: 2D, 2DArray, Dref, ConstOffset, Cube skip, no gather (0 alloc), precision, ID bounds, idempotence");
    return 0;
}
