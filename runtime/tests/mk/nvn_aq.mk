# native-test-nvn_aq：异步回放队列核心（nvn_aq.inc）：顺序、提交点不跑空 / 其余点跑空、最多压一帧、取图按水位、aq_drain、busy/idle、在途调用交还；负对照 sub_lock 不等跑空、等跑空不过安全点、回放时持提交锁各自必红
NATIVE_TEST_OWN += nvn_aq
.PHONY: native-test-nvn_aq
native-test-nvn_aq:   # 只用 pthread：不需要 GPU / 游戏
	@mkdir -p $(BUILD)/tests
	$(CC) $(CFLAGS) -std=gnu11 -Iruntime/include -o $(BUILD)/tests/t_nvn_aq graphics/nvn/tests/t_nvn_aq.c -lpthread
	@echo "【负对照开始】"
	$(CC) $(CFLAGS) -std=gnu11 -Iruntime/include -DAQ_MUTANT_NO_DRAIN -Wno-unused-function -o $(BUILD)/tests/t_nvn_aq_mutant graphics/nvn/tests/t_nvn_aq.c -lpthread
	@if $(BUILD)/tests/t_nvn_aq_mutant > $(BUILD)/tests/t_nvn_aq_mutant.out 2>&1; then echo "✗ t_nvn_aq：负对照（sub_lock 不等跑空）没红"; cat $(BUILD)/tests/t_nvn_aq_mutant.out; exit 1; else grep "✗" $(BUILD)/tests/t_nvn_aq_mutant.out | sed 's/^/  负对照应红：/'; fi
	$(CC) $(CFLAGS) -std=gnu11 -Iruntime/include -DAQ_MUTANT_NO_SAFEPOINT -Wno-unused-function -o $(BUILD)/tests/t_nvn_aq_mutant2 graphics/nvn/tests/t_nvn_aq.c -lpthread
	@if $(BUILD)/tests/t_nvn_aq_mutant2 > $(BUILD)/tests/t_nvn_aq_mutant2.out 2>&1; then echo "✗ t_nvn_aq：负对照（等跑空不过安全点）没红"; cat $(BUILD)/tests/t_nvn_aq_mutant2.out; exit 1; else grep "✗" $(BUILD)/tests/t_nvn_aq_mutant2.out | sed 's/^/  负对照 2 应红：/'; fi
	$(CC) $(CFLAGS) -std=gnu11 -Iruntime/include -DAQ_MUTANT_HOLD_LOCK -Wno-unused-function -o $(BUILD)/tests/t_nvn_aq_mutant3 graphics/nvn/tests/t_nvn_aq.c -lpthread
	@if $(BUILD)/tests/t_nvn_aq_mutant3 > $(BUILD)/tests/t_nvn_aq_mutant3.out 2>&1; then echo "✗ t_nvn_aq：负对照（回放时持提交锁）没红"; cat $(BUILD)/tests/t_nvn_aq_mutant3.out; exit 1; else grep "✗" $(BUILD)/tests/t_nvn_aq_mutant3.out | sed 's/^/  负对照 3 应红：/'; fi
	$(CC) $(CFLAGS) -std=gnu11 -Iruntime/include -DAQ_MUTANT_DEFER_NOW -Wno-unused-function -o $(BUILD)/tests/t_nvn_aq_mutant4 graphics/nvn/tests/t_nvn_aq.c -lpthread
	@if $(BUILD)/tests/t_nvn_aq_mutant4 > $(BUILD)/tests/t_nvn_aq_mutant4.out 2>&1; then echo "✗ t_nvn_aq：负对照（不挂、当场用旧栅栏发布）没红"; cat $(BUILD)/tests/t_nvn_aq_mutant4.out; exit 1; else grep "✗" $(BUILD)/tests/t_nvn_aq_mutant4.out | sed 's/^/  负对照 4 应红：/'; fi
	$(CC) $(CFLAGS) -std=gnu11 -Iruntime/include -DT_MUTANT_QUERY_NO_DRAIN -Wno-unused-function -o $(BUILD)/tests/t_nvn_aq_mutant5 graphics/nvn/tests/t_nvn_aq.c -lpthread
	@if $(BUILD)/tests/t_nvn_aq_mutant5 > $(BUILD)/tests/t_nvn_aq_mutant5.out 2>&1; then echo "✗ t_nvn_aq：负对照（查状态不先等）没红"; cat $(BUILD)/tests/t_nvn_aq_mutant5.out; exit 1; else grep "✗" $(BUILD)/tests/t_nvn_aq_mutant5.out | sed 's/^/  负对照 5 应红：/'; fi
	$(CC) $(CFLAGS) -std=gnu11 -Iruntime/include -DT_MUTANT_XQ_NO_DRAIN -Wno-unused-function -o $(BUILD)/tests/t_nvn_aq_mutant6 graphics/nvn/tests/t_nvn_aq.c -lpthread
	@if $(BUILD)/tests/t_nvn_aq_mutant6 > $(BUILD)/tests/t_nvn_aq_mutant6.out 2>&1; then echo "✗ t_nvn_aq：负对照（跨队列不先跑空）没红"; cat $(BUILD)/tests/t_nvn_aq_mutant6.out; exit 1; else grep "✗" $(BUILD)/tests/t_nvn_aq_mutant6.out | sed 's/^/  负对照 6 应红：/'; fi
	$(CC) $(CFLAGS) -std=gnu11 -Iruntime/include -DT_MUTANT_ACQ_NO_DRAIN -Wno-unused-function -o $(BUILD)/tests/t_nvn_aq_mutant7 graphics/nvn/tests/t_nvn_aq.c -lpthread
	@if $(BUILD)/tests/t_nvn_aq_mutant7 > $(BUILD)/tests/t_nvn_aq_mutant7.out 2>&1; then echo "✗ t_nvn_aq：负对照（取图不跑空）没红"; cat $(BUILD)/tests/t_nvn_aq_mutant7.out; exit 1; else grep "✗" $(BUILD)/tests/t_nvn_aq_mutant7.out | sed 's/^/  负对照 7 应红：/'; fi
	$(CC) $(CFLAGS) -std=gnu11 -Iruntime/include -DT_MUTANT_SW_SKIP -Wno-unused-function -o $(BUILD)/tests/t_nvn_aq_mutant8 graphics/nvn/tests/t_nvn_aq.c -lpthread
	@if $(BUILD)/tests/t_nvn_aq_mutant8 > $(BUILD)/tests/t_nvn_aq_mutant8.out 2>&1; then echo "✗ t_nvn_aq：负对照（SyncWait 挂着也不等）没红"; cat $(BUILD)/tests/t_nvn_aq_mutant8.out; exit 1; else grep "✗" $(BUILD)/tests/t_nvn_aq_mutant8.out | sed 's/^/  负对照 8 应红：/'; fi
	$(CC) $(CFLAGS) -std=gnu11 -Iruntime/include -DAQ_MUTANT_SUBMIT_DRAIN -Wno-unused-function -o $(BUILD)/tests/t_nvn_aq_mutant9 graphics/nvn/tests/t_nvn_aq.c -lpthread
	@if $(BUILD)/tests/t_nvn_aq_mutant9 > $(BUILD)/tests/t_nvn_aq_mutant9.out 2>&1; then echo "✗ t_nvn_aq：负对照（提交点也跑空）没红"; cat $(BUILD)/tests/t_nvn_aq_mutant9.out; exit 1; else grep "✗" $(BUILD)/tests/t_nvn_aq_mutant9.out | sed 's/^/  负对照 9 应红：/'; fi
	$(CC) $(CFLAGS) -std=gnu11 -Iruntime/include -DAQ_MUTANT_NO_FRAME_BOUND -Wno-unused-function -o $(BUILD)/tests/t_nvn_aq_mutant10 graphics/nvn/tests/t_nvn_aq.c -lpthread
	@if $(BUILD)/tests/t_nvn_aq_mutant10 > $(BUILD)/tests/t_nvn_aq_mutant10.out 2>&1; then echo "✗ t_nvn_aq：负对照（上屏不等上一次上屏）没红"; cat $(BUILD)/tests/t_nvn_aq_mutant10.out; exit 1; else grep "✗" $(BUILD)/tests/t_nvn_aq_mutant10.out | sed 's/^/  负对照 10 应红：/'; fi
	$(CC) $(CFLAGS) -std=gnu11 -Iruntime/include -DAQ_MUTANT_ACQ_FULL_DRAIN -Wno-unused-function -o $(BUILD)/tests/t_nvn_aq_mutant11 graphics/nvn/tests/t_nvn_aq.c -lpthread
	@if $(BUILD)/tests/t_nvn_aq_mutant11 > $(BUILD)/tests/t_nvn_aq_mutant11.out 2>&1; then echo "✗ t_nvn_aq：负对照（取图跑空整条队列）没红"; cat $(BUILD)/tests/t_nvn_aq_mutant11.out; exit 1; else grep "✗" $(BUILD)/tests/t_nvn_aq_mutant11.out | sed 's/^/  负对照 11 应红：/'; fi
	$(CC) $(CFLAGS) -std=gnu11 -Iruntime/include -DAQ_MUTANT_FN_HOLD_LOCK -Wno-unused-function -o $(BUILD)/tests/t_nvn_aq_mutant12 graphics/nvn/tests/t_nvn_aq.c -lpthread
	@if $(BUILD)/tests/t_nvn_aq_mutant12 > $(BUILD)/tests/t_nvn_aq_mutant12.out 2>&1; then echo "✗ t_nvn_aq：负对照（事项持锁做）没红"; cat $(BUILD)/tests/t_nvn_aq_mutant12.out; exit 1; else grep "✗" $(BUILD)/tests/t_nvn_aq_mutant12.out | sed 's/^/  负对照 12 应红：/'; fi
	$(CC) $(CFLAGS) -std=gnu11 -Iruntime/include -DAQ_MUTANT_PLAIN_LOCK -Wno-unused-function -o $(BUILD)/tests/t_nvn_aq_mutant13 graphics/nvn/tests/t_nvn_aq.c -lpthread
	@if $(BUILD)/tests/t_nvn_aq_mutant13 > $(BUILD)/tests/t_nvn_aq_mutant13.out 2>&1; then echo "✗ t_nvn_aq：负对照（取锁争用不登记安全等待）没红"; cat $(BUILD)/tests/t_nvn_aq_mutant13.out; exit 1; else grep "✗" $(BUILD)/tests/t_nvn_aq_mutant13.out | sed 's/^/  负对照 13 应红：/'; fi
	$(CC) $(CFLAGS) -std=gnu11 -Iruntime/include -DAQ_MUTANT_CALL_NO_WAIT -Wno-unused-function -o $(BUILD)/tests/t_nvn_aq_mutant14 graphics/nvn/tests/t_nvn_aq.c -lpthread
	@if $(BUILD)/tests/t_nvn_aq_mutant14 > $(BUILD)/tests/t_nvn_aq_mutant14.out 2>&1; then echo "✗ t_nvn_aq：负对照（aq_call 不等做完）没红"; cat $(BUILD)/tests/t_nvn_aq_mutant14.out; exit 1; else grep "✗" $(BUILD)/tests/t_nvn_aq_mutant14.out | sed 's/^/  负对照 14 应红：/'; fi
	$(CC) $(CFLAGS) -std=gnu11 -Iruntime/include -DT_MUTANT_REG_NOW -Wno-unused-function -o $(BUILD)/tests/t_nvn_aq_mutant15 graphics/nvn/tests/t_nvn_aq.c -lpthread
	@if $(BUILD)/tests/t_nvn_aq_mutant15 > $(BUILD)/tests/t_nvn_aq_mutant15.out 2>&1; then echo "✗ t_nvn_aq：负对照（改登记当场生效）没红"; cat $(BUILD)/tests/t_nvn_aq_mutant15.out; exit 1; else grep "✗" $(BUILD)/tests/t_nvn_aq_mutant15.out | sed 's/^/  负对照 15 应红：/'; fi
	$(CC) $(CFLAGS) -std=gnu11 -Iruntime/include -DAQ_MUTANT_END_HOLDING -Wno-unused-function -o $(BUILD)/tests/t_nvn_aq_mutant16 graphics/nvn/tests/t_nvn_aq.c -lpthread
	@if $(BUILD)/tests/t_nvn_aq_mutant16 > $(BUILD)/tests/t_nvn_aq_mutant16.out 2>&1; then echo "✗ t_nvn_aq：负对照（拿到提交锁再撤销等锁登记）没红"; cat $(BUILD)/tests/t_nvn_aq_mutant16.out; exit 1; else grep "✗" $(BUILD)/tests/t_nvn_aq_mutant16.out | sed 's/^/  负对照 16 应红：/'; fi
	$(CC) $(CFLAGS) -std=gnu11 -Iruntime/include -DAQ_MUTANT_ACQ_LAST_PRESENT -Wno-unused-function -o $(BUILD)/tests/t_nvn_aq_mutant17 graphics/nvn/tests/t_nvn_aq.c -lpthread
	@if $(BUILD)/tests/t_nvn_aq_mutant17 > $(BUILD)/tests/t_nvn_aq_mutant17.out 2>&1; then echo "✗ t_nvn_aq：负对照（取图照旧等到最近一次上屏）没红"; cat $(BUILD)/tests/t_nvn_aq_mutant17.out; exit 1; else grep "✗" $(BUILD)/tests/t_nvn_aq_mutant17.out | sed 's/^/  负对照 17 应红：/'; fi
	$(CC) $(CFLAGS) -std=gnu11 -Iruntime/include -DAQ_MUTANT_ACQ_SEQ_SKIP -Wno-unused-function -o $(BUILD)/tests/t_nvn_aq_mutant18 graphics/nvn/tests/t_nvn_aq.c -lpthread
	@if $(BUILD)/tests/t_nvn_aq_mutant18 > $(BUILD)/tests/t_nvn_aq_mutant18.out 2>&1; then echo "✗ t_nvn_aq：负对照（取图一律不等）没红"; cat $(BUILD)/tests/t_nvn_aq_mutant18.out; exit 1; else grep "✗" $(BUILD)/tests/t_nvn_aq_mutant18.out | sed 's/^/  负对照 18 应红：/'; fi
	@echo "【负对照结束】"
	$(BUILD)/tests/t_nvn_aq
TEST_TARGETS += native-test-nvn_aq

# native-test-nvn_aq_room：两个入队者同时等空位，回来要重查（#354）；负对照：等空位只等一次、回来不重查，必红
NATIVE_TEST_OWN += nvn_aq_room
.PHONY: native-test-nvn_aq_room
native-test-nvn_aq_room:   # 只用 pthread
	@mkdir -p $(BUILD)/tests
	$(CC) $(CFLAGS) -std=gnu11 -Iruntime/include -o $(BUILD)/tests/t_nvn_aq_room graphics/nvn/tests/t_nvn_aq_room.c -lpthread
	@echo "【负对照开始】"
	$(CC) $(CFLAGS) -std=gnu11 -Iruntime/include -DAQ_MUTANT_ROOM_ONCE -Wno-unused-function -o $(BUILD)/tests/t_nvn_aq_room_mutant graphics/nvn/tests/t_nvn_aq_room.c -lpthread
	@if $(BUILD)/tests/t_nvn_aq_room_mutant > $(BUILD)/tests/t_nvn_aq_room_mutant.out 2>&1; then echo "✗ t_nvn_aq_room：负对照（等空位只等一次、回来不重查）没红"; cat $(BUILD)/tests/t_nvn_aq_room_mutant.out; exit 1; else grep "✗" $(BUILD)/tests/t_nvn_aq_room_mutant.out | sed 's/^/  负对照（等空位不重查）应红：/'; fi
	@echo "【负对照结束】"
	$(BUILD)/tests/t_nvn_aq_room
	@echo "✓ t_nvn_aq_room"
TEST_TARGETS += native-test-nvn_aq_room
