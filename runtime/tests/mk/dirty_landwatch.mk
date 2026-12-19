# native-test-dirty_landwatch：GPU 写完不主动落回的读陷阱（nvn_dirty.c nvn_dirty_lw_*，#2560）——真 PROT_NONE、真缺页，不需要 GPU / 游戏；只在苹果（别名映射走 vm_remap）
NATIVE_TEST_OWN += dirty_landwatch
.PHONY: native-test-dirty_landwatch
native-test-dirty_landwatch:
	@mkdir -p $(BUILD)/tests
	$(CC) $(CFLAGS) -Iruntime/include -o $(BUILD)/tests/t_dirty_landwatch graphics/nvn/tests/t_dirty_landwatch.c graphics/nvn/gfx/nvn/nvn_dirty.c -lpthread
	$(BUILD)/tests/t_dirty_landwatch
TEST_TARGETS += native-test-dirty_landwatch
