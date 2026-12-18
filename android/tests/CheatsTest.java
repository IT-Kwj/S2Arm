// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
package org.s2arm.android;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.TreeSet;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * 金手指面板的纯逻辑（Cheats，同 iOS ios/vpad_cheats.m / ios/cheats_parse.m）。参数：安卓资源目录、iOS l10n 目录。
 * <ul>
 * <li>解析：iOS 单测 runtime/tests/t_cheats_parse.m 的 9 条手推期望原样搬来，另加 C# Trim 口径的空白、没有指令的段；</li>
 * <li>面板上的一份文件：分组标题与缩进、主代码不列、写死地址；</li>
 * <li>版本（同服务层 Cheats.cs BuildMatches / HeaderMatches，手推期望）；来源（Mac #2489）：公开库来源且版本不符不列；</li>
 * <li>enabled.txt / status.txt 读写、导入改名、删文件停用、文案中英逐字等于 iOS（安卓自己的三条另核存在）。</li>
 * </ul>
 * 与服务层 Cheats.cs 的 Parse / BuildMatches / HeaderMatches 原文逐个对在 cheats_reference_test.py。
 */
public final class CheatsTest {
    private static int checks;

    private static void eq(Object got, Object want, String what) { checks++; if (!java.util.Objects.equals(want, got)) throw new AssertionError(what + ": got " + got + " want " + want); }
    private static void demand(boolean ok, String what) { checks++; if (!ok) throw new AssertionError(what); }

    private static String names(List<Cheats.Section> r) {
        if (r == null) return "(nil)";
        List<String> out = new ArrayList<>();
        for (Cheats.Section s : r) out.add(s.name);
        return String.join(",", out);
    }
    private static String field(List<Cheats.Section> r, String which) {
        List<String> out = new ArrayList<>();
        for (Cheats.Section s : r) out.add(which.equals("fixed") ? (s.fixed ? "1" : "0") : which.equals("folder") ? String.valueOf(s.folder) : s.master ? "1" : "0");
        return String.join(",", out);
    }
    private static String read(Path p) throws IOException { return new String(Files.readAllBytes(p), StandardCharsets.UTF_8); }
    private static String xml(Path res, String dir, String name) throws IOException {
        Matcher m = Pattern.compile("<string name=\"" + name + "\">([^<]*)</string>").matcher(read(res.resolve(dir).resolve("strings.xml")));
        if (!m.find()) throw new AssertionError(dir + " has no " + name);
        return m.group(1).replace("\\'", "'");
    }
    private static String ios(Path l10n, String lproj, String key) throws IOException {
        Matcher m = Pattern.compile("\"" + Pattern.quote(key) + "\"\\s*=\\s*\"((?:[^\"\\\\]|\\\\.)*)\";").matcher(read(l10n.resolve(lproj).resolve("S2ArmHost.strings")));
        if (!m.find()) throw new AssertionError(lproj + " has no " + key);
        return m.group(1).replace("\\\"", "\"");
    }
    private static String numbered(String ios) {   // %@ → %1$s、%2$s …
        StringBuilder out = new StringBuilder(); int n = 0, from = 0;
        for (int at; (at = ios.indexOf("%@", from)) >= 0; from = at + 2) out.append(ios, from, at).append('%').append(++n).append("$s");
        return out.append(ios.substring(from)).toString();
    }
    private static byte[] zipOf(String[] names, byte[][] data) throws IOException {
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        try (ZipOutputStream zip = new ZipOutputStream(out)) {
            for (int i = 0; i < names.length; i++) {
                zip.putNextEntry(new ZipEntry(names[i]));
                if (data[i] != null) zip.write(data[i]);
                zip.closeEntry();
            }
        }
        return out.toByteArray();
    }

    private static String rows(Cheats.File f) {
        List<String> out = new ArrayList<>();
        for (Cheats.Row r : f.rows) out.add((r.header ? "#" : "") + r.name + "@" + r.depth);
        return String.join(",", out);
    }

    public static void main(String[] args) throws Exception {
        Path res = Path.of(args[0]), l10n = Path.of(args[1]);

        // ① 解析：iOS t_cheats_parse.m 的 9 条（期望按 Atmosphere 格式手推）
        String lf = "[Game US 1.0.5]\n\n[Money Max]\n580F0000 04824468\n580F1000 00000370\n\n{Master}\n04000000 00000010 00000001\n[Job Points]\n780F0000 00000088\n";
        List<Cheats.Section> r = Cheats.parse(lf);
        eq(names(r), "Money Max,Master,Job Points", "① LF：标题段不算条目，三条按顺序");
        eq(field(r, "master"), "0,1,0", "② 花括号段标主代码");
        eq(names(Cheats.parse(lf.replace("\n", "\r\n"))), "Money Max,Master,Job Points", "③ CRLF 同 LF");
        eq(names(Cheats.parse("04000000 00000010 00000001\n")), "未命名", "④ 段外开头的指令归「未命名」");
        eq(names(Cheats.parse("[]\n1\n{}\n2\n")), "未命名,主代码", "⑤ 空名：方括号「未命名」、花括号「主代码」");
        eq(Cheats.parse("[坏\n04000000 00000010 00000001\n"), null, "⑥ 括号不闭合整份回 null");
        eq(Cheats.parse("[只有标题]\n\n").size(), 0, "⑦ 只有标题没有指令：0 条");
        List<Cheats.Section> fx = Cheats.parse("[Coins]\n02100000 5C27B318 0000270f\n[Health]\n11160000 5C3BE7DC 00000000\n01100000 5C3BE7DC 00000006\n20000000\n"
            + "[Moonjump]\n80000002\n580F0000 0149D940\n580F1000 00000090\n640F0000 00000000 42000000\n20000000\n[Code]\n040E0000 00C72FB8 00000002\n[HeapPtr]\n58100000 00001000\n");
        eq(field(fx, "fixed"), "1,1,0,0,1", "⑧ 写死地址：金币 / 血量 / 堆指针是，超级跳指针链 / 改代码不是");
        List<Cheats.Section> fo = Cheats.parse("[Character]\n20000000\n[Inf HP]\n04000000 00000010 00000001\n[Damage]\n20000000\n[x2]\n04000000 00000020 00000002\n20000000\n"
            + "[Damage end]\n20000001\n[Character end]\n20000001\n");
        eq(field(fo, "folder"), "1,0,1,0,2,2", "⑨ 分组：开始 1、普通 0、结束 2；多行里带 20000000 的是普通条目");
        // 另加：C# Trim 口径（不换行空格、全角空格算空白，零宽空格不算）、括号里只有空白、主代码单行 20000000 不是分组
        eq(names(Cheats.parse("\u00a0[ 名字\u3000]\u00a0\n04000000 00000010 00000001\n")), "名字", "① 不换行 / 全角空格按 C# Trim 去掉");
        eq(names(Cheats.parse("\u200b[x]\n04000000 00000010 00000001\n")), "未命名", "① 零宽空格不是空白：那一行是指令，不是段头");
        eq(names(Cheats.parse("[ \t]\n1\n")), "未命名", "① 括号里只有空白 = 未命名");
        eq(field(Cheats.parse("{m}\n20000000\n"), "folder"), "0", "① 主代码里单行 20000000 不是分组");
        eq(Cheats.parse("[a]\n1\n[b\n"), null, "① 后面的段头坏了也整份作废");
        eq(Cheats.parse("[a}\n1\n"), null, "① 括号不配对整份作废");
        demand(Cheats.fixedAddress("01100000 5C3BE7DC 00000006") && !Cheats.fixedAddress("01000000 5C3BE7DC 00000006"), "① 写死地址：0 / 1 型看第 3 位");
        demand(Cheats.fixedAddress("58100000 00001000") && !Cheats.fixedAddress("58000000 00001000") && !Cheats.fixedAddress("58101000 00001000"),
            "① 写死地址：5 型要区号非 0 且第 5 位为 0");
        demand(!Cheats.fixedAddress("0110000X 1") && !Cheats.fixedAddress("01100000x") && !Cheats.fixedAddress("0110000"), "① 写死地址：非十六进制 / 第 9 位不是空白 / 不足 8 位都不算");

        // ② 面板上的一份文件：分组标题按层级缩进、主代码不列、写死地址记下
        Cheats.File view = Cheats.view("a.txt", "[Character]\n20000000\n[Inf HP]\n04000000 00000010 00000001\n[Damage]\n20000000\n[x2]\n04000000 00000020 00000002\n20000000\n"
            + "[Damage end]\n20000001\n[Character end]\n20000001\n{Master}\n04000000 00000010 00000001\n[Coins]\n02100000 5C27B318 0000270f\n", "player", "");
        eq(rows(view), "#Character@0,Inf HP@1,#Damage@1,x2@2,Coins@0", "② 分组标题、缩进、分组结束回退、主代码不列");
        eq(view.names, List.of("Inf HP", "x2", "Coins"), "② 开关条目");
        eq(view.fixed, Set.of("Coins"), "② 写死地址的条目");
        eq(view.key("x2"), "a.txt/x2", "② 开关键 = 文件名/条目名");
        demand(Cheats.view("b.txt", "[坏\n1\n", "player", "").bad, "② 括号不闭合：作废，不列条目");
        eq(rows(Cheats.view("c.txt", "[end]\n20000001\n[x]\n1\n", "player", "")), "x@0", "② 多余的分组结束不让层级变负");

        // ③ 版本（同服务层 Cheats.cs：BuildMatches(主名) && (没有条目 || HeaderMatches(首行))，维护者 #2496 定）；来源（Mac #2489）：公开库来源且不符不列
        String id = "0123456789abcdef0011223344556677";   // 本局主程序构建号（s2a_main_build_id，小写十六进制）
        eq(Cheats.gameBuild(id), "0123456789ABCDEF", "③ 页脚：本局构建号前 16 位、大写");
        eq(Cheats.gameBuild("0123"), "", "③ 页脚：不到 16 位不显示");
        eq(Cheats.gameBuild(null), "", "③ 页脚：取不到不显示");
        eq(Cheats.stem("0123456789ABCDEF.cheatsdb.txt"), "0123456789ABCDEF.cheatsdb", "③ 主名只去最后一个扩展名（GetFileNameWithoutExtension）");
        demand(Cheats.buildMatches("0123456789ABCDEF", id), "③ 文件名：本局构建号以它开头（不分大小写）");
        demand(Cheats.buildMatches("0123456789abcdef", "0123456789ABCDEF99"), "③ 文件名：小写也认");
        demand(!Cheats.buildMatches("FEDCBA9876543210", id), "③ 文件名：别的版本");
        demand(!Cheats.buildMatches("0123456789ABCDEF", ""), "③ 文件名：本局构建号不知道 = 不符");
        demand(!Cheats.buildMatches("0123456789ABCDEF", "0123"), "③ 文件名：本局构建号比它短 = 不符");
        demand(Cheats.buildMatches("0123456789ABCDEF.cheatsdb", ""), "③ 文件名：主名不是 16 位，不看");
        demand(Cheats.buildMatches("0123456789ABCDEG", ""), "③ 文件名：16 位但不全是十六进制，不看");
        demand(Cheats.headerMatches("[x]\n1\n", ""), "③ 首行：没有 BID= 不看");
        demand(Cheats.headerMatches("[cheatsdb BID=0123456789ABCDEFffff]\n", id), "③ 首行：够 16 位，本局构建号以前 16 位开头");
        demand(!Cheats.headerMatches("[cheatsdb BID=FEDCBA9876543210]\n", id), "③ 首行：别的版本");
        demand(!Cheats.headerMatches("bid=fedcba9876543210\n", id), "③ 首行：bid= 小写也认（不分大小写）");
        demand(Cheats.headerMatches("bid=0123456789abcdef\n", id), "③ 首行：bid= 小写、对得上");
        demand(Cheats.headerMatches("BID=FEDCBA987654321\n", id), "③ 首行：不到 16 位算对得上");
        demand(Cheats.headerMatches("BID= FEDCBA9876543210\n", id), "③ 首行：等号后有空白 = 没有十六进制串，算对得上");
        demand(Cheats.headerMatches("BID =FEDCBA9876543210\n", id), "③ 首行：BID 和等号之间有空白 = 没有 BID=，不看");
        demand(Cheats.headerMatches("x BID=zz BID=FEDCBA9876543210\n", id), "③ 首行：只看第一个 BID=");
        demand(Cheats.headerMatches("B\u0131D=FEDCBA9876543210\n", id), "③ 首行：BıD= 不是 BID=（.NET OrdinalIgnoreCase 不折 ı）");
        demand(!Cheats.headerMatches("BID=0123456789ABCDEF\n", ""), "③ 首行：本局构建号不知道 = 不符");
        demand(Cheats.headerMatches("[x]\nBID=FEDCBA9876543210\n", id), "③ 首行：只看首行");
        String other = "[x]\n04000000 00000010 00000001\n";
        demand(!Cheats.view("0123456789ABCDEF.txt", "[c BID=FEDCBA9876543210]\n" + other, "player", id).versionOk, "③ 文件名对、BID= 不对：不符（两条都要对上）");
        demand(!Cheats.view("FEDCBA9876543210.txt", "[c BID=0123456789ABCDEF]\n" + other, "player", id).versionOk, "③ BID= 对、文件名不对：不符");
        demand(Cheats.view("0123456789ABCDEF.txt", "[c BID=FEDCBA9876543210]\n[只有标题]\n", "player", id).versionOk, "③ 文件里没有条目：不看首行");
        demand(Cheats.view("0123456789ABCDEF.cheatsdb.txt", "[c BID=0123456789ABCDEF]\n" + other, "player", id).versionOk, "③ 带库简名的文件名不看，首行对得上");
        demand(!Cheats.view("my.txt", "BID=0123456789ABCDEF\n" + other, "player", "").versionOk, "③ 本局构建号不知道、首行要比：不符");
        demand(Cheats.view("my.txt", other, "player", "").versionOk, "③ 本局构建号不知道、什么都不用比：对得上");
        demand(Cheats.view("FEDCBA9876543210.txt", "[坏\n", "player", id).versionOk, "③ 作废的文件不比版本（服务层只报格式不对）");
        eq(Cheats.view("FEDCBA9876543210.cheatsdb.txt", "[c BID=FEDCBA9876543210]\n" + other, "library", id), null, "③ 公开库来源、版本不符：不列");
        demand(Cheats.view("0123456789ABCDEF.cheatsdb.txt", "[c BID=0123456789ABCDEF]\n" + other, "library", id).versionOk, "③ 公开库来源、版本相符：列");
        Cheats.File mine = Cheats.view("FEDCBA9876543210.txt", other, "player", id);
        demand(mine != null && !mine.versionOk, "③ 玩家导入的版本不符：照列，标不符");
        eq(Cheats.sources("{\"a.txt\": {\"from\": \"library\", \"repo\": \"r\"}, \"b.txt\": {\"from\": \"player\"}, \"c.txt\": {\"repo\": \"x\"}, \"d.txt\": 3}"),
            Map.of("a.txt", "library", "b.txt", "player"), "③ sources.json：只取有 from 的");
        eq(Cheats.sources("not json"), Map.of(), "③ sources.json 读坏 = 空");
        eq(Cheats.sources("[1]"), Map.of(), "③ sources.json 不是对象 = 空");
        eq(Cheats.sources(null), Map.of(), "③ 没有 sources.json = 空");

        // ④ 整个目录：只列 *.txt（两份记录文件、._ 附属文件、子目录不列），按名字排序，sources.json 接上
        Path dir = Files.createTempDirectory("s2a-cheats-test");
        eq(Cheats.load(dir.resolve("missing"), id).size(), 0, "④ 目录不在 = 没有文件");
        Files.writeString(dir.resolve("b.txt"), other);
        Files.writeString(dir.resolve("A.TXT"), other);
        Files.writeString(dir.resolve("enabled.txt"), "b.txt/x\n");
        Files.writeString(dir.resolve("status.txt"), "b.txt/x\t生效中\n");
        Files.writeString(dir.resolve("._b.txt"), "junk");
        Files.writeString(dir.resolve("notes.md"), other);
        Files.createDirectory(dir.resolve("sub.txt"));
        Files.writeString(dir.resolve("FEDCBA9876543210.cheatsdb.txt"), "[cheatsdb BID=FEDCBA9876543210]\n" + other);
        Files.writeString(dir.resolve("FEDCBA9876543210.txt"), other);
        Files.writeString(dir.resolve("sources.json"), "{\"FEDCBA9876543210.cheatsdb.txt\": {\"from\": \"library\"}}");
        List<String> listed = new ArrayList<>();
        for (Cheats.File f : Cheats.load(dir, id)) listed.add(f.name + (f.versionOk ? "" : "!"));
        eq(listed, List.of("FEDCBA9876543210.txt!", "b.txt"), "④ 列哪些（.TXT 服务层在安卓上不读，也不列）、顺序、公开库不符的不列、玩家不符的标出来");
        Files.write(dir.resolve("bom.txt"), ("\uFEFF" + other).getBytes(StandardCharsets.UTF_8));
        Cheats.File bom = null;
        for (Cheats.File f : Cheats.load(dir, id)) if (f.name.equals("bom.txt")) bom = f;
        eq(bom == null ? null : bom.names, List.of("x"), "④ 开头带 BOM 的照常认第一段（同 File.ReadAllText）");
        Files.delete(dir.resolve("bom.txt"));
        eq(Cheats.text(new byte[] {(byte) 0xEF, (byte) 0xBB, (byte) 0xBF, 'a'}), "a", "④ 只去开头的 BOM");
        eq(Cheats.text("a\uFEFF".getBytes(StandardCharsets.UTF_8)), "a\uFEFF", "④ 中间的不动");

        // ⑤ enabled.txt / status.txt
        eq(Cheats.enabled("a/x\r\nb/y\n\nc/z"), new TreeSet<>(List.of("a/x", "b/y", "c/z")), "⑤ enabled：CRLF、空行（同 File.ReadAllLines）");
        eq(Cheats.enabled(null), new TreeSet<>(), "⑤ enabled：没有 = 全关");
        eq(Cheats.enabledText(new TreeSet<>(List.of("b/y", "a/x"))), "a/x\nb/y\n", "⑤ 写回：排序、一行一个、末尾换行");
        eq(Cheats.enabledText(new TreeSet<>()), "", "⑤ 全关：空文件");
        eq(Cheats.status("a/x\t生效中\r\nb/*\t版本不符\nno tab\n"), Map.of("a/x", "生效中", "b/*", "版本不符"), "⑤ status：键<TAB>状态，没有 TAB 的行不算");
        Path en = dir.resolve("enabled.txt");
        Cheats.write(en, "a/x\n".getBytes(StandardCharsets.UTF_8));
        eq(read(en), "a/x\n", "⑤ 原子写");
        eq(Files.exists(dir.resolve(".enabled.txt.tmp")), false, "⑤ 临时文件不留");

        // ⑥ 导入、删除、玩家分享、状态
        eq(Cheats.importName("0100.txt"), "0100.txt", "⑥ txt 原名");
        eq(Cheats.importName("cheats.TXT"), "cheats.txt", "⑥ .TXT 改成 .txt（服务层在安卓上只认 .txt）");
        eq(Cheats.importName("cheats"), "cheats.txt", "⑥ 没有 .txt 补上");
        eq(Cheats.importName("enabled.txt"), "cheat-enabled.txt", "⑥ 撞开关记录改名");
        eq(Cheats.importName("status.txt"), "cheat-status.txt", "⑥ 撞状态记录改名");
        eq(Cheats.importName("a/b.txt"), "a_b.txt", "⑥ 路径分隔符换掉");
        eq(Cheats.importName(""), "cheat.txt", "⑥ 没有名字");
        eq(Cheats.importName(".."), "cheat.txt", "⑥ 不许 ..");
        List<String> imported = new ArrayList<>();
        eq(Cheats.importFile(dir, "new", new ByteArrayInputStream(other.getBytes(StandardCharsets.UTF_8)), imported), null, "⑥ 导入成功");
        eq(read(dir.resolve("new.txt")), other, "⑥ 原样拷进来");
        eq(imported, List.of("new.txt"), "⑥ 导入名单：普通 txt 一份");
        eq(Cheats.importFile(dir, "big.txt", new ByteArrayInputStream(new byte[Cheats.MAX_IMPORT + 1])), "> 4 MB", "⑥ 超过 4 MB 不收");
        eq(Files.exists(dir.resolve("big.txt")), false, "⑥ 不收的不留文件");
        eq(Cheats.importFile(dir, "x.txt", null), "no data", "⑥ 读不到");
        InputStream broken = new InputStream() { @Override public int read() throws IOException { throw new IOException("boom"); } };
        eq(Cheats.importFile(dir, "y.txt", broken), "boom", "⑥ 读失败回原因");

        // ⑥b 导入 zip（#3034：常见金手指包是 zip，里面若干 txt；自动解出 txt，不必先解压）
        String zhCheat = "[中文标题 无敌]\n04000000 00000010 00000001\n";
        byte[] cheatZip = zipOf(new String[] {"pack/0100ABCDEF123456.txt", "pack/readme.md", "__MACOSX/pack/._0100ABCDEF123456.txt",
                "pack/._junk.txt", "pack/extra.TXT", "pack/dir/"},
            new byte[][] {zhCheat.getBytes(StandardCharsets.UTF_8), "readme".getBytes(StandardCharsets.UTF_8), "junk".getBytes(StandardCharsets.UTF_8),
                "junk".getBytes(StandardCharsets.UTF_8), other.getBytes(StandardCharsets.UTF_8), null});
        imported.clear();
        eq(Cheats.importFile(dir, "cheats.zip", new ByteArrayInputStream(cheatZip), imported), null, "⑥ zip 导入成功");
        eq(imported, List.of("0100ABCDEF123456.txt", "extra.txt"), "⑥ zip 只取 .txt，目录拍平跳过 __MACOSX / ._ / 非 txt");
        eq(read(dir.resolve("0100ABCDEF123456.txt")), zhCheat, "⑥ zip 里的 UTF-8 中文标题原样落盘");
        eq(read(dir.resolve("extra.txt")), other, "⑥ zip 里的 .TXT 也收、改成小写 .txt（服务层只在安卓认 .txt）");
        eq(Cheats.importFile(dir, "bad.zip", new ByteArrayInputStream("not zip".getBytes(StandardCharsets.UTF_8))), "not a zip", "⑥ 坏 zip 报原因");
        // ⑥c 中文 Windows 打的包：条目名 GBK、不带 UTF-8 标志位（期望手写：两份都收，中文文件名按 GBK 解对）
        java.io.ByteArrayOutputStream gbkOut = new java.io.ByteArrayOutputStream();
        try (ZipOutputStream zip = new ZipOutputStream(gbkOut, java.nio.charset.Charset.forName("GBK"))) {
            for (String n : new String[] {"金手指包/0100ABCDEF123457.txt", "金手指包/说明.txt"}) {
                zip.putNextEntry(new ZipEntry(n));
                zip.write(zhCheat.getBytes(StandardCharsets.UTF_8));
                zip.closeEntry();
            }
        }
        imported = new java.util.ArrayList<>();
        eq(Cheats.importFile(dir, "gbk.zip", new ByteArrayInputStream(gbkOut.toByteArray()), imported), null, "⑥c GBK 条目名的 zip 导入成功");
        eq(imported, List.of("0100ABCDEF123457.txt", "说明.txt"), "⑥c GBK 中文条目名解对、目录拍平");
        eq(read(dir.resolve("说明.txt")), zhCheat, "⑥c GBK 包里的 txt 原文落盘");
        // ⑥d 条目名逐个解（期望手写；GBK 码 说=CB B5 明=C3 F7）。安卓 ZipInputStream 按 UTF-8 解 GBK 名不抛、替成 U+FFFD（12-18 vivo 实测落成一串 �），
        //   所以名字不交给 ZipInputStream 的字符集，按 ISO-8859-1 拿回原字节自己解
        eq(Cheats.entryName("0100ABCDEF123457.txt"), "0100ABCDEF123457.txt", "⑥d ASCII 名原样");
        eq(Cheats.entryName("\u00CB\u00B5\u00C3\u00F7.txt"), "说明.txt", "⑥d 不带标志位的 GBK 名按 GBK 解");
        eq(Cheats.entryName("\u00E8\u00AF\u00B4\u00E6\u0098\u008E.txt"), "说明.txt", "⑥d 不带标志位的 UTF-8 名按 UTF-8 解");
        eq(Cheats.entryName("说明.txt"), "说明.txt", "⑥d 带标志位、已解好的名原样");
        eq(Cheats.entryName("\u0081 .txt"), "\u0081 .txt", "⑥d 两种都不是：按原字节留名，不丢");
        byte[] noTxt = zipOf(new String[] {"readme.md"}, new byte[][] {"x".getBytes(StandardCharsets.UTF_8)});
        eq(Cheats.importFile(dir, "none.zip", new ByteArrayInputStream(noTxt)), "no .txt in zip", "⑥ zip 里没有 txt 报原因");
        byte[] bigZip = zipOf(new String[] {"big.txt"}, new byte[][] {new byte[Cheats.MAX_IMPORT + 1]});
        imported.clear();
        eq(Cheats.importFile(dir, "big.zip", new ByteArrayInputStream(bigZip), imported), "> 4 MB", "⑥ zip 内单份超 4 MB 不收");
        eq(Files.exists(dir.resolve("big.txt")), false, "⑥ zip 超限一份都不留");
        eq(imported, List.of(), "⑥ zip 失败不报导入");
        String[] manyNames = new String[Cheats.MAX_ZIP_ENTRIES + 1];
        byte[][] tiny = new byte[manyNames.length][];
        for (int i = 0; i < manyNames.length; i++) { manyNames[i] = "c" + i + ".txt"; tiny[i] = "x".getBytes(StandardCharsets.UTF_8); }
        eq(Cheats.importFile(dir, "many.zip", new ByteArrayInputStream(zipOf(manyNames, tiny))), "too many .txt in zip", "⑥ zip 内 txt 份数封顶");
        eq(Cheats.without(new TreeSet<>(List.of("a.txt/x", "a.txt/y", "a.txt2/x", "b.txt/x")), "a.txt"), new TreeSet<>(List.of("a.txt2/x", "b.txt/x")), "⑥ 删文件只停用这份的");
        demand(Cheats.shared("0123456789ABCDEF.player.txt") && !Cheats.shared("player.txt.bak"), "⑥ 玩家分享按文件名");
        demand(Cheats.live("生效中") && Cheats.live("生效中（编进游戏）") && !Cheats.live("关") && !Cheats.live(null), "⑥ 已生效（绿色）");
        Cheats.File good = Cheats.view("g.txt", "[x]\n1\n[y]\n1\n", "player", "");
        eq(Cheats.fileStatus(Cheats.view("b.txt", "[坏\n", "player", ""), Map.of()), "格式不对", "⑥ 文件状态：作废");
        eq(Cheats.fileStatus(mine, Map.of()), "版本不符", "⑥ 文件状态：本面板判的不符");
        eq(Cheats.fileStatus(good, Map.of("g.txt/y", "版本不符")), "版本不符", "⑥ 文件状态：服务层报的不符");
        eq(Cheats.fileStatus(good, Map.of("g.txt/*", "格式不对")), "格式不对", "⑥ 文件状态：服务层给整份的");
        eq(Cheats.fileStatus(good, Map.of()), null, "⑥ 文件状态：没有");

        // ⑦ 文案：逐字同 iOS（%@ 写成 %1$s …）；安卓自己的三条两种语言都有
        String[][] same = {
            {"cheats_title", "cheats.title"}, {"cheats_import", "cheats.import"}, {"cheats_footer", "cheats.footer"}, {"cheats_footer_build_id", "cheats.footer.buildId"},
            {"cheats_delete_file", "cheats.deleteFile"}, {"cheats_delete_title", "cheats.delete.title"}, {"cheats_delete_message", "cheats.delete.message"},
            {"cheats_delete", "common.delete"}, {"cheats_error_delete_failed", "cheats.error.deleteFailed"}, {"cheats_error_toggle_not_saved", "cheats.error.toggleNotSaved"},
            {"cheats_fixed_address", "cheats.fixedAddress"}, {"cheats_unnamed", "cheats.unnamed"}, {"cheats_import_bad_item", "cheats.import.badItem"},
            {"cheats_import_failed", "cheats.import.failed"}, {"cheats_status_active", "cheats.status.active"}, {"cheats_status_packed", "cheats.status.packed"},
            {"cheats_status_address_not_ready", "cheats.status.addressNotReady"}, {"cheats_status_exec_error", "cheats.status.execError"},
            {"cheats_status_not_packed", "cheats.status.notPacked"}, {"cheats_status_bad_format", "cheats.status.badFormat"},
            {"cheats_status_version_mismatch", "cheats.status.versionMismatch"}, {"cheats_status_version_mismatch_file", "cheats.status.versionMismatch.file"},
            {"cheats_status_off", "cheats.status.off"}, {"cheats_status_game_not_loaded", "cheats.status.gameNotLoaded"},
            {"cheats_status_bad_instruction", "cheats.status.badInstruction"}, {"cheats_status_pending", "cheats.status.pending"},
            {"cheats_shared_warn_title", "cheats.shared.warn.title"}, {"cheats_shared_warn_message", "cheats.shared.warn.message"}, {"cheats_shared_warn_on", "cheats.shared.warn.on"}};
        for (String[] k : same) {
            eq(xml(res, "values-zh", k[0]), numbered(ios(l10n, "zh-Hans.lproj", k[1])), "⑦ zh " + k[0] + " = iOS " + k[1]);
            eq(xml(res, "values", k[0]), numbered(ios(l10n, "en.lproj", k[1])), "⑦ en " + k[0] + " = iOS " + k[1]);
        }
        for (String k : new String[] {"cheats_footer_empty", "cheats_status_modifies_code", "cheats_file_status"})
            demand(!xml(res, "values", k).isEmpty() && !xml(res, "values-zh", k).isEmpty(), "⑦ 安卓自己的 " + k);
        demand(!xml(res, "values-zh", "cheats_footer_empty").contains("右上角"), "⑦ 安卓没有右上角按钮");
        demand(!xml(res, "values-zh", "cheats_status_modifies_code").contains("iPhone"), "⑦ 安卓不教玩家出 iPhone 包");
        try (java.util.stream.Stream<Path> walk = Files.walk(dir)) {
            for (Path p : walk.sorted(java.util.Comparator.reverseOrder()).toArray(Path[]::new)) Files.delete(p);
        }
        System.out.println("PASS CheatsTest: " + checks + " checks");
    }
}
