# native-test-nvn_vpool_span：本单测的构建规则（runtime/build.mk 末尾按 runtime/tests/mk/*.mk 收进来；新单测只新增一个分片，不改 build.mk）
NATIVE_TEST_OWN += nvn_vpool_span
ifeq ($(S2A_UNAME),Darwin)
# #2696 虚拟池跨几段物理内存的绑定：写与读同一 Metal 对象、同一份物理页（hle_nvn.c vsh_* 视图）；编码线程 0 / 1 各跑一遍
$(BUILD)/tests/t_nvn_vpool_span: graphics/nvn/tests/t_nvn_vpool_span.m graphics/nvn/gfx/nvn/nvn_mtl.m $(NVN_TEST_HOST_OBJS) $(NVN_MTL_VIEW_LIB) $(NVN_TEST_LIB) $(NVN_TEST_WIDEN)
	$(CC) $(CFLAGS) -std=gnu11 -fobjc-arc -Wno-unused-function -Wno-unguarded-availability-new -Wno-unguarded-availability \
	  $(NATIVE_INC) -Igraphics/nvn/host -Igraphics/nvn/gfx/nvn -Igraphics/nvn/gfx/nvn/include -Igraphics/nvn/third_party/vulkan-headers/include \
	  -o $@ graphics/nvn/tests/t_nvn_vpool_span.m $(NVN_TEST_HOST_OBJS) $(NVN_MTL_VIEW_LIB) $(NVN_TEST_LIB) $(NVN_TEST_WIDEN) \
	  -Wl,-rpath,@executable_path/nvn/widen $(NVN_TEST_WEAK) \
	  -framework Metal -framework Foundation -framework QuartzCore -framework CoreGraphics \
	  -framework ImageIO -framework UniformTypeIdentifiers -lc++
.PHONY: native-test-nvn_vpool_span
native-test-nvn_vpool_span: $(BUILD)/tests/t_nvn_vpool_span
	DM_NVN_ENC_THREAD=0 $(BUILD)/tests/t_nvn_vpool_span
	DM_NVN_ENC_THREAD=1 $(BUILD)/tests/t_nvn_vpool_span
TEST_TARGETS += native-test-nvn_vpool_span
endif
