# native-test-nvn_timing：只能按墙钟判的断言单独成组（12-17 墙钟上限普查）。门禁单独一步「钩子 runtime/gate.sh［nvn_timing］」，
#   在 timing.tsv 里登记、夜间跑；主套件（nvn_replay / nvn_pso_inflight）照跑同样的用例、只判计数 / 先后，不判这几条耗时。
#   回放结算：完成就放（< 1.5 秒，上限 3 秒）；完成不唤醒等的人的实现要睡满上限，计数照样对，只有耗时看得出。
#   管线在途 ⑫（仅苹果）：原编译卡住、抢跑结果在原上限（30 秒）内收到（< 10 秒）；等满原上限才收抢跑结果的实现计数照样对。
#   12-18 runtime/gate.sh 墙钟上沿再拆（主组只判事件 / 计数，下沿照判；这里 S2A_TEST_TIMING=1 加判上沿）：
#   t_gl_threads ②「另一方 20 次清除 < 1 秒」、t_nvn_smg3_stall ⑥「等满卡死阀 300 ms 后 < 1500 ms 返回」、t_nvn_xqueue ⑤「互等 < 2000 ms 完成」、
#   t_nvn_pso_lookahead ⑦「12 条并行编总等待 < 2T（600 ms）」、t_nvn2_codec「外来栅栏提交 < 500 ms 返回」。
#   各出一份 _timing 可执行文件：和主套件两组并行时不写同一个文件。
NATIVE_TEST_OWN += nvn_timing
.PHONY: native-test-nvn_timing
ifeq ($(S2A_UNAME),Darwin)
$(BUILD)/tests/t_nvn_pso_inflight_timing: $(NVN_PSO_INFLIGHT_DEPS)
	$(NVN_PSO_INFLIGHT_CC) -o $@
native-test-nvn_timing: $(BUILD)/tests/t_nvn_pso_inflight_timing $(BUILD)/tests/t_gl_threads_timing $(BUILD)/tests/t_nvn_smg3_stall_timing \
  $(BUILD)/tests/t_nvn_xqueue_timing $(BUILD)/tests/t_nvn_pso_lookahead_timing
NVN_TIMING_PSO = DM_NVN_ENC_THREAD=0 $(BUILD)/tests/t_nvn_pso_inflight_timing --timing && DM_NVN_ENC_THREAD=1 $(BUILD)/tests/t_nvn_pso_inflight_timing --timing
define NVN_TIMING_MAC
$(call NVN2_CODEC_BUILD,$(BUILD)/tests/t_nvn2_codec_timing)
	S2A_TEST_TIMING=1 $(BUILD)/tests/t_gl_threads_timing
	S2A_TEST_TIMING=1 $(BUILD)/tests/t_nvn_smg3_stall_timing
	S2A_TEST_TIMING=1 DM_NVN_ENC_THREAD=0 $(BUILD)/tests/t_nvn_xqueue_timing
	S2A_TEST_TIMING=1 DM_NVN_ENC_THREAD=1 $(BUILD)/tests/t_nvn_xqueue_timing
	S2A_TEST_TIMING=1 $(BUILD)/tests/t_nvn_pso_lookahead_timing
	S2A_TEST_TIMING=1 timeout 60 $(BUILD)/tests/t_nvn2_codec_timing
endef
else
NVN_TIMING_PSO = echo '管线在途 ⑫：只在苹果上编（Metal），本机不跑'
NVN_TIMING_MAC = @echo 'runtime/gate.sh 墙钟上沿五条：只在苹果上编（Metal / VideoToolbox），本机不跑'
endif
native-test-nvn_timing:
	@mkdir -p $(BUILD)/tests
	$(CC) $(CFLAGS) $(NVN_REPLAY_TEST_FLAGS) -o $(BUILD)/tests/t_nvn_replay_timing $(NVN_REPLAY_TEST_SRC) $(NVN_REPLAY_WEAK) -lm
	timeout 60 $(BUILD)/tests/t_nvn_replay_timing --settle-timing
	$(NVN_TIMING_PSO)
	$(NVN_TIMING_MAC)
	@echo '✓ t_nvn_timing：回放结算完成就放（< 1.5 秒）/ 管线在途 ⑫ 抢跑结果原上限内收到（< 10 秒）/ GL 多线程、卡死阀、跨队列互等、并行预编、外来栅栏五条上沿（仅苹果）'
TEST_TARGETS += native-test-nvn_timing
