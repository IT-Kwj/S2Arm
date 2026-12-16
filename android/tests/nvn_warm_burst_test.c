// 成批新配方之后尽快落盘（android/native/nvn/nvn_warm_burst.h）的判据：期望值按合同手算（quiet 2000 / 间隔 5000 / 至少 16 条）。
//   负对照 -DNVN_WARM_NEG_NO_BURST（只靠 30 秒周期）→ 「成批后 2 秒安静就落盘」那一项必红。
#include <stdio.h>
#include "nvn_warm_burst.h"
static int bad, n;
#define CK(c, m) do { n++; if (!(c)) { printf("FAIL: %s (line %d)\n", m, __LINE__); bad++; } } while (0)
enum { Q = 2000, GAP = 5000, MIN = 16 };
int main(void) {
    struct warm_burst b = {0, 0, 0};
    const int64_t last = 10000;                       // 上次落盘（定期）在 10 秒，那时累计 0 条
    CK(!warm_burst_due(&b, 0, 11000, last, Q, GAP, MIN), "没有新配方：不存");
    // 进新区域：16.0–18.0 秒陆续收 100 条
    CK(!warm_burst_due(&b, 40, 16000, last, Q, GAP, MIN), "正在成批收：不存（没安静）");
    CK(!warm_burst_due(&b, 100, 18000, last, Q, GAP, MIN), "最后一条刚收：不存");
    CK(!warm_burst_due(&b, 100, 19999, last, Q, GAP, MIN), "安静 1999 毫秒：还不存");
    CK(warm_burst_due(&b, 100, 20000, last, Q, GAP, MIN), "成批后安静满 2 秒、离上次落盘 10 秒：存（不等 30 秒周期到 40 秒）");
    warm_burst_saved(&b, 100);
    CK(!warm_burst_due(&b, 100, 30000, 20000, Q, GAP, MIN), "存过之后没有新配方：不再存");
    // 零星新配方：15 条，不够一批
    CK(!warm_burst_due(&b, 115, 31000, 20000, Q, GAP, MIN), "零星 15 条：不存");
    CK(!warm_burst_due(&b, 115, 40000, 20000, Q, GAP, MIN), "零星 15 条安静很久：仍不存（留给周期）");
    // 第二批紧跟着上次落盘：间隔不够 5 秒不存，够了再存
    warm_burst_saved(&b, 115);
    CK(!warm_burst_due(&b, 200, 41000, 40000, Q, GAP, MIN), "离上次落盘 1 秒的一批：刚收不存");
    CK(!warm_burst_due(&b, 200, 44000, 40000, Q, GAP, MIN), "安静 3 秒但离上次落盘只 4 秒：不存");
    CK(warm_burst_due(&b, 200, 45000, 40000, Q, GAP, MIN), "离上次落盘满 5 秒：存");
    printf("%s：%d 项，%d 项红\n", bad ? "RED" : "GREEN", n, bad);
    return bad != 0;
}
