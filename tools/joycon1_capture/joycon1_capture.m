// 录一代 Joy-Con 的原始信号，给没有实物的开发者重播（runtime/tests/t_joycon1_replay.c）。用法见 README.md。
//   hid：每只的描述符、设备信息、SPI 出厂颜色 / 校准（只读）、简单报告 0x3F 与全报告 0x30 的按键 / 摇杆 / 六轴
//   gc ：macOS GameController 这时给的键名与数值（只接左只 / 只接右只 / 成对，三种状态各录一次）
// 不写 SPI、不读序列号（SPI 0x6000）；设备信息应答里的蓝牙地址写成 0。
#import <AppKit/AppKit.h>
#import <GameController/GameController.h>
#import <IOKit/hid/IOHIDManager.h>
#include <poll.h>
#include <time.h>
#include <unistd.h>

enum { PID_L = 0x2006, PID_R = 0x2007, MAXDEV = 2 };
typedef struct { IOHIDDeviceRef dev; int pid; FILE *out; uint8_t buf[512], last[64]; CFIndex last_len; int first_id, replied; uint8_t want_cmd; uint16_t want_addr; uint8_t seq; } pad;
static pad g_pad[MAXDEV];
static int g_n, g_active = -1, g_every;   // g_active：正在录哪只；g_every：每笔都写（六轴），否则只写有变化的
static uint64_t g_t0;
static uint64_t now_us(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000; }

static void pump(double seconds) {
    NSDate *until = [NSDate dateWithTimeIntervalSinceNow:seconds];
    do { @autoreleasepool {
        NSEvent *e = [NSApp nextEventMatchingMask:NSEventMaskAny untilDate:[NSDate dateWithTimeIntervalSinceNow:0.01] inMode:NSDefaultRunLoopMode dequeue:YES];
        if (e) [NSApp sendEvent:e];
    } } while (until.timeIntervalSinceNow > 0);
}
static void write_hex(FILE *f, const char *tag, const uint8_t *p, CFIndex n) {
    fprintf(f, "%s %llu ", tag, (unsigned long long)(now_us() - g_t0));
    for (CFIndex i = 0; i < n; i++) fprintf(f, "%02x", p[i]);
    fputc('\n', f);
}
static void send_cmd(pad *d, uint8_t cmd, const uint8_t *arg, int n) {
    uint8_t r[0x40] = {0x01, (uint8_t)(d->seq++ & 0x0f), 0, 1, 0x40, 0x40, 0, 1, 0x40, 0x40, cmd};
    if (n) memcpy(r + 11, arg, (size_t)n);
    if (d->out) write_hex(d->out, "out", r, 11 + n);
    IOReturn rc = IOHIDDeviceSetReport(d->dev, kIOHIDReportTypeOutput, 0x01, r, sizeof r);
    if (rc) fprintf(stderr, "子命令 %02x 没送出（%x）\n", cmd, rc);
}
static void on_report(void *ctx, IOReturn rc, void *sender, IOHIDReportType type, uint32_t rid, uint8_t *p, CFIndex n) {
    (void)rc; (void)sender; (void)type;
    pad *d = ctx; if (n < 2) return;
    uint8_t r[64] = {0};
    if (p[0] != rid) { r[0] = (uint8_t)rid; n = MIN(n, 63); memcpy(r + 1, p, (size_t)n); n++; } else { n = MIN(n, 64); memcpy(r, p, (size_t)n); }
    if (!d->first_id && (r[0] == 0x30 || r[0] == 0x3f)) d->first_id = r[0];
    if (r[0] == 0x21 && n >= 20) {
        BOOL mine = r[14] == d->want_cmd && (r[14] != 0x10 || (r[15] | r[16] << 8) == d->want_addr);
        if (!mine) return;                          // 别的程序问的不写
        if (r[14] == 0x02 && n >= 25) memset(r + 19, 0, 6);   // 蓝牙地址
        d->replied = 1;
        if (d->out) write_hex(d->out, "in", r, n);
        return;
    }
    // 按键步只写按键 / 摇杆帽有变化的：全报告比 3 个按键字节，简单报告比前 3 个数据字节
    int off = r[0] == 0x30 ? 3 : 1;
    if (n < off + 3) return;
    BOOL changed = d->last_len == 0 || d->last[0] != r[0] || memcmp(d->last + off, r + off, 3);
    if (g_active >= 0 && d == &g_pad[g_active] && d->out && (g_every || changed)) write_hex(d->out, "in", r, n);
    memcpy(d->last, r, sizeof r); d->last_len = n;
}
static int ask(pad *d, uint8_t cmd, uint16_t addr, uint8_t len) {
    uint8_t a[5] = {(uint8_t)addr, (uint8_t)(addr >> 8), 0, 0, len};
    d->want_cmd = cmd; d->want_addr = addr;
    for (int i = 0; i < 4; i++) {
        d->replied = 0; send_cmd(d, cmd, a, cmd == 0x10 ? 5 : 0);
        for (int k = 0; k < 25 && !d->replied; k++) pump(0.02);
        if (d->replied) return 1;
    }
    printf("  （子命令 %02x 地址 %04x 没有应答，跳过）\n", cmd, addr); return 0;
}
static uint32_t held(const pad *d) {   // 现在按着的键（两种报告各自的位，0 = 都放开）
    if (d->last[0] == 0x30) return d->last[3] | d->last[4] << 8 | d->last[5] << 16;
    if (d->last[0] == 0x3f) return d->last[1] | d->last[2] << 8 | (d->last[3] != 8 ? 1u << 16 : 0);
    return 0;
}
static void stick_raw(const pad *d, int *x, int *y) {
    const uint8_t *s = d->last + (d->pid == PID_L ? 6 : 9);
    *x = s[0] | (s[1] & 15) << 8; *y = s[1] >> 4 | s[2] << 4;
}
static int stick_away(const pad *d, int cx, int cy) {   // 离松手时的位置多远：每支中心与行程都不同（实测中心偏 200、行程约 1100），不能拿 2048 当中心
    if (d->last[0] != 0x30) return d->last[0] == 0x3f && d->last[3] != 8;
    int x, y; stick_raw(d, &x, &y);
    return abs(x - cx) > 500 || abs(y - cy) > 500;
}
static uint32_t want_bits(int pid, const char *key) {   // 全报告里这颗该亮的位（公开协议），只用来提醒按错
    static const struct { const char *k; uint32_t l, r; } t[] = {{"up", 0x020000, 0}, {"down", 0x010000, 0}, {"left", 0x080000, 0}, {"right", 0x040000, 0}, {"minus", 0x0100, 0}, {"capture", 0x2000, 0},
        {"a", 0, 0x08}, {"b", 0, 0x04}, {"x", 0, 0x02}, {"y", 0, 0x01}, {"plus", 0, 0x0200}, {"home", 0, 0x1000}, {"stick_press", 0x0800, 0x0400},
        {"l", 0x400000, 0}, {"zl", 0x800000, 0}, {"r", 0, 0x40}, {"zr", 0, 0x80}, {"sl", 0x200000, 0x20}, {"sr", 0x100000, 0x10}};
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++) if (!strcmp(t[i].k, key)) return pid == PID_L ? t[i].l : t[i].r;
    return 0;
}
static BOOL enter_hit(void) {   // 键盘 Enter 按过没有（不等）
    struct pollfd p = {.fd = 0, .events = POLLIN}; char c; BOOL hit = NO;
    while (poll(&p, 1, 0) > 0) { ssize_t n = read(0, &c, 1); if (n <= 0) { pump(0.05); return hit; } if (c == '\n') hit = YES; }
    return hit;
}
static void wait_enter(void) { enter_hit(); while (!enter_hit()) pump(0.05); }
static void press_try(pad *d, const char *key, const char *text, BOOL stick, int again) {
    fprintf(d->out, "step %s\n", key); printf("  请%s … ", text); fflush(stdout);
    int cx = 0, cy = 0; stick_raw(d, &cx, &cy);
    d->last_len = 0; g_every = stick;   // 摇杆步整段都录
    enter_hit(); BOOL down = NO; uint32_t seen = 0, want = stick ? 0 : want_bits(d->pid, key);
    while (!enter_hit()) {   // 不限时；真的没反应才按 Enter 跳过
        pump(0.01);
        BOOL on = stick ? stick_away(d, cx, cy) : (held(d) & (d->last[0] == 0x30 ? 0xff7fff : 0xffff)) != 0;
        if (on && d->last[0] == 0x30) seen |= held(d) & 0xff7fff;
        if (on && !down) { down = YES; if (stick) pump(0.4); }
        if (down && !on) {
            pump(0.15); g_every = 0;
            if (want && seen && seen != want && again < 2) {   // 提醒两次还是不同就照录：也可能是这只手柄真的报得不一样
                fprintf(d->out, "redo %s\n", key); puts("按到别颗了，再按一次"); press_try(d, key, text, stick, again + 1); return;
            }
            puts("好"); return;
        }
    }
    g_every = 0; fprintf(d->out, "skip %s\n", key); puts("跳过");
}
static void press_step(pad *d, const char *key, const char *text, BOOL stick) { press_try(d, key, text, stick, 0); }
static void hold_step(pad *d, const char *key, const char *text, double seconds) {
    static int no; no = strcmp(key, "imu_face_up") ? no + 1 : 1;
    printf("\n  姿势 %d / 7：%s\n     准备好了按键盘 Enter … ", no, text); fflush(stdout);
    wait_enter(); pump(1);   // 按完 Enter 手放稳
    fprintf(d->out, "step %s\n", key); g_every = 1; NSBeep();
    printf("     录制中（%.0f 秒）… ", seconds); fflush(stdout);
    pump(seconds); g_every = 0; NSBeep(); puts("好，可以动了");
}
static void record_hid(pad *d, const char *dir) {
    BOOL left = d->pid == PID_L; char path[1024];
    snprintf(path, sizeof path, "%s/%s.hid", dir, left ? "left" : "right");
    const char *res = getenv("JC1_RESUME"); BOOL simple = res && !strcmp(res, left ? "left-simple" : "right-simple"), resume = simple || (res && !strcmp(res, left ? "left" : "right"));   // 接着录：left = 从第一轮的摇杆开始，left-simple = 从第二轮开始
    if (res && !strncmp(res, "right", 5) && left) return;   // 右只接着录时左只已经录完
    if (!(d->out = fopen(path, resume ? "a" : "w"))) { perror(path); exit(1); }
    setvbuf(d->out, NULL, _IOLBF, 0);
    g_active = (int)(d - g_pad); g_t0 = now_us();
    printf("\n== %s ==\n", left ? "左只 Joy-Con (L)" : "右只 Joy-Con (R)");
    if (resume) pump(0.5);
    else {
    NSString *name = (__bridge NSString *)IOHIDDeviceGetProperty(d->dev, CFSTR(kIOHIDProductKey)), *tr = (__bridge NSString *)IOHIDDeviceGetProperty(d->dev, CFSTR(kIOHIDTransportKey));
    NSData *desc = (__bridge NSData *)IOHIDDeviceGetProperty(d->dev, CFSTR(kIOHIDReportDescriptorKey));
    fprintf(d->out, "# joycon1-capture 1\nvid 057e\npid %04x\nproduct %s\ntransport %s\n", d->pid, name.UTF8String ?: "?", tr.UTF8String ?: "?");
    if (desc) write_hex(d->out, "descriptor", desc.bytes, (CFIndex)desc.length);
    pump(0.5); fprintf(d->out, "initial_report %02x\nstep info\n", d->first_id);
    ask(d, 0x02, 0, 0);
    static const struct { uint16_t a; uint8_t n; const char *what; } spi[] = {
        {0x6012, 1, "type"}, {0x601b, 1, "color_present"}, {0x6050, 13, "color"}, {0x6020, 24, "imu_factory"}, {0x603d, 18, "stick_factory"},
        {0x6080, 24, "imu_offset_stick_params"}, {0x6098, 18, "stick_params2"}, {0x8010, 22, "stick_user"}, {0x8026, 26, "imu_user"}};
    for (size_t i = 0; i < sizeof spi / sizeof spi[0]; i++) { fprintf(d->out, "step spi_%s\n", spi[i].what); ask(d, 0x10, spi[i].a, spi[i].n); }
    }
    static const char *L[][2] = {{"up", "按一下 方向键【上】▲"}, {"down", "按一下 方向键【下】▼"}, {"left", "按一下 方向键【左】◀"}, {"right", "按一下 方向键【右】▶"}, {"minus", "按一下 −"}, {"capture", "按一下 截图键（方形）"},
        {"stick_press", "把摇杆往里【按下去】"}, {"l", "按一下 L"}, {"zl", "按一下 ZL"}, {"sl", "按一下 SL（侧轨）"}, {"sr", "按一下 SR（侧轨）"}};
    static const char *R[][2] = {{"a", "按一下 A"}, {"b", "按一下 B"}, {"x", "按一下 X"}, {"y", "按一下 Y"}, {"plus", "按一下 ＋"}, {"home", "按一下 HOME"},
        {"stick_press", "把摇杆往里【按下去】"}, {"r", "按一下 R"}, {"zr", "按一下 ZR"}, {"sl", "按一下 SL（侧轨）"}, {"sr", "按一下 SR（侧轨）"}};
    static const char *S[][2] = {{"stick_up", "竖着拿，把摇杆推到最【上】再放开"}, {"stick_down", "把摇杆推到最【下】再放开"}, {"stick_left", "把摇杆推到最【左】再放开"}, {"stick_right", "把摇杆推到最【右】再放开"}};
    const uint8_t modes[2] = {0x30, 0x3f};
    for (int m = simple ? 1 : 0; m < 2; m++) {
        send_cmd(d, 0x03, &modes[m], 1); pump(0.6);
        fprintf(d->out, "mode %02x\n", modes[m]);
        printf("\n%s报告：照提示一颗一颗按。不限时；按了真的没反应才按键盘 Enter 跳过\n     手柄拿好了按键盘 Enter 开始 … ", m ? "第二轮，简单" : "第一轮，完整"); fflush(stdout); wait_enter(); puts("");
        for (int i = resume && !m ? 11 : 0; i < 11; i++) press_step(d, left ? L[i][0] : R[i][0], left ? L[i][1] : R[i][1], NO);
        for (int i = 0; i < 4; i++) press_step(d, S[i][0], S[i][1], YES);
        if (m) break;
        uint8_t on = 1; send_cmd(d, 0x40, &on, 1); pump(0.5);
        puts("\n体感：7 个姿势，摆好再按 Enter，不用赶");
        hold_step(d, "imu_face_up", "【正面朝上】平放桌面，手放开", 3);
        hold_step(d, "imu_face_down", "【正面朝下】翻过来盖在桌面，手放开", 3);
        hold_step(d, "imu_top_up", "【直立】L 或 R 键在最上面，拿稳不动", 3);
        hold_step(d, "imu_rail_down", "【侧立】有 SL / SR 的那条边贴着桌面，扶稳不动", 3);
        hold_step(d, "imu_pitch", "【点头】正面朝上拿平，L / R 那头慢慢上下点", 4);
        hold_step(d, "imu_yaw", "【摇头】正面朝上拿平，L / R 那头慢慢左右摆", 4);
        hold_step(d, "imu_roll", "【拧钥匙】正面朝上拿平，前端方向不变，左右翻", 4);
    }
    uint8_t back = resume ? 0x30 : d->first_id ?: 0x30; send_cmd(d, 0x03, &back, 1);
    g_active = -1; fclose(d->out); d->out = NULL; printf("已写 %s\n", path);
}
static void record_gc(const char *dir) {
    pump(1);
    GCController *c = nil;
    for (GCController *x in GCController.controllers) if ([x.productCategory containsString:@"Joy-Con"]) c = x;
    if (!c) { puts("系统没看到 Joy-Con"); exit(1); }
    const char *state = [c.productCategory containsString:@"(L/R)"] ? "pair" : [c.productCategory containsString:@"(L)"] ? "left" : "right";
    char path[1024]; const char *only = getenv("JC1_ONLY");   // 补录：只问这几颗（逗号分隔的步骤名），写到 <状态>.redo.gc，再手工并回去
    snprintf(path, sizeof path, "%s/%s%s.gc", dir, state, only ? ".redo" : "");
    FILE *f = fopen(path, "w"); if (!f) { perror(path); exit(1); }
    GCPhysicalInputProfile *p = c.physicalInputProfile;
    for (NSString *k in p.buttons) p.buttons[k].preferredSystemGestureState = GCSystemGestureStateDisabled;   // HOME 等键先请系统让出来（宿主对 HOME 也这样做）
    fprintf(f, "# joycon1-gamecontroller 1\nsystem_gestures disabled\ncategory %s\nextended %d\nmotion %d\n", c.productCategory.UTF8String, c.extendedGamepad != nil, c.motion != nil);
    fprintf(f, "buttons %s\ndpads %s\n", [[p.buttons.allKeys sortedArrayUsingSelector:@selector(compare:)] componentsJoinedByString:@"|"].UTF8String,
            [[p.dpads.allKeys sortedArrayUsingSelector:@selector(compare:)] componentsJoinedByString:@"|"].UTF8String);
    static const char *names[][2] = {{"up", "方向键【上】▲"}, {"down", "方向键【下】▼"}, {"left", "方向键【左】◀"}, {"right", "方向键【右】▶"}, {"minus", "−"}, {"capture", "截图键（方形）"}, {"plus", "＋"}, {"home", "HOME"},
        {"stick_press", "摇杆往里按下去"}, {"sl", "SL（侧轨）"}, {"sr", "SR（侧轨）"}, {"stick_up", "摇杆推【上】再放开"}, {"stick_down", "摇杆推【下】再放开"}, {"stick_left", "摇杆推【左】再放开"}, {"stick_right", "摇杆推【右】再放开"},
        {"a", "A"}, {"b", "B"}, {"x", "X"}, {"y", "Y"}, {"l", "L"}, {"zl", "ZL"}, {"r", "R"}, {"zr", "ZR"}};
    static const char *L[] = {"up", "down", "left", "right", "minus", "capture", "l_stick_press", "l", "zl", "l_sl", "l_sr", "l_stick_up", "l_stick_down", "l_stick_left", "l_stick_right"};
    static const char *R[] = {"a", "b", "x", "y", "plus", "home", "r_stick_press", "r", "zr", "r_sl", "r_sr", "r_stick_up", "r_stick_down", "r_stick_left", "r_stick_right"};
    printf("\n== 系统看到的：%s ==\n摇杆方向一律照手柄竖着拿的朝向推；不限时；没反应的键按键盘 Enter 跳过\n", c.productCategory.UTF8String);
    for (int side = 0; side < 2; side++) {
        if (side == 0 ? !strcmp(state, "right") : !strcmp(state, "left")) continue;
        for (int i = 0; i < 15; i++) {
            const char *key = side ? R[i] : L[i];
            if (only && ![[@(only) componentsSeparatedByString:@","] containsObject:@(key)]) continue;
            fprintf(f, "step %s\n", key); const char *base = !strncmp(key, "l_", 2) || !strncmp(key, "r_", 2) ? key + 2 : key, *text = key;
            for (size_t k = 0; k < sizeof names / sizeof names[0]; k++) if (!strcmp(names[k][0], base)) text = names[k][1];
            printf("  请按 %s只 %s … ", side ? "右" : "左", text); fflush(stdout); enter_hit();
            BOOL down = NO, done = NO; NSMutableSet *seen = [NSMutableSet set]; float mx[8] = {0}; NSArray *dk = [p.dpads.allKeys sortedArrayUsingSelector:@selector(compare:)];
            while (!done && !enter_hit()) {
                pump(0.01); BOOL on = NO;
                for (NSString *k in p.buttons) if (p.buttons[k].isPressed) { [seen addObject:k]; on = YES; }
                for (NSUInteger j = 0; j < dk.count && j < 4; j++) { GCControllerDirectionPad *q = p.dpads[dk[j]]; float x = q.xAxis.value, y = q.yAxis.value;
                    if (fabsf(x) > 0.5f || fabsf(y) > 0.5f) on = YES;
                    if (fabsf(x) > fabsf(mx[2 * j])) mx[2 * j] = x; if (fabsf(y) > fabsf(mx[2 * j + 1])) mx[2 * j + 1] = y; }
                if (on) down = YES; else if (down) done = YES;
            }
            if (!down) { fputs("none\n", f); puts("系统没有反应"); continue; }
            fprintf(f, "pressed %s\n", [[seen.allObjects sortedArrayUsingSelector:@selector(compare:)] componentsJoinedByString:@"|"].UTF8String);
            for (NSUInteger j = 0; j < dk.count && j < 4; j++) if (fabsf(mx[2 * j]) > 0.5f || fabsf(mx[2 * j + 1]) > 0.5f) fprintf(f, "axis %s|%.2f|%.2f\n", [dk[j] UTF8String], mx[2 * j], mx[2 * j + 1]);
            puts("好"); pump(0.15);
        }
    }
    fclose(f); printf("已写 %s\n", path);
}
int main(int argc, char **argv) { @autoreleasepool {
    if (argc != 3 || (strcmp(argv[1], "hid") && strcmp(argv[1], "gc") && strcmp(argv[1], "list"))) { puts("用法：joycon1_capture hid|gc|list <输出文件夹>"); return 2; }
    setvbuf(stdout, NULL, _IONBF, 0);
    [NSApplication sharedApplication]; [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
    GCController.shouldMonitorBackgroundEvents = YES;
    if (!strcmp(argv[1], "gc")) { record_gc(argv[2]); return 0; }
    IOHIDManagerRef m = IOHIDManagerCreate(NULL, kIOHIDOptionsTypeNone);
    IOHIDManagerSetDeviceMatchingMultiple(m, (__bridge CFArrayRef)@[@{@kIOHIDVendorIDKey: @0x057e, @kIOHIDProductIDKey: @(PID_L)}, @{@kIOHIDVendorIDKey: @0x057e, @kIOHIDProductIDKey: @(PID_R)}]);
    IOReturn rc = IOHIDManagerOpen(m, kIOHIDOptionsTypeNone);
    NSSet *set = CFBridgingRelease(IOHIDManagerCopyDevices(m));
    for (id x in set) {
        IOHIDDeviceRef dev = (__bridge IOHIDDeviceRef)x; int pid = [(__bridge NSNumber *)IOHIDDeviceGetProperty(dev, CFSTR(kIOHIDProductIDKey)) intValue];
        BOOL dup = NO; for (int i = 0; i < g_n; i++) dup |= g_pad[i].pid == pid;
        if (dup || g_n == MAXDEV) continue;   // 同侧只录一只
        pad *d = &g_pad[g_n++]; d->dev = (IOHIDDeviceRef)CFRetain(dev); d->pid = pid;
        IOHIDDeviceScheduleWithRunLoop(dev, CFRunLoopGetMain(), kCFRunLoopDefaultMode);
        IOHIDDeviceRegisterInputReportCallback(dev, d->buf, sizeof d->buf, on_report, d);
    }
    printf("打开 %x，看到 %d 只一代 Joy-Con\n", rc, g_n);
    if (!strcmp(argv[1], "list")) { pump(1); for (int i = 0; i < g_n; i++) printf("  %04x 现在报 %02x\n", g_pad[i].pid, g_pad[i].first_id); return g_n ? 0 : 1; }
    if (!g_n) return 1;
    if (g_n == 2 && g_pad[0].pid == PID_R) { for (int i = 1; i >= 0; i--) record_hid(&g_pad[i], argv[2]); }
    else for (int i = 0; i < g_n; i++) record_hid(&g_pad[i], argv[2]);
    return 0;
} }
