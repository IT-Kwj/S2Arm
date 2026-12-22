#include "native.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../native/runtime/platform/layout_android.inc"

int main(int argc, char **argv) {
    assert(argc == 6);
    const char *why = NULL;
    s2a_layout_requirements r;
    s2a_layout l;
    char note[256];
    assert(s2a_android_layout_requirements_read(argv[1], 0x0100000000abcdefull, &r, &why) == 0);
    assert(!s2a_android_layout_split(&r, 0, &why, note, sizeof note));
    if (atoi(argv[5])) {
        // 上限不定档，期望手算：固定部分 2 + 2048 + 96 = 2146 MiB，别名区 63 GiB = 64512 MiB，窗口 75 GiB = 76800 MiB，
        //   堆最多 76800 − 64512 − 2146 = 10142 MiB。原先窗口 72 GiB（73728 MiB）只剩 7070 MiB，8 GiB / 9 GiB 的堆起局即报布局失败。
        const uint64_t mb = 1ull << 20;
        s2a_layout_requirements big = r;
        big.heap_size = 8ull << 30;
        assert(!s2a_android_layout_split(&big, 0, &why, note, sizeof note) && big.alias_gb == 63 && big.heap_size == 8ull << 30);
        big.heap_size = 0x240000000ull;   // Switch 2 应用池 9 GiB = 9216 MiB：需求 64512 + 2146 + 9216 = 75874 MiB
        assert(!s2a_android_layout_split(&big, 0, &why, note, sizeof note) && big.heap_size == 9216 * mb);
        assert(s2a_android_layout_need(3, 16ull << 20, &big) == 75874 * mb);
        s2a_layout b;
        // 39 位上限边界：窗口贴着 2^39 放（起点 512 − 75 = 437 GiB），整块布局不越过 2^39
        const uint64_t top = 1ull << 39, W75 = top - 76800 * mb;
        assert(!s2a_android_layout_compute(3, 16ull << 20, &big, W75, 76800 * mb, &b));
        assert(b.win_base == W75 && b.win_size == 75874 * mb && b.win_base + b.win_size <= top);
        assert(b.heap_size == 9216 * mb && b.heap_base + b.heap_size + 96 * mb == W75 + 75874 * mb);
        assert(b.alias_size == 64512 * mb + 0x8000 - 2 * mb && b.stack_size == 2048 * mb);
        // 只保留到退路 72 GiB 时：布局照实失败（-2），不截堆
        assert(s2a_android_layout_compute(3, 16ull << 20, &big, W75, 73728 * mb, &b) == -2);
        // 窗口边界：10142 MiB 放得下，再多 2 MiB 放不下，失败说明带堆 / 固定部分 / 窗口的具体数字
        big.heap_size = 10142 * mb;
        assert(!s2a_android_layout_split(&big, 0, &why, note, sizeof note) && big.heap_size == 10142 * mb);
        assert(s2a_android_layout_need(3, 16ull << 20, &big) == 76800 * mb);
        big.heap_size = 10144 * mb;
        assert(s2a_android_layout_split(&big, 0, &why, note, sizeof note) == -1 && big.heap_size == 10144 * mb);   // 超预算不悄悄截堆
        assert(strstr(why, "上限不定") && strstr(note, "普通堆 10144 MiB") && strstr(note, "固定部分 2146 MiB") && strstr(note, "= 76802 MiB") && strstr(note, "窗口 76800 MiB"));
        assert(s2a_android_layout_compute(3, 16ull << 20, &r, 0x6000000000ull, 64ull << 30, &l) == -2);
    }
    assert(!s2a_android_layout_compute(3, 16ull << 20, &r, 0x6000000000ull, 72ull << 30, &l));
    const uint64_t gb = 1ull << 30;
    // 36 位老款（NPDM 地址空间类型 1）：期望按 Horizon 36 位布局手算，窗口 72 GiB 起在 2^36，只许用这一块（64 GiB）里的；与需求表无关
    {
        const uint64_t W = 1ull << 36; s2a_layout a;
        assert(s2a_android_layout_need(1, 0, &r) == 32 * gb && s2a_android_layout_need(0, 0, &r) == 0);
        assert(!s2a_android_layout_compute(1, 0, &r, W, 72 * gb, &a));
        assert(a.as_type == 1 && a.win_base == W && a.win_size == 32 * gb && a.aslr_base == W && a.aslr_size == 32 * gb);
        assert(a.tlsio_base == W && a.tlsio_size == (2ull << 20) && a.stack_base == W + (2ull << 20) && a.stack_base + a.stack_size == W + 0x78000000);
        assert(a.heap_base == W + 2 * gb && a.heap_size == 6 * gb && a.alias_base == W + 8 * gb && a.alias_size == 6 * gb);
        assert(!s2a_android_layout_compute(1, 0, &r, W + 40 * gb, 72 * gb, &a) && a.aslr_base + a.aslr_size <= 2 * W);   // 起点靠块尾：不越过块末
        assert(s2a_android_layout_compute(0, 0, &r, W, 72 * gb, &a) == -1 && s2a_android_layout_compute(2, 0, &r, W, 72 * gb, &a) == -1);   // 32 位款仍不支持
    }
    uint64_t start = (l.alias_base + 0x3fe00000ull + (gb | 0xfff)) & ~(gb - 1);
    int fits = start + 62 * gb <= l.alias_base + l.alias_size - 0x1000;
    printf("pack layout: alias=%uGiB heap=%lluMiB SDK62fit=%d\n", r.alias_gb, (unsigned long long)(l.heap_size >> 20), fits);
    assert(r.alias_gb == (unsigned)atoi(argv[2]));
    assert((l.heap_size >> 20) == strtoull(argv[3], NULL, 10));
    assert(fits == atoi(argv[4]));
    return 0;
}
