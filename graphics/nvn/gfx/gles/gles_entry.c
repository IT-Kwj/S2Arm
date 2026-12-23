// GLES 直通层装载入口（gles_entry.h）。每个名字第一次解析记一行「[gles] lookup <名> → <去处>」，逐款普查缺口用（同苹果 [gl] lookup 行的口径）。
#include "gles_entry.h"
#include "../gl/gl_names.h"
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static struct s2a_gles_host g_host;
static int g_ready;   // 0 没配、-1 配置中、1 可用（__atomic_* 读写）

// 后续块的入口（弱引用：没链就当没有）。EGL 层接管窗口 / 表面 / 上下文（第 2 块），差异层补 GLES 没有的桌面 GL 函数（第 4 块）
// 弱引用 s2a_gles_egl_entry（单测不链 EGL 层，测「没链」分支；ELF 弱未定义为 0，macOS 要放行）
extern void *s2a_gles_egl_entry(const char *name) __attribute__((weak));
extern void *s2a_gles_diff_entry(const char *name) __attribute__((weak));
extern void *s2a_gles_egl_gl_hook(const char *core) __attribute__((weak));

int s2a_gles_configure(const struct s2a_gles_host *host) {
    if (!host || host->size < sizeof *host || !host->sym || !host->proc || !host->wrap || !host->log || !host->buf_alloc || !host->buf_free) return EINVAL;
    int expected = 0;
    if (!__atomic_compare_exchange_n(&g_ready, &expected, -1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return EALREADY;
    g_host = *host;
    __atomic_store_n(&g_ready, 1, __ATOMIC_RELEASE);
    return 0;
}

const struct s2a_gles_host *s2a_gles_host_current(void) { return __atomic_load_n(&g_ready, __ATOMIC_ACQUIRE) == 1 ? &g_host : NULL; }

void gl_names_log(const char *fmt, ...) {
    char line[512] = "[gles] ";
    va_list ap; va_start(ap, fmt); vsnprintf(line + 7, sizeof line - 7, fmt, ap); va_end(ap);
    if (__atomic_load_n(&g_ready, __ATOMIC_ACQUIRE) == 1) g_host.log(line); else fprintf(stderr, "%s\n", line);
}

// 每个名字只记第一次（装载器每个导入问一次，eglGetProcAddress 游戏可能反复问）
static void note(const char *name, const char *where) {
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER; static char *seen[4096]; static int n;
    pthread_mutex_lock(&mu);
    int known = 0; for (int i = 0; i < n && !known; i++) known = !strcmp(seen[i], name);
    if (!known && n < 4096) seen[n++] = strdup(name);
    pthread_mutex_unlock(&mu);
    if (!known) gl_names_log("lookup %s → %s", name, where);
}

void *s2a_gles_entry(const char *name) {
    if (!name || __atomic_load_n(&g_ready, __ATOMIC_ACQUIRE) != 1) return NULL;
    void *fn = NULL;
    if (!strncmp(name, "egl", 3)) {
        fn = s2a_gles_egl_entry ? s2a_gles_egl_entry(name) : NULL;
        note(name, fn ? "EGL 层" : "没有（回空）");
        return fn;
    }
    if (strncmp(name, "gl", 2)) return NULL;
    {   // EGL 层要看见的几个（跟踪 0 号帧缓冲范围）：后缀别名也算，按核心名问。排在差异层前面：差异层以后接管这几个名字里的任何一个，
        //   EGL 层的钩子要改成转调差异层的实现，不能再直接转宿主（gles_egl.c s2a_gles_egl_gl_hook）
        char hc[128]; const char *hn = gl_core_alias(name, hc, sizeof hc) ? hc : name;
        if (s2a_gles_egl_gl_hook && (fn = s2a_gles_egl_gl_hook(hn))) { note(name, "EGL 层"); return g_host.wrap(hn, fn); }
    }
    if (s2a_gles_diff_entry && (fn = s2a_gles_diff_entry(name))) { note(name, "差异层"); return fn; }   // 差异层自己的实现已按需切栈
    const char *use = name; char core[128];
    if ((fn = g_host.sym(name))) note(name, "系统核心");
    else if (gl_core_alias(name, core, sizeof core) && (fn = g_host.sym(core))) { use = core; note(name, "按核心名"); }
    // 扩展函数（厂商后缀、没被核心吸收的 EXT / OES）：系统 eglGetProcAddress 给就给。GLES 3.2 之外的桌面核心名系统不给，回空后归差异层 / 找遍后的空实现
    else if ((fn = g_host.proc(name))) note(name, "系统扩展");
    if (!fn) { note(name, "没有（回空）"); return NULL; }
    // 每个 gl* 都进驱动（不像苹果前端只有重活进 Metal）：一律切宿主大栈，游戏线程的小栈压不穿驱动（同 NVN 直连非录制调用的规矩）
    return g_host.wrap(use, fn);
}

void *s2a_gles_stub(const char *name) {
    if (!name || strncmp(name, "gl", 2)) return NULL;
    return gl_stub(name);
}
