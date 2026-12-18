# 进程实占按类拆（s2a_mem_split）：真实 Mach 查询，自己分配已知字节量核各类涨幅与恒等式
NATIVE_TEST_OWN += vawin_memsplit
ifeq ($(S2A_UNAME),Darwin)
.PHONY: native-test-vawin_memsplit
native-test-vawin_memsplit: $(TEST_VAGUARD)
	@mkdir -p $(BUILD)/tests
	$(CC) $(CFLAGS) $(NATIVE_INC) -DS2A_UNIT_TEST -c runtime/src/vawin.c -o $(BUILD)/tests/vawin_memsplit.o
	$(CC) $(CFLAGS) $(NATIVE_INC) -DS2A_UNIT_TEST -o $(BUILD)/tests/t_vawin_memsplit runtime/tests/t_vawin_memsplit.m $(BUILD)/tests/vawin_memsplit.o -fobjc-arc -framework Metal -framework Foundation -Wl,-weak_library,$(TEST_VAGUARD)
	S2A_VAWIN_NORESERVE=1 $(BUILD)/tests/t_vawin_memsplit
TEST_TARGETS += native-test-vawin_memsplit
endif
