package org.s2arm.android.pack;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.zip.GZIPOutputStream;

/**
 * Tar / PackPayload（宿主 JDK 真跑，期望在测试里手写）：
 *   ① 宿主 tar 造的包（bsdtar 或 GNU tar，pax 与 GNU 两种格式）：长路径、绝对符号链接、硬链接、执行位、空目录逐个对上
 *   ② 负对照：绝对路径、..、顶层不在环境包目录里、先放外指符号链接再往下写——都报错，外面的文件不出现
 *   ③ base-256 大小、pax 记录
 *   ④ 戳记：没有戳记要重建、相同不重建、期望为空不重建
 *   ⑤ 重建：旧树删掉（不跟随外指链接）、修补按序跑、清单文件核过、戳记最后写、进度到 100
 *   ⑥ 负对照：sha256 不符 / 清单文件不符 / 修补退出码非 0 / 自检没输出——都不写戳记
 *   ⑦ guest 变量逐字等于约定，经 command() 进到进程环境，S2A_GLD_SETSID=1 仍在
 */
public final class PackPayloadTest {
    private static int failures, checks;

    private static void check(boolean ok, String what) {
        checks++;
        System.out.println((ok ? "✓ " : "✗ ") + what);
        if (!ok) failures++;
    }

    private static void eq(Object got, Object want, String what) {
        check(want.equals(got), what + "：" + got + (want.equals(got) ? "" : "（期望 " + want + "）"));
    }

    private interface Body {
        void run() throws Exception;
    }

    private static void throwsWith(Body b, String needle, String what) {
        try {
            b.run();
            check(false, what + "：没有报错");
        } catch (Exception e) {
            check(String.valueOf(e.getMessage()).contains(needle), what + "：" + e.getMessage());
        }
    }

    // ---- 手造 ustar（测试侧写法，与被测实现无关） ----
    private static void octal(byte[] h, int off, int len, long v) {
        String s = Long.toOctalString(v);
        while (s.length() < len - 1) s = "0" + s;
        byte[] b = s.getBytes(StandardCharsets.US_ASCII);
        System.arraycopy(b, 0, h, off, b.length);
    }

    private static void entry(ByteArrayOutputStream o, String name, char type, String link, byte[] data, int mode) {
        byte[] h = new byte[512];
        byte[] n = name.getBytes(StandardCharsets.UTF_8);
        System.arraycopy(n, 0, h, 0, Math.min(100, n.length));
        octal(h, 100, 8, mode);
        octal(h, 108, 8, 0);
        octal(h, 116, 8, 0);
        octal(h, 124, 12, data.length);
        octal(h, 136, 12, 0);
        h[156] = (byte) type;
        byte[] l = link.getBytes(StandardCharsets.UTF_8);
        System.arraycopy(l, 0, h, 157, l.length);
        System.arraycopy("ustar\u000000".getBytes(StandardCharsets.US_ASCII), 0, h, 257, 8);
        for (int i = 148; i < 156; i++) h[i] = ' ';
        long sum = 0;
        for (byte x : h) sum += x & 0xff;
        octal(h, 148, 7, sum);
        o.write(h, 0, 512);
        o.write(data, 0, data.length);
        o.write(new byte[(512 - data.length % 512) % 512], 0, (512 - data.length % 512) % 512);
    }

    private static byte[] end(ByteArrayOutputStream o) {
        o.write(new byte[1024], 0, 1024);
        return o.toByteArray();
    }

    private static byte[] gzip(byte[] b) throws IOException {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        try (GZIPOutputStream g = new GZIPOutputStream(o)) {
            g.write(b);
        }
        return o.toByteArray();
    }

    private static String sha(byte[] b) throws Exception {
        StringBuilder s = new StringBuilder();
        for (byte x : MessageDigest.getInstance("SHA-256").digest(b)) s.append(String.format("%02x", x & 0xff));
        return s.toString();
    }

    private static String read(File f) throws IOException {
        return new String(Files.readAllBytes(f.toPath()), StandardCharsets.UTF_8);
    }

    private static void write(File f, String s) throws IOException {
        f.getParentFile().mkdirs();
        Files.write(f.toPath(), s.getBytes(StandardCharsets.UTF_8));
    }

    // ① 宿主 tar
    private static void hostTar(File tmp) throws Exception {
        Process v = new ProcessBuilder("tar", "--version").redirectErrorStream(true).start();
        String ver = new String(v.getInputStream().readAllBytes(), StandardCharsets.UTF_8);
        v.waitFor();
        boolean bsd = ver.contains("bsdtar");
        for (String fmt : bsd ? new String[] {"pax", "gnutar"} : new String[] {"pax", "gnu"}) {
            File src = new File(tmp, "src-" + fmt), dst = new File(tmp, "dst-" + fmt);
            String deep = "rootfs/usr/lib/" + "d".repeat(60) + "/" + "e".repeat(60) + "/libx.so.1";   // > 100 字节
            write(new File(src, deep), "deep");
            write(new File(src, "rootfs/usr/bin/perl"), "perl-bin");
            new File(src, "rootfs/usr/bin/perl").setExecutable(true, false);
            Files.createLink(new File(src, "rootfs/usr/bin/perl5.40.1").toPath(), new File(src, "rootfs/usr/bin/perl").toPath());
            Files.createSymbolicLink(new File(src, "rootfs/usr/lib/cert.pem").toPath(), Path.of("/etc/ssl/certs/ca-certificates.crt"));
            Files.createSymbolicLink(new File(src, "rootfs/usr/bin/python3").toPath(), Path.of("python3.13"));
            write(new File(src, "tool/tools/a.py"), "print(1)");
            new File(src, "s2a-fonts/empty").mkdirs();
            File ar = new File(tmp, "t-" + fmt + ".tar");
            ProcessBuilder pb = new ProcessBuilder("tar", "--format", fmt, "-cf", ar.getPath(), "-C", src.getPath(), "rootfs", "tool", "s2a-fonts")
                .redirectErrorStream(true);
            pb.environment().put("COPYFILE_DISABLE", "1");   // 同 build_payload.sh：macOS 不夹带 ._ 附属文件
            Process p = pb.start();
            String o = new String(p.getInputStream().readAllBytes(), StandardCharsets.UTF_8);
            if (p.waitFor() != 0) { check(false, "宿主 tar 造 " + fmt + " 包失败：" + o); continue; }
            long[] last = {0};
            long n;
            try (var in = Files.newInputStream(ar.toPath())) {
                n = Tar.unpack(in, dst, PackPayload.ROOTS, b -> last[0] = b);
            }
            String t = "① " + (bsd ? "bsdtar " : "GNU tar ") + fmt + "：";
            eq(read(new File(dst, deep)), "deep", t + "长路径文件");
            eq(read(new File(dst, "rootfs/usr/bin/perl5.40.1")), "perl-bin", t + "硬链接内容");
            check(new File(dst, "rootfs/usr/bin/perl").canExecute(), t + "执行位保留");
            check(!new File(dst, "tool/tools/a.py").canExecute(), t + "无执行位的文件不加执行位");
            eq(Files.readSymbolicLink(new File(dst, "rootfs/usr/lib/cert.pem").toPath()).toString(), "/etc/ssl/certs/ca-certificates.crt", t + "绝对符号链接原样");
            eq(Files.readSymbolicLink(new File(dst, "rootfs/usr/bin/python3").toPath()).toString(), "python3.13", t + "相对符号链接原样");
            check(new File(dst, "s2a-fonts/empty").isDirectory(), t + "空目录");
            eq(n, 4L + 8 + 8, t + "普通文件字节合计（deep 4 + perl 8 + a.py 8，硬链接不计）");
            eq(last[0], n, t + "进度回调末值 = 合计");
        }
    }

    // ② 负对照
    private static void escapes(File tmp) throws Exception {
        File outside = new File(tmp, "outside");
        outside.mkdirs();
        String[][] cases = {
            {"/abs", "绝对路径"}, {"rootfs/../../x", "非法"}, {"evil/x", "顶层目录"},
        };
        int i = 0;
        for (String[] c : cases) {
            ByteArrayOutputStream o = new ByteArrayOutputStream();
            entry(o, c[0], '0', "", "x".getBytes(StandardCharsets.UTF_8), 0644);
            byte[] ar = end(o);
            File d = new File(tmp, "neg" + i++);
            throwsWith(() -> Tar.unpack(new ByteArrayInputStream(ar), d, PackPayload.ROOTS, null), c[1], "② 条目 " + c[0] + " 报错");
        }
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        entry(o, "rootfs/l", '2', outside.getPath(), new byte[0], 0777);
        entry(o, "rootfs/l/pwn", '0', "", "pwn".getBytes(StandardCharsets.UTF_8), 0644);
        byte[] ar = end(o);
        File d = new File(tmp, "neg-link");
        throwsWith(() -> Tar.unpack(new ByteArrayInputStream(ar), d, PackPayload.ROOTS, null), "目标目录外", "② 经外指符号链接往外写 报错");
        check(!new File(outside, "pwn").exists(), "② 外面没有出现 pwn");
        ByteArrayOutputStream h = new ByteArrayOutputStream();
        entry(h, "rootfs/hl", '1', "../etc/passwd", new byte[0], 0644);
        byte[] har = end(h);
        throwsWith(() -> Tar.unpack(new ByteArrayInputStream(har), new File(tmp, "neg-hl"), PackPayload.ROOTS, null), "非法", "② 硬链接指向 .. 报错");
    }

    // ③
    private static void numbers() throws Exception {
        byte[] h = new byte[12];
        h[0] = (byte) 0x80;
        h[11] = 0x01;
        h[10] = 0x02;
        eq(Tar.number(h, 0, 12), 0x0201L, "③ base-256 大小");
        byte[] o = "0000644\0".getBytes(StandardCharsets.US_ASCII);
        eq(Tar.number(o, 0, 8), 0644L, "③ 八进制");
        String rec1 = "path=rootfs/a\n", rec2 = "size=7\n";
        String pax = (rec1.length() + 3) + " " + rec1 + (rec2.length() + 2) + " " + rec2;
        String[] kv = Tar.pax(pax.getBytes(StandardCharsets.UTF_8));
        eq(kv[0], "rootfs/a", "③ pax path");
        eq(kv[2], "7", "③ pax size");
    }

    private static final class Rec implements PackPayload.Runner {
        final List<String> calls = new ArrayList<>();
        int failAt = -1;
        String selfCheck = "guest ok\n";

        @Override public int run(String program, List<String> args, StringBuilder out) {
            calls.add(program + " " + String.join(" ", args));
            if (calls.size() - 1 == failAt) { out.append("boom\n"); return 3; }
            if (args.get(0).equals("-c")) out.append(selfCheck);
            return 0;
        }
    }

    private static byte[] payload() {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        entry(o, "./", '5', "", new byte[0], 0755);
        entry(o, "./rootfs/usr/lib/s2a/", '5', "", new byte[0], 0755);
        entry(o, "./rootfs/usr/lib/s2a/libs2a_execld.so", '0', "", "SHIM".getBytes(StandardCharsets.UTF_8), 0755);
        entry(o, "./rootfs/usr/bin/python3", '2', "python3.13", new byte[0], 0777);
        entry(o, "./tool/tools/guest_fix.py", '0', "", "#".getBytes(StandardCharsets.UTF_8), 0644);
        entry(o, "./s2a-fonts/a.bfttf", '0', "", "FONT".getBytes(StandardCharsets.UTF_8), 0644);
        return end(o);
    }

    // ④ ⑤ ⑥
    private static void rebuild(File tmp) throws Exception {
        File files = new File(tmp, "files");
        PackPayload pp = new PackPayload(files);
        check(pp.needsRebuild("abc"), "④ 没有戳记要重建");
        check(!pp.needsRebuild(""), "④ 期望戳记为空不重建");
        byte[] gzBytes = gzip(payload());
        String want = sha(gzBytes);
        File gz = new File(tmp, "payload.pkg");
        Files.write(gz.toPath(), gzBytes);
        Map<String, String> man = Map.of("rootfs/usr/lib/s2a/libs2a_execld.so", sha("SHIM".getBytes(StandardCharsets.UTF_8)));

        File outside = new File(tmp, "keep");
        write(new File(outside, "precious"), "p");
        write(new File(files, "rootfs/old.txt"), "old");
        Files.createSymbolicLink(new File(files, "rootfs/out").toPath(), outside.toPath());
        write(new File(files, "build/work.txt"), "w");
        Rec r = new Rec();
        List<Integer> pct = new ArrayList<>();
        pp.rebuild(gz, want, 12, man, r, pct::add);
        String f = files.getPath();
        check(!new File(files, "rootfs/old.txt").exists(), "⑤ 旧 rootfs 删掉");
        check(new File(outside, "precious").isFile(), "⑤ 删旧树不跟随外指链接（外面的文件还在）");
        check(new File(files, "build/work.txt").isFile(), "⑤ 不在环境包里的目录不动（build/）");
        eq(read(new File(files, "s2a-fonts/a.bfttf")), "FONT", "⑤ 解包内容");
        eq(r.calls, List.of(
            f + "/rootfs/usr/bin/python3 " + f + "/tool/tools/guest_fix.py " + f + "/rootfs " + f + "/tool",
            f + "/rootfs/usr/bin/python3 " + f + "/tool/tools/fix_globalization.py " + f + "/tool/toolchain/dotnet",
            f + "/rootfs/usr/bin/python3 -c import capstone, lz4, numpy, PIL, zstandard; print('guest ok')"), "⑤ 修补按序");
        eq(read(new File(files, ".s2a-payload")), want, "⑤ 戳记 = payload.pkg 的 sha256");
        check(!pp.needsRebuild(want), "④ 戳记相同不重建");
        eq(pct.get(pct.size() - 1), 100, "⑤ 进度到 100");
        check(pct.contains(99), "⑤ 解包完进度 99");

        // ⑥ 解包前核整文件：不符就报、本机旧环境（戳记 + 三个顶层目录）一点不动、guest 一条都不跑。
        //    负对照 = 上面 ⑤ 同一套布置、戳记对得上时旧树确实被换掉；这里换成对不上，旧树必须原样还在。
        write(new File(files, "rootfs/old.txt"), "old");
        Rec none = new Rec();
        throwsWith(() -> pp.rebuild(gz, "00" + want.substring(2), 0, man, none, p -> {}),
            "sha256 不符（解包前核，本机旧环境未动）", "⑥ 环境包 sha256 不符 报错");
        eq(read(new File(files, ".s2a-payload")), want, "⑥ sha256 不符：旧戳记不动");
        eq(read(new File(files, "rootfs/old.txt")), "old", "⑥ sha256 不符：旧 rootfs 不删");
        eq(read(new File(files, "s2a-fonts/a.bfttf")), "FONT", "⑥ sha256 不符：旧 s2a-fonts 不删");
        eq(none.calls, List.of(), "⑥ sha256 不符：guest 一条都不跑");
        File cut = new File(tmp, "cut.pkg");
        Files.write(cut.toPath(), java.util.Arrays.copyOf(gzBytes, gzBytes.length - 7));
        throwsWith(() -> pp.rebuild(cut, want, 0, man, new Rec(), p -> {}),
            "解包前核，本机旧环境未动", "⑥ 下载不全（截掉 7 字节）解包前就报");
        eq(read(new File(files, "rootfs/old.txt")), "old", "⑥ 下载不全：旧 rootfs 不删");
        throwsWith(() -> pp.rebuild(new File(tmp, "nope.pkg"), want, 0, man, new Rec(), p -> {}),
            "nope.pkg", "⑥ 环境包文件不存在 报错带路径");
        eq(read(new File(files, ".s2a-payload")), want, "⑥ 文件不存在：旧戳记不动");
        // 读 APK 带的戳记
        eq(PackPayload.readStamp(new ByteArrayInputStream((want.toUpperCase() + "\n").getBytes(StandardCharsets.UTF_8))), want,
            "⑥ readStamp 去空白、转小写");
        throwsWith(() -> PackPayload.readStamp(new ByteArrayInputStream("abc\n".getBytes(StandardCharsets.UTF_8))),
            "不是 sha256", "⑥ readStamp 不是 64 位十六进制 报错");
        throwsWith(() -> PackPayload.readStamp(new ByteArrayInputStream(new byte[0])), "不是 sha256", "⑥ readStamp 空 报错");
        throwsWith(() -> pp.rebuild(gz, want, 0,
            Map.of("rootfs/usr/lib/s2a/libs2a_execld.so", sha("X".getBytes(StandardCharsets.UTF_8))), new Rec(), p -> {}),
            "清单里的文件 sha256 不符", "⑥ 清单文件 sha256 不符 报错");
        throwsWith(() -> pp.rebuild(gz, want, 0, Map.of("rootfs/nope", "00"), new Rec(), p -> {}),
            "缺清单里的文件", "⑥ 缺清单文件 报错");
        Rec bad = new Rec();
        bad.failAt = 1;
        throwsWith(() -> pp.rebuild(gz, want, 0, man, bad, p -> {}),
            "fix_globalization.py）失败（退出码 3）：boom", "⑥ 修补退出码非 0 报错并带输出");
        check(!new File(files, ".s2a-payload").exists(), "⑥ 修补失败不写戳记");
        Rec silent = new Rec();
        silent.selfCheck = "ImportError: numpy\n";
        throwsWith(() -> pp.rebuild(gz, want, 0, man, silent, p -> {}),
            "自检没有输出 guest ok", "⑥ 自检没输出 guest ok 报错");
        check(!new File(files, ".s2a-payload").exists(), "⑥ 自检失败不写戳记");
    }

    // ⑦
    private static void variables(File tmp) throws Exception {
        File files = new File(tmp, "vf");
        PackPayload pp = new PackPayload(files);
        String f = files.getPath();
        Map<String, String> want = new LinkedHashMap<>();
        want.put("PERL5LIB", f + "/tool/perl5:" + f + "/rootfs/usr/lib/aarch64-linux-gnu/perl-base:" + f + "/rootfs/usr/share/perl5");
        want.put("PYTHONUNBUFFERED", "1");
        want.put("S2A_PY", f + "/rootfs/usr/bin/python3");
        want.put("S2A_PYTHON", f + "/rootfs/usr/bin/python3");
        want.put("DOTNET_ROOT", f + "/tool/toolchain/dotnet");
        want.put("DOTNET_SYSTEM_GLOBALIZATION_INVARIANT", "1");
        want.put("S2A_NX_UNPACK", f + "/tool/nx_unpack/nx_unpack");
        want.put("S2A_PREBUILT_TOOLS", f + "/tool/s2a/Binaries/Prepare");
        want.put("S2A_ANDROID_ENGINE", f + "/tool/s2a/Binaries/Android/engine");
        want.put("DSX_LIB", f + "/tool/s2a/Binaries/Prepare/dsh_vklib/libdsx.so");
        want.put("S2A_ROOTS_LEAN", "1");
        want.put("S2A_ANDROID_FETCH_BANNER", "1");
        want.put("SSL_CERT_FILE", f + "/rootfs/etc/ssl/certs/ca-certificates.crt");
        want.put("S2A_MEM_TOTAL_GB", "12");
        want.put("S2A_MEM_AVAIL_MB", "5120");
        want.put("S2A_NCPU", "8");
        Map<String, String> got = pp.guestVariables(12, 5120, 8);
        eq(got, want, "⑦ guest 变量逐字");
        // 源头路数：(24 − 6) ÷ 2 = 9（手算，见 PackPayload.MAX_LANES 注释）；核数少于它照给，多于它封在 9，读不到（0）给 1
        eq(pp.guestVariables(12, 5120, 16).get("S2A_NCPU"), "9", "⑦ 16 核封在 9 路");
        eq(pp.guestVariables(12, 5120, 9).get("S2A_NCPU"), "9", "⑦ 9 核给 9 路");
        eq(pp.guestVariables(12, 5120, 0).get("S2A_NCPU"), "1", "⑦ 核数 0 给 1 路");

        File linker = new File(tmp, "linker64");
        PackEnvTest.touch(linker);
        for (String d : new String[] {"usr/lib/aarch64-linux-gnu", "usr/bin", "usr/lib/s2a"}) new File(pp.rootfs(), d).mkdirs();
        PackEnvTest.touch(new File(pp.rootfs(), "usr/lib/aarch64-linux-gnu/ld-linux-aarch64.so.1"));
        PackEnvTest.touch(new File(pp.rootfs(), "usr/lib/s2a/libs2a_execld.so"));
        pp.toolBin().mkdirs();
        pp.dotnetRoot().mkdirs();
        File apk = PackEnvTest.apk(tmp, "a.apk", PackEnv.BOOT_ENTRY, true);
        PackEnv env = pp.env(linker.getPath(), apk);
        eq(env.path(), f + "/tool/bin:" + f + "/rootfs/usr/bin:" + f + "/rootfs/bin", "⑦ PATH 逐字");
        eq(env.libraryPath(), f + "/rootfs/usr/lib/aarch64-linux-gnu:" + f + "/rootfs/lib/aarch64-linux-gnu:" + f + "/tool/toolchain/dotnet", "⑦ 库路径逐字");
        Map<String, String> e = pp.command(env, got, pp.python().getPath(), "-V").environment();
        boolean all = true;
        for (Map.Entry<String, String> kv : want.entrySet()) all &= kv.getValue().equals(e.get(kv.getKey()));
        check(all, "⑦ guest 变量全进到进程环境");
        eq(e.get("S2A_GLD_SETSID"), "1", "⑦ 顶层仍带 S2A_GLD_SETSID=1");
    }

    public static void main(String[] args) throws Exception {
        File tmp = Files.createTempDirectory("packpayload").toFile();
        try {
            hostTar(tmp);
            escapes(tmp);
            numbers();
            rebuild(tmp);
            variables(tmp);
        } finally {
            PackPayload.deleteTree(tmp.toPath());
        }
        System.out.println((failures == 0 ? "PASS" : "FAIL") + " PackPayloadTest: " + checks + " checks, " + failures + " failed");
        if (failures != 0) System.exit(1);
    }
}
