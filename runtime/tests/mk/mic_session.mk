# native-test-mic_session：收音会话与音频会话类别（ios/mic_session.h 纯 C 判定，D-XAF9 一款体育游戏声音断续）；参数给 ios/app.m 另核接线
NATIVE_TEST_OWN += mic_session
.PHONY: native-test-mic_session
native-test-mic_session:
	@mkdir -p $(BUILD)/tests
	$(CC) $(CFLAGS) -Iios -o $(BUILD)/tests/t_mic_session runtime/tests/t_mic_session.c
	$(BUILD)/tests/t_mic_session ios/app.m
TEST_TARGETS += native-test-mic_session
