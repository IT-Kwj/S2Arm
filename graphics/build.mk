# 帧率能耗线（graphics/）构建片段：被顶层 Makefile 包含。
# 写跟踪进宿主；Metal 渲染器有自己的 Makefile（libnxgal + 离线着色器库），直连翻译库（翻译段 + SPIRV-Cross）在 graphics/dsx，这里只挂单测。
HOST_SRCS += graphics/track/track.c graphics/track/glue.c
# 链 C#（S2A_CS=1）时渲染器一起静态链进宿主：NxGal 的 nxgal_* 直接调用（DirectPInvoke nxgal），s2a_ap_draws 给自动玩家
ifeq ($(S2A_CS),1)
NXGAL_A := build/gal/mac/libnxgal.a
# 直连翻译库（11-08 从 libnxgal 拆出）：S2A.Dsh 的 DllImport("dsx")（DirectPInvoke dsx）、渲染器与 GL 层用的翻译段和 spvc_* 都在这里，排在所有用它的库之后
DSX_A := build/dsx/mac/libdsx.a
HOST_LIBS += $(NXGAL_A) -framework Metal -framework Foundation -framework QuartzCore -framework CoreGraphics -lc++
$(BUILD)/s2arm-host: $(NXGAL_A) $(DSX_A)
# 真实文件目标 + FORCE：每次都进子 make 判依赖，库没变就不重链宿主（.PHONY 会每次重链，同树并行起局互删产物）
$(NXGAL_A): FORCE
	$(MAKE) -C graphics/metal mac
$(DSX_A): FORCE
	$(MAKE) -C graphics/dsx mac
# 直连图形层（graphics/nvn：NVN→Metal，双轨直连模式用；docs/设计_直连架构.md）同样静态链进宿主，只在图形模式 = 直连时被调到
NVN_A := build/nvn/mac/libnvn.a
# VideoToolbox / CoreMedia / CoreVideo：Switch 2 视频解码接管的 AV1 硬件解码（graphics/nvn/gfx/nvn/nvn2_codec.c）
HOST_LIBS += $(NVN_A) -framework ImageIO -framework UniformTypeIdentifiers -framework VideoToolbox -framework CoreMedia -framework CoreVideo
$(BUILD)/s2arm-host: $(NVN_A)
$(NVN_A): FORCE
	$(MAKE) -C graphics/nvn mac mac-helpers   # mac-helpers：直连层内部辅助着色器离线库（graphics/nvn/nvn_helper.h），宿主旁 build/nvn/nvn_helpers/
# GL 层运行时兜底的 GLSL 翻译 + glslang（graphics/nvn/Makefile libglx：库里没有的 GLSL 首遇现编；SPIRV-Cross 用 libdsx 那份）
GLX_A := build/nvn/mac/libglx.a
HOST_LIBS += $(GLX_A)
# 插桩版（S2A_PGO_GEN=1，tools/pgo_record.sh 录剖析数据用）：libnvn 带计数器，链接时要带上剖析运行时。
#   不写 -fprofile-instr-generate：宿主是「编 HOST_SRCS + 链接」一条命令，写了原生层源码也一起插桩，剖析数据里混进原生层用不上的函数
ifeq ($(S2A_PGO_GEN),1)
HOST_LIBS += -Wl,-u,___llvm_profile_runtime $(shell DEVELOPER_DIR=$(DEVELOPER_DIR) xcrun clang -print-file-name=libclang_rt.profile_osx.a)
endif
$(BUILD)/s2arm-host: $(GLX_A)
$(GLX_A): FORCE
	$(MAKE) -C graphics/nvn glx-mac
HOST_LIBS += $(DSX_A)
endif

# iOS App（runtime/build.mk 的 make ios）：渲染器 iOS 静态库（gal_*.m）、直连翻译库 iOS 静态库（翻译段 + SPIRV-Cross，iOS 首遇现编要它）与依赖框架；
# C# 的 NativeAOT 镜像（服务层 + Ryujinx + NxGal + 渲染循环）只有一份，由 services/build.mk 加，这里不重复。写跟踪 C 源码已随 HOST_SRCS 进 IOS_SRCS
#   Apple TV（S2A_APPLE_OS=tvos，11-15）：三个子目录照编 ios 目标，只把 SDK / 下限 / 产物目录（build/<库>-tvos）从命令行换掉，与 iPhone 版互不覆盖
APPLE_SDK_PATH = $(shell DEVELOPER_DIR=$(DEVELOPER_DIR) xcrun --sdk $(APPLE_SDK) --show-sdk-path)
APPLE_GFX_ARGS = $(if $(APPLE_GFX_OUT),IOS_SDK=$(APPLE_SDK_PATH) "IOS_FLAGS=-arch arm64 -isysroot $(APPLE_SDK_PATH) $(APPLE_MINFLAG)" \
  METAL_SDK=$(APPLE_SDK) METAL_MIN=$(APPLE_MINFLAG) GLSLANG_RID=$(APPLE_RID))
NXGAL_IOS_A := build/gal$(APPLE_GFX_OUT)/ios/libnxgal.a
DSX_IOS_A := build/dsx$(APPLE_GFX_OUT)/ios/libdsx.a
IOS_LIBS += $(NXGAL_IOS_A) -framework Metal -framework QuartzCore -lc++
ios: $(NXGAL_IOS_A) $(DSX_IOS_A)
$(NXGAL_IOS_A): FORCE
	$(MAKE) -C graphics/metal ios $(APPLE_GFX_ARGS) $(if $(APPLE_GFX_OUT),OUT=$(abspath build/gal$(APPLE_GFX_OUT)))
$(DSX_IOS_A): FORCE
	$(MAKE) -C graphics/dsx ios $(APPLE_GFX_ARGS) $(if $(APPLE_GFX_OUT),OUT=$(abspath build/dsx$(APPLE_GFX_OUT)))
# 直连图形层 iOS 静态库（graphics/nvn）
NVN_IOS_A := build/nvn$(APPLE_GFX_OUT)/ios/libnvn.a
IOS_LIBS += $(NVN_IOS_A) -framework ImageIO -framework UniformTypeIdentifiers -framework VideoToolbox -framework CoreMedia -framework CoreVideo
ios: $(NVN_IOS_A)
$(NVN_IOS_A): FORCE
	$(MAKE) -C graphics/nvn ios ios-helpers $(APPLE_GFX_ARGS) $(if $(APPLE_GFX_OUT),OUT=$(abspath build/nvn$(APPLE_GFX_OUT)))   # ios-helpers：内部辅助着色器离线库，pack/shell_build.sh 拷进 App
GLX_IOS_A := build/nvn$(APPLE_GFX_OUT)/ios/libglx.a
IOS_LIBS += $(GLX_IOS_A)
ios: $(GLX_IOS_A)
$(GLX_IOS_A): FORCE
	$(MAKE) -C graphics/nvn glx-ios $(APPLE_GFX_ARGS) $(if $(APPLE_GFX_OUT),OUT=$(abspath build/nvn$(APPLE_GFX_OUT)))
IOS_LIBS += $(DSX_IOS_A)   # 直连翻译库排在渲染器 / 直连图形层 / GL 层之后

.PHONY: gfx-test-track gfx-test-metal FORCE
FORCE:
gfx-test-track:
	@mkdir -p $(BUILD)/tests
	$(CC) $(CFLAGS) -O2 -Iruntime/include -DS2A_TRACK_TEST -o $(BUILD)/tests/t_track graphics/track/tests/t_track.c graphics/track/track.c runtime/src/emul_ld.c runtime/src/emul_st.c -lpthread
	$(BUILD)/tests/t_track
	@# ㉚ 反证：同一用例编旧逻辑（缺页处理两次读记账值），必须在竞态下崩（测试信号处理退出 4）
	$(CC) $(CFLAGS) -O2 -Iruntime/include -DS2A_TRACK_TEST -DS2A_TRACK_TEST_OLD -o $(BUILD)/tests/t_track_old graphics/track/tests/t_track.c graphics/track/track.c runtime/src/emul_ld.c runtime/src/emul_st.c -lpthread
	@S2A_T_TRACK_ONLY30=1 $(BUILD)/tests/t_track_old > /dev/null 2>&1; rc=$$?; if [ $$rc = 4 ]; then echo "㉚ 反证：旧逻辑在竞态下读缺页没接住（退出 4）✓"; else echo "✗ ㉚ 反证不成立：旧逻辑退出 $$rc（应为 4）"; exit 1; fi
	@# 11-06 宿主写一个字不撕裂（瓦力欧混响读量 896）：反证用旧写法（逐字节、每字节后单测钩子读一次，确定性），4 字节必须读到半截值 2 次（单测 1 项红）
	$(CC) $(CFLAGS) -O2 -Iruntime/include -DS2A_TRACK_TEST -DS2A_TRACK_TEST_OLD_STORE -o $(BUILD)/tests/t_track_tear_old graphics/track/tests/t_track.c graphics/track/track.c runtime/src/emul_ld.c runtime/src/emul_st.c -lpthread
	@S2A_T_TRACK_ONLY_TEAR=1 $(BUILD)/tests/t_track_tear_old > $(BUILD)/tests/t_track_tear_old.log 2>&1; rc=$$?; if [ $$rc = 1 ] && grep -Fq 't_track 撕裂：3 项，失败 1' $(BUILD)/tests/t_track_tear_old.log && grep -Fq '4 字节撕裂 2 次（例 0x7c0）' $(BUILD)/tests/t_track_tear_old.log; then echo "撕裂反证：旧逐字节写法 4 字节确定读到半截值 2 次 ✓"; else cat $(BUILD)/tests/t_track_tear_old.log; echo "✗ 撕裂反证不成立"; exit 1; fi
	@# #923：另编64项小环，复现溢出后的完整通知/重入环，生产版本仍65536项。
	$(CC) $(CFLAGS) -O2 -Iruntime/include -DS2A_TRACK_TEST -DRING=64 -o $(BUILD)/tests/t_track_overflow graphics/track/tests/t_track.c graphics/track/track.c runtime/src/emul_ld.c runtime/src/emul_st.c -lpthread
	S2A_T_TRACK_ONLY_OVERFLOW=1 $(BUILD)/tests/t_track_overflow
	@# #923 独立热路径后续：生产唯一路径；旧协议只在编译期反证中存在。
	$(CC) $(CFLAGS) -O2 -Iruntime/include -DS2A_TRACK_TEST -DRING=64 -o $(BUILD)/tests/t_track_ring_protocol graphics/track/tests/t_track.c graphics/track/track.c runtime/src/emul_ld.c runtime/src/emul_st.c -lpthread
	S2A_T_TRACK_ONLY_RING_PROTOCOL=1 $(BUILD)/tests/t_track_ring_protocol
	$(CC) $(CFLAGS) -O2 -Iruntime/include -DS2A_TRACK_TEST -DS2A_TRACK_TEST_OLD_RING -DRING=64 -o $(BUILD)/tests/t_track_ring_protocol_old graphics/track/tests/t_track.c graphics/track/track.c runtime/src/emul_ld.c runtime/src/emul_st.c -lpthread
	@S2A_T_TRACK_ONLY_RING_PROTOCOL=1 $(BUILD)/tests/t_track_ring_protocol_old > $(BUILD)/tests/t_track_ring_legacy.log 2>&1; rc=$$?; if [ $$rc = 1 ] && grep -Fq 't_track ring protocol：5 项，失败 1' $(BUILD)/tests/t_track_ring_legacy.log && grep 'ticket page can enqueue after consumption' $(BUILD)/tests/t_track_ring_legacy.log | grep -q '✗'; then echo "环发布反证：旧协议同页后续写漏报（5项1红）✓"; else cat $(BUILD)/tests/t_track_ring_legacy.log; echo "✗ 环发布负对照不成立"; exit 1; fi
gfx-test-metal:
	$(MAKE) -C graphics/metal test
TEST_TARGETS += gfx-test-track gfx-test-metal

.PHONY: gfx-test-frame-pacing
gfx-test-frame-pacing:
	bash tests/frame_pacing/test.sh
TEST_TARGETS += gfx-test-frame-pacing
