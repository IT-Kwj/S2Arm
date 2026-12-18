// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
package org.s2arm.android;

import java.io.ByteArrayInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.DirectoryStream;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.util.ArrayList;
import java.util.Collections;
import java.util.HashMap;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.TreeSet;
import java.util.zip.ZipEntry;
import java.util.zip.ZipException;
import java.util.zip.ZipInputStream;

/**
 * 金手指面板（同 iOS ios/vpad_cheats.m）的纯逻辑，不依赖 Android；宿主单测 CheatsTest 直接测，cheats_reference_test.py 拿服务层
 * Cheats.cs 的 Parse / BuildMatches / HeaderMatches 原文当参照逐个对。
 * <ul>
 * <li>只管文件：目录里的 *.txt（Atmosphere 格式）、开关 enabled.txt（每行「文件名/条目名」，缺省全关）、服务层每轮写的 status.txt。
 *     执行、改代码拦截、等第一帧都在服务层 services/S2A.Services/Cheats.cs，开关约 1 秒内生效。</li>
 * <li>解析同 iOS ios/cheats_parse.m（切段与 Cheats.cs Parse 同口径：[名字] 普通条目，{名字} 主代码，其余非空行是指令，括号不闭合整份作废），
 *     另认社区约定的分组标记（只有一行 20000000 = 分组开始、20000001 = 分组结束）和写死地址。</li>
 * <li>版本对不对得上同服务层 Cheats.cs（BuildMatches + HeaderMatches，维护者 #2496 定：面板向服务层看齐）；
 *     来源口径同 Mac（#2489）：sources.json 里来源是公开库（from == library）且版本对不上的文件不列。</li>
 * </ul>
 */
final class Cheats {
    static final String ENABLED = "enabled.txt", STATUS = "status.txt", SOURCES = "sources.json";
    static final String UNNAMED = "未命名", MASTER = "主代码";   // 与 Cheats.cs 共用的条目名（开关键里照原样用），只在显示时换
    static final String ACTIVE = "生效中", PACKED = "生效中（编进游戏）", OFF = "关", MISMATCH = "版本不符";
    /** 关着、编进包、且把读内存换成了写内存（服务层写，pack/cpatch.py cheat_memw）：打开前单独提示会写游戏内存、可能写坏存档，不拦。 */
    static final String OFF_MEMW = "关（会写游戏内存）";

    private Cheats() {}

    /** 一段：普通条目、主代码或分组标记（folder 1 = 分组开始、2 = 分组结束、0 = 普通）。 */
    static final class Section {
        final String name;
        final boolean master, fixed;
        final int folder;
        Section(String name, boolean master, boolean fixed, int folder) { this.name = name; this.master = master; this.fixed = fixed; this.folder = folder; }
    }

    /** C# Char.IsWhiteSpace（Cheats.cs 用 string.Trim 切行）：比 Java 的 isWhitespace 多认不换行空格等。 */
    static boolean space(char c) {
        if (c >= 0x09 && c <= 0x0D || c == 0x85) return true;
        int t = Character.getType(c);
        return t == Character.SPACE_SEPARATOR || t == Character.LINE_SEPARATOR || t == Character.PARAGRAPH_SEPARATOR;
    }

    static String trim(String s) {
        int a = 0, b = s.length();
        while (a < b && space(s.charAt(a))) a++;
        while (b > a && space(s.charAt(b - 1))) b--;
        return s.substring(a, b);
    }

    private static boolean hex(char c) { return c >= '0' && c <= '9' || c >= 'a' && c <= 'f' || c >= 'A' && c <= 'F'; }

    /** 写死地址（同 iOS fixed_address / pack/jobs/cheats.py fixed_address）：按堆等区起点 + 固定偏移直接寻址，可能不生效。 */
    static boolean fixedAddress(String l) {
        if (l.length() < 8) return false;
        for (int i = 0; i < 8; i++) if (!hex(l.charAt(i))) return false;
        if (l.length() > 8 && !Character.isWhitespace(l.charAt(8))) return false;
        char t = l.charAt(0), m = l.charAt(2), s = l.charAt(4);
        if (t == '0' || t == '1') return m != '0';
        if (t == '5') return s == '0' && m != '0';
        return false;
    }

    /** 解析一份金手指文本；括号不闭合 → null（整份作废）。没有指令行的段不算。 */
    static List<Section> parse(String text) {
        List<Section> out = new ArrayList<>();
        String cur = null, only = null;
        boolean master = false, fixed = false;
        int lines = 0;
        for (String raw : text.split("\n", -1)) {
            String l = trim(raw);
            if (l.isEmpty()) continue;
            char c = l.charAt(0);
            if (c == '[' || c == '{') {
                char close = c == '[' ? ']' : '}';
                if (l.length() < 2 || l.charAt(l.length() - 1) != close) return null;
                flush(out, cur, master, fixed, lines, only);
                lines = 0; fixed = false; only = null; master = c == '{';
                cur = trim(l.substring(1, l.length() - 1));
                if (cur.isEmpty()) cur = master ? MASTER : UNNAMED;
            } else {
                lines++;
                fixed = fixed || fixedAddress(l);
                only = l.toUpperCase(Locale.ROOT);
            }
        }
        flush(out, cur, master, fixed, lines, only);
        return out;
    }

    private static void flush(List<Section> out, String cur, boolean master, boolean fixed, int lines, String only) {
        if (lines <= 0) return;
        int folder = lines == 1 && !master ? ("20000000".equals(only) ? 1 : "20000001".equals(only) ? 2 : 0) : 0;
        out.add(new Section(cur != null ? cur : UNNAMED, master, fixed, folder));
    }

    // ---- 版本（同服务层 services/S2A.Services/Cheats.cs：Load 里的 BuildMatches(stem, buildId) && (没有条目 || HeaderMatches(text, buildId))）----
    //   面板只是提前告诉玩家，真执行时由服务层判，两边要判得一样（维护者 #2496 定）

    /** 主名：去掉最后一个扩展名（Path.GetFileNameWithoutExtension；列的都是 *.txt）。 */
    static String stem(String fileName) {
        int dot = fileName.lastIndexOf('.');
        return dot < 0 ? fileName : fileName.substring(0, dot);
    }

    /** .NET OrdinalIgnoreCase 在这里比的都是 ASCII（「BID=」、十六进制）：只折 a–z。.NET 不把 ı（U+0131）折成 I，Java 的 toUpperCase 会，不能用。 */
    private static boolean sameIgnoringCase(char a, char b) {
        return asciiUpper(a) == asciiUpper(b);
    }

    private static char asciiUpper(char c) { return c >= 'a' && c <= 'z' ? (char) (c - 'a' + 'A') : c; }

    /** buildId.StartsWith(prefix, OrdinalIgnoreCase)。 */
    private static boolean startsWithIgnoringCase(String buildId, String prefix) {
        if (buildId.length() < prefix.length()) return false;
        for (int i = 0; i < prefix.length(); i++) if (!sameIgnoringCase(buildId.charAt(i), prefix.charAt(i))) return false;
        return true;
    }

    /** head.IndexOf("BID=", OrdinalIgnoreCase)。 */
    private static int bidAt(String head) {
        for (int i = 0; i + 4 <= head.length(); i++)
            if (sameIgnoringCase(head.charAt(i), 'B') && sameIgnoringCase(head.charAt(i + 1), 'I') && sameIgnoringCase(head.charAt(i + 2), 'D') && head.charAt(i + 3) == '=')
                return i;
        return -1;
    }

    /** Cheats.cs BuildMatches：主名正好 16 位十六进制时，本局构建号要以它开头（不分大小写）；本局构建号不知道（空）= 不符。否则不看文件名。 */
    static boolean buildMatches(String stem, String buildId) {
        if (stem.length() != 16) return true;
        for (int i = 0; i < 16; i++) if (!hex(stem.charAt(i))) return true;
        return buildId != null && !buildId.isEmpty() && startsWithIgnoringCase(buildId, stem);
    }

    /** Cheats.cs HeaderMatches：首行里第一个 BID=（不分大小写），紧跟的十六进制串（等号后不许空白）不到 16 位算对得上；
     *  够 16 位时本局构建号要以前 16 位开头（不分大小写），本局构建号不知道 = 不符。没有 BID= 不看首行。 */
    static boolean headerMatches(String text, String buildId) {
        int nl = text.indexOf('\n');
        String head = nl < 0 ? text : text.substring(0, nl);
        int i = bidAt(head);
        if (i < 0) return true;
        int j = i + 4;
        while (j < head.length() && hex(head.charAt(j))) j++;
        String bid = head.substring(i + 4, j);
        return bid.length() < 16 || (buildId != null && !buildId.isEmpty() && startsWithIgnoringCase(buildId, bid.substring(0, 16)));
    }

    /** 这份文件和本局对不对得上（同 Cheats.cs Load）：文件名、首行两条都要对上；文件里没有条目时不看首行。 */
    static boolean versionMatches(String fileName, String text, List<Section> parsed, String buildId) {
        return buildMatches(stem(fileName), buildId) && (parsed.isEmpty() || headerMatches(text, buildId));
    }

    /** 页脚给的本局构建号前 16 位（大写）；不到 16 位 = ""（不显示）。 */
    static String gameBuild(String buildId) {
        return buildId != null && buildId.length() >= 16 ? buildId.substring(0, 16).toUpperCase(Locale.ROOT) : "";
    }

    /** sources.json → 文件名 → from；没有这份文件、读坏了、不是对象 = 空（都按玩家导入算）。 */
    static Map<String, String> sources(String json) {
        Map<String, String> out = new HashMap<>();
        if (json == null) return out;
        Object root;
        try {
            root = Json.parse(json);
        } catch (RuntimeException bad) {
            return out;
        }
        if (!(root instanceof Map)) return out;
        for (Map.Entry<?, ?> e : ((Map<?, ?>) root).entrySet()) {
            Object v = e.getValue();
            if (e.getKey() instanceof String && v instanceof Map && ((Map<?, ?>) v).get("from") instanceof String)
                out.put((String) e.getKey(), (String) ((Map<?, ?>) v).get("from"));
        }
        return out;
    }

    // ---- 面板上的一份文件 ----

    /** 面板逐行画的：分组标题（不带开关，按层级缩进）或开关行。 */
    static final class Row {
        final String name;
        final boolean header;
        final int depth;
        Row(String name, boolean header, int depth) { this.name = name; this.header = header; this.depth = depth; }
    }

    static final class File {
        final String name;
        final boolean bad;             // 括号不闭合：整份作废
        final boolean versionOk;       // 和本局构建号对得上（或不知道）
        final List<Row> rows = new ArrayList<>();
        final List<String> names = new ArrayList<>();   // 开关条目（开关键 / 状态查找用）
        final Set<String> fixed = new LinkedHashSet<>();
        File(String name, boolean bad, boolean versionOk) { this.name = name; this.bad = bad; this.versionOk = versionOk; }
        String key(String entry) { return name + "/" + entry; }
    }

    /** 列哪些文件：同服务层 Cheats.cs Load（Directory.EnumerateFiles "*.txt"，安卓上区分大小写），不含两份记录文件和 macOS 的 ._ 附属文件。 */
    static boolean listed(String fileName) {
        return fileName.endsWith(".txt") && !fileName.equals(ENABLED) && !fileName.equals(STATUS) && !fileName.startsWith("._");
    }

    /** 文件内容按服务层读法解码（File.ReadAllText：UTF-8，开头的 BOM 去掉）。记事本存的 UTF-8 常带 BOM，不去掉第一段会被当成指令行。 */
    static String text(byte[] bytes) {
        String t = new String(bytes, StandardCharsets.UTF_8);
        return t.startsWith("\uFEFF") ? t.substring(1) : t;
    }

    /** 一份文件 → 面板上的样子；公开库来源且版本不符 → null（不列，同 Mac #2489）。buildId = 本局主程序构建号（完整，s2a_main_build_id）。 */
    static File view(String fileName, String text, String from, String buildId) {
        List<Section> parsed = parse(text);
        boolean ok = parsed == null || versionMatches(fileName, text, parsed, buildId);   // 作废的服务层只报「格式不对」，不比版本
        if (!ok && "library".equals(from)) return null;
        File f = new File(fileName, parsed == null, ok);
        if (parsed == null) return f;
        int depth = 0;
        for (Section s : parsed) {
            if (s.master) continue;   // 主代码不单独列：同文件任一条开着就随之执行
            if (s.folder == 2) { depth = Math.max(0, depth - 1); continue; }
            if (s.folder == 1) { f.rows.add(new Row(s.name, true, depth)); depth++; continue; }
            f.names.add(s.name);
            f.rows.add(new Row(s.name, false, depth));
            if (s.fixed) f.fixed.add(s.name);
        }
        return f;
    }

    /** 读整个目录：目录不在 = 没有文件。buildId = 本局主程序构建号（s2a_main_build_id，还没装载 = ""）。 */
    static List<File> load(Path dir, String buildId) throws IOException {
        List<File> out = new ArrayList<>();
        if (!Files.isDirectory(dir, LinkOption.NOFOLLOW_LINKS)) return out;
        Path src = dir.resolve(SOURCES);
        Map<String, String> from = sources(Files.isRegularFile(src, LinkOption.NOFOLLOW_LINKS)
            ? new String(Files.readAllBytes(src), StandardCharsets.UTF_8) : null);
        List<String> names = new ArrayList<>();
        try (DirectoryStream<Path> s = Files.newDirectoryStream(dir)) {
            for (Path p : s) {
                String n = p.getFileName().toString();
                if (listed(n) && Files.isRegularFile(p, LinkOption.NOFOLLOW_LINKS)) names.add(n);
            }
        }
        Collections.sort(names);
        for (String n : names) {
            File f = view(n, text(Files.readAllBytes(dir.resolve(n))), from.getOrDefault(n, "player"), buildId);
            if (f != null) out.add(f);
        }
        return out;
    }

    // ---- enabled.txt / status.txt ----

    /** enabled.txt 的键（同 Cheats.cs File.ReadAllLines：\r\n 也认，空行不算）。 */
    static Set<String> enabled(String text) {
        Set<String> out = new TreeSet<>();
        if (text == null) return out;
        for (String l : text.split("\r\n|\r|\n", -1)) if (!l.isEmpty()) out.add(l);
        return out;
    }

    /** 写回的样子：排好序、一行一个、末尾换行（同 iOS writeEnabled）。 */
    static String enabledText(Set<String> keys) {
        StringBuilder b = new StringBuilder();
        for (String k : new TreeSet<>(keys)) b.append(k).append('\n');
        return b.toString();
    }

    /** status.txt：「键<TAB>状态」，没有 TAB 的行不算。 */
    static Map<String, String> status(String text) {
        Map<String, String> out = new HashMap<>();
        if (text == null) return out;
        for (String l : text.split("\n", -1)) {
            int tab = l.indexOf('\t');
            if (tab > 0) out.put(l.substring(0, tab), l.substring(tab + 1).replace("\r", ""));
        }
        return out;
    }

    static String read(Path p) throws IOException {
        return Files.isRegularFile(p, LinkOption.NOFOLLOW_LINKS) ? new String(Files.readAllBytes(p), StandardCharsets.UTF_8) : null;
    }

    /** 原子写（临时文件改名）：服务层按改动时间重载，不会读到半份。 */
    static void write(Path p, byte[] bytes) throws IOException {
        Files.createDirectories(p.getParent());
        Path tmp = p.resolveSibling("." + p.getFileName() + ".tmp");
        Files.write(tmp, bytes);
        Files.move(tmp, p, StandardCopyOption.REPLACE_EXISTING, StandardCopyOption.ATOMIC_MOVE);
    }

    /** 导入时用的文件名（同 iOS）：不是 .txt 的补上（.TXT 这类改成小写，服务层在安卓上只认 .txt），撞两份记录文件的加 cheat- 前缀；路径分隔符换掉。 */
    static String importName(String displayName) {
        String n = displayName == null ? "" : displayName.replace('/', '_').replace('\\', '_').replace('\0', '_');
        if (n.isEmpty() || n.equals(".") || n.equals("..")) n = "cheat";
        if (!n.endsWith(".txt")) n = n.toLowerCase(Locale.ROOT).endsWith(".txt") ? n.substring(0, n.length() - 4) + ".txt" : n + ".txt";
        if (n.equals(ENABLED) || n.equals(STATUS)) n = "cheat-" + n;
        return n;
    }

    static final int MAX_IMPORT = 4 << 20;   // 一份 txt 至多读 4 MB（同 runtime/src/cpatch.c 随包原文的缓冲）
    static final int MAX_ZIP_IMPORT = 16 << 20;   // 导入的 zip 原文件上限：金手指文本很小，防止选到巨型压缩包整份读进内存
    static final int MAX_ZIP_ENTRIES = 64;         // 一份 zip 最多取多少份 .txt
    static final int MAX_ZIP_UNPACKED = 16 << 20; // 一份 zip 里的 .txt 解出来合计上限

    /** 导入一份：原样拷进目录（同 iOS：认不认得以列表里的状态为准，不堵门）。移动端金手指库里常有打包成 zip 的 txt
     *  （#3034）：zip 里每份 .txt 按原名放进目录（都在一份压缩包里，用户不必先解压），其余条目跳过。回 null = 成功，否则是失败原因。 */
    static String importFile(Path dir, String displayName, InputStream input) {
        return importFile(dir, displayName, input, null);
    }

    /** 同上，imported 非 null 时记下实际写进目录的文件名（zip 可能是多份；日志 / 单测用）。 */
    static String importFile(Path dir, String displayName, InputStream input, List<String> imported) {
        if (input == null) return "no data";
        try (InputStream in = new java.io.BufferedInputStream(input)) {
            in.mark(4);
            byte[] magic = Streams.readNBytes(in, 4);
            in.reset();
            boolean zipName = displayName != null && displayName.toLowerCase(Locale.ROOT).endsWith(".zip");
            if (isZipMagic(magic) || zipName) {
                if (!isZipMagic(magic)) return "not a zip";
                return importZip(dir, in, imported);
            }
            byte[] bytes = Streams.readNBytes(in, MAX_IMPORT + 1);
            if (bytes.length > MAX_IMPORT) return "> 4 MB";
            String name = importName(displayName);
            write(dir.resolve(name), bytes);
            if (imported != null) imported.add(name);
            return null;
        } catch (IOException e) {
            return e.getMessage() != null ? e.getMessage() : e.getClass().getSimpleName();
        }
    }

    private static boolean isZipMagic(byte[] b) {
        return b.length >= 4 && b[0] == 'P' && b[1] == 'K' && (b[2] == 3 || b[2] == 5 || b[2] == 7) && (b[3] == 4 || b[3] == 6 || b[3] == 8);
    }

    /** 从 zip 里取 .txt（跳过目录、__MACOSX 与 ._ 附属文件，其余类型忽略）；全部读完再落盘，坏包 / 超限不留半份。 */
    private static String importZip(Path dir, InputStream in, List<String> imported) throws IOException {
        byte[] raw = Streams.readNBytes(in, MAX_ZIP_IMPORT + 1);
        if (raw.length > MAX_ZIP_IMPORT) return "zip > 16 MB";
        List<String> names = new ArrayList<>();
        List<byte[]> contents = new ArrayList<>();
        // 条目名自己解，不交给 ZipInputStream 的字符集：中文 Windows 打的包条目名是 GBK、不带 UTF-8 标志位，按 UTF-8 解坏名时
        //   各平台行为不一——旧 JDK 抛 IllegalArgumentException、新 JDK 抛 ZipException（被当成「not a zip」）、安卓（12-18 vivo 实测）
        //   不抛而替成 U+FFFD，文件名落成一串 �（同字节数的两个名字还会互相覆盖）。按 ISO-8859-1 读拿回原字节（永不解坏），再由 entryName 判
        String why = readZipTxt(raw, names, contents);
        if (why != null) return why;
        if (names.isEmpty()) return "no .txt in zip";
        for (int i = 0; i < names.size(); i++) {
            String name = names.get(i);
            write(dir.resolve(name), contents.get(i));
            if (imported != null) imported.add(name);
        }
        return null;
    }

    /** 读一遍 zip，把 .txt 收进 names / contents；回 null = 读完，否则是失败原因。 */
    private static String readZipTxt(byte[] raw, List<String> names, List<byte[]> contents) throws IOException {
        long total = 0;
        try (ZipInputStream zip = new ZipInputStream(new ByteArrayInputStream(raw), StandardCharsets.ISO_8859_1)) {
            for (ZipEntry entry; (entry = zip.getNextEntry()) != null; ) {
                if (entry.isDirectory()) continue;
                String path = entryName(entry.getName()).replace('\\', '/');
                if (path.startsWith("__MACOSX/") || path.contains("/__MACOSX/")) continue;
                String base = path.substring(path.lastIndexOf('/') + 1);
                if (base.startsWith("._") || !base.toLowerCase(Locale.ROOT).endsWith(".txt")) continue;
                if (names.size() >= MAX_ZIP_ENTRIES) return "too many .txt in zip";
                byte[] data = Streams.readNBytes(zip, MAX_IMPORT + 1);
                if (data.length > MAX_IMPORT) return "> 4 MB";
                total += data.length;
                if (total > MAX_ZIP_UNPACKED) return "zip contents > 16 MB";
                names.add(importName(base));
                contents.add(data);
            }
        } catch (ZipException bad) {
            return "not a zip";
        }
        return null;
    }

    /** 按 ISO-8859-1 读出的条目名 → 真名。有 U+00FF 以上的字 = 条目带 UTF-8 标志位、ZipInputStream 已按 UTF-8 解好，原样用；
     *  否则拿回原字节，严格按 UTF-8、再严格按 GBK 解；都不是就按字节原样留名（不丢文件、名字互不相同）。
     *  带标志位但只含 Latin-1 字（如 é）的名字也会走再解一遍：金手指文件名是构建号或中文，碰不到。 */
    static String entryName(String latin1) {
        for (int i = 0; i < latin1.length(); i++) if (latin1.charAt(i) > 0xFF) return latin1;
        byte[] bytes = latin1.getBytes(StandardCharsets.ISO_8859_1);
        for (java.nio.charset.Charset cs : new java.nio.charset.Charset[] {StandardCharsets.UTF_8, java.nio.charset.Charset.forName("GBK")}) {
            try {
                return cs.newDecoder().onMalformedInput(java.nio.charset.CodingErrorAction.REPORT)
                    .onUnmappableCharacter(java.nio.charset.CodingErrorAction.REPORT).decode(java.nio.ByteBuffer.wrap(bytes)).toString();
            } catch (java.nio.charset.CharacterCodingException notThis) {
                // 换下一个字符集
            }
        }
        return latin1;
    }

    /** 删一份文件时一起停用的键：「文件名/」开头的。 */
    static Set<String> without(Set<String> keys, String fileName) {
        Set<String> out = new TreeSet<>();
        for (String k : keys) if (!k.startsWith(fileName + "/")) out.add(k);
        return out;
    }

    /** 玩家分享、未验证的（文件名 <构建号>.player.txt，同 iOS）：打开前提示一句，不拦。 */
    static boolean shared(String fileName) { return fileName.endsWith(".player.txt"); }

    /** 状态是不是「已生效」（绿色）。 */
    static boolean live(String status) { return ACTIVE.equals(status) || PACKED.equals(status); }

    /** 文件标题后面跟哪种状态：作废、版本不符（本面板按全等判的，或服务层报的），否则服务层给整份文件的状态（键「文件名/*」）。 */
    static String fileStatus(File f, Map<String, String> status) {
        if (f.bad) return "格式不对";
        if (!f.versionOk) return MISMATCH;
        for (String n : f.names) if (MISMATCH.equals(status.get(f.key(n)))) return MISMATCH;
        return status.get(f.name + "/*");
    }
}
