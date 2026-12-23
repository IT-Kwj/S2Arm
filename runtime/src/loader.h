// 装载器私有输入合同；不属于对游戏公开的 ABI。
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct s2a_loader_blob {
    const void *bytes;
    size_t length;
    void *lease;
};

struct s2a_loader_source {
    void *context;
    // filename 为模块映像、随行表或宽屏策略表；可选表不存在返回 ENOENT。
    // 调用方先验证签名、artifact 和预期哈希，再返回 0；可用完整 APK 哈希绑定其资产。
    // 必须读取该已验证 APK 中 artifact 列出的精确路径；失败返回 errno，不能遗留 lease。
    // 成功的 bytes 到 release 前必须保持不可变；空 gates 可用 NULL + length 0。
    int (*read)(void *context, const char *filename, struct s2a_loader_blob *out);
    // 每个成功 read 恰好 release 一次；失败致命退出的进程由系统回收。
    void (*release)(void *context, struct s2a_loader_blob *blob);
    // 可选：按偏移只读文件的一段与取文件长度，给图形模式选择前的 OpenGL 客体判定（guest_gl.c）用；
    //   返回 0 成功、非 0 失败。NULL = 不做判定（照原路径）。不用于装载，不校验整份哈希，只做只读探针。
    int (*read_at)(void *context, const char *filename, uint64_t offset, void *out, size_t len);
    int (*size)(void *context, const char *filename, uint64_t *out);
};

// Android APK 输入：source 须进程期有效（loader 存下它：nn::ro 运行中装 NRO 时经它读 nro/…，bridge.cpp 的 g_game_host 不释放）；不保存 AAsset 或缓冲指针，每次 read 用完即 release。
// 模块映射属于进程生命周期；与 load_modules 一样只允许冷启动调用一次。
// 宽屏表经同一认证源读取并在 release 前复制或消费；NPDM 仍由启动组合层提供。
void load_modules_from_source(const struct s2a_loader_source *source, const char **names, int n);
// OpenGL 客体判定（guest_gl.c）：返回 1 = 本包是 OpenGL 款；why 给日志原因。
int s2a_loader_source_guest_gl(const struct s2a_loader_source *source, const char *const *names, int n, char *why, size_t why_n);
// Vulkan 客体判定（guest_gl.c，#3328）：返回 1 = Vulkan 款且驱动换得掉，*skip_mask = 要跳过的 subsdkN 驱动模块位图；*vulkan = 1 = Vulkan 款（换不换得掉都算）。
int s2a_loader_source_guest_vk(const struct s2a_loader_source *source, const char *const *names, int n,
                               unsigned *skip_mask, int *vulkan, char *why, size_t why_n);

#ifdef __cplusplus
}
#endif
