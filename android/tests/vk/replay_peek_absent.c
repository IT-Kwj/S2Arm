// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 只链回放核一部分（rp_draw.c，不链 rp_exec.c / rp_pass.c）的独立夹具用：首遇推演（rp_peek.inc）引用的五个外部函数。
// 计算首遇也触发推演（rp_dispatch → rp_peek_on_claim）之后，推演整条被链进这类夹具；夹具里推演不开（pk_on 要的首遇层不在），
//   这几个不该被调到。调到就是夹具的前提变了：当场报出来、退出，不静默。产品代码对它们是强引用，真构建漏链照样链接失败。
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "rp_exec.h"

static void absent(const char *fn) {
    fprintf(stderr, "【红】夹具没链 %s 的实现（replay_peek_absent.c），却走到了首遇推演：夹具前提变了\n", fn);
    abort();
}
uint64_t rp_frame(void) { absent("rp_frame"); return 0; }
void rp_pass_peek_init(struct rp_pass_peek *k) { (void)k; absent("rp_pass_peek_init"); }
int rp_pass_peek_set_rt(struct rp_pass_peek *k, const p_set_rt *r) { (void)k; (void)r; absent("rp_pass_peek_set_rt"); return 0; }
void rp_pass_peek_end(struct rp_pass_peek *k, int ds_cleared) { (void)k; (void)ds_cleared; absent("rp_pass_peek_end"); }
int rp_pass_peek_draw(struct rp_pass_peek *k, uint32_t color_write_mask, int uses_ds, const void *rec, uint32_t chmask, uint8_t *colors, int *ds_att) {
    (void)k; (void)color_write_mask; (void)uses_ds; (void)rec; (void)chmask; (void)colors; (void)ds_att; absent("rp_pass_peek_draw"); return 0;
}
