# native-test-nvn_pool_owner：本单测的构建规则（runtime/build.mk 末尾按 runtime/tests/mk/*.mk 收进来；新单测只新增一个分片，不改 build.mk）
NATIVE_TEST_OWN += nvn_pool_owner
ifeq ($(S2A_UNAME),Darwin)
# 遗留池登记（12-18）：同一池对象没 Finalize 又 Initialize 按对象顶替；拷贝的池对象、同起点两个活池、被已还掉内存的池盖住各记一条遗留
$(BUILD)/tests/t_nvn_pool_owner: graphics/nvn/tests/t_nvn_pool_owner.m graphics/nvn/gfx/nvn/nvn_protos.h graphics/nvn/gfx/nvn/include/nvn.h $(NVN_TEST_HOST_OBJS) $(NVN_TEST_LIB) $(NVN_TEST_WIDEN)
	$(CC) $(CFLAGS) -fobjc-arc $(NATIVE_INC) -Igraphics/nvn/gfx/nvn -Igraphics/nvn/gfx/nvn/include \
	  -o $@ graphics/nvn/tests/t_nvn_pool_owner.m $(NVN_TEST_HOST_OBJS) $(NVN_TEST_LIB) $(NVN_TEST_WIDEN) \
	  -Wl,-rpath,@executable_path/nvn/widen $(NVN_TEST_WEAK) \
	  -framework Metal -framework Foundation -framework QuartzCore -framework CoreGraphics \
	  -framework ImageIO -framework UniformTypeIdentifiers -lc++
.PHONY: native-test-nvn_pool_owner
native-test-nvn_pool_owner: $(BUILD)/tests/t_nvn_pool_owner
	$(BUILD)/tests/t_nvn_pool_owner
TEST_TARGETS += native-test-nvn_pool_owner
endif
