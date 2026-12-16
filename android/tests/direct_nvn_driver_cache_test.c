// 驱动管线缓存文件层回归（宿主/ARM64 同一实现）：
//   * 正常写→读回字节一致、名字带 UUID/版本；
//   * 不同 UUID 互不读取；
//   * 损坏（magic/版本/长度/SHA/短读）一律拒绝；
//   * 覆盖写原子生效；空/超限拒绝；
//   * 清旧标识：只删别的文件格式版本、或别的驱动写的缓存文件；同驱动别的缓存域、坏文件、别的文件都留。
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "nvn/nvn_vk_driver_cache.h"

static int fails;
#define CHECK(cond, what) do { if (!(cond)) { printf("FAIL: %s\n", what); fails++; } } while (0)

static void uuid_fill(uint8_t uuid[16], uint8_t seed) { for (int i = 0; i < 16; i++) uuid[i] = (uint8_t)(seed + i * 7); }

static long file_size(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 ? (long)st.st_size : -1;
}

static int write_raw(const char *path, const void *data, size_t bytes) {
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    size_t n = fwrite(data, 1, bytes, f);
    fclose(f);
    return n == bytes ? 0 : -1;
}

int main(void) {
    const char *tmp = getenv("TMPDIR");
    char dir[512];
    snprintf(dir, sizeof dir, "%s/s2a-driver-cache-XXXXXX", tmp && *tmp ? tmp : "/tmp");
    if (!mkdtemp(dir)) { printf("FAIL: mkdtemp\n"); return 1; }
    uint8_t uuid_a[16], uuid_b[16];
    uuid_fill(uuid_a, 1);
    uuid_fill(uuid_b, 99);

    char name[NVK_DRIVER_CACHE_NAME];
    CHECK(nvk_driver_cache_name(uuid_a, name) == 0, "name");
    CHECK(strstr(name, "-v1.bin") != NULL, "name carries the format version");
    char name_b[NVK_DRIVER_CACHE_NAME];
    CHECK(nvk_driver_cache_name(uuid_b, name_b) == 0 && strcmp(name, name_b) != 0, "different UUIDs have different names");

    uint8_t payload[4096];
    for (size_t i = 0; i < sizeof payload; i++) payload[i] = (uint8_t)(i * 31 + 5);
    char why[160] = "";

    CHECK(nvk_driver_cache_write(dir, uuid_a, payload, sizeof payload, 0, why, sizeof why) == 0, "write");
    void *got = NULL;
    size_t got_bytes = 0;
    int partial = -1;
    CHECK(nvk_driver_cache_read(dir, uuid_a, &got, &got_bytes, &partial, why, sizeof why) == 0 && partial == 0,
          "read back legacy complete snapshot");
    CHECK(got && got_bytes == sizeof payload && memcmp(got, payload, sizeof payload) == 0, "payload round-trips");
    free(got);
    got = NULL;
    CHECK(nvk_driver_cache_read(dir, uuid_b, &got, &got_bytes, NULL, why, sizeof why) == 1 && !got && !got_bytes,
          "other UUID sees no cache (not an error)");

    // 覆盖写：第二次内容生效。
    uint8_t payload2[300];
    memset(payload2, 0xA5, sizeof payload2);
    CHECK(nvk_driver_cache_write(dir, uuid_a, payload2, sizeof payload2, 0, why, sizeof why) == 0, "overwrite");
    CHECK(nvk_driver_cache_read(dir, uuid_a, &got, &got_bytes, NULL, why, sizeof why) == 0, "read overwrite");
    CHECK(got && got_bytes == sizeof payload2 && !memcmp(got, payload2, sizeof payload2), "overwrite content wins");
    free(got);

    // 路径：<dir>/<uuid>-v1.bin，头 48 字节 + 负载。
    char path[600];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    CHECK(file_size(path) == (long)(48 + sizeof payload2), "file layout is 48-byte header + payload");

    // 损坏：改一个负载字节 → SHA 不符。
    uint8_t *raw = (uint8_t *)malloc((size_t)file_size(path));
    FILE *f = fopen(path, "rb");
    size_t raw_bytes = f ? fread(raw, 1, (size_t)file_size(path), f) : 0;
    if (f) fclose(f);
    CHECK(raw_bytes == (size_t)file_size(path), "read raw file");
    uint8_t expected_digest[32];
    memcpy(expected_digest, raw + 16, sizeof expected_digest);
    CHECK(nvk_driver_cache_matches(dir, uuid_a, sizeof payload2, expected_digest), "match trusted complete snapshot");
    CHECK(!nvk_driver_cache_matches(dir, uuid_b, sizeof payload2, expected_digest), "cannot match missing other UUID");
    raw[raw_bytes - 1] ^= 0xFF;
    CHECK(write_raw(path, raw, raw_bytes) == 0, "write corrupt payload");
    CHECK(!nvk_driver_cache_matches(dir, uuid_a, sizeof payload2, expected_digest), "matching header cannot prove damaged payload");
    got = NULL;
    CHECK(nvk_driver_cache_read(dir, uuid_a, &got, &got_bytes, NULL, why, sizeof why) < 0 && !got, "corrupt payload rejected");

    // 损坏：magic。
    raw[raw_bytes - 1] ^= 0xFF;
    raw[0] ^= 0x80;
    CHECK(write_raw(path, raw, raw_bytes) == 0, "write bad magic");
    CHECK(nvk_driver_cache_read(dir, uuid_a, &got, &got_bytes, NULL, why, sizeof why) < 0, "bad magic rejected");

    // 损坏：版本。
    raw[0] ^= 0x80;
    raw[4] = 2;
    CHECK(write_raw(path, raw, raw_bytes) == 0, "write bad version");
    CHECK(nvk_driver_cache_read(dir, uuid_a, &got, &got_bytes, NULL, why, sizeof why) < 0, "bad version rejected");

    // 损坏：声明的 payload 长度与文件不符。
    raw[4] = 1;
    raw[8] = 0xFF;
    CHECK(write_raw(path, raw, raw_bytes) == 0, "write bad length");
    CHECK(nvk_driver_cache_read(dir, uuid_a, &got, &got_bytes, NULL, why, sizeof why) < 0, "bad length rejected");

    // 短文件（只剩头）。
    CHECK(write_raw(path, raw, 48) == 0, "write short file");
    CHECK(!nvk_driver_cache_matches(dir, uuid_a, sizeof payload2, expected_digest), "cannot match truncated snapshot");
    CHECK(nvk_driver_cache_read(dir, uuid_a, &got, &got_bytes, NULL, why, sizeof why) < 0, "short file rejected");

    // 空/超限写拒绝。
    CHECK(nvk_driver_cache_write(dir, uuid_a, payload, 0, 0, why, sizeof why) < 0, "empty cache rejected");
    CHECK(nvk_driver_cache_write(dir, uuid_a, payload, NVK_DRIVER_CACHE_MAX + 1u, 0, why, sizeof why) < 0, "oversized cache rejected");
    // 本机上限（#3213）：开关给值就用它（不超硬上限 512 MiB）；不给按物理内存 1/32，夹在 64～512 MiB
    CHECK(nvk_driver_cache_limit_of(64) == (64u << 20), "limit flag 64 MiB");
    CHECK(nvk_driver_cache_limit_of(4096) == (512u << 20), "limit flag clamps to the 512 MiB file cap");
    {
        const uint64_t ram = (uint64_t)sysconf(_SC_PHYS_PAGES) * (uint64_t)sysconf(_SC_PAGESIZE);
        const uint64_t want = ram / 32 < (64u << 20) ? (64u << 20) : ram / 32 > (512u << 20) ? (512u << 20) : ram / 32;
        CHECK(nvk_driver_cache_limit_of(0) == want, "limit by RAM = clamp(RAM / 32, 64 MiB, 512 MiB)");
    }

    // 只改部分标志（不改 payload）：读端不得误认证完整快照。
    CHECK(nvk_driver_cache_write(dir, uuid_a, payload2, sizeof payload2, 1, why, sizeof why) == 0, "write partial");
    CHECK(!nvk_driver_cache_matches(dir, uuid_a, sizeof payload2, expected_digest), "cannot match partial form of the same payload");
    CHECK(nvk_driver_cache_read(dir, uuid_a, &got, &got_bytes, &partial, why, sizeof why) == 0 &&
          partial == 1 && got_bytes == sizeof payload2 && !memcmp(got, payload2, got_bytes), "read partial");
    free(got);
    f = fopen(path, "rb");
    CHECK(f && fread(raw, 1, raw_bytes, f) == raw_bytes, "read raw partial");
    if (f) fclose(f);
    raw[7] ^= 0x80;  // high bit of the little-endian version
    CHECK(write_raw(path, raw, raw_bytes) == 0, "clear partial bit");
    CHECK(nvk_driver_cache_read(dir, uuid_a, &got, &got_bytes, &partial, why, sizeof why) < 0 && !got,
          "partial flag damage cannot look complete");
    CHECK(nvk_driver_cache_write(dir, uuid_a, payload2, sizeof payload2, 0, why, sizeof why) == 0 &&
          nvk_driver_cache_read(dir, uuid_a, &got, &got_bytes, &partial, why, sizeof why) == 0 && !partial,
          "complete snapshot can replace same-sized partial payload");
    free(got);
    free(raw);
    {   // 清旧标识。期望值按造的文件手算：keep = A（payload2，驱动头 = 0xA5×32）。
        //   B：另一标识、同驱动头（同驱动别的缓存域，#LibPack 开↔关 / 健壮档位）→ 留；
        //   C：另一标识、驱动头里 deviceID / pipelineCacheUUID 不同（换了驱动）→ 删；
        //   v0：别的文件格式版本 → 删；D：本版名字、内容坏（判不出驱动）→ 留。删 2 个，字节 = C 文件大小 + 3
        char pb[600], pc[600], pd[600], pv0[600], other[16][600];
        uint8_t uuid_c[16], uuid_d[16], drv_y[300];
        uuid_fill(uuid_c, 77);
        uuid_fill(uuid_d, 131);
        memcpy(drv_y, payload2, sizeof drv_y);
        drv_y[12] ^= 1;   // deviceID 变
        drv_y[20] ^= 1;   // pipelineCacheUUID 变
        CHECK(nvk_driver_cache_write(dir, uuid_b, payload2, sizeof payload2, 0, why, sizeof why) == 0, "prune: write b");
        CHECK(nvk_driver_cache_write(dir, uuid_c, drv_y, sizeof drv_y, 0, why, sizeof why) == 0, "prune: write c");
        CHECK(nvk_driver_cache_name(uuid_b, name) == 0, "prune: name b");
        snprintf(pb, sizeof pb, "%s/%s", dir, name);
        CHECK(nvk_driver_cache_name(uuid_c, name) == 0, "prune: name c");
        snprintf(pc, sizeof pc, "%s/%s", dir, name);
        CHECK(nvk_driver_cache_name(uuid_d, name) == 0, "prune: name d");
        snprintf(pd, sizeof pd, "%s/%s", dir, name);
        CHECK(write_raw(pd, "bad", 3) == 0, "prune: write corrupt d");
        const long size_b = file_size(pb), size_c = file_size(pc);
        snprintf(pv0, sizeof pv0, "%s/0123456789abcdef0123456789abcdef-v0.bin", dir);
        CHECK(write_raw(pv0, "old", 3) == 0, "prune: write v0");
        const char *keep_names[] = {
            "programs-v6.bin",                                     // 别的缓存
            "diag_spv_ea553ae2a17fd237_249788.spv",                // 诊断落盘
            "0123456789ABCDEF0123456789abcdef-v1.bin",             // 大写：不是我们写的名字
            "0123456789abcdef0123456789abcde-v1.bin",              // 31 位
            "0123456789abcdef0123456789abcdef-v1.bin.tmp.42",      // 写到一半的临时文件
            "0123456789abcdef0123456789abcdef-v.bin",              // 没有版本号
            "0123456789abcdef0123456789abcdef-v1.bin.bak",
        };
        const int nk = (int)(sizeof keep_names / sizeof keep_names[0]);
        for (int i = 0; i < nk; i++) {
            snprintf(other[i], sizeof other[i], "%s/%s", dir, keep_names[i]);
            CHECK(write_raw(other[i], "x", 1) == 0, "prune: write other");
        }
        char subdir[600], link[600];
        snprintf(subdir, sizeof subdir, "%s/fedcba9876543210fedcba9876543210-v1.bin", dir);   // 名字对、是目录：不删
        CHECK(mkdir(subdir, 0700) == 0, "prune: mkdir lookalike");
        snprintf(link, sizeof link, "%s/00000000000000000000000000000000-v0.bin", dir);      // 名字对、是链接：不删
        CHECK(symlink(pc, link) == 0, "prune: symlink lookalike");
        uint8_t uuid_none[16];
        uuid_fill(uuid_none, 200);
        CHECK(nvk_driver_cache_prune(dir, uuid_none, NULL) == -1 && file_size(pc) == size_c && file_size(pv0) == 3,
              "prune without a readable current file deletes nothing");
        uint64_t freed = 0;
        const int n = nvk_driver_cache_prune(dir, uuid_a, &freed);
        CHECK(n == 2, "prune removes exactly the other-driver file and the old format version");
        CHECK(freed == (uint64_t)size_c + 3u, "prune reports freed bytes");
        CHECK(access(pc, F_OK) != 0 && errno == ENOENT, "prune: other-driver file gone");
        CHECK(access(pv0, F_OK) != 0, "prune: old version gone");
        CHECK(file_size(pb) == size_b, "prune keeps the same driver's other cache domain");
        CHECK(nvk_driver_cache_read(dir, uuid_b, &got, &got_bytes, &partial, why, sizeof why) == 0 &&
              got_bytes == sizeof payload2 && !memcmp(got, payload2, got_bytes), "kept domain file still reads back intact");
        free(got);
        CHECK(file_size(pd) == 3, "prune keeps a current-format file it cannot attribute");
        CHECK(nvk_driver_cache_read(dir, uuid_a, &got, &got_bytes, &partial, why, sizeof why) == 0 &&
              got_bytes == sizeof payload2 && !memcmp(got, payload2, got_bytes), "prune keeps the current cache intact");
        free(got);
        for (int i = 0; i < nk; i++) CHECK(file_size(other[i]) == 1, "prune leaves unrelated files");
        struct stat st;
        CHECK(stat(subdir, &st) == 0 && S_ISDIR(st.st_mode), "prune leaves directories");
        CHECK(lstat(link, &st) == 0 && S_ISLNK(st.st_mode), "prune leaves symlinks");
        CHECK(nvk_driver_cache_prune(dir, uuid_a, NULL) == 0, "second prune finds nothing");
        char missing[600];
        snprintf(missing, sizeof missing, "%s/nope", dir);
        CHECK(nvk_driver_cache_prune(missing, uuid_a, NULL) == -1, "prune on missing dir fails");
        unlink(pb); unlink(pd);
        for (int i = 0; i < nk; i++) unlink(other[i]);
        unlink(link);
        rmdir(subdir);
    }
    unlink(path);
    rmdir(dir);
    if (fails) { printf("driver cache test: %d FAILED\n", fails); return 1; }
    printf("driver cache test: ok (round-trip, isolation, corruption, atomic overwrite, prune)\n");
    return 0;
}
