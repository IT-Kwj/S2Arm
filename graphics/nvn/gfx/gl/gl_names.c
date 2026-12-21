// GL 函数名规则 + 没实现核心名的安全空实现：苹果 GL→Metal 前端（gl_core.m）与安卓 / 鸿蒙 GLES 直通层（graphics/nvn/gfx/gles）共用这一份。
//   纯 C、不碰图形 API；日志经各用方给的 gl_names_log（苹果进 [gl] 行，GLES 层进宿主报红）。接口见 gl_names.h
#include "gl_names.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

// 核心名 = 「gl」紧跟大写字母（glBindTexture …）且结尾不是两个以上大写的厂商后缀。「gl」后跟小写的不是 GL 函数：NVN 的 GLSL 编译库
//   glslcInitialize / glslcSetAllocator / glslcCompile … 由游戏自己的模块导出（#601：0100C87006310000，v0.2.8 回归，978191cd 只看「gl」前缀）。
//   空实现按调用来源给（gl_stub）：查表 gl_lookup 只回真实现，装载器在游戏模块 / libc / NRO 都没定义时才要空实现，eglGetProcAddress 查表没有时才要
int gl_core_name(const char *n) {
    size_t l = strlen(n), u = 0; while (u < l && n[l - 1 - u] >= 'A' && n[l - 1 - u] <= 'Z') u++;
    return u < 2 && !strncmp(n, "gl", 2) && n[2] >= 'A' && n[2] <= 'Z';
}
// 空实现个数 = GL_MISS_N（4096）：GL 4.6 兼容档的全部核心名约 2000+，LÖVE / glad 起局一次查一千多个（小丑牌 v0.2.7：没实现的核心名 854 个），
//   256 个时用完就退回空、照样跳 0。每个空实现是一条带编号的小函数（第一次调用按编号点名），编号用十六进制三位拼出来：gl_miss_abc ↔ 0xabc
enum { GL_MISS_N = 0x1000 };
static const char *g_gl_miss_name[GL_MISS_N];
static __attribute__((noinline)) uint64_t gl_miss_call(int i) {
    static _Atomic uint8_t said[GL_MISS_N]; if (!atomic_exchange(&said[i], 1)) gl_names_log("【红】 游戏调了没实现的 GL 核心函数 %s（空实现，什么都不做、回 0）", g_gl_miss_name[i]);
    return 0;
}
#define GLM_F(X, Y, Z) static uint64_t gl_miss_##X##Y##Z(void) { return gl_miss_call(0x##X##Y##Z); }
#define GLM_P(X, Y, Z) (void *)gl_miss_##X##Y##Z,
#define GLM_16(M, X, Y) M(X, Y, 0) M(X, Y, 1) M(X, Y, 2) M(X, Y, 3) M(X, Y, 4) M(X, Y, 5) M(X, Y, 6) M(X, Y, 7) M(X, Y, 8) M(X, Y, 9) M(X, Y, a) M(X, Y, b) M(X, Y, c) M(X, Y, d) M(X, Y, e) M(X, Y, f)
#define GLM_256(M, X) GLM_16(M, X, 0) GLM_16(M, X, 1) GLM_16(M, X, 2) GLM_16(M, X, 3) GLM_16(M, X, 4) GLM_16(M, X, 5) GLM_16(M, X, 6) GLM_16(M, X, 7) \
                      GLM_16(M, X, 8) GLM_16(M, X, 9) GLM_16(M, X, a) GLM_16(M, X, b) GLM_16(M, X, c) GLM_16(M, X, d) GLM_16(M, X, e) GLM_16(M, X, f)
#define GLM_4096(M) GLM_256(M, 0) GLM_256(M, 1) GLM_256(M, 2) GLM_256(M, 3) GLM_256(M, 4) GLM_256(M, 5) GLM_256(M, 6) GLM_256(M, 7) \
                    GLM_256(M, 8) GLM_256(M, 9) GLM_256(M, a) GLM_256(M, b) GLM_256(M, c) GLM_256(M, d) GLM_256(M, e) GLM_256(M, f)
GLM_4096(GLM_F)
static void *const g_gl_miss_fn[GL_MISS_N] = { GLM_4096(GLM_P) };
_Static_assert(sizeof g_gl_miss_fn / sizeof *g_gl_miss_fn == GL_MISS_N, "空实现表长");
// 编号空实现用完（GL 全部核心名也到不了 4096，留作兜底）：共用这一个——不读参数、x0 回 0，arm64 下对任意签名的调用都安全；
//   只是调用时点不出名字（lookup 那行已经记了名字），所以没有上限、永不回空
static __attribute__((noinline)) uint64_t gl_miss_shared(void) {
    static _Atomic uint8_t said; if (!atomic_exchange(&said, 1)) gl_names_log("【红】 游戏调了没实现的 GL 核心函数（编号空实现已用完、走共用空实现，名字见 lookup 行）");
    return 0;
}
// 没实现的核心名的安全空实现（同一个名字再要给同一个）；不是核心名回空。只在调用方已经找遍真实现之后才要：
//   eglGetProcAddress（游戏运行时按名要 GL 函数）查表没有时；装载器解析导入时直连层 → 游戏模块 → libc → romfs NRO 都没有定义时（loader.c relocate）。
//   查表（gl_lookup）本身不交空实现：装载器先问直连层，层里交了空实现，游戏模块自己导出的同名函数就永远轮不到（#601 glslc* 的病根）
void *gl_stub(const char *name) {
    if (!name || !gl_core_name(name)) return NULL;
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER; static int nmiss;
    pthread_mutex_lock(&mu);
    int i = 0; while (i < nmiss && strcmp(g_gl_miss_name[i], name)) i++;
    const int fresh = i == nmiss;
    if (fresh && nmiss < GL_MISS_N) { g_gl_miss_name[nmiss] = strdup(name); nmiss++; }
    void *fn = i < nmiss ? g_gl_miss_fn[i] : (void *)gl_miss_shared;
    pthread_mutex_unlock(&mu);
    if (fresh) gl_names_log("stub %s → 没有（核心函数，交%s空实现）", name, i < GL_MISS_N ? "" : "共用");
    return fn;
}
// 扩展别名 → 核心名（D-RVTY，11-16）：被核心吸收的扩展函数（glBindBufferARB、glActiveTextureARB、glCompressedTexImage2DARB、glBlitFramebufferEXT …）
//   与核心同签名同语义，真机驱动对别名照样交出可用的函数；GLEW 一类装载器按别名取指针、拿到空就跳 0。名字以 ARB / EXT / OES / KHR 结尾、
//   去掉后缀的核心名宿主有实现，就交核心实现。除外：签名或语义与同名核心不同的（ARB_vertex_program 的 glGetProgramivARB / glIsProgramARB，
//   EXT_vertex_array 的 *PointerEXT 多一个 count 参数）。厂商后缀（NV / AMD / INTEL …）不认：那是各家自己的语义
int gl_core_alias(const char *name, char *core, size_t cap) {
    static const char *const suf[] = {"ARB", "EXT", "OES", "KHR"};
    static const char *const differ[] = {"glGetProgramivARB", "glIsProgramARB", "glVertexPointerEXT", "glNormalPointerEXT", "glColorPointerEXT",
                                         "glIndexPointerEXT", "glTexCoordPointerEXT", "glEdgeFlagPointerEXT"};
    size_t l = name ? strlen(name) : 0;
    if (l < 6 || l - 3 >= cap) return 0;
    int hit = 0; for (unsigned i = 0; i < sizeof suf / sizeof *suf; i++) hit |= !strcmp(name + l - 3, suf[i]);
    if (!hit) return 0;
    for (unsigned i = 0; i < sizeof differ / sizeof *differ; i++) if (!strcmp(name, differ[i])) return 0;
    memcpy(core, name, l - 3); core[l - 3] = 0;
    return gl_core_name(core);
}
