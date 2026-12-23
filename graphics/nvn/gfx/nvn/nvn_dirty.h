// Write-protect dirty-page tracking for guest memory (nvn_dirty.c)
#pragma once
#include <stddef.h>
#include <stdint.h>

extern int (*nvn_dirty_far_fn)(uint64_t a, uint64_t n);          // 远端别名区判定（宿主填）：登记时远端池不登记、不加写保护
void nvn_dirty_add_range(const void *mem, size_t size);           // Register a memory pool as a tracked range (the first call registers the page-fault hook and the host pre-write hook)
void nvn_dirty_stat(int *live, int *peak, int *cap);                // number of registered memory pools, peak, tracking table capacity (for the memory readout line)
void nvn_dirty_remove_range(const void *mem);                     // Pool destruction: restore protected pages to writable and mark invalid
void nvn_dirty_add_range_obj(const void *obj, const void *mem, size_t size);   // 游戏池：按池对象登记 / 注销（同起点的两个池对象各有各的区间；不带 _obj 的是宿主自己登记的，对象为空）
void nvn_dirty_remove_range_obj(const void *obj, const void *mem);
int nvn_dirty_tracked(const void *addr, size_t len);
void nvn_dirty_protect(const void *addr, size_t len);              // Set the covered pages read-only
// 同 nvn_dirty_protect，但先做只读 acquire 预过滤避免已 PG_PROT 页发无谓 CAS RMW，
// 且返回 1 当且仅当 [addr, addr+len) 覆盖的每一页均已落锁 PG_PROT 且跟踪可靠（无并发 PG_BUSY / 无 mprotect 失败）。
int nvn_dirty_protect_armed(const void *addr, size_t len);
// 保护分块（页数，相对所属映射起点对齐）。0 = 逐页（共享默认，与 main 一致；Apple 路径也编本文件）。
// 安卓直连在第一次纹理上传前设 1 MiB（debug.s2a.chunk_kb 可调），避免逐页 mprotect 切碎 AHB 映射。
// 换底（AHB 换页）后重建跟踪：原地重置状态、发布新映射代际、按分块重新加保护。
// 返回 1 = 已替换；0 = 该地址本来没有跟踪条目（调用方应走 add_range）。
int nvn_dirty_replace_range(const void *mem, size_t size);
// 映射代际：每次 add/remove/replace 后变化，缓存据此重新验证句柄与保护状态。
uint64_t nvn_dirty_mapping_generation(void);
// 脏页追加日志（#1501 A②）：须在任何池登记前配置；失败（已有活池 / 原子操作非无锁）返回 0，调用方沿用逐页核对。
// 每次一页从只读变可写就追加一条 [a, b)（宿主页对齐地址，在页变可写之前发布）。
int nvn_dirty_log_configure(int enabled);
// 起游标：之后的事件才算。返回 0 = 这个范围没有可用日志（未启用 / 保留量用尽 / 与别的池重叠 / 换底过 / 跟踪不可靠）。
int nvn_dirty_log_open(const void *span, uint64_t *ident, uint64_t *cursor);
// 把游标之后的事件逐条交给 fn（可能重复，调用方按幂等处理），游标前移。返回 0 = 不可用或丢过事件（环绕）：
// 调用方必须按逐页代号重建自己的状态，再 nvn_dirty_log_open 重新起游标（先起游标、后读代号）。
int nvn_dirty_log_read(const void *span, uint64_t ident, uint64_t *cursor, void (*fn)(void *user, uintptr_t a, uintptr_t b), void *user);
// 日志事件序号（信号安全、无锁）：返回最新「已开始」的事件号；*settled = 1 表示没有事件正在追加（ser == pub 的同一快照）。
// 缺页路径先追加日志、后推页写代号，回放用它在两笔之间判断这段空窗里有没有事件，避免把「日志已记、代号还没推」误判成没变。
uint64_t nvn_dirty_log_serial(int *settled);
// addr 所在页此刻只读（之后的写必然缺页、必然进日志）：1 = 是。加保护被并发的解保护挡住时为 0，调用方不能当已同步。
int nvn_dirty_page_armed(const void *span, const void *addr);
void nvn_dirty_set_chunk_pages(uint32_t pages);
uint32_t nvn_dirty_chunk_pages(void);
// 冷池加保护（MP_REARM）自适应前瞻上限（单位：chunk，0 或 1 = 关闭扩窗，缺省 0，苹果/Mac 零影响；安卓 nvk_session 按 nvk_dirty_rearm_win 设 32）。
// 仅作用于独占大池（!aliases）；发生 MP_FAULT / MP_PROACTIVE 时立退 1 chunk，待冷却期连续无缺页重布防后再恢复冷扩（打中前瞻区则冷却指数翻倍）。
// MP_FAULT / MP_PROACTIVE 解防粒度严格保持 1 chunk 不变。
void nvn_dirty_set_rearm_max_chunks(uint32_t max_chunks);
uint32_t nvn_dirty_rearm_max_chunks(void);
// 代际此刻不可靠：整段解防重试在途或 mprotect 失败未恢复。为 1 时按保守路径查询（视为脏 / 代际 -1）。
int nvn_dirty_tracking_unreliable(void);
// 安全阀触发次数：缺页解保护撞上段数上限（ENOMEM）后改解相连整串只读页、该池停跟踪（每次报红，不是修好）。
uint64_t nvn_dirty_valve_count(void);
// 缺页换栈次数：信号栈小（< 128 KB）的线程缺页时改在本线程专用 256 KB 栈上跑处理链（只在 Linux arm64 编进来，其余平台恒为 0）。
uint64_t nvn_dirty_fault_stack_switches(void);
uint64_t nvn_dirty_now(void);                                      // Current generation: taken before upload, as the stamp of that content
int nvn_dirty_since(const void *addr, size_t len, uint64_t stamp); // Covered pages were written after the stamp -> 1
const void *nvn_dirty_span(const void *addr, size_t len);          // The tracked range holding the span (a handle to keep; NULL = untracked)
int nvn_dirty_since_span(const void *span, const void *addr, size_t len, uint64_t stamp);   // nvn_dirty_since through a kept handle (rechecked, scanned again only if it no longer holds the span)
long nvn_dirty_page_gens(const void *span, const void *addr, size_t len, uint64_t *gens, size_t n);   // write generation of each page of the span (0 = never written); page count, -1 = untracked / over n
// 取范围（find_span）走有序索引，答案与线性扫逐位相同（装得下的范围里槽号最小的），只是不再每问一次扫一遍整张表。
// 调用线程自己的累计：索引答的次数、退回线性扫的次数（写者正在改表 / 复查代际不一致 / 零长度 / 索引不可用）、索引答的那些次一共访问了多少个节点。
void nvn_dirty_span_stats(uint64_t *idx_hits, uint64_t *scans, uint64_t *nodes);
size_t nvn_dirty_page_size(void);                                  // Host page size the tracking works in (16 KB on Apple systems: one page can hold several 4 KB-aligned NVN resources)
long nvn_dirty_written_pages(const void *span, const void *addr, size_t len, uint64_t stamp, uint64_t *bits, size_t nbits);   // bit k = page k of the span written after stamp; returns the page count, -1 = untracked / over nbits
void nvn_dirty_stats(uint64_t *faults, uint64_t *preps);           // Cumulative: number of page faults triggered by game writes, number of pages unprotected before host writes
void nvn_dirty_mp_stats(uint64_t *calls, uint64_t *pages, uint64_t *ns);   // Cumulative: this module's mprotect call count, pages covered, time spent
typedef struct nvn_dirty_mp_breakdown {
    uint64_t rearm_calls, rearm_pages, rearm_ns;
    uint64_t fault_calls, fault_pages, fault_ns;
    uint64_t proact_calls, proact_pages, proact_ns;
    uint64_t widen_calls, widen_extra_chunks, widen_skip_cool, widen_skip_alias, widen_bad_hits;
} nvn_dirty_mp_breakdown;
void nvn_dirty_mp_breakdown_stats(nvn_dirty_mp_breakdown *out);            // Per-cause breakdown (rearm / fault / proact) for long-frame diagnostics
void nvn_dirty_slot_stats(int *live, int *used_slots, uint64_t *adds_total); // Currently live slots, slot table high-water mark, total number of registrations
// 提交后客体地址保持 PROT_NONE，完成线程经共享别名写入，发布完成序号后再解除。
// map/unmap 在会话启动时注入。受保护的宿主访问须在 nowait 作用域内借用别名。
void nvn_dirty_rw_configure(void *(*map)(void *, size_t), void (*unmap)(void *, size_t, uintptr_t));
void nvn_dirty_rw_nowait(int delta);
void nvn_dirty_rw_lock_depth(int delta);
void *nvn_dirty_rw_alias(const void *addr, size_t len);
void nvn_dirty_rw_written(const void *addr, size_t len);
void nvn_dirty_rw_prep(uint64_t addr, uint64_t len);
enum { NVN_DIRTY_RW_ARM, NVN_DIRTY_RW_SKIP, NVN_DIRTY_RW_WAIT_N, NVN_DIRTY_RW_WAIT_US, NVN_DIRTY_RW_WAIT_MAX,
       NVN_DIRTY_RW_TIMEOUT, NVN_DIRTY_RW_HOST, NVN_DIRTY_RW_STALE,
       // 缺页处理各分支（看门现场用：隔一会儿读两次，看哪一支在涨）：进缺页处理的总次数、落回读陷阱命中、回写读时等命中槽（等完 / 别人正改保护，重执行）、
       //   槽解不开交还、跟踪范围里的读缺页当下不可读（RW_FAULT_UNREADABLE，交还）、不归这里（不在跟踪范围或写缺页）；最后一项是最近一次缺页的地址
       NVN_DIRTY_RW_FAULT, NVN_DIRTY_RW_LW, NVN_DIRTY_RW_SLOT, NVN_DIRTY_RW_GIVEUP, NVN_DIRTY_RW_UNREADABLE, NVN_DIRTY_RW_OTHER, NVN_DIRTY_RW_LAST_ADDR,
       NVN_DIRTY_RW_ST_N };
void nvn_dirty_rw_enable(int (*done)(uint64_t fence));
int nvn_dirty_rw_arm(const void *addr, size_t len, uint64_t fence);
void nvn_dirty_rw_land(uint64_t fence);
void nvn_dirty_rw_stall_dump(void);   // 看门现场的读时等一行（非苹果开读时等时由 nvn_dirty_rw_enable 挂到 s2a_crash_wait_dump_register）
void nvn_dirty_rw_stats(uint64_t *out);   // 累计：武装、没武装成、真等次数 / 微秒 / 最长、超时、RW_LOCKED_FAULT、过期缺页重执行
// GPU 写完不主动落回的贴图窗口（苹果直连，#2560）：读陷阱 + 读时当场落回。说明见 nvn_dirty.c「GPU 写完不主动落回的贴图窗口」
//   enable：poke = 有人要落回时叫醒落回线程（信号安全）；backend = 当前线程是直连层自己的（提交 / 落回线程，不许等自己）
enum { NVN_LW_EV_READ = 1, NVN_LW_EV_WRITE = 2, NVN_LW_EV_HOST = 4, NVN_LW_EV_SYS = 8, NVN_LW_EV_SAVE = 16 };   // 谁要的：游戏读 / 写（含宿主写前）/ 宿主代码直接碰 / 宿主服务取视图 / 即时存档（不算有人读）
enum { NVN_LW_ARM, NVN_LW_SKIP, NVN_LW_READ, NVN_LW_WRITE, NVN_LW_HOST, NVN_LW_SYS, NVN_LW_SELF, NVN_LW_WAIT_US, NVN_LW_WAIT_MAX, NVN_LW_TIMEOUT, NVN_LW_FORGET, NVN_LW_ARMED, NVN_LW_HOST_PC, NVN_LW_LETGO, NVN_LW_LETGO_PC, NVN_LW_WO_ARM, NVN_LW_WO_WAIT, NVN_LW_WO_ARMED, NVN_LW_ST_N };   // NVN_LW_ARMED：读 + 写陷阱合计在册；NVN_LW_WO_ARMED：其中写陷阱
// 读 / 写陷阱各自的同时武装上限，各占陷阱槽的一半、互不挤占：读陷阱占满时写陷阱照样挂得上（#2560 GPW-PAGE 真机局：读陷阱常驻 92 个、按合计判上限的写陷阱一个都没挂上）
enum { NVN_LW_RD_CAP = 96, NVN_LW_WO_CAP = 96 };
enum { NVN_LW_WO_HN = 20 };   // 写陷阱等待时长直方图：第 b 桶 = 等了 [2^b, 2^(b+1)) 微秒（0 桶含 < 2）
void nvn_dirty_lw_enable(void (*poke)(void), int (*backend)(void));
int nvn_dirty_lw_arm(const void *addr, size_t len, uint64_t id);
// 写陷阱（GPW-PAGE）：页保持可读、只设只读；游戏 / 宿主写进来时同读陷阱一样先叫落回线程落完、解除，再放行写。读不拦（主动落回的贴图本来就按轮落）
int nvn_dirty_lw_arm_wo(const void *addr, size_t len, uint64_t id);
void nvn_dirty_lw_wo_hist(uint64_t *out);   // NVN_LW_WO_HN 个桶
int nvn_dirty_lw_take(uint64_t *id, int *ev, uintptr_t *lo, uintptr_t *hi);   // [lo, hi)：实际碰到的那几页（整页）
int nvn_dirty_lw_touched(uint64_t id, uintptr_t *lo, uintptr_t *hi);   // 刚解除（2 秒内）的那段是在哪几页上被碰开的；不知道 = 0
void nvn_dirty_lw_release(uint64_t id);
int nvn_dirty_lw_armed(uint64_t id);
void nvn_dirty_lw_forget(const void *p, size_t n);
void nvn_dirty_lw_read_prep(const void *p, size_t n);   // 落完才返回，并记住这段正被服务拿着：同一线程再取 16 段之前不在上面设陷阱
void nvn_dirty_lw_flush(const void *p, size_t n);   // 即时存档读游戏内存前：压着的落完，不算有人读过
int nvn_dirty_lw_hit(const void *p, size_t n);
uintptr_t nvn_dirty_lw_end(uintptr_t a);
const void *nvn_dirty_lw_host(const void *p);
void nvn_dirty_lw_note(const void *p, size_t n);   // 经别名写过、陷阱要留着：只记「写过」
int nvn_dirty_lw_win(const void *p, uintptr_t *lo, uintptr_t *hi);
void nvn_dirty_lw_reap(void);
void nvn_dirty_lw_stats(uint64_t *out);
