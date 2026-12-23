// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 地址真正所在的函数起点（12-21 iOS 闪退单：崩溃记成 treg_sweep_gone+0x7b0，可 treg_sweep_gone 只到 +0x194，+0x7b0 落在它后面
//   无符号的 static 函数 gpu_land_eager 里，按名字读码差点撤错提交）。dladdr 只给「最近的有名符号」，发布物里 static 函数没有名字，
//   地址越过那个有名函数时它照样挂上去。这里按映像自带的函数起点表找真正所在函数：
//   Mach-O 读 LC_FUNCTION_STARTS（链接器为每个函数记的起点，ULEB128 差值），ELF 读 PT_GNU_EH_FRAME（.eh_frame_hdr 的有序起点表，二分）。
//   崩溃处理（信号里）也能用：查起点只读已映射的映像头与表，不分配、不加锁、不调库函数（memcpy 除外）；写法函数只多一个 snprintf（crash.c 信号里本来就用）。
//   只认公开格式常量，不引 mach-o/loader.h、elf.h（分层规则 R-02 系统头只减不增，同 tdump.c 读 LC_UUID 的写法）。
// 用法：s2a_func_unnamed(&di, a, &start) 回 1 = 地址不在 di.dli_sname 那个函数里（或根本没名字），真正所在函数起点写进 start；
//       回 0 = 照 dladdr 的名字读（起点就是它，或查不到起点表）
#ifndef S2A_FUNCSTART_H
#define S2A_FUNCSTART_H
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static inline uint64_t s2a_fs_u64(const void *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static inline uint32_t s2a_fs_u32(const void *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static inline uint16_t s2a_fs_u16(const void *p) { uint16_t v; memcpy(&v, p, 2); return v; }

// Mach-O 64：头 32 字节（magic 0xfeedfacf，ncmds 在 +16），装载命令 {cmd, cmdsize}；LC_SEGMENT_64 = 0x19（segname +8、vmaddr +24、fileoff +40），
//   LC_FUNCTION_STARTS = 0x26（dataoff +8、datasize +12）。表的第一个值是离 __TEXT 段起点的偏移，之后逐个是相邻起点的差，0 结束
static inline int s2a_fs_macho(const uint8_t *h, uintptr_t a, uintptr_t *start) {
    if (s2a_fs_u32(h) != 0xfeedfacfu) return 0;
    if (s2a_fs_u32(h + 24) & 0x80000000u) return 0;   // MH_DYLIB_IN_CACHE：系统库在共享缓存里，表的偏移按缓存算，不读（系统帧另有 UUID+库内偏移，见 tdump.c）
    uint32_t ncmds = s2a_fs_u32(h + 16);
    const uint8_t *lc = h + 32;
    uint64_t text_vm = 0, le_vm = 0, le_off = 0, le_size = 0; uint32_t fs_off = 0, fs_size = 0; int text = 0, le = 0;
    for (uint32_t i = 0; i < ncmds && i < 512; i++) {
        uint32_t cmd = s2a_fs_u32(lc), sz = s2a_fs_u32(lc + 4);
        if (sz < 8) return 0;
        if (cmd == 0x19) {
            if (!memcmp(lc + 8, "__TEXT\0", 7)) { text_vm = s2a_fs_u64(lc + 24); text = 1; }
            else if (!memcmp(lc + 8, "__LINKEDIT\0", 11)) { le_vm = s2a_fs_u64(lc + 24); le_off = s2a_fs_u64(lc + 40); le_size = s2a_fs_u64(lc + 48); le = 1; }
        } else if (cmd == 0x26) { fs_off = s2a_fs_u32(lc + 8); fs_size = s2a_fs_u32(lc + 12); }
        lc += sz;
    }
    if (!text || !le || !fs_size || fs_off < le_off || (uint64_t)fs_off + fs_size > le_off + le_size) return 0;   // 表必须整段落在已映射的 __LINKEDIT 里
    uintptr_t slide = (uintptr_t)h - (uintptr_t)text_vm;
    const uint8_t *p = (const uint8_t *)(slide + (uintptr_t)le_vm + (fs_off - (uintptr_t)le_off)), *e = p + fs_size;
    uintptr_t cur = (uintptr_t)h, best = 0;
    while (p < e) {
        uint64_t d = 0; int sh = 0; uint8_t b;
        do { b = *p++; if (sh < 64) d |= (uint64_t)(b & 0x7f) << sh; sh += 7; } while ((b & 0x80) && p < e);
        if (!d) break;
        cur += (uintptr_t)d;
        if (cur > a) break;
        best = cur;
    }
    if (!best) return 0;
    *start = best; return 1;
}

// ELF64：e_phoff +0x20、e_phentsize +0x36、e_phnum +0x38；程序头 p_type +0、p_vaddr +0x10。PT_LOAD = 1、PT_GNU_EH_FRAME = 0x6474e550。
//   .eh_frame_hdr：版本 1、eh_frame_ptr 编码、fde_count 编码、表编码；表只认 0x3b（相对本头、有符号 4 字节，各工具链的缺省），
//   表项 {起点, FDE} 按起点升序。基址 = 映像头地址 − 最低 PT_LOAD 的 p_vaddr（PIE / 共享库为 0）
static inline int s2a_fs_elf(const uint8_t *h, uintptr_t a, uintptr_t *start) {
    if (memcmp(h, "\x7f" "ELF", 4) || h[4] != 2) return 0;
    uint64_t phoff = s2a_fs_u64(h + 0x20); uint16_t phent = s2a_fs_u16(h + 0x36), phnum = s2a_fs_u16(h + 0x38);
    uint64_t lo = UINT64_MAX, eh = 0; int have = 0;
    for (uint16_t i = 0; i < phnum; i++) {
        const uint8_t *ph = h + phoff + (uint64_t)i * phent;
        uint32_t t = s2a_fs_u32(ph); uint64_t va = s2a_fs_u64(ph + 0x10);
        if (t == 1 && va < lo) lo = va;
        if (t == 0x6474e550u) { eh = va; have = 1; }
    }
    if (!have || lo == UINT64_MAX) return 0;
    uintptr_t bias = (uintptr_t)h - (uintptr_t)(lo & ~(uint64_t)0xfff);
    const uint8_t *hdr = (const uint8_t *)(bias + (uintptr_t)eh);
    if (hdr[0] != 1 || hdr[3] != 0x3b) return 0;
    const uint8_t *q = hdr + 4;
    int w = (hdr[1] & 0x0f) == 0x04 || (hdr[1] & 0x0f) == 0x0c ? 8 : 4;   // eh_frame_ptr 只跳过
    q += w;
    uint64_t n;
    switch (hdr[2] & 0x0f) { case 0x03: case 0x0b: n = s2a_fs_u32(q); q += 4; break; case 0x04: case 0x0c: n = s2a_fs_u64(q); q += 8; break; default: return 0; }
    if (!n) return 0;
    uint64_t lo_i = 0, hi_i = n;   // 找最后一个起点 ≤ a
    if ((uintptr_t)hdr + (intptr_t)(int32_t)s2a_fs_u32(q) > a) return 0;
    while (hi_i - lo_i > 1) {
        uint64_t mid = (lo_i + hi_i) / 2;
        uintptr_t s = (uintptr_t)hdr + (intptr_t)(int32_t)s2a_fs_u32(q + mid * 8);
        if (s <= a) lo_i = mid; else hi_i = mid;
    }
    *start = (uintptr_t)hdr + (intptr_t)(int32_t)s2a_fs_u32(q + lo_i * 8);
    return 1;
}

static inline int s2a_func_start(const void *fbase, uintptr_t a, uintptr_t *start) {
    if (!fbase) return 0;
    const uint8_t *h = (const uint8_t *)fbase;
    return s2a_fs_macho(h, a, start) || s2a_fs_elf(h, a, start);
}

// 地址越过了 dladdr 给的有名函数（或根本没名字）→ 1，真正所在函数起点写进 start
static inline int s2a_func_unnamed(const Dl_info *di, uintptr_t a, uintptr_t *start) {
    uintptr_t s;
    if (!di || !di->dli_fbase || !s2a_func_start(di->dli_fbase, a, &s)) return 0;
    if (di->dli_sname && s <= (uintptr_t)di->dli_saddr) return 0;
    *start = s; return 1;
}

// 人读写法（各处同一个）：「无符号函数@库+起点+函数内偏移（[tag；]最近有名符号「X」已越界）」。整串不含空格：分诊按空白切 CRASH 行的 pc 字段。
//   起点是离库加载基址的偏移，拿同版本带符号原件 atos -l 0x100000000 0x100<起点> 即得函数名；cpuprof 只要函数键时传 a = start（偏移 0）
static inline int s2a_func_unnamed_text(const Dl_info *di, uintptr_t a, uintptr_t start, const char *tag, char *b, size_t n) {
    const char *lib = di->dli_fname ? di->dli_fname : "?", *s;
    for (s = lib; *s; s++) if (*s == '/') lib = s + 1;
    unsigned long long fo = (unsigned long long)(start - (uintptr_t)di->dli_fbase), io = (unsigned long long)(a - start);
    const char *sep = tag && *tag ? "；" : "";
    if (!tag) tag = "";
    if (di->dli_sname) return snprintf(b, n, "无符号函数@%s+%#llx+%#llx（%s%s最近有名符号「%s」已越界）", lib, fo, io, tag, sep, di->dli_sname);
    return snprintf(b, n, "无符号函数@%s+%#llx+%#llx（%s%s无有名符号）", lib, fo, io, tag, sep);
}

// 其余「名字+偏移」处的统一取名：回要打印的函数名，*from 置成算偏移的起点。越界 / 无名时名字写成「无符号函数@库+起点」（写进 buf），
//   偏移就是函数内偏移；否则照 dladdr（没名字回 NULL，*from 置 dli_saddr）。di 为 NULL（dladdr 失败）回 NULL、*from 置 0
static inline const char *s2a_func_name(const Dl_info *di, uintptr_t a, char *buf, size_t n, uintptr_t *from) {
    uintptr_t s;
    if (di && s2a_func_unnamed(di, a, &s)) {
        const char *lib = di->dli_fname ? di->dli_fname : "?", *p;
        for (p = lib; *p; p++) if (*p == '/') lib = p + 1;
        snprintf(buf, n, "无符号函数@%s+%#llx", lib, (unsigned long long)(s - (uintptr_t)di->dli_fbase));
        if (from) *from = s;
        return buf;
    }
    if (from) *from = di ? (uintptr_t)di->dli_saddr : 0;
    return di ? di->dli_sname : NULL;
}
#endif
