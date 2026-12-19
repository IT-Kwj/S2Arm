// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// Diagnostic Metal allocation-object identities, not physical-page accounting.
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#if (defined(NVN_MEM_ACCOUNT_SKIP_BACKING) || defined(NVN_MEM_ACCOUNT_REPLACE_OWNER) || defined(NVN_MEM_ACCOUNT_BY_SIZE) || defined(NVN_MEM_ACCOUNT_TABLE_SUM)) && !defined(S2A_MEM_ACCOUNT_TEST)
#error Test-only negative control must not enter a production build
#endif
static NSHashTable *nvn_mem_account_snapshot(void) {
    return [[NSHashTable alloc] initWithOptions:NSPointerFunctionsStrongMemory | NSPointerFunctionsObjectPointerPersonality capacity:0];
}
enum { NVN_MEM_BUFFER, NVN_MEM_TEXTURE, NVN_MEM_HEAP, NVN_MEM_OTHER };
static id nvn_mem_account_root(id resource, unsigned *kind) {
    id node = resource;
    if ([node conformsToProtocol:@protocol(MTLTexture)]) {
        for (unsigned n = 0; ; n++) {
            id parent = [(id<MTLTexture>)node parentTexture];
            if (!parent) break;
            if (parent == node || n == 63) return nil;
            node = parent;
        }
#ifndef NVN_MEM_ACCOUNT_SKIP_BACKING
        id buffer = [(id<MTLTexture>)node buffer];
        if (buffer) node = buffer;
#endif
    }
    if ([node conformsToProtocol:@protocol(MTLTexture)] || [node conformsToProtocol:@protocol(MTLBuffer)]) {
        id heap = [(id<MTLResource>)node heap];
        if (heap) node = heap;
    }
    if ([node conformsToProtocol:@protocol(MTLHeap)]) *kind = NVN_MEM_HEAP;
    else if ([node conformsToProtocol:@protocol(MTLBuffer)]) *kind = NVN_MEM_BUFFER;
    else if ([node conformsToProtocol:@protocol(MTLTexture)]) *kind = NVN_MEM_TEXTURE;
    else if ([node conformsToProtocol:@protocol(MTLAllocation)]) *kind = NVN_MEM_OTHER;
    else return nil;
    return node;
}
@interface NvnMemAccount : NSObject
@property(nonatomic,strong) NSHashTable *roots;
@property(nonatomic,strong) NSMapTable *owners;
@property(nonatomic,strong) NSMapTable *allocationBytes;
@property(nonatomic) uint64_t bytes, bufferBytes, textureBytes, heapBytes, otherBytes;
@property(nonatomic) NSUInteger buffers, textures, heaps, others, duplicateReferences, ignored;
@property(nonatomic) BOOL overflow;
- (void)addResource:(id)resource;
- (void)addResource:(id)resource ownerMask:(uint64_t)mask;
@end
@implementation NvnMemAccount
- (instancetype)init { if ((self = [super init])) { _roots = nvn_mem_account_snapshot(); _owners = [[NSMapTable alloc] initWithKeyOptions:NSPointerFunctionsStrongMemory | NSPointerFunctionsObjectPointerPersonality valueOptions:NSPointerFunctionsStrongMemory capacity:0]; _allocationBytes = [[NSMapTable alloc] initWithKeyOptions:NSPointerFunctionsStrongMemory | NSPointerFunctionsObjectPointerPersonality valueOptions:NSPointerFunctionsStrongMemory capacity:0]; } return self; }
- (void)addResource:(id)resource { [self addResource:resource ownerMask:0]; }
- (void)addResource:(id)resource ownerMask:(uint64_t)mask {
    unsigned kind = 0; id root = nvn_mem_account_root(resource, &kind);
    if (!root) { if (resource) _ignored++; return; }
    uint64_t previous = [[_owners objectForKey:root] unsignedLongLongValue];
#ifdef NVN_MEM_ACCOUNT_REPLACE_OWNER
    previous = 0; // test-only wrong implementation: destroys previously observed owners
#endif
    [_owners setObject:@(previous | mask) forKey:root];
#ifndef NVN_MEM_ACCOUNT_TABLE_SUM
    if ([_roots containsObject:root]) { _duplicateReferences++; return; }
#endif
    uint64_t bytes = kind == NVN_MEM_HEAP ? [(id<MTLHeap>)root size] : [(id<MTLAllocation>)root allocatedSize];
#ifdef NVN_MEM_ACCOUNT_BY_SIZE
    // Wrong implementation for the independent-allocation negative control.
    for (id previousRoot in _roots) {
        uint64_t previousBytes = [[_allocationBytes objectForKey:previousRoot] unsignedLongLongValue];
        if (previousBytes == bytes) { _duplicateReferences++; return; }
    }
#endif
    [_roots addObject:root];
    // Bound totals so the signed residual is representable; never wrap into a plausible budget.
    if (bytes > INT64_MAX || _bytes > (uint64_t)INT64_MAX - bytes) { _overflow = YES; return; }
    if (![_allocationBytes objectForKey:root]) [_allocationBytes setObject:@(bytes) forKey:root];
    _bytes += bytes;
    if (kind == NVN_MEM_HEAP) { _heapBytes += bytes; _heaps++; }
    else if (kind == NVN_MEM_BUFFER) { _bufferBytes += bytes; _buffers++; }
    else if (kind == NVN_MEM_TEXTURE) { _textureBytes += bytes; _textures++; }
    else { _otherBytes += bytes; _others++; }
}
@end

// Signed GPU-minus-known residual. Negative means overlapping/unmatched semantics, not a free/eviction budget.
static BOOL nvn_mem_account_delta(uint64_t gpu, uint64_t known, int64_t *out) {
    if (gpu > INT64_MAX || known > INT64_MAX) return NO;
    *out = (int64_t)gpu - (int64_t)known;
    return YES;
}

// Metal 按类拆 + 前 10 大对象（12-18：一局 iPhone 局 Metal 已分配 6.2 GB，是进程实占里最大的一块，只有总数定不了是贴图、缓冲还是堆，
//   也分不清是游戏要的还是我们自己的中转 / 镜像）。类按存储的根（视图 / 缓冲上的贴图 / 堆里的对象已归到根，nvn_mem_account_root）：
//   贴图、缓冲、放置堆（回收贴图堆等）、稀疏堆（游戏稀疏贴图的块存储：共享块堆 + 每张稀疏贴图自己的堆），其余归其他。
enum { NVN_MEMCLS_TEX, NVN_MEMCLS_BUF, NVN_MEMCLS_PLHEAP, NVN_MEMCLS_SPHEAP, NVN_MEMCLS_OTHER, NVN_MEMCLS_N };
static const char *const nvn_memcls_name[NVN_MEMCLS_N] = {"贴图", "缓冲", "放置堆", "稀疏堆", "其他"};
static unsigned nvn_mem_cls(unsigned kind, int sparse_heap) {
    if (kind == NVN_MEM_HEAP) return sparse_heap ? NVN_MEMCLS_SPHEAP : NVN_MEMCLS_PLHEAP;
    return kind == NVN_MEM_TEXTURE ? NVN_MEMCLS_TEX : kind == NVN_MEM_BUFFER ? NVN_MEMCLS_BUF : NVN_MEMCLS_OTHER;
}
// 属主位与 nvn_mem_detail 的 MU_* 同序：live 1 ghost 2 alias 4 pools 8 views 16 residency 32 deferred 64 upload 128 arenas 256 banks 512 command-allocators 1024 heaps 2048
enum { NVN_MO_LIVE = 1, NVN_MO_GHOST = 2, NVN_MO_ALIAS = 4, NVN_MO_POOLS = 8, NVN_MO_STAGING = 128 | 256 | 512 | 1024 };
// 用途标签，先中先得：稀疏堆 → 渲染目标 → 零拷贝池（存储就是游戏内存，不另占）→ 我们的中转 → 游戏在用 → 游戏已放、我们还留着 → 回收堆 → 无主
static const char *nvn_mem_tag(unsigned cls, int render_target, uint64_t owners) {
    if (cls == NVN_MEMCLS_SPHEAP) return "游戏稀疏贴图的块存储";
    if (render_target) return "渲染目标";
    if (owners & NVN_MO_POOLS) return "游戏内存本身（零拷贝池，不另占）";
    if (owners & NVN_MO_STAGING) return "我们的中转（上传 / 每帧缓冲 / 命令）";
    if (owners & (NVN_MO_LIVE | NVN_MO_ALIAS)) return cls == NVN_MEMCLS_TEX ? "游戏贴图" : "游戏对象";
    if (owners & NVN_MO_GHOST) return "游戏已放、我们还留着（ghost）";
    if (cls == NVN_MEMCLS_PLHEAP) return "回收贴图堆（等待复用）";
    return "无主（只在驻留集 / 待放 / 视图表）";
}
// 前 N 大：按字节从大到小插入，等大的先来的在前；表里对象由调用方的快照持有
typedef struct { uint64_t bytes; __unsafe_unretained id obj; } nvn_mem_top_ent;
static void nvn_mem_top_put(nvn_mem_top_ent *t, int n, uint64_t bytes, id obj) {
    for (int i = 0; i < n; i++) if (!t[i].obj || bytes > t[i].bytes) {
        for (int j = n - 1; j > i; j--) t[j] = t[j - 1];
        t[i].bytes = bytes; t[i].obj = obj; return;
    }
}
