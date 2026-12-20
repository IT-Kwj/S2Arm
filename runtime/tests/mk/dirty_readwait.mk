# native-test-dirty_readwait：回写读时等（nvn_dirty.c nvn_dirty_rw_*）——真 PROT_NONE、真缺页，不需要 GPU / 游戏
NATIVE_TEST_OWN += dirty_readwait
DIRTY_RW_CC = $(CC) $(CFLAGS) -DS2A_TEST_DIRTY_RW -Iruntime/include graphics/nvn/tests/t_dirty_readwait.c graphics/nvn/gfx/nvn/nvn_dirty.c runtime/src/direct_host.c -lpthread
.PHONY: native-test-dirty_readwait
native-test-dirty_readwait:
	@mkdir -p $(BUILD)/tests
	$(DIRTY_RW_CC) -o $(BUILD)/tests/t_dirty_readwait
	timeout 10 $(BUILD)/tests/t_dirty_readwait
	python3 graphics/nvn/tests/dirty_readwait_mutation_test.py $(DIRTY_RW_CC)
TEST_TARGETS += native-test-dirty_readwait
