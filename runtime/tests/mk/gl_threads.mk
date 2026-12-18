# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
# 多线程进 GL：进程级 GL 锁（D-9ETK）；真 EGL / GL / Metal。
NATIVE_TEST_OWN += gl_threads
# 同一条规则另出 t_gl_threads_timing（runtime/tests/mk/nvn_timing.mk 用，计时档判墙钟上沿；和本组并行不写同一个文件）
ifeq ($(S2A_UNAME),Darwin)
$(BUILD)/tests/t_gl_threads $(BUILD)/tests/t_gl_threads_timing: graphics/nvn/tests/t_gl_threads.m $(NVN_TEST_HOST_OBJS) $(NVN_TEST_LIB) $(NVN_TEST_WIDEN)
	@mkdir -p $(BUILD)/tests
	$(CC) $(CFLAGS) -fobjc-arc $(NATIVE_INC) -Igraphics/nvn/gfx/nvn/include -o $@ $< $(NVN_TEST_HOST_OBJS) $(NVN_TEST_LIB) $(NVN_TEST_WIDEN) -Wl,-rpath,@executable_path/nvn/widen $(NVN_TEST_WEAK) -framework Metal -framework Foundation -framework QuartzCore -framework CoreGraphics -framework ImageIO -framework UniformTypeIdentifiers -lc++
.PHONY: native-test-gl_threads
native-test-gl_threads: $(BUILD)/tests/t_gl_threads
	$(BUILD)/tests/t_gl_threads
	@echo '✓ t_gl_threads'
TEST_TARGETS += native-test-gl_threads
endif
