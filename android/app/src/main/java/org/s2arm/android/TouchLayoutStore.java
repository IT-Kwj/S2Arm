// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
package org.s2arm.android;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;

/**
 * The player's own touch layout, one F01 file per game (iOS keeps one "mine" layout per game too).
 * No Android types: the directory comes from the Activity, so host tests can use a temp folder.
 * A missing game file follows the shared default layout (global.json, #3252) when one was set; otherwise it means
 * the game's built-in preset if it has one (APK assets touch-layouts/TITLE.json, same F01 format plus an optional
 * "behavior" object, TouchBehavior), else the built-in layout; a damaged file is reported, never half-applied.
 */
final class TouchLayoutStore {
    static final int MAX_IMPORT_BYTES = 65536;
    static final String MINE = "mine";
    static final String GLOBAL = "global";       // shared default file: global.json (not a 16-hex title id)
    static final String PRESET_DIR = "touch-layouts/";
    static final String BEHAVIOR = "behavior";   // preset-only field (TouchBehavior); never in saved / exported F01

    /** Opens a preset by asset path; FileNotFoundException means the game has none. */
    interface Presets { java.io.InputStream open(String path) throws IOException; }

    private final File file, globalFile;
    private final boolean game;
    private final String preset;   // asset path, null for the shared "app" file
    private final Presets presets;

    /** title: the game's 16-digit title id; anything else (diagnostic app) shares one "app" file. No presets. */
    TouchLayoutStore(File directory, String title) { this(directory, title, null); }

    TouchLayoutStore(File directory, String title, Presets presets) {
        boolean game = title != null && title.matches("[0-9A-Fa-f]{16}");
        String key = game ? title.toUpperCase(java.util.Locale.ROOT) : "app";
        file = new File(directory, key + ".json");
        globalFile = new File(directory, GLOBAL + ".json");
        preset = game && presets != null ? PRESET_DIR + key + ".json" : null;
        this.game = game;
        this.presets = presets;
    }

    File file() { return file; }
    File globalFile() { return globalFile; }

    /** Games can follow the shared default layout; the diagnostic app (no title) cannot. */
    boolean canFollowGlobal() { return game; }

    /** No per-game file yet: the player has not customised this game, so it follows the shared default. */
    boolean followsGlobal() { return canFollowGlobal() && !file.isFile(); }

    /** A global default is on disk and this game has no own file, so load() reads it. */
    boolean usesGlobalDefault() { return canFollowGlobal() && !file.isFile() && globalFile.isFile(); }

    /**
     * The player's saved layout, else the shared default layout (when following), else the game's preset,
     * else null (built-in layout).
     * IllegalArgumentException: the file, shared default or preset is not valid F01.
     */
    TouchLayout load() throws IOException {
        if (file.isFile()) return loadLayout(file);
        if (usesGlobalDefault()) return loadLayout(globalFile);
        return loadPreset();
    }

    private static TouchLayout loadLayout(File source) throws IOException {
        if (source.length() > 65536) throw new IllegalArgumentException("F01: layout must be at most 64 KiB");
        return TouchLayout.read(Files.readAllBytes(source.toPath()));
    }

    /** The game's built-in preset, or null when it has none. */
    TouchLayout loadPreset() throws IOException {
        java.util.Map<String, Object> doc = presetDocument();
        if (doc == null) return null;
        doc.remove(BEHAVIOR);
        return TouchLayout.fromDocument(doc);
    }

    /**
     * The game's touch behaviour: the preset's optional "behavior" object (TouchBehavior), or null.
     * It applies whether or not the player saved their own geometry. IllegalArgumentException: invalid.
     */
    TouchBehavior loadBehavior() throws IOException {
        java.util.Map<String, Object> doc = presetDocument();
        if (doc == null || !doc.containsKey(BEHAVIOR)) return null;
        Object behavior = doc.remove(BEHAVIOR);
        TouchLayout.fromDocument(doc);   // a preset whose geometry is invalid has no behaviour either
        return TouchBehavior.parse(behavior);
    }

    /** The preset file as a JSON object: F01 fields plus the optional "behavior"; null when the game has none. */
    private java.util.Map<String, Object> presetDocument() throws IOException {
        if (preset == null) return null;
        try (java.io.InputStream input = presets.open(preset)) {
            return new java.util.LinkedHashMap<>(TouchLayout.document(readImport(input)));
        } catch (java.io.FileNotFoundException none) {
            return null;
        }
    }

    /** Write-then-rename, so a crash leaves the old layout or the new one, never a torn file. */
    void save(TouchLayout layout) throws IOException {
        byte[] data = layout.jsonBytes();
        TouchLayout.read(data);   // never write what load() would reject
        writeAtomic(file, data);
    }

    private static void writeAtomic(File target, byte[] data) throws IOException {
        File directory = target.getParentFile();
        if (!directory.isDirectory() && !directory.mkdirs()) throw new IOException("cannot create " + directory);
        File temporary = new File(directory, target.getName() + ".tmp");
        try (FileOutputStream out = new FileOutputStream(temporary)) {
            out.write(data);
            out.getFD().sync();
        }
        Files.move(temporary.toPath(), target.toPath(), StandardCopyOption.REPLACE_EXISTING, StandardCopyOption.ATOMIC_MOVE);
    }

    /**
     * Make this game's own saved layout the default for all games (iOS makeGlobalDefault, #3252): replace
     * global.json with it, then remove the game's own file so it follows the new default. Other games with
     * their own files keep theirs. A following game has nothing to promote (no-op).
     */
    void makeGlobalDefault() throws IOException {
        if (!canFollowGlobal()) throw new IOException("F01: the default layout is shared by games only");
        if (!file.isFile()) return;
        byte[] data = Files.readAllBytes(file.toPath());
        TouchLayout.read(data);
        writeAtomic(globalFile, data);
        Files.deleteIfExists(file.toPath());
    }

    /** Read at most the limit plus one sentinel byte, regardless of provider metadata. */
    static byte[] readImport(java.io.InputStream input) throws IOException {
        if (input == null) throw new IOException("F01: document unavailable");
        java.io.ByteArrayOutputStream bytes = new java.io.ByteArrayOutputStream();
        byte[] buffer = new byte[4096];
        int count;
        while ((count = input.read(buffer, 0, Math.min(buffer.length, MAX_IMPORT_BYTES + 1 - bytes.size()))) != -1) {
            bytes.write(buffer, 0, count);
            if (bytes.size() > MAX_IMPORT_BYTES)
                throw new IllegalArgumentException("F01: layout must be at most 64 KiB");
        }
        return bytes.toByteArray();
    }

    /** Import into Android's one saved slot; keep the document identity for sharing. */
    TouchLayout importLayout(byte[] data) throws IOException {
        TouchLayout layout = TouchLayout.read(data);
        // 内置布局的保留名（default / touch）不拒：换一个新名字照常导入（同导出时的做法），玩家拿到的是同一份布局
        if ("default".equals(layout.identifier) || "touch".equals(layout.identifier))
            layout = layout.copyAs("layout-" + java.util.UUID.randomUUID(), layout.name);
        save(layout);
        return layout;
    }

    /** Export the saved document, the game's preset, or the current viewport's generated built-in layout. */
    byte[] exportBytes(TouchLayout builtIn) throws IOException {
        TouchLayout layout = load();
        if (layout == null) layout = builtIn;
        if ("default".equals(layout.identifier) || "touch".equals(layout.identifier))
            layout = layout.copyAs("layout-" + java.util.UUID.randomUUID(), layout.name);
        return layout.jsonBytes();
    }

    static String exportFilename(byte[] data) {
        return TouchLayout.read(data).identifier + ".json";
    }

    /** Restore default: drop the per-game layout so the game follows the shared default (else its preset / built-in). */
    void reset() throws IOException {
        Files.deleteIfExists(file.toPath());
    }
}
