#pragma once
#include "wsi_lease.h"
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
// Cold-start only. Once prepare freezes a session, different choices are EBUSY.
int s2a_android_vk_select(int direct);
int s2a_android_vk_session_prepare(const struct s2a_wsi_api *, const char *game_dir, const char *state_dir);
// 包里没有 direct-vulkan.txt 时，runtime 按模块动态符号表认出的 Vulkan 款（runtime/src/guest_gl.c s2a_loader_source_guest_vk）
//   在 prepare 之前登记要跳过的驱动模块位图；prepare 见描述文件 ENOENT 就用它（#3328：0.8.3 旧包换新 App 自愈）。冻结后 EALREADY。
int s2a_android_vk_guest_derived(unsigned skip_mask, const char *why);
int s2a_android_vk_skip_module(const char *name);
int s2a_android_vk_set_layer_query(int64_t (*query)(void));
int s2a_android_vk_session_stop(void);
uint64_t s2a_android_vk_present_count(void);
// 本局重定位是否问过 nvnBootstrapLoader（NVN 客体事实）。runtime 用它与 vk-direct 实验开关对账。
int s2a_android_vk_nvn_guest(void);
#ifdef __cplusplus
}
#endif
