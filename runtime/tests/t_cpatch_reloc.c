// 社区补丁数据写入碰重定位槽（runtime/src/cpatch.c s2a_cpatch_data_writes；D-SV9B 12-18）：手工模块，动态表三类重定位各指一个 / 几个槽，
//   补丁一份同时写重定位槽（NOP 1F2003D5，原值 = 文件里的加数）和普通数据字节，按「装载（重定位前）→ 重定位 → 运行中开 / 关模板」走一遍。
// 期望（手算，原游戏语义：补丁打在文件映像上、rtld 随后按重定位改写槽，槽里的字节补丁写了也白写）：
//   ① 重定位前 mode 0 核过（0）、mode 1：槽 0x3000 仍是加数 0x1234、普通字节 0x3010 = 0xAA
//   ② 重定位后（槽 = 基址 + 0x1234）mode 0 仍核过、mode 2 / mode 1 槽都不动（旧代码 mode 0 原值不符 = -1，mode 1 把槽低 4 字节写成 d503201f = 崩溃形状）
//   ③ RELR 起点槽 0x3020 与位图第 1 位（0x3028）、JMPREL 槽 0x3040 同样不写；位图没标的 0x3030 照常写
//   ④ 普通字节原值不符照旧 -1（不放宽非重定位字节的校验）
#include "../src/native.h"
#include <sys/mman.h>
#include "s2a_t_result.h"
int s2a_cpatch_data_writes(module_t *m, const char *spec, int mode);
static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("✗ "); printf(__VA_ARGS__); printf("\n"); } } while (0)
static uint64_t rd64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }

int main(void) {
    module_t m; memset(&m, 0, sizeof m); snprintf(m.name, sizeof m.name, "main");
    m.size = 0x8000; m.base = mmap(NULL, m.size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    m.key_page_off = 0x4000; m.key_page_size = 0x4000;
    Elf64_Dyn *d = (Elf64_Dyn *)(m.base + 0x100);
    d[0] = (Elf64_Dyn){7, {0x200}};  d[1] = (Elf64_Dyn){8, {24}};     // DT_RELA / DT_RELASZ：一项
    d[2] = (Elf64_Dyn){23, {0x240}}; d[3] = (Elf64_Dyn){2, {24}};     // DT_JMPREL / DT_PLTRELSZ：一项
    d[4] = (Elf64_Dyn){36, {0x280}}; d[5] = (Elf64_Dyn){35, {16}};    // DT_RELR / DT_RELRSZ：起点 + 位图
    m.dyn = d;
    Elf64_Rela *ra = (Elf64_Rela *)(m.base + 0x200); ra[0] = (Elf64_Rela){0x3000, 1027, 0x1234};        // R_AARCH64_RELATIVE
    Elf64_Rela *rj = (Elf64_Rela *)(m.base + 0x240); rj[0] = (Elf64_Rela){0x3040, (1ull << 32) | 1026, 0}; // R_AARCH64_JUMP_SLOT
    uint64_t *rr = (uint64_t *)(m.base + 0x280); rr[0] = 0x3020; rr[1] = (1u << 1) | 1;   // 0x3020；位图第 1 位 = 0x3028，0x3030 不在
    uint64_t add = 0x1234; memcpy(m.base + 0x3000, &add, 8);   // 文件映像：RELATIVE 槽原位是加数
    m.base[0x3010] = 0x55; m.base[0x3030] = 0x66;
    const char *spec = "3000:34120000:1F2003D5 3010:55:AA 3020:00000000:1F2003D5 3028:00000000:1F2003D5 3030:66:BB 3040:00000000:1F2003D5";

    // ① 装载：重定位之前
    CHECK(s2a_cpatch_data_writes(&m, spec, 0) == 0, "① 重定位前 mode 0 应核过");
    CHECK(s2a_cpatch_data_writes(&m, spec, 1) == 0, "① mode 1 应成功");
    CHECK(rd64(m.base + 0x3000) == 0x1234, "① RELATIVE 槽不该写，读到 %#llx", (unsigned long long)rd64(m.base + 0x3000));
    CHECK(m.base[0x3010] == 0xAA && m.base[0x3030] == 0xBB, "① 普通字节应写成 AA / BB，读到 %02x / %02x", m.base[0x3010], m.base[0x3030]);

    // 重定位（同 loader.c relocate）：RELATIVE 槽 = 基址 + 加数，RELR 槽 += 基址，JUMP_SLOT 绑一个地址
    uint64_t slot = (uint64_t)m.base + 0x1234, r20 = (uint64_t)m.base, jt = 0x7000001000ull;
    memcpy(m.base + 0x3000, &slot, 8); memcpy(m.base + 0x3020, &r20, 8); memcpy(m.base + 0x3028, &r20, 8); memcpy(m.base + 0x3040, &jt, 8);

    // ② 运行中关模板（写回原值）再开模板
    CHECK(s2a_cpatch_data_writes(&m, spec, 0) == -1, "② 普通字节已是新值（AA），mode 0 应按原值不符报 -1");
    CHECK(s2a_cpatch_data_writes(&m, spec, 2) == 0, "② mode 2 应成功");
    CHECK(rd64(m.base + 0x3000) == slot, "② 写回原值后 RELATIVE 槽应仍是 %#llx，读到 %#llx", (unsigned long long)slot, (unsigned long long)rd64(m.base + 0x3000));
    CHECK(m.base[0x3010] == 0x55 && m.base[0x3030] == 0x66, "② 普通字节应写回 55 / 66");
    CHECK(s2a_cpatch_data_writes(&m, spec, 0) == 0, "② 重定位后 mode 0 应核过（槽字节归重定位、不核原值）");
    CHECK(s2a_cpatch_data_writes(&m, spec, 1) == 0, "② mode 1 应成功");
    CHECK(rd64(m.base + 0x3000) == slot, "② 开模板后 RELATIVE 槽应仍是 %#llx，读到 %#llx（低 4 字节 %#x）", (unsigned long long)slot, (unsigned long long)rd64(m.base + 0x3000), rd32(m.base + 0x3000));

    // ③ RELR / JMPREL
    CHECK(rd64(m.base + 0x3020) == r20 && rd64(m.base + 0x3028) == r20, "③ RELR 两槽不该写");
    CHECK(rd64(m.base + 0x3040) == jt, "③ JUMP_SLOT 槽不该写");
    CHECK(m.base[0x3030] == 0xBB, "③ 位图没标的 0x3030 应照常写成 BB，读到 %02x", m.base[0x3030]);

    // ④ 普通字节原值不符：照旧拒
    m.base[0x3010] = 0x77;
    CHECK(s2a_cpatch_data_writes(&m, "3010:55:AA", 0) == -1, "④ 普通字节原值不符应 -1");

    return S2A_T_RESULT("t_cpatch_reloc", fails);
}
