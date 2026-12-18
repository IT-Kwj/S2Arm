// Android Performance Hint (ADPF): one measured worker thread, no CPU affinity
// policy. Frame correlation is by sequence: the direct shim tags every job with
// the frame it executes in, so a span can only be reported against the present
// that actually depended on it — never a present interval mistaken for work.
// Vulkan 完成线程只补下列基础名单的空位。
// 图形会话只纳入呈现线程和登记的录制线程。普通 CPU 会话保留原有线程选择。
// 默认取近 5 秒滑窗内最短帧周期计算目标，调试入口 debug.s2a.adpf_target_win=0 改用当前帧周期。
// 图形会话用同一帧的 CPU 时钟、GPU 时间戳和完成围栏上报。
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
void s2a_adpf_set_foreground(int foreground);
void s2a_adpf_set_surface(int present);
// A queued translation job is about to execute on this thread, tagged with the
// frame sequence it belongs to. The first job of a frame opens its work span;
// later jobs of the same frame are ignored (the span is a wall-clock critical
// path, not a sum of job durations).
void s2a_adpf_work_begin(uint64_t seq);
// 回放队列已送完这一帧的客体命令，准备呈现。图形会话在此更新生命周期并取已完成样本。
void s2a_adpf_frame_end(int64_t target_ns, uint64_t seq);
// 上屏调用返回后确认呈现段是否被接纳。失败的帧不进入控制器。
void s2a_adpf_present_result(uint64_t seq, int accepted);
void s2a_adpf_discard(void);
// 调用线程是常驻的帧线程（录制线程起点调一次）：会话有名额时优先纳入，不靠忙线程扫描的阈值。
void s2a_adpf_pin_self(void);
// Vulkan 完成线程在入口和退出时配对调用。只登记 ADPF，不改变亲和性。
void s2a_adpf_completion_self(int active);
// 录制时记图形会话与帧号。只把成功段计入同一帧，呈现围栏给出完成时刻。
uint64_t s2a_adpf_gpu_session(void);
uint64_t s2a_adpf_gpu_seq(void);
void s2a_adpf_gpu_segment(uint64_t epoch, uint64_t seq, uint64_t gpu_ns, int measured);
void s2a_adpf_gpu_frame_end(uint64_t epoch, uint64_t seq, uint64_t completed_ns);
// 普通会话保留 nvk_diag 的 GPUTIME 位 的诊断段结算。图形会话使用带帧号的入口。
void s2a_adpf_legacy_gpu_segment(uint64_t gpu_ns);
void s2a_adpf_legacy_gpu_frame_end(void);

// ---- 纯函数（宿主测试直接喂输入）----
// 基础目标为传入周期的 3/4。调用方先按滑窗开关选择周期。
int64_t s2a_adpf_target_ns(int64_t frame_period_ns);
// 忙线程挑选：must 里的线程先入（去重），其余按两次扫描间的 utime+stime 增量从大到小，
// 增量 ≥ 15% 一个核（wall_ns 内）且上次扫描时已在的才入，合计最多 max 条。返回条数。
struct s2a_adpf_task { int32_t tid; uint64_t ticks; };
int s2a_adpf_pick_threads(const struct s2a_adpf_task *cur, int ncur, const struct s2a_adpf_task *prev, int nprev,
                          uint64_t wall_ns, long hz, const int32_t *must, int nmust, int32_t *out, int max);
// The live session has successfully reported work for the recorded frame thread.
int s2a_adpf_session_active(void);
// Close an invisible renderer without changing the host lifecycle state.
void s2a_adpf_invisible(void);
void s2a_adpf_stop(void);
#ifdef S2A_ADPF_TEST
void s2a_adpf_test_reset(void);
#endif
#ifdef __cplusplus
}
#endif
