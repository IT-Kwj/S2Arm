// OpenGL 客体判定（Android 起局、图形选择之前；实现 guest_gl.c）：与 graphics/nvn/tools/gfx_api.py 的 OpenGL 判法同一口径，
//   只读模块映像头、动态符号表与（仅 EGL 候选）主程序映像里的 GLSL / glShaderSource 字串。
// 读面：loader.h 的 s2a_loader_source（read_at / size 可选）；读不了 / 结构不对一律回 0（不改原直连路径）。
#pragma once
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

struct s2a_loader_source;

// 返回 1 = OpenGL 款（安卓直连没有 GL 前端，起局改走通用 GPU 路径）；why 给日志原因（可为 NULL）。
int s2a_loader_source_guest_gl(const struct s2a_loader_source *source, const char *const *names, int n,
                               char *why, size_t why_n);

// 返回 1 = Vulkan 款（同 android/tools/vulkan_modules.py 判法：main 导入 vk*、不导入 nvn* / egl*，驱动模块能干净换掉）；
//   *skip_mask 置要跳过的 subsdkN 位图（同 direct-vulkan.txt 的模块行）。包里没有 direct-vulkan.txt 时起局据此改走 Vulkan 直连。
//   *vulkan（可为 NULL）置 1 = 按 gfx_api.py vulkan_why 是 Vulkan 客体，不论驱动换不换得掉；返回 0 而 *vulkan 为 1 = Vulkan 款但驱动换不掉，
//   起局走通用 GPU 路径（游戏自带驱动经 nvgpu 通道进托管 GPU），不进 NVN 直连（#3328）。
int s2a_loader_source_guest_vk(const struct s2a_loader_source *source, const char *const *names, int n,
                               unsigned *skip_mask, int *vulkan, char *why, size_t why_n);

#ifdef __cplusplus
}
#endif
