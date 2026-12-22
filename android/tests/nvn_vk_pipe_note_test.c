// nvn_vk_pipe_note.h（建图形管线致命注记里的管线状态摘要）单测：期望串全部手写，不跑被测实现求。
//   ① 典型：槽 0 开混合、槽 2 不开、深度格式、两个顶点属性、片元 3 个特化常量
//   ② 全零描述：各列表写「-」
//   ③ cap 小于全文：有界截断、以 0 结尾、返回已写字节数
//   ④ blend_en 位开在没有格式的槽上：不写那个槽
//   ⑤ 最坏长度（8 槽全开混合、32 个属性、各字段取最大位宽）+ 注记前缀（kind + 5 阶段键 + plc/fb 约 120 字节）< 640（S2A_FATAL_NOTE_LEN）
#include <stdio.h>
#include <string.h>
#include "nvn_vk_pipe_note.h"

static int bad;
static void eqs(const char *what, const char *want, const char *got) {
    if (strcmp(want, got)) { fprintf(stderr, "FAIL %s：期望「%s」读到「%s」\n", what, want, got); bad = 1; }
    else printf("✓ %s\n", what);
}
static void equ(const char *what, size_t want, size_t got) {
    if (want != got) { fprintf(stderr, "FAIL %s：期望 %zu 读到 %zu\n", what, want, got); bad = 1; }
    else printf("✓ %s\n", what);
}

int main(void) {
    char b[640];
    nvn_gpu_pipe_desc d;
    memset(&d, 0, sizeof d);
    d.prim = 4; d.samples = 1;
    d.cfmt[0] = 0x25; d.cfmt[2] = 0x3a;
    d.color.blend_en = 1u; d.color.logic_op = 3;
    d.blend[0].src_rgb = 6; d.blend[0].dst_rgb = 7; d.blend[0].eq_rgb = 1;
    d.blend[0].src_a = 2; d.blend[0].dst_a = 3; d.blend[0].eq_a = 1;
    d.dfmt = 0x46;
    d.attr[0].fmt = 0x2a; d.attr[5].fmt = 0x25;
    d.st[1].nspec = 3;
    d.late_depth = 1;
    const char *want1 = "st prim=4 ms=1 c=0:25b6.7.1/2.3.1,2:3a lo=3 z=46/0 va=2:2a,25 sp=0/3/0/0/0 ld=1 rd=0";
    size_t n = nvk_pipe_state_note(b, sizeof b, &d);
    eqs("① 典型状态", want1, b);
    equ("① 返回字节数", strlen(want1), n);

    nvn_gpu_pipe_desc z;
    memset(&z, 0, sizeof z);
    nvk_pipe_state_note(b, sizeof b, &z);
    eqs("② 全零描述", "st prim=0 ms=0 c=- lo=0 z=0/0 va=0:- sp=0/0/0/0/0 ld=0 rd=0", b);

    char s[20];
    memset(s, 'x', sizeof s);
    n = nvk_pipe_state_note(s, sizeof s, &d);
    eqs("③ 截断到 cap-1 并以 0 结尾", "st prim=4 ms=1 c=0:", s);
    equ("③ 截断时返回已写字节数", 19, n);

    nvn_gpu_pipe_desc e = d;
    e.color.blend_en = 0x3u;   // 槽 1 没格式
    nvk_pipe_state_note(b, sizeof b, &e);
    eqs("④ 没格式的槽开混合位也不写", want1, b);

    nvn_gpu_pipe_desc w;
    memset(&w, 0xff, sizeof w);   // 位段都取满位宽；st[].sh 等指针本函数不读
    for (int i = 0; i < 5; ++i) w.st[i].nspec = NVN_GPU_SPEC_MAX;
    n = nvk_pipe_state_note(b, sizeof b, &w);
    printf("   最坏状态摘要 %zu 字节\n", n);
    equ("⑤ 最坏长度 + 注记前缀 120 字节放得下（< 640）", 1, n + 120 < 640 && n + 1 < sizeof b);
    if (bad) return 1;
    printf("全部通过\n");
    return 0;
}
