// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
package org.s2arm.android;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;
import java.util.function.Function;

/** Android host binding for the shared .s2asave inspection and restore transaction. */
final class SaveImport {
    static final class Failure extends IOException {
        final String code;

        Failure(String code, String message) {
            super(message);
            this.code = code;
        }
    }

    static final class Preview {
        final Path archive;
        final String title, revision, archiveDigest, targetFingerprint;
        final long files, bytes;
        final boolean community;
        final List<Object> warnings;

        Preview(Path archive, BootContract.Game game, Map<String, Object> preview) throws IOException {
            this.archive = archive;
            title = game.titleId;
            revision = game.contentRoot;
            archiveDigest = string(preview, "archiveSha256");
            targetFingerprint = string(preview, "targetFingerprint");
            files = count(preview, "fileCount");
            bytes = count(preview, "totalBytes");
            community = Boolean.TRUE.equals(preview.get("community"));
            Object warningList = preview.get("warnings");
            warnings = warningList == null ? new ArrayList<>() : new ArrayList<>(Json.array(warningList, "warnings"));
        }
    }

    static final class Receipt {
        final String title, backup;
        final long files, bytes;
        final boolean pending;   // true = 其他模拟器 / 工具的存档已放进待读目录，下次起局读入

        Receipt(Preview preview, String backup, boolean pending) {
            title = preview.title;
            files = preview.files;
            bytes = preview.bytes;
            this.backup = backup;
            this.pending = pending;
        }

        String json() {
            return "{\"titleId\":" + BootSpec.quote(title) + ",\"files\":" + files + ",\"bytes\":" + bytes
                + ",\"previousBackup\":" + BootSpec.quote(backup) + "}";
        }
    }

    private final File privateRoot;
    private final String language;
    private final Function<byte[], byte[]> bridge;

    SaveImport(File privateRoot, String language, Function<byte[], byte[]> bridge) {
        this.privateRoot = privateRoot;
        this.language = language;
        this.bridge = bridge;
    }

    Preview inspect(String title, Path archive) throws IOException, BootContract.BadGame {
        try (GameStorage lease = GameStorage.acquire(privateRoot, title)) {
            return inspect(open(title), archive, false);
        }
    }

    Receipt restore(Preview preview) throws IOException, BootContract.BadGame {
        try (GameStorage lease = GameStorage.acquire(privateRoot, preview.title)) {
            BootContract.Game game = open(preview.title);
            if (!game.contentRoot.equals(preview.revision))
                throw new Failure("save_changed", "Game resources changed after the save inspection.");
            if (!preview.community) clearPendingImport(preview.title);
            return restore(game, preview, false);
        }
    }

    Receipt restoreUnattended(String title, Path archive) throws IOException, BootContract.BadGame {
        try (GameStorage lease = GameStorage.acquire(privateRoot, title)) {
            BootContract.Game game = open(title);
            Preview preview = inspect(game, archive, true);
            if (!preview.community) clearPendingImport(title);
            return restore(game, preview, true);
        }
    }

    interface ServiceUse<T> { T apply(SaveExport.Service service, boolean gameRunning) throws IOException; }

    /**
     * SaveExport (#528 item 12): runs {@code use} with the shared save service bound to this game, using the same request
     * identity as inspect / restore. Normally under this game's storage lease. When the game's own process holds the lease
     * (the game is running; GameSession keeps it until that process exits), runs without it and every request carries
     * hostRunning=true, so the service allows only its read-only operations and skips Recover (maintainer decision on #528);
     * {@code gameRunning} tells the caller. A lease held by this process (install / sweep of this game) still refuses with
     * GameStorage.Busy. Service errors come back as SaveExport.Failure with the service's code, so SaveExport can retry
     * save_changed; the original SaveImport.Failure is the cause.
     */
    <T> T withService(String title, ServiceUse<T> use) throws IOException, BootContract.BadGame {
        GameStorage lease = GameStorage.acquireUnlessRunning(privateRoot, title);
        try (lease) {
            BootContract.Game game = open(title);
            SaveExport.Service service = (operation, fields) -> {
                try {
                    return request(game, operation, fields);
                } catch (Failure failure) {
                    throw new SaveExport.Failure(failure.code, failure.getMessage(), failure);
                }
            };
            boolean running = lease == null;
            return use.apply(running ? SaveExport.whileGameRuns(service) : service, running);
        }
    }

    /** Caller holds the game storage lease, before prepareState can create a missing data root. */
    void recoverIfNeeded(BootContract.Game game) throws IOException {
        File work = workRoot(privateRoot, game.titleId);
        if (Files.exists(new File(work, "save-transactions/" + game.titleId + ".json").toPath(),
                         LinkOption.NOFOLLOW_LINKS))
            request(game, "recover", "");
    }

    private static File workRoot(File privateRoot, String title) {
        return new File(privateRoot, "save-transfer/" + title);
    }

    private BootContract.Game open(String title) throws IOException, BootContract.BadGame {
        BootContract.Game game = BootContract.open(new File(privateRoot, "games/" + title));
        if (!title.equals(game.titleId))
            throw new Failure("save_wrong_game", "The selected game identity changed.");
        return game;
    }

    private Preview inspect(BootContract.Game game, Path archive, boolean unattended) throws IOException {
        var result = request(game, "inspect", archiveFields(archive, unattended));
        return new Preview(archive, game, result);
    }

    private Receipt restore(BootContract.Game game, Preview preview, boolean unattended) throws IOException {
        var result = request(game, "restore", archiveFields(preview.archive, unattended)
            + ",\"archiveSha256\":" + BootSpec.quote(preview.archiveDigest)
            + ",\"targetFingerprint\":" + BootSpec.quote(preview.targetFingerprint));
        if (!Boolean.TRUE.equals(result.get("committed")))
            throw new Failure("save_bridge", "The save service did not confirm the restore.");
        String backup = string(result, "previousBackup");
        if (!backup.isEmpty()) {
            Path root = privateRoot.getCanonicalFile().toPath();
            Path path = new File(backup).toPath().normalize();
            if (path.startsWith(root)) backup = root.relativize(path).toString();
        }
        return new Receipt(preview, backup, Boolean.TRUE.equals(result.get("pending")));
    }

    /** 我方备份恢复前清掉未读入的社区存档待读目录：否则下次起局它会盖住刚恢复的备份（#3268）。 */
    private void clearPendingImport(String title) {
        File folder = GameSession.saveFolder(privateRoot, title);
        if (folder.exists() || Files.isSymbolicLink(folder.toPath())) GameInstall.deleteTree(folder);
    }

    private static String archiveFields(Path archive, boolean unattended) {
        return ",\"path\":" + BootSpec.quote(archive.toAbsolutePath().toString())
            + ",\"unattendedRestore\":" + unattended;
    }

    private Map<String, Object> request(BootContract.Game game, String operation, String fields) throws IOException {
        File root = privateRoot.getCanonicalFile();
        String title = BootSpec.quote(game.titleId);
        // The Android revision digest is authoritative on this device. Apple packages use
        // original-container identity, so cross-platform versions cannot be compared by it.
        String identity = BootSpec.quote(game.contentRoot.substring("sha256-".length()));
        String json = "{\"operation\":" + BootSpec.quote(operation) + ",\"language\":" + BootSpec.quote(language)
            + ",\"game\":{\"id\":" + title + ",\"name\":" + title + ",\"version\":0,\"contentIdentity\":" + identity + "}"
            + ",\"androidRevisionIdentity\":true,\"dataRoot\":"
            + BootSpec.quote(GameSession.statePath(root, game.titleId).getPath())
            + ",\"workRoot\":" + BootSpec.quote(workRoot(root, game.titleId).getPath())
            + ",\"saveFolder\":" + BootSpec.quote(GameSession.saveFolder(root, game.titleId).getPath()) + fields + "}";
        try {
            byte[] raw = bridge.apply(json.getBytes(StandardCharsets.UTF_8));
            if (raw == null) throw new IllegalArgumentException("null response");
            var response = Json.object(Json.parseStrict(new String(raw, StandardCharsets.UTF_8)), "save response");
            if (Boolean.TRUE.equals(response.get("ok"))) return Json.object(response.get("result"), "save result");
            var error = Json.object(response.get("error"), "save error");
            throw new Failure(string(error, "code"), string(error, "message"));
        } catch (IllegalArgumentException error) {
            throw new Failure("save_bridge", "The save service returned an invalid result.");
        }
    }

    private static long count(Map<String, Object> value, String key) throws IOException {
        if (!(value.get(key) instanceof Long number) || number < 0)
            throw new Failure("save_bridge", "The save service returned an invalid count.");
        return number;
    }

    private static String string(Map<String, Object> value, String key) throws IOException {
        if (!(value.get(key) instanceof String text))
            throw new Failure("save_bridge", "The save service returned invalid text.");
        return text;
    }
}
