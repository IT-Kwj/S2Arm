# native-test-sbsz_gpu：指针式存储缓冲（SBUFQ / SBUFU）长度表在真 Metal GPU 上把越界访问夹在推送大小内（12-18 D-6NRB，nvn_refl.h nvn_sbsz_ptr）
NATIVE_TEST_OWN += sbsz_gpu
ifeq ($(S2A_UNAME),Darwin)
$(BUILD)/tests/t_sbsz_gpu: graphics/nvn/tests/t_sbsz_gpu.m graphics/nvn/gfx/nvn/nvn_refl.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -fobjc-arc -Iruntime/include -o $@ graphics/nvn/tests/t_sbsz_gpu.m -framework Metal -framework Foundation
.PHONY: native-test-sbsz_gpu
native-test-sbsz_gpu: $(BUILD)/tests/t_sbsz_gpu
	$(BUILD)/tests/t_sbsz_gpu
TEST_TARGETS += native-test-sbsz_gpu
endif
