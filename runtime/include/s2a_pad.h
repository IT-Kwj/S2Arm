#ifndef S2A_PAD_H
#define S2A_PAD_H
#include <stdint.h>
#include <stddef.h>

// 固定三路输入，不合并不同手柄。系统手柄 > NS2 Pro BLE > 触屏；连着实体手柄时按最后一次输入切换（维护者 10-24）：
//   屏幕被碰（s2a_pad_prefer_touch）→ 触屏接管，实体手柄有按键 / 摇杆动作 → 切回手柄。
typedef enum { S2A_PAD_TOUCH, S2A_PAD_BLE, S2A_PAD_SYSTEM, S2A_PAD_COUNT } s2a_pad_source;
// buttons 仅用 Nintendo 标准位 0..15；axes 为左 x/y、右 x/y，±32767，上为正。
// 进游戏的按键位：Nintendo 0..15 + SL / SR（Ryujinx ControllerKeys SlLeft / SrLeft / SlRight / SrRight = 24..27）；其余位截掉
#define S2A_PAD_KEYS (0xffffu | 0xfu << 24)
void s2a_pad_update(s2a_pad_source source, int connected, uint32_t buttons, const int32_t axes[4]);
void s2a_pad_set_active(int active);
// 进程内重启（runtime/src/host_main.c s2a_host_rebuild）：清掉上一局的按键 / 摇杆快照、换输入纪元；活跃状态不变（后台时不会被打开）
void s2a_pad_session_reset(void);
int s2a_pad_has_controller(void);   // 当前生效的是实体手柄（触屏接管时为 0）
// 当前生效的输入来源（s2a_pad_source）：宿主按它挑六轴来源——玩家拿手柄就用手柄的陀螺仪，戳屏幕就用手机
int s2a_pad_selected_source(void);
// 屏幕被碰：连着实体手柄时改由触屏生效（虚拟按键要显示），返回 1 = 发生了切换
int s2a_pad_prefer_touch(void);
uint32_t s2a_pad_read(int32_t axes[4], s2a_pad_source *source);
// 快捷菜单的手柄入口（情报 10-28：接外接手柄时只有四指长按能开菜单）：实体手柄「+」（bit10）或 Home（扩展位 bit16，#276）每按下一次记一个序号；
//   按着时返回当前序号，没按着返回 0。iOS 记下新序号、1.5 秒后再问一次仍是它 = 一直按着没松，开菜单（ios/controller.m）
uint64_t s2a_pad_plus_press(void);
void s2a_pad_stick(float x, float y, int32_t axes[2]);
// 单轴死区线性重缩放：死区内 0、过阈从 0 线性爬到满幅 (|v|−dz)/(1−dz)，符号随 v（iOS 物理手柄的径向版 s2a_pad_stick 本就重缩放，两端同口径；Mac map_pad_inputs 用）
float s2a_pad_axis_deadzone(float v, float dz);
// 系统手柄的 ABXY：多数手柄按物理方位上报（buttonA 在南侧，MFi / Xbox 那颗键上印的也是 A），任天堂手柄（Pro、Joy-Con）按键帽字母上报（印 A 的右键 = buttonA）。
//   所以系统的 buttonA 在每种手柄上都是印着 A（PS 是 ×）的那颗键。
// iOS 与 Mac 共用这一套（#40、审计 P2-213）：category 取 GCController.productCategory（可为 NULL），is_xbox / is_playstation 由宿主按手柄类型判
enum { S2A_PAD_KIND_OTHER = 0, S2A_PAD_KIND_NINTENDO, S2A_PAD_KIND_XBOX, S2A_PAD_KIND_PLAYSTATION };
int s2a_pad_kind(const char *category, int is_xbox, int is_playstation);
// NS2 手柄（Joy-Con 2 / NS2 Pro）由 S2Arm 自己的蓝牙连接读；系统手柄列表里也出现同一只时不再当另一位玩家（Mac sample_input 去重）。
//   category 同上（GCController.productCategory，可为 NULL）
int s2a_pad_is_ns2(const char *category);
// 手柄按键布局（定义表 padFace，所有游戏共用；11-11 维护者「可切换 Xbox / Switch 布局，能识别型号就自动适配」）：
//   自动（缺省）= 按键帽上印的字母：任天堂手柄即 Switch 布局、Xbox / MFi 即 Xbox 布局、PlayStation × = A；
//   Switch 布局 = 按 Switch 的物理位置（右键确认）；Xbox 布局 = 按 Xbox 的物理位置（下键确认）。
//   起局读 S2A_PAD_FACE（auto / switch / xbox；旧值 letter = auto、position = switch），s2a_pad_layout_set 即时改
enum { S2A_PAD_LAYOUT_AUTO = 0, S2A_PAD_LAYOUT_SWITCH, S2A_PAD_LAYOUT_XBOX };
int s2a_pad_layout(void);
void s2a_pad_layout_set(int layout);
int s2a_pad_layout_parse(const char *value);   // 定义表 / 环境变量的值 → S2A_PAD_LAYOUT_*；空 / 认不出 = 自动
// 把系统的 buttonA/B/X/Y（下标 0/1/2/3）排成 Nintendo 位序 A、B、X、Y：out[i] = 第 i 位该读系统的哪个键
void s2a_pad_abxy_order(int kind, int layout, int out[4]);
// 只连着一只一代 Joy-Con 时系统给的通用描述（类别「Nintendo Switch Joy-Con (L)」/「(R)」，不含合起来的「(L/R)」）
int s2a_pad_is_single_gen1(const char *category);
// 同 s2a_pad_abxy_order，给上面那种单只：系统已照横握报，buttonA/B/X/Y 在 南/西/东/北，不照键面字母
void s2a_pad_single_abxy_order(int layout, int out[4]);

// 本地多手柄槽位（Mac 与 iOS 共用一份规则）：prev 上一轮各槽的手柄身份（max 项，NULL = 空槽），live 本次在线的手柄（连接顺序）。
//   slot_of[j] 写第 j 只占的槽（-1 = 超过 max 只，丢弃）；返回占到的最高槽位 + 1（至少 1：槽 0 留给键盘 / 鼠标 / 触屏）。
//   还在线的保留原槽；新来的占最小空槽，所以断开后重连、中间没插别的就回原槽
int s2a_slot_plan(const void *const *prev, const void *const *live, int count, int max, int *slot_of);
// 顺序表登记了第 r 位（rank = s2a_pad_order_rank，0 起）的手柄钉在第 r 格：面板写它是 P1，游戏读的玩家 1 就是它（#1264）。
//   在 s2a_slot_plan 之前改 prev：它原在别格就挪过来，被挤掉的没登记手柄由 s2a_slot_plan 另找空格；没登记的照旧「留原槽」
void s2a_slot_pin(const void **prev, const void *const *live, const int *rank, int count, int max);
// 游戏限人数时压缩名次（D-VYNF / D-BS3T：顺序表「P1 空、P2 空、P3 手柄」，游戏只收 1 人 → 手柄被钉在第 3 格、一个都没配给游戏，
//   手柄设置小程序无限重弹黑屏）：cap > 0 且有登记过的在线手柄名次 ≥ cap 时，登记过的按名次先后改写成 0、1、2…（玩家排的先后照旧，空位不占名额）；
//   没限（cap = 0）或都在名额以内不动。在 s2a_slot_pin 之前调；cap 取 s2a_pad_cap()（服务层经 s2a_vpad_set_cap 设）
// 玩家 1 那只消失、复查期（iOS 200 ms）里新接上的手柄（ids）不算「还在原槽」：复查确认它真走了之后、分槽之前清掉它们的旧槽，按新来的重排（#2244：
//   合并的 Joy-Con 拆成两只，原先落玩家 2、3、玩家 1 空着）。复查期之前就在线的不在 ids 里，原槽不动
void s2a_slot_forget(const void **prev, const void *const *ids, int n, int max);
void s2a_slot_rank_cap(int *rank, int count, int cap);
int s2a_pad_cap(void);
void s2a_vpad_set_cap(int n);
extern void (*volatile s2a_pad_cap_hook)(void);   // 上限变化时调（可为空）

// 分配玩家的顺序表（#520 E；启动器写 ~/Library/Application Support/S2Arm/pad-order.json，宿主读）：
//   entry 依次是 P1、P2…——NS2 手柄写通道玩家号（ns2_player ≥ 0），系统手柄写名字 + 同名第几只（ns2_player = -1）；
//   dropped = 分配时在线却没登记的手柄（保持连接、游戏不给玩家位；NS2 手柄写通道玩家号、系统手柄写名字 + 第几只；之后新连上的照常排在后面）
enum { S2A_PAD_ORDER_MAX = 8, S2A_PAD_ORDER_UNLISTED = 100, S2A_PAD_ORDER_DROPPED = -1 };
// 键盘也能当一位玩家（分配时按任一键登记）：entry 的 ns2_player 写 S2A_PAD_ORDER_KEYBOARD；排第几同手柄
// 一代 Joy-Con 按设备当玩家（D2）：单只 name = 设备 id（序列号，蓝牙地址）；按设备读的一对 name = 「左 id|右 id」。几套都行，各占一位
// 空槽占位（S2A_PAD_ORDER_EMPTY）：该槽手柄暂时断开，保持后面玩家在原位不变
enum { S2A_PAD_ORDER_KEYBOARD = -2, S2A_PAD_ORDER_GEN1 = -3, S2A_PAD_ORDER_GEN1_PAIR = -4, S2A_PAD_ORDER_EMPTY = -5 };
typedef struct { int ns2_player; char name[64]; int index; } s2a_pad_order_entry;
typedef struct { int count, dropped_count; s2a_pad_order_entry entry[S2A_PAD_ORDER_MAX], dropped[S2A_PAD_ORDER_MAX]; } s2a_pad_order;
// 一只手柄排第几（0 起）；表里没有 → S2A_PAD_ORDER_UNLISTED（排在表里的后面，彼此照原顺序）；被 dropped → S2A_PAD_ORDER_DROPPED（不进槽位）
int s2a_pad_order_rank(const s2a_pad_order *order, int ns2_player, const char *name, int index);   // 键盘：ns2_player = S2A_PAD_ORDER_KEYBOARD；一代：GEN1 / GEN1_PAIR + name
// 按顺序表排一拍里在线的手柄（Mac front_mac.m 与 iOS ios/controller.m 共用）：第 j 只的身份 = ns2_player[j]（NS2 通道玩家号 / KEYBOARD / GEN1… / -1 = 系统手柄）
//   + group[j]（系统手柄名字，用来数「同名第几只」，可 NULL）+ key[j]（一代按设备的 id，非 NULL 时代替名字去比；key 整个可传 NULL）。
//   keep[k] = 排好后第 k 只是原来的第几只（表里的按表顺序在前，没列的照原顺序接在后面，没分配的去掉），rank[k] = 它排第几（没列 = UNLISTED）；返回留下几只
enum { S2A_PAD_ARRANGE_MAX = 32 };
int s2a_pad_order_arrange(const s2a_pad_order *order, int count, const int *ns2_player, const char *const *group, const char *const *key, int *keep, int *rank);

// 原子快照，固定 56 字节。epoch 在切源/前后台切换时变化，旧短按不得跨 epoch 回放。
typedef struct {
    uint64_t notification_seq, input_epoch, host_timestamp_us, read_timestamp_us;
    uint32_t buttons, source;
    int32_t axes[4];
} s2a_pad_snapshot;
void s2a_pad_read_ex(s2a_pad_snapshot *out);
uint64_t s2a_pad_now_us(void); // CLOCK_MONOTONIC，wait 与延迟测量使用同一时间轴。
// 锁内重查 observed_seq；绝对单调 deadline 到达返回 0，通知变化返回 1。
int s2a_pad_wait(uint64_t observed_seq, uint64_t deadline_us);
void s2a_pad_wake(void); // Stop/玩家改配也必须改变序号，避免读后等之前丢失通知。
typedef struct {
    uint64_t samples, host_total_us, read_total_us, host_max_us, read_max_us;
} s2a_pad_latency;
void s2a_pad_record_commit(const s2a_pad_snapshot *snapshot);
void s2a_pad_get_latency(s2a_pad_latency *out, int reset);

// iOS 可选导出：游戏侧按符号查询，其他宿主不必提供。
// 运动保持 NS2 原始坐标，单位 g、度/秒；单调接收时间，结构体 32 字节。
typedef struct {
    uint64_t host_timestamp_us;
    float acceleration_x, acceleration_y, acceleration_z;
    float gyro_x, gyro_y, gyro_z;
} s2a_pad_motion;
// 补满采样（#2146）：一次取走一拍累积的全部 IMU 样本（时间升序、消费式）。slot 0 = P1；side 0 = 主路、1 = 另一路。
//   返回 >=0 条数，-1 = 这一格没有可批量的体感源（服务层走单笔路径）。宿主装配取 provider 登记给服务层；
//   没有批量源的宿主（runtime/src/host_main.c 弱定义）回 NULL。
typedef int (*s2a_pad_motion_burst_fn)(int slot, int side, s2a_pad_motion *out, int max);
s2a_pad_motion_burst_fn s2a_pad_motion_burst_provider(void);
uint64_t s2a_pad_rumble_session(void); // 0 = 不可用；重连、前后台切换后会变化。
// 与游戏 VibrationValue 同序，每侧 16 字节；一次提交左右完整帧。
typedef struct {
    float low_amp, low_hz, high_amp, high_hz;
} s2a_pad_vibration;
void s2a_pad_set_rumble_pair(uint64_t session, const s2a_pad_vibration values[2]);
void s2a_pad_set_rumble(uint64_t session, unsigned side, float low_amp, float low_hz, float high_amp, float high_hz);
void s2a_pad_stop_rumble(uint64_t session);
void s2a_pad_set_motion_enabled(int enabled);
int s2a_pad_read_motion(s2a_pad_motion *out);
// 可选：左右两路体感（Mac Joy-Con HID）。返回写入条数 0..2；out[0]=左、out[1]=右。没有此导出时服务层只走 s2a_pad_read_motion。
int s2a_pad_read_motion_pair(s2a_pad_motion out[2]);
// 可选（Mac）：Joy-Con 2 光学鼠标，一侧一份。side 0 = 左只、1 = 右只、0xff = 这一侧没连；
//   known = 有鼠标读数：x / y 是手柄报告的绝对坐标（16 位、会回绕，服务层求差），distance = 离开桌面的距离（0 = 贴着桌面）。
//   没有此导出时服务层不写 Jcms 缓冲（游戏认为没有 Joy-Con 2）
typedef struct {
    uint64_t host_timestamp_us;
    int16_t x, y;
    uint16_t distance;
    uint8_t side, known;
} s2a_pad_mouse;
// 左右各一份。返回连着几侧（0 = 没有 Joy-Con 2）；out[0] 左只、out[1] 右只，没连的那侧 side = 0xff
int s2a_pad_read_mouse_pair(s2a_pad_mouse out[2]);

// R5：HID 键盘区原始键态（读键盘区的游戏原先只看得到 ActivateKeyboard 时的 17 条空条目，快捷键类游戏按什么都没反应）。
//   keys 位图按 HID usage 码置位（A=0x04…Z=0x1D、F1=0x3A…、修饰键 LeftControl/LeftShift/LeftAlt=0xE0–0xE2，同 Ryujinx 键盘路径）；
//   modifiers 位序同服务层 KeyboardModifier（Control=1、Shift=2、LeftAlt=4、CapsLock=0x100）。
//   与手柄状态同一把锁：按键事件先 s2a_kb_update 落键态、再 s2a_pad_update 唤醒泵，泵醒来读到的就是同一拍键态；
//   位图变化也会唤醒（不动延迟统计的时间戳），没映射进手柄按键的键不必等 16 ms 心跳。宿主不喂则恒为空，键盘区同改前。
void s2a_kb_update(const uint64_t keys[4], uint32_t modifiers);
void s2a_kb_read(uint64_t keys_out[4], uint32_t *modifiers);   // 服务层 InputPump 每次 HID 提交读一次
// 一代 Joy-Con / Pro 的 HID 震动（#520 E，macOS GameController 不给任天堂一代手柄 haptics 时走 macos/joycon_imu.m）：
//   一侧的低频 / 高频振幅与频率 → 报告里那一侧的 4 字节（标准编码：高频 81.75–1252 Hz、低频 40.875–626 Hz，振幅 0–1）。振幅 0 = 中性 00 01 40 40
void s2a_joycon1_rumble_encode(s2a_pad_vibration v, uint8_t out[4]);

// 一代 Joy-Con / Pro 的 HID 输入报告解析（#520 D2，按设备分：两只被 macOS 合成一个时也各算一位玩家）。
//   解析照 #592（lucaAce1024）的 decode_pad 与公开的协议整理（dekuNukem Nintendo_Switch_Reverse_Engineering bluetooth_hid_notes；
//   SDL hidapi_switch、Linux hid-nintendo 同一套位）：标准全报告 0x30（按键 3 字节 + 12 位摇杆）、简单报告 0x3F（只有按键）。
//   pid：0x2006 左只 / 0x2007 右只 / 0x2009 Pro。buttons 用宿主 16 位次序（东 南 北 西 LS RS L R ZL ZR + − ←↑→↓，同 front_mac.m sample_ns2_state）：
//   单只照横握视角（左只十字键当 ABXY、SL / SR 当 L / R），Pro 照原样；side 另报这只自己的 SL / SR（bit0 SL、bit1 SR）与 L / R 肩键（bit2，分配玩家认手势用）。
//   报告不认识 / 太短回 0
enum { S2A_JC1_SIDE_SL = 1, S2A_JC1_SIDE_SR = 2, S2A_JC1_SIDE_SHOULDER = 4 };
int s2a_joycon1_decode(int pid, const uint8_t *report, size_t length, uint32_t *buttons, int32_t sticks[4], int *side);
// 按设备读的一对一代 Joy-Con（D2，多套一代时每对一位玩家）：两只各自最近一笔标准全报告去掉报告号后的前 11 字节
//   （计时、电量、按键 3 字节、左摇杆 3 字节、右摇杆 3 字节）拼成一份 Pro 布局的报告——右只的第 1 个按键字节 + 左只的第 3 个 + 共用字节相或、左只的左摇杆 + 右只的右摇杆——
//   照 Pro 解析（竖握，同 macOS 合成的那一对）。某一只没有报告传 NULL（那半边当没按、摇杆居中）
enum { S2A_JC1_RAW = 11 };
void s2a_joycon1_pair_decode(const uint8_t *left, const uint8_t *right, uint32_t *buttons, int32_t sticks[4]);
// 一代 Joy-Con 摇杆校准：每支的中心与行程都不同（真机录制 runtime/tests/fixtures/joycon1：中心偏 200、行程约 1100），照 2048 ± 2048 换算推到底只有四成多。
//   手柄里存着出厂值（0x603D / 0x6046）、用户重新校准过的值（0x8012 / 0x801D，前两字节 B2 A1 才有效）与行程比例（0x6086 / 0x6098）。
//   next 给下一段还没读到的地址（子命令 0x10），都读到了回 0；reply 吃 0x21 应答；apply 把一笔报告去掉报告号后的摇杆字节改写成中心 2048、满行程 ±2047，
//   之后照常解析。没读到 / 数值不合理就不改（同原先）
typedef struct { uint16_t cx, cy, xp, xn, yp, yn; } s2a_jc1_stick_cal;
typedef struct { s2a_jc1_stick_cal factory, user; uint16_t ratio; uint8_t answered; } s2a_jc1_cal;
int s2a_joycon1_cal_next(int pid, const s2a_jc1_cal *cal, uint32_t *address, uint8_t *size);
void s2a_joycon1_cal_reply(int pid, s2a_jc1_cal *cal, const uint8_t *report, size_t length);
void s2a_joycon1_cal_apply(int pid, const s2a_jc1_cal *cal, uint8_t raw[S2A_JC1_RAW]);

#endif
