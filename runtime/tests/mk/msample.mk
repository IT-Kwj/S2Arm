# native-test-msample：malloc 按调用点采样（runtime/src/msample.c）的估值对不对；负对照把 realloc 原地扩改回「不减旧那份」，必须报红在原地扩那条
#   负对照读到的判据行缩进再打：runtime/gate.sh 见顶格「✗ t_」就判组红，不看负对照标记（12-18 第一次入车因此被退回）
#   编法同 runtime/build.mk 的通用单测规则（测试源在前：Darwin 按链接顺序跑构造函数，测试里 setenv 打开采样要先于 msample.c 的构造函数）
NATIVE_TEST_OWN += msample
ifeq ($(S2A_UNAME),Darwin)
.PHONY: native-test-msample
native-test-msample:
	@mkdir -p $(BUILD)/tests
	$(CC) $(CFLAGS) $(NATIVE_INC) -DS2A_UNIT_TEST -o $(BUILD)/tests/t_msample runtime/tests/t_msample.c runtime/src/msample.c $(S2A_HOST_WEAK)
	$(BUILD)/tests/t_msample
	@echo "【负对照开始】原地扩不减旧那份（改前写法）"
	@o=$(BUILD)/tests/msample_negctl; \
	  sed 's/    if (freed) { os_unfair_lock_lock/    if (freed \&\& freed != got) { os_unfair_lock_lock/' runtime/src/msample.c > "$$o.c" || exit 1; \
	  [ "$$(grep -c 'if (freed && freed != got) { os_unfair_lock_lock' "$$o.c")" = 1 ] || { echo "✗ 负对照没改到（锚点变了）"; exit 1; }; \
	  $(CC) $(CFLAGS) $(NATIVE_INC) -DS2A_UNIT_TEST -o "$$o" runtime/tests/t_msample.c "$$o.c" $(S2A_HOST_WEAK) || exit 1; \
	  "$$o" > "$$o.out" 2>&1; rc=$$?; grep '✗\|✓' "$$o.out" | sed 's/^/  负对照读到：/'; \
	  [ $$rc != 0 ] && grep -q '✗ 原地扩' "$$o.out" || { echo "✗ 负对照应红在原地扩那条（rc=$$rc）"; exit 1; }
	@echo "【负对照结束】"
TEST_TARGETS += native-test-msample
endif
