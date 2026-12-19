// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <mach/mach.h>
#else
#include <sys/uio.h>
extern void s2a_guest_read_prep(uint64_t addr, uint64_t len) __attribute__((weak));
#endif

// CPU 不可访问的客体页由内核返回错误，回放线程不直接解引用。
// 契约：读全了返回 1；没读全返回 0，且 dst 整段清零（调用方读不到时拿到的是 0，不是半截旧数据）。
// 只在失败时清零：读全时 dst 每个字节都被覆盖，先清零是白写一遍（安卓提交线程剖面里 memset 占 11%）。
static inline int rp_cpu_peek(const void *src, void *dst, size_t bytes) {
#if defined(__APPLE__)
    vm_size_t got = 0;
    const int ok = vm_read_overwrite(mach_task_self(), (vm_address_t)(uintptr_t)src, (vm_size_t)bytes,
                                     (vm_address_t)(uintptr_t)dst, &got) == KERN_SUCCESS && got == bytes;
#else
    // process_vm_readv 遇 PROT_NONE 直接返回 EFAULT。持锁路径已经传入别名。
    if (s2a_guest_read_prep) s2a_guest_read_prep((uintptr_t)src, bytes);
    struct iovec local = {dst, bytes}, remote = {(void *)src, bytes};
    const int ok = process_vm_readv(getpid(), &local, 1, &remote, 1, 0) == (ssize_t)bytes;
#endif
    if (!ok) memset(dst, 0, bytes);
    return ok;
}
