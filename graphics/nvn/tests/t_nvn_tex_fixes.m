// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 直连 Metal 后端贴图根修回归（nvn_mtl.m）：真实 Metal GPU + 公开 NVN 对象。期望值手写，不由被测实现推出：
//   ① TARGET_BUFFER（未设 IMAGE）默认带 MTLTextureUsageShaderWrite：绑进图像槽排升级（img_wr_note / img_wr_upgrade）后仍是同一对象（没被换）；改前无 ShaderWrite 会被换成升级后的新对象
//   ② 同存储双 tex_cpu_content NvPkg（[alias] split）：GPU 写其中一个（Copy / Clear）后，另一个同存储对象读到新内容
//   ③ 32-bit 整数 TextureBuffer 绑到 float 声明图像/纹理槽（img_fit / tex_float_fit）：零拷贝返回同缓冲的 R32Float 视图
//   ⑩ 起点不同、部分重叠的新描述首用读到 GPU 早先渲染进同一段内存的内容（王国之泪草）
//   ⑪ 游戏 CPU 直接读 GPU 渲染过的贴图存储（没有新描述从这段内存上传）：写它的提交做完、下一帧起头就落回游戏内存（0100F2C0115B6000 草 09:30 后）
//   ⑰ 预排布贴图（NvPkg）升级出 PixelFormatView 后游戏改了内容、整张重传：新的一张仍带 PixelFormatView，再要同一视图不再升级（D-QKAF）
//   ⑱ 缓冲上建的 2D 行贴图（池表缓冲贴图 / 每行包装取的形状：8x1 RGBA32Uint、每行 128 字节，12-18 D-HG3B 现场同形）绑到 float 声明的图像 / 贴图槽：
//      img_fit / tex_float_fit 当场回同缓冲、同偏移、同行距的 8x1 RGBA32Float 2D 贴图，不登记升级；登记过也不升级：img_fit_upgrade 连跑两遍、
//      tex_upgrade_pfv 直调，格式视图升级计数都不涨（期望 +0；改前 img_fit 回 nil 并登记，每遍升级一次、升出的新图照样没格式视图用途，现场 22969 次）
#include "nvn_mtl_view.h"   // nvn_mtl.m 的声明视图（tools/nvn_mtl_view.py）：nvn_mtl.m 编一次、各单测共用，链 $(NVN_MTL_VIEW_LIB)
#include "../gfx/nvn/nvn_protos.h"
#include <signal.h>

extern void *h_nvnBootstrapLoader(const char *name);
int s2a_direct_fault(void *addr, int is_write, void *uctx);
static unsigned checks, failures;
#define REQUIRE(c) do { if (!(c)) { fprintf(stderr, "SETUP FAIL %s:%d %s\n", __FILE__, __LINE__, #c); exit(2); } } while (0)
#define CHECK(c, ...) do { checks++; int ok_ = !!(c); failures += !ok_; printf("%s ", ok_ ? "PASS" : "FAIL"); printf(__VA_ARGS__); putchar('\n'); fflush(stdout); } while (0)
static void *api(const char *name) { void *p = h_nvnBootstrapLoader(name); REQUIRE(p); return p; }
#define API(name) ((NVNT_##name)api(#name))

enum { POOL_SIZE = 22 << 20 };
static NVNdevice device;
static NVNqueue queue;
static NVNmemoryPool pool;
static NVNcommandBuffer commands;
static uint8_t *memory;

static void fault(int s, siginfo_t *si, void *uc) { if (s2a_direct_fault(si->si_addr, 1, uc)) return; signal(s, SIG_DFL); }
static void begin_cmd(void) { API(nvnCommandBufferAddCommandMemory)(&commands, &pool, 0, 1 << 20); API(nvnCommandBufferBeginRecording)(&commands); }
static void submit_cmd(void) {
    NVNcommandHandle h = API(nvnCommandBufferEndRecording)(&commands); REQUIRE(h != 0);
    API(nvnQueueSubmitCommands)(&queue, 1, &h); API(nvnQueueFinish)(&queue); REQUIRE(!mtl_last_commit_error());
}

static void test_tbuf_shader_write(void) {
    size_t off = 2 << 20;
    uint32_t *p = (uint32_t *)(memory + off);
    for (int i = 0; i < 64; i++) p[i] = 0x100u + (uint32_t)i;
    NVNtextureBuilder b; API(nvnTextureBuilderSetDefaults)(&b); API(nvnTextureBuilderSetDevice)(&b, &device);
    API(nvnTextureBuilderSetTarget)(&b, NVN_TEXTURE_TARGET_BUFFER);
    API(nvnTextureBuilderSetSize1D)(&b, 64);
    API(nvnTextureBuilderSetFormat)(&b, NVN_FORMAT_R32UI);
    API(nvnTextureBuilderSetFlags)(&b, 0);   // 故意不设 NVN_TEXTURE_FLAGS_IMAGE
    API(nvnTextureBuilderSetStorage)(&b, &pool, (ptrdiff_t)off);
    NVNtexture t = {0}; REQUIRE(API(nvnTextureInitialize)(&t, &b));
    nvn_be_reg_tex(12, (const tex_t *)&t, NULL);
    nvn_be_sub_begin();
    id<MTLTexture> m1 = tex_mtl((const tex_t *)&t);
    os_unfair_lock_lock(&g_rmu); img_wr_note(12); os_unfair_lock_unlock(&g_rmu);
    img_wr_upgrade();   // 图像槽写入前的升级：缺 ShaderWrite 的会被 tex_upgrade 换成新对象
    id<MTLTexture> m2 = tex_mtl((const tex_t *)&t);
    uint64_t f = nvn_be_sub_commit(); REQUIRE(nvn_be_wait(f, 10000000000ull));
    CHECK(m1 != nil && (m1.usage & MTLTextureUsageShaderWrite) != 0,
          "① TARGET_BUFFER R32UI（未设 IMAGE）默认带 ShaderWrite：usage=%#lx", (unsigned long)m1.usage);
    CHECK(m1 != nil && m1 == m2,
          "① 排进图像写升级后仍是同一对象、没被换（m1=%p m2=%p）", (__bridge void *)m1, (__bridge void *)m2);
    API(nvnTextureFinalize)(&t);
}

static void test_dual_nvpkg_alias_split(void) {
    enum { N = 4, READ_OFF = 1 << 20 };
    size_t off = 3 << 20;
    // 填满 half 1.0 (0x3C00)
    uint16_t *hp = (uint16_t *)(memory + off);
    for (size_t i = 0; i < (64u << 10) / 2; i++) hp[i] = 0x3C00;

    NVNtextureBuilder b; API(nvnTextureBuilderSetDefaults)(&b); API(nvnTextureBuilderSetDevice)(&b, &device);
    API(nvnTextureBuilderSetTarget)(&b, NVN_TEXTURE_TARGET_3D);
    API(nvnTextureBuilderSetSize3D)(&b, N, N, N);
    API(nvnTextureBuilderSetLevels)(&b, 1);
    API(nvnTextureBuilderSetFormat)(&b, NVN_FORMAT_RGBA16F);
    API(nvnTextureBuilderSetFlags)(&b, 0);   // 两者皆走 tex_cpu_content -> NvPkg
    API(nvnTextureBuilderSetStorage)(&b, &pool, (ptrdiff_t)off);

    NVNtexture ta = {0}, tb = {0};
    REQUIRE(API(nvnTextureInitialize)(&ta, &b));
    REQUIRE(API(nvnTextureInitialize)(&tb, &b));

    // 先把 ta、tb 都解析成 NvPkg
    nvn_be_sub_begin();
    id<MTLTexture> ma = tex_mtl((const tex_t *)&ta);
    id<MTLTexture> mb = tex_mtl((const tex_t *)&tb);
    uint64_t f = nvn_be_sub_commit(); REQUIRE(nvn_be_wait(f, 10000000000ull));
    REQUIRE(ma != nil && mb != nil);
    REQUIRE([tex_get(((const tex_t *)&ta)->serial) isKindOfClass:[NvPkg class]]);
    REQUIRE([tex_get(((const tex_t *)&tb)->serial) isKindOfClass:[NvPkg class]]);

    // 通过 ta 做 GPU 清屏（0.25, 0.5, 0.75, 1.0）
    static const float clr[4] = {0.25f, 0.5f, 0.75f, 1.0f};
    NVNcopyRegion whole = {0, 0, 0, N, N, N};
    begin_cmd();
    API(nvnCommandBufferClearTexture)(&commands, &ta, NULL, &whole, clr, 15);
    submit_cmd();

    // 通过 tb 读回，必须看到 GPU 写进 ta 的颜色（half 0.25 = 0x3400, 0.5 = 0x3800, 0.75 = 0x3A00, 1.0 = 0x3C00）
    memset(memory + READ_OFF, 0, N * N * N * 8);
    NVNbufferAddress dst = API(nvnMemoryPoolGetBufferAddress)(&pool) + READ_OFF;
    begin_cmd();
    API(nvnCommandBufferCopyTextureToBuffer)(&commands, &tb, NULL, &whole, dst, 0);
    submit_cmd();

    const uint16_t *out = (const uint16_t *)(memory + READ_OFF);
    CHECK(out[0] == 0x3400 && out[1] == 0x3800 && out[2] == 0x3A00 && out[3] == 0x3C00,
          "② 同存储双 NvPkg（tex_cpu_content）：GPU 写 ta 后 tb 读到新色 expected=(0x3400,0x3800,0x3a00,0x3c00) actual=(%#x,%#x,%#x,%#x)",
          out[0], out[1], out[2], out[3]);

    API(nvnTextureFinalize)(&ta);
    API(nvnTextureFinalize)(&tb);
}

static void test_dual_nvpkg_ft_written(void) {
    enum { N = 4, READ_OFF = 1 << 20 };
    size_t off = 5 << 20;
    NVNtextureBuilder b; API(nvnTextureBuilderSetDefaults)(&b); API(nvnTextureBuilderSetDevice)(&b, &device);
    API(nvnTextureBuilderSetTarget)(&b, NVN_TEXTURE_TARGET_3D);
    API(nvnTextureBuilderSetSize3D)(&b, N, N, N);
    API(nvnTextureBuilderSetLevels)(&b, 1);
    API(nvnTextureBuilderSetFormat)(&b, NVN_FORMAT_RGBA16F);
    API(nvnTextureBuilderSetFlags)(&b, 0);
    API(nvnTextureBuilderSetStorage)(&b, &pool, (ptrdiff_t)off);

    NVNtexture ta = {0}, tb = {0};
    REQUIRE(API(nvnTextureInitialize)(&ta, &b));
    REQUIRE(API(nvnTextureInitialize)(&tb, &b));
    // 初始化之后 CPU 写池页（触发 nvn_ft_written 路径，而非 tex_cpu_content）
    uint16_t *hp = (uint16_t *)(memory + off);
    for (size_t i = 0; i < (64u << 10) / 2; i++) hp[i] = 0x3C00;

    nvn_be_sub_begin();
    id<MTLTexture> ma = tex_mtl((const tex_t *)&ta);
    id<MTLTexture> mb = tex_mtl((const tex_t *)&tb);
    uint64_t f = nvn_be_sub_commit(); REQUIRE(nvn_be_wait(f, 10000000000ull));
    REQUIRE(ma != nil && mb != nil);
    REQUIRE([tex_get(((const tex_t *)&ta)->serial) isKindOfClass:[NvPkg class]]);
    REQUIRE([tex_get(((const tex_t *)&tb)->serial) isKindOfClass:[NvPkg class]]);

    static const float clr[4] = {0.25f, 0.5f, 0.75f, 1.0f};
    NVNcopyRegion whole = {0, 0, 0, N, N, N};
    begin_cmd();
    API(nvnCommandBufferClearTexture)(&commands, &ta, NULL, &whole, clr, 15);
    submit_cmd();

    memset(memory + READ_OFF, 0, N * N * N * 8);
    NVNbufferAddress dst = API(nvnMemoryPoolGetBufferAddress)(&pool) + READ_OFF;
    begin_cmd();
    API(nvnCommandBufferCopyTextureToBuffer)(&commands, &tb, NULL, &whole, dst, 0);
    submit_cmd();

    const uint16_t *out = (const uint16_t *)(memory + READ_OFF);
    CHECK(out[0] == 0x3400 && out[1] == 0x3800 && out[2] == 0x3A00 && out[3] == 0x3C00,
          "④ 同存储双 NvPkg（nvn_ft_written）：GPU 写 ta 后 tb 读到新色 expected=(0x3400,0x3800,0x3a00,0x3c00) actual=(%#x,%#x,%#x,%#x)",
          out[0], out[1], out[2], out[3]);

    API(nvnTextureFinalize)(&ta);
    API(nvnTextureFinalize)(&tb);
}

static void test_tbuf_int_as_float_fit(void) {
    size_t off = 4 << 20;
    NVNtextureBuilder b; API(nvnTextureBuilderSetDefaults)(&b); API(nvnTextureBuilderSetDevice)(&b, &device);
    API(nvnTextureBuilderSetTarget)(&b, NVN_TEXTURE_TARGET_BUFFER);
    API(nvnTextureBuilderSetSize1D)(&b, 64);
    API(nvnTextureBuilderSetFormat)(&b, NVN_FORMAT_R32UI);
    API(nvnTextureBuilderSetStorage)(&b, &pool, (ptrdiff_t)off);
    NVNtexture t = {0}; REQUIRE(API(nvnTextureInitialize)(&t, &b));
    nvn_be_reg_tex(10, (const tex_t *)&t, NULL);

    nvn_be_sub_begin();
    id<MTLTexture> mt = tex_mtl((const tex_t *)&t); REQUIRE(mt != nil);
    os_unfair_lock_lock(&g_rmu);
    uint64_t rid1 = 0, rid2 = 0;
    id<MTLTexture> iv = img_fit(10, mt, NVN_DPF_FLOAT, &rid1);
    id<MTLTexture> fv = tex_float_fit(10, mt, &rid2);
    os_unfair_lock_unlock(&g_rmu);
    uint64_t f = nvn_be_sub_commit(); REQUIRE(nvn_be_wait(f, 10000000000ull));

    CHECK(iv != nil && iv.pixelFormat == MTLPixelFormatR32Float && iv.buffer == mt.buffer && iv.bufferOffset == mt.bufferOffset && rid1 != 0,
          "③ img_fit(R32UI TextureBuffer, FLOAT)：返回同缓冲 R32Float 视图（iv=%p pf=%lu）", (__bridge void *)iv, (unsigned long)iv.pixelFormat);
    CHECK(fv != nil && fv.pixelFormat == MTLPixelFormatR32Float && fv.buffer == mt.buffer && fv.bufferOffset == mt.bufferOffset && rid2 != 0,
          "③ tex_float_fit(R32UI TextureBuffer)：返回同缓冲 R32Float 视图（fv=%p pf=%lu）", (__bridge void *)fv, (unsigned long)fv.pixelFormat);
    API(nvnTextureFinalize)(&t);
}

static void test_buf_2d_rows_fit(void) {
    size_t off = 18 << 20;
    NVNtextureBuilder b; API(nvnTextureBuilderSetDefaults)(&b); API(nvnTextureBuilderSetDevice)(&b, &device);
    API(nvnTextureBuilderSetTarget)(&b, NVN_TEXTURE_TARGET_BUFFER);
    API(nvnTextureBuilderSetSize1D)(&b, 8);
    API(nvnTextureBuilderSetFormat)(&b, NVN_FORMAT_RGBA32UI);
    API(nvnTextureBuilderSetStorage)(&b, &pool, (ptrdiff_t)off);
    NVNtexture t = {0}; REQUIRE(API(nvnTextureInitialize)(&t, &b));
    nvn_be_reg_tex(12, (const tex_t *)&t, NULL);

    nvn_be_sub_begin();
    id<MTLTexture> mt = tex_mtl((const tex_t *)&t); REQUIRE(mt != nil && mt.buffer != nil);
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA32Uint width:8 height:1 mipmapped:NO];
    d.resourceOptions = mt.buffer.resourceOptions; d.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
    id<MTLTexture> rows = [mt.buffer newTextureWithDescriptor:d offset:mt.bufferOffset bytesPerRow:128]; REQUIRE(rows != nil);
    uint64_t up0 = g_pfv_upgrades;
    os_unfair_lock_lock(&g_rmu);
    int pend0 = g_imfit_npend; uint64_t rid1 = 0, rid2 = 0;
    id<MTLTexture> iv = img_fit(12, rows, NVN_DPF_FLOAT, &rid1);
    int pend1 = g_imfit_npend;
    treg_drop_im(&g_treg[12]);
    id<MTLTexture> fv = tex_float_fit(12, rows, &rid2);
    int pend2 = g_imfit_npend;
    os_unfair_lock_unlock(&g_rmu);
    os_unfair_lock_lock(&g_rmu); img_fit_note(12); os_unfair_lock_unlock(&g_rmu);
    img_fit_upgrade(); os_unfair_lock_lock(&g_rmu); img_fit_note(12); os_unfair_lock_unlock(&g_rmu); img_fit_upgrade();
    os_unfair_lock_lock(&g_rmu); id<MTLTexture> back = tex_upgrade_pfv((const tex_t *)&t, mt, MTLPixelFormatR32Uint); os_unfair_lock_unlock(&g_rmu);
    uint64_t up1 = g_pfv_upgrades;
    uint64_t f = nvn_be_sub_commit(); REQUIRE(nvn_be_wait(f, 10000000000ull));

    CHECK(iv != nil && iv.textureType == MTLTextureType2D && iv.pixelFormat == MTLPixelFormatRGBA32Float && iv.width == 8 && iv.height == 1 && iv.buffer == mt.buffer
          && iv.bufferOffset == mt.bufferOffset && iv.bufferBytesPerRow == 128 && rid1 != 0 && pend1 == pend0,
          "⑱ img_fit(缓冲上 8x1 RGBA32Uint 2D 行贴图, FLOAT)：type %lu pf %lu %lux%lu 同缓冲 %d 偏移 %lu 行距 %lu，登记 %d→%d（期望 2D、RGBA32Float 125、8x1、同缓冲同偏移、行距 128、不登记）",
          (unsigned long)iv.textureType, (unsigned long)iv.pixelFormat, (unsigned long)iv.width, (unsigned long)iv.height, iv.buffer == mt.buffer, (unsigned long)iv.bufferOffset,
          (unsigned long)iv.bufferBytesPerRow, pend0, pend1);
    CHECK(fv != nil && fv.textureType == MTLTextureType2D && fv.pixelFormat == MTLPixelFormatRGBA32Float && fv.buffer == mt.buffer && fv.bufferOffset == mt.bufferOffset && rid2 != 0 && pend2 == pend0,
          "⑱ tex_float_fit(同一张)：type %lu pf %lu 同缓冲 %d，登记 %d→%d（期望 2D、125、同缓冲、不登记）",
          (unsigned long)fv.textureType, (unsigned long)fv.pixelFormat, fv.buffer == mt.buffer, pend0, pend2);
    CHECK(up1 == up0 && back == mt, "⑱ 挂缓冲的贴图要格式视图：img_fit_upgrade 两遍 + tex_upgrade_pfv 直调后升级计数 +%llu（期望 +0）、回原对象 %d（期望 1）",
          (unsigned long long)(up1 - up0), back == mt);
    API(nvnTextureFinalize)(&t);
}

static void test_dual_nvpkg_ft_flush(void) {
    // ⑤ ft_flush / nvn_ft_poll 经 nvn_be_tex_cpu_inferred 标出的 NvPkg，在同存储另一张共享贴图被 GPU 写后并入共享贴图
    const int W = 64, H = 64;
    size_t off = 5 << 20, src_off = (5 << 20) + 0x40000;
    NVNtextureBuilder b; API(nvnTextureBuilderSetDefaults)(&b); API(nvnTextureBuilderSetDevice)(&b, &device);
    API(nvnTextureBuilderSetTarget)(&b, NVN_TEXTURE_TARGET_2D);
    API(nvnTextureBuilderSetSize2D)(&b, W, H);
    API(nvnTextureBuilderSetLevels)(&b, 1);
    API(nvnTextureBuilderSetFormat)(&b, NVN_FORMAT_RGBA_DXT1);
    API(nvnTextureBuilderSetStorage)(&b, &pool, (ptrdiff_t)off);
    size_t sz = API(nvnTextureBuilderGetStorageSize)(&b);
    memset(memory + off, 0, sz);

    NVNtexture ta = {0}, tb = {0};
    REQUIRE(API(nvnTextureInitialize)(&ta, &b));
    API(nvnMemoryPoolFlushMappedRange)(&pool, (ptrdiff_t)off, (ptrdiff_t)sz);   // ft_flush → nvn_be_tex_cpu_inferred

    nvn_be_sub_begin();
    id<MTLTexture> ma = tex_mtl((const tex_t *)&ta);
    uint64_t f = nvn_be_sub_commit(); REQUIRE(nvn_be_wait(f, 10000000000ull));
    REQUIRE(ma != nil && [tex_get(((const tex_t *)&ta)->serial) isKindOfClass:[NvPkg class]]);

    REQUIRE(API(nvnTextureInitialize)(&tb, &b));
    const size_t lin_sz = (W / 4) * (H / 4) * 8;
    memset(memory + src_off, 0x5A, lin_sz);
    NVNbufferAddress base = API(nvnMemoryPoolGetBufferAddress)(&pool);
    NVNcopyRegion whole = {0, 0, 0, W, H, 1};
    begin_cmd();
    API(nvnCommandBufferCopyBufferToTexture)(&commands, base + src_off, &tb, NULL, &whole, 0);
    submit_cmd();

    const size_t read_off = 1 << 20;
    memset(memory + read_off, 0, lin_sz);
    begin_cmd();
    API(nvnCommandBufferCopyTextureToBuffer)(&commands, &ta, NULL, &whole, base + read_off, 0);
    submit_cmd();

    size_t bad = 0;
    for (size_t i = 0; i < lin_sz; i++) bad += (memory[read_off + i] != 0x5A);
    CHECK(bad == 0, "⑤ ft_flush 推断的 NvPkg 在同存储 GPU 写后并入共享贴图（bad=%zu/%zu）", bad, lin_sz);

    API(nvnTextureFinalize)(&ta);
    API(nvnTextureFinalize)(&tb);
}

static void test_storage_upload_gpw_and_nvpkg_ph(void) {
    // ⑥a CopyBufferToTexture 后 storage_move 不得提前 gpw_unmark 清掉 GPU 归属
    const int SIDE = 8;
    size_t off1 = 6 << 20, off2 = (6 << 20) + 0x20000, src_off = (6 << 20) + 0x40000;
    NVNtextureBuilder b; API(nvnTextureBuilderSetDefaults)(&b); API(nvnTextureBuilderSetDevice)(&b, &device);
    API(nvnTextureBuilderSetTarget)(&b, NVN_TEXTURE_TARGET_2D);
    API(nvnTextureBuilderSetSize2D)(&b, SIDE, SIDE);
    API(nvnTextureBuilderSetLevels)(&b, 1);
    API(nvnTextureBuilderSetFormat)(&b, NVN_FORMAT_RGBA8);
    size_t sz = API(nvnTextureBuilderGetStorageSize)(&b);

    memset(memory + off1, 0, sz);
    API(nvnTextureBuilderSetStorage)(&b, &pool, (ptrdiff_t)off1);
    NVNtexture tg = {0}; REQUIRE(API(nvnTextureInitialize)(&tg, &b));
    memset(memory + src_off, 0x33, SIDE * SIDE * 4);
    NVNbufferAddress base = API(nvnMemoryPoolGetBufferAddress)(&pool);
    NVNcopyRegion whole = {0, 0, 0, SIDE, SIDE, 1};
    // 编码 CopyBufferToTexture 但先不提交 GPU：t->mem 尚未被 move_bytes 写入，gpw_stale 必须仍标记为陈旧
    nvn_be_sub_begin();
    p_copy_b2t cb2t = {0};
    cb2t.src = base + src_off; cb2t.tex = (const tex_t *)&tg; cb2t.r = whole;
    copy_b2t(&cb2t);
    uint64_t *runs = NULL, stale_b = 0;
    int nr = gpw_stale(((const tex_t *)&tg)->mem, ((const tex_t *)&tg)->L.size, &runs, &stale_b);
    free(runs);
    uint64_t fg = nvn_be_sub_commit(); REQUIRE(nvn_be_wait(fg, 10000000000ull));
    CHECK(nr > 0 && stale_b > 0,
          "⑥a CopyBufferToTexture 编码期（move_bytes 尚未执行）不提前 gpw_unmark（nr=%d stale_b=%llu）", nr, (unsigned long long)stale_b);
    API(nvnTextureFinalize)(&tg);

    // ⑥b NvPkg 贴图经 CopyBufferToTexture 后，texture_storage_upload 不改写 t->mem 破坏 pk->ph，同页邻居 CPU 写不触发误局部重传
    memset(memory + off2, 0x11, sz);
    API(nvnTextureBuilderSetStorage)(&b, &pool, (ptrdiff_t)off2);
    NVNtexture tp = {0}; REQUIRE(API(nvnTextureInitialize)(&tp, &b));
    API(nvnMemoryPoolFlushMappedRange)(&pool, (ptrdiff_t)off2, (ptrdiff_t)sz);
    nvn_be_sub_begin();
    id<MTLTexture> mp = tex_mtl((const tex_t *)&tp);
    uint64_t f = nvn_be_sub_commit(); REQUIRE(nvn_be_wait(f, 10000000000ull));
    REQUIRE(mp != nil && [tex_get(((const tex_t *)&tp)->serial) isKindOfClass:[NvPkg class]]);
    // 等待后台首传页哈希落地（PH_OK）
    NvPkg *pk = tex_get(((const tex_t *)&tp)->serial);
    for (int i = 0; i < 200 && pk->ph && !ph_usable(pk->ph, pk->nph); i++) usleep(1000);
    REQUIRE(pk->ph && ph_usable(pk->ph, pk->nph));

    memset(memory + src_off, 0x77, SIDE * SIDE * 4);
    begin_cmd();
    API(nvnCommandBufferCopyBufferToTexture)(&commands, base + src_off, &tp, NULL, &whole, 0);
    submit_cmd();

    uint64_t partial_before = g_pkg_partial;
    memory[off2 + sz + 64] = 0xBB;   // 同 16 KB 宿主页邻居 CPU 写
    const size_t read_off = 1 << 20;
    memset(memory + read_off, 0, SIDE * SIDE * 4);
    begin_cmd();
    API(nvnCommandBufferCopyTextureToBuffer)(&commands, &tp, NULL, &whole, base + read_off, 0);
    submit_cmd();

    size_t bad = 0;
    for (size_t i = 0; i < SIDE * SIDE * 4; i++) bad += (memory[read_off + i] != 0x77);
    CHECK(g_pkg_partial == partial_before && bad == 0,
          "⑥b NvPkg CopyBufferToTexture 后同页邻居写不误触发局部重传且纹素保持 0x77（partial +%llu bad=%zu）",
          (unsigned long long)(g_pkg_partial - partial_before), bad);
    API(nvnTextureFinalize)(&tp);
}

static void test_draw_img_prescan_int_as_float(void) {
    size_t off = 9 << 20;
    NVNtextureBuilder b; API(nvnTextureBuilderSetDefaults)(&b); API(nvnTextureBuilderSetDevice)(&b, &device);
    API(nvnTextureBuilderSetTarget)(&b, NVN_TEXTURE_TARGET_2D);
    API(nvnTextureBuilderSetSize2D)(&b, 8, 8);
    API(nvnTextureBuilderSetLevels)(&b, 1);
    API(nvnTextureBuilderSetFormat)(&b, NVN_FORMAT_R32UI);
    API(nvnTextureBuilderSetFlags)(&b, NVN_TEXTURE_FLAGS_COMPRESSIBLE);   // 无 IMAGE：初始无 ShaderWrite / PixelFormatView
    API(nvnTextureBuilderSetStorage)(&b, &pool, (ptrdiff_t)off);
    NVNtexture t = {0}; REQUIRE(API(nvnTextureInitialize)(&t, &b));
    nvn_be_reg_tex(30, (const tex_t *)&t, NULL);

    nvn_be_sub_begin();
    id<MTLTexture> m0 = tex_mtl((const tex_t *)&t);
    REQUIRE(m0 != nil);
    S.img[1][0] = 30;
    NvShader *fs = [NvShader new]; fs->stage = 1; fs->rf.nb = 1; fs->rf.b = calloc(1, sizeof *fs->rf.b);
    fs->rf.b[0] = (nvn_rbind){.kind = NVN_RB_IMG, .reg = 0, .dtt = (uint8_t)MTLTextureType2D, .dpf = NVN_DPF_FLOAT, .rw = 1};
    NvShader *noimg = [NvShader new]; noimg->stage = 1; noimg->rf.nb = 0;

    img_wr_prescan(noimg, 1);
    img_wr_prescan(fs, 1);
    int had_wr = g_imwr_npend > 0, had_fit = g_imfit_npend > 0;
    if (g_imwr_npend) img_wr_upgrade();
    if (g_imfit_npend) img_fit_upgrade();
    id<MTLTexture> m1 = tex_mtl((const tex_t *)&t);
    uint64_t f = nvn_be_sub_commit(); REQUIRE(nvn_be_wait(f, 10000000000ull));

    CHECK(noimg->has_img == 1 && fs->has_img == 3,
          "⑦a img_wr_prescan has_img 缓存：无图像=%u（期望 1）、有图像=%u（期望 3）", noimg->has_img, fs->has_img);
    CHECK(had_wr && had_fit && m1 != nil && (m1.usage & MTLTextureUsageShaderWrite) && (m1.usage & MTLTextureUsagePixelFormatView),
          "⑦b 片元 NVN_RB_IMG R32UI→float 预检升级：queued wr=%d fit=%d，升级后 usage=%#lx",
          had_wr, had_fit, (unsigned long)m1.usage);
    S.img[1][0] = 0;
    API(nvnTextureFinalize)(&t);
}

static void test_x32_stencil_swizzle_and_override(void) {
    size_t off = 10 << 20;
    NVNtextureBuilder b; API(nvnTextureBuilderSetDefaults)(&b); API(nvnTextureBuilderSetDevice)(&b, &device);
    API(nvnTextureBuilderSetTarget)(&b, NVN_TEXTURE_TARGET_2D);
    API(nvnTextureBuilderSetSize2D)(&b, 4, 4);
    API(nvnTextureBuilderSetLevels)(&b, 1);
    API(nvnTextureBuilderSetFormat)(&b, NVN_FORMAT_DEPTH32F_STENCIL8);
    API(nvnTextureBuilderSetStorage)(&b, &pool, (ptrdiff_t)off);
    NVNtexture dtex = {0}; REQUIRE(API(nvnTextureInitialize)(&dtex, &b));

    API(nvnTextureBuilderSetDepthStencilMode)(&b, NVN_TEXTURE_DEPTH_STENCIL_MODE_STENCIL);
    NVNtexture stex = {0}; REQUIRE(API(nvnTextureInitialize)(&stex, &b));   // UE4 CustomStencil 模式：同存储、不设 Swizzle

    NVNtextureView sview; API(nvnTextureViewSetDefaults)(&sview);
    API(nvnTextureViewSetDepthStencilMode)(&sview, NVN_TEXTURE_DEPTH_STENCIL_MODE_STENCIL);
    API(nvnTextureViewSetSwizzle)(&sview, NVN_TEXTURE_SWIZZLE_ZERO, NVN_TEXTURE_SWIZZLE_R, NVN_TEXTURE_SWIZZLE_ZERO, NVN_TEXTURE_SWIZZLE_ONE);

    nvn_be_reg_tex(32, (const tex_t *)&stex, NULL);
    nvn_be_reg_tex(33, (const tex_t *)&dtex, (const view_t *)&sview);

    begin_cmd();
    API(nvnCommandBufferSetRenderTargets)(&commands, 0, NULL, NULL, &dtex, NULL);
    API(nvnCommandBufferSetScissor)(&commands, 0, 0, 4, 4);
    API(nvnCommandBufferClearDepthStencil)(&commands, 0.5f, 1, 0x37, 0xff);
    submit_cmd();

    nvn_be_sub_begin();
    os_unfair_lock_lock(&g_rmu);
    id<MTLTexture> mv_default = (__bridge id<MTLTexture>)tex_by_id_ptr(32);
    id<MTLTexture> mv_explicit = (__bridge id<MTLTexture>)tex_by_id_ptr(33);
    os_unfair_lock_unlock(&g_rmu);
    REQUIRE(mv_default && mv_explicit);

    // X32_Stencil8 视图按无符号整数读取。在 Metal 校验层开启时也应能核对四个通道。
    NSString *src = @"#include <metal_stdlib>\nusing namespace metal;\n"
        "kernel void rd(texture2d<uint, access::read> t [[texture(0)]], device uint4 *out [[buffer(0)]]) { out[0] = t.read(uint2(0, 0)); }\n";
    NSError *err = nil;
    id<MTLLibrary> lib = [g_dev newLibraryWithSource:src options:nil error:&err]; REQUIRE(lib);
    id<MTLComputePipelineState> cps = [g_dev newComputePipelineStateWithFunction:[lib newFunctionWithName:@"rd"] error:&err]; REQUIRE(cps);
    id<MTLBuffer> ob = [g_dev newBufferWithLength:32 options:MTLResourceStorageModeShared];
    memset(ob.contents, 0xff, 32);
    // 直接通过 Metal3 / Metal4 独立队列跑一次读回确认真实像素值
    uint64_t f = nvn_be_sub_commit(); REQUIRE(nvn_be_wait(f, 10000000000ull));

    id<MTLCommandQueue> q = [g_dev newCommandQueue];
    id<MTLCommandBuffer> cb = [q commandBuffer];
    id<MTLComputeCommandEncoder> c1 = [cb computeCommandEncoder];
    [c1 setComputePipelineState:cps];
    [c1 setTexture:mv_default atIndex:0]; [c1 setBuffer:ob offset:0 atIndex:0];
    [c1 dispatchThreadgroups:MTLSizeMake(1, 1, 1) threadsPerThreadgroup:MTLSizeMake(1, 1, 1)];
    [c1 setTexture:mv_explicit atIndex:0]; [c1 setBuffer:ob offset:16 atIndex:0];
    [c1 dispatchThreadgroups:MTLSizeMake(1, 1, 1) threadsPerThreadgroup:MTLSizeMake(1, 1, 1)];
    [c1 endEncoding]; [cb commit]; [cb waitUntilCompleted];
    REQUIRE(cb.status == MTLCommandBufferStatusCompleted);
    const uint32_t *res = (const uint32_t *)ob.contents;
    CHECK(mv_default.pixelFormat == MTLPixelFormatX32_Stencil8 &&
          mv_default.swizzle.red == MTLTextureSwizzleRed && mv_default.swizzle.green == MTLTextureSwizzleRed &&
          mv_default.swizzle.blue == MTLTextureSwizzleRed && mv_default.swizzle.alpha == MTLTextureSwizzleRed &&
          res[0] == 0x37u && res[1] == 0x37u && res[2] == 0x37u && res[3] == 0x37u,
          "⑧a X32_Stencil8 默认复制四通道 (R,R,R,R)：GPU 读出 (%#x,%#x,%#x,%#x)", res[0], res[1], res[2], res[3]);
    CHECK(mv_explicit.pixelFormat == MTLPixelFormatX32_Stencil8 &&
          res[4] == 0u && res[5] == 0x37u && res[6] == 0u && res[7] == 1u,
          "⑧b 显式 SetSwizzle(0,R,0,1) 不被覆盖：GPU 读出 (%#x,%#x,%#x,%#x)", res[4], res[5], res[6], res[7]);
    API(nvnTextureFinalize)(&stex);
    API(nvnTextureFinalize)(&dtex);
}

static void test_tbuf_atomic_and_ghost_view_reuse(void) {
    size_t off = 11 << 20;
    NVNtextureBuilder b; API(nvnTextureBuilderSetDefaults)(&b); API(nvnTextureBuilderSetDevice)(&b, &device);
    API(nvnTextureBuilderSetTarget)(&b, NVN_TEXTURE_TARGET_BUFFER);
    API(nvnTextureBuilderSetSize1D)(&b, 64);
    API(nvnTextureBuilderSetFormat)(&b, NVN_FORMAT_R32UI);
    API(nvnTextureBuilderSetStorage)(&b, &pool, (ptrdiff_t)off);
    NVNtexture t = {0}; REQUIRE(API(nvnTextureInitialize)(&t, &b));
    nvn_be_reg_tex(34, (const tex_t *)&t, NULL);
    API(nvnTextureFinalize)(&t);

    nvn_be_sub_begin();
    os_unfair_lock_lock(&g_rmu);
    id<MTLTexture> m1 = (__bridge id<MTLTexture>)tex_by_id_ptr(34);
    os_unfair_lock_unlock(&g_rmu);
    REQUIRE(m1 != nil);
    uint64_t up0 = g_pfv_upgrades;
    S.img[5][0] = 34;
    NvShader *cs = [NvShader new]; cs->stage = 5; cs->rf.has_atomic_image = 1; cs->rf.nb = 1;
    cs->rf.b = calloc(1, sizeof *cs->rf.b);
    cs->rf.b[0] = (nvn_rbind){.kind = NVN_RB_IMG, .reg = 0, .dtt = (uint8_t)MTLTextureTypeTextureBuffer, .dpf = NVN_DPF_UINT, .rw = 1, .atomic_image = 1};
    int atomic_ok = img_atomic_prepare(cs, 5);
    uint64_t up1 = g_pfv_upgrades;
    int atomic_ok2 = img_atomic_prepare(cs, 5);
    uint64_t up2 = g_pfv_upgrades;
    os_unfair_lock_lock(&g_rmu);
    id<MTLTexture> m_atomic = (__bridge id<MTLTexture>)tex_by_id_ptr(34);
    os_unfair_lock_unlock(&g_rmu);
    S.img[5][0] = 0;
    free(cs->rf.b); cs->rf.b = NULL;
    REQUIRE(nvn_be_wait(nvn_be_sub_commit(), 10000000000ull));

    // 挤掉幽灵环：在独立提交里解析 NGHOST + 32 个其它已销毁缓冲纹理，使 34 号的 serial 出环
    nvn_be_sub_begin();
    for (int i = 0; i < NGHOST + 32; i++) {
        API(nvnTextureBuilderSetStorage)(&b, &pool, (ptrdiff_t)(off + 4096 + (size_t)i * 256));
        NVNtexture x = {0}; REQUIRE(API(nvnTextureInitialize)(&x, &b));
        tex_t sx = *(const tex_t *)&x;
        API(nvnTextureFinalize)(&x);
        REQUIRE(tex_mtl(&sx) != nil);
    }
    REQUIRE(nvn_be_wait(nvn_be_sub_commit(), 10000000000ull));

    nvn_be_sub_begin();
    uint64_t gen_before = g_ser_gen;
    os_unfair_lock_lock(&g_rmu);
    id<MTLTexture> m2 = (__bridge id<MTLTexture>)tex_by_id_ptr(34);
    os_unfair_lock_unlock(&g_rmu);
    uint64_t gen_after_lookup = g_ser_gen;
    uint64_t f = nvn_be_sub_commit(); REQUIRE(nvn_be_wait(f, 10000000000ull));

    // main 70dd12655：R32 整数可写缓冲贴图建时就带原子与格式视图用途，首次原子也不用升级（0 次，不是 1 次）
    CHECK(atomic_ok && atomic_ok2 && tex_atomic_usage(m_atomic) && up1 == up0 && up2 == up1,
          "⑨a TARGET_BUFFER R32UI 建时就带原子用途、全程零升级（upgrades %llu→%llu→%llu）",
          (unsigned long long)up0, (unsigned long long)up1, (unsigned long long)up2);
    CHECK(m2 == m_atomic && tex_atomic_usage(m2) && gen_after_lookup == gen_before && g_ser_gen == gen_before,
          "⑨b 幽灵环挤出后仍复用已登记 TARGET_BUFFER 视图（m1=%p m2=%p ser_gen %llu→%llu→%llu）",
          (__bridge void *)m_atomic, (__bridge void *)m2, (unsigned long long)gen_before,
          (unsigned long long)gen_after_lookup, (unsigned long long)g_ser_gen);
}

static void test_overlap_gpu_content(void) {
    // ⑩ 起点不同、存储部分重叠的新描述读 GPU 早先渲染过的内存（12-02 王国之泪草 D-8D8D：流式草图块 260×260 落在载入段被渲染过的两张图块窗口里，
    //   新描述首传取游戏内存，游戏内存里没有 GPU 的渲染结果 → 首传全 0、之后不重传，草消失）。真机上内容就在内存里。
    //   A = 64×64 RGBA8 GPU 贴图（存储正好 16384 字节：每行 256 字节 = 4 个 GOB，64 行 = 一个 8 GOB 高的块），整张清成 0x5A；
    //   B 同描述、起点后移 8192 字节，首次使用前刷新映射（推断的 CPU 写）。期望手算：B 的存储有 8192 字节落在 A 的窗口里（全是 0x5A），
    //   其余 8192 字节是池里原有的 0；块线性只是把 B 的存储字节换个顺序排成纹素，所以 B 读回的 16384 字节里恰好 8192 个 0x5A、8192 个 0
    const int W = 64, H = 64;
    const size_t off = 13 << 20, read_off = off + 0x80000;
    NVNtextureBuilder b; API(nvnTextureBuilderSetDefaults)(&b); API(nvnTextureBuilderSetDevice)(&b, &device);
    API(nvnTextureBuilderSetTarget)(&b, NVN_TEXTURE_TARGET_2D);
    API(nvnTextureBuilderSetSize2D)(&b, W, H);
    API(nvnTextureBuilderSetLevels)(&b, 1);
    API(nvnTextureBuilderSetFormat)(&b, NVN_FORMAT_RGBA8);
    API(nvnTextureBuilderSetStorage)(&b, &pool, (ptrdiff_t)off);
    size_t sz = API(nvnTextureBuilderGetStorageSize)(&b); REQUIRE(sz == 16384);
    memset(memory + off, 0, 0x8000);
    NVNtexture ta = {0}; REQUIRE(API(nvnTextureInitialize)(&ta, &b));
    NVNcopyRegion whole = {0, 0, 0, W, H, 1};
    const float c[4] = {90 / 255.0f, 90 / 255.0f, 90 / 255.0f, 90 / 255.0f};
    begin_cmd(); API(nvnCommandBufferClearTexture)(&commands, &ta, NULL, &whole, c, 15); submit_cmd();   // GPU 渲染 A

    API(nvnTextureBuilderSetStorage)(&b, &pool, (ptrdiff_t)(off + 8192));
    NVNtexture tb = {0}; REQUIRE(API(nvnTextureInitialize)(&tb, &b));
    API(nvnMemoryPoolFlushMappedRange)(&pool, (ptrdiff_t)(off + 8192), (ptrdiff_t)sz);   // 推断的 CPU 写（草图块登记时同样走这里）
    NVNbufferAddress base = API(nvnMemoryPoolGetBufferAddress)(&pool);
    memset(memory + read_off, 0xEE, sz);
    begin_cmd(); API(nvnCommandBufferCopyTextureToBuffer)(&commands, &tb, NULL, &whole, base + read_off, 0); submit_cmd();
    size_t n5a = 0, n0 = 0;
    for (size_t i = 0; i < sz; i++) { n5a += memory[read_off + i] == 0x5A; n0 += memory[read_off + i] == 0; }
    CHECK(n5a == 8192 && n0 == 8192, "⑩ 部分重叠的新描述首用读到 GPU 早先渲染进这段内存的内容：0x5A %zu 个（期望 8192）、0 %zu 个（期望 8192）", n5a, n0);
    API(nvnTextureFinalize)(&tb); API(nvnTextureFinalize)(&ta);
}

// 在后台写回队列上固定交错点。测试结束前只改这一个目标，队列排空后恢复别名表。
static int64_t late_off;
static unsigned late_pass, late_writes;
static alias_key late_alias;
static id<MTLTexture> late_texture;
static void *late_original;
static void simulate_later_write(const alias_key *key, uint64_t offset) {
    if (key->off != late_off || key->pool != (uint64_t)(uintptr_t)&pool || late_writes) return;
    if (late_pass == 3 && offset != 65536) return;
    pthread_mutex_lock(&g_smu);
    uintptr_t wf = (uintptr_t)nvn_hm_get(&g_alias_wrote, key);
    REQUIRE(wf != 0);
    if (late_pass == 4) {
        // 同一位置和写围栏，但登记的 Metal 对象已换。
        late_original = nvn_hm_put(&g_alias, key, (void *)CFBridgingRetain(late_texture));
        REQUIRE(late_original);
    } else if (late_pass >= 5) {
        // 16 KiB 的另一张贴图，分别放在第一段内部或紧挨整张贴图末尾。
        late_alias = *key;
        late_alias.d.width = late_alias.d.height = 64;
        late_alias.off += late_pass == 5 ? 16384 : 131072;
        REQUIRE(!nvn_hm_get(&g_alias, &late_alias));
        alias_put_locked(&late_alias, late_texture);
        nvn_hm_put(&g_alias_wrote, &late_alias, (void *)(wf + 1000));
    } else {
        nvn_hm_put(&g_alias_wrote, key, (void *)(wf + 1000));
    }
    pthread_mutex_unlock(&g_smu);
    late_writes++;
}

static void test_eager_land(void) {
    // ⑪ 游戏 CPU 直接读 GPU 渲染过的贴图存储，中间没有任何新描述从这段内存上传（12-02 0100F2C0115B6000 草 D-8D8D 余下那批：gpu_land 只在上传前落回，
    //   游戏自己在 CPU 上从渲染过的存储拷图块，读到渲染前的 0）。A = 64×64 RGBA8（存储 16384 字节）整张清成 0x5A，提交做完；换一帧再起一次提交，
    //   游戏内存这 16384 字节期望手算：清色的四个通道都是 0x5A，块线性只换顺序，所以全部 16384 个都是 0x5A。负对照关掉主动落回：一个 0x5A 都没有（仍是 0）
    const int W = 64, H = 64;
    for (int pass = 0; pass < 2; pass++) {
        const size_t off = (size_t)(14 + pass) << 20;
        g_eager_off = pass == 0;   // 先负对照（关），再正式（开）
        NVNtextureBuilder b; API(nvnTextureBuilderSetDefaults)(&b); API(nvnTextureBuilderSetDevice)(&b, &device);
        API(nvnTextureBuilderSetTarget)(&b, NVN_TEXTURE_TARGET_2D);
        API(nvnTextureBuilderSetSize2D)(&b, W, H);
        API(nvnTextureBuilderSetLevels)(&b, 1);
        API(nvnTextureBuilderSetFormat)(&b, NVN_FORMAT_RGBA8);
        API(nvnTextureBuilderSetStorage)(&b, &pool, (ptrdiff_t)off);
        size_t sz = API(nvnTextureBuilderGetStorageSize)(&b); REQUIRE(sz == 16384);
        memset(memory + off, 0, sz);
        NVNtexture ta = {0}; REQUIRE(API(nvnTextureInitialize)(&ta, &b));
        NVNcopyRegion whole = {0, 0, 0, W, H, 1};
        const float c[4] = {90 / 255.0f, 90 / 255.0f, 90 / 255.0f, 90 / 255.0f};
        nvn_be_set_frame(1000 + 10 * (uint64_t)pass); begin_cmd(); API(nvnCommandBufferClearTexture)(&commands, &ta, NULL, &whole, c, 15); submit_cmd();   // GPU 渲染 A，做完
        uint64_t an0 = g_land_async_n;
        nvn_be_set_frame(1001 + 10 * (uint64_t)pass); begin_cmd(); submit_cmd();   // 下一帧的提交起头
        nvn_be_land_drain();   // 主动回写在后台做（#2583）：等它写完再数
        size_t n5a = 0;
        for (size_t i = 0; i < sz; i++) n5a += memory[off + i] == 0x5A;
        if (pass == 0) CHECK(n5a == 0, "⑪ 负对照（主动落回关）：游戏内存里 0x5A %zu 个（期望 0：只有上传前才落回）", n5a);
        else { CHECK(n5a == sz, "⑪ 写它的提交做完、下一帧起头：游戏内存里 0x5A %zu 个（期望 %zu）", n5a, sz);
               CHECK(g_land_async_n > an0, "⑪ 这次主动落回不在提交线程上做（异步落回 %llu → %llu 次，期望增加）", (unsigned long long)an0, (unsigned long long)g_land_async_n); }
        API(nvnTextureFinalize)(&ta);
    }
    // ⑫ 读回之后、写回之前这张贴图又被 GPU 写过（异步落回的竞态）：这份读回是旧的，不落、不清过期标记，留给下一轮。
    //   做法：挂起后台落回队列，触发主动落回（读回照常排进 GPU）；在写回前把这张的最后写围栏改成更新的值（模拟又被写过），恢复、等落完。
    //   期望手写：游戏内存仍全是 0（一个 0x5A 都没落）、跳过计数 +1；负对照不改围栏：16384 个全是 0x5A
    // 2 重排后又写，3 写完第一个 64 KiB 后又写，4 同键换对象，5/6 重叠与相邻别名。
    for (int pass = 0; pass < 7; pass++) {
        const size_t off = (7u << 20) + (size_t)pass * 0x40000;
        const int w = pass < 3 ? 64 : 256, h = pass < 3 ? 64 : 128;
        const size_t size = (size_t)w * h * 4;
        g_eager_off = 0;
        NVNtextureBuilder b; API(nvnTextureBuilderSetDefaults)(&b); API(nvnTextureBuilderSetDevice)(&b, &device);
        API(nvnTextureBuilderSetTarget)(&b, NVN_TEXTURE_TARGET_2D); API(nvnTextureBuilderSetSize2D)(&b, w, h);
        API(nvnTextureBuilderSetLevels)(&b, 1); API(nvnTextureBuilderSetFormat)(&b, NVN_FORMAT_RGBA8);
        API(nvnTextureBuilderSetStorage)(&b, &pool, (ptrdiff_t)off);
        REQUIRE(API(nvnTextureBuilderGetStorageSize)(&b) == size); memset(memory + off, 0, size);
        NVNtexture ta = {0}; REQUIRE(API(nvnTextureInitialize)(&ta, &b));
        NVNcopyRegion whole = {0, 0, 0, w, h, 1}; const float c5[4] = {90 / 255.0f, 90 / 255.0f, 90 / 255.0f, 90 / 255.0f};
        nvn_be_set_frame(2000 + 10 * (uint64_t)pass); begin_cmd(); API(nvnCommandBufferClearTexture)(&commands, &ta, NULL, &whole, c5, 15); submit_cmd();   // GPU 渲染，做完
        uint64_t sk0 = g_land_stale_skip;
        dispatch_suspend(land_queue());
        nvn_be_set_frame(2001 + 10 * (uint64_t)pass); begin_cmd(); submit_cmd();   // 主动落回：读回排进 GPU，写回卡在挂起的队列上
        // 后台队列已挂起。更新围栏或设置注入点后再恢复，不依赖 GPU 的完成时间。
        if (pass == 1) { pthread_mutex_lock(&g_smu);   // 改这张（这块池偏移上）的最后写围栏：又被 GPU 写过
            for (uint32_t i = 0; i < g_alias_wrote.cap; i++) { if (!nvn_hm_val_at(&g_alias_wrote, i)) continue; const alias_key *k = (const alias_key *)(nvn_hm_key_at_c(&g_alias_wrote, i));
                if (k->off == (int64_t)off) nvn_hm_val_set(&g_alias_wrote, i, (void *)(uintptr_t)((uint64_t)(uintptr_t)nvn_hm_val_at(&g_alias_wrote, i) + 1000)); }
            pthread_mutex_unlock(&g_smu); }
        if (pass >= 2) {
            late_off = (int64_t)off; late_pass = (unsigned)pass; late_writes = 0;
            if (pass >= 4) {
                NSUInteger tw = pass == 4 ? w : 64, th = pass == 4 ? h : 64;
                late_texture = [g_dev newTextureWithDescriptor:[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                                                                 width:tw height:th mipmapped:NO]];
                REQUIRE(late_texture);
            }
            g_land_before_piece = simulate_later_write;
        }
        dispatch_resume(land_queue()); nvn_be_land_drain();
        g_land_before_piece = NULL;
        if (pass >= 4) {
            REQUIRE(late_writes == 1);
            pthread_mutex_lock(&g_smu);
            if (pass == 4) {
                alias_key key; alias_key_of(&key, (const tex_t *)&ta);
                CFRelease(nvn_hm_put(&g_alias, &key, late_original));
                late_original = NULL;
            } else CFRelease(alias_del_locked(&late_alias));
            pthread_mutex_unlock(&g_smu);
            late_texture = nil;
        }
        size_t n5a = 0; for (size_t i = 0; i < size; i++) n5a += memory[off + i] == 0x5A;
        if (pass == 0) CHECK(n5a == 16384 && g_land_stale_skip == sk0, "⑫ 负对照（读回后没再写）：落回 0x5A %zu 个（期望 16384）、跳过 +%llu（期望 0）", n5a, (unsigned long long)(g_land_stale_skip - sk0));
        else if (pass == 2) {
            uint64_t *runs = NULL, stale = 0;
            gpw_stale(memory + off, 16384, &runs, &stale);
            free(runs);
            CHECK(late_writes == 1 && n5a == 0 && g_land_stale_skip == sk0 + 1 && stale == 16384,
                  "⑫ 重排时又有 GPU 写：交错 %u 次、旧值 %zu 个、跳过 +%llu、待回写 %llu 字节（期望 1/0/1/16384）",
                  late_writes, n5a, (unsigned long long)(g_land_stale_skip - sk0), (unsigned long long)stale);
        } else if (pass >= 3) {
            // 未落的区间必须逐字节为零，且整段仍在待回写表内，其余均为 0x5A。
            const size_t lo = pass == 3 ? 65536 : pass == 4 ? 0 : pass == 5 ? 16384 : size;
            const size_t hi = pass == 5 ? 32768 : size;
            size_t bad = 0;
            for (size_t j = 0; j < size; j++) bad += memory[off + j] != ((lo <= j && j < hi) ? 0 : 0x5A);
            uint64_t *runs = NULL, stale = 0;
            int nr = gpw_stale(memory + off, size, &runs, &stale);
            int exact = hi > lo ? nr == 1 && runs[0] == lo && runs[1] == hi : nr == 0;
            free(runs);
            CHECK(late_writes == 1 && !bad && exact && stale == hi - lo && g_land_stale_skip == sk0 + (hi > lo),
                  "⑫ 交错 %d：写入 %u 次、字节不符 %zu、待回写 %llu（期望 %zu）、跳过 +%llu",
                  pass, late_writes, bad, (unsigned long long)stale, hi - lo, (unsigned long long)(g_land_stale_skip - sk0));
        } else CHECK(n5a == 0 && g_land_stale_skip == sk0 + 1, "⑫ 读回后又被 GPU 写过：落回 0x5A %zu 个（期望 0）、跳过 +%llu（期望 1）", n5a, (unsigned long long)(g_land_stale_skip - sk0));
        API(nvnTextureFinalize)(&ta);
    }
    g_eager_off = 0;
}

// ⑭ #3266 D-GQGC：GPU 写进贴图、还没落回游戏内存，游戏就放掉贴图、把这段内存复用成别的数据并写入。Switch 上 GPU 的写在前、游戏的写在后，
//   内存里留的是游戏的新数据；我们的落回是晚到的 GPU 写，不能盖到游戏后写的字节上。
//   A = 64×64 RGBA8（存储 16384 字节，原为 0）清成 0x5A、提交做完，随即 Finalize（游戏放掉）。期望按 Switch 语义手写：
//   0 游戏在落回途中（读回已做完、写回之前）往这段写 0xC3：16384 字节全是 0xC3
//   1 GPU 写完、下一次主动落回之前，游戏往这段写全 0（和记账时的字节一样，按内容核不出被写过）：16384 字节全是 0，没有 0x5A
//   2 负对照：游戏不写，放掉之后照样落回：16384 字节全是 0x5A（证明放掉的贴图仍会落回，0 / 1 两例走到了落回）
//   3 12-18 真机局的形状（#3266 一款大型 3D 游戏的局 land range skipped 0x78e9bc4000..0x78e9bc6000，8 KB，从 16 KB 页起点开始，帧 4324）：
//     64×32 RGBA8（8192 字节）放在页起点，GPU 清成 0x5A，放掉后下一次主动落回之前游戏往这 8 KB 写回与记账时相同的 0（按内容核不出被写过，
//     只有写跟踪戳能查到）：8192 字节全是 0，没有 0x5A（游戏后写的赢）。写不同字节（如 0xC3）按内容哈希就核得出，撤掉修法②也绿，区分不了，故用 0
//   撤掉修法②（gpw_cpu_wrote 恒 0）时 0 / 1 / 3 都该红，2 照绿
static int64_t reuse_off; static int reuse_done;
static void simulate_reuse(const alias_key *key, uint64_t offset) {
    (void)offset;
    if (key->off != reuse_off || key->pool != (uint64_t)(uintptr_t)&pool || reuse_done) return;
    memset(memory + reuse_off, 0xC3, 16384);   // 游戏线程的写：页受写保护时经缺页登记，同真机
    reuse_done = 1;
}
static void test_land_after_reuse(void) {
    for (int pass = 0; pass < 4; pass++) {
        const int w = 64, h = pass == 3 ? 32 : 64; const size_t size = (size_t)w * h * 4;
        const size_t off = (21u << 20) + (size_t)pass * 0x40000;
        REQUIRE(off + size <= POOL_SIZE);
        g_eager_off = 0;
        NVNtextureBuilder b; API(nvnTextureBuilderSetDefaults)(&b); API(nvnTextureBuilderSetDevice)(&b, &device);
        API(nvnTextureBuilderSetTarget)(&b, NVN_TEXTURE_TARGET_2D); API(nvnTextureBuilderSetSize2D)(&b, w, h);
        API(nvnTextureBuilderSetLevels)(&b, 1); API(nvnTextureBuilderSetFormat)(&b, NVN_FORMAT_RGBA8);
        API(nvnTextureBuilderSetStorage)(&b, &pool, (ptrdiff_t)off);
        REQUIRE(API(nvnTextureBuilderGetStorageSize)(&b) == size); memset(memory + off, 0, size);
        NVNtexture ta = {0}; REQUIRE(API(nvnTextureInitialize)(&ta, &b));
        NVNcopyRegion whole = {0, 0, 0, w, h, 1}; const float c5[4] = {90 / 255.0f, 90 / 255.0f, 90 / 255.0f, 90 / 255.0f};
        nvn_be_set_frame(3000 + 10 * (uint64_t)pass); begin_cmd(); API(nvnCommandBufferClearTexture)(&commands, &ta, NULL, &whole, c5, 15); submit_cmd();
        API(nvnTextureFinalize)(&ta);   // 游戏放掉贴图
        if (pass == 1) memset(memory + off, 0, size);   // 复用：写入的新数据恰与原字节相同
        if (pass == 3) memset(memory + off, 0, size);   // 真机形状：页起点 8 KB，落回前复用写入与原字节相同的 0
        if (pass == 0) { reuse_off = (int64_t)off; reuse_done = 0; g_land_before_piece = simulate_reuse; dispatch_suspend(land_queue()); }
        nvn_be_set_frame(3001 + 10 * (uint64_t)pass); begin_cmd(); submit_cmd();   // 下一帧起头：主动落回
        if (pass == 0) dispatch_resume(land_queue());
        nvn_be_land_drain(); g_land_before_piece = NULL;
        nvn_be_set_frame(3002 + 10 * (uint64_t)pass); begin_cmd(); submit_cmd(); nvn_be_land_drain();   // 再一帧：之后的落回也不能盖
        size_t n5a = 0, nc3 = 0, n0 = 0;
        for (size_t i = 0; i < size; i++) { n5a += memory[off + i] == 0x5A; nc3 += memory[off + i] == 0xC3; n0 += memory[off + i] == 0; }
        if (pass == 0) CHECK(reuse_done && nc3 == size, "⑭ 落回途中游戏复用写 0xC3：写入 %d 次，0xC3 %zu 个、0x5A %zu 个（期望 1 / %zu / 0）", reuse_done, nc3, n5a, size);
        else if (pass == 1) CHECK(n0 == size, "⑭ 落回前游戏复用写入与原字节相同的 0：0 有 %zu 个、0x5A %zu 个（期望 %zu / 0）", n0, n5a, size);
        else if (pass == 2) CHECK(n5a == size, "⑭ 负对照（游戏不写）：放掉后照样落回，0x5A %zu 个（期望 %zu）", n5a, size);
        else CHECK(n0 == size, "⑭ 真机形状（页起点 8 KB，帧 4324 那次跳过）落回前复用写入与原字节相同的 0：0 有 %zu 个、0x5A %zu 个（期望 %zu / 0）", n0, n5a, size);
    }
    g_eager_off = 0;
}

// 五层二维数组，分别写中间层和末层，核实 GPU 传回的字节数与游戏内存中的层偏移。
// 旧用例在 7–9 MiB 与 14–16 MiB 各留下了有意延后的写入。新用例使用互不重叠的存储。
static void require_clean_layers(size_t off, size_t size) {
    REQUIRE(off + size <= POOL_SIZE);
    uint64_t *runs = NULL, bytes = 0;
    int nr = gpw_stale(memory + off, size, &runs, &bytes);
    free(runs);
    REQUIRE(!nr && !bytes);
}

static void test_eager_array(void) {
    const size_t off = 16 << 20;
    const int W = 64, H = 64, layers = 5;
    NVNtextureBuilder b;
    API(nvnTextureBuilderSetDefaults)(&b); API(nvnTextureBuilderSetDevice)(&b, &device);
    API(nvnTextureBuilderSetTarget)(&b, NVN_TEXTURE_TARGET_2D_ARRAY);
    API(nvnTextureBuilderSetSize3D)(&b, W, H, layers);
    API(nvnTextureBuilderSetLevels)(&b, 1); API(nvnTextureBuilderSetFormat)(&b, NVN_FORMAT_RGBA8);
    API(nvnTextureBuilderSetStorage)(&b, &pool, (ptrdiff_t)off);
    const size_t layer = W * H * 4;
    REQUIRE(API(nvnTextureBuilderGetStorageSize)(&b) == layers * layer);
    require_clean_layers(off, layers * layer);
    memset(memory + off, 0, layers * layer);
    NVNtexture tex = {0}; REQUIRE(API(nvnTextureInitialize)(&tex, &b));
    g_eager_off = 1;
    for (int pass = 0; pass < 4; pass++) {
        int first = pass == 0 ? 2 : pass == 1 ? 4 : pass == 2 ? 0 : 1, count = pass == 2 ? layers : 1;
        unsigned byte = 41 + pass;
        float f = byte / 255.0f;
        const float clear[4] = {f, f, f, f};
        NVNcopyRegion rect = {0, 0, first, W, H, count};
        nvn_be_set_frame(3000 + pass);
        begin_cmd(); API(nvnCommandBufferClearTexture)(&commands, &tex, NULL, &rect, clear, 15);
        if (pass == 3) {
            NVNcopyRegion other = {0, 0, 3, W, H, 1};
            API(nvnCommandBufferClearTexture)(&commands, &tex, NULL, &other, clear, 15);
            count = 3;   // 第 1、3 层分开写，回读取两端之间的三层；第 2 层保留上一轮内容。
        }
        submit_cmd();
        size_t before = g_land_test_bytes;
        gpu_land_x((const tex_t *)&tex, 1); nvn_be_land_drain();
        size_t read = g_land_test_bytes - before, bad = 0;
        for (int l = 0; l < layers; l++) {
            unsigned expected = pass == 3 ? ((l == 1 || l == 3) ? 44 : 43) : pass == 2 ? 43 : l == 2 ? 41 : l == 4 && pass == 1 ? 42 : 0;
            for (size_t i = 0; i < layer; i++) bad += memory[off + l * layer + i] != expected;
        }
        CHECK(read == layer * count && !bad,
              "数组层 %d+%d：读回 %zu 字节（期望 %zu），含未改层不符 %zu 字节（期望 0）",
              first, count, read, layer * count, bad);
    }
    g_eager_off = 0;
    API(nvnTextureFinalize)(&tex);
}

static void test_eager_array_padding(void) {
    // 68×36、两级，第二级只有 34×18。边界 GOB 内没有纹素的字节也必须保留。
    const size_t off = (16 << 20) + (512 << 10);
    const int layers = 4, base_bytes = 68 * 36 * 4, mip_bytes = 34 * 18 * 4;
    NVNtextureBuilder b;
    API(nvnTextureBuilderSetDefaults)(&b); API(nvnTextureBuilderSetDevice)(&b, &device);
    API(nvnTextureBuilderSetTarget)(&b, NVN_TEXTURE_TARGET_2D_ARRAY);
    API(nvnTextureBuilderSetSize3D)(&b, 68, 36, layers);
    API(nvnTextureBuilderSetLevels)(&b, 2); API(nvnTextureBuilderSetFormat)(&b, NVN_FORMAT_RGBA8);
    API(nvnTextureBuilderSetStorage)(&b, &pool, (ptrdiff_t)off);
    size_t size = API(nvnTextureBuilderGetStorageSize)(&b), layer = size / layers;
    REQUIRE(layer > base_bytes + mip_bytes && size % layers == 0 && size < (256 << 10));
    require_clean_layers(off, size);
    memset(memory + off, 0x31, size);
    NVNtexture tex = {0}; REQUIRE(API(nvnTextureInitialize)(&tex, &b));
    NVNtextureView view; API(nvnTextureViewSetDefaults)(&view); API(nvnTextureViewSetLevels)(&view, 1, 1);
    const float f = 93 / 255.0f, color[4] = {f,f,f,f};
    NVNcopyRegion rect = {0, 0, 1, 34, 18, 2};
    g_eager_off = 1;
    nvn_be_set_frame(3100);
    begin_cmd(); API(nvnCommandBufferClearTexture)(&commands, &tex, &view, &rect, color, 15); submit_cmd();
    size_t before = g_land_test_bytes;
    gpu_land_x((const tex_t *)&tex, 1); nvn_be_land_drain();
    size_t read = g_land_test_bytes - before;
    CHECK(read == (base_bytes + mip_bytes) * 2, "数组两层各读回两级：%zu 字节（期望 %d）", read, (base_bytes + mip_bytes) * 2);
    for (int l = 0; l < layers; l++) {
        size_t old = 0, changed = 0;
        for (size_t i = 0; i < layer; i++) {
            uint8_t v = memory[off + l * layer + i];
            old += v == 0x31; changed += v == 93;
        }
        size_t want = l == 1 || l == 2 ? mip_bytes : 0;
        CHECK(changed == want && old == layer - want, "数组层 %d：改色字节 %zu（期望 %zu），原值及填充 %zu（期望 %zu）", l, changed, want, old, layer - want);
    }
    g_eager_off = 0;
    API(nvnTextureFinalize)(&tex);
}

// 256 个完整行后跟 7 行。行宽塞满 GOB 时只需预读最后一带，
// 右侧也有填充时仍须保留每一行的末尾。两个被改的层前后都留原值。
static void test_eager_row_padding(int W, size_t off) {
    const int H = 263, layers = 4;
    NVNtextureBuilder b;
    API(nvnTextureBuilderSetDefaults)(&b); API(nvnTextureBuilderSetDevice)(&b, &device);
    API(nvnTextureBuilderSetTarget)(&b, NVN_TEXTURE_TARGET_2D_ARRAY);
    API(nvnTextureBuilderSetSize3D)(&b, W, H, layers);
    API(nvnTextureBuilderSetLevels)(&b, 1); API(nvnTextureBuilderSetFormat)(&b, NVN_FORMAT_RGBA8);
    API(nvnTextureBuilderSetStorage)(&b, &pool, (ptrdiff_t)off);
    size_t size = API(nvnTextureBuilderGetStorageSize)(&b), layer = size / layers;
    REQUIRE(layer > (size_t)W * H * 4 && size % layers == 0 && off + size <= POOL_SIZE);
    uint8_t *expected = malloc(size), *row = malloc((size_t)W * H * 4);
    REQUIRE(expected && row);
    require_clean_layers(off, size);
    memset(memory + off, 0x31, size); memset(expected, 0x31, size); memset(row, 93, (size_t)W * H * 4);
    NVNtexture tex = {0}; REQUIRE(API(nvnTextureInitialize)(&tex, &b));
    for (int ly = 1; ly < 3; ly++) REQUIRE(!nvn_swizzle(&((tex_t *)&tex)->d, 0, ly, row, W * 4, expected));
    const float f = 93 / 255.0f, color[4] = {f,f,f,f};
    NVNcopyRegion rect = {0, 0, 1, W, H, 2};
    g_eager_off = 1;
    nvn_be_set_frame(3200 + W);
    begin_cmd(); API(nvnCommandBufferClearTexture)(&commands, &tex, NULL, &rect, color, 15); submit_cmd();
    size_t before = g_land_test_seed;
    gpu_land_x((const tex_t *)&tex, 1); nvn_be_land_drain();
    size_t seed = g_land_test_seed - before, want = 2 * (layer - (W % 16 ? 0 : 256 * W * 4));
    CHECK(!memcmp(expected, memory + off, size), "宽 %d：逐字节核对有效区域、邻层和填充", W);
    CHECK(seed == want, "宽 %d：预读 %zu 字节（期望 %zu）", W, seed, want);
    g_eager_off = 0;
    API(nvnTextureFinalize)(&tex); free(expected); free(row);
}

static void test_eager_land_no_stale_cooldown(void) {
    // ⑬ 静止贴图不再空查也不白烧 30 帧冷却：第 2001 帧首次落回 0x5A；隔 30 帧未再写（2031 帧）不应重复调 gpu_land；
    //   紧接着第 2032 帧重新清成 0xA5，第 2033 帧起头应立即落回全部 16384 个 0xA5（改前 2031 帧空查重启 30 帧冷却，2033 帧拿不到 0xA5）
    const int W = 64, H = 64;
    const size_t off = 12 << 20;
    g_eager_off = 0;
    NVNtextureBuilder b; API(nvnTextureBuilderSetDefaults)(&b); API(nvnTextureBuilderSetDevice)(&b, &device);
    API(nvnTextureBuilderSetTarget)(&b, NVN_TEXTURE_TARGET_2D);
    API(nvnTextureBuilderSetSize2D)(&b, W, H);
    API(nvnTextureBuilderSetLevels)(&b, 1);
    API(nvnTextureBuilderSetFormat)(&b, NVN_FORMAT_RGBA8);
    API(nvnTextureBuilderSetStorage)(&b, &pool, (ptrdiff_t)off);
    size_t sz = API(nvnTextureBuilderGetStorageSize)(&b); REQUIRE(sz == 16384);
    memset(memory + off, 0, sz);
    NVNtexture ta = {0}; REQUIRE(API(nvnTextureInitialize)(&ta, &b));
    NVNcopyRegion whole = {0, 0, 0, W, H, 1};
    const float c5a[4] = {90 / 255.0f, 90 / 255.0f, 90 / 255.0f, 90 / 255.0f};
    const float ca5[4] = {165 / 255.0f, 165 / 255.0f, 165 / 255.0f, 165 / 255.0f};
    nvn_be_set_frame(2000); begin_cmd(); API(nvnCommandBufferClearTexture)(&commands, &ta, NULL, &whole, c5a, 15); submit_cmd();
    nvn_be_set_frame(2001); begin_cmd(); submit_cmd(); nvn_be_land_drain();   // 主动回写在后台做（#2583）：等它写完再数
    size_t n5a = 0; for (size_t i = 0; i < sz; i++) n5a += memory[off + i] == 0x5A;
    uint64_t tex_before = g_eager_tex;
    nvn_be_set_frame(2031); begin_cmd(); submit_cmd(); nvn_be_land_drain();
    uint64_t tex_after = g_eager_tex;
    nvn_be_set_frame(2032); begin_cmd(); API(nvnCommandBufferClearTexture)(&commands, &ta, NULL, &whole, ca5, 15); submit_cmd();
    nvn_be_set_frame(2033); begin_cmd(); submit_cmd(); nvn_be_land_drain();
    size_t na5 = 0; for (size_t i = 0; i < sz; i++) na5 += memory[off + i] == 0xA5;
    CHECK(n5a == sz && tex_after == tex_before && na5 == sz,
          "⑬ 静止不重查、不误锁冷却：首落 0x5A=%zu/%zu、隔30帧无新写查次增量=%llu（期望 0）、再写后下帧即落 0xA5=%zu/%zu",
          n5a, sz, (unsigned long long)(tex_after - tex_before), na5, sz);
    API(nvnTextureFinalize)(&ta);
}

static void test_alias_usage_remember(void) {
    // ⑭ 同一池+偏移+描述（alias_key）升级出 PixelFormatView 后即使被动态分辨率 / 同存储接管挤出 g_alias，
    //   下次同描述贴图按 alias_key 重建时直接自带学到的用途（不反复触发 tex_upgrade 与 D-67FG 告警），且池销毁时清理记录
    uint8_t *m2 = NULL; REQUIRE(!posix_memalign((void **)&m2, 65536, 1 << 20)); memset(m2, 0, 1 << 20);
    NVNmemoryPoolBuilder pb2; API(nvnMemoryPoolBuilderSetDefaults)(&pb2); API(nvnMemoryPoolBuilderSetDevice)(&pb2, &device);
    API(nvnMemoryPoolBuilderSetStorage)(&pb2, m2, 1 << 20);
    API(nvnMemoryPoolBuilderSetFlags)(&pb2, NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS | NVN_MEMORY_POOL_FLAGS_GPU_CACHED);
    NVNmemoryPool p2 = {0}; REQUIRE(API(nvnMemoryPoolInitialize)(&p2, &pb2));

    NVNtextureBuilder ba; API(nvnTextureBuilderSetDefaults)(&ba); API(nvnTextureBuilderSetDevice)(&ba, &device);
    API(nvnTextureBuilderSetTarget)(&ba, NVN_TEXTURE_TARGET_2D);
    API(nvnTextureBuilderSetSize2D)(&ba, 64, 64);
    API(nvnTextureBuilderSetLevels)(&ba, 1);
    API(nvnTextureBuilderSetFormat)(&ba, NVN_FORMAT_RGBA8);
    API(nvnTextureBuilderSetFlags)(&ba, NVN_TEXTURE_FLAGS_COMPRESSIBLE);
    API(nvnTextureBuilderSetStorage)(&ba, &p2, 0);
    NVNtexture ta = {0}; REQUIRE(API(nvnTextureInitialize)(&ta, &ba));
    nvn_be_sub_begin();
    id<MTLTexture> m1 = tex_mtl((const tex_t *)&ta);
    REQUIRE(m1 != nil && !(m1.usage & MTLTextureUsagePixelFormatView));
    uint64_t u0 = g_pfv_upgrades;
    id<MTLTexture> m2u = tex_upgrade_pfv((const tex_t *)&ta, m1, MTLPixelFormatR32Uint);
    uint64_t u1 = g_pfv_upgrades;
    REQUIRE(m2u != nil && (m2u.usage & MTLTextureUsagePixelFormatView) && u1 == u0 + 1);
    uint64_t f0 = nvn_be_sub_commit(); REQUIRE(nvn_be_wait(f0, 10000000000ull));
    API(nvnTextureFinalize)(&ta);

    // 推进 16 次提交跨过 ALIAS_IDLE，再在同一偏移建一张不同尺寸贴图 tc 接管存储把原 g_alias 挤掉
    for (int i = 0; i < ALIAS_IDLE + 2; i++) { nvn_be_sub_begin(); uint64_t f = nvn_be_sub_commit(); REQUIRE(nvn_be_wait(f, 10000000000ull)); }
    NVNtextureBuilder bc; API(nvnTextureBuilderSetDefaults)(&bc); API(nvnTextureBuilderSetDevice)(&bc, &device);
    API(nvnTextureBuilderSetTarget)(&bc, NVN_TEXTURE_TARGET_2D);
    API(nvnTextureBuilderSetSize2D)(&bc, 128, 64);
    API(nvnTextureBuilderSetLevels)(&bc, 1);
    API(nvnTextureBuilderSetFormat)(&bc, NVN_FORMAT_RGBA8);
    API(nvnTextureBuilderSetStorage)(&bc, &p2, 0);
    NVNtexture tc = {0}; REQUIRE(API(nvnTextureInitialize)(&tc, &bc));
    nvn_be_sub_begin(); REQUIRE(tex_mtl((const tex_t *)&tc) != nil);
    uint64_t fc = nvn_be_sub_commit(); REQUIRE(nvn_be_wait(fc, 10000000000ull));
    API(nvnTextureFinalize)(&tc);
    for (int i = 0; i < ALIAS_IDLE + 2; i++) { nvn_be_sub_begin(); uint64_t f = nvn_be_sub_commit(); REQUIRE(nvn_be_wait(f, 10000000000ull)); }

    // 用相同描述重建 tb：首次建图就应直接带 PixelFormatView，不再进 tex_upgrade
    NVNtexture tb = {0}; REQUIRE(API(nvnTextureInitialize)(&tb, &ba));
    nvn_be_sub_begin();
    id<MTLTexture> m3 = tex_mtl((const tex_t *)&tb);
    uint64_t fb = nvn_be_sub_commit(); REQUIRE(nvn_be_wait(fb, 10000000000ull));
    uint64_t u2 = g_pfv_upgrades;
    int reborn_has_pfv = m3 != nil && (m3.usage & MTLTextureUsagePixelFormatView) != 0 && u2 == u1;
    API(nvnTextureFinalize)(&tb);

    // 验证池销毁时同步清理该池在 g_alias_usage 中的条目
    pthread_mutex_lock(&g_smu);
    size_t n_before = g_alias_usage.n;
    pthread_mutex_unlock(&g_smu);
    API(nvnMemoryPoolFinalize)(&p2);
    free(m2);
    pthread_mutex_lock(&g_smu);
    size_t n_after = g_alias_usage.n;
    pthread_mutex_unlock(&g_smu);

    CHECK(reborn_has_pfv && n_before > 0 && n_after < n_before,
          "⑭ 别名键升级用途记忆：被挤出后重建自带 PixelFormatView=%d（upgrades=%llu==%llu）、池销毁清理条目(%zu→%zu)",
          reborn_has_pfv, (unsigned long long)u2, (unsigned long long)u1, n_before, n_after);
}

// ⑯ 3D 贴图（两级）每一页都被游戏改过：每一级只传一次；两次登记之间画过一笔的，各传各的（去重只在一次检查之内）。
//   期望手算：R8 128×128×64 = 1048576 字节，下一级 64×64×32 = 131072 字节，合计 1179648，与变了多少页无关。
//   第一笔读到第一次改的 0xA1，第二笔读到第二次改的 0xB2；第一笔交出去后不等它画完就改，所以登记时没把内容拷走的话第一笔会读到 0xB2
static void test_volume_once_per_check(void) {
    enum { W = 128, H = 128, D = 64, LV0 = W * H * D, LV1 = LV0 / 8, OFF = 8 << 20, SRC = 1 << 20, OUT1 = 10 << 20, OUT2 = 12 << 20, OUT3 = 14 << 20 };
    NVNtextureBuilder b; API(nvnTextureBuilderSetDefaults)(&b); API(nvnTextureBuilderSetDevice)(&b, &device);
    API(nvnTextureBuilderSetTarget)(&b, NVN_TEXTURE_TARGET_3D); API(nvnTextureBuilderSetSize3D)(&b, W, H, D);
    API(nvnTextureBuilderSetLevels)(&b, 2); API(nvnTextureBuilderSetFormat)(&b, NVN_FORMAT_R8);
    size_t sz = API(nvnTextureBuilderGetStorageSize)(&b); REQUIRE(OFF + sz <= OUT1);
    memset(memory + OFF, 0x11, sz); API(nvnTextureBuilderSetStorage)(&b, &pool, OFF);
    NVNtexture tv = {0}; REQUIRE(API(nvnTextureInitialize)(&tv, &b));
    nvn_be_sub_begin(); id<MTLTexture> m0 = tex_mtl((const tex_t *)&tv); uint64_t f = nvn_be_sub_commit(); REQUIRE(nvn_be_wait(f, 10000000000ull));
    REQUIRE(m0 != nil && [tex_get(((const tex_t *)&tv)->serial) isKindOfClass:[NvPkg class]]);
    NvPkg *pk = tex_get(((const tex_t *)&tv)->serial);
    for (int i = 0; i < 2000 && pk->ph && !ph_usable(pk->ph, pk->nph); i++) usleep(1000);
    REQUIRE(pk->ph && ph_usable(pk->ph, pk->nph) && pk->nph > 1);
    // GPU 写一小块：此后游戏改的页按矩形补传（不整张换），走的就是出过事的那条路
    NVNbufferAddress base = API(nvnMemoryPoolGetBufferAddress)(&pool); memset(memory + SRC, 0x77, 4096); NVNcopyRegion bit = {0, 0, 0, 16, 16, 1};
    begin_cmd(); API(nvnCommandBufferCopyBufferToTexture)(&commands, base + SRC, &tv, NULL, &bit, 0); submit_cmd();
    memset(memory + OUT1, 0, LV0); memset(memory + OUT2, 0, LV0); memset(memory + OUT3, 0, LV1);
    uint64_t up[2], partial = g_pkg_partial, fence[2]; const uint8_t val[2] = {0xA1, 0xB2};
    for (int i = 0; i < 2; i++) {
        memset(memory + OFF, val[i], sz);
        p_copy_b2t c = {0}; c.src = base + (i ? OUT2 : OUT1); c.tex = (const tex_t *)&tv; c.r = (NVNcopyRegion){0, 0, 0, W, H, D};
        uint64_t was = nvn_be_upload_bytes(); nvn_be_sub_begin(); copy_t2b(&c); fence[i] = nvn_be_sub_commit(); up[i] = nvn_be_upload_bytes() - was;
    }
    REQUIRE(nvn_be_wait(fence[0], 10000000000ull) && nvn_be_wait(fence[1], 10000000000ull));
    CHECK(g_pkg_partial == partial + 2, "⑯ 两次都走按矩形补传那条路（%llu 次，期望 2）", (unsigned long long)(g_pkg_partial - partial));
    CHECK(up[0] == LV0 + LV1 && up[1] == LV0 + LV1, "⑯ %zu 页全变：两次各传 %llu / %llu 字节（期望都是 %d：每级一次）", pk->nph, (unsigned long long)up[0], (unsigned long long)up[1], LV0 + LV1);
    size_t bad1 = 0, bad2 = 0, bad3 = 0; for (size_t i = 0; i < LV0; i++) { bad1 += memory[OUT1 + i] != 0xA1; bad2 += memory[OUT2 + i] != 0xB2; }
    CHECK(!bad1 && !bad2, "⑯ 登记 → 画 → 游戏再改 → 再登记：前一笔是旧内容、后一笔是新内容（不符 %zu / %zu 纹素，共 %d）", bad1, bad2, LV0);
    NVNtextureView v; API(nvnTextureViewSetDefaults)(&v); API(nvnTextureViewSetLevels)(&v, 1, 1); NVNcopyRegion r1 = {0, 0, 0, W / 2, H / 2, D / 2};
    begin_cmd(); API(nvnCommandBufferCopyTextureToBuffer)(&commands, &tv, &v, &r1, base + OUT3, 0); submit_cmd();
    for (size_t i = 0; i < LV1; i++) bad3 += memory[OUT3 + i] != 0xB2;
    CHECK(!bad3, "⑯ 第二级也是新内容、没漏（不符 %zu 纹素，共 %d）", bad3, LV1);
    API(nvnTextureFinalize)(&tv);
}

// ⑮ 扩池（nvn_be_pool_cover）解除池后那张贴图的写保护之后：内容没变，贴图一个字节都不重传；查过一次后页重新设回只读
static void test_pool_cover_neighbor_texture(void) {
    enum { SIDE = 256, OFF = 9 << 20, HEAD = 0x24000 };   // 贴图存储紧跟在一段 0x24000 的「池」后面
    NVNtextureBuilder b; API(nvnTextureBuilderSetDefaults)(&b); API(nvnTextureBuilderSetDevice)(&b, &device);
    API(nvnTextureBuilderSetTarget)(&b, NVN_TEXTURE_TARGET_2D); API(nvnTextureBuilderSetSize2D)(&b, SIDE, SIDE);
    API(nvnTextureBuilderSetLevels)(&b, 1); API(nvnTextureBuilderSetFormat)(&b, NVN_FORMAT_RGBA8);
    size_t sz = API(nvnTextureBuilderGetStorageSize)(&b); memset(memory + OFF, 0x3C, sz); API(nvnTextureBuilderSetStorage)(&b, &pool, OFF);
    NVNtexture tx = {0}; REQUIRE(API(nvnTextureInitialize)(&tx, &b));
    API(nvnMemoryPoolFlushMappedRange)(&pool, OFF, (ptrdiff_t)sz);
    nvn_be_sub_begin(); id<MTLTexture> m0 = tex_mtl((const tex_t *)&tx); uint64_t f = nvn_be_sub_commit(); REQUIRE(nvn_be_wait(f, 10000000000ull) && m0);
    REQUIRE([tex_get(((const tex_t *)&tx)->serial) isKindOfClass:[NvPkg class]]); NvPkg *pk = tex_get(((const tex_t *)&tx)->serial);
    for (int i = 0; i < 2000 && pk->ph && !ph_usable(pk->ph, pk->nph); i++) usleep(1000);
    REQUIRE(pk->ph && ph_usable(pk->ph, pk->nph));
    int armed0 = nvn_dirty_protect_armed(memory + OFF, sz), prot0 = mem_first_prot((uint64_t)(uintptr_t)memory + OFF, sz);
    void *head = memory + OFF - HEAD; uint64_t same = g_pkg_same, up = nvn_be_upload_bytes();
    extern void dm_guest_write_prepare(void *, size_t);
    for (int i = 0; i < 4 && !mem_rw_mapped((uint64_t)(uintptr_t)head, HEAD + sz); i++) dm_guest_write_prepare(head, HEAD + sz);   // nvn_be_pool_cover 的那一步（这段已在大池里，直接调它会先判「已盖到」）
    int open = mem_rw_mapped((uint64_t)(uintptr_t)head, HEAD + sz);
    nvn_be_sub_begin(); id<MTLTexture> m1 = tex_mtl((const tex_t *)&tx); f = nvn_be_sub_commit(); REQUIRE(nvn_be_wait(f, 10000000000ull));
    CHECK(armed0 && prot0 == 1 && open, "⑮ 上传后页是只读（权限 %d，期望 1），解除后整段可读写（%d，期望 1）", prot0, open);
    CHECK(m1 == m0 && nvn_be_upload_bytes() == up && g_pkg_same == same + 1, "⑮ 内容没变：重传 %llu 字节（期望 0），按内容判「没变」%llu 次（期望 1）", (unsigned long long)(nvn_be_upload_bytes() - up), (unsigned long long)(g_pkg_same - same));
    CHECK(nvn_dirty_protect_armed(memory + OFF, sz), "⑮ 查过之后页重新设回只读");
    API(nvnTextureFinalize)(&tx);
}

static void test_pkg_reupload_keeps_usage(void) {
    // ⑰ NvPkg 内容变了整张重传（tex_mtl_ 重传那条路）：期望新的一张保留之前升级出的 PixelFormatView，
    //   再按 R32Uint 要视图时 tex_upgrade 不再新建（g_pfv_upgrades 不增）。改前：重传按描述新建、PixelFormatView 丢了，第二次又升级一次
    enum { SIDE = 64, OFF = 20 << 20 };
    NVNtextureBuilder b; API(nvnTextureBuilderSetDefaults)(&b); API(nvnTextureBuilderSetDevice)(&b, &device);
    API(nvnTextureBuilderSetTarget)(&b, NVN_TEXTURE_TARGET_2D); API(nvnTextureBuilderSetSize2D)(&b, SIDE, SIDE);
    API(nvnTextureBuilderSetLevels)(&b, 1); API(nvnTextureBuilderSetFormat)(&b, NVN_FORMAT_RGBA8); API(nvnTextureBuilderSetFlags)(&b, 0);
    size_t sz = API(nvnTextureBuilderGetStorageSize)(&b); REQUIRE(OFF + sz <= (21u << 20));
    memset(memory + OFF, 0x11, sz); API(nvnTextureBuilderSetStorage)(&b, &pool, OFF);
    NVNtexture tk = {0}; REQUIRE(API(nvnTextureInitialize)(&tk, &b));
    API(nvnMemoryPoolFlushMappedRange)(&pool, OFF, (ptrdiff_t)sz);   // CPU 写过的内容 → 预排布贴图（NvPkg，同 ⑥b）
    const tex_t *t = (const tex_t *)&tk;
    nvn_be_sub_begin(); id<MTLTexture> m0 = tex_mtl(t); uint64_t f0 = nvn_be_sub_commit(); REQUIRE(nvn_be_wait(f0, 10000000000ull));
    REQUIRE(m0 != nil && [tex_get(t->serial) isKindOfClass:[NvPkg class]] && !(m0.usage & MTLTextureUsagePixelFormatView));
    NvPkg *pk = tex_get(t->serial);
    for (int i = 0; i < 2000 && pk->ph && !ph_usable(pk->ph, pk->nph); i++) usleep(1000);
    nvn_be_sub_begin(); id<MTLTexture> m1 = tex_upgrade_pfv(t, m0, MTLPixelFormatR32Uint); uint64_t f1 = nvn_be_sub_commit(); REQUIRE(nvn_be_wait(f1, 10000000000ull));
    REQUIRE(m1 != nil && (pk->tex.usage & MTLTextureUsagePixelFormatView));
    id<MTLTexture> before = pk->tex; uint64_t re0 = g_pkg_reuploads, u0 = g_pfv_upgrades;
    for (int i = 0; i < ALIAS_IDLE + 2; i++) { nvn_be_sub_begin(); uint64_t f = nvn_be_sub_commit(); REQUIRE(nvn_be_wait(f, 10000000000ull)); }
    memset(memory + OFF, 0x5a, sz); API(nvnMemoryPoolFlushMappedRange)(&pool, OFF, (ptrdiff_t)sz);   // 游戏改了整张内容
    nvn_be_sub_begin(); id<MTLTexture> m2 = tex_mtl(t); uint64_t f2 = nvn_be_sub_commit(); REQUIRE(nvn_be_wait(f2, 10000000000ull));
    int reup = g_pkg_reuploads > re0 && pk->tex != before;
    int keeps = m2 != nil && (m2.usage & MTLTextureUsagePixelFormatView) != 0 && (pk->tex.usage & MTLTextureUsagePixelFormatView) != 0;
    // 再要 R32Uint 视图：按调用方同样的判法（nvn_mtl.m 解码视图处：没有 PixelFormatView 才升级）
    nvn_be_sub_begin(); id<MTLTexture> m3 = (m2.usage & MTLTextureUsagePixelFormatView) ? m2 : tex_upgrade_pfv(t, m2, MTLPixelFormatR32Uint); uint64_t f3 = nvn_be_sub_commit(); REQUIRE(nvn_be_wait(f3, 10000000000ull));
    CHECK(reup && keeps && m3 != nil && g_pfv_upgrades == u0,
          "⑰ NvPkg 整张重传保留升级过的用途：换了一张=%d（重传 +%llu）、新的一张带 PixelFormatView=%d、再要视图升级次数 +%llu（期望 0）",
          reup, (unsigned long long)(g_pkg_reuploads - re0), keeps, (unsigned long long)(g_pfv_upgrades - u0));
    API(nvnTextureFinalize)(&tk);
}

int main(void) { @autoreleasepool {
    setvbuf(stdout, NULL, _IOLBF, 0);
    struct sigaction sa = {0}; sa.sa_sigaction = fault; sa.sa_flags = SA_SIGINFO;
    sigaction(SIGBUS, &sa, NULL); sigaction(SIGSEGV, &sa, NULL);

    NVNdeviceBuilder db; API(nvnDeviceBuilderSetDefaults)(&db); REQUIRE(API(nvnDeviceInitialize)(&device, &db));
    NVNqueueBuilder qb; API(nvnQueueBuilderSetDefaults)(&qb); API(nvnQueueBuilderSetDevice)(&qb, &device);
    REQUIRE(API(nvnQueueInitialize)(&queue, &qb));
    REQUIRE(!posix_memalign((void **)&memory, 65536, POOL_SIZE)); memset(memory, 0, POOL_SIZE);
    NVNmemoryPoolBuilder pb; API(nvnMemoryPoolBuilderSetDefaults)(&pb); API(nvnMemoryPoolBuilderSetDevice)(&pb, &device);
    API(nvnMemoryPoolBuilderSetStorage)(&pb, memory, POOL_SIZE);
    API(nvnMemoryPoolBuilderSetFlags)(&pb, NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED | NVN_MEMORY_POOL_FLAGS_GPU_CACHED);
    REQUIRE(API(nvnMemoryPoolInitialize)(&pool, &pb));
    REQUIRE(API(nvnCommandBufferInitialize)(&commands, &device));
    static uint8_t control[16384]; API(nvnCommandBufferAddControlMemory)(&commands, control, sizeof control);

    test_tbuf_shader_write();
    test_dual_nvpkg_alias_split();
    test_dual_nvpkg_ft_written();
    test_tbuf_int_as_float_fit();
    test_buf_2d_rows_fit();
    test_dual_nvpkg_ft_flush();
    test_storage_upload_gpw_and_nvpkg_ph();
    test_draw_img_prescan_int_as_float();
    test_x32_stencil_swizzle_and_override();
    test_tbuf_atomic_and_ghost_view_reuse();
    test_overlap_gpu_content();
    test_eager_land();
    test_eager_land_no_stale_cooldown();
    test_eager_array();
    test_eager_array_padding();
    test_eager_row_padding(255, 17 << 20);
    test_eager_row_padding(256, 19 << 20);
    test_alias_usage_remember();
    test_pool_cover_neighbor_texture();
    test_volume_once_per_check();
    test_land_after_reuse();
    test_pkg_reupload_keeps_usage();

    API(nvnCommandBufferFinalize)(&commands); API(nvnQueueFinalize)(&queue);
    API(nvnMemoryPoolFinalize)(&pool); API(nvnDeviceFinalize)(&device); free(memory);
    printf("%s t_nvn_tex_fixes: %u checks, %u failures\n", failures ? "✗" : "✓", checks, failures);
    return failures ? 1 : 0;
}}
