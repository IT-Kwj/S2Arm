package org.s2arm.android.pack;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Paths;
import java.util.ArrayList;
import java.util.Collections;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

/**
 * GlibcProcess（宿主 JDK 真跑；期望按约定手写）：
 *   ① argv = linker64 跳板 ld.so --argv0 argv0 程序 参数…；argv0 可改
 *   ② 环境：继承来的 LD_* 与旧 S2A_LDSO* / S2A_GLD_* / S2A_SELF_EXE 清掉，其余保留；放 PackEnv 变量 + S2A_SELF_EXE=程序
 *      + S2A_GLD_SETSID=1（跳板据此 setsid）；额外变量最后放
 *   ③ 额外变量不收 LD_* 与跳板约定的 S2A_*；程序必须绝对路径
 *   ④ 真起进程（假 linker = sh 脚本，打印收到的 argv 与环境）：逐行回调、合并 / 分开 stderr、退出码、工作目录、子进程看不到 LD_PRELOAD
 *   ⑤ 取消：假 /proc 里认出顶层（父 = 本进程、cmdline = argv），对它的进程组先 SIGSTOP 再 SIGKILL，旁支不动；同 argv 第二个进程不重认
 *      已认领的号；waitFor 之后再取消不按旧号发信号
 *   ⑥ 没有 /proc：取消只结束顶层，waitFor 立刻返回
 *   ⑦ /proc/&lt;pid&gt;/stat 的 comm 带空格和括号时父进程号仍读对
 *   ⑧ 进程数兜底：进程组成员超过上限 → 记一行（个数、上限、前几个按 --argv0 取名）、整组先停再杀、failure() 给原因；
 *      负对照：成员数等于上限、别的组再多都不算 → 不动
 */
public final class GlibcProcessTest {
    private static int failures, checks;

    private static void check(boolean ok, String what) {
        checks++;
        System.out.println((ok ? "✓ " : "✗ ") + what);
        if (!ok) failures++;
    }

    private static void eq(Object got, Object want, String what) {
        check(want.equals(got), what + "：" + got + (want.equals(got) ? "" : "（期望 " + want + "）"));
    }

    /** waitFor 等满 DRAIN_MS 仍有进程占着输出管道时打的那行（GlibcProcess.waitFor） */
    static boolean drainWaited(Lines l) {
        synchronized (l.all) { return l.all.stream().anyMatch(x -> x.contains("仍有进程占着输出管道")); }
    }

    static final class Lines implements GlibcProcess.LineSink {
        final List<String> all = Collections.synchronizedList(new ArrayList<>());

        @Override public void line(boolean stderr, String text) { all.add((stderr ? "E " : "O ") + text); }
    }

    static final class Rec implements GlibcProcess.Signals {
        final List<String> sent = Collections.synchronizedList(new ArrayList<>());

        @Override public void stopGroup(int pgid) { sent.add("STOP -" + pgid); }

        @Override public void killGroup(int pgid) { sent.add("KILL -" + pgid); }
    }

    public static void main(String[] args) throws Exception {
        File tmp = Files.createTempDirectory("s2a-glibcproc").toFile().getCanonicalFile();
        String t = tmp.getPath();
        File linker = new File(tmp, "linker64");
        File apk = PackEnvTest.apk(tmp, "base.apk", "lib/arm64-v8a/libs2a_gldboot.so", true);
        File root = PackEnvTest.rootfs(tmp);
        // 假 linker：sh 脚本。按行打印 argv（第一行是跳板路径——真 linker64 的 argv[1]）、关心的环境、工作目录，往 stderr 写一行，退出码取 $EXIT_RC
        Files.write(linker.toPath(), String.join("\n",
            "#!/bin/sh",
            "for a in \"$@\"; do echo \"arg=$a\"; done",
            "echo \"LD_PRELOAD=${LD_PRELOAD-unset} LD_LIBRARY_PATH=${LD_LIBRARY_PATH-unset} LD_DEBUG=${LD_DEBUG-unset}\"",
            "echo \"S2A_GLD_PRELOAD=$S2A_GLD_PRELOAD\"",
            "echo \"S2A_SELF_EXE=$S2A_SELF_EXE KEEP=$KEEP S2A_GLD_SETSID=$S2A_GLD_SETSID\"",
            "echo \"pwd=$(pwd -P)\"",
            "echo err-line >&2",
            "[ -n \"$SLEEP\" ] && exec /bin/sleep \"$SLEEP\"",
            "exit ${EXIT_RC:-0}", "").getBytes(StandardCharsets.UTF_8));
        linker.setExecutable(true);
        File home = new File(tmp, "home"), ptmp = new File(tmp, "tmp");
        PackEnv env = PackEnv.resolve(linker.getPath(), apk, root, home, ptmp, List.of(), List.of());
        String ld = t + "/rootfs/usr/lib/aarch64-linux-gnu/ld-linux-aarch64.so.1";
        String boot = t + "/base.apk!/lib/arm64-v8a/libs2a_gldboot.so";
        String bash = t + "/rootfs/usr/bin/bash";
        File noProc = new File(tmp, "noproc");   // 空目录：没有 self，认不出进程号

        // ①
        GlibcProcess.Command c = GlibcProcess.command(env, bash, "-c", "echo hi");
        eq(c.argv(), List.of(t + "/linker64", boot, ld, "--argv0", bash, bash, "-c", "echo hi"), "argv 约定");
        eq(GlibcProcess.command(env, bash).argv0("-bash").argv(), List.of(t + "/linker64", boot, ld, "--argv0", "-bash", bash), "argv0 可改");

        // ②
        Map<String, String> inh = new LinkedHashMap<>();
        inh.put("LD_PRELOAD", "/system/lib64/libvendorhook.so");
        inh.put("LD_LIBRARY_PATH", "/vendor/lib64");
        inh.put("LD_DEBUG", "all");
        inh.put("S2A_GLD_PRELOAD", "/stale/shim.so");
        inh.put("S2A_GLD_LIBPATH", "/stale/lib");
        inh.put("S2A_LDSO", "/stale/ld.so");
        inh.put("S2A_LDSO_BOOT", "/stale\tboot");
        inh.put("S2A_SELF_EXE", "/stale/exe");
        inh.put("S2A_GLD_SETSID", "0");
        inh.put("PATH", "/system/bin");
        inh.put("ANDROID_DATA", "/data");
        inh.put("KEEP", "kept");
        c.inherited = inh;
        c.env("DOTNET_SYSTEM_GLOBALIZATION_INVARIANT", "1");
        Map<String, String> want = new LinkedHashMap<>();
        want.put("ANDROID_DATA", "/data");
        want.put("KEEP", "kept");
        want.put("PATH", t + "/rootfs/usr/bin:" + t + "/rootfs/bin");
        want.put("HOME", t + "/home");
        want.put("TMPDIR", t + "/tmp");
        want.put("S2A_LDSO", ld);
        want.put("S2A_LDSO_BOOT", t + "/linker64\t" + boot);
        want.put("S2A_GLD_PRELOAD", t + "/rootfs/usr/lib/s2a/libs2a_execld.so");
        want.put("S2A_GLD_LIBPATH", t + "/rootfs/usr/lib/aarch64-linux-gnu:" + t + "/rootfs/lib/aarch64-linux-gnu");
        want.put("S2A_SELF_EXE", bash);
        want.put("S2A_GLD_SETSID", "1");
        want.put("DOTNET_SYSTEM_GLOBALIZATION_INVARIANT", "1");
        eq(new LinkedHashMap<>(c.environment()), want, "环境：清 LD_* 与旧 S2A_*，放约定变量");

        // ③
        for (String k : new String[] {"LD_PRELOAD", "LD_LIBRARY_PATH", "LD_BIND_NOW", "S2A_LDSO", "S2A_GLD_PRELOAD", "S2A_SELF_EXE", "S2A_GLD_SETSID"}) {
            boolean threw = false;
            try {
                GlibcProcess.command(env, bash).env(k, "x");
            } catch (IllegalArgumentException e) {
                threw = true;
            }
            check(threw, "额外变量拒收 " + k);
        }
        boolean rel = false;
        try {
            GlibcProcess.command(env, "usr/bin/bash");
        } catch (IllegalArgumentException e) {
            rel = true;
        }
        check(rel, "程序相对路径拒收");

        // ④ 合并输出
        GlibcProcess.Command run = GlibcProcess.command(env, bash, "-c", "two words").env("EXIT_RC", "7");
        run.inherited = inh;
        run.proc = noProc;
        Lines out = new Lines();
        GlibcProcess p = run.start(out, new Rec());
        int rc = p.waitFor();
        eq(rc, 7, "退出码");
        List<String> wantLines = List.of(
            "E [GlibcProcess] 没认出顶层进程号（/proc 不可读或进程已退出），取消只能结束顶层进程",
            "O arg=" + boot, "O arg=" + ld, "O arg=--argv0", "O arg=" + bash, "O arg=" + bash, "O arg=-c", "O arg=two words",
            "O LD_PRELOAD=unset LD_LIBRARY_PATH=unset LD_DEBUG=unset",
            "O S2A_GLD_PRELOAD=" + t + "/rootfs/usr/lib/s2a/libs2a_execld.so",
            "O S2A_SELF_EXE=" + bash + " KEEP=kept S2A_GLD_SETSID=1",
            "O pwd=" + t + "/home",
            "O err-line");
        eq(out.all, wantLines, "合并输出逐行、子进程看不到 LD_*、工作目录缺省 HOME");
        // 分开 stderr + 工作目录
        GlibcProcess.Command sep = GlibcProcess.command(env, bash).separateStderr().cwd(ptmp);
        sep.inherited = inh;
        sep.proc = noProc;
        Lines out2 = new Lines();
        eq(sep.start(out2, new Rec()).waitFor(), 0, "退出码 0");
        check(out2.all.contains("E err-line") && !out2.all.contains("O err-line"), "stderr 分开读、标成 E");
        check(out2.all.contains("O pwd=" + t + "/tmp"), "工作目录可改");

        // ⑤ 假 /proc：self → 100；顶层 200（父 100，cmdline = argv）；它的子进程 201；旁支 300（父 100）
        File fake = new File(tmp, "proc");
        GlibcProcess.Command slow = GlibcProcess.command(env, bash, "-c", "long").env("SLEEP", "30");
        slow.inherited = inh;
        slow.proc = fake;
        new File(fake, "100").mkdirs();
        Files.createSymbolicLink(new File(fake, "self").toPath(), Paths.get("100"));
        proc(fake, 200, 100, "glibc top", slow.argv());
        proc(fake, 201, 200, "we ird) (x", List.of("bash", "-c", "x"));
        proc(fake, 300, 100, "other", slow.argv().subList(0, 3));
        Rec sig = new Rec();
        Lines out3 = new Lines();
        GlibcProcess top = slow.start(out3, sig);
        eq(top.pid(), 200, "按父进程 + cmdline 认出顶层");
        GlibcProcess.Command again = GlibcProcess.command(env, bash, "-c", "long").env("SLEEP", "30");
        again.inherited = inh;
        again.proc = fake;
        GlibcProcess second = again.start(new Lines(), new Rec());
        eq(second.pid(), -1, "已认领的号不重认");
        long t0 = System.nanoTime();
        top.cancel();
        top.cancel();
        int rc3 = top.waitFor();
        long ms = (System.nanoTime() - t0) / 1_000_000;
        eq(sig.sent, List.of("STOP -200", "KILL -200"), "对顶层进程组先停再杀、旁支 300 不动、重复取消只做一次");
        // 「很快返回」按事件判：没走排空等待 = 输出里没有 waitFor 等满 DRAIN_MS 才打的那行；用时只打印（墙钟上限负载一高就误红）
        check(top.cancelled() && rc3 != 0 && !drainWaited(out3), "取消后不走排空等待（" + ms + " ms，rc=" + rc3 + "）");
        second.cancel();
        second.waitFor();
        GlibcProcess third = again.start(new Lines(), new Rec());
        eq(third.pid(), 200, "waitFor 后释放认领");
        third.cancel();
        third.waitFor();
        // waitFor 之后取消：进程号已释放，不发信号
        GlibcProcess.Command quick = GlibcProcess.command(env, bash, "-c", "quick");
        quick.inherited = inh;
        quick.proc = fake;
        proc(fake, 400, 100, "quick", quick.argv());
        Rec sig5 = new Rec();
        GlibcProcess done = quick.start(new Lines(), sig5);
        eq(done.pid(), 400, "认出顶层 400");
        eq(done.waitFor(), 0, "正常退出");
        done.cancel();
        check(sig5.sent.isEmpty(), "waitFor 之后取消不按旧号发信号：" + sig5.sent);

        // ⑥ 没有 /proc
        GlibcProcess.Command bare = GlibcProcess.command(env, bash).env("SLEEP", "30");
        bare.inherited = inh;
        bare.proc = noProc;
        Rec sig4 = new Rec();
        Lines out4 = new Lines();
        GlibcProcess p4 = bare.start(out4, sig4);
        t0 = System.nanoTime();
        p4.cancel();
        int rc4 = p4.waitFor();
        ms = (System.nanoTime() - t0) / 1_000_000;
        check(sig4.sent.isEmpty() && rc4 != 0 && !drainWaited(out4), "没有 /proc：只结束顶层、不走排空等待（" + ms + " ms，rc=" + rc4 + "）");

        // ⑧ 进程数兜底：顶层 500（组 500），组员 501 / 502（502 已被 init 收养，仍在组里），别的组 600–603 不算
        GlibcProcess.Command capped = GlibcProcess.command(env, bash, "-c", "capped").env("SLEEP", "30").processCap(2);
        capped.inherited = inh;
        capped.proc = fake;
        proc(fake, 500, 100, 500, "linker64", capped.argv());
        proc(fake, 501, 500, 500, "linker64", List.of("/system/bin/linker64", "boot", "ld.so", "--argv0", "/usr/bin/python3", "x"));
        proc(fake, 502, 1, 500, "linker64", List.of("/usr/bin/bash"));
        for (int i = 600; i < 604; i++) proc(fake, i, 100, 600, "other", List.of("other"));
        Rec sig8 = new Rec();
        Lines out8 = new Lines();
        GlibcProcess over = capped.start(out8, sig8);
        int rc8 = over.waitFor();
        String why = String.valueOf(over.failure());
        check(why.contains("同时存活 3 个进程，超过上限 2"), "⑧ 超上限给原因：" + why);
        check(why.contains("：500:"), "⑧ 原因带顶层进程号");
        check(why.contains("501:python3") && why.contains("502:bash"), "⑧ 组员按 --argv0 / argv[0] 取名（含被收养的 502）");
        check(!why.contains("600"), "⑧ 别的组不算");
        eq(sig8.sent, List.of("STOP -500", "KILL -500"), "⑧ 超上限整组先停再杀");
        check(over.cancelled() && rc8 != 0, "⑧ 超上限后顶层结束（rc=" + rc8 + "）");
        check(out8.all.contains("E [GlibcProcess] " + why), "⑧ 记一行日志");
        // 负对照：同一组、上限 3（= 成员数）→ 不动
        GlibcProcess.Command atCap = GlibcProcess.command(env, bash, "-c", "capped").env("SLEEP", "30").processCap(3);
        atCap.inherited = inh;
        atCap.proc = fake;
        Rec sig9 = new Rec();
        GlibcProcess fine = atCap.start(new Lines(), sig9);
        eq(fine.pid(), 500, "⑧ 负对照认出顶层 500");
        Thread.sleep(GlibcProcess.CAP_POLL_MS * 4);
        check(fine.failure() == null && sig9.sent.isEmpty() && !fine.cancelled(), "⑧ 负对照：成员数 = 上限不判失败、不发信号");
        fine.cancel();
        fine.waitFor();
        eq(ProcTree.pgrpOf("502 (we ird) (x) S 1 500 500 0"), 500, "⑧ comm 带空格括号时进程组号读对");
        eq(ProcTree.pgrpOf("garbage"), -1, "⑧ 读不懂的 stat 进程组号 -1");

        // ⑦
        eq(ProcTree.ppidOf("201 (we ird) (x) S 200 201 0 0"), 200, "comm 带空格括号");
        eq(ProcTree.ppidOf("garbage"), -1, "读不懂的 stat");

        System.out.println((failures == 0 ? "PASS" : "FAIL") + " GlibcProcessTest: " + checks + " checks, " + failures + " failed");
        if (failures != 0) System.exit(1);
    }

    private static void proc(File root, int pid, int ppid, String comm, List<String> argv) throws IOException {
        proc(root, pid, ppid, pid, comm, argv);
    }

    private static void proc(File root, int pid, int ppid, int pgrp, String comm, List<String> argv) throws IOException {
        File d = new File(root, Integer.toString(pid));
        d.mkdirs();
        Files.write(new File(d, "stat").toPath(), (pid + " (" + comm + ") S " + ppid + " " + pgrp + " 0 0 -1\n").getBytes(StandardCharsets.UTF_8));
        StringBuilder b = new StringBuilder();
        for (String a : argv) b.append(a).append('\0');
        Files.write(new File(d, "cmdline").toPath(), b.toString().getBytes(StandardCharsets.UTF_8));
    }
}
