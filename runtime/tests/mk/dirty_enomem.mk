# native-test-dirty_enomem：段数上限安全阀（解保护回 ENOMEM 不崩、整串记脏、该池停跟踪、别的池不受牵连）
NATIVE_TEST_OWN += dirty_enomem
.PHONY: native-test-dirty_enomem
native-test-dirty_enomem:   # 写跟踪安全阀：不需要 GPU / 游戏
	@mkdir -p $(BUILD)/tests
	$(CC) $(CFLAGS) -Iruntime/include -o $(BUILD)/tests/t_dirty_enomem graphics/nvn/tests/t_dirty_enomem.c graphics/nvn/gfx/nvn/nvn_dirty.c
	$(BUILD)/tests/t_dirty_enomem
TEST_TARGETS += native-test-dirty_enomem
