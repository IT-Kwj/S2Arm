// tests/msl_fadd_test.sh 的 GPU 段：跑 t.spvasm 编出的核，256 组 × 64 线程，每线程往设备字、共享字各加 1.0
//   期望（手算）：buf[0] = 16384.0（全部线程抢一个设备字）；buf[1 + g] = 64.0（每组共享字由 0 号线程写回）
#import <Metal/Metal.h>
#include <stdio.h>
int main(int argc, char **argv) { @autoreleasepool {
    if (argc < 2) { fprintf(stderr, "用法：run <metallib>\n"); return 2; }
    id<MTLDevice> d = MTLCreateSystemDefaultDevice(); NSError *e = nil;
    id<MTLLibrary> lib = [d newLibraryWithURL:[NSURL fileURLWithPath:@(argv[1])] error:&e]; if (!lib) { fprintf(stderr, "库载不进：%s\n", e.description.UTF8String); return 1; }
    id<MTLComputePipelineState> ps = [d newComputePipelineStateWithFunction:[lib newFunctionWithName:@"main0"] error:&e]; if (!ps) { fprintf(stderr, "管线建不出：%s\n", e.description.UTF8String); return 1; }
    enum { G = 256 };
    id<MTLBuffer> b = [d newBufferWithLength:(1 + G) * 4 options:MTLResourceStorageModeShared]; memset(b.contents, 0, (1 + G) * 4);
    id<MTLCommandQueue> q = [d newCommandQueue]; id<MTLCommandBuffer> cb = [q commandBuffer]; id<MTLComputeCommandEncoder> ce = [cb computeCommandEncoder];
    [ce setComputePipelineState:ps]; [ce setBuffer:b offset:0 atIndex:0];
    [ce dispatchThreadgroups:MTLSizeMake(G, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)]; [ce endEncoding]; [cb commit]; [cb waitUntilCompleted];
    if (cb.error) { fprintf(stderr, "GPU 错：%s\n", cb.error.description.UTF8String); return 1; }
    const float *f = b.contents; int bad = 0;
    for (int g = 0; g < G; g++) if (f[1 + g] != 64.0f) bad++;
    printf("设备字 %.1f（期望 16384.0）；共享字不等于 64.0 的组 %d / %d\n", f[0], bad, G);
    return (f[0] == 16384.0f && !bad) ? 0 : 1;
} }
