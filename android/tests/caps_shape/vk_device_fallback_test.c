// 导入驱动建不成设备 → 撤掉、回落系统驱动再建一次（宿主；假驱动 fake_vk.c，被测是 android/native/direct/vk_device.c 原样）。
//   D-36XT：玩家导入的驱动加载成功、到 vkCreateDevice 失败，原先直接收局退回库页；产品规则是导入驱动失败自动回系统驱动。
//   这里的 s2a_android_vk_custom_driver_prepare / _abandon / _driver_origin 是 direct_session.c 同名函数的替身：
//     prepare 在「导入驱动在用」时回非空句柄，abandon 之后回 NULL（同 direct_session.c：撤掉后本进程不再试导入驱动）。
//   期望值只按用例设定写死（几次建设备、回落几次、原因串），不调被测函数求期望。
// 用法：S2A_CAPS_SHAPE=<档名> S2A_TEST_FILES_DIR=<空目录> vk_device_fallback_test
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "caps_shape.h"
#include "vk_device.h"

const char *s2a_capprobe_gs_occ_state(void) { return "caps-shape-test:supported"; }
const char *s2a_app_files_dir(void) { return getenv("S2A_TEST_FILES_DIR"); }

static int custom_active;       // 本局选了导入驱动、且还没被撤
static unsigned abandons;
static char abandon_why[256];
static int handle_dummy;
void *s2a_android_vk_custom_driver_prepare(const char *state_dir) { (void)state_dir; return custom_active ? &handle_dummy : NULL; }
void s2a_android_vk_custom_driver_abandon(const char *why) {
    abandons++;
    snprintf(abandon_why, sizeof abandon_why, "%s", why ? why : "");
    custom_active = 0;
}
const char *s2a_android_vk_driver_origin(void) { return custom_active ? "外挂驱动（测试替身）" : "系统驱动（测试替身）"; }

static int fault_always(void) { return 1; }
static int fault_while_custom(void) { return custom_active; }   // 只有导入驱动建不成，系统驱动建得成

static int fails;
#define EXPECT(cond, ...) do { if (!(cond)) { fails++; printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); } else printf("ok: "), printf(__VA_ARGS__), printf("\n"); } while (0)

struct expect { const char *name; int custom, (*fault)(void); int rc; unsigned devices, abandons, instances; const char *why_prefix, *why_has; };

static void run(const struct expect *e) {
    custom_active = e->custom; abandons = 0; abandon_why[0] = 0;
    cs_device_create_fault = e->fault;
    cs_device_creates = cs_instance_creates = cs_instance_destroys = 0;
    struct s2a_vk_device dev;
    char why[256] = "";
    int rc = s2a_vk_device_create(&dev, why, sizeof why);
    EXPECT((rc == 0) == (e->rc == 0), "[%s] 建设备结果 期望 %s → 实得 rc=%d（%s）", e->name, e->rc ? "失败" : "成功", rc, why);
    EXPECT(cs_device_creates == e->devices, "[%s] vkCreateDevice 次数 期望 %u → 实得 %u", e->name, e->devices, cs_device_creates);
    EXPECT(abandons == e->abandons, "[%s] 撤导入驱动次数 期望 %u → 实得 %u", e->name, e->abandons, abandons);
    EXPECT(cs_instance_creates == e->instances, "[%s] 建实例次数 期望 %u → 实得 %u", e->name, e->instances, cs_instance_creates);
    // 重试前失败那一次的实例必须先销毁：建了几个实例，回落前就该销毁几减一个
    EXPECT(cs_instance_destroys == e->instances - 1, "[%s] 回落前销毁实例次数 期望 %u → 实得 %u", e->name, e->instances - 1, cs_instance_destroys);
    if (e->abandons) EXPECT(!strncmp(abandon_why, "vkCreateDevice failed", 21), "[%s] 交给撤驱动的原因 期望以 vkCreateDevice failed 开头 → 实得「%s」", e->name, abandon_why);
    if (e->why_prefix) EXPECT(!strncmp(why, e->why_prefix, strlen(e->why_prefix)), "[%s] 失败原因开头（外壳按开头认）期望「%s」→ 实得「%s」", e->name, e->why_prefix, why);
    if (e->why_has) EXPECT(strstr(why, e->why_has) != NULL, "[%s] 失败原因应带上导入驱动那次的原因「%s」→ 实得「%s」", e->name, e->why_has, why);
    if (rc == 0) EXPECT(dev.device != VK_NULL_HANDLE, "[%s] 成功时应有设备", e->name);
    s2a_vk_device_destroy(&dev, 0);
}

int main(void) {
    static const struct expect cases[] = {
        // 系统驱动建不成：没有可回落的，只建一次、不撤，原因原样
        {"系统驱动失败", 0, fault_always, -1, 1, 0, 1, "vkCreateDevice failed", NULL},
        // 导入驱动建不成、系统驱动建得成：撤一次、建两次，第二次成功（D-36XT 要的行为）
        {"导入驱动失败回落", 1, fault_while_custom, 0, 2, 1, 2, NULL, NULL},
        // 两边都建不成：只回落一次，不无限重试；原因开头仍是英文契约短语，后面带上导入驱动那次
        {"回落后仍失败", 1, fault_always, -1, 2, 1, 2, "vkCreateDevice failed", "(custom driver: vkCreateDevice failed)"},
        // 导入驱动建得成：不撤、只建一次
        {"导入驱动正常", 1, NULL, 0, 1, 0, 1, NULL, NULL},
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) run(&cases[i]);
    // 真机验收用的诊断开关（宿主读同名环境变量）：导入驱动真建成了也按失败处理 → 回落、第二次用系统驱动建成；只开一半不生效
    static const struct expect diag = {"诊断开关强制导入驱动失败", 1, NULL, 0, 2, 1, 2, NULL, NULL};
    static const struct expect half = {"诊断开关缺调试门不生效", 1, NULL, 0, 1, 0, 1, NULL, NULL};
    setenv("debug.s2a.vk_fail_custom_device", "1", 1);
    run(&half);
    setenv("debug.s2a.debug_env", "1", 1);
    run(&diag);
    unsetenv("debug.s2a.debug_env"); unsetenv("debug.s2a.vk_fail_custom_device");
    printf("%s 导入驱动建设备回落：%d 处不符\n", fails ? "FAIL:" : "PASS:", fails);
    return fails ? 1 : 0;
}
