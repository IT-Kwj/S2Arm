// OpenGL 客体判定单测（runtime/src/guest_gl.c）：合成平坦模块映像（MOD0 + 动态段 + 符号表 + 字串表），
//   经 s2a_loader_source.read_at/size 喂进去；不读真实游戏文件、不需要 GPU/框架。
#include "loader.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#define GG_SCAN_CHUNK (256u << 10)
#define FILE_MAX 16
struct fake_file { const char *name; unsigned char *data; size_t size; };
static struct fake_file files[FILE_MAX];
static int nfiles;

static int fake_read_at(void *ctx, const char *name, uint64_t off, void *out, size_t len) {
    (void)ctx;
    for (int i = 0; i < nfiles; i++) if (!strcmp(files[i].name, name)) {
        if (off > files[i].size || len > files[i].size - (size_t)off) return 1;
        memcpy(out, files[i].data + off, len);
        return 0;
    }
    return 1;
}
static int fake_size(void *ctx, const char *name, uint64_t *out) {
    (void)ctx;
    for (int i = 0; i < nfiles; i++) if (!strcmp(files[i].name, name)) { *out = files[i].size; return 0; }
    return 1;
}
static void add_raw(const char *name, unsigned char *data, size_t size) {
    assert(nfiles < FILE_MAX);
    char *copy = strdup(name);
    assert(copy);
    files[nfiles++] = (struct fake_file){copy, data, size};
}
static void reset(void) {
    for (int i = 0; i < nfiles; i++) { free((void *)files[i].name); free(files[i].data); }
    nfiles = 0;
}

struct imgmod {
    unsigned char *d;
    size_t sz, strsz;
    size_t strtab;
    unsigned nsym;
};
// 合成 <<name>>.patched.bin：mod0=0x100，dyn=0x200，sym=0x400，str 紧随 sym，映像正文（GLSL/名字串）在 0x2000 起。
static void add_module(const char *name, const char *const *imports, int ni,
                       const char *const *exports, int ne, const void *extra, size_t extra_len) {
    enum { MOD0 = 0x100, DYN = 0x200, SYM = 0x400, BODY = 0x2000 };
    unsigned nsym = 1u + (unsigned)ni + (unsigned)ne;
    size_t strtab = SYM + nsym * 24u;
    char strs[2048]; size_t sl = 1; strs[0] = 0;    // 首字节 NUL
    size_t names[256];
    for (int i = 0; i < ni + ne; i++) {
        const char *s = i < ni ? imports[i] : exports[i - ni];
        size_t l = strlen(s) + 1;
        assert(i < 256 && sl + l <= sizeof strs);
        names[i] = sl;
        memcpy(strs + sl, s, l);
        sl += l;
    }
    assert(strtab + sl <= BODY);
    size_t total = BODY + extra_len;
    unsigned char *d = calloc(1, total);
    assert(d);
    uint32_t mod0 = MOD0, symoff = SYM, stroff = (uint32_t)strtab, strsz = (uint32_t)sl;
    int32_t rel = DYN - MOD0;
    memcpy(d + 4, &mod0, 4);
    memcpy(d + MOD0, "MOD0", 4);
    memcpy(d + MOD0 + 4, &rel, 4);
    typedef struct { int64_t tag; uint64_t val; } gg_dyn_t;
    gg_dyn_t *dyn = (void *)(d + DYN);
    dyn[0] = (gg_dyn_t){6, symoff};
    dyn[1] = (gg_dyn_t){5, stroff};
    dyn[2] = (gg_dyn_t){10, strsz};
    dyn[3] = (gg_dyn_t){11, 24};
    dyn[4] = (gg_dyn_t){0, 0};
    struct { uint32_t st_name; uint8_t st_info, st_other; uint16_t st_shndx; uint64_t st_value, st_size; } *sym = (void *)(d + SYM);
    for (unsigned i = 1; i < nsym; i++) {
        sym[i].st_name = (uint32_t)names[i - 1];
        sym[i].st_info = 0x10;   // STB_GLOBAL
        if (i >= 1u + (unsigned)ni) { sym[i].st_shndx = 1; sym[i].st_value = 0x1000; }
    }
    memcpy(d + strtab, strs, sl);
    if (extra && extra_len) memcpy(d + BODY, extra, extra_len);
    char file[64]; snprintf(file, sizeof file, "%s.patched.bin", name);
    add_raw(file, d, total);
}

static int detect(char *why, size_t why_n) {
    static const char *const names[] = {"main", "subsdk0", "subsdk1", "sdk"};
    char why_buf[192]; char *w = why ? why : why_buf;
    struct s2a_loader_source src = {.context = NULL, .read = NULL, .release = NULL, .read_at = fake_read_at, .size = fake_size};
    return s2a_loader_source_guest_gl(&src, names, 4, w, why ? why_n : sizeof why_buf);
}

static int detect_vk(unsigned *skip, char *why, size_t why_n) {
    static const char *const names[] = {"main", "subsdk0", "subsdk1", "sdk"};
    struct s2a_loader_source src = {.context = NULL, .read = NULL, .release = NULL, .read_at = fake_read_at, .size = fake_size};
    return s2a_loader_source_guest_vk(&src, names, 4, skip, why, why_n);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    char why[192];
    // 1. 纯 NVN
    reset();
    { const char *imp[] = {"nvnBootstrapLoader"}; const char *exp[] = {"nvnBootstrapLoader"}; const char *none[] = {""};
      add_module("main", imp, 1, none, 0, NULL, 0); add_module("sdk", (const char *const[]){""}, 0, exp, 1, NULL, 0); }
    assert(detect(why, sizeof why) == 0); printf("ok nvn (%s)\n", why);

    // 2. SDL/NVN 另导入 EGL 并带 GL 驱动模块：不是 OpenGL 款（rule2 要 main 不导入 nvn，rule1 要 glShaderSource/GLSL）
    reset();
    { const char *imp[] = {"nvnBootstrapLoader", "eglCreateWindowSurface", "eglGetProcAddress"};
      const char *drvimp[] = {"nvnBootstrapLoader"}; const char *drvexp[] = {"glShaderSource", "eglGetProcAddress"};
      const char *exp[] = {"nvnBootstrapLoader"};
      add_module("main", imp, 3, NULL, 0, NULL, 0);
      add_module("subsdk0", drvimp, 1, drvexp, 2, NULL, 0);
      add_module("sdk", NULL, 0, exp, 1, NULL, 0); }
    assert(detect(why, sizeof why) == 0); printf("ok sdl-nvn (%s)\n", why);

    // 3. rule1：main 导入 eglCreateWindowSurface + glShaderSource，主程序映像里带 GLSL（无 GL 驱动模块也能认）
    reset();
    { const char *imp[] = {"eglCreateWindowSurface", "glShaderSource"};
      add_module("main", imp, 2, NULL, 0, "#version 300 es\n", 16);
      add_module("sdk", NULL, 0, (const char *const[]){"nvnBootstrapLoader"}, 1, NULL, 0); }
    assert(detect(why, sizeof why) == 1 && strstr(why, "GLSL")); printf("ok rule1 (%s)\n", why);

    // 4. rule2：main 不导入 nvn，导入 eglCreateWindowSurface + eglGetProcAddress，GL 驱动模块定义 glShaderSource
    reset();
    { const char *imp[] = {"eglCreateWindowSurface", "eglGetProcAddress"};
      const char *drvimp[] = {"nvnBootstrapLoader"}; const char *drvexp[] = {"glShaderSource"};
      add_module("main", imp, 2, NULL, 0, NULL, 0);
      add_module("subsdk0", drvimp, 1, drvexp, 1, NULL, 0);
      add_module("sdk", NULL, 0, (const char *const[]){"nvnBootstrapLoader"}, 1, NULL, 0); }
    assert(detect(why, sizeof why) == 1); printf("ok rule2 (%s)\n", why);

    // 5. rule2 只靠主程序映像里的 glShaderSource 名字串（glad 一类）：扫映像后才成立
    reset();
    { const char *imp[] = {"eglCreateWindowSurface"};
      const char *drvexp[] = {"glShaderSource"};
      add_module("main", imp, 1, NULL, 0, "xxglShaderSource\0yy", 18);
      add_module("subsdk0", NULL, 0, drvexp, 1, NULL, 0);
      add_module("sdk", NULL, 0, NULL, 0, NULL, 0); }
    assert(detect(why, sizeof why) == 1); printf("ok rule2-string (%s)\n", why);

    // 6. 另一个模块也导入 NVN（非 GL 驱动 / 非 NvMM）→ 不算 GL 驱动，判不出 OpenGL
    reset();
    { const char *imp[] = {"eglCreateWindowSurface", "eglGetProcAddress"};
      const char *drvimp[] = {"nvnBootstrapLoader"}; const char *drvexp[] = {"glShaderSource"};
      const char *otherimp[] = {"nvnBootstrapLoader"};
      add_module("main", imp, 2, NULL, 0, NULL, 0);
      add_module("subsdk0", drvimp, 1, drvexp, 1, NULL, 0);
      add_module("subsdk1", otherimp, 1, NULL, 0, NULL, 0);
      add_module("sdk", NULL, 0, NULL, 0, NULL, 0); }
    assert(detect(why, sizeof why) == 0); printf("ok driver-conflict (%s)\n", why);

    // 7. 另一个模块导入 NVN 但导出 NvMMBufMgrInit（NVIDIA 多媒体库）→ 不排除 GL 驱动
    reset();
    { const char *imp[] = {"eglCreateWindowSurface", "eglGetProcAddress"};
      const char *drvimp[] = {"nvnBootstrapLoader"}; const char *drvexp[] = {"glShaderSource"};
      const char *otherimp[] = {"nvnBootstrapLoader"}; const char *otherexp[] = {"NvMMBufMgrInit"};
      add_module("main", imp, 2, NULL, 0, NULL, 0);
      add_module("subsdk0", drvimp, 1, drvexp, 1, NULL, 0);
      add_module("subsdk1", otherimp, 1, otherexp, 1, NULL, 0);
      add_module("sdk", NULL, 0, NULL, 0, NULL, 0); }
    assert(detect(why, sizeof why) == 1); printf("ok driver-nvmm (%s)\n", why);

    // 8. Vulkan 款（main 导入 vk*）即使带 EGL/GLSL 也不当 OpenGL
    reset();
    { const char *imp[] = {"vkCreateInstance", "eglCreateWindowSurface", "glShaderSource"};
      add_module("main", imp, 3, NULL, 0, "#version 300 es\n", 16);
      add_module("sdk", NULL, 0, NULL, 0, NULL, 0); }
    assert(detect(why, sizeof why) == 0); printf("ok vulkan (%s)\n", why);

    // 9. 截短 / 坏映像 → 0（不崩、不猜）
    reset();
    { unsigned char b[8] = {0}; add_raw("main.patched.bin", malloc(8), 8); memcpy(files[0].data, b, 8); }
    assert(detect(why, sizeof why) == 0); printf("ok short (%s)\n", why);

    // 10. #version 跨 256 KiB 扫描块边界：靠 carry 接上
    reset();
    { const char *imp[] = {"eglCreateWindowSurface", "glShaderSource"};
      size_t pad = GG_SCAN_CHUNK - 4 - 0x2000;   // 让 "#version" 从块边界前 4 字节开始
      unsigned char *body = calloc(1, pad + 16); assert(body);
      memcpy(body + pad, "#version 300 es\n", 16);
      add_module("main", imp, 2, NULL, 0, body, pad + 16);
      add_module("sdk", NULL, 0, NULL, 0, NULL, 0);
      free(body); }
    assert(detect(why, sizeof why) == 1); printf("ok chunk-carry (%s)\n", why);

    // ---- Vulkan 客体判定（s2a_loader_source_guest_vk，#3328）：期望照 android/tools/vulkan_modules.py replaced_modules 手写 ----
    unsigned skip;
    // V1. 旧包典型：main 导入 vk*，subsdk1 是驱动（导出 vkGetInstanceProcAddr）→ Vulkan 款，跳过位图 = 1<<1
    reset();
    { add_module("main", (const char *const[]){"vkCreateInstance", "vkQueuePresentKHR"}, 2, NULL, 0, NULL, 0);
      add_module("subsdk0", NULL, 0, (const char *const[]){"lua_pcall"}, 1, NULL, 0);
      add_module("subsdk1", NULL, 0, (const char *const[]){"vkGetInstanceProcAddr", "vkCreateInstance"}, 2, NULL, 0);
      add_module("sdk", NULL, 0, (const char *const[]){"nnMain"}, 1, NULL, 0); }
    assert(detect_vk(&skip, why, sizeof why) == 1 && skip == 0x2u && strstr(why, "subsdk1")); printf("ok vk old pack (%s)\n", why);
    // V2. ICD 名导出也算驱动
    reset();
    { add_module("main", (const char *const[]){"vkCreateDevice"}, 1, NULL, 0, NULL, 0);
      add_module("subsdk0", NULL, 0, (const char *const[]){"vk_icdGetInstanceProcAddr"}, 1, NULL, 0);
      add_module("subsdk1", NULL, 0, NULL, 0, NULL, 0); add_module("sdk", NULL, 0, NULL, 0, NULL, 0); }
    assert(detect_vk(&skip, why, sizeof why) == 1 && skip == 0x1u); printf("ok vk icd (%s)\n", why);
    // V3. main 同时导入 nvn → 不是 Vulkan 款
    reset();
    { add_module("main", (const char *const[]){"vkCreateInstance", "nvnBootstrapLoader"}, 2, NULL, 0, NULL, 0);
      add_module("subsdk0", NULL, 0, NULL, 0, NULL, 0);
      add_module("subsdk1", NULL, 0, (const char *const[]){"vkGetInstanceProcAddr"}, 1, NULL, 0);
      add_module("sdk", NULL, 0, NULL, 0, NULL, 0); }
    assert(detect_vk(&skip, why, sizeof why) == 0 && skip == 0); puts("ok vk+nvn rejected");
    // V4. main 导入 egl → 不是
    reset();
    { add_module("main", (const char *const[]){"vkCreateInstance", "eglGetDisplay"}, 2, NULL, 0, NULL, 0);
      add_module("subsdk0", NULL, 0, NULL, 0, NULL, 0); add_module("subsdk1", NULL, 0, NULL, 0, NULL, 0);
      add_module("sdk", NULL, 0, NULL, 0, NULL, 0); }
    assert(detect_vk(&skip, why, sizeof why) == 0); puts("ok vk+egl rejected");
    // V5. 纯 NVN 款（main 不导入 vk*）→ 不是
    reset();
    { add_module("main", (const char *const[]){"nvnBootstrapLoader"}, 1, NULL, 0, NULL, 0);
      add_module("subsdk0", NULL, 0, NULL, 0, NULL, 0); add_module("subsdk1", NULL, 0, NULL, 0, NULL, 0);
      add_module("sdk", NULL, 0, (const char *const[]){"nvnBootstrapLoader"}, 1, NULL, 0); }
    assert(detect_vk(&skip, why, sizeof why) == 0); puts("ok nvn not vk");
    // V6. 驱动兼带非图形功能：sdk 导入 drv_helper、只有驱动导出 → 不成立（不能整块换掉），原因点名
    reset();
    { add_module("main", (const char *const[]){"vkCreateInstance"}, 1, NULL, 0, NULL, 0);
      add_module("subsdk0", NULL, 0, NULL, 0, NULL, 0);
      add_module("subsdk1", NULL, 0, (const char *const[]){"vkGetInstanceProcAddr", "drv_helper"}, 2, NULL, 0);
      add_module("sdk", (const char *const[]){"drv_helper"}, 1, NULL, 0, NULL, 0); }
    assert(detect_vk(&skip, why, sizeof why) == 0 && strstr(why, "drv_helper")); printf("ok vk driver closure (%s)\n", why);
    // V7. 同一 helper 留下的模块也导出 → 仍成立
    reset();
    { add_module("main", (const char *const[]){"vkCreateInstance"}, 1, NULL, 0, NULL, 0);
      add_module("subsdk0", NULL, 0, (const char *const[]){"drv_helper"}, 1, NULL, 0);
      add_module("subsdk1", NULL, 0, (const char *const[]){"vkGetInstanceProcAddr", "drv_helper"}, 2, NULL, 0);
      add_module("sdk", (const char *const[]){"drv_helper"}, 1, NULL, 0, NULL, 0); }
    assert(detect_vk(&skip, why, sizeof why) == 1 && skip == 0x2u); printf("ok vk helper kept (%s)\n", why);

    reset();
    puts("PASS guest_gl: 10 cases + guest_vk: 7 cases");
    return 0;
}
