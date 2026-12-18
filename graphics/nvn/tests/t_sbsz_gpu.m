// 指针式存储缓冲（SBUFQ：NVN2 推送槽 {地址, 大小}；SBUFU 同理）的长度表在真 Metal GPU 上的效果（12-18 D-6NRB：玩家手机上 GPU 地址缺页安全停）。
//   着色器照翻译器对这类绑定的产物手写（玩家现场在飞的 f98999… / 399297… / bbf8bd… 同形）：每次访问下标都过 min(下标, max(长度表 / 4, 1) - 1)，长度表一项
//   由宿主填。长度表的值用生产函数 nvn_sbsz_ptr（graphics/nvn/gfx/nvn/nvn_refl.h）算：池 64 KB、绑定从偏移 4096 起（到池末 61440 字节）、游戏推送大小 256 字节。
//   期望（手写，不跑被测实现算）：
//   ① 长度表项 = 256（推送大小小于到池末，取推送大小）
//   ② 在界读：下标 0 / 10 / 63 读到池里第 1024 + 下标 个字（初值 0x1000 + 字号）；越界读：下标 64 / 1000 / 0x10000000（越出 1 GB）都夹到 63，读到 0x1000 + 1087
//   ③ 越界写：下标 0x10000000 的写夹到绑定第 63 字（池第 1087 字 = 0xC0DE0005），池里其余 16383 个字一个不变（推送范围外、池内的也不被写）
//   ④ 命令缓冲 0 错误
//   负对照（手动：t_sbsz_gpu --old，长度表填修复前的 UINT32_MAX & ~15 = 不夹）：下标 0x10000000 直接访问 1 GB 外 → 期望命令缓冲出错（缺页）或池外被写 /
//   读回值不是夹后的值；任何一条都算「旧长度表越界」。门禁只跑正式版（不故意让共用机 GPU 缺页）
#import <Metal/Metal.h>
#include <stdio.h>
#include <string.h>
#include "../gfx/nvn/nvn_refl.h"
#include "s2a_t_result.h"

static const char *k_msl =
    "#include <metal_stdlib>\n"
    "using namespace metal;\n"
    "struct _23 { uint _m0[1]; };\n"
    "kernel void k(device _23& cp_s0 [[buffer(0)]], constant uint* spvBufferSizeConstants [[buffer(1)]], device uint* out [[buffer(2)]],\n"
    "              constant uint* ridx [[buffer(3)]], constant uint* widx [[buffer(4)]], constant uint& wr [[buffer(5)]], uint tid [[thread_position_in_grid]]) {\n"
    "    uint lim = max(spvBufferSizeConstants[0] / 4u, 1u) - 1u;\n"
    "    if (!wr) out[tid] = cp_s0._m0[min(ridx[tid], lim)];\n"
    "    else if (widx[tid] != 0xffffffffu) cp_s0._m0[min(widx[tid], lim)] = 0xC0DE0000u | tid;\n"
    "}\n";

int main(int argc, char **argv) {
    @autoreleasepool {
        int old = argc > 1 && !strcmp(argv[1], "--old");
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
        if (!dev) { printf("t_sbsz_gpu: 没有 Metal 设备\n"); return 1; }
        NSError *e = nil;
        id<MTLLibrary> lib = [dev newLibraryWithSource:@(k_msl) options:nil error:&e];
        id<MTLComputePipelineState> ps = lib ? [dev newComputePipelineStateWithFunction:[lib newFunctionWithName:@"k"] error:&e] : nil;
        if (!ps) { printf("t_sbsz_gpu: 核建不出：%s\n", e.localizedDescription.UTF8String); return 1; }
        enum { POOL = 65536, OFF = 4096, PUSHED = 256, NW = POOL / 4, BASE = OFF / 4, T = 6 };
        id<MTLBuffer> pool = [dev newBufferWithLength:POOL options:MTLResourceStorageModeShared];
        uint32_t *pw = pool.contents; for (uint32_t i = 0; i < NW; i++) pw[i] = 0x1000 + i;
        uint32_t len = old ? (UINT32_MAX & ~15u) : nvn_sbsz_ptr(1, POOL - OFF, PUSHED, 0);
        static const uint32_t ridx[T] = {0, 10, 63, 64, 1000, 0x10000000u}, widx[T] = {~0u, ~0u, ~0u, ~0u, ~0u, 0x10000000u};
        id<MTLBuffer> lb = [dev newBufferWithBytes:&len length:16 options:MTLResourceStorageModeShared];
        id<MTLBuffer> out = [dev newBufferWithLength:T * 4 options:MTLResourceStorageModeShared];
        id<MTLBuffer> rb = [dev newBufferWithBytes:ridx length:sizeof ridx options:MTLResourceStorageModeShared];
        id<MTLBuffer> wb = [dev newBufferWithBytes:widx length:sizeof widx options:MTLResourceStorageModeShared];
        memset(out.contents, 0xee, T * 4);
        id<MTLCommandQueue> q = [dev newCommandQueue]; id<MTLCommandBuffer> cb = [q commandBuffer];
        for (uint32_t wr = 0; wr < 2; wr++) {   // 先读一遍、再写一遍（两个编码器，同一缓冲按默认跟踪排先后：读不和写抢第 63 字）
            id<MTLComputeCommandEncoder> ce = [cb computeCommandEncoder];
            [ce setComputePipelineState:ps]; [ce setBuffer:pool offset:OFF atIndex:0]; [ce setBuffer:lb offset:0 atIndex:1];
            [ce setBuffer:out offset:0 atIndex:2]; [ce setBuffer:rb offset:0 atIndex:3]; [ce setBuffer:wb offset:0 atIndex:4]; [ce setBytes:&wr length:4 atIndex:5];
            [ce dispatchThreads:MTLSizeMake(T, 1, 1) threadsPerThreadgroup:MTLSizeMake(T, 1, 1)]; [ce endEncoding];
        }
        [cb commit]; [cb waitUntilCompleted];
        const uint32_t *o = out.contents; int bad = 0, n = 0;
        #define CK(c, ...) do { n++; int ok_ = !!(c); bad += !ok_; printf("%s ", ok_ ? "通" : "不通"); printf(__VA_ARGS__); putchar('\n'); } while (0)
        uint32_t changed = 0, first = ~0u; for (uint32_t i = 0; i < NW; i++) if (i != BASE + 63 && pw[i] != 0x1000 + i) { changed++; if (first == ~0u) first = i; }
        if (old) {
            int fault = cb.error != nil, wrong = o[5] != 0x1000 + BASE + 63;
            printf("负对照（旧长度表 0x%x）：命令缓冲错误 %s；越界读回 0x%x；池第 1087 字 0x%x；池其余被改 %u 字\n", len,
                   cb.error ? cb.error.localizedDescription.UTF8String : "无", o[5], pw[BASE + 63], changed);
            CK(fault || wrong || pw[BASE + 63] != 0xC0DE0005u, "负对照：旧长度表越界（缺页 / 读回非夹后值 / 越界写没落在夹点）");
            return S2A_T_RESULT("t_sbsz_gpu", bad);
        }
        CK(len == PUSHED, "① 长度表项 %u（期望 256）", len);
        CK(o[0] == 0x1000 + BASE && o[1] == 0x1000 + BASE + 10 && o[2] == 0x1000 + BASE + 63, "② 在界读 0x%x 0x%x 0x%x（期望 0x1400 0x140a 0x143f）", o[0], o[1], o[2]);
        CK(o[3] == 0x1000 + BASE + 63 && o[4] == 0x1000 + BASE + 63 && o[5] == 0x1000 + BASE + 63, "② 越界读 0x%x 0x%x 0x%x（期望都夹到 0x143f）", o[3], o[4], o[5]);
        CK(pw[BASE + 63] == 0xC0DE0005u && changed == 0, "③ 越界写落在绑定第 63 字 0x%x（期望 0xc0de0005），池其余被改 %u 字（期望 0，首个 %d）", pw[BASE + 63], changed, (int)first);
        CK(cb.error == nil && cb.status == MTLCommandBufferStatusCompleted, "④ 命令缓冲错误：%s（期望无）", cb.error ? cb.error.localizedDescription.UTF8String : "无");
        (void)n;
        return S2A_T_RESULT("t_sbsz_gpu", bad);
    }
}
