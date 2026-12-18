// SPDX-License-Identifier: Apache-2.0
// 按程序键导出 SPIR-V（nvn_vk_spv_dump.h，诊断开关 nvk_spv_dump）：期望全部手写——
//   ① 键表解析：16 位十六进制（大小写都认）收下，空行 / # 行跳过，长度不对 / 非十六进制的行记坏行不收；超过上限截断
//   ② 开 + 点名键：写 <诊断>/spv_dump/<键>.<阶段>.<变体>.spv，字节与传入一致；同名再来不重写（内容保持第一份）
//   ③ 没点名的键、空代码：不写
//   ④ 关：不建 spv_dump 目录、不写；开关只读一次（之后调用不再问平台）
//   ⑤ 开但键表不在：打一行红、点名键表路径，之后不导
#include "nvn_vk_spv_dump.h"
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_flag, g_flag_reads, g_reds;
static char g_diag[256], g_last_red[800];
int nvn_plat_flag(const char *name, int dflt) { if (!strcmp(name, "nvk_spv_dump")) { g_flag_reads++; return g_flag; } return dflt; }
const char *nvn_plat_dir(int which) { return which == NVN_PLAT_DIR_DIAG && g_diag[0] ? g_diag : NULL; }
void nvn_plat_log(int level, const char *cls, const char *text) {
    (void)cls; if (level == NVN_PLAT_LOG_RED) { g_reds++; snprintf(g_last_red, sizeof g_last_red, "%s", text); }
}

static int fails;
static void ck(const char *what, long long got, long long want) {
    if (got != want) { fprintf(stderr, "FAIL %s：得 %lld，期望 %lld\n", what, got, want); fails++; }
}
static void reset(int flag, const char *keys) {
    atomic_store(&g_spv_dump.state, 0); g_spv_dump.n = 0; g_flag = flag; g_flag_reads = 0; g_reds = 0; g_last_red[0] = 0;
    char p[400]; snprintf(p, sizeof p, "%s/spv_dump_keys.txt", g_diag); unlink(p);
    if (keys) { FILE *f = fopen(p, "wb"); fputs(keys, f); fclose(f); }
}
static long file_size(const char *name) {
    char p[600]; snprintf(p, sizeof p, "%s/spv_dump/%s", g_diag, name);
    struct stat st; return stat(p, &st) ? -1 : (long)st.st_size;
}
static int file_first_word(const char *name) {
    char p[600]; snprintf(p, sizeof p, "%s/spv_dump/%s", g_diag, name);
    FILE *f = fopen(p, "rb"); unsigned v = 0; if (f) { if (fread(&v, 4, 1, f) != 1) v = 0; fclose(f); } return (int)v;
}
static int count_dumped(void) {
    char p[400]; snprintf(p, sizeof p, "%s/spv_dump", g_diag);
    DIR *d = opendir(p); int n = 0; struct dirent *e;
    if (!d) return -1;
    while ((e = readdir(d))) if (e->d_name[0] != '.') n++;
    closedir(d); return n;
}

int main(void) {
    // ① 解析
    uint64_t k[4]; int bad = -1;
    int n = nvk_spv_dump_parse(" 15d4e0aa3e43319c \n# 注释\n\n90C7DE8D352A1650\r\nzz\n0123\n15d4e0aa3e43319cff\n", k, 4, &bad);
    ck("① 收下键数", n, 2); ck("① 坏行数（zz / 0123 / 18 位）", bad, 3);
    ck("① 第 1 个键", k[0] == 0x15d4e0aa3e43319cull, 1); ck("① 第 2 个键（大写）", k[1] == 0x90c7de8d352a1650ull, 1);
    n = nvk_spv_dump_parse("0000000000000001\n0000000000000002\n0000000000000003", k, 2, &bad);
    ck("① 上限 2 截断", n, 2); ck("① 末行无换行也认、截断不算坏行", bad, 0);

    char tmpl[] = "/tmp/spvdump_XXXXXX";
    if (!mkdtemp(tmpl)) { perror("mkdtemp"); return 2; }
    snprintf(g_diag, sizeof g_diag, "%s", tmpl);
    const uint8_t ka[8] = {0x15, 0xd4, 0xe0, 0xaa, 0x3e, 0x43, 0x31, 0x9c}, kb[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    const uint32_t code1[3] = {0x07230203u, 0x00010000u, 7}, code2[3] = {0x11111111u, 0, 0};

    // ④ 关
    reset(0, "15d4e0aa3e43319c\n");
    ck("④ 关：不写", nvk_spv_dump(ka, 0, "base", code1, sizeof code1), 0);
    ck("④ 关：再调", nvk_spv_dump(ka, 0, "base", code1, sizeof code1), 0);
    ck("④ 关：不建目录", count_dumped(), -1);
    ck("④ 开关只读一次", g_flag_reads, 1);

    // ⑤ 开但键表不在
    reset(1, NULL);
    ck("⑤ 无键表：不写", nvk_spv_dump(ka, 0, "base", code1, sizeof code1), 0);
    ck("⑤ 打一行红", g_reds, 1);
    ck("⑤ 红行点名键表路径", strstr(g_last_red, "spv_dump_keys.txt") != NULL, 1);
    nvk_spv_dump(ka, 0, "base", code1, sizeof code1);
    ck("⑤ 之后不再读开关、不再报", g_flag_reads * 10 + g_reds, 11);

    // ② ③ 开 + 点名
    reset(1, "# 致命行 vs=\n15D4E0AA3E43319C\n");
    ck("② 点名键：写了", nvk_spv_dump(ka, 0, "base", code1, sizeof code1), 1);
    ck("② 文件名 <键>.vs.base.spv、字节数", file_size("15d4e0aa3e43319c.vs.base.spv"), 12);
    ck("② 内容首字 = SPIR-V 魔数", file_first_word("15d4e0aa3e43319c.vs.base.spv"), 0x07230203);
    ck("② 同名再来：不写", nvk_spv_dump(ka, 0, "base", code2, sizeof code2), 0);
    ck("② 同名再来：内容仍是第一份", file_first_word("15d4e0aa3e43319c.vs.base.spv"), 0x07230203);
    ck("② 变体另成一份", nvk_spv_dump(ka, 1, "latedepth", code2, sizeof code2), 1);
    ck("② 阶段 5 叫 cs", nvk_spv_dump(ka, 5, "half_store", code1, sizeof code1), 1);
    ck("② cs 文件在", file_size("15d4e0aa3e43319c.cs.half_store.spv"), 12);
    ck("③ 没点名的键：不写", nvk_spv_dump(kb, 0, "base", code1, sizeof code1), 0);
    ck("③ 空代码：不写", nvk_spv_dump(ka, 2, "base", code1, 0), 0);
    ck("②③ 目录里恰好 3 个文件", count_dumped(), 3);
    ck("②③ 没有红行", g_reds, 0);

    char cmd[400]; snprintf(cmd, sizeof cmd, "rm -rf '%s'", g_diag); if (system(cmd)) {}
    printf("nvn_vk_spv_dump: %s\n", fails ? "FAIL" : "all checks passed");
    return fails ? 1 : 0;
}
