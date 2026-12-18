// 收音会话与音频会话类别（ios/mic_session.h，D-XAF9 一款体育游戏声音断续）。期望值按时间线手推，不跑被测实现得出：
//   那份诊断 logs/0001 的节奏：每 1000 ms 开一次收音、开 400 ms 关，共 85 次（日志里 PlayAndRecord / SoloAmbient 各切 85 次）。
//   计「会话类别变了几次」：每次变 = 系统重配一次音频路由、声音断一下。
//   重判时刻照 ios/app.m：开会话时当场判；关会话时不当场判，延后 S2A_MIC_HOLD_MS + 50 ms 再判。
//   参数给源码路径（ios/app.m）时另核接线：audio_category_set 按本头判、s2a_mic_end 不当场切回、权限被拒的答复里重判一次。
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "mic_session.h"
static int fails, checks;
static void check(int ok, const char *what) { checks++; if (ok) printf("过 %s\n", what); else { printf("红 %s\n", what); fails++; } }

// 按 app.m 的重判时刻跑一条时间线，返回类别变的次数。事件按时间排序：开（当场判）、关（hold+50 后判）
typedef struct { int64_t t; int kind; } ev_t;   // kind 0 = 开会话，1 = 关会话，2 = 延后重判
static int cmp(const void *a, const void *b) { const ev_t *x = a, *y = b; return x->t < y->t ? -1 : x->t > y->t ? 1 : x->kind - y->kind; }
static int switches(int perm, int cycles, int64_t period, int64_t open_ms) {
    ev_t ev[1024]; int n = 0;
    for (int k = 0; k < cycles; k++) {
        ev[n++] = (ev_t){k * period, 0};
        ev[n++] = (ev_t){k * period + open_ms, 1};
        ev[n++] = (ev_t){k * period + open_ms + S2A_MIC_HOLD_MS + 50, 2};
    }
    qsort(ev, n, sizeof ev[0], cmp);
    int users = 0, cat = 0, changes = 0; int64_t last_end = -1;
    for (int i = 0; i < n; i++) {
        if (ev[i].kind == 0) users++;
        else if (ev[i].kind == 1) { if (--users == 0) last_end = ev[i].t; continue; }   // 关：不当场判
        int want = s2a_mic_want_record(users, perm, ev[i].t, last_end);
        if (want != cat) { cat = want; changes++; }
    }
    return changes;
}

static char *slurp(const char *p) {
    FILE *f = fopen(p, "rb"); if (!f) return NULL;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    char *s = malloc(n + 1); if (fread(s, 1, n, f) != (size_t)n) { fclose(f); free(s); return NULL; }
    s[n] = 0; fclose(f); return s;
}
// 取函数体：从「签名」起到下一行以 } 开头为止
static char *body(const char *src, const char *sig) {
    const char *a = strstr(src, sig); if (!a) return NULL;
    const char *b = strstr(a, "\n}"); if (!b) return NULL;
    size_t n = b - a + 2; char *s = malloc(n + 1); memcpy(s, a, n); s[n] = 0; return s;
}

int main(int argc, char **argv) {
    // ① 一款体育游戏节奏 + 权限被拒：一次都不该切（原先 170 次 = 85 开 × 2）
    check(switches(S2A_MIC_DENIED, 85, 1000, 400) == 0, "① 权限被拒、每秒开关一次共 85 次 → 类别变 0 次（原先 170 次）");
    // ② 同节奏、已授权：第一次开切过去 1 次，85 次开关都在保持时长里不切回，最后一次关后 3050 ms 切回 1 次 → 2
    check(switches(S2A_MIC_GRANTED, 85, 1000, 400) == 2, "② 已授权、每秒开关一次共 85 次 → 类别变 2 次（进一次、出一次）");
    // ③ 开关间隔比保持时长长（每 10 秒开 400 ms）：每次都真用完了，切过去、切回来各一次 → 3 次开关 6 次
    check(switches(S2A_MIC_GRANTED, 3, 10000, 400) == 6, "③ 已授权、每 10 秒开一次共 3 次 → 类别变 6 次（不该被并掉）");
    // ④ 还没问过：开着就切 PlayAndRecord（玩家一允许就要能起队列）
    check(s2a_mic_want_record(1, S2A_MIC_UNDETERMINED, 0, -1) == 1, "④ 还没问过、会话开着 → PlayAndRecord");
    // ⑤ 保持时长边界：关后 2999 ms 仍保持，3000 ms 起切回；没关过会话 → 不保持
    check(s2a_mic_want_record(0, S2A_MIC_GRANTED, 2999, 0) == 1 && s2a_mic_want_record(0, S2A_MIC_GRANTED, 3000, 0) == 0, "⑤ 关后 2999 ms 保持、3000 ms 切回");
    check(s2a_mic_want_record(0, S2A_MIC_GRANTED, 5000, -1) == 0, "⑥ 没开过会话 → 不是 PlayAndRecord");
    check(s2a_mic_want_record(2, S2A_MIC_DENIED, 0, -1) == 0, "⑦ 权限被拒、会话开着 → 也不切（收不了音）");
    // ⑧ 接线（给了 ios/app.m）：类别按本头判；关会话不当场切回、按保持时长延后重判；被拒的答复里重判一次（问着的时候已切过去，要切回）
    if (argc > 1) {
        char *src = slurp(argv[1]);
        check(src != NULL, "⑧ 读到 ios/app.m");
        if (src) {
            char *set = body(src, "static void audio_category_set(int choice)");
            char *end = body(src, "void s2a_mic_end(void)");
            char *beg = body(src, "int s2a_mic_begin(void)");
            check(set && strstr(set, "s2a_mic_want_record("), "⑨ audio_category_set 按 s2a_mic_want_record 判要不要 PlayAndRecord");
            check(end && !strstr(end, "audio_category_set(audio_choice());\n") && strstr(end, "dispatch_after") && strstr(end, "S2A_MIC_HOLD_MS"),
                  "⑩ s2a_mic_end 不当场切回，按 S2A_MIC_HOLD_MS 延后重判");
            check(beg && strstr(beg, "if (!granted)") && strstr(strstr(beg, "if (!granted)"), "audio_category_set"), "⑪ 权限被拒的答复里重判类别");
            free(set); free(end); free(beg); free(src);
        }
    }
    if (fails) { fprintf(stderr, "t_mic_session：%d/%d 项不符\n", fails, checks); return 1; }
    printf("✓ t_mic_session：%d 项（拒绝不切、开关抖动不切、真用完照切、接线）\n", checks);
    return 0;
}
