# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
# native-test-funcstart：地址越过最近有名符号时找真正所在的无符号函数（runtime/include/s2a_funcstart.h；崩溃现场 / 线程转储 / 采样共用）。
#   去掉局部符号才能造出发布物的样子：Mac strip -x（同发布物），Linux 只导出全局符号（-rdynamic，static 函数不进 .dynsym）
NATIVE_TEST_OWN += funcstart
.PHONY: native-test-funcstart
native-test-funcstart:
	@mkdir -p $(BUILD)/tests
	$(CC) $(CFLAGS) $(NATIVE_INC) $(S2A_RDYN) -o $(BUILD)/tests/t_funcstart runtime/tests/t_funcstart.c -ldl
	$(if $(filter Darwin,$(S2A_UNAME)),strip -x $(BUILD)/tests/t_funcstart)
	$(BUILD)/tests/t_funcstart
TEST_TARGETS += native-test-funcstart
