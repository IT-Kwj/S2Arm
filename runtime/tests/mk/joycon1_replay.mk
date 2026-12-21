# native-test-joycon1_replay：重播一代 Joy-Con 真机录制（runtime/tests/fixtures/joycon1），没有实物也能核按键 / 摇杆 / 六轴
NATIVE_TEST_OWN += joycon1_replay
.PHONY: native-test-joycon1_replay
native-test-joycon1_replay:
	@mkdir -p $(BUILD)/tests
	$(CC) $(CFLAGS) -Iruntime/include -Iruntime/src -Iruntime/ns2pro/include -o $(BUILD)/tests/t_joycon1_replay runtime/tests/t_joycon1_replay.c runtime/src/pad.c runtime/ns2pro/NS2JoyCon.c runtime/ns2pro/NS2Rumble.c -lm
	$(BUILD)/tests/t_joycon1_replay runtime/tests/fixtures/joycon1
TEST_TARGETS += native-test-joycon1_replay
