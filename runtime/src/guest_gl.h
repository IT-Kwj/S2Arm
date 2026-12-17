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

#ifdef __cplusplus
}
#endif
