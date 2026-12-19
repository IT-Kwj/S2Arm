#!/usr/bin/env python3
"""Run the real draw path with observations of prepared slot state."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

from rp_rec_mutation_test import CORE, FLAGS, REPO, WEAK

DRAW = "graphics/nvn/replay/rp_draw.c"
PROBE = """
void test_poison_buffers(void) {
    memset(g_sb_ok, 0xa5, sizeof g_sb_ok);
    memset(g_ub_pq, 0xa5, sizeof g_ub_pq);
    memset(g_ub_ok, 0xa5, sizeof g_ub_ok);
}
int test_unused_slots(void) {
    return g_sb_ok[1][0] == 0xa5 && g_ub_pq[1][0] == 0xa5 && g_ub_ok[1][0] == 0xa5 &&
        g_ub_pq[1][1] != 0xa5 && !g_ub_ok[1][1];
}
unsigned test_draw_prep_indirect_clears(void) { return test_indirect_clears; }
unsigned test_draw_prep_uboa_count(void) {
    unsigned count = 0;
    for (int st = 0; st < RP_PROG_STAGES; st++)
        for (int i = 0; i < RP_PROG_ENT_MAX; i++) count += g_uboa_ok[st][i] != 0;
    return count;
}
int test_draw_prep_overflow_slots(void) {
    return (g_sb_ok[0][127] ? 1 : 0) | (g_ub_ok[1][127] && g_ub_pq[1][127] == 2 ? 2 : 0);
}
"""
MUTANTS = (
    ("stale decode capabilities", "last.scaled == scaled &&", "", 1, "vertex-fill-order"),
    ("reuse disabled", "cacheable && last.valid &&", "0 && cacheable && last.valid &&", 1, "vertex-plan-reuse"),
    ("unused attribute does not reserve a stream", "free_streams &= ~(1u << a.stream);",
     "if (pg->attr_mask >> i & 1) free_streams &= ~(1u << a.stream);", 1, "vertex-fill-order"),
    ("omit second parked array read", "nvn_gpu_view_texture(g_av[st][ab + k]);",
     "k ? NULL : nvn_gpu_view_texture(g_av[st][ab + k]);", 1, "parked-array-count"),
    ("unconditional clear", "if (g_uboa_dirty) { memset(g_uboa_ok",
     "if (1) { memset(g_uboa_ok", 1, "empty-no-indirect-clear"),
    ("stale indirect slots", "if (g_uboa_dirty) { memset(g_uboa_ok",
     "if (0 && g_uboa_dirty) { memset(g_uboa_ok", 1, "empty-preparation"),
    ("last CBUF omitted", "if (uover) {", "if (0 && uover) {", 1, "prepare-overflow-tail"),
    ("last SBUFP omitted", "if (over) { FOR_DRAW_BITS", "if (0 && over) { FOR_DRAW_BITS", 1, "prepare-overflow-tail"),
    ("no re-scan on fallback", "    goto draw_rebind;", "    if (!lib_retry) goto draw_rebind;\n    goto afbc_draw_rebind;", 1, "prepare-after-rebind"),
    ("leak before fallback", "    release_draw_views(plan, tv);\n    goto draw_rebind;",
     "    goto draw_rebind;", 1, "rebind-views-released-once"),
    ("no GPU ownership on image write", "if (has_img_write) FOR_DRAW_BITS", "if (0 && has_img_write) FOR_DRAW_BITS",
     1, "image-write-after-rebind"),
)


TEST = Path("graphics/nvn/tests")
REPLAY = Path("graphics/nvn/replay")


def replay_sources(work, rev, fixture):
    # rp_prog 的布局和推演实现随版本变化。两臂用相同的替身，回放核与它自己的头文件一起编译。
    if rev:
        archive = subprocess.check_output(["git", "archive", rev, REPLAY], cwd=REPO)
        subprocess.run(["tar", "-xf", "-"], input=archive, cwd=work, check=True)
    else:
        shutil.copytree(REPO / REPLAY, work / REPLAY)
    (work / TEST).mkdir()
    for name in (fixture, "t_nvn_replay.c"):
        shutil.copy(REPO / TEST / name, work / TEST)
    sources = [work / p if p.startswith(str(REPLAY)) else REPO / p for p in CORE]
    includes = ["-I", work / REPLAY, "-I", TEST]
    return includes, [work / TEST / fixture, TEST / "nvn_clear_view_unused.c", *sources]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sanitize", action="store_true")
    parser.add_argument("--baseline")
    args = parser.parse_args()
    flags = [os.environ.get("CC", "cc"), *FLAGS, "-Werror", "-DS2A_TEST_STORE_ORDER"]
    if args.sanitize:
        flags += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
    with tempfile.TemporaryDirectory(prefix="draw_prep_") as temp:
        work = Path(temp)
        includes, files = replay_sources(work, args.baseline, "draw_prep_fixture.c")
        flags[1:1] = includes
        source = (work / DRAW).read_text()
        files.remove(work / DRAW)
        objects = []
        for name in files:
            obj = work / (Path(name).stem + ".o")
            subprocess.run([*flags, "-c", name, "-o", obj], cwd=REPO, check=True)
            objects.append(obj)

        def run(code, want=None):
            path, exe = work / "rp_draw.c", work / "fixture"
            clear = "memset(g_uboa_ok, 0, sizeof g_uboa_ok);"
            assert code.count(clear) == 1
            code = code.replace(clear, "test_indirect_clears++; " + clear)
            start = "if (!sm_take(SM_TEX, stx)) {"
            assert code.count(start) == 1
            code = code.replace(start, start + """
                extern int test_park;
                extern nvn_gpu_view test_poison_view(void);
                if (test_park) for (int i = 0; i < RP_PROG_ENT_MAX; i++) tv[1][i] = test_poison_view();
            """)
            code = code.replace("if (rp_pass_parked()) {", "extern int test_park; if (test_park || rp_pass_parked()) {")
            code = code.replace("rp_pass_land_reads(c, rd, nr);",
                                "extern void test_reads(const rp_pass_read *, int); test_reads(rd, nr); rp_pass_land_reads(c, rd, nr);")
            path.write_text("static unsigned test_indirect_clears;\n" + code + PROBE)
            subprocess.run([*flags, path, *objects, *WEAK, "-pthread", "-lm", "-o", exe], cwd=REPO, check=True)
            result = subprocess.run([exe], cwd=REPO, text=True, capture_output=True, timeout=60)
            if want:
                print(result.stdout + result.stderr, end="")
                if result.returncode != 1 or f"RED {want}" not in result.stdout.splitlines():
                    raise SystemExit(f"mutation did not hit {want}")
                reds = {l[4:] for l in result.stdout.splitlines() if l.startswith("RED ")}
                if args.baseline:
                    expected = {"rebind-views-released-once", "poison-buffer-slots", "vertex-plan-reuse", "vertex-decode-count"}
                    if "if (g_uboa_dirty)" not in source:
                        expected.add("empty-no-indirect-clear")
                    if reds != expected:
                        raise SystemExit(f"baseline failures: {sorted(reds)}, expected {sorted(expected)}")
            else:
                print(result.stdout + result.stderr, end="", flush=True)
                if result.returncode or "✓ t_draw_prep" not in result.stdout:
                    raise SystemExit("draw preparation fixture failed")

        if args.baseline:
            print("【负对照开始】", flush=True)
            run(source, "rebind-views-released-once")
            print("【负对照结束】", flush=True)
            return
        run(source)
        if not args.sanitize:
            print("【负对照开始】", flush=True)
            for name, before, after, count, want in MUTANTS:
                assert source.count(before) == count, (name, source.count(before))
                run(source.replace(before, after), want)
                print(f"{name}: expected failure {want}", flush=True)
            print("【负对照结束】", flush=True)


if __name__ == "__main__":
    main()
