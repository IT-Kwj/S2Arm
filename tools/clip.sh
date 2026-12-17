#!/bin/bash
# 截断给人看的原因串（12-17 #3282：「cut -c1-300」在 C locale / GNU cut 下按字节截，截在汉字中间，诊断里的原因成了「这�」）：
#   source 后 s2a_clip <N>：标准输入每行最多留 N 个字节，截在 UTF-8 多字节字符中间时退回到这个字符之前（不出半个字）。
#   按字节而不按字符：原先各处 cut -c1-N 的长度就是按字节算的上限，换成它长度上限不变；不靠 locale，也不靠 python（macOS / Linux 的 awk 在 C locale 下都按字节）。
s2a_clip() {
  LC_ALL=C awk -v n="${1:?s2a_clip <字节数>}" '
    BEGIN { for (i = 128; i < 256; i++) ord[sprintf("%c", i)] = i }
    {
      s = $0; if (length(s) <= n) { print s; next }
      s = substr(s, 1, n); k = 0
      while (k < 3 && k < length(s) && (b = ord[substr(s, length(s) - k, 1)]) >= 128 && b < 192) k++   # 末尾续字节数
      b = ord[substr(s, length(s) - k, 1)]; need = b >= 240 ? 4 : b >= 224 ? 3 : b >= 192 ? 2 : 1   # 打头字节要几个字节
      if (need > k + 1) s = substr(s, 1, length(s) - k - 1)                                       # 不完整：连打头字节一起丢
      print s
    }'
}
