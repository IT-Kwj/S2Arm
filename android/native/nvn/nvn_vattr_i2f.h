// 顶点属性里要 CPU 解码的 NVN 格式（UI2F / I2F）的判定：纯格式号区间，不依赖 Vulkan 头，
// 预热模块（宿主单测不带 Vulkan 头编）与 nvn_vk_format.c 共用这一处定义。
#pragma once
#include <stdint.h>
#include "include/nvn.h"

// 0x51–0x68 全部 UI2F/I2F（与 Metal vconv_i2f 同范围）。32 位无 Vulkan 等价物；
// 8/16 位的 USCALED/SSCALED 语义等价但驱动实现不可信（#2945：Adreno 730 取数出错、字形消失，Adreno 830 正确）。
static inline int nvn_vattr_is_i2f(uint32_t nvn_format) {
    return nvn_format >= NVN_FORMAT_R8_UI2F && nvn_format <= NVN_FORMAT_RGBA32_I2F;
}
