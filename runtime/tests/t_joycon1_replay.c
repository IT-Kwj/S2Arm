// 重播一代 Joy-Con 的真机录制（runtime/tests/fixtures/joycon1，tools/joycon1_capture 录）：没有实物也能核按键 / 摇杆 / 六轴 / 颜色。
//   期望照键面与握法手写，不由录制反推。用法：t_joycon1_replay <录制文件夹>。没有录制时只跑内建的手写小样，并写明真机部分未测。
#include "s2a_pad.h"
#include "NS2Transport.h"
#include "s2a_t_result.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks, failed;
#define CHECK(c, ...) do { checks++; int ok_ = !!(c); failed += !ok_; if (!ok_) { printf("✗ "); printf(__VA_ARGS__); putchar('\n'); } } while (0)
enum { E = 1 << 0, SO = 1 << 1, N = 1 << 2, W = 1 << 3, LS = 1 << 4, RS = 1 << 5, LB = 1 << 6, RB = 1 << 7, ZL = 1 << 8, ZR = 1 << 9, PL = 1 << 10, MI = 1 << 11, DL = 1 << 12, DU = 1 << 13, DR = 1 << 14, DD = 1 << 15 };
// 每一步：成对（竖握）该是哪颗、单支横握该是哪颗（位置：E 右 / S 下 / N 上 / W 左）
typedef struct { const char *step; uint32_t upright, sideways; } want;
static const want k_left[] = {{"up", DU, W}, {"down", DD, E}, {"left", DL, SO}, {"right", DR, N}, {"minus", MI, PL}, {"stick_press", LS, LS}, {"l", LB, 0}, {"zl", ZL, 0}, {"sl", 0, LB}, {"sr", 0, RB}};
static const want k_right[] = {{"a", E, SO}, {"b", SO, W}, {"x", N, E}, {"y", W, N}, {"plus", PL, PL}, {"stick_press", RS, LS}, {"r", RB, 0}, {"zr", ZR, 0}, {"sl", 0, LB}, {"sr", 0, RB}};
typedef struct { const char *step; int x, y; } way;   // 竖握推的方向
static const way k_way[] = {{"stick_up", 0, 1}, {"stick_down", 0, -1}, {"stick_left", -1, 0}, {"stick_right", 1, 0}};

typedef struct { int pid, mode, have_color; char step[48]; uint32_t up_seen, side_seen; int bx, by, sbx, sby, reports, skipped; double ax, ay, az; int imu; uint32_t body, keys; int steps_ok; s2a_jc1_cal cal; } replay;
static int sgn(int v) { return v > 30000 ? 1 : v < -30000 ? -1 : abs(v) < 16000 ? 0 : 9; }   // 推到底要接近满值；另一轴允许手推歪一点

static void step_done(replay *r) {
    if (!r->step[0] || !strncmp(r->step, "spi_", 4) || !strcmp(r->step, "info")) return;
    int left = r->pid == 0x2006; const want *t = left ? k_left : k_right;
    if (r->skipped) { printf("  （%s 录制时跳过，未测）\n", r->step); return; }
    if (!strncmp(r->step, "imu_", 4)) {
        if (!r->imu) { CHECK(0, "%s：没有六轴样本", r->step); return; }
        double x = r->ax / r->imu, y = r->ay / r->imu, z = r->az / r->imu, g = sqrt(x * x + y * y + z * z);
        if (strcmp(r->step, "imu_pitch") && strcmp(r->step, "imu_yaw") && strcmp(r->step, "imu_roll")) CHECK(g > .85 && g < 1.15, "%s %s：静止重力 %.2f g（应约 1）", left ? "左" : "右", r->step, g);
        // 右只的传感器 Z 轴反装（joycon_imu.m decode_imu）：键朝上时左只 +、右只 −
        if (!strcmp(r->step, "imu_face_up")) CHECK((left ? z : -z) > .8, "%s 平放键朝上：Z %.2f", left ? "左" : "右", z);
        if (!strcmp(r->step, "imu_face_down")) CHECK((left ? z : -z) < -.8, "%s 平放键朝下：Z %.2f", left ? "左" : "右", z);
        r->steps_ok++; return;
    }
    for (size_t i = 0; i < sizeof k_left / sizeof k_left[0]; i++) if (!strcmp(t[i].step, r->step)) {
        if (r->mode == 0x30) {
            CHECK(r->up_seen == t[i].upright, "%s %s 成对：期望 %x → %x", left ? "左" : "右", r->step, t[i].upright, r->up_seen);
            CHECK(r->side_seen == t[i].sideways, "%s %s 单支横握：期望 %x → %x", left ? "左" : "右", r->step, t[i].sideways, r->side_seen);
        } else CHECK(r->reports > 1, "%s %s 简单报告：没有变化", left ? "左" : "右", r->step);
        r->steps_ok++; return;
    }
    if (r->mode == 0x30) for (size_t i = 0; i < 4; i++) if (!strcmp(k_way[i].step, r->step)) {
        int x = k_way[i].x, y = k_way[i].y;
        CHECK(sgn(r->bx) == x && sgn(r->by) == y, "%s %s 成对：期望 (%d,%d) → (%d,%d)", left ? "左" : "右", r->step, x, y, r->bx, r->by);
        int sx = left ? -y : y, sy = left ? x : -x;
        CHECK(sgn(r->sbx) == sx && sgn(r->sby) == sy, "%s %s 单支横握：期望 (%d,%d) → (%d,%d)", left ? "左" : "右", r->step, sx, sy, r->sbx, r->sby);
        r->steps_ok++;
    }
}
static void step_begin(replay *r, const char *name) {
    step_done(r); snprintf(r->step, sizeof r->step, "%s", name);
    r->up_seen = r->side_seen = 0; r->bx = r->by = r->sbx = r->sby = r->reports = r->skipped = r->imu = 0; r->ax = r->ay = r->az = 0;
}
static void report(replay *r, const uint8_t *in, size_t n) {
    int left = r->pid == 0x2006; uint8_t p[64] = {0}; memcpy(p, in, n < sizeof p ? n : sizeof p);
    if (p[0] == 0x21) s2a_joycon1_cal_reply(r->pid, &r->cal, p, n);
    if (p[0] == 0x30 && n >= 12) s2a_joycon1_cal_apply(r->pid, &r->cal, p + 1);   // 宿主读到校准后也是先改写再解析（macos/joycon_imu.m）
    if (p[0] == 0x21 && n >= 26 && p[14] == 0x10 && p[15] == 0x50 && p[16] == 0x60) {
        r->body = (uint32_t)p[20] << 16 | p[21] << 8 | p[22]; r->keys = (uint32_t)p[23] << 16 | p[24] << 8 | p[25]; r->have_color = 1; return;
    }
    uint32_t b; int32_t st[4]; int side;
    if (!s2a_joycon1_decode(r->pid, p, n, &b, st, &side)) return;
    r->reports++;
    if (p[0] != 0x30 || n < 12) return;
    s2a_joycon1_pair_decode(left ? p + 1 : NULL, left ? NULL : p + 1, &b, st);
    r->up_seen |= b;
    int x = left ? st[0] : st[2], y = left ? st[1] : st[3];
    if (abs(x) + abs(y) > abs(r->bx) + abs(r->by)) { r->bx = x; r->by = y; }
    ns2_state one = {.buttons = b, .lx = st[0], .ly = st[1], .rx = st[2], .ry = st[3]};
    ns2_joycon_sideways(left ? NS2_KIND_JOYCON_L : NS2_KIND_JOYCON_R,
        (side & S2A_JC1_SIDE_SL ? (left ? NS2_SIDE_SL_L : NS2_SIDE_SL_R) : 0) | (side & S2A_JC1_SIDE_SR ? (left ? NS2_SIDE_SR_L : NS2_SIDE_SR_R) : 0), &one);
    r->side_seen |= (uint32_t)one.buttons & 0xffff;
    if (abs(one.lx) + abs(one.ly) > abs(r->sbx) + abs(r->sby)) { r->sbx = one.lx; r->sby = one.ly; }
    if (n >= 49) for (int i = 0; i < 3; i++) {
        const uint8_t *q = p + 13 + i * 12;
        r->ax += (int16_t)(q[0] | q[1] << 8) * .000244; r->ay += (int16_t)(q[2] | q[3] << 8) * .000244; r->az += (int16_t)(q[4] | q[5] << 8) * .000244; r->imu++;
    }
}
static int run(FILE *f, const char *name) {
    replay r = {0}; static char line[4096]; int magic = 0;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0; char *v = strchr(line, ' '); if (!v) continue; *v++ = 0;
        if (!strcmp(line, "#")) magic |= !strcmp(v, "joycon1-capture 1");
        else if (!strcmp(line, "pid")) r.pid = (int)strtol(v, NULL, 16);
        else if (!strcmp(line, "mode")) { step_begin(&r, ""); r.mode = (int)strtol(v, NULL, 16); }
        else if (!strcmp(line, "step")) step_begin(&r, v);
        else if (!strcmp(line, "skip")) r.skipped = 1;
        else if (!strcmp(line, "redo")) r.step[0] = 0;   // 按错重来：前面这次不算
        else if (!strcmp(line, "in")) {
            char *h = strchr(v, ' '); if (!h) continue; h++;
            uint8_t p[64] = {0}; size_t n = strlen(h) / 2; if (n > sizeof p) n = sizeof p;
            for (size_t i = 0; i < n; i++) { char two[3] = {h[2 * i], h[2 * i + 1], 0}; p[i] = (uint8_t)strtol(two, NULL, 16); }
            report(&r, p, n);
        }
    }
    step_begin(&r, "");
    CHECK(magic && (r.pid == 0x2006 || r.pid == 0x2007), "%s：不是录制档", name);
    if (r.have_color) printf("  %s 颜色：机身 #%06X 按键 #%06X\n", name, r.body, r.keys);
    printf("  %s：核了 %d 步\n", name, r.steps_ok);
    return r.steps_ok;
}
// .gc：macOS GameController 报的键名。单只时系统已照横握报，拿宿主的 s2a_pad_single_abxy_order 换回位置，与上面同一份手写期望比
static int bit_of(uint32_t v) { for (int i = 0; i < 4; i++) if (v == 1u << i) return i; return -1; }
static int run_gc(FILE *f, const char *name) {
    static const char *abxy[] = {"Button A", "Button B", "Button X", "Button Y"};
    static char line[4096]; char step[48] = ""; int single = 0, left = 0, steps = 0;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0; char *v = strchr(line, ' '); if (v) *v++ = 0;
        if (!strcmp(line, "category") && v) { single = s2a_pad_is_single_gen1(v); left = strstr(v, "(L)") != NULL; CHECK(single == !strstr(v, "(L/R)"), "%s：单只判断不对（%s）", name, v); }
        if (!strcmp(line, "step") && v) { snprintf(step, sizeof step, "%s", v); steps++; continue; }
        if (!strcmp(line, "pressed") && v && !strstr(step, "stick")) for (size_t i = 0; i < 4; i++) {   // 四颗圆钮
            const want *t = single ? (left ? k_left : k_right) : k_right;
            if (strcmp(t[i].step, step)) continue;
            int order[4]; if (single) s2a_pad_single_abxy_order(S2A_PAD_LAYOUT_AUTO, order); else s2a_pad_abxy_order(S2A_PAD_KIND_NINTENDO, S2A_PAD_LAYOUT_AUTO, order);
            int place = bit_of(single ? t[i].sideways : t[i].upright);
            CHECK(!strcmp(v, abxy[order[place]]), "%s %s：期望 %s，系统报 %s", name, step, abxy[order[place]], v);
        }
        if (!strcmp(line, "axis") && v && strstr(step, "stick_") && !strstr(step, "press")) for (size_t i = 0; i < 4; i++) if (strstr(step, k_way[i].step)) {
            char *bar = strchr(v, '|'); float gx = 0, gy = 0; if (!bar || sscanf(bar + 1, "%f|%f", &gx, &gy) != 2) continue;
            int x = k_way[i].x, y = k_way[i].y, sx = !single ? x : left ? -y : y, sy = !single ? y : left ? x : -x;
            CHECK(gx * sx + gy * sy > .9f, "%s %s：期望 (%d,%d)，系统报 (%.2f,%.2f)", name, step, sx, sy, gx, gy);
        }
    }
    printf("  %s：%d 步（%s）\n", name, steps, single ? "单只" : "成对");
    return steps;
}
int main(int argc, char **argv) {
    static const char sample[] = "# joycon1-capture 1\npid 2007\nmode 30\nstep x\n"
        "in 0 30008e00000000088000088000\nin 1 30008e02000000088000088000\nstep a\nin 2 30008e08000000088000088000\nstep stick_up\nin 3 30008e00000000088000f8ff00\n";
    FILE *t = tmpfile(); if (!t) return 2; fputs(sample, t); rewind(t);
    puts("内建小样（手写报告）"); CHECK(run(t, "小样") == 3, "小样应核 3 步"); fclose(t);
    int real = 0;
    static const char *files[] = {"left.hid", "right.hid"};
    for (int i = 0; argc > 1 && i < 2; i++) {
        char path[1024]; snprintf(path, sizeof path, "%s/%s", argv[1], files[i]);
        FILE *f = fopen(path, "r"); if (!f) { printf("%s：还没有真机录制，未测\n", files[i]); continue; }
        printf("%s\n", files[i]); int n = run(f, files[i]); CHECK(n > 0, "%s：一步都没核到", files[i]); fclose(f); real++;
    }
    static const char *gcs[] = {"left.gc", "right.gc", "pair.gc"};
    for (int i = 0; argc > 1 && i < 3; i++) {
        char path[1024]; snprintf(path, sizeof path, "%s/%s", argv[1], gcs[i]);
        FILE *f = fopen(path, "r"); if (!f) { printf("%s：还没有真机录制，未测\n", gcs[i]); continue; }
        int n = run_gc(f, gcs[i]); CHECK(n == (i < 2 ? 15 : 30), "%s：步数 %d", gcs[i], n); fclose(f); real++;
    }
    printf("一代 Joy-Con 重播：%d 项，不符 %d；真机录制 %d 份\n", checks, failed, real);
    return S2A_T_RESULT("t_joycon1_replay", failed);
}
