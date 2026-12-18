# native-test-cpatch_reloc：社区补丁数据写入碰重定位槽（runtime/tests/t_cpatch_reloc.c），与 t_cpatch 同样链 cpatch.c + 平台层
NATIVE_TEST_OWN += cpatch_reloc
.PHONY: native-test-cpatch_reloc
native-test-cpatch_reloc:
	@mkdir -p $(BUILD)/tests
	$(CC) $(CFLAGS) $(NATIVE_INC) -DS2A_UNIT_TEST -o $(BUILD)/tests/t_cpatch_reloc runtime/tests/t_cpatch_reloc.c runtime/src/cpatch.c platform/apple/plat_apple.c $(S2A_HOST_WEAK)
	$(BUILD)/tests/t_cpatch_reloc
TEST_TARGETS += native-test-cpatch_reloc
