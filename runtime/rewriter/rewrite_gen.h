// 改写语义代数（fixups.tsv 表头「# REWRITE_GEN<TAB>N」，改写器写、装载器读；没有这一行 = 代数 1）。
//   REWRITE_ABI 管「产物怎么装」（栈约定，换了旧包就装不了）；代数管「游戏代码按哪一版语义改」：语义改了、旧产物在某些 CPU 上会错，就升代数，
//   并在下面给出旧代数 → 新代数的「装载时原地补改」（安卓 android/native/module.c 起局时在私有可写拷贝上做，包文件不动）；
//   原地补不了的情形装载器报明原因、拒装（回电脑端重出）。升代数必须同时：改 S2A_REWRITE_GEN、加一步补改、加单测。
//   代数 1：12-06 以前的改写器。
//   代数 2：cbd5654fb 指针认证去密钥（#2542 / #2612）：签名 / 认证 / 去签名指令改成不依赖宿主密钥的确定性语义。
//     代数 1 的产物在有 FEAT_FPAC 的 CPU（天玑 9500 等）上认证失败即 SIGILL（D-F9JD），在 ARMv8.2 上 retab 等是未分配编码。
//     1 → 2 原地补改：代码段 [头, TEXT_END) 与两个补丁岛逐字做 s2a_pac_word（同改写器 pac_strip：分析前、逐字、等长、原地）。
//     补丁岛也要做：代数 1 的改写器把落在改写点上的原指令（含 pacibsp 等）原样搬进岛。
//     实测（一款大型 3D 游戏的 main / subsdk0 / sdk，同一份原件 cbd5654fb^ 与 cbd5654fb 各改一遍）：旧产物补改后与新产物逐字节相同
//     （sdk 关 S2A_SDK_ADDR_CUT 比；开着时只差新改写器多装的 aregion 诊断门，单测 android/tests/rewrite_gen_test.c）。
//     补不了：ldraa / ldrab 偏移超出单条普通取数（s2a_pac_word 回 2，新改写器要进补丁岛）——手机上没有原件、不能加岛，拒装。
#pragma once
#include <stddef.h>
#include <stdint.h>

#define S2A_REWRITE_GEN 2

// 一个字 → 0 不是指针认证指令；1 *nw 为等长替换字（*kind 是统计名）；2 ldraa / ldrab 单条普通取数表达不了（要补丁岛）。
// 改写器 pac_strip / scan 与装载器补改共用这一份，判据只有一处。
static inline int s2a_pac_word(uint32_t w, uint32_t *nw, const char **kind) {
    const uint32_t nop = 0xd503201fu;
    if ((w & 0xfffff01fu) == 0xd503201fu) {   // 提示空间 hint #imm：7 xpaclri、8/10 pacia1716/pacib1716、12/14 autia1716/autib1716、24–31 paciaz…autibsp
        unsigned imm = (w >> 5) & 0x7f;
        if (imm == 7 || imm == 8 || imm == 10 || imm == 12 || imm == 14 || (imm >= 24 && imm <= 31)) {
            *nw = nop; *kind = "pac_hint"; return 1;
        }
        return 0;
    }
    if ((w & 0xffff0000u) == 0xdac10000u) {   // 数据处理（单源）64 位 opcode2 = 1：0–7 pacia…autdb（Rn 任意）、8–15 paciza…autdzb、16/17 xpaci/xpacd（Rn = 31）
        unsigned op = (w >> 10) & 0x3f;
        if (op < 8 || (op < 18 && ((w >> 5) & 31) == 31)) {
            *nw = nop; *kind = op < 16 ? "pac_sign_auth" : "pac_xpac"; return 1;
        }
        return 0;
    }
    if ((w & 0xfffffbffu) == 0xd65f0bffu) { *nw = 0xd65f03c0u; *kind = "pac_ret"; return 1; }   // retaa / retab → ret
    if ((w & 0xfffff81fu) == 0xd61f081fu || (w & 0xfffff800u) == 0xd71f0800u) {   // braaz / brabz、braa / brab → br Xn
        *nw = 0xd61f0000u | (w & 0x3e0u); *kind = "pac_br"; return 1;
    }
    if ((w & 0xfffff81fu) == 0xd63f081fu || (w & 0xfffff800u) == 0xd73f0800u) {   // blraaz / blrabz、blraa / blrab → blr Xn
        *nw = 0xd63f0000u | (w & 0x3e0u); *kind = "pac_blr"; return 1;
    }
    if ((w & 0xff200400u) == 0xf8200400u) {   // ldraa / ldrab Xt, [Xn, #simm10 × 8]{!}：M = bit 23，S = bit 22，imm9 = [20:12]，W = bit 11
        int off = (int)(((w >> 12) & 0x1ff) | ((w >> 22) & 1) << 9);
        off = (off & 0x200 ? off - 0x400 : off) * 8;
        uint32_t nt = w & 0x3ffu;   // Rn、Rt 原位
        *kind = "pac_ldr";
        if (!(w & 0x800u) && off >= 0) *nw = 0xf9400000u | ((uint32_t)off / 8) << 10 | nt;               // ldr Xt, [Xn, #off]（无符号缩放立即数，0–4088）
        else if (!(w & 0x800u) && off >= -256) *nw = 0xf8400000u | ((uint32_t)off & 511) << 12 | nt;    // ldur Xt, [Xn, #off]
        else if ((w & 0x800u) && off >= -256 && off <= 255) *nw = 0xf8400c00u | ((uint32_t)off & 511) << 12 | nt;   // ldr Xt, [Xn, #off]!（前变址）
        else { *kind = "pac_ldr_site"; return 2; }
        return 1;
    }
    return 0;
}

// 1 → 2 原地补改一段（4 字节对齐的小端字）：nro_hdr 非 0 时 [4, 0x80) 是 NRO 头（数据，同改写器 pac_strip）。
// 回补不了的字数（ldra 要补丁岛）；*changed 累加改了的字数。
static inline size_t s2a_rewrite_gen2_span(uint8_t *p, size_t len, int nro_hdr, size_t *changed) {
    size_t stuck = 0;
    for (size_t i = 0; i + 4 <= len; i += 4) {
        if (nro_hdr && i >= 4 && i < 0x80) continue;
        uint32_t w = (uint32_t)p[i] | (uint32_t)p[i + 1] << 8 | (uint32_t)p[i + 2] << 16 | (uint32_t)p[i + 3] << 24, nw;
        const char *kind;
        int r = s2a_pac_word(w, &nw, &kind);
        if (r == 2) { stuck++; continue; }
        if (r != 1 || nw == w) continue;
        p[i] = (uint8_t)nw; p[i + 1] = (uint8_t)(nw >> 8); p[i + 2] = (uint8_t)(nw >> 16); p[i + 3] = (uint8_t)(nw >> 24);
        (*changed)++;
    }
    return stuck;
}
