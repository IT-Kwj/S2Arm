# native-test-wg_guard：帧间隔工作组按读数进组 / 退组判定（runtime/include/s2a_wg_guard.h，#3041 整进程被挪下性能核）——纯函数，任何平台
NATIVE_TEST_OWN += wg_guard
.PHONY: native-test-wg_guard
native-test-wg_guard:
	@mkdir -p $(BUILD)/tests
	$(CC) $(CFLAGS) -o $(BUILD)/tests/t_wg_guard runtime/tests/t_wg_guard.c
	$(BUILD)/tests/t_wg_guard
TEST_TARGETS += native-test-wg_guard
