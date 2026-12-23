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

static int detect_vk(unsigned *skip, int *vulkan, char *why, size_t why_n) {
    static const char *const names[] = {"main", "subsdk0", "subsdk1", "sdk"};
    struct s2a_loader_source src = {.context = NULL, .read = NULL, .release = NULL, .read_at = fake_read_at, .size = fake_size};
    return s2a_loader_source_guest_vk(&src, names, 4, skip, vulkan, why, why_n);
}

// 一个用例的模块串：<名>=<导入,…>/<导出,…>，分号隔开（格式见 vk_guest_cases.tsv 头注释）
static void add_spec_module(const char *spec_name, char *imports, char *exports, int has_name) {
    const char *imp[64], *exp[64]; int ni = 0, ne = 0;
    for (char *t = strtok(imports, ","); t; t = strtok(NULL, ",")) { assert(ni < 64); imp[ni++] = t; }
    for (char *t = strtok(exports, ","); t; t = strtok(NULL, ",")) { assert(ne < 64); exp[ne++] = t; }
    static const char name_str[] = "\0vkGetInstanceProcAddr\0";
    int body = has_name && !strcmp(spec_name, "main");
    add_module(spec_name, imp, ni, exp, ne, body ? name_str : NULL, body ? sizeof name_str - 1 : 0);
}
static int run_vk_cases(const char *path) {
    if (!path) { fprintf(stderr, "FAIL guest_vk: 没给用例表路径（android/tests/vk_guest_cases.tsv，test.sh 传第一个参数）\n"); exit(1); }
    FILE *f = fopen(path, "r");
    if (!f) { fprintf(stderr, "FAIL guest_vk: 打不开用例表 %s\n", path); exit(1); }
    char line[2048]; int count = 0;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!line[0] || line[0] == '#') continue;
        char *save = NULL, *id = strtok_r(line, "\t", &save), *expect = strtok_r(NULL, "\t", &save),
             *has = strtok_r(NULL, "\t", &save), *spec = strtok_r(NULL, "\t", &save);
        assert(id && expect && has && spec);
        static const char *const all[] = {"main", "subsdk0", "subsdk1", "sdk"};
        int seen[4] = {0};
        reset();
        char *msave = NULL;
        for (char *m = strtok_r(spec, ";", &msave); m; m = strtok_r(NULL, ";", &msave)) {
            char *eq = strchr(m, '='), *slash = eq ? strchr(eq, '/') : NULL;
            assert(eq && slash); *eq = 0; *slash = 0;
            int k = 0; while (k < 4 && strcmp(all[k], m)) k++;
            assert(k < 4 && !seen[k]); seen[k] = 1;
            add_spec_module(m, eq + 1, slash + 1, has[0] == '1');
        }
        for (int k = 0; k < 4; k++) if (!seen[k]) add_spec_module(all[k], (char[]){""}, (char[]){""}, has[0] == '1');
        unsigned skip = 0xffffffffu; int vulkan = -1; char why[256];
        int got = detect_vk(&skip, &vulkan, why, sizeof why);
        if (!strcmp(expect, "n") || !strcmp(expect, "g")) {
            int want_vk = expect[0] == 'g';   // g：Vulkan 款但驱动换不掉 → 起局走通用（#3328）；n：不是 Vulkan 款
            if (got != 0 || vulkan != want_vk) { fprintf(stderr, "FAIL guest_vk %s: 期望 换不掉（回 0）且 Vulkan 款=%d，读到 判定 %d Vulkan 款=%d（%s）\n", id, want_vk, got, vulkan, why); exit(1); }
        } else {
            assert(!strncmp(expect, "0x", 2));
            unsigned want = (unsigned)strtoul(expect, NULL, 16);
            if (got != 1 || skip != want || vulkan != 1) { fprintf(stderr, "FAIL guest_vk %s: 期望 Vulkan 客体、位图 %s，读到 判定 %d 位图 0x%x Vulkan 款=%d（%s）\n", id, expect, got, skip, vulkan, why); exit(1); }
        }
        printf("ok vk %s (%s)\n", id, why[0] ? why : "-");
        count++;
    }
    fclose(f);
    assert(count >= 15);
    return count;
}

int main(int argc, char **argv) {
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

    // ---- Vulkan 客体判定（s2a_loader_source_guest_vk，#3328）：用例与出包侧（vulkan_modules_test.py）同一份 vk_guest_cases.tsv ----
    int nvk = run_vk_cases(argc > 1 ? argv[1] : NULL);
    reset();
    printf("PASS guest_gl: 10 cases + guest_vk: %d cases\n", nvk);
    return 0;
}
