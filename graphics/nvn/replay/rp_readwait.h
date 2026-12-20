// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "nvn_dirty.h"
#include <string.h>

// 纯回放测试不一定链接 dirty。没有平台别名时保持原地址、原写跟踪。
#pragma weak nvn_dirty_rw_nowait
#pragma weak nvn_dirty_rw_lock_depth
#pragma weak nvn_dirty_rw_alias
#pragma weak nvn_dirty_rw_written
static inline void rp_rw_scope(int delta) {
    if (nvn_dirty_rw_nowait) nvn_dirty_rw_nowait(delta);
}
static inline void rp_rw_locked(int delta) {
    if (delta > 0) rp_rw_scope(1);
    if (nvn_dirty_rw_lock_depth) nvn_dirty_rw_lock_depth(delta);
    if (delta < 0) rp_rw_scope(-1);
}
static inline void *rp_rw_ptr(const void *addr, size_t n) {
    return nvn_dirty_rw_alias ? nvn_dirty_rw_alias(addr, n) : (void *)addr;
}
static inline void rp_rw_written(void *addr, void *used, size_t n) {
    if (used != addr && nvn_dirty_rw_written) nvn_dirty_rw_written(addr, n);
}
static inline void rp_rw_copy(void *dst, const void *src, size_t n) {
    void *p = rp_rw_ptr(dst, n);
    memcpy(p, src, n);
    rp_rw_written(dst, p, n);
}
