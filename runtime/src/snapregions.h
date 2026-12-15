// 即时存档映射对账（D-CC27：恢复局里游戏抛 C++ 异常，SDK 展开器读客体栈区一处地址 SIGBUS，所在 128 MB 块恢复后从没打开过；
//   两边映射表项数一致，快照里又没留窗口的映射，定不了存档那一刻那里是什么）。
//   存档冻结时扫一遍地址窗口，把有访问权限的块（起止、当前 / 最大权限，相邻同权限合并）记进快照的 regions.bin；
//   恢复收尾时逐块对账：快照时可读、现在不可读的部分列出来（数量、大小、前几段）；恢复局崩在缺页上时，崩溃现场按表说出「快照时这里是什么」。
//   只记、只报，不改权限：GPU 写跟踪会故意把页设成不可访问（graphics/track/track.c），盲目按表补开会把跟踪打穿。
//   宿主（runtime/src/snapshot.c、crash.c）与单测（runtime/tests/t_snap_regions.c）同一份
#ifndef S2A_SNAPREGIONS_H
#define S2A_SNAPREGIONS_H
#include <stdint.h>
#include <stdlib.h>
#include <mach/mach.h>

typedef struct { uint64_t lo, hi; uint32_t prot, max; } snap_region;

// [base, base + size) 里当前有任何访问权限的块（读 / 写 / 执行任一），相邻且权限相同的并成一块。
//   回块数，*out 由调用方 free；扫描失败（分配不出）回 -1
static inline int snap_regions_scan(uint64_t base, uint64_t size, snap_region **out) {
    int n = 0, cap = 64; snap_region *v = malloc(sizeof *v * (size_t)cap); *out = NULL; if (!v) return -1;
    for (vm_address_t a = (vm_address_t)base; a < base + size; ) {
        vm_address_t r = a; vm_size_t sz = 0; natural_t depth = 0; vm_region_submap_info_data_64_t info; mach_msg_type_number_t cnt = VM_REGION_SUBMAP_INFO_COUNT_64;
        if (vm_region_recurse_64(mach_task_self(), &r, &sz, &depth, (vm_region_recurse_info_t)&info, &cnt) != KERN_SUCCESS || r >= base + size) break;
        uint64_t lo = r < base ? base : r, hi = r + sz > base + size ? base + size : r + sz; a = r + sz;
        uint32_t p = (uint32_t)info.protection & VM_PROT_ALL, m = (uint32_t)info.max_protection & VM_PROT_ALL;
        if (!p) continue;
        if (n && v[n - 1].hi == lo && v[n - 1].prot == p && v[n - 1].max == m) { v[n - 1].hi = hi; continue; }
        if (n == cap) { snap_region *w = realloc(v, sizeof *v * (size_t)(cap *= 2)); if (!w) { free(v); return -1; } v = w; }
        v[n++] = (snap_region){lo, hi, p, m};
    }
    *out = v; return n;
}

// 对账：表 a（快照时）里可读的块，在当前进程里不可读（没映射或权限没有读）的部分，按地址顺序写进 miss（最多 max 段，相邻的并成一段；
//   prot 填快照时的权限、max 填现在的当前权限，没映射 = 0）。回不可读的总段数（可多于 max），*bytes 回总字节数
static inline int snap_regions_diff(const snap_region *a, int na, snap_region *miss, int max, uint64_t *bytes) {
    int n = 0; *bytes = 0;
    for (int i = 0; i < na; i++) {
        if (!(a[i].prot & VM_PROT_READ)) continue;
        for (uint64_t x = a[i].lo; x < a[i].hi; ) {
            vm_address_t r = (vm_address_t)x; vm_size_t sz = 0; natural_t depth = 0; vm_region_submap_info_data_64_t info; mach_msg_type_number_t cnt = VM_REGION_SUBMAP_INFO_COUNT_64;
            uint64_t lo = x, hi; uint32_t now = 0;
            if (vm_region_recurse_64(mach_task_self(), &r, &sz, &depth, (vm_region_recurse_info_t)&info, &cnt) != KERN_SUCCESS) hi = a[i].hi;   // 之后都没映射
            else if (r > x) hi = r < a[i].hi ? r : a[i].hi;                                                                                       // x 处是空洞，到下一块为止
            else { hi = r + sz < a[i].hi ? r + sz : a[i].hi; now = (uint32_t)info.protection & VM_PROT_ALL; }
            x = hi;
            if (now & VM_PROT_READ) continue;
            *bytes += hi - lo;
            if (n && n <= max && miss[n - 1].hi == lo && miss[n - 1].prot == a[i].prot && miss[n - 1].max == now) { miss[n - 1].hi = hi; continue; }
            if (n < max) miss[n] = (snap_region){lo, hi, a[i].prot, now};
            n++;
        }
    }
    return n;
}

// 地址在表里的哪一块（表按地址升序）；不在任何块里回 NULL。崩溃现场也调：不分配、不加锁
static inline const snap_region *snap_regions_find(const snap_region *a, int na, uint64_t addr) {
    int lo = 0, hi = na;
    while (lo < hi) { int mid = (lo + hi) / 2; if (a[mid].hi <= addr) lo = mid + 1; else hi = mid; }
    return lo < na && a[lo].lo <= addr && addr < a[lo].hi ? &a[lo] : NULL;
}

// 权限三个字母（r / w / x，没有的写 -）
static inline void snap_prot_str(uint32_t p, char s[4]) { s[0] = p & VM_PROT_READ ? 'r' : '-'; s[1] = p & VM_PROT_WRITE ? 'w' : '-'; s[2] = p & VM_PROT_EXECUTE ? 'x' : '-'; s[3] = 0; }
#endif
