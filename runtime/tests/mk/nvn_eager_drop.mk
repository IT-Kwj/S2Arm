# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
# native-test-nvn_eager_drop：gpu_land_eager 悬垂根修回归（zn/wn/n 循环解锁 g_smu 后仍解引用已被 nvn_be_alias_drop_pool 释放的池 → race-UAF / SIGBUS）。
#   #include 式整份编译 nvn_mtl.m（__INCLUDE_LEVEL__>0 才有收集后交错点 g_eager_test_collected）。-asan 变体整链 -fsanitize=address：
#   修前裸读 p->mem 报 heap-use-after-free、修后据 g_alias 跳过零 UAF；-tsan 变体 -fsanitize=thread 跑并发收集 vs drop 一遍。
NATIVE_TEST_OWN += nvn_eager_drop
ifeq ($(S2A_UNAME),Darwin)
NVN_ED_COMMON = $(CC) $(CFLAGS) $(NVN_ED_SAN) -std=gnu11 -fobjc-arc -Wno-unused-function -Wno-unguarded-availability-new -Wno-unguarded-availability \
	  $(NATIVE_INC) -I$(abspath $(NVN_TEST_DIR)/nvn/gen) -I$(NVN_MTL_VIEW_DIR) -iquote . -fno-common -Igraphics/nvn/host -Igraphics/nvn/gfx/nvn -Igraphics/nvn/gfx/nvn/include -Igraphics/nvn/third_party/vulkan-headers/include
NVN_ED_LINK = $(NVN_TEST_HOST_OBJS) $(NVN_TEST_LIB) $(NVN_TEST_WIDEN) -Wl,-rpath,@executable_path/nvn/widen $(NVN_TEST_WEAK) \
	  -framework Metal -framework Foundation -framework QuartzCore -framework CoreGraphics -framework ImageIO -framework UniformTypeIdentifiers -lc++
$(BUILD)/tests/t_nvn_eager_drop: graphics/nvn/tests/t_nvn_eager_drop.m $(NVN_MTL_DEPS) $(NVN_TEST_HOST_OBJS) $(NVN_TEST_LIB) $(NVN_TEST_WIDEN)
	$(NVN_ED_COMMON) -o $@ graphics/nvn/tests/t_nvn_eager_drop.m $(NVN_ED_LINK)
.PHONY: native-test-nvn_eager_drop native-test-nvn_eager_drop-asan native-test-nvn_eager_drop-tsan
native-test-nvn_eager_drop: $(BUILD)/tests/t_nvn_eager_drop
	$(BUILD)/tests/t_nvn_eager_drop
native-test-nvn_eager_drop-asan: NVN_ED_SAN = -fsanitize=address -g
native-test-nvn_eager_drop-asan: $(NVN_MTL_DEPS)
	@mkdir -p $(BUILD)/tests
	$(NVN_ED_COMMON) -o $(BUILD)/tests/t_nvn_eager_drop_asan graphics/nvn/tests/t_nvn_eager_drop.m $(NVN_ED_LINK)
	$(BUILD)/tests/t_nvn_eager_drop_asan
native-test-nvn_eager_drop-tsan: NVN_ED_SAN = -fsanitize=thread -g
native-test-nvn_eager_drop-tsan: $(NVN_MTL_DEPS)
	@mkdir -p $(BUILD)/tests
	$(NVN_ED_COMMON) -o $(BUILD)/tests/t_nvn_eager_drop_tsan graphics/nvn/tests/t_nvn_eager_drop.m $(NVN_ED_LINK)
	$(BUILD)/tests/t_nvn_eager_drop_tsan
TEST_TARGETS += native-test-nvn_eager_drop
endif
