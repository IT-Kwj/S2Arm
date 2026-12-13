#include "module.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__ANDROID__)
#include <android/log.h>
#endif

#if defined(__OHOS__)
#define S2A_MODULE_TARGET "ohos"
#define S2A_MODULE_ABI "ohos-sp-safe-v1"
#else
#define S2A_MODULE_TARGET "android"
#define S2A_MODULE_ABI "android-sp-safe-v1"
#endif
#if defined(__ANDROID__) || defined(__OHOS__)
#include "../../runtime/src/native.h"
int s2a_key_page_writable(module_t *m) {
    if (!m || !m->base || !m->key_page_size) return -1;
    return mprotect(m->base + m->key_page_off, m->key_page_size, PROT_READ | PROT_WRITE);
}
#endif
#if defined(__OHOS__)
#include "../../ohos/native/tsd_ohos.h"
#include "../../ohos/native/signed_module.h"
#include <dlfcn.h>
#endif

#if !defined(__OHOS__)
// Diablo III: Eternal Collection (Switch 2.7.7.92380, build 2607a74f5df7754cc0357b5df7e49693):
// Fix ARM64 weak memory-ordering bugs in Blizzard's lock-free JobQueue and atomic helpers.
//
// Root cause of random SIGSEGV at main+0x1383a8 (addr=0x70, x17==NULL) on aggressive out-of-order
// ARM64 cores (e.g. Snapdragon Oryon):
//   1) JobQueue::Worker (0x515be8..0x515c18) and JobQueue::WaitAll (0x516140..0x516170) place
//      `dmb ish` BEFORE `ldr w9, [x19, #4]` (writeIdx) instead of AFTER it, leaving NO acquire
//      barrier between loading writeIdx and loading ring[readIdx] ({fn, arg} at 0x515c18 / 0x516170).
//      Because ring[readIdx] has no address dependency on writeIdx, OoO ARM64 cores can speculatively
//      load a stale {fn, arg} from 1024 slots earlier before observing the producer's writeIdx update
//      and then execute a zombie job pointing at a dead/released stack frame (e.g. 0x133030 after
//      SNOGroup::Release zeroed jobCtx[i].snoDef).
//      Replace the 6-instruction signed `(w11 + 1) % 1024` at 0x515bfc & 0x516154 with `dmb ish` +
//      `add w12, w11, #1; and w12, w12, #0x3ff` (readIdx is always in 0..1023), pairing cleanly with
//      JobQueue::Enqueue's release barrier at 0x515fc0 (`dmb ish; str writeIdx`).
//   2) JobQueue::WaitAll (0x516100) writes a redundant `state = 1` immediately overwritten by
//      `state = 3` at 0x51610c with no release barrier; replace with `dmb ish; nop` so prior
//      Enqueue writes happen-before `state = 3`.
//   3) Blizzard's ARM64 atomic helpers at 0x45d050..0x45d088 invert the barrier direction
//      (AtomicStore int/float do str-then-dmb; AtomicLoad int/float do dmb-then-ldr). Fix all four
//      to proper release/acquire semantics.
static void d3_apply_jobqueue_barrier_fix(const char *what, uint8_t *base, uint64_t image_len) {
    if (!base || image_len <= 0x516200ull) return;
    const char *jq_env = getenv("S2A_D3_JOBQUEUE_BARRIER_FIX");
    if (jq_env && jq_env[0] == '0' && !jq_env[1]) return;

    // Verify exact Diablo III 2.7.7.92380 JobQueue fingerprint before patching anything.
    static const uint32_t orig_worker_hdr[5] = {
        0xb98002cbu, // 0x515be8: ldrsw x11, [x22]       (readIdx)
        0xd5033bbfu, // 0x515bec: dmb ish
        0xb9400669u, // 0x515bf0: ldr w9, [x19, #0x4]    (writeIdx)
        0x6b0b013fu, // 0x515bf4: cmp w9, w11
        0x54000240u, // 0x515bf8: b.eq 0x515c40
    };
    static const uint32_t orig_enq_rel[2] = {
        0xd5033bbfu, // 0x515fc0: dmb ish
        0xb9000669u, // 0x515fc4: str w9, [x19, #0x4]    (writeIdx)
    };
    static const uint32_t orig_mod[6] = {
        0x11000569u, // add w9, w11, #1
        0x1110016au, // add w10, w11, #0x400
        0x7100013fu, // cmp w9, #0
        0x1a8bb54au, // csinc w10, w10, w11, lt
        0x1216554au, // and w10, w10, #0xfffffc00
        0x4b0a012cu, // sub w12, w9, w10
    };
    static const uint32_t fixed_mod[6] = {
        0xd5033bbfu, // dmb ish (acquire barrier: order ldr writeIdx BEFORE ldp ring[readIdx])
        0x1100056cu, // add w12, w11, #1
        0x1200258cu, // and w12, w12, #0x3ff
        0xd503201fu, // nop
        0xd503201fu, // nop
        0xd503201fu, // nop
    };

    if (memcmp(base + 0x515be8ull, orig_worker_hdr, sizeof(orig_worker_hdr)) != 0 ||
        memcmp(base + 0x515fc0ull, orig_enq_rel, sizeof(orig_enq_rel)) != 0) {
        return;
    }

    int jq_fixes = 0;
    uint32_t *w_mod = (uint32_t *)(base + 0x515bfcull);
    uint32_t *m_mod = (uint32_t *)(base + 0x516154ull);
    if (memcmp(w_mod, orig_mod, sizeof(orig_mod)) == 0) {
        memcpy(w_mod, fixed_mod, sizeof(fixed_mod));
        jq_fixes |= 1;
    }
    if (memcmp(m_mod, orig_mod, sizeof(orig_mod)) == 0) {
        memcpy(m_mod, fixed_mod, sizeof(fixed_mod));
        jq_fixes |= 2;
    }
    uint32_t *w_st3 = (uint32_t *)(base + 0x516100ull);
    if (w_st3[0] == 0x320003e8u && w_st3[1] == 0xb9000268u &&
        w_st3[2] == 0x320007e8u && w_st3[3] == 0xb9000268u) {
        w_st3[0] = 0xd5033bbfu; // dmb ish (order prior Enqueue writes BEFORE state = 3)
        w_st3[1] = 0xd503201fu; // nop
        jq_fixes |= 4;
    }
    uint32_t *at_si = (uint32_t *)(base + 0x45d050ull);
    if (at_si[0] == 0xb9000001u && at_si[1] == 0xd5033bbfu && at_si[2] == 0xd65f03c0u) {
        at_si[0] = 0x889ffc01u; // stlr w1, [x0] (release + trailing dmb ish = seq_cst)
        jq_fixes |= 8;
    }
    uint32_t *at_li = (uint32_t *)(base + 0x45d060ull);
    if (at_li[0] == 0xd5033bbfu && at_li[1] == 0xb9400000u && at_li[2] == 0xd65f03c0u) {
        at_li[0] = 0x88dffc00u; // ldar w0, [x0] (acquire)
        at_li[1] = 0xd5033bbfu; // dmb ish
        jq_fixes |= 16;
    }
    uint32_t *at_sf = (uint32_t *)(base + 0x45d070ull);
    if (at_sf[0] == 0xbd000000u && at_sf[1] == 0xd5033bbfu && at_sf[2] == 0xd65f03c0u) {
        at_sf[0] = 0xd5033bbfu; // dmb ish (release before float store)
        at_sf[1] = 0xbd000000u; // str s0, [x0]
        jq_fixes |= 32;
    }
    uint32_t *at_lf = (uint32_t *)(base + 0x45d080ull);
    if (at_lf[0] == 0xd5033bbfu && at_lf[1] == 0xbd400000u && at_lf[2] == 0xd65f03c0u) {
        at_lf[0] = 0xbd400000u; // ldr s0, [x0]
        at_lf[1] = 0xd5033bbfu; // dmb ish (acquire after float load)
        jq_fixes |= 64;
    }
    if (jq_fixes) {
        fprintf(stderr, "[s2a] D3 ARM64 JobQueue & atomic barrier fix (%s): mask=0x%x\n",
                what ? what : "main", jq_fixes);
#if defined(__ANDROID__)
        __android_log_print(ANDROID_LOG_INFO, "S2Arm",
                            "D3 ARM64 JobQueue & atomic barrier fix (%s): mask=0x%x",
                            what ? what : "main", jq_fixes);
#endif
    }
}
#endif

#define PAGE16 0x4000ull
#define UP16(x) (((x) + PAGE16 - 1) & ~(PAGE16 - 1))

static const char *const key_name[S2A_KEY_N] = {"K18", "KTLS", "KTLR", "KGATE"};

static int fail(char *err, size_t n, int error, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    if (err && n) vsnprintf(err, n, fmt, ap);
    va_end(ap);
    return error;
}

static int slurp(const char *path, uint8_t **out, size_t *size, char *err, size_t n);

int s2a_module_layout(const char *path, struct s2a_module_layout *l, char *err, size_t n) {
    uint8_t *text; size_t len;
    int e = slurp(path, &text, &len, err, n);
    if (e) return e;
    e = s2a_module_layout_mem((const char *)text, len, path, l, err, n);
    free(text);
    return e;
}

int s2a_module_layout_mem(const char *text, size_t len, const char *what, struct s2a_module_layout *l, char *err, size_t n) {
    const char *path = what;
    if (!l || !text || !len) return fail(err, n, EINVAL, "%s: empty fixups", what);
    memset(l, 0, sizeof *l);
    char line[256], key[32];
    unsigned seen = 0, target = 0, abi = 0;
    int has_data_off = 0;
#if defined(__OHOS__)
    unsigned tsdoff = 0, fps_abi = 0, fps_sha = 0, code_sha = 0;
#endif
    for (size_t at = 0; at < len;) {
        size_t end = at;
        while (end < len && text[end] != '\n') end++;
        size_t line_len = end - at;
        if (line_len >= sizeof line || memchr(text + at, 0, line_len))
            return fail(err, n, EINVAL, "%s: malformed fixups line", path);
        memcpy(line, text + at, line_len); line[line_len] = 0;
        at = end < len ? end + 1 : end;
        if (strncmp(line, "# ", 2)) return fail(err, n, EINVAL, "%s: non-header fixups row", path);
        char *tab = strchr(line, '\t');
        if (!tab || sscanf(line, "# %31s", key) != 1) return fail(err, n, EINVAL, "%s: malformed fixups header", path);
        const char *v = tab + 1;
        if (!strcmp(key, "TARGET")) {
            if (target++ || strcspn(v, "\r\n") != sizeof(S2A_MODULE_TARGET) - 1 || memcmp(v, S2A_MODULE_TARGET, sizeof(S2A_MODULE_TARGET) - 1))
                return fail(err, n, ENOEXEC, "%s: expected one TARGET " S2A_MODULE_TARGET, path);
            continue;
        }
        if (!strcmp(key, "REWRITE_ABI")) {
            static const char expected[] = S2A_MODULE_ABI;
            if (abi++ || strcspn(v, "\r\n") != sizeof expected - 1 || memcmp(v, expected, sizeof expected - 1))
                return fail(err, n, ENOEXEC, "%s: expected one REWRITE_ABI " S2A_MODULE_ABI, path);
            continue;
        }
        // TRAP / FAR 是表行（每个兜底点 / 远跳各一行，键可重复、值是多列），由 runtime/src/loader.c 按 TRAP_SITES / FAR_JUMPS 计数读
        if (!strcmp(key, "BUILD_ID") || !strcmp(key, "TRAP") || !strcmp(key, "FAR")) continue;
#if defined(__OHOS__)
        // Enhancement headers are authenticated with the signed carrier's
        // complete fixups bytes. They are strings, not layout integers.
        if (!strcmp(key, "FPS_ABI")) {
            static const char expected_fps[] = "s2a.ohos.fps.v1";
            if (fps_abi++ || strcspn(v, "\r\n") != sizeof expected_fps - 1 ||
                memcmp(v, expected_fps, sizeof expected_fps - 1))
                return fail(err, n, ENOEXEC, "%s: invalid or duplicate FPS_ABI", path);
            continue;
        }
        if (!strcmp(key, "FPS_SHA256") || !strcmp(key, "CODE_PATCH_SHA256")) {
            unsigned *seen_digest = !strcmp(key, "FPS_SHA256") ? &fps_sha : &code_sha;
            if ((*seen_digest)++ || strcspn(v, "\r\n") != 64)
                return fail(err, n, EINVAL, "%s: invalid or duplicate digest %s", path, key);
            for (unsigned i = 0; i < 64; ++i)
                if (!((v[i] >= '0' && v[i] <= '9') || (v[i] >= 'a' && v[i] <= 'f')))
                    return fail(err, n, EINVAL, "%s: invalid digest %s", path, key);
            continue;
        }
#endif
        char *value_end;
        errno = 0;
        if (!strcmp(key, "PATCH_OFF") || !strcmp(key, "PATCH2_OFF")) (void)strtoll(v, &value_end, 16);
        else (void)strtoull(v, &value_end, !strncmp(key, "KEY_", 4) && strstr(key, "_IDX") ? 10 : 16);
        if (errno || value_end == v || (*value_end && strcmp(value_end, "\r")))
            return fail(err, n, EINVAL, "%s: invalid numeric header %s", path, key);
#if defined(__OHOS__)
        if (!strcmp(key, "KEY_TSDOFF_IDX")) {
            if (tsdoff++ || strtoul(v, NULL, 10) != S2A_OHOS_TSDOFF_IDX)
                return fail(err, n, ENOEXEC, "%s: expected one KEY_TSDOFF_IDX 4", path);
            continue;
        }
#endif
        if (!strcmp(key, "LOAD_BIAS")) l->load_bias = strtoull(v, NULL, 16);
        else if (!strcmp(key, "PATCH_OFF")) l->patch_off = strtoll(v, NULL, 16);
        else if (!strcmp(key, "PATCH2_OFF")) l->patch2_off = strtoll(v, NULL, 16);
        else if (!strcmp(key, "PATCH2_LEN")) l->patch2_len = strtoull(v, NULL, 16);
        else if (!strcmp(key, "IMAGE_SIZE")) l->image_size = strtoull(v, NULL, 16);
        else if (!strcmp(key, "FILE_IMAGE_LEN")) l->file_image_len = strtoull(v, NULL, 16);
        else if (!strcmp(key, "KEY_PAGE_OFF")) l->key_page_off = strtoull(v, NULL, 16);
        else if (!strcmp(key, "KEY_PAGE_SIZE")) l->key_page_size = strtoull(v, NULL, 16);
        else if (!strcmp(key, "TEXT_END")) l->text_end = strtoull(v, NULL, 16);
        else if (!strcmp(key, "DATA_OFF")) { l->data_off = strtoull(v, NULL, 16); has_data_off = 1; }
        else for (unsigned k = 0; k < S2A_KEY_N; k++) {
            char want[32];
            snprintf(want, sizeof want, "KEY_%s_IDX", key_name[k]);
            if (!strcmp(key, want)) {
                unsigned long index = strtoul(v, NULL, 10);
                if ((seen & (1u << k)) || index >= PAGE16 / 8
#if defined(__OHOS__)
                    || index == S2A_OHOS_TSDOFF_IDX
#endif
                )
                    return fail(err, n, EINVAL, "%s: duplicate or invalid key index", path);
                l->key_idx[k] = (unsigned)index; seen |= 1u << k;
            }
        }
    }
    if (!target || !abi)
        return fail(err, n, ENOEXEC, "%s: missing " S2A_MODULE_TARGET " target or rewrite ABI", path);
#if defined(__OHOS__)
    if (!tsdoff) return fail(err, n, ENOEXEC, "%s: missing KEY_TSDOFF_IDX", path);
    if (fps_abi != fps_sha) return fail(err, n, ENOEXEC, "%s: incomplete FPS ABI/digest binding", path);
#endif
    // 装载偏置（同 runtime/src/loader.c 苹果近布局）：只给近布局，4 KB 的整数倍、小于一页；键页、补丁区按「基址 − 偏置」的宿主页网格对齐
    if (l->load_bias % 0x1000 || l->load_bias >= PAGE16 || (l->load_bias && l->patch_off < 0))
        return fail(err, n, EINVAL, "%s: invalid LOAD_BIAS", path);
    if (!l->patch_off || l->patch_off == INT64_MIN || l->key_page_off > SIZE_MAX - PAGE16 || (l->key_page_off + l->load_bias) % PAGE16 || l->key_page_size != PAGE16 || seen != (1u << S2A_KEY_N) - 1
        || !l->text_end || l->text_end > l->key_page_off || !has_data_off || l->data_off < l->text_end)
        return fail(err, n, EINVAL, "%s: incomplete header (PATCH_OFF / key page / four keys / TEXT_END / DATA_OFF)", path);
    for (unsigned k = 0; k < S2A_KEY_N; k++)
        for (unsigned j = 0; j < k; j++) if (l->key_idx[k] == l->key_idx[j])
            return fail(err, n, EINVAL, "%s: key indices overlap", path);
    if (l->patch_off < 0 && (!l->image_size || !l->file_image_len || l->file_image_len % PAGE16
        || l->patch_off % (int64_t)PAGE16 || l->key_page_off + PAGE16 > l->image_size || l->file_image_len > l->image_size))
        return fail(err, n, EINVAL, "%s: patch area before the base but IMAGE_SIZE / FILE_IMAGE_LEN missing or wrong", path);
    if (l->patch_off > 0 && ((uint64_t)l->patch_off < l->key_page_off + PAGE16))
        return fail(err, n, EINVAL, "%s: patch area overlaps the key page", path);
    // Dual patch islands: the second island sits on the other side of the base
    // (before it for the near layout, after the key page for FAR), page aligned.
    if (l->patch2_off && ((l->patch2_off < 0) == (l->patch_off < 0) || l->patch2_off == INT64_MIN || (l->patch2_off + (int64_t)l->load_bias) % (int64_t)PAGE16
                          || l->patch2_len % 4 || l->patch2_len > SIZE_MAX - PAGE16
                          || (l->patch2_off > 0 && (uint64_t)l->patch2_off < l->image_size)))
        return fail(err, n, EINVAL, "%s: PATCH2_OFF / PATCH2_LEN invalid", path);
    if (!l->patch2_off && l->patch2_len) return fail(err, n, EINVAL, "%s: PATCH2_LEN without PATCH2_OFF", path);
    return 0;
}

static int slurp(const char *path, uint8_t **out, size_t *size, char *err, size_t n) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return fail(err, n, errno, "cannot open %s", path);
    struct stat st;
    if (fstat(fd, &st) || st.st_size <= 0) { int e = errno ? errno : EINVAL; close(fd); return fail(err, n, e, "cannot size %s", path); }
    uint8_t *p = malloc((size_t)st.st_size);
    size_t got = 0;
    while (p && got < (size_t)st.st_size) {
        ssize_t r = read(fd, p + got, (size_t)st.st_size - got);
        if (r <= 0) break;
        got += (size_t)r;
    }
    close(fd);
    if (!p || got != (size_t)st.st_size) { free(p); return fail(err, n, EIO, "short read of %s", path); }
    *out = p; *size = got;
    return 0;
}

// 可写区间（数据段与 bss，避开键页、到补丁区或映像末）：映射与「卸了再装」复原共用。按「基址 − 偏置」的宿主页网格取整（偏置 0 时与原式相同）：
//   代码段末所在的页属于代码（只读可执行），数据从它之后的整页起
static void writable_parts(const struct s2a_module_layout *l, uint64_t size, uint64_t parts[4]) {
    const uint64_t lb = l->load_bias, d = (l->data_off + lb) & ~(PAGE16 - 1);
    uint64_t shared_lo = d > lb ? d - lb : 0;
    uint64_t text_end = UP16(l->text_end + lb) - lb;
    if (shared_lo < text_end) shared_lo = text_end;
    uint64_t shared_hi = l->patch_off < 0 ? size : (((uint64_t)l->patch_off + lb) & ~(PAGE16 - 1)) - lb;
    uint64_t key_end = l->key_page_off + PAGE16;
    parts[0] = shared_lo; parts[1] = l->key_page_off < shared_hi ? l->key_page_off : shared_hi;
    parts[2] = key_end > shared_lo ? key_end : shared_lo; parts[3] = shared_hi;
}

// Code pages: copy is done, so publish it to the instruction side, then drop write.
static int seal_rx(uint8_t *a, size_t len, const char *what, char *err, size_t n) {
    __builtin___clear_cache((char *)a, (char *)a + len);
    if (mprotect(a, len, PROT_READ | PROT_EXEC)) return fail(err, n, errno, "mprotect %s R|X", what);
    return 0;
}

int s2a_module_map(const char *dir, const char *name, const uint64_t slot_off[S2A_KEY_N],
                   struct s2a_module *m, char *err, size_t n) {
    memset(m, 0, sizeof *m);
    char fixups_path[1024], image_path[1024];
    snprintf(fixups_path, sizeof fixups_path, "%s/%s.fixups.tsv", dir, name);
    snprintf(image_path, sizeof image_path, "%s/%s.patched.bin", dir, name);
    uint8_t *fixups, *image; size_t fixups_len, image_len;
    int e = slurp(fixups_path, &fixups, &fixups_len, err, n);
    if (e) return e;
    // The header decides first (another target is refused before its image is read).
    if ((e = s2a_module_layout_mem((const char *)fixups, fixups_len, fixups_path, &m->l, err, n))
        || (e = slurp(image_path, &image, &image_len, err, n))) { free(fixups); return e; }
    e = s2a_module_map_mem(image_path, (const char *)fixups, fixups_len, image, image_len, slot_off, m, err, n);
    free(fixups);
    free(image);
    return e;
}

int s2a_module_map_mem(const char *what, const char *fixups, size_t fixups_len, const uint8_t *raw, size_t sz,
                       const uint64_t slot_off[S2A_KEY_N], struct s2a_module *m, char *err, size_t n) {
    const char *path = what;
    memset(m, 0, sizeof *m);
    for (unsigned k = 0; k < S2A_KEY_N; k++)
        if (!slot_off[k]) return fail(err, n, EINVAL, "slot offset for %s is 0", key_name[k]);
    int e = s2a_module_layout_mem(fixups, fixups_len, what, &m->l, err, n);
    if (e) return e;
    if (!raw || !sz || sz > SIZE_MAX - (PAGE16 - 1)) return fail(err, n, EINVAL, "%s: invalid image size", path);
#if defined(__OHOS__)
    return s2a_ohos_signed_module_map(what, fixups, fixups_len, raw, sz, slot_off, m, err, n);
#else
    const struct s2a_module_layout *l = &m->l;
    // Dual patch islands: the last PATCH2_LEN bytes of the file are the second island.
    uint64_t l2 = l->patch2_len, up2 = UP16(l2);
    if (sz < l2) return fail(err, n, EINVAL, "%s shorter than PATCH2_LEN", path);
    const size_t sz_all = sz;
    sz -= l2;
    uint64_t pre = 0, patch_len = 0, size, span;
    if (l->patch_off < 0) {   // file = text + ro + data, then the patch area mapped before the base
        pre = (uint64_t)-l->patch_off;
        if (sz < l->file_image_len) return fail(err, n, EINVAL, "%s shorter than FILE_IMAGE_LEN", path);
        patch_len = UP16(sz - l->file_image_len);
        if ((!patch_len && !l2) || patch_len > pre) return fail(err, n, EINVAL, "%s: patch area does not fit before the base", path);
        size = l->image_size;
        span = l->patch2_off > 0 ? (uint64_t)l->patch2_off + up2 : size;   // FAR dual: up to the end of the island after the key page
    } else {
        size = UP16(sz);
        if (l->patch2_off < 0) {   // near dual: the front island lies FRONT bytes before the base
            pre = (uint64_t)-l->patch2_off - l->load_bias;   // 前岛在映射起点（base − 偏置）前
            if (up2 > pre) return fail(err, n, EINVAL, "%s: front island does not fit before the base", path);
        }
        span = size;
        // 补丁区可以是空的：改写不需要补丁的模块（多见于小 NRO）PATCH_OFF 正好等于文件长度
        if (l->key_page_off + PAGE16 > size || (uint64_t)l->patch_off > size)
            return fail(err, n, EINVAL, "%s: key page or patch area outside the file", path);
    }
    const uint64_t lb = l->load_bias;
    if (span > SIZE_MAX - pre - lb) return fail(err, n, EOVERFLOW, "%s: mapping size overflow", path);
    if (l->data_off > size) return fail(err, n, EINVAL, "%s: DATA_OFF outside image", path);
    // Reserve the complete contiguous image privately. Only writable data/bss
    // backing is remapped shared, excluding the text, key and patch pages.
    // Replacing mappings is safe here: this range was just reserved by us and
    // no bytes, pointers or executable pages have been published yet.
    uint8_t *a = mmap(NULL, pre + lb + span, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (a == MAP_FAILED) { e = errno; return fail(err, n, e, "mmap %#llx bytes", (unsigned long long)(pre + lb + span)); }
    m->map = a; m->map_size = pre + lb + span; m->base = a + pre + lb;   // 映射从 base − 偏置起：base + DATA_OFF 落在宿主页边界
    uint64_t parts[4];
    writable_parts(l, size, parts);
    for (int i = 0; i < 4; i += 2) {
        if (parts[i] >= parts[i + 1]) continue;
        size_t length = (size_t)(parts[i + 1] - parts[i]);
        void *segment = mmap(m->base + parts[i], length, PROT_READ | PROT_WRITE,
                             MAP_SHARED | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
        if (segment == MAP_FAILED) {
            e = errno; s2a_module_unmap(m);
            return fail(err, n, e, "%s: mmap shared data/bss", path);
        }
    }
    const int far = l->patch_off < 0;
    m->patch_size = far ? patch_len : size - ((uint64_t)l->patch_off & ~(PAGE16 - 1));
    m->patch2_size = l2;
    if (far) { memcpy(m->base, raw, l->file_image_len); memcpy(a, raw + l->file_image_len, sz - l->file_image_len); }
    else memcpy(m->base, raw, sz);
    if (l2) memcpy(m->base + l->patch2_off, raw + sz, sz_all - sz);
    d3_apply_jobqueue_barrier_fix(what, m->base, far ? l->file_image_len : sz);
    uint64_t *page = (uint64_t *)(m->base + l->key_page_off);
    memset(page, 0, PAGE16);
    for (unsigned k = 0; k < S2A_KEY_N; k++) page[l->key_idx[k]] = slot_off[k];
#if defined(__OHOS__)
    int64_t tsd_offset;
    e = s2a_ohos_tsd_pointer_offset(&tsd_offset);
    if (e) { s2a_module_unmap(m); return fail(err, n, e, "OHOS TSD probe is not ready"); }
    page[S2A_OHOS_TSDOFF_IDX] = (uint64_t)tsd_offset;
#endif
    if (mprotect(page, PAGE16, PROT_READ)) e = fail(err, n, errno, "mprotect key page");
    if (!e) e = seal_rx(m->base - lb, UP16(l->text_end + lb), "text", err, n);   // [base − 偏置, 宿主页网格上的代码段末)
    if (!e && far) {
        if (patch_len) e = seal_rx(a, patch_len, "patch area", err, n);
        if (!e && pre > patch_len && mprotect(a + patch_len, pre - patch_len, PROT_NONE)) e = fail(err, n, errno, "mprotect gap");
    } else if (!e) {
        uint64_t po = (((uint64_t)l->patch_off + lb) & ~(PAGE16 - 1)) - lb;
        if (size > po) e = seal_rx(m->base + po, size - po, "patch area", err, n);
    }
    if (!e && l->patch2_off) {   // second island R|X; the rest of its reserved side stays inaccessible
        uint8_t *i2 = m->base + l->patch2_off;
        if (up2) e = seal_rx(i2, up2, "patch island 2", err, n);
        if (!e && l->patch2_off < 0 && pre > up2 && mprotect(a + up2, pre - up2, PROT_NONE)) e = fail(err, n, errno, "mprotect gap2");
        if (!e && l->patch2_off > 0 && (uint64_t)l->patch2_off > size && mprotect(m->base + size, (uint64_t)l->patch2_off - size, PROT_NONE))
            e = fail(err, n, errno, "mprotect gap2");
    }
    if (e) s2a_module_unmap(m);
    return e;
#endif
}

// 卸了再装同一个 NRO（runtime/src/loader.c 安卓 nro_reset_android）：映像仍在 base，代码 / 补丁区 / 键页不动；
//   可写的数据段与 bss（与 s2a_module_map_mem 同一组区间：DATA_OFF 起、避开键页、到补丁区或映像末）先放开读写，再按文件内容拷回、超出文件的部分清零。
//   等同真机 ro 重新映射一份干净的数据段（iOS 的 remap_writable 是换块，同语义）
int s2a_module_reset_writable(const char *what, const char *fixups, size_t fixups_len, const uint8_t *raw, size_t sz,
                              uint8_t *base, char *err, size_t n) {
#if defined(__OHOS__)
    (void)fixups; (void)fixups_len; (void)raw; (void)sz; (void)base;
    return fail(err, n, ENOTSUP, "%s: signed modules are not reset in place", what);
#else
    struct s2a_module_layout l;
    int e = s2a_module_layout_mem(fixups, fixups_len, what, &l, err, n);
    if (e) return e;
    if (!raw || !sz || !base) return fail(err, n, EINVAL, "%s: invalid reset input", what);
    if (sz < l.patch2_len) return fail(err, n, EINVAL, "%s shorter than PATCH2_LEN", what);
    sz -= l.patch2_len;
    uint64_t size, file_len;
    if (l.patch_off < 0) {
        if (sz < l.file_image_len) return fail(err, n, EINVAL, "%s shorter than FILE_IMAGE_LEN", what);
        size = l.image_size; file_len = l.file_image_len;
    } else {
        size = UP16(sz); file_len = sz;
    }
    uint64_t parts[4];
    writable_parts(&l, size, parts);
    for (int i = 0; i < 4; i += 2) {
        uint64_t lo = parts[i], hi = parts[i + 1];
        if (lo >= hi) continue;
        if (mprotect(base + lo, (size_t)(hi - lo), PROT_READ | PROT_WRITE)) return fail(err, n, errno, "%s: mprotect data for reset", what);
        uint64_t copy_hi = hi < file_len ? hi : file_len;
        if (lo < copy_hi) memcpy(base + lo, raw + lo, (size_t)(copy_hi - lo));
        uint64_t zero_lo = lo > copy_hi ? lo : copy_hi;
        if (zero_lo < hi) memset(base + zero_lo, 0, (size_t)(hi - zero_lo));
    }
    return 0;
#endif
}

int s2a_module_map_path(const char *image, const uint64_t slot_off[S2A_KEY_N],
                        struct s2a_module *m, char *err, size_t n) {
    if (!image || !*image) return fail(err, n, EINVAL, "empty module image path");
    const char *file = strrchr(image, '/');
    file = file ? file + 1 : image;
    static const char suffix[] = ".patched.bin";
    const size_t flen = strlen(file), slen = sizeof suffix - 1;
    if (flen <= slen || strcmp(file + flen - slen, suffix))
        return fail(err, n, EINVAL, "%s is not a *.patched.bin image", image);
    char dir[4096], name[4096];
    if (file == image) {
        snprintf(dir, sizeof dir, ".");
    } else {
        const size_t dlen = (size_t)(file - image - 1);
        if (dlen >= sizeof dir) return fail(err, n, ENAMETOOLONG, "module directory is too long");
        memcpy(dir, image, dlen);
        dir[dlen] = 0;
    }
    const size_t nlen = flen - slen;
    if (nlen >= sizeof name) return fail(err, n, ENAMETOOLONG, "module name is too long");
    memcpy(name, file, nlen);
    name[nlen] = 0;
    return s2a_module_map(dir, name, slot_off, m, err, n);
}

void s2a_module_unmap(struct s2a_module *m) {
#if defined(__OHOS__)
    if (m->platform_owner) { dlclose(m->platform_owner); m->platform_owner = NULL; }
    else if (m->map) munmap(m->map, m->map_size);
#else
    if (m->map) munmap(m->map, m->map_size);
#endif
    m->map = m->base = NULL; m->map_size = m->patch_size = 0;
}
