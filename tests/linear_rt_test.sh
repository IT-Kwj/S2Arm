#!/usr/bin/env bash
# 门禁只看：graphics/nvn/replay/rp_res.c graphics/nvn/replay/rp_res.h graphics/nvn/replay/rp_exec.c graphics/nvn/replay/rp_exec.h graphics/nvn/tests/t_nvn_replay.c runtime/tests/mk/nvn_replay.mk
# 只带 LINEAR_RENDER_TARGET 的线性目标两条路（rp_res.c）：
#   ① 回写 nvk_linear_wb：GPU 写过的小线性目标在提交末尾（rp_exec.c sub_commit_body → rp_tex_flush_linear_writes）拷进池镜像、登记成 GPU 写，
#      提交做完由缓冲落地写回游戏内存（只写每行有效字节）；这一提交做不了不悄悄丢：记因计数、下次提交再试，连着 8 次报红放弃，期间被游戏 CPU 写取消的不再试。
#   ② 上传 nvk_linear_upload：这类目标按游戏 CPU 写的内容做初始上传（同池别的贴图被 GPU 写过也照传），同存储同描述的对象共用一张后端图。
# 回放核整套（含 t_linear_wb_land、t_linear_wb_retry、t_linear_rt_upload）普通（同 nvn_replay.mk 的 -Werror）+ ASan/UBSan 0 红；
#   负对照十五个（见 MUT）各自必须红，红行逐个打出来。
set -euo pipefail
repo="$(cd "$(dirname "$0")/.." && pwd)"; tmp="$(mktemp -d)"; trap 'rm -rf "$tmp"' EXIT; cd "$repo"
python3 - "$repo" "$tmp" <<'PY'
import os, re, subprocess, sys
repo, D = sys.argv[1:]; os.chdir(repo); cc = os.environ.get('CC', 'cc')
def die(s): print('【红】' + s); sys.exit(1)
def reds(r): return ''.join('\n  ' + l for l in [l for l in r.stdout.splitlines() if '【红】' in l][:40])   # 被测程序自己的红行（门禁只留本脚本输出：不打出来就定位不了哪几项红）
mk = open('runtime/tests/mk/nvn_replay.mk', encoding='utf-8').read()
core = re.search(r'^NVN_REPLAY_CORE := (.*?)\n(?=[^ \t])', mk, re.M | re.S)[1].replace('\\\n', ' ').replace('$(NVN_REPLAY_DIR)', 'graphics/nvn/replay').split()
weak = subprocess.check_output([sys.executable, 'tools/weak_link_decl.py', 'flags', 'replay'], text=True).split() if sys.platform == 'darwin' else []
INC = ['-I.', '-Igraphics/nvn/gfx/nvn', '-Igraphics/nvn/gfx/nvn/include', '-Igraphics/nvn/gfx/tex', '-Igraphics/nvn/replay']
F = ['-O1', '-g', '-DS2A_TEST_TS_ALLOC', '-DS2A_GPU_LAND_TEST', '-DS2A_TEST_TREG_SCRUB', '-std=c11', '-D_DEFAULT_SOURCE', *INC]   # 宏同 nvn_replay.mk
srcs = ['graphics/nvn/tests/t_nvn_replay.c', 'graphics/nvn/tests/nvn_clear_view_unused.c', *core]
def objs(tag, extra=(), werr=True):   # 每个源各编一份 .o（负对照只重编被改的那份）
    out = []
    for s in srcs:
        o = '%s/%s_%s.o' % (D, tag, os.path.basename(s).replace('.', '_'))
        subprocess.run([cc, *F, *(['-Wall', '-Wextra', '-Werror'] if werr else ['-w']), *extra, '-c', s, '-o', o], check=True)
        out.append(o)
    return out
def link(out, os_, extra=()): subprocess.run([cc, *extra, *os_, *weak, '-lm', '-o', out], check=True)
def run(b, env=None):
    r = subprocess.run([b, 'docs/直连_Vulkan回放接线表.tsv'], capture_output=True, text=True, errors='replace', env=env, timeout=600)
    L = [l for l in r.stdout.splitlines() if 't_nvn_replay：' in l]
    return r, (L[-1] if L else '')
tsrc = open('graphics/nvn/tests/t_nvn_replay.c', encoding='utf-8').read()
CASES = ('t_linear_wb_land', 't_linear_wb_retry', 't_linear_rt_upload')
for case in CASES:
    if 'static void %s(void)' % case not in tsrc or 'CASE(%s);' % case not in tsrc: die('用例不在或没被 main 调：' + case)
base = objs('rt'); link(D + '/rt', base); r, last = run(D + '/rt')
if r.returncode or '，0 项红' not in last: die('回放核整套：' + last + reds(r) + r.stdout[-300:])
print('回放核整套（含 %s）：%s' % (' / '.join(CASES), last), flush=True)
san = ['-fsanitize=address,undefined', '-fno-sanitize-address-use-after-scope']
link(D + '/asan', objs('asan', san), san)
r, last = run(D + '/asan', dict(os.environ, ASAN_OPTIONS='detect_leaks=0:detect_stack_use_after_scope=0'))
if r.returncode or '，0 项红' not in last or 'runtime error' in r.stderr: die('ASan / UBSan：' + last + reds(r) + '\n' + r.stderr[-600:])
print('ASan / UBSan：' + last, flush=True)
RES, EXEC = 'graphics/nvn/replay/rp_res.c', 'graphics/nvn/replay/rp_exec.c'
FLUSH = '    rp_tex_flush_linear_writes(g_cmd);'   # 合并后 g_sub 留到线性回写之后（S2Harmony 收尾结构），回写这一行单独一句
LRT_IF1 = '    if ((t->d.flags & NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET) && !(t->d.flags & NVN_TEXTURE_FLAGS_LINEAR) && linear_rt_upload_on()) {'
LRT_IF2 = '    if (linear_rt_only(t) && linear_rt_upload_on()) {'
_res = open(RES, encoding='utf-8').read(); _i = _res.find(LRT_IF1); _j = _res.find(LRT_IF2, _i)
if _i < 0 or _j < 0 or _res.count(LRT_IF1) != 1: die('负对照锚点变了：首用不按 CPU 内容（cpu_content 线性目标判断）')
LRT_CPU = _res[_i:_j + len(LRT_IF2)]   # 从开头那次判断到原 S2Arm 那次判断（含两者之间的 WriteTexels / 稀疏 / 随包三句）
MUT = [# ① 回写
       ('GPU 写不登记回写', RES, '    if (lwb_on) linear_wb_note(t, x);', ''),
       ('回写缺省关', RES, 'nvn_plat_flag("nvk_linear_wb", 1)', 'nvn_plat_flag("nvk_linear_wb", 0)'),
       ('提交末尾不回写', EXEC, FLUSH, ''),
       ('登记 GPU 写时没有 g_sub', EXEC, FLUSH, '    { __typeof__(g_sub) s_ = g_sub; g_sub = NULL; rp_tex_flush_linear_writes(g_cmd); g_sub = s_; }'),   # 合并后回写时 g_sub 本来就在：变异改成回写期间临时置空
       ('行间填充也写回', RES, 'rp_post_gpu_write_rows(q->addr, q->bytes, q->row, q->size, q->h, 1)', 'rp_post_gpu_write(q->addr, q->size)'),
       ('游戏 CPU 写不取消待回写项', RES, '    linear_wb_cancel(t);   // 线性目标回写：游戏 CPU 写了这段', '    (void)0;   //'),
       ('做不了直接丢（不重试）', RES, '                else { q->tries++; retry[i] = 1; nretry++; pthread_mutex_unlock(&g_rmu); continue; }', '                else lwb_say(q, LWB_NOCMD);'),
       ('试满不报红', RES, '                if (q->tries + 1 >= LINEAR_WB_TRIES) lwb_say(q, LWB_GAVE_UP);', '                if (q->tries + 1 >= LINEAR_WB_TRIES) ;'),
       ('无限重试', RES, '                if (q->tries + 1 >= LINEAR_WB_TRIES) lwb_say(q, LWB_GAVE_UP);', '                if (0) ;'),
       ('放回的项不进表', RES, '            else { keep[nk++] = *q; continue; }', '            else { continue; }'),
       ('取消不删表里的项', RES, '        if (q->pool == t->pool && (addr <= q->addr ? q->addr - addr < t->L.size : addr - q->addr < q->size)) linear_wb_remove(i);\n        else i++;', '        i++;'),
       # ② 上传
       ('上传缺省关', RES, 'nvn_plat_flag("nvk_linear_upload", 1)', 'nvn_plat_flag("nvk_linear_upload", 0)'),
       ('线性准入不收线性目标', RES, '    const int rt_upload = linear_rt_only(t) && linear_rt_upload_on();', '    const int rt_upload = 0;'),
       # 合并后 cpu_content 开头（WriteTexels / 随包判断之前）先判一次线性目标，原 S2Arm 那段（随包之后）同条件、到不了：两处一起关才是「首用不按 CPU 内容」
       ('首用不按 CPU 内容（走内容启发）', RES, LRT_CPU, LRT_CPU.replace(LRT_IF1, '    if (0) {').replace(LRT_IF2, '    if (0) {')),
       ('同存储同描述不共用', RES, '        const int share = !cpu || (linear_rt_only(t) && linear_rt_upload_on() && linear_class(t, &lin_why, 0) > 0);', '        const int share = !cpu; (void)lin_why;')]
print('【负对照开始】', flush=True)
for name, f, a, b in MUT:
    src = open(f, encoding='utf-8').read()
    if src.count(a) != 1: die('负对照锚点变了：' + name)
    m = D + '/neg_' + os.path.basename(f); open(m, 'w', encoding='utf-8').write(src.replace(a, b))
    o = D + '/neg.o'; subprocess.run([cc, *F, '-w', '-c', m, '-o', o], check=True)
    i = srcs.index(f); link(D + '/neg', base[:i] + [o] + base[i + 1:]); r, last = run(D + '/neg')
    if '，0 项红' in last and not r.returncode: die('负对照没红：' + name)
    red = [l for l in r.stdout.splitlines() if l.startswith('【红】')]
    print('负对照红：' + name + '（' + last + '）首条红行：' + (red[0] if red else '退出码 %d' % r.returncode), flush=True)
print('【负对照结束】', flush=True)
print('linear_rt: GREEN')
PY
