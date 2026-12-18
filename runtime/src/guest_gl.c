// OpenGL 客体判定：见 guest_gl.h。判法照 graphics/nvn/tools/gfx_api.py 的 classify：
//   ① main 导入 eglCreateWindowSurface、有 glShaderSource（导入或映像里的名字串）、主程序映像里有 GLSL #version；
//   ② 或 main 不导入 nvnBootstrapLoader、导入 eglCreateWindowSurface、有 glShaderSource / eglGetProcAddress，
//      且 ExeFS 另一个模块是 GL 驱动（定义 glShaderSource 或 eglGetProcAddress；除它和 NVIDIA 多媒体库外没有模块导入 NVN）。
//   只用于 Android 直连缺 GL 前端时自动改走通用路径；读不出 / 看不懂回 0，不猜。
#include "guest_gl.h"
#include "loader.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define GG_MAX_NSYM   2000000u
#define GG_MAX_STR    (16u << 20)
#define GG_MAX_MOD    64
#define GG_SCAN_CHUNK (256u << 10)

typedef struct { uint32_t st_name; uint8_t st_info, st_other; uint16_t st_shndx; uint64_t st_value, st_size; } gg_sym;
typedef struct { int64_t d_tag; uint64_t d_val; } gg_dyn;

struct gg_mod {
    int ok;
    int def_glsrc, def_eglproc, def_nvmm;
    int imp_nvn;
    int main_eglwin, main_eglproc, main_glsrc, main_nvn, main_vk;
};

static int read_at(const struct s2a_loader_source *s, const char *file, uint64_t off, void *dst, size_t len) {
    return s->read_at && s->read_at(s->context, file, off, dst, len) == 0 ? 0 : -1;
}
static int file_size(const struct s2a_loader_source *s, const char *file, uint64_t *out) {
    return s->size && s->size(s->context, file, out) == 0 ? 0 : -1;
}

static int name_eq(const char *tab, size_t n, uint32_t off, const char *lit) {
    size_t l = strlen(lit);
    if (off >= n || l >= n - off) return 0;
    return memcmp(tab + off, lit, l) == 0 && tab[off + l] == 0;
}
static int name_is_vk(const char *tab, size_t n, uint32_t off) {
    if (off >= n || n - off < 3) return 0;
    char a = tab[off], b = tab[off + 1], c = tab[off + 2];
    return a == 'v' && b == 'k' && c >= 'A' && c <= 'Z';
}

// 读一个模块的动态符号表；只收本判定要的几项导入 / 导出。返回 1 = 读到。
static int inspect_module(const struct s2a_loader_source *s, const char *file, int is_main, struct gg_mod *out) {
    memset(out, 0, sizeof *out);
    uint64_t sz = 0;
    if (file_size(s, file, &sz) || sz < 16) return 0;
    uint8_t hdr[8];
    if (read_at(s, file, 0, hdr, sizeof hdr)) return 0;
    uint32_t mod0;
    memcpy(&mod0, hdr + 4, 4);
    if ((uint64_t)mod0 > sz - 8) return 0;
    uint8_t mh[8];
    if (read_at(s, file, mod0, mh, sizeof mh) || memcmp(mh, "MOD0", 4)) return 0;
    int32_t rel;
    memcpy(&rel, mh + 4, 4);
    int64_t dyn_off = (int64_t)mod0 + rel;
    if (dyn_off < 0 || (uint64_t)dyn_off + sizeof(gg_dyn) > sz) return 0;
    uint64_t symtab = 0, strtab = 0, strsz = 0;
    unsigned syment = 0;
    int done = 0;
    for (unsigned chunk = 0; chunk < 64 && !done; chunk++) {
        uint64_t at = (uint64_t)dyn_off + (uint64_t)chunk * 32 * sizeof(gg_dyn);
        if (at >= sz) break;
        uint64_t left = sz - at;
        unsigned ents = (unsigned)((left < 32 * sizeof(gg_dyn) ? left : 32 * sizeof(gg_dyn)) / sizeof(gg_dyn));
        if (!ents) break;
        gg_dyn buf[32];
        if (read_at(s, file, at, buf, ents * sizeof(gg_dyn))) return 0;
        for (unsigned i = 0; i < ents; i++) {
            if (buf[i].d_tag == 0) { done = 1; break; }
            switch (buf[i].d_tag) {
                case 6: symtab = buf[i].d_val; break;   // DT_SYMTAB
                case 5: strtab = buf[i].d_val; break;   // DT_STRTAB
                case 10: strsz = buf[i].d_val; break;   // DT_STRSZ
                case 11: syment = (unsigned)buf[i].d_val; break;   // DT_SYMENT
                default: break;
            }
        }
    }
    if (!symtab || !strtab || strtab <= symtab || (strtab - symtab) % sizeof(gg_sym)) return 0;
    if (syment && syment != sizeof(gg_sym)) return 0;
    uint64_t nsym64 = (strtab - symtab) / sizeof(gg_sym);
    if (!nsym64 || nsym64 > GG_MAX_NSYM || symtab >= sz || strtab >= sz) return 0;
    unsigned nsym = (unsigned)nsym64;
    if (!strsz || strsz > GG_MAX_STR || strsz > sz - strtab) strsz = sz - strtab;
    if (!strsz || strsz > GG_MAX_STR) return 0;
    if (nsym64 * sizeof(gg_sym) > sz - symtab) return 0;
    gg_sym *syms = malloc((size_t)nsym * sizeof *syms);
    char *strs = malloc((size_t)strsz + 1);
    if (!syms || !strs) { free(syms); free(strs); return 0; }
    int ok = !read_at(s, file, symtab, syms, (size_t)nsym * sizeof *syms) &&
             !read_at(s, file, strtab, strs, (size_t)strsz);
    if (ok) {
        strs[strsz] = 0;
        for (unsigned i = 1; i < nsym && ok; i++) {
            const gg_sym *y = &syms[i];
            if (y->st_name >= strsz) continue;
            int defined = y->st_shndx != 0;
            unsigned bind = y->st_info >> 4;
            int exported = defined && (bind == 1 || bind == 2);
            if (!defined) {
                if (name_eq(strs, (size_t)strsz, y->st_name, "nvnBootstrapLoader")) {
                    if (is_main) out->main_nvn = 1; else out->imp_nvn = 1;
                }
                if (is_main) {
                    if (name_eq(strs, (size_t)strsz, y->st_name, "eglCreateWindowSurface")) out->main_eglwin = 1;
                    else if (name_eq(strs, (size_t)strsz, y->st_name, "eglGetProcAddress")) out->main_eglproc = 1;
                    else if (name_eq(strs, (size_t)strsz, y->st_name, "glShaderSource")) out->main_glsrc = 1;
                    else if (name_is_vk(strs, (size_t)strsz, y->st_name)) out->main_vk = 1;
                }
            }
            if (exported && !is_main) {
                if (name_eq(strs, (size_t)strsz, y->st_name, "glShaderSource")) out->def_glsrc = 1;
                if (name_eq(strs, (size_t)strsz, y->st_name, "eglGetProcAddress")) out->def_eglproc = 1;
                if (name_eq(strs, (size_t)strsz, y->st_name, "NvMMBufMgrInit")) out->def_nvmm = 1;
            }
        }
    }
    free(syms); free(strs);
    out->ok = ok;
    return ok;
}

// 主程序映像里找 GLSL `#version[ \t]+\d` 与 `glShaderSource\0`（后一项仅当没作为导入出现时要）。返回 1 = 完整扫完。
static int scan_main_image(const struct s2a_loader_source *s, int *has_glsrc_str, int *has_glsl) {
    uint64_t sz = 0;
    if (file_size(s, "main.patched.bin", &sz) || sz < 8) return 0;
    uint8_t *buf = malloc(GG_SCAN_CHUNK + 32);
    if (!buf) return 0;
    size_t carry = 0;
    uint64_t off = 0;
    int done = 0;
    while (off < sz && !done) {
        uint64_t left = sz - off;
        size_t want = left < GG_SCAN_CHUNK ? (size_t)left : GG_SCAN_CHUNK;
        if (read_at(s, "main.patched.bin", off, buf + carry, want)) break;
        size_t n = carry + want;
        for (size_t i = 0; i < n; i++) {
            if (!*has_glsrc_str && i + 15 <= n && !memcmp(buf + i, "glShaderSource", 14) && buf[i + 14] == 0) *has_glsrc_str = 1;
            if (!*has_glsl && i + 10 <= n && !memcmp(buf + i, "#version", 8) && (buf[i + 8] == ' ' || buf[i + 8] == '\t')) {
                size_t j = i + 8;
                while (j < n && (buf[j] == ' ' || buf[j] == '\t')) j++;
                if (j < n && buf[j] >= '0' && buf[j] <= '9') *has_glsl = 1;
            }
        }
        off += want;
        if (off >= sz) { done = 1; break; }
        size_t keep = n < 32 ? n : 32;   // 模式最长 15 字节，留 32 字节跨块
        memmove(buf, buf + n - keep, keep);
        carry = keep;
    }
    free(buf);
    return done;
}

int s2a_loader_source_guest_gl(const struct s2a_loader_source *source, const char *const *names, int n,
                               char *why, size_t why_n) {
    if (why && why_n) why[0] = 0;
    if (!source || !source->read_at || !source->size || !names || n < 1 || n > GG_MAX_MOD) return 0;
    if (strcmp(names[0], "main")) return 0;
    char fname[64];
    struct gg_mod mods[GG_MAX_MOD];
    if (!inspect_module(source, "main.patched.bin", 1, &mods[0]) || !mods[0].ok) return 0;
    const struct gg_mod *mainm = &mods[0];
    if (!mainm->main_eglwin || mainm->main_vk) return 0;
    for (int i = 1; i < n; i++) {
        if (strlen(names[i]) >= sizeof fname - 14) return 0;
        snprintf(fname, sizeof fname, "%s.patched.bin", names[i]);
        if (!inspect_module(source, fname, 0, &mods[i])) memset(&mods[i], 0, sizeof mods[i]);
    }
    // 与 gfx_api.py gl_driver 同一判法：优先定义 glShaderSource 的唯一模块，否则定义 eglGetProcAddress 的唯一模块；
    // 除它和 NVIDIA 多媒体库外还有模块导入 NVN → 另有 NVN 渲染器，不算 GL 驱动。
    int drv = -1, dc = 0;
    for (int i = 1; i < n; i++) if (mods[i].def_glsrc) { drv = i; dc++; }
    if (dc != 1) {
        drv = -1; dc = 0;
        for (int i = 1; i < n; i++) if (mods[i].def_eglproc) { drv = i; dc++; }
        if (dc != 1) drv = -1;
    }
    if (drv >= 0) {
        for (int i = 1; i < n; i++)
            if (i != drv && mods[i].imp_nvn && !mods[i].def_nvmm) { drv = -1; break; }
    }
    int has_glsrc = mainm->main_glsrc, has_eglproc = mainm->main_eglproc;
    // ② GL 驱动在别的模块：不导入 NVN、导入 EGL 窗口表面，有 GL 入口，有 GL 驱动模块
    if (!mainm->main_nvn && (has_glsrc || has_eglproc) && drv >= 0) {
        if (why && why_n) snprintf(why, why_n, "main imports eglCreateWindowSurface and %s, GL driver %s",
                                   has_glsrc ? "glShaderSource" : "eglGetProcAddress", names[drv]);
        return 1;
    }
    // ① GLSL 在主程序映像里：只需在可能靠它成立时扫映像（NVN 且不导入 glShaderSource 的款不扫，避免全量读大映像）
    if (mainm->main_nvn && !has_glsrc) return 0;
    int has_glsrc_str = 0, has_glsl = 0;
    if (!scan_main_image(source, &has_glsrc_str, &has_glsl)) return 0;
    if (!has_glsrc && has_glsrc_str) has_glsrc = 1;
    // 映像里才有 glShaderSource 名字串的 ② 情形：扫完再判一次
    if (!mainm->main_nvn && (has_glsrc || has_eglproc) && drv >= 0) {
        if (why && why_n) snprintf(why, why_n, "main imports eglCreateWindowSurface and names glShaderSource, GL driver %s", names[drv]);
        return 1;
    }
    if (has_glsrc && has_glsl) {
        if (why && why_n) snprintf(why, why_n, "main imports eglCreateWindowSurface + glShaderSource and carries GLSL");
        return 1;
    }
    return 0;
}
