# native-test-dirty_grid：保护块切点落在绝对地址网格上（池生灭不累积切点、切点上界、分块 0 不变）
NATIVE_TEST_OWN += dirty_grid
.PHONY: native-test-dirty_grid
native-test-dirty_grid:   # 写跟踪切点网格：不需要 GPU / 游戏
	@mkdir -p $(BUILD)/tests
	$(CC) $(CFLAGS) -Iruntime/include -o $(BUILD)/tests/t_dirty_grid graphics/nvn/tests/t_dirty_grid.c graphics/nvn/gfx/nvn/nvn_dirty.c
	$(BUILD)/tests/t_dirty_grid
TEST_TARGETS += native-test-dirty_grid
