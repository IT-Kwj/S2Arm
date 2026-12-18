// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
package org.s2arm.android;

import java.io.ByteArrayInputStream;
import java.io.File;
import java.io.IOException;
import java.lang.reflect.Method;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.function.Function;

/**
 * Android 存档导入（SaveImport / SaveArchive）：共用存档服务的请求带 saveFolder（安卓待读目录 = saveRoot/SaveData），
 * 其他模拟器 / 工具的存档（community）预览 / pending 回执按服务结果透传；恢复我方 .s2asave 前清掉未读入的待读目录；
 * 文件夹导入把 SAF 树完整暂存到私有目录（拒绝越界 / 重复 / 超限，失败清干净）。假服务只核 JSON 与文件，不跑 Manage 源码。
 */
public final class SaveImportTest {
    private static int checks;
    private static void eq(Object got, Object want, String what) {
        checks++;
        if (!java.util.Objects.equals(want, got)) throw new AssertionError(what + ": got " + got + " want " + want);
    }
    private static void demand(boolean ok, String what) { checks++; if (!ok) throw new AssertionError(what); }

    static final class FakeBridge implements Function<byte[], byte[]> {
        final List<String> requests = new ArrayList<>();
        String mode = "community";
        String backup = "";
        public byte[] apply(byte[] bytes) {
            String request = new String(bytes, StandardCharsets.UTF_8);
            requests.add(request);
            boolean inspect = request.contains("\"operation\":\"inspect\"");
            if (mode.equals("refuse")) {
                return ("{\"ok\":false,\"error\":{\"code\":\"save_not_recognized\",\"message\":\"存档位置里没有能用的存档文件\"}}")
                    .getBytes(StandardCharsets.UTF_8);
            }
            String result;
            if (inspect) {
                result = mode.equals("community")
                    ? "{\"community\":true,\"archiveSha256\":\"abc\",\"targetFingerprint\":\"def\",\"fileCount\":5,\"totalBytes\":1234,\"notice\":\"notice\"}"
                    : "{\"archiveSha256\":\"abc\",\"targetFingerprint\":\"def\",\"fileCount\":2,\"totalBytes\":8,\"warnings\":[\"warn\"]}";
            } else {
                result = mode.equals("community")
                    ? "{\"committed\":true,\"pending\":true,\"previousBackup\":" + BootSpec.quote(backup) + "}"
                    : "{\"committed\":true,\"hide\":true,\"previousBackup\":" + BootSpec.quote(backup) + "}";
            }
            return ("{\"ok\":true,\"result\":" + result + "}").getBytes(StandardCharsets.UTF_8);
        }
    }

    private static void install(File privateRoot, String title) throws Exception {
        Method pack = Class.forName("org.s2arm.android.GameInstallTest").getDeclaredMethod("pack", String.class);
        pack.setAccessible(true);
        File source = (File) pack.invoke(null, "fixture");
        GameInstall.install(new File(privateRoot, "games"), GameInstall.directory(source), null);
        File game = new File(privateRoot, "games/" + title);
        demand(BootContract.open(game).titleId.equals(title), "fixture installed for " + title);
    }

    private static String rejection(Call call) {
        try { call.run(); return "none"; }
        catch (IOException error) { return error.getMessage() == null ? error.getClass().getSimpleName() : error.getMessage(); }
        catch (Exception error) { return error.getClass().getSimpleName() + ":" + error.getMessage(); }
    }
    interface Call { void run() throws Exception; }

    private static Path stagingDir(Path tmp) throws IOException {
        return Files.createDirectories(tmp.resolve("staged-files"));
    }

    public static void main(String[] args) throws Exception {
        String title = "0100000000ABCDEF";
        Path tmp = Files.createTempDirectory("s2a-save-import").toRealPath();
        try {
            File privateRoot = tmp.toFile();
            install(privateRoot, title);
            Path saveFolder = tmp.resolve("user/0/saves/" + title + "/SaveData");
            String expectedFolder = BootSpec.quote(GameSession.saveFolder(tmp.toFile(), title).getPath());
            Path archive = Files.createTempDirectory(tmp, "staged").resolve("pick.zip");
            Files.writeString(archive, "zip");

            // 其他模拟器 / 工具的存档：inspect 带 saveFolder，community 标记透传；restore 带 saveFolder、回执 pending=true，备份路径归一
            FakeBridge bridge = new FakeBridge();
            SaveImport importService = new SaveImport(privateRoot, "zh-Hans", bridge);
            SaveImport.Preview community = importService.inspect(title, archive);
            demand(community.community, "community preview parsed");
            eq(community.files, 5L, "community file count");
            eq(community.bytes, 1234L, "community byte count");
            demand(bridge.requests.get(0).contains("\"saveFolder\":" + expectedFolder),
                "inspect request carries Android saveFolder " + expectedFolder + ": " + bridge.requests.get(0));
            String absoluteBackup = tmp.resolve("save-transfer/" + title + "/backups/tx/before-restore.s2asave").toString();
            bridge.backup = absoluteBackup;
            SaveImport.Receipt placed = importService.restore(community);
            demand(placed.pending, "community restore receipt pending=true");
            eq(placed.backup, "save-transfer/" + title + "/backups/tx/before-restore.s2asave", "backup path kept private-relative");
            String restoreRequest = bridge.requests.get(1);
            demand(restoreRequest.contains("\"operation\":\"restore\"") && restoreRequest.contains("\"saveFolder\":" + expectedFolder)
                && restoreRequest.contains("\"archiveSha256\":\"abc\"") && restoreRequest.contains("\"targetFingerprint\":\"def\""),
                "community restore carries saveFolder and expected fields: " + restoreRequest);

            // 我方 .s2asave：community=false；恢复前清掉未读入的社区待读目录，避免下次起局盖住刚恢复的备份
            FakeBridge ownBridge = new FakeBridge();
            ownBridge.mode = "own";
            SaveImport ownService = new SaveImport(privateRoot, "zh-Hans", ownBridge);
            SaveImport.Preview own = ownService.inspect(title, archive);
            demand(!own.community, "own s2asave preview not community");
            eq(own.warnings.size(), 1, "own warnings parsed");
            Path pending = GameSession.saveFolder(privateRoot, title).toPath();
            Files.createDirectories(pending.resolve("old"));
            Files.writeString(pending.resolve("old/game.sav"), "pending");
            SaveImport.Receipt restored = ownService.restore(own);
            demand(!restored.pending, "own restore receipt pending=false");
            demand(!Files.exists(pending), "own restore clears an unread community save staging folder");

            // 认不出 / 单个文件：服务原因码与中文原因原样作为 Failure 透传（界面直接上屏）
            FakeBridge refusing = new FakeBridge();
            refusing.mode = "refuse";
            SaveImport refuseService = new SaveImport(privateRoot, "zh-Hans", refusing);
            try {
                refuseService.inspect(title, archive);
                throw new AssertionError("refused inspect accepted");
            } catch (SaveImport.Failure failure) {
                eq(failure.code, "save_not_recognized", "failure code");
                eq(failure.getMessage(), "存档位置里没有能用的存档文件", "failure message");
            }

            // 恢复前待读目录的路径就是 saveRoot/SaveData，不是 state 目录内部
            eq(GameSession.saveFolder(privateRoot, title).toPath(), saveFolder, "saveFolder path under saveRoot");
            demand(!GameSession.saveFolder(privateRoot, title).toPath().startsWith(GameSession.statePath(privateRoot, title).toPath()),
                "saveFolder is beside the state dir, not inside it");

            // 暂存后缀跟着选到的文件名走：单个 .sav 仍报「只选了一个存档文件」，损坏的 .s2asave 报「备份读不出来」
            eq(SaveArchive.extension("Eden.zip"), ".zip", "zip extension kept");
            eq(SaveArchive.extension("backup.S2ASAVE"), ".S2ASAVE", "s2asave extension kept");
            eq(SaveArchive.extension("mhs_slot_1.sav"), ".sav", "sav extension kept");
            eq(SaveArchive.extension("noext"), ".bin", "no extension -> neutral");
            eq(SaveArchive.extension("../../odd"), ".bin", "unsafe extension -> neutral");
            Path stagedFile = SaveArchive.stage(stagingDir(tmp), new ByteArrayInputStream(new byte[] {1}), -1,
                SaveArchive.extension("mhs_slot_1.sav"));
            demand(stagedFile.getFileName().toString().endsWith(".sav"), "staged single file keeps .sav extension");

            // 文件夹暂存：保留目录 / 空文件 / 字节一致；越界、重复、超限拒并清掉临时目录
            Path staging = Files.createDirectories(tmp.resolve("save-staging"));
            Map<String, byte[]> content = new LinkedHashMap<>();
            content.put("save/a.bin", new byte[] {1, 2, 3});
            content.put("root.bin", new byte[0]);
            Path staged = SaveArchive.stageFolder(staging, List.of("save", "empty"),
                content.keySet(), rel -> new ByteArrayInputStream(content.get(rel)));
            demand(Files.isDirectory(staged.resolve("empty")), "empty folder preserved");
            demand(Files.isDirectory(staged.resolve("save")), "nested folder preserved");
            demand(Arrays.equals(Files.readAllBytes(staged.resolve("save/a.bin")), new byte[] {1, 2, 3}), "file bytes copied");
            demand(Files.size(staged.resolve("root.bin")) == 0, "empty file copied");
            SaveArchive.deleteTree(staged);
            demand(!Files.exists(staged), "deleteTree removes the staged tree");

            eq(rejection(() -> SaveArchive.stageFolder(staging, List.of(), List.of("../escape"),
                rel -> new ByteArrayInputStream(new byte[] {1}))), "bad path: ../escape", "traversal refused");
            eq(rejection(() -> SaveArchive.stageFolder(staging, List.of(), List.of("a.bin", "a.bin"),
                rel -> new ByteArrayInputStream(new byte[] {1}))), "save_duplicate", "duplicate file refused");
            eq(rejection(() -> SaveArchive.stageFolder(staging, List.of("save"), List.of("save/a.bin"),
                rel -> { throw new IOException("read failed"); })), "read failed", "source read error propagated");
            long leftovers;
            try (var entries = Files.list(staging)) { leftovers = entries.filter(p -> p.getFileName().toString().startsWith(".save-")).count(); }
            eq(leftovers, 0L, "failed folder staging cleans its temporary tree");

            System.out.println("PASS SaveImportTest: " + checks + " checks");
        } finally {
            SaveArchive.deleteTree(tmp);
        }
    }
}
