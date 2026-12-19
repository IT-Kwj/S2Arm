# SPDX-License-Identifier: Apache-2.0
# 独立夹具的编译链接（source 后用 fixture_cc 代替 cc，参数原样）：逐个源文件编成 .o → 查所有 .o 合起来还缺的 rp_* → 再链接。
# 为什么：夹具只链回放层的一部分，靠 -Wl,--gc-sections 把没被调到的函数连同它引用的 rp_* 一起丢掉。回放层哪天让一个
#   留下来的函数调到一个夹具没有的 rp_*，链接就红（#3305 合入后 fixtures-3of8：rp_buf_resolve）。这里在 gc 之前查：
#   任何没定义的 rp_* 当场红、指名，补进 android/tests/vk/rp_stubs.c（或链真实现）。
#   不用 ld -r 先合成一个对象再查：合并后跨对象的引用成了已定义，-Wl,--wrap 就不再生效。
fixture_cc() {
    local out='' a s i missing
    local -a cflags=() srcs=() lflags=() objs=()
    while [ $# -gt 0 ]; do
        a=$1; shift
        case $a in
            -o) out=$1; shift ;;
            *.c) srcs+=("$a") ;;
            -l*|-Wl,*) lflags+=("$a") ;;
            *) cflags+=("$a") ;;
        esac
    done
    [ -n "$out" ] && [ ${#srcs[@]} -gt 0 ] || { echo "fixture_cc：要 -o 和至少一个 .c" >&2; return 2; }
    rm -rf "$out.obj" && mkdir -p "$out.obj" || return 2
    i=0
    for s in "${srcs[@]}"; do
        objs+=("$out.obj/$i-$(basename "${s%.c}").o")
        "${CC:-cc}" "${cflags[@]}" -c "$s" -o "${objs[$i]}" || return 1
        i=$((i + 1))
    done
    missing=$(nm "${objs[@]}" | awk '$1 == "U" { u[$2] = 1 } NF == 3 && $2 != "U" && $2 != "w" { d[$3] = 1 }
                                    END { for (k in u) if (k ~ /^rp_/ && !(k in d)) print k }' | sort)
    if [ -n "$missing" ]; then
        echo "【红】夹具 $(basename "$(dirname "$out")") 引用了没有定义的回放层符号（不靠 --gc-sections 藏）：$(echo $missing)" >&2
        echo "     补进 android/tests/vk/rp_stubs.c（平凡的给中性值，不该走到的具名中止），或把真实现链进夹具" >&2
        return 1
    fi
    "${CC:-cc}" "${objs[@]}" "${lflags[@]}" -o "$out"
}
