# native-test-dirty_fault_stack：缺页换栈（信号栈小的线程写受保护页不撞保护页；大信号栈线程不换栈）+ 负对照（不换栈时同场景崩）
NATIVE_TEST_OWN += dirty_fault_stack
.PHONY: native-test-dirty_fault_stack
native-test-dirty_fault_stack:   # 写跟踪缺页换栈：不需要 GPU / 游戏
	@mkdir -p $(BUILD)/tests
	$(CC) $(CFLAGS) -DNVN_DIRTY_FAULT_STACK=1 -Iruntime/include -o $(BUILD)/tests/t_dirty_fault_stack graphics/nvn/tests/t_dirty_fault_stack.c graphics/nvn/gfx/nvn/nvn_dirty.c -lpthread
	$(CC) $(CFLAGS) -DNVN_DIRTY_FAULT_STACK=0 -Iruntime/include -o $(BUILD)/tests/t_dirty_fault_stack_neg graphics/nvn/tests/t_dirty_fault_stack.c graphics/nvn/gfx/nvn/nvn_dirty.c -lpthread
	$(BUILD)/tests/t_dirty_fault_stack
	@echo '【负对照开始】不换栈（改前）：小信号栈线程缺页处理撞保护页'
	$(BUILD)/tests/t_dirty_fault_stack_neg
	@echo '【负对照结束】'
TEST_TARGETS += native-test-dirty_fault_stack
