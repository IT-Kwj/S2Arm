// 按程序键导出交给驱动的 SPIR-V（诊断开关 nvk_spv_dump，缺省 0 = 关；只给 backend_vulkan.c 一个编译单元 include）。
// 用途：驱动在建管线时崩（致命行 doing=pipe vs=<键> fs=<键>），要把那几条着色器原样拿出来离线验（spirv-val）、在同机单独编。
// 诊断目录由平台层在开后端时经 nvn_gpu_open_desc.diag_dir 交进来（nvn_gpu_open 调 nvk_spv_dump_set_dir），后端不引用平台层符号：
//   只链后端的宿主夹具不用补任何桩，没给目录 = 开了也不导、报红。
// 开（nvk_spv_dump=1）：第一次调用时读 <诊断目录>/spv_dump_keys.txt，每行一个 16 位十六进制程序键（致命行 vs= / fs= 的写法，
//   # 起注释，最多 NVK_SPV_DUMP_MAX 个）；之后凡是这些键的模块交给 vkCreateShaderModule 前，把 SPIR-V 原样写到
//   <诊断目录>/spv_dump/<键>.<阶段>.<变体>.spv（同名已在就不重写：同一条着色器反复建只留第一份）。
//   键表没有 / 是空的：打一行红（点名要放的路径），之后不再导。只导点名的键：整局全导会写几千个文件、拖慢建模块。
// 关：只读一次开关，此后每次调用一次原子读即返回。
#pragma once
#include "nvn_plat.h"
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define NVK_SPV_DUMP_MAX 16

// 纯逻辑（单测直接调）：解析键表文本。每行去掉首尾空白，空行与 # 起的行跳过；合法行 = 恰好 16 位十六进制（大小写都认）。
//   返回收下的键数（≤ max）；*bad 记不合法的行数（不合法的行不收、也不让整表作废）。
static inline int nvk_spv_dump_parse(const char *text, uint64_t *keys, int max, int *bad) {
    int n = 0, nb = 0;
    const char *p = text;
    while (p && *p) {
        const char *e = strchr(p, '\n'); size_t len = e ? (size_t)(e - p) : strlen(p);
        const char *a = p, *z = p + len;
        while (a < z && (*a == ' ' || *a == '\t' || *a == '\r')) a++;
        while (z > a && (z[-1] == ' ' || z[-1] == '\t' || z[-1] == '\r')) z--;
        if (a < z && *a != '#') {
            uint64_t v = 0; int ok = z - a == 16;
            for (const char *c = a; ok && c < z; c++) {
                int d = *c >= '0' && *c <= '9' ? *c - '0' : *c >= 'a' && *c <= 'f' ? *c - 'a' + 10 : *c >= 'A' && *c <= 'F' ? *c - 'A' + 10 : -1;
                if (d < 0) ok = 0; else v = v << 4 | (uint64_t)d;
            }
            if (!ok) nb++;
            else if (n < max) keys[n++] = v;
        }
        p = e ? e + 1 : NULL;
    }
    if (bad) *bad = nb;
    return n;
}

// 阶段名：同致命行（nvn_backend.h 的 NVN_GPU_SH_* 次序）
static inline const char *nvk_spv_dump_stage(int stage) {
    static const char *const names[6] = {"vs", "fs", "gs", "tcs", "tes", "cs"};
    return stage >= 0 && stage < 6 ? names[stage] : "st";
}

static struct {
    _Atomic int state;   // 0 没读开关；1 关；2 开且键表已读；3 正在读（别的线程等它）
    int n;
    uint64_t keys[NVK_SPV_DUMP_MAX];
    char dir[512];
    char diag[480];   // 平台层给的诊断目录（空 = 没给）。长度让 dir（+"/spv_dump"）与键表路径编译期算得出不截断（gcc -Werror=format-truncation）
    int diag_long;    // 给了但超长、没收
} g_spv_dump;

// 开后端时调（nvn_gpu_open，此时没有别的线程在建模块）：记下诊断目录（NULL / 空 = 没有），开关与键表按新目录重读。
static inline void nvk_spv_dump_set_dir(const char *diag) {
    const size_t len = diag ? strlen(diag) : 0;
    g_spv_dump.diag_long = len >= sizeof g_spv_dump.diag;
    if (g_spv_dump.diag_long) g_spv_dump.diag[0] = 0;
    else memcpy(g_spv_dump.diag, diag ? diag : "", len + 1);
    g_spv_dump.n = 0;
    atomic_store(&g_spv_dump.state, 0);
}
static inline void nvk_spv_dump_init(void) {
    int z = 0;
    if (!atomic_compare_exchange_strong(&g_spv_dump.state, &z, 3)) {
        while (atomic_load(&g_spv_dump.state) == 3) sched_yield();   // 不用 usleep：后端按严格标准编译时没声明
        return;
    }
    int on = 0;
    const int want = nvn_plat_flag("nvk_spv_dump", 0) != 0;
    const char *diag = want && g_spv_dump.diag[0] ? g_spv_dump.diag : NULL;
    char line[1024];   // ≥ 键表路径 600 + 文字：gcc -Werror=format-truncation 按最长路径算
    if (want && !diag)
        nvn_plat_log(NVN_PLAT_LOG_RED, "gpu", g_spv_dump.diag_long ? "【红】nvk_spv_dump 开了但诊断目录路径超长（≥480 字节），SPIR-V 不导"
                                                               : "【红】nvk_spv_dump 开了但本局没有诊断目录，SPIR-V 不导");
    if (diag) {
        char path[600]; snprintf(path, sizeof path, "%s/spv_dump_keys.txt", diag);
        char text[4096] = {0};
        FILE *f = fopen(path, "rb");
        size_t got = f ? fread(text, 1, sizeof text - 1, f) : 0;
        if (f) fclose(f);
        text[got] = 0;
        int bad = 0;
        g_spv_dump.n = nvk_spv_dump_parse(text, g_spv_dump.keys, NVK_SPV_DUMP_MAX, &bad);
        snprintf(g_spv_dump.dir, sizeof g_spv_dump.dir, "%s/spv_dump", diag);
        if (!g_spv_dump.n) {
            snprintf(line, sizeof line, "【红】nvk_spv_dump 开了但键表 %s %s，SPIR-V 不导（每行一个 16 位十六进制程序键）", path, f ? "里没有合法键" : "不在");
            nvn_plat_log(NVN_PLAT_LOG_RED, "gpu", line);
        } else if (mkdir(g_spv_dump.dir, 0770) && errno != EEXIST) {   // 0770 / 文件 0660：外部私有目录属组 ext_data_rw，adb shell 在组里才拉得到、删得掉；0700 把 adb 挡在外面
            snprintf(line, sizeof line, "【红】nvk_spv_dump：建不了 %s（errno %d），SPIR-V 不导", g_spv_dump.dir, errno);
            nvn_plat_log(NVN_PLAT_LOG_RED, "gpu", line);
        } else {
            on = 1;
            // 已有的目录（早先按 0700 建的）放开组权限，adb 才删得掉；只在缺组权限时改，并留住 setgid 位：
            // 上层 direct-diagnostics 带 setgid（属组 ext_data_rw），新建的 spv_dump 继承它，文件才落在 ext_data_rw 组里；
            // 无条件 chmod 0770 会抹掉 setgid，文件落回应用自己的组，adb 拉不到（12-18 trMsp4 真机：文件 0660 属组 10689）
            struct stat ds;
            if (stat(g_spv_dump.dir, &ds) == 0 && (ds.st_mode & 0070) != 0070) chmod(g_spv_dump.dir, (ds.st_mode & 07000) | 0770);
            snprintf(line, sizeof line, "nvk_spv_dump 开：点名 %d 个程序键（不合法的行 %d），导到 %s", g_spv_dump.n, bad, g_spv_dump.dir);
            nvn_plat_log(NVN_PLAT_LOG_INFO, "gpu", line);
        }
    }
    atomic_store(&g_spv_dump.state, on ? 2 : 1);
}

// key：着色器的 8 字节程序键（nvn_gpu_shader_s.src_key，逐字节即致命行里的十六进制）；variant：同一程序交给驱动的哪一份
//   （base = 装载时的模块，其余是建管线时的改写版）。返回 1 = 这次写了文件，0 = 没写（关 / 没点名 / 已有 / 写失败）。
static inline int nvk_spv_dump(const uint8_t key[8], int stage, const char *variant, const void *code, size_t bytes) {
    int s = atomic_load_explicit(&g_spv_dump.state, memory_order_acquire);
    if (s == 1) return 0;
    if (s != 2) { nvk_spv_dump_init(); if (atomic_load(&g_spv_dump.state) != 2) return 0; }
    uint64_t k = 0;
    for (int i = 0; i < 8; i++) k = k << 8 | key[i];
    int hit = 0;
    for (int i = 0; i < g_spv_dump.n && !hit; i++) hit = g_spv_dump.keys[i] == k;
    if (!hit || !code || !bytes) return 0;
    char path[700], line[1024];
    snprintf(path, sizeof path, "%s/%016llx.%s.%s.spv", g_spv_dump.dir, (unsigned long long)k, nvk_spv_dump_stage(stage), variant);
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0660);
    if (fd < 0) {
        if (errno == EEXIST) return 0;
        snprintf(line, sizeof line, "【红】nvk_spv_dump：写不了 %s（errno %d）", path, errno);
        nvn_plat_log(NVN_PLAT_LOG_RED, "gpu", line);
        return 0;
    }
    const char *p = (const char *)code; size_t left = bytes; int ok = 1;
    while (left && ok) { ssize_t w = write(fd, p, left); if (w <= 0) { if (w < 0 && errno == EINTR) continue; ok = 0; } else { p += w; left -= (size_t)w; } }
    close(fd);
    if (!ok) { unlink(path); snprintf(line, sizeof line, "【红】nvk_spv_dump：写 %s 中途失败，已删", path); nvn_plat_log(NVN_PLAT_LOG_RED, "gpu", line); return 0; }
    snprintf(line, sizeof line, "nvk_spv_dump：%s（%zu 字节）", path, bytes);
    nvn_plat_log(NVN_PLAT_LOG_INFO, "gpu", line);
    return 1;
}
