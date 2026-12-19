package org.s2arm.android;

import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;

/**
 * 两件套导入（通用 App，与 iOS 同一份格式）：玩家把 &lt;名字&gt;.s2arm + &lt;名字&gt;.img 放进
 * getExternalMediaDirs()[0]/放这里导入/（文件管理器、电脑 USB 都看得到，App 读写免权限），App 启动 / 回前台时扫，在前台时轮询（GameLibrary.pollImports）：
 * 拷完（{@link #settled}）且和上次扫时不一样就扫，玩家拷完不用回前台 / 点刷新。还在拷的文件只看头判（{@link #copying}），不进解压。
 * 一对配上：.s2arm 由原生 s2a_s2arm_stage（runtime/src/pack_apply.c，与 iOS 共用解压 / IMG 目录表）流式解进私有暂存目录并与 .img 配对；
 * .img 同卷改名到 &lt;media&gt;/games/&lt;程序号&gt;/game.img（不拷字节）；暂存目录按 A0 安装事务（GameInstall）装进 files/games/&lt;程序号&gt;/revisions/
 * （暂存目录与 games/ 同卷：逐个核过大小与 SHA-256 就改名进对象库，不复制，GameInstall.staged——解压出来的字节全程只落盘一遍），
 * 版本目录里的 game.img 是指向媒体目录那份的链接（GameInstall.linkImage）。成功后 .s2arm 删掉，导入文件夹清空；失败两件都原样留着。
 * 结果码见 {@link Code}。没有安卓类型，宿主 JDK 单测直接跑。
 */
final class TwoFileImport {
    static final String DROP = "放这里导入";
    static final String HOST_ABI = "android-arm64";
    static final String STAGE = "import-s2arm";   // 私有 files/ 下的暂存目录（与 games/ 同卷）

    /** 导入结果码（界面按码给提示；原生 s2a_s2arm_stage 给的码同这一套）。 */
    static final class Code {
        static final String OK = "ok", MISSING_IMG = "missing_img", MISSING_S2ARM = "missing_s2arm", PAIR_MISMATCH = "pair_mismatch",
            FORMAT_UNSUPPORTED = "format_unsupported", ABI_MISMATCH = "abi_mismatch", APP_TOO_OLD = "app_too_old",
            PACK_TOO_OLD = "pack_too_old",   // 包的改写约定比 App 旧：回电脑端用新版重出（更新 App 没用）
            VERSION_MISMATCH = "version_mismatch",   // 同一款、.img 里的游戏资源不是 .s2arm 要的那一版（资源包号不同）；pair_mismatch = 不是同一款
            NO_SPACE = "no_space", BAD_FILE = "bad_file",
            GAME_RUNNING = "game_running";   // 这款正在 :game 进程里跑（存储锁忙）：退出游戏回到库页自动再导（不进失败记录）
        private Code() { }
    }

    /**
     * 进失败记录的码：只记看这次的文件（及一起试的 .img 身份）就能下结论的——文件不变，再试结论也一样，不再整份解压 / 重报。
     * no_space（腾出空间后再试）、game_running（退出游戏后再试）、运行库没载上（{@link Retry}）都不记：条件变了就要能再试。
     * missing_img / missing_s2arm 也记：记录键带着导入文件夹里 .img 的身份，另一半放进来键就变了。
     */
    static final Set<String> REMEMBERED = Set.of(Code.PAIR_MISMATCH, Code.VERSION_MISMATCH, Code.ABI_MISMATCH, Code.FORMAT_UNSUPPORTED, Code.BAD_FILE,
        Code.MISSING_IMG, Code.MISSING_S2ARM, Code.APP_TOO_OLD, Code.PACK_TOO_OLD);

    /** Stager 抛它 = 这次没做成、原因不在文件（如原生库没载上）：照报 bad_file，但不进失败记录，下次扫照常再试。 */
    static final class Retry extends IOException {
        Retry(String message, Throwable cause) { super(message, cause); }
    }

    static final class Result {
        final String code, titleId, file, detail;
        final long needBytes;   // no_space：还差多少字节（界面说「要腾出多少」）；0 = 不知道 / 不是空间不够
        Result(String code, String titleId, String file, String detail) { this(code, titleId, file, detail, 0); }
        Result(String code, String titleId, String file, String detail, long needBytes) {
            this.code = code; this.titleId = titleId == null ? "" : titleId; this.file = file; this.detail = detail == null ? "" : detail;
            this.needBytes = Math.max(0, needBytes);
        }
        @Override public String toString() { return "Two-file import " + code + " " + titleId + " " + file + (detail.isEmpty() ? "" : ": " + detail); }
    }

    /** 原生解开一步（NativeBridge.stageS2arm）：返回 {码, 游戏号, 原因[, 还差字节]}。img 为 null = 还没找到 .img。 */
    interface Stager { String[] stage(File s2arm, File img, File stageDir) throws IOException; }

    interface Listener {
        void result(Result result, GameInstall.Result installed);
        /** 配上一对、开始解开之前（界面「正在导入 X」）：两个文件名与合计字节数。名字不同、按游戏号配上的一对也报。 */
        default void onImportStart(String s2armName, String imgName, long bytes) { }
    }

    // 失败过的文件（路径 → 大小:修改时间）：没变就不再整份解压 / 再报一次（同 iOS pack_apply.c scan_failed_*）；换了文件或还在拷而变大照常再试。
    //   只记 REMEMBERED 里的码；界面「刷新」先 clearFailures() 再扫（玩家点刷新就是要再试一次）
    private static final Map<String, String> failed = java.util.Collections.synchronizedMap(new HashMap<>());

    /** 清空失败记录：界面「刷新」调，之后的扫描每一对都重新试。 */
    static void clearFailures() { failed.clear(); }

    /** .img 最后一次写入后至少安静这么久才算拷完（拷的过程中修改时间一直跟着走；adb push 拷完把修改时间设回源文件的，不用等）。 */
    static final long QUIET_MS = 3000;
    /** 现在的时刻（毫秒）：宿主单测换成固定的钟，不用真等 */
    static java.util.function.LongSupplier clock = System::currentTimeMillis;
    private static final Map<String, String> framesDone = java.util.Collections.synchronizedMap(new HashMap<>());   // 路径 → 判定帧完整时的大小:修改时间

    private TwoFileImport() { }

    static File dropDir(File media) { return new File(media, DROP); }

    /** 扫一遍导入文件夹。media = getExternalMediaDirs()[0]，privateFiles = getFilesDir()。导入文件夹不在就建（玩家要看得到）。 */
    static void scan(File media, File privateFiles, Stager stager, GameInstall.Progress progress, Listener listener) {
        File drop = dropDir(media);
        if (!drop.isDirectory() && !drop.mkdirs()) return;
        File[] all = drop.listFiles(f -> f.isFile() && !f.getName().startsWith("."));
        if (all == null || all.length == 0) return;
        Arrays.sort(all);
        List<File> packs = new ArrayList<>(), images = new ArrayList<>();
        for (File f : all) {
            if (f.getName().toLowerCase(Locale.ROOT).endsWith(".s2arm")) packs.add(f);
            else if (imageTitle(f) != null) images.add(f);   // 认文件头不认扩展名（同 iOS：改了名也认）
        }
        Set<File> claimed = new HashSet<>();
        // 没有同名 .img 的 .s2arm 按头里的游戏号找：导入文件夹里任何一份 .img 变了（新放进来 / 换了）都要再试，所以它的失败记录带上全部 .img
        StringBuilder allImages = new StringBuilder();
        for (File img : images) allImages.append(img.getPath()).append(':').append(stamp(img)).append(';');
        String anyImage = allImages.toString();
        for (File pack : packs) {
            File img = sibling(pack, images);
            // 还在拷（12-04 导入效率）：只看文件头 / 块头 / 修改时间就判，不进原生解压（原先每次回前台把 .s2arm 整份解一遍，再因 .img 没拷完报错）；
            //   不报、不记失败，拷完下一次扫照常导入
            if (copying(pack) || (img != null && copying(img))) { if (img != null) claimed.add(img); continue; }
            String with = img == null ? anyImage : img.getPath() + ":" + stamp(img);
            if (unchangedFailure(pack, with)) { if (img != null) claimed.add(img); continue; }
            File stage = new File(new File(privateFiles, STAGE), "stage");
            GameInstall.deleteTree(stage);
            try {
                if (img != null) listener.onImportStart(pack.getName(), img.getName(), pack.length() + img.length());
                String[] r = stager.stage(pack, img, stage);
                if (Code.MISSING_IMG.equals(r[0]) && img == null) {   // 名字对不上：按头里的游戏号找一份没人认领的
                    for (File other : images)
                        if (!claimed.contains(other) && r[1].equals(imageTitle(other))) { img = other; break; }
                    if (img != null && copying(img)) { claimed.add(img); continue; }   // 按号配上的那份还在拷：同上，拷完再导
                    if (img != null) {
                        listener.onImportStart(pack.getName(), img.getName(), pack.length() + img.length());
                        GameInstall.deleteTree(stage); r = stager.stage(pack, img, stage);
                    }
                }
                if (img != null) claimed.add(img);
                if (!Code.OK.equals(r[0])) { fail(listener, pack, with, r[0], r[1], r[2], r.length > 3 ? parseBytes(r[3]) : 0, true); continue; }
                install(media, privateFiles, pack, img, with, stage, r[1], progress, listener);
            } catch (IOException | RuntimeException error) {
                if (img != null) claimed.add(img);
                fail(listener, pack, with, busy(error) ? Code.GAME_RUNNING : Code.BAD_FILE, "", String.valueOf(error.getMessage()), 0, !(error instanceof Retry));
            } finally {
                GameInstall.deleteTree(stage);
                new File(stage.getPath() + ".tar").delete();
            }
        }
        for (File img : images)   // 只有 .img：留着等 .s2arm（放进来或用 S2Arm 打开）；还在拷的不报
            if (!claimed.contains(img) && !copying(img) && !unchangedFailure(img, ""))
                fail(listener, img, "", Code.MISSING_S2ARM, imageTitle(img), "把同名的 .s2arm 也放进「" + DROP + "」，或用 S2Arm 打开它");
    }

    private static void install(File media, File privateFiles, File pack, File img, String with, File stage, String titleId,
            GameInstall.Progress progress, Listener listener) {
        File gameDir = new File(new File(media, "games"), titleId), target = new File(gameDir, BootContract.IMAGE),
            previous = new File(gameDir, BootContract.IMAGE + ".prev");
        // 旧的 game.img 先改名留作退路：新的一对装不上时换回去，上一版照常能玩
        boolean hadOld = target.exists();
        if ((!gameDir.isDirectory() && !gameDir.mkdirs()) || (hadOld && !previous.delete() && previous.exists())
                || (hadOld && !target.renameTo(previous)) || !img.renameTo(target)) {
            if (hadOld && !target.exists()) previous.renameTo(target);
            fail(listener, pack, with, Code.BAD_FILE, titleId, "不能把 " + img.getName() + " 挪到 " + target + "（与导入文件夹不在同一卷？）");
            return;
        }
        try {
            GameInstall.Result installed = GameInstall.install(new File(privateFiles, "games"),
                GameInstall.withImage(GameInstall.staged(stage), target), progress);   // 暂存目录与 games/ 同卷：核过就改名，不复制
            if (installed.retiredTitleId != null) GameInstall.removeMediaFiles(new File(media, "games"), installed.retiredTitleId);
            if (!pack.delete()) System.err.println("S2Arm: imported " + pack + " but could not delete it");
            previous.delete();
            failed.remove(pack.getPath());
            listener.result(new Result(Code.OK, titleId, pack.getName(), ""), installed);
        } catch (GamePack.BadPack | BootContract.BadGame | IOException | RuntimeException error) {
            if (!target.renameTo(img)) System.err.println("S2Arm: could not move " + target + " back to " + img);
            if (hadOld) previous.renameTo(target);
            String message = String.valueOf(error.getMessage());
            boolean full = noSpace(error);
            // 装进游戏库这步写满：要的是暂存目录这么多，减去现在的可用空间；估算说够（别的进程同时在写）给 64 MiB
            long need = full ? treeBytes(stage) - new File(privateFiles, "games").getUsableSpace() : 0;
            String code = full ? Code.NO_SPACE : busy(error) ? Code.GAME_RUNNING : Code.BAD_FILE;
            fail(listener, pack, with, code, titleId, message, full ? Math.max(need, 64L << 20) : 0, !(error instanceof Retry));
        }
    }

    /** 这款的存储锁被占着（正在 :game 进程里跑，或本进程正在装 / 清这一款）：GameStorage.Busy，含包在 cause 里的 */
    private static boolean busy(Throwable error) {
        for (Throwable e = error; e != null; e = e.getCause())
            if (e instanceof GameStorage.Busy) return true;
        return false;
    }

    private static boolean noSpace(Throwable error) {
        for (Throwable e = error; e != null; e = e.getCause())
            if (e.getMessage() != null && (e.getMessage().contains("ENOSPC") || e.getMessage().contains("No space left"))) return true;
        return false;
    }

    // with：这次和它一起试的 .img 的身份（同名那份；没有同名的 = 导入文件夹里全部 .img）
    private static void fail(Listener listener, File file, String with, String code, String titleId, String detail) {
        fail(listener, file, with, code, titleId, detail, 0, true);
    }

    // remember = false：原因不在文件（Retry），即使码在 REMEMBERED 里也不记
    private static void fail(Listener listener, File file, String with, String code, String titleId, String detail, long needBytes, boolean remember) {
        if (remember && REMEMBERED.contains(code)) failed.put(file.getPath(), stamp(file) + "|" + with);
        else failed.remove(file.getPath());
        listener.result(new Result(code, titleId, file.getName(), detail, Code.NO_SPACE.equals(code) ? needBytes : 0), null);
    }

    private static long parseBytes(String s) {
        try { return Long.parseLong(s.trim()); } catch (NumberFormatException bad) { return 0; }
    }

    private static long treeBytes(File dir) {
        long[] sum = {0};
        try (java.util.stream.Stream<java.nio.file.Path> walk = Files.walk(dir.toPath())) {
            walk.filter(Files::isRegularFile).forEach(p -> sum[0] += p.toFile().length());
        } catch (IOException | RuntimeException unreadable) {
            return 0;
        }
        return sum[0];
    }

    private static boolean unchangedFailure(File file, String with) {
        String was = failed.get(file.getPath());
        return was != null && was.equals(stamp(file) + "|" + with);
    }

    private static String stamp(File f) { return f.length() + ":" + f.lastModified(); }

    /**
     * 这个文件还在拷（不算拷完）：.s2arm 看 zstd 帧走没走到尾（{@link #frameComplete}）；.img 看头里的总长、目录表、修改时间（{@link #imageComplete}）。
     * 只读头和块头（.s2arm 几千个 3 字节块头，.img 头一页加目录表前 8 字节），不解压、不读整份。
     */
    static boolean copying(File f) {
        String name = f.getName().toLowerCase(Locale.ROOT);
        if (name.endsWith(".s2arm")) {
            // 走过一遍块头判定拷完的，大小 / 修改时间没变就不再走（前台轮询每 2 秒看一次，失败留着的 .s2arm 不反复读几千个块头）
            String stamp = stamp(f);
            if (stamp.equals(framesDone.get(f.getPath()))) return false;
            if (!frameComplete(f)) return true;
            framesDone.put(f.getPath(), stamp);
            return false;
        }
        return !imageComplete(f, clock.getAsLong());
    }

    /**
     * .s2arm 的 zstd 帧（RFC 8878）拷完了：跳着读块头走到 Last_Block，文件长度够到帧尾（含 4 字节内容校验）。
     * 不是 zstd（魔数不对）、块类型是保留值 → 当拷完（交给原生解开报 bad_file，不永远卡在「还在拷」）。
     * 先占满长度再填内容的拷法（预分配，尾部是 0）：连着一串空的原始块 → 还在拷。
     */
    static boolean frameComplete(File f) {
        try (java.io.RandomAccessFile r = new java.io.RandomAccessFile(f, "r")) {
            long len = r.length();
            if (len < 6) return false;
            byte[] h = new byte[6];
            r.readFully(h);
            if ((h[0] & 0xff) != 0x28 || (h[1] & 0xff) != 0xb5 || (h[2] & 0xff) != 0x2f || (h[3] & 0xff) != 0xfd) return true;
            int fhd = h[4] & 0xff, fcs = fhd >>> 6, single = (fhd >>> 5) & 1, checksum = (fhd >>> 2) & 1, dict = fhd & 3;
            if ((fhd & 0x08) != 0) return true;   // 保留位：认不出，交给原生
            long pos = 5 + (single == 0 ? 1 : 0) + new int[] {0, 1, 2, 4}[dict]
                + (fcs == 0 ? single : fcs == 1 ? 2 : fcs == 2 ? 4 : 8);
            byte[] b = new byte[3];
            for (int empty = 0; ; ) {
                if (pos + 3 > len) return false;
                r.seek(pos);
                r.readFully(b);
                int bh = (b[0] & 0xff) | (b[1] & 0xff) << 8 | (b[2] & 0xff) << 16, type = (bh >>> 1) & 3, size = bh >>> 3;
                if (type == 3) return true;
                pos += 3 + (type == 1 ? 1 : size);
                if ((bh & 1) != 0) return len >= pos + (checksum != 0 ? 4 : 0);
                empty = type == 0 && size == 0 ? empty + 1 : 0;
                if (empty > 64 || pos > len) return false;
            }
        } catch (IOException unreadable) {
            return false;
        }
    }

    /**
     * .img（IMG v1，pack/img.py）拷完了：头里的总长（128 处）= 文件长；头里写了目录表（112 偏移、120 长度）就看目录表头 8 字节不全是 0
     * （目录表在文件末尾、最后写到；先占满长度再填内容的拷法这里还是 0）；最后一次写入离现在至少 {@link #QUIET_MS}（乱序写的拷法兜底）。
     * 头还不全（&lt; 136 字节）= 还在拷。
     */
    static boolean imageComplete(File f, long now) {
        try (java.io.RandomAccessFile r = new java.io.RandomAccessFile(f, "r")) {
            long len = r.length();
            if (len < 136) return false;
            byte[] h = new byte[136];
            r.readFully(h);
            java.nio.ByteBuffer le = java.nio.ByteBuffer.wrap(h).order(java.nio.ByteOrder.LITTLE_ENDIAN);
            long tocOff = le.getLong(112), tocLen = le.getLong(120), total = le.getLong(128);
            if (total != len) return false;
            if (tocOff != 0) {
                if (tocOff < 136 || tocLen < 8 || tocOff + tocLen > len) return true;   // 头坏：交给原生报
                byte[] t = new byte[8];
                r.seek(tocOff);
                r.readFully(t);
                boolean zero = true;
                for (byte x : t) zero &= x == 0;
                if (zero) return false;
            }
        } catch (IOException unreadable) {
            return false;
        }
        return Math.abs(now - f.lastModified()) >= QUIET_MS;
    }

    /**
     * 导入文件夹现在的样子（名字、大小、修改时间），用来判「有没有新拷完的」：有文件还在拷 → null（先别扫）。
     * 前台轮询（GameLibrary.pollImports）拿它和上次扫时的比，不一样才扫。不碰原生库、不读文件内容（只读头）。
     */
    static String settled(File media) {
        File[] all = dropDir(media).listFiles(f -> f.isFile() && !f.getName().startsWith("."));
        if (all == null) return "";
        Arrays.sort(all);
        StringBuilder sig = new StringBuilder();
        for (File f : all) {
            String name = f.getName().toLowerCase(Locale.ROOT);
            // 头还没到的 .img（&lt; 136 字节）也算：拷的头几毫秒；够长却不是 S2AIMG01 的 .img 不是我们的，不挡（不然永远等它「拷完」）
            boolean ours = name.endsWith(".s2arm") || imageTitle(f) != null || (name.endsWith(".img") && f.length() < 136);
            if (ours && copying(f)) return null;
            sig.append(f.getName()).append(':').append(stamp(f)).append(';');
        }
        return sig.toString();
    }

    /** 同名的 .img（&lt;名字&gt;.s2arm ↔ &lt;名字&gt;.img，不分大小写）。 */
    private static File sibling(File pack, List<File> images) {
        String base = pack.getName().substring(0, pack.getName().length() - ".s2arm".length());
        for (File img : images)
            if (img.getName().equalsIgnoreCase(base + ".img")) return img;
        return null;
    }

    /** IMG 头里的游戏号（大写）；不是 S2AIMG01 返回 null。 */
    static String imageTitle(File f) {
        byte[] h = new byte[32];
        try (InputStream in = new java.io.FileInputStream(f)) {
            for (int got = 0, n; got < h.length; got += n)
                if ((n = in.read(h, got, h.length - got)) <= 0) return null;
        } catch (IOException unreadable) {
            return null;
        }
        if (!new String(h, 0, 8, StandardCharsets.US_ASCII).equals("S2AIMG01")) return null;
        return new String(h, 16, 16, StandardCharsets.US_ASCII).toUpperCase(Locale.ROOT);
    }

    /** 用 S2Arm 打开的 .s2arm（ACTION_VIEW / ACTION_SEND）：先写成导入文件夹里的隐藏 .part，写完改名，扫描不会读到半个。→ 落下的文件 */
    static File receive(File media, String displayName, InputStream in) throws IOException {
        File drop = dropDir(media);
        if (!drop.isDirectory() && !drop.mkdirs()) throw new IOException("cannot create " + drop);
        String name = displayName == null ? "" : new File(displayName).getName().replace('\u0000', '_');
        if (name.isEmpty() || name.startsWith(".")) name = "opened" + name;
        if (!name.toLowerCase(Locale.ROOT).endsWith(".s2arm")) name += ".s2arm";
        File part = new File(drop, "." + name + ".part"), out = new File(drop, name);
        try {
            Files.copy(in, part.toPath(), java.nio.file.StandardCopyOption.REPLACE_EXISTING);
            Files.move(part.toPath(), out.toPath(), java.nio.file.StandardCopyOption.REPLACE_EXISTING);
        } finally {
            part.delete();
        }
        return out;
    }
}
