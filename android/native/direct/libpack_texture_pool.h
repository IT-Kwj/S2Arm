// SPDX-License-Identifier: Apache-2.0
// 仅由 libpack_vk.c 包含。旧库的整池数组没有固定槽号，反射里可能仍叫 tex / ?。
// 按 BindlessElimination 的 UMin 和 DirectShaderCompiler 的 pool 合同把每个整池数组收至本次请求的长度。
#pragma once
#include "../../../graphics/third_party/spirv_cross/GLSL.std.450.h"

// 一段里的整池数组：pools[0] 是采样器池，其后每种贴图类型一个贴图池。翻译器按取样指令的贴图类型各建一个整池数组
//   （BindlessElimination TryConvertBindlessToPool：同一池、不同 SamplerType 各是一个绑定），宿主按各绑定声明的类型分别建池表
//   （rp_pool_table 按 dtt / dcls 取视图）。贴图类型名 = t<SamplerType.ShortTypeName>（1d/2d/3d/cube，可带 ms / a / s）：
//   四种种子里再扩展 3D、立方体、立方体数组、多采样等（除 Buffer；Buffer 池目前按纹理数组合同不支持）。
enum { LP_POOLS = 5 };
struct lp_tex_pool {
    char name[64];
    uint32_t binding, count, var, array, elem, limit, limit_id;
    uint8_t dim, ms, arrayed, depth;
};

// Dsh 的整池句柄是 c0 + Direct(0,0)。只接受可逐条证明的独立采样器和图形 / 计算贴图池（名字 = t + ShortTypeName：
//   1d/2d/3d/cube，可带 ms（多采样）/ a（数组）/ s（深度比较）。Buffer 池（tb）不在这一合同里）。
//   返回 1 = 采样器池，0 = 贴图池（*dim / *ms / *arrayed / *depth 由名字定），-1 = 不是整池数组
static int lp_pool_half(const char *name, int stage, uint8_t *dim, uint8_t *ms, uint8_t *arrayed, uint8_t *depth) {
    const char *prefix = stage == 0 ? "vp_" : stage == 4 ? "fp_" : stage == 5 ? "cp_" : NULL;
    if (!prefix || strncmp(name, prefix, 3)) return -1;
    if (!strcmp(name+3, "s_cb0_40000000")) return 1;
    const char *p = name + 3;
    if (*p != 't') return -1;
    p++;
    uint8_t d = 0xff, m = 0, a = 0, dep = 0;
    if (p[0] == '1' && p[1] == 'd') { d = SpvDim1D; p += 2; }
    else if (p[0] == '2' && p[1] == 'd') { d = SpvDim2D; p += 2; }
    else if (p[0] == '3' && p[1] == 'd') { d = SpvDim3D; p += 2; }
    else if (!strncmp(p, "cube", 4)) { d = SpvDimCube; p += 4; }
    else return -1;
    if (p[0] == 'm' && p[1] == 's') { m = 1; p += 2; }
    if (*p == 'a') { a = 1; p++; }
    if (*p == 's') { dep = 1; p++; }
    if (strcmp(p, "_cb0_40000000")) return -1;
    if ((d == SpvDim1D || d == SpvDimCube) && m) return -1;
    if (d == SpvDim3D && (a || m)) return -1;
    *dim = d; *ms = m; *arrayed = a; *depth = dep;
    return 0;
}

static int lp_pool_decl(const uint32_t *w, size_t n, struct lp_tex_pool *d, int sampler, uint32_t u32) {
    size_t len = strlen(d->name) + 1;
    for (size_t i = 5; i < n; i += w[i] >> 16) {
        const uint32_t *p = w+i;
        if (p[0] == ((4u << 16) | SpvOpDecorate) && p[2] == SpvDecorationBinding && p[3] == d->binding) {
            if (d->var || !p[1] || p[1] >= w[3]) return 0;
            d->var = p[1];
        }
    }
    if (!d->var) return 0;
    int sets = 0, bindings = 0;
    for (size_t i = 5; i < n; i += w[i] >> 16) {
        const uint32_t *p = w+i;
        if (p[0] == ((4u << 16) | SpvOpDecorate) && p[1] == d->var && p[2] == SpvDecorationBinding) bindings++;
        if (p[0] == ((4u << 16) | SpvOpDecorate) && p[1] == d->var && p[2] == SpvDecorationDescriptorSet) {
            if (p[3]) return 0;
            sets++;
        }
    }
    const uint32_t *name = lp_spv_decl(w,n,SpvOpName,1,d->var);
    if (sets != 1 || bindings != 1 || !name || ((name[0] >> 16)-2)*4 < len || memcmp(name+2,d->name,len)) return 0;
    const uint32_t *v = lp_spv_decl(w,n,SpvOpVariable,2,d->var);
    if (!v || v[0] >> 16 != 4 || v[3] != SpvStorageClassUniformConstant) return 0;
    const uint32_t *ptr = lp_spv_decl(w,n,SpvOpTypePointer,1,v[1]);
    if (!ptr || ptr[0] >> 16 != 4 || ptr[2] != SpvStorageClassUniformConstant) return 0;
    // 整池的数组类型只能由该描述符使用，否则改小长度也会改变其它变量的布局。
    for (size_t i = 5; i < n; i += w[i] >> 16) {
        const uint32_t *p = w+i;
        if (p[0] == ((4u<<16)|SpvOpTypePointer) && p[3] == ptr[3] && p != ptr) return 0;
        if ((*p & 65535) == SpvOpVariable && *p >> 16 >= 4 && p[1] == ptr[1] && p != v) return 0;
    }
    const uint32_t *a = lp_spv_decl(w,n,SpvOpTypeArray,1,ptr[3]);
    if (!a || a[0] >> 16 != 4) return 0;
    const uint32_t *c = lp_spv_decl(w,n,SpvOpConstant,2,a[3]);
    if (!c || c[0] >> 16 != 4 || c[1] != u32 || c[3] != (sampler ? 4096u : 1048576u)) return 0;
    d->array = a[1]; d->elem = a[2]; d->limit = c[3]-1;
    const uint32_t *t = lp_spv_decl(w,n,sampler ? SpvOpTypeSampler : SpvOpTypeImage,1,d->elem);
    if (sampler) return t && t[0] >> 16 == 2;
    if (!t || t[0] >> 16 != 9 || t[3] != d->dim || t[4] != d->depth ||
        t[5] != d->arrayed || t[6] != d->ms || t[7] != 1 || t[8] != SpvImageFormatUnknown) return 0;
    const uint32_t *scalar = lp_spv_decl(w,n,SpvOpTypeFloat,1,t[2]);
    if (scalar && scalar[0] >> 16 == 3 && scalar[2] == 32) return 1;
    scalar = lp_spv_decl(w,n,SpvOpTypeInt,1,t[2]);
    return scalar && scalar[0] >> 16 == 4 && scalar[2] == 32 && scalar[3] <= 1;
}

// 新建常量：4096 还可能是常量块长度，0xfffff 还负责取句柄低 20 位。只换数组和对应 UMin 的操作数。
// 只改这次读出的私有副本，任一检查失败由调用者丢弃整段，不能交出只改过反射的模块。
static int lp_pool_specialize(uint8_t **bytes, size_t *size, struct lp_tex_pool pool[LP_POOLS],
                              const struct s2a_libpack_gfx *gfx) {
    struct s2a_jv caps;
    uint32_t enabled = 0;
    int np = 1;   // pool[0] 采样器池 + pool[1..np-1] 贴图池（调用方按出现顺序排紧）
    while (np < LP_POOLS && pool[np].count) np++;
    // 新常量号：贴图池按顺序在前、采样器池最后（ci = 常量对序号）。只有一个贴图池时与原先「贴图 base+0/1、采样器 base+2/3」逐字节相同，
    //   已命中的程序 SPIR-V 不变（驱动管线缓存照旧命中）
#define LP_POOL_CI(k) ((k) ? (uint32_t)(k)-1 : (uint32_t)np-1)
    if (!gfx || !gfx->profile_json || !pool[0].count || np < 2 ||
        s2a_jv_obj_find((struct s2a_jv){gfx->profile_json,gfx->profile_bytes},"capabilities",&caps) ||
        jf_bool(caps,"supportsShaderNonUniformIndexing",&enabled) || !enabled) return 0;
    uint32_t *w = (uint32_t *)*bytes;
    size_t n = *size/4, cap_end = 5, annotations = 0, types = 0;
    uint32_t glsl = 0, u32 = 0, i32 = 0, base = w[3];
    if (!base || base > 4194303u-2*LP_POOLS || n > SIZE_MAX/16-64) return 0;
    for (size_t i = 5; i < n; i += w[i] >> 16) {
        const uint32_t *p = w+i;
        uint32_t c = *p >> 16, op = *p & 65535;
        if (!c || c > n-i) return 0;
        if (op == SpvOpCapability) {
            if (c != 2 || p[1] == SpvCapabilityShaderNonUniform) return 0;
            cap_end = i+c;
        }
        if (op == SpvOpDecorate && c >= 3 && p[2] == SpvDecorationNonUniform) return 0;
        if (op == SpvOpExtInstImport && c == 6 && !memcmp(p+2,"GLSL.std.450",13)) glsl = p[1];
        if (op == SpvOpDecorate && !annotations) annotations = i;
        if (op == SpvOpTypeInt && c == 4 && p[2] == 32) {
            if (!p[3]) { u32 = p[1]; types = i+c; }
            else i32 = p[1];
        }
    }
    if (!glsl || !u32 || !i32 || !annotations || cap_end > annotations || annotations >= types) return 0;
    for (int k = 0; k < np; k++) if (!lp_pool_decl(w,n,&pool[k],k == 0,u32)) return 0;

    // 每个访问产生两个 NonUniform 标记，组合采样再加一个。标记字数不超过对应原指令的字数。
    uint32_t *marks = malloc(n*sizeof *marks);
    if (!marks) return 0;
    size_t nm = 0;
    uint32_t loaded[LP_POOLS] = {0};
    int ok = 0;
    size_t prev = 0, prev2 = 0;
    for (size_t i = 5; i < n; prev2 = prev, prev = i, i += w[i] >> 16) {
        uint32_t *p = w+i;
        uint32_t op = *p & 65535, c = *p >> 16;
        int pk = -1;   // 这条指令以哪个整池变量为基
        if (c >= 4) for (int k = 0; k < np; k++) if (p[3] == pool[k].var) pk = k;
        if (op == SpvOpTypeArray && c == 4) {
            for (int k = 0; k < np; k++) if (p[1] == pool[k].array) {
                if (i < types) goto done;
                p[3] = base+2*LP_POOL_CI(k);
            }
        }
        if (op == SpvOpAccessChain && pk >= 0) {
            int k = pk;
            uint32_t *min = w+prev2, *cast = w+prev;
            if (loaded[k] || c != 5 || n-i < 9 || p[5] != ((4u<<16)|SpvOpLoad) ||
                p[6] != pool[k].elem || p[8] != p[2]) goto done;
            // 常量下标（翻译器常量折叠后的池访问，如 fp_t2d[0]）：不改下标，只把数组长特化；
            //   常量须落在池长内且是 32 位有 / 无符号常量。动态下标仍要求 UMin → Bitcast 链完整。
            const uint32_t *ci = lp_spv_decl(w,n,SpvOpConstant,2,p[4]);
            const int const_index = ci && ci[0] >> 16 == 4 && (ci[1] == u32 || ci[1] == i32) && ci[3] < pool[k].count;
            if (!const_index) {
                // 索引经有符号位转换再取元素，链上任一处不符就保留现编回退。
                if (!prev2 || min[0] != ((7u<<16)|SpvOpExtInst) ||
                    min[1] != u32 || min[3] != glsl || min[4] != GLSLstd450UMin ||
                    cast[0] != ((4u<<16)|SpvOpBitcast) || cast[1] != i32 || cast[3] != min[2] || cast[2] != p[4]) goto done;
                // 翻译器复用同一个上限常量。一个片元程序可有数十次采样，常量定义只查一次。
                if (!pool[k].limit_id) {
                    const uint32_t *limit = lp_spv_decl(w,n,SpvOpConstant,2,min[6]);
                    if (!min[6] || !limit || limit[0] >> 16 != 4 || limit[1] != u32 || limit[3] != pool[k].limit) goto done;
                    pool[k].limit_id = min[6];
                }
                if (min[6] != pool[k].limit_id) goto done;
                min[6] = base+2*LP_POOL_CI(k)+1;
            }
            loaded[k] = p[7];
            marks[nm++] = p[2]; marks[nm++] = p[7];
        } else if (op == SpvOpSampledImage && c == 5) {
            // 组合：采样器池刚取出的那个 + 恰好一个贴图池刚取出的那个；只取了一半、或另一池还挂着没用的都不认
            int any = 0, tex = 0;
            for (int k = 0; k < np; k++) any |= loaded[k] != 0;
            if (!any) continue;
            for (int k = 1; k < np; k++) if (loaded[k]) { if (tex || loaded[k] != p[3]) goto done; tex = k; }
            if (!tex || loaded[0] != p[4]) goto done;
            marks[nm++] = p[2];
            for (int k = 0; k < np; k++) loaded[k] = 0;
        } else if (pk >= 0 && (op == SpvOpInBoundsAccessChain || op == SpvOpPtrAccessChain ||
                   op == SpvOpCopyObject || op == SpvOpLoad)) goto done;
    }
    for (int k = 0; k < np; k++) if (loaded[k]) goto done;
    if (!nm) goto done;
    static const char ext[] = "SPV_EXT_descriptor_indexing";
    enum { ext_words = 1+(sizeof ext+3)/4 };
    size_t words = n+4+ext_words+nm*3+8*(size_t)np;
    uint32_t *out = calloc(words, sizeof *out);
    if (!out) goto done;
    memcpy(out,w,cap_end*4); out[3] = base+2*(uint32_t)np;
    size_t j = cap_end;
    out[j++] = (2u<<16)|SpvOpCapability; out[j++] = SpvCapabilityShaderNonUniform;
    out[j++] = (2u<<16)|SpvOpCapability; out[j++] = SpvCapabilitySampledImageArrayNonUniformIndexing;
    out[j] = (ext_words<<16)|SpvOpExtension;
    memcpy(out+j+1,ext,sizeof ext); j += ext_words;
    memcpy(out+j,w+cap_end,(annotations-cap_end)*4); j += annotations-cap_end;
    for (size_t k = 0; k < nm; k++) {
        out[j++] = (3u<<16)|SpvOpDecorate; out[j++] = marks[k]; out[j++] = SpvDecorationNonUniform;
    }
    memcpy(out+j,w+annotations,(types-annotations)*4); j += types-annotations;
    for (unsigned k = 0; k < 2*(unsigned)np; k++) {
        const struct lp_tex_pool *pk = &pool[k/2+1 < (unsigned)np ? k/2+1 : 0];   // 常量对 k/2 属于哪个池（LP_POOL_CI 的逆）
        out[j++] = (4u<<16)|SpvOpConstant; out[j++] = u32; out[j++] = base+k; out[j++] = pk->count-(k&1);
    }
#undef LP_POOL_CI
    memcpy(out+j,w+types,(n-types)*4);
    free(w); *bytes = (uint8_t *)out; *size = words*4; ok = 1;
done:
    free(marks);
    return ok;
}
