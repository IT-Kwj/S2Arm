// 管线预热进度的纯逻辑（graphics/nvn/gfx/nvn/nvn_warm.h）：加载页何时交还宿主、速率滑动窗口、云端种子按需表。纯 C，不要 GPU。期望按规则手算，不跑被测实现推：
//   交还：玩家点「先开始玩」最优先；其次 idle ≥ 卡住阈值；最后总时长 ≥ 上限；阈值 / 上限为 0 不生效
//   速率：每 0.1 秒完成 10 行（100 行/秒），第 3 秒、窗口 2 秒 → 窗口内最早样本 t = 1.0 s、完成 100 → (300 − 100) / 2 = 100；
//         间隔不足 0.1 秒的样本不记；空环 0；窗口里没有样本（只在 0 秒有一个、完成 0，5 秒时完成 50）→ 用它：50 / 5 = 10
#include "nvn_warm.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("✗ "); printf(__VA_ARGS__); putchar('\n'); } } while (0)
#define S(x) ((uint64_t)((x) * 1e9))
int main(void) {
    // 云端种子按需建（warm_od，期望按规则手算）：表 N = 10 行，行 0–7 是 4 对着色器的管线行（每对 2 行：A A B B C C D D），行 8、9 不是管线行（键 0）。
    //   本局游戏只登记了 A、C 两对（k = 2 对 → 4 行）：整张后台预热 0 行（表里不建），按需交出 4 行（0、1、4、5）；
    //   同一对再登记一次 → 0 行（每行只交一次）；登记一对表里没有的 E → 0 行；不是管线行的 8、9 永远不交
    { const uint64_t A = warm_od_hash("va", "fa"), B = warm_od_hash("vb", "fb"), C = warm_od_hash("vc", NULL), D = warm_od_hash("vd", "fd"), E = warm_od_hash("ve", "fe");
      uint64_t keys[10] = {A, A, B, B, C, C, D, D, 0, 0}; warm_od o; memset(&o, 0, sizeof o);
      CHECK(warm_od_build(&o, keys, 10) == 0 && o.n == 8 && o.rows == 10, "按需表：10 行里 8 行进表（实得 %ld）", o.n);
      long out[16], n1 = warm_od_bump(&o, A, out, 16);
      CHECK(n1 == 2 && out[0] == 0 && out[1] == 1, "登记 A：交出行 0、1（实得 %ld 行）", n1);
      long n2 = warm_od_bump(&o, C, out, 16);
      CHECK(n2 == 2 && out[0] == 4 && out[1] == 5, "登记 C（片元空）：交出行 4、5（实得 %ld 行）", n2);
      CHECK(warm_od_bump(&o, A, out, 16) == 0, "A 再登记一次：0 行（每行只交一次）");
      CHECK(warm_od_bump(&o, E, out, 16) == 0, "登记表里没有的 E：0 行");
      long claimed = 0; for (long i = 0; i < o.rows; i++) claimed += o.claimed[i];
      CHECK(claimed == 4 && !o.claimed[2] && !o.claimed[3] && !o.claimed[6] && !o.claimed[7] && !o.claimed[8] && !o.claimed[9], "本局 N = 10 行、碰到 2 对：共交出 4 行，B、D 与非管线行都没建（实得 %ld）", claimed);
      CHECK(warm_od_hash("va", "fa") != warm_od_hash("vaf", "a") && warm_od_hash("v", NULL) == warm_od_hash("v", ""), "指纹：分隔符分得开、片元空与空串同");
      warm_od_free(&o); }
    // 按阶段的按需表（分阶段登记的游戏：顶点、片元各登记成一个程序）。表 6 行：0 (va,fa) 1 (va,fb) 2 (vb,fa) 3 (vc,—) 4 非管线行 5 (vd,fd)。手算：
    //   先登记片元 fa → 0 行（va / vb 都没到）；登记 va → 行 0（va+fa 齐了；行 1 还缺 fb）；登记 vc → 行 3（只要顶点）；va 再登记 → 0；登记 fb → 行 1；
    //   vb 没登记过，行 2 不交；行 5 先由整对登记 (vd,fd) 交出，之后单阶段登记 vd、fd → 0（每行只交一次）；共交出 4 行：0、1、3、5
    { const char *v[6] = {"va", "va", "vb", "vc", NULL, "vd"}, *f[6] = {"fa", "fb", "fa", NULL, NULL, "fd"};
      uint64_t keys[6], vk[6], fk[6];
      for (int i = 0; i < 6; i++) { keys[i] = v[i] ? warm_od_hash(v[i], f[i]) : 0; vk[i] = v[i] ? warm_od_hash1(v[i]) : 0; fk[i] = v[i] ? warm_od_hash1(f[i]) : 0; }
      warm_od o; memset(&o, 0, sizeof o);
      CHECK(warm_od_build(&o, keys, 6) == 0 && warm_od_build_stage(&o, keys, vk, fk) == 0 && o.sn == 9, "按阶段下标：5 条管线行、9 个阶段（实得 %ld）", o.sn);
      long out[16];
      CHECK(warm_od_bump(&o, warm_od_hash("vd", "fd"), out, 16) == 1 && out[0] == 5, "整对登记 (vd,fd)：交出行 5");
      CHECK(warm_od_stage(&o, warm_od_hash1("fa"), out, 16) == 0, "先登记片元 fa：0 行（顶点都没到）");
      long n1 = warm_od_stage(&o, warm_od_hash1("va"), out, 16);
      CHECK(n1 == 1 && out[0] == 0, "登记 va：交出行 0（实得 %ld 行）", n1);
      long n2 = warm_od_stage(&o, warm_od_hash1("vc"), out, 16);
      CHECK(n2 == 1 && out[0] == 3, "登记 vc（这行没有片元）：交出行 3（实得 %ld 行）", n2);
      CHECK(warm_od_stage(&o, warm_od_hash1("va"), out, 16) == 0, "va 再登记：0 行");
      long n3 = warm_od_stage(&o, warm_od_hash1("fb"), out, 16);
      CHECK(n3 == 1 && out[0] == 1, "登记 fb：交出行 1（实得 %ld 行）", n3);
      CHECK(warm_od_stage(&o, warm_od_hash1("vd"), out, 16) == 0 && warm_od_stage(&o, warm_od_hash1("fd"), out, 16) == 0, "行 5 已由整对交过：vd、fd 再到 0 行");
      long claimed = 0; for (long i = 0; i < o.rows; i++) claimed += o.claimed[i];
      CHECK(claimed == 4 && o.claimed[0] && o.claimed[1] && !o.claimed[2] && o.claimed[3] && !o.claimed[4] && o.claimed[5], "共交出 4 行（0、1、3、5），vb 没登记的行 2 与非管线行 4 没建（实得 %ld）", claimed);
      CHECK(warm_od_hash1(NULL) == 0 && warm_od_hash1("") == 0 && warm_od_hash1("a") != 0, "单阶段键：空 = 0、非空非 0");
      warm_od_free(&o); }
    // 上限 cap：同一顶点 vx 配 fy、fz 两行，先登记 fy、fz，再登记 vx、cap = 1 → 交 1 行；同 key 再调 → 交另 1 行；第三次 → 0
    { uint64_t keys[2] = {warm_od_hash("vx", "fy"), warm_od_hash("vx", "fz")}, vk[2] = {warm_od_hash1("vx"), warm_od_hash1("vx")}, fk[2] = {warm_od_hash1("fy"), warm_od_hash1("fz")};
      warm_od o; memset(&o, 0, sizeof o); long out[4];
      CHECK(warm_od_build(&o, keys, 2) == 0 && warm_od_build_stage(&o, keys, vk, fk) == 0, "cap 表建好");
      warm_od_stage(&o, fk[0], out, 4); warm_od_stage(&o, fk[1], out, 4);
      long a1 = warm_od_stage(&o, vk[0], out, 1), r1 = out[0], a2 = warm_od_stage(&o, vk[0], out, 1), r2 = out[0], a3 = warm_od_stage(&o, vk[0], out, 1);
      CHECK(a1 == 1 && a2 == 1 && a3 == 0 && r1 != r2, "cap = 1：交 1、再调交另 1、第三次 0（实得 %ld %ld %ld）", a1, a2, a3);
      warm_od_free(&o); }
    // 首装窗口：清单 0..4 = 库 图 计 网 网（kind 0 1 2 4 4）。w0 = 0：网格先（下标 3、4）、再图形 / 计算（1、2）、库行（0）不进窗
    { const uint8_t k5[5] = {0, 1, 2, 4, 4}; long out[WARM_WIN_ROWS]; long m = warm_win_order(k5, 5, 0, out);
      CHECK(m == 4 && out[0] == 3 && out[1] == 4 && out[2] == 1 && out[3] == 2, "窗口序：网格、图形、计算；库行不进（得 %ld 条）", m);
      CHECK(warm_win_order(k5, 5, 5, out) == 0 && warm_win_order(k5, 0, 0, out) == 0, "起点 = 清单末 / 空清单：0 条");
      // 边界：窗口 1540 行；最后一行（w0 + 1539）在窗里、w0 + 1540 不在；网格只先 42 条，多出的排在图形 / 计算之后
      static uint8_t kb[4000]; memset(kb, 1, sizeof kb); for (int i = 0; i < 60; i++) kb[100 + i] = 4;
      long mb = warm_win_order(kb, 4000, 100, out); long hi = -1; for (long i = 0; i < mb; i++) if (out[i] > hi) hi = out[i];
      CHECK(mb == 1540 && hi == 100 + 1539, "窗口边界：1540 条、最大行 %ld（期望 1639）", hi);
      CHECK(out[0] == 100 && out[41] == 141 && out[42] == 160 && out[mb - 1] == 159 - 0, "网格先 42 条（100–141），图形 / 计算接上，其余 18 条网格（142–159）排最后");
      // pm3 真机样本：截断 1945 之后 97 条慢等待的清单行，全在窗口里（1945 ≤ 行 < 3485）
      const int r[] = {1972, 1984, 2003, 2010, 2022, 2026, 2028, 2048, 2056, 2101, 2107, 2139, 2145, 2153, 2175, 2596, 2867, 3351, 3482}; int in_ = 0;
      for (unsigned i = 0; i < sizeof r / sizeof *r; i++) in_ += r[i] >= 1945 && r[i] < 1945 + WARM_WIN_ROWS;
      CHECK(in_ == (int)(sizeof r / sizeof *r), "真机慢等待样本行全在窗口（%d / %zu）", in_, sizeof r / sizeof *r);
      CHECK(warm_roll_ok(0, 0) && warm_roll_ok(1, WARM_ROLL_MIN) && !warm_roll_ok(1, WARM_ROLL_MIN - 1), "窗外低余量不跑：不知道 / 正好 1536 MB 可以，差 1 字节不可以"); }
    CHECK(warm_hold_why(S(1), S(30), 1, S(600), S(20)) == WARM_WHY_PLAYER, "玩家点了先开始玩：优先于卡住");
    CHECK(warm_hold_why(S(30), S(20), 0, S(600), S(20)) == WARM_WHY_STALL, "20 秒没进展：交还（卡住）");
    CHECK(warm_hold_why(S(30), S(19.9), 0, S(600), S(20)) == WARM_WHY_NONE, "19.9 秒没进展：继续等");
    CHECK(warm_hold_why(S(600), S(1), 0, S(600), S(20)) == WARM_WHY_LIMIT, "600 秒：交还（上限）");
    CHECK(warm_hold_why(S(5000), S(1), 0, 0, S(20)) == WARM_WHY_NONE, "上限 0：不按总时长交还");
    CHECK(warm_hold_why(S(30), S(5000), 0, S(600), 0) == WARM_WHY_NONE, "卡住阈值 0：不按卡住交还");
    warm_ring r; memset(&r, 0, sizeof r);
    CHECK(warm_ring_rate(&r, S(1), 10, WARM_RATE_WIN_NS) == 0, "空环：速率 0");
    for (int k = 0; k <= 30; k++) warm_ring_add(&r, S(k * 0.1), 10 * k);
    warm_ring_add(&r, S(3.05), 999);   // 距上个样本 0.05 秒：不记
    double v = warm_ring_rate(&r, S(3.0), 300, WARM_RATE_WIN_NS);
    CHECK(fabs(v - 100) < 1e-6, "每 0.1 秒 10 行、第 3 秒 2 秒窗口：速率 %.6f（期望 100）", v);
    CHECK(r.n == 31 && r.d[(r.h + WARM_RING_N - 1) % WARM_RING_N] == 300, "间隔不足 0.1 秒的样本不记：31 个样本、最新完成 300（实得 %d 个）", r.n);
    for (int k = 31; k <= 40; k++) warm_ring_add(&r, S(k * 0.1), 10 * k);
    CHECK(r.n == WARM_RING_N && r.t[r.h] == S(0.9), "环满只留最近 %d 个：最老的是 0.9 秒那个", WARM_RING_N);
    warm_ring q; memset(&q, 0, sizeof q); warm_ring_add(&q, S(0), 0);
    v = warm_ring_rate(&q, S(5), 50, WARM_RATE_WIN_NS);
    CHECK(fabs(v - 10) < 1e-6, "窗口里没有样本：用窗口之前最新的（0 秒、0 行）→ %.6f（期望 10）", v);
    printf("%s t_nvn_warm：%d 项，%d 处不符\n", fails ? "✗" : "✓", checks, fails);
    return fails != 0;
}
