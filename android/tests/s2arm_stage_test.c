// 安卓两件套导入的解开一步（runtime/src/pack_apply.c s2a_s2arm_stage）：宿主真跑同一份源，夹具在这里现造——
//   .s2arm = 不压缩块（Raw_Block）组成的 zstd 帧 + ustar；.img = IMG v1（pack/img.py：16 KB 页、头 32 处资源包号、末尾目录表）。不依赖 zstd 命令行。
//   期望都按格式手写（不跑被测实现推）：
//   ① 一对配上 → 0 / ok、游戏号大写、program/* 进 modules/、pack/* 进根、IMG 里的 exefs / ctl 解出、program/catalogue.json 不落盘、临时 tar 不留
//   ② 没给 .img → missing_img，游戏号照样给出 ③ 同一款、资源包号不同 → version_mismatch；.img 是别的游戏 → pair_mismatch（12-04 走查 P6：两种分开说）
//   ④ host_abi 是 iPhone 的（数字 1）→ abi_mismatch ⑤ rewriter_id 比本 App 新 → app_too_old、比本 App 旧 → pack_too_old、前缀不同 → format_unsupported ⑥ format 不是 s2arm → format_unsupported
//   ⑦ 截断（帧没到尾）→ 1 / bad_file；魔数坏 → bad_file；.img 截短 → bad_file ⑧ .img 是着色器更新包（格式号 2）→ format_unsupported
//   ⑨ 流式解开（12-04 导入效率）：2.5 MB 的条目跨过多次解压输出照样逐字节对；不写临时 tar——负对照：先把 <stage>.tar 占成目录，
//     旧实现（解压到临时 tar 再拷出）在这里建临时文件失败报 bad_file，流式解开不碰它照常 ok；不留 .part
//   ⑩ zstd 帧完整、tar 没有结束块（条目边界截断）→ bad_file「tar 截短了」
//   ⑪ s2arm.json 的 rewrite_gen（改写语义代数）比 App 新 → app_too_old；比 App 旧照常导入
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int s2a_s2arm_stage(const char *src, const char *img, const char *stage, const char *want_abi, const char *want_rewriter, char *gid_out, size_t gid_n);
unsigned long long s2a_s2arm_import_short(void);
const char *s2a_s2arm_import_code(void);
const char *s2a_s2arm_import_failure(void);

uint64_t now_ns(void) { return 0; }   // pack_apply.c 别处计时用；宿主单测同 runtime/tests/t_pack_apply.c 给桩
static int g_bad;
#define CHECK(c, ...) do { if (!(c)) { g_bad++; printf("✗ "); printf(__VA_ARGS__); printf("\n"); } else { printf("✓ "); printf(__VA_ARGS__); printf("\n"); } } while (0)

typedef struct { uint8_t *b; size_t n, cap; } buf;
static void put(buf *o, const void *p, size_t n) {
    if (o->n + n > o->cap) { o->cap = (o->n + n) * 2 + 4096; o->b = realloc(o->b, o->cap); }
    memcpy(o->b + o->n, p, n); o->n += n;
}
static void zeros(buf *o, size_t n) { uint8_t z[512] = {0}; while (n) { size_t k = n < sizeof z ? n : sizeof z; put(o, z, k); n -= k; } }

// ustar 普通文件条目
static void tar_add(buf *t, const char *name, const char *data, size_t len) {
    uint8_t h[512] = {0}; snprintf((char *)h, 100, "%s", name);
    snprintf((char *)h + 100, 8, "%07o", 0644); snprintf((char *)h + 108, 8, "%07o", 0); snprintf((char *)h + 116, 8, "%07o", 0);
    snprintf((char *)h + 124, 12, "%011llo", (unsigned long long)len); snprintf((char *)h + 136, 12, "%011o", 0);
    h[156] = '0'; memcpy(h + 257, "ustar", 6); memcpy(h + 263, "00", 2);
    memset(h + 148, ' ', 8); unsigned sum = 0; for (int i = 0; i < 512; i++) sum += h[i]; snprintf((char *)h + 148, 8, "%06o", sum);
    put(t, h, 512); put(t, data, len); zeros(t, (512 - len % 512) % 512);
}
// zstd 帧（RFC 8878）：魔数、帧头描述符 0（不带内容长度、不是单段、不带校验、无字典）、窗口描述符 0x38（128 KB），不压缩块，最后一块置 Last_Block
static void zstd_raw(buf *z, const buf *in) {
    uint8_t m[4] = {0x28, 0xB5, 0x2F, 0xFD}; put(z, m, 4); uint8_t fh[2] = {0x00, 0x38}; put(z, fh, 2);
    size_t off = 0;
    do { size_t k = in->n - off > 65536 ? 65536 : in->n - off; uint32_t last = off + k == in->n;
        uint32_t bh = last | (0u << 1) | ((uint32_t)k << 3); uint8_t b3[3] = {(uint8_t)bh, (uint8_t)(bh >> 8), (uint8_t)(bh >> 16)};
        put(z, b3, 3); put(z, in->b + off, k); off += k; } while (off < in->n);
}
static void write_file(const char *p, const buf *b) { FILE *f = fopen(p, "wb"); if (f) { fwrite(b->b, 1, b->n, f); fclose(f); } }

static const char *PID = "1111111111111111111111111111111111111111111111111111111111111111";
static const char *GID = "0100ABCDE0000000";

// IMG v1：头一页 + 每个文件页对齐 + 目录表（槽数 4，FNV-1a 落槽）
static uint64_t fnv(const char *s) { uint64_t h = 1469598103934665603ULL; for (; *s; s++) { h ^= (uint8_t)*s; h *= 1099511628211ULL; } return h ? h : 1; }
static void make_img(const char *p, const char *gid, const char *pid, uint32_t fmt, long cut) {
    const char *rel[2] = {"exefs/main.npdm", "ctl/control.nacp"}, *dat[2] = {"NPDM", "NACP"};
    buf o = {0}; zeros(&o, 16384); uint64_t off[2];
    for (int i = 0; i < 2; i++) { off[i] = o.n; put(&o, dat[i], 4); zeros(&o, 16384 - 4); }
    uint64_t to = o.n; uint32_t slots = 4, n = 2; uint8_t tab[8 + 4 * 32] = {0}; memcpy(tab, &slots, 4); memcpy(tab + 4, &n, 4);
    uint32_t po = 0;
    for (int i = 0; i < 2; i++) { uint64_t h = fnv(rel[i]), len = 4; uint32_t k = (uint32_t)(h & 3), pl = (uint32_t)strlen(rel[i]);
        for (uint64_t used; memcpy(&used, tab + 8 + k * 32, 8), used; ) k = (k + 1) & 3;
        uint8_t *s = tab + 8 + k * 32; memcpy(s, &h, 8); memcpy(s + 8, &off[i], 8); memcpy(s + 16, &len, 8); memcpy(s + 24, &po, 4); memcpy(s + 28, &pl, 4); po += pl; }
    put(&o, tab, sizeof tab); for (int i = 0; i < 2; i++) put(&o, rel[i], strlen(rel[i]));
    uint64_t tl = o.n - to, total = o.n;
    memcpy(o.b, "S2AIMG01", 8); memcpy(o.b + 8, &fmt, 4); memcpy(o.b + 16, gid, 16); memcpy(o.b + 32, pid, strlen(pid));
    memcpy(o.b + 112, &to, 8); memcpy(o.b + 120, &tl, 8); memcpy(o.b + 128, &total, 8);
    if (cut) o.n -= (size_t)cut;
    write_file(p, &o); free(o.b);
}
static const char *g_extra = "";   // s2arm.json 里多写的字段（⑪ rewrite_gen），写在 signer 前，形如「 "rewrite_gen": 2,\n」
// .s2arm：abi / rewriter 为 NULL 时该字段写成 iPhone 那样的数字 1 / 不写
static void make_s2arm(const char *p, const char *format, const char *abi, const char *rewriter, const char *pair, int mode) {
    char j[1024], ix[512];
    char abif[96]; if (abi) snprintf(abif, sizeof abif, "\"%s\"", abi); else snprintf(abif, sizeof abif, "1");
    snprintf(j, sizeof j, "{\n \"format\": \"%s\",\n \"schema\": 1,\n \"title_id\": \"0100abcde0000000\",\n \"name\": \"t\",\n \"host_abi\": %s,\n \"chain\": \"\",\n"
             " \"rewriter_id\": \"%s\",\n \"image_sha256\": \"00\",\n \"pack\": \"x\",\n%s \"signer\": null\n}", format, abif, rewriter ? rewriter : "", g_extra);
    snprintf(ix, sizeof ix, "game.img\t%d\t%s\nshaders/a\t1\t%s\n", 1, pair, PID);
    buf t = {0};
    tar_add(&t, "s2arm.json", j, strlen(j));
    tar_add(&t, "program/catalogue.json", "{}", 2);
    if (mode == 3) { size_t n = 2621440 + 3; char *big = malloc(n); for (size_t i = 0; i < n; i++) big[i] = (char)(i * 7 % 251);
        tar_add(&t, "program/main.patched.bin", big, n); free(big); }
    else tar_add(&t, "program/main.patched.bin", "M", 1);
    tar_add(&t, "pack/index.tsv", ix, strlen(ix));
    tar_add(&t, "pack/manifest.json", "{\"version\": 2}", 14);
    tar_add(&t, "pack/shaders/a", "S", 1);
    tar_add(&t, "pack/exefs/main.npdm", "PACK", 4);   // pack/ 的同名件盖过 IMG 里解出的
    if (mode != 4) zeros(&t, 1024);   // 4：没有结束块
    buf z = {0}; zstd_raw(&z, &t);
    if (mode == 1) z.n -= 7;           // 截断：最后一块没拷完
    if (mode == 2) z.b[0] ^= 0xFF;     // 魔数坏
    write_file(p, &z); free(t.b); free(z.b);
}
static int read_is(const char *p, const char *want) { char b[256] = ""; FILE *f = fopen(p, "rb"); if (!f) return 0; size_t n = fread(b, 1, sizeof b - 1, f); fclose(f); b[n] = 0; return !strcmp(b, want); }
static int exists(const char *p) { struct stat st; return !stat(p, &st); }

static const char *ABI = "android-arm64", *RW = "android-sp-safe-v1";
static char T[512];
static int run(const char *name, const char *src, const char *img, char *gid) {
    char stage[700]; snprintf(stage, sizeof stage, "%s/%s.stage", T, name);
    return s2a_s2arm_stage(src, img, stage, ABI, RW, gid, 17);
}

int main(void) {
    snprintf(T, sizeof T, "%s/s2a_stage_XXXXXX", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp");
    if (!mkdtemp(T)) { printf("✗ 建临时目录失败\n"); return 1; }
    char s[700], im[700], p[900], g[17]; int rc;

    snprintf(s, sizeof s, "%s/ok.s2arm", T); make_s2arm(s, "s2arm", ABI, RW, PID, 0);
    snprintf(im, sizeof im, "%s/ok.img", T); make_img(im, GID, PID, 1, 0);
    rc = run("ok", s, im, g);
    CHECK(rc == 0 && !strcmp(s2a_s2arm_import_code(), "ok") && !strcmp(g, GID), "① 一对配上：返回 %d、码 %s、游戏号 %s（期望 0 / ok / %s）%s", rc, s2a_s2arm_import_code(), g, GID, s2a_s2arm_import_failure());
    snprintf(p, sizeof p, "%s/ok.stage/modules/main.patched.bin", T); CHECK(read_is(p, "M"), "① program/main.patched.bin → modules/");
    snprintf(p, sizeof p, "%s/ok.stage/shaders/a", T); CHECK(read_is(p, "S"), "① pack/shaders/a → 根");
    snprintf(p, sizeof p, "%s/ok.stage/ctl/control.nacp", T); CHECK(read_is(p, "NACP"), "① IMG 里的 ctl/control.nacp 解出");
    snprintf(p, sizeof p, "%s/ok.stage/exefs/main.npdm", T); CHECK(read_is(p, "PACK"), "① pack/ 的同名件盖过 IMG 里的");
    snprintf(p, sizeof p, "%s/ok.stage/modules/catalogue.json", T); CHECK(!exists(p), "① program/catalogue.json 不落盘");
    snprintf(p, sizeof p, "%s/ok.stage.tar", T); CHECK(!exists(p), "① 临时 tar 不留");
    CHECK(exists(s) && exists(im), "① 两个源文件原样（删 / 挪由 App 做）");

    rc = run("noimg", s, NULL, g);
    CHECK(rc < 0 && !strcmp(s2a_s2arm_import_code(), "missing_img") && !strcmp(g, GID), "② 没给 .img：返回 %d、码 %s、游戏号 %s", rc, s2a_s2arm_import_code(), g);

    snprintf(im, sizeof im, "%s/other.img", T); make_img(im, GID, "2222222222222222222222222222222222222222222222222222222222222222", 1, 0);
    rc = run("pid", s, im, g);
    CHECK(rc < 0 && !strcmp(s2a_s2arm_import_code(), "version_mismatch"), "③ 同一款、资源包号不同：返回 %d、码 %s（期望 version_mismatch）", rc, s2a_s2arm_import_code());
    CHECK(!strcmp(s2a_s2arm_import_failure(), "这两个文件是这款游戏不同版本出的（本体或更新不同），请用同一版本出的 .s2arm 和 .img"), "③ 给玩家的原因：%s", s2a_s2arm_import_failure());
    snprintf(im, sizeof im, "%s/othergame.img", T); make_img(im, "0100FFFFF0000000", PID, 1, 0);
    rc = run("gid", s, im, g);
    CHECK(rc < 0 && !strcmp(s2a_s2arm_import_code(), "pair_mismatch"), "③ .img 是别的游戏：返回 %d、码 %s（期望 pair_mismatch）", rc, s2a_s2arm_import_code());
    CHECK(!strcmp(s2a_s2arm_import_failure(), "这两个文件不是同一款游戏的，请把同一款的 .s2arm 和 .img 放在一起"), "③ 别的游戏给玩家的原因：%s", s2a_s2arm_import_failure());
    snprintf(im, sizeof im, "%s/ok.img", T);

    snprintf(s, sizeof s, "%s/iphone.s2arm", T); make_s2arm(s, "s2arm", NULL, "0123abcd", PID, 0);
    rc = run("abi", s, im, g);
    CHECK(rc < 0 && !strcmp(s2a_s2arm_import_code(), "abi_mismatch"), "④ iPhone 的 .s2arm（host_abi 1）：返回 %d、码 %s（期望 abi_mismatch）", rc, s2a_s2arm_import_code());

    snprintf(s, sizeof s, "%s/newer.s2arm", T); make_s2arm(s, "s2arm", ABI, "android-sp-safe-v2", PID, 0);
    rc = run("rw", s, im, g);
    CHECK(rc < 0 && !strcmp(s2a_s2arm_import_code(), "app_too_old"), "⑤ 包的改写约定比 App 新（v2 对 v1）：返回 %d、码 %s（期望 app_too_old）", rc, s2a_s2arm_import_code());
    snprintf(s, sizeof s, "%s/older.s2arm", T); make_s2arm(s, "s2arm", ABI, "android-sp-safe-v0", PID, 0);
    rc = run("rw0", s, im, g);
    CHECK(rc < 0 && !strcmp(s2a_s2arm_import_code(), "pack_too_old"), "⑤ 包的改写约定比 App 旧（v0 对 v1）：返回 %d、码 %s（期望 pack_too_old）", rc, s2a_s2arm_import_code());
    snprintf(s, sizeof s, "%s/other.s2arm", T); make_s2arm(s, "s2arm", ABI, "ios-sp-safe-v1", PID, 0);
    rc = run("rwx", s, im, g);
    CHECK(rc < 0 && !strcmp(s2a_s2arm_import_code(), "format_unsupported"), "⑤ 改写约定前缀不同：返回 %d、码 %s（期望 format_unsupported）", rc, s2a_s2arm_import_code());
    CHECK(s2a_s2arm_import_short() == 0, "⑤ 不是空间不够时缺口为 0：%llu", s2a_s2arm_import_short());
    // ⑪ 改写语义代数（runtime/rewriter/rewrite_gen.h，App 认到第 2 代）：包写第 99 代 → app_too_old；第 1 代（12-06 以前）照常导入（起局就地补改）
    g_extra = " \"rewrite_gen\": 99,\n";
    snprintf(s, sizeof s, "%s/gen99.s2arm", T); make_s2arm(s, "s2arm", ABI, RW, PID, 0);
    rc = run("gen99", s, im, g);
    CHECK(rc < 0 && !strcmp(s2a_s2arm_import_code(), "app_too_old"), "⑪ 包的改写语义第 99 代、App 第 2 代：返回 %d、码 %s（期望 app_too_old）", rc, s2a_s2arm_import_code());
    g_extra = " \"rewrite_gen\": 1,\n";
    snprintf(s, sizeof s, "%s/gen1.s2arm", T); make_s2arm(s, "s2arm", ABI, RW, PID, 0);
    rc = run("gen1", s, im, g);
    CHECK(rc == 0 && !strcmp(s2a_s2arm_import_code(), "ok"), "⑪ 包的改写语义第 1 代：返回 %d、码 %s（期望 0 / ok）", rc, s2a_s2arm_import_code());
    g_extra = "";

    snprintf(s, sizeof s, "%s/fmt.s2arm", T); make_s2arm(s, "zip", ABI, RW, PID, 0);
    rc = run("fmt", s, im, g);
    CHECK(rc < 0 && !strcmp(s2a_s2arm_import_code(), "format_unsupported"), "⑥ format 不是 s2arm：返回 %d、码 %s（期望 format_unsupported）", rc, s2a_s2arm_import_code());

    snprintf(s, sizeof s, "%s/cut.s2arm", T); make_s2arm(s, "s2arm", ABI, RW, PID, 1);
    rc = run("cut", s, im, g);
    CHECK(rc == 1 && !strcmp(s2a_s2arm_import_code(), "bad_file"), "⑦ .s2arm 截断：返回 %d、码 %s（期望 1 / bad_file）", rc, s2a_s2arm_import_code());
    snprintf(p, sizeof p, "%s/cut.stage.tar", T); CHECK(!exists(p), "⑦ 截断时临时 tar 不留");
    snprintf(s, sizeof s, "%s/magic.s2arm", T); make_s2arm(s, "s2arm", ABI, RW, PID, 2);
    rc = run("magic", s, im, g);
    CHECK(rc < 0 && !strcmp(s2a_s2arm_import_code(), "bad_file"), "⑦ zstd 魔数坏：返回 %d、码 %s（期望 bad_file）", rc, s2a_s2arm_import_code());
    snprintf(s, sizeof s, "%s/ok.s2arm", T);
    snprintf(im, sizeof im, "%s/short.img", T); make_img(im, GID, PID, 1, 100);
    rc = run("short", s, im, g);
    CHECK(rc < 0 && !strcmp(s2a_s2arm_import_code(), "bad_file"), "⑦ .img 截短：返回 %d、码 %s（期望 bad_file）", rc, s2a_s2arm_import_code());

    snprintf(im, sizeof im, "%s/upd.img", T); make_img(im, GID, PID, 2, 0);
    rc = run("upd", s, im, g);
    CHECK(rc < 0 && !strcmp(s2a_s2arm_import_code(), "format_unsupported"), "⑧ 着色器更新包当本体：返回 %d、码 %s（期望 format_unsupported）", rc, s2a_s2arm_import_code());

    snprintf(im, sizeof im, "%s/ok.img", T);
    snprintf(s, sizeof s, "%s/big.s2arm", T); make_s2arm(s, "s2arm", ABI, RW, PID, 3);
    snprintf(p, sizeof p, "%s/big.stage.tar", T); mkdir(p, 0755);   // 负对照：临时 tar 的位置被目录占着
    rc = run("big", s, im, g);
    CHECK(rc == 0 && !strcmp(s2a_s2arm_import_code(), "ok"), "⑨ 临时 tar 的位置被占着照样解开（不写临时 tar）：返回 %d、码 %s %s", rc, s2a_s2arm_import_code(), s2a_s2arm_import_failure());
    { snprintf(p, sizeof p, "%s/big.stage/modules/main.patched.bin", T); FILE *f = fopen(p, "rb"); size_t n = 0, bad = 0; int ch;
      if (f) { while ((ch = fgetc(f)) != EOF) { if ((uint8_t)ch != (uint8_t)(n * 7 % 251)) bad++; n++; } fclose(f); }
      CHECK(n == 2621440 + 3 && !bad, "⑨ 2.5 MB 条目跨多次解压输出逐字节对：%zu 字节、%zu 处不对（期望 2621443 / 0）", n, bad); }
    { char cmd[900]; snprintf(cmd, sizeof cmd, "test -z \"$(find '%s/big.stage' -name '*.part')\"", T);
      CHECK(system(cmd) == 0, "⑨ 不留 .part 临时文件"); }
    snprintf(s, sizeof s, "%s/noend.s2arm", T); make_s2arm(s, "s2arm", ABI, RW, PID, 4);
    rc = run("noend", s, im, g);
    CHECK(rc < 0 && !strcmp(s2a_s2arm_import_code(), "bad_file") && strstr(s2a_s2arm_import_failure(), "截短"), "⑩ tar 没有结束块：返回 %d、码 %s、%s（期望 bad_file / 截短）", rc, s2a_s2arm_import_code(), s2a_s2arm_import_failure());

    char c[700]; snprintf(c, sizeof c, "rm -rf '%s'", T); if (system(c)) {}
    printf("%s s2arm_stage：%d 处不符\n", g_bad ? "✗" : "✓", g_bad);
    return g_bad ? 1 : 0;
}
