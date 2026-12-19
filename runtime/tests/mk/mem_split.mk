# 显存拆账按类拆与前 10 大（生产 nvn_mtl.m 源码 + 真 Metal 设备，graphics/nvn/tests/t_mem_split.m）
NATIVE_TEST_OWN += mem_split
ifeq ($(S2A_UNAME),Darwin)
MEM_SPLIT_SOURCE ?= graphics/nvn/gfx/nvn/nvn_mtl.m
MEM_SPLIT_BINARY ?= $(BUILD)/tests/t_nvn_mem_split
$(MEM_SPLIT_BINARY): graphics/nvn/tests/t_mem_split.m $(MEM_SPLIT_SOURCE) $(NVN_MTL_DEPS) $(dir $(MEM_SPLIT_SOURCE))nvn_session.inc $(NVN_TEST_HOST_OBJS) $(NVN_TEST_LIB) $(NVN_TEST_WIDEN)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -std=gnu11 -fobjc-arc -Wno-unused-function -Wno-unguarded-availability-new -Wno-unguarded-availability \
	  $(NATIVE_INC) -Igraphics/nvn/host -Igraphics/nvn/gfx/nvn -Igraphics/nvn/gfx/nvn/include -Igraphics/nvn/third_party/vulkan-headers/include \
	  -DMEM_SPLIT_SOURCE='"$(abspath $(MEM_SPLIT_SOURCE))"' \
	  -o $@ graphics/nvn/tests/t_mem_split.m $(NVN_TEST_HOST_OBJS) $(NVN_TEST_LIB) $(NVN_TEST_WIDEN) \
	  -Wl,-rpath,@executable_path/nvn/widen $(NVN_TEST_WEAK) \
	  -framework Metal -framework Foundation -framework QuartzCore -framework CoreGraphics \
	  -framework ImageIO -framework UniformTypeIdentifiers -lc++
.PHONY: native-test-mem_split
native-test-mem_split: $(MEM_SPLIT_BINARY)
	$(MEM_SPLIT_BINARY)
TEST_TARGETS += native-test-mem_split
endif
