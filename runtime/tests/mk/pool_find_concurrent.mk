# native-test-pool_find_concurrent：宿主并发查池与换池，直接链接生产 rp_entry.c。
NATIVE_TEST_OWN += pool_find_concurrent
ifeq ($(S2A_UNAME),Darwin)
POOL_FIND_CONCURRENT_LDFLAGS = -Wl,-dead_strip -Wl,-exported_symbol,_main
else
POOL_FIND_CONCURRENT_LDFLAGS = -Wl,--gc-sections
endif

.PHONY: native-test-pool_find_concurrent native-test-pool_find_concurrent-tsan
native-test-pool_find_concurrent-tsan: POOL_FIND_CONCURRENT_SAN = -fsanitize=thread
# Linux 上 TSan 那份关掉本进程地址随机化再跑（mmap_rnd_bits=32 的内核上 TSan 起进程时好时坏），只改本进程
ifneq ($(S2A_UNAME),Darwin)
native-test-pool_find_concurrent-tsan: POOL_FIND_CONCURRENT_RUN = $(if $(shell command -v setarch),setarch $(shell uname -m) -R)
endif
native-test-pool_find_concurrent native-test-pool_find_concurrent-tsan:
	@mkdir -p $(BUILD)/tests
	$(CC) -std=c11 -D_DEFAULT_SOURCE -O1 -g -Wall -Wextra -Werror -ffunction-sections -fdata-sections -pthread $(POOL_FIND_CONCURRENT_SAN) \
	  -I. -Igraphics/nvn/replay -Igraphics/nvn/gfx/nvn -Igraphics/nvn/gfx/nvn/include -Igraphics/nvn/gfx/tex \
	  -o $(BUILD)/tests/$@ graphics/nvn/tests/t_pool_find_concurrent.c graphics/nvn/replay/rp_entry.c $(POOL_FIND_CONCURRENT_LDFLAGS)
	$(POOL_FIND_CONCURRENT_RUN) $(BUILD)/tests/$@

TEST_TARGETS += native-test-pool_find_concurrent
