// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
package org.s2arm.android;

import java.io.EOFException;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Collection;
import java.util.HashSet;
import java.util.Set;
import java.util.stream.Stream;

/** Stages one archive or folder for the shared save service without exposing a caller-supplied path. */
final class SaveArchive {
    // SaveTransferArchive.cs: MaxBytes + ZIP overhead; MaxFiles = SaveTransfer.cs 的 20000.
    static final long MAX_BYTES = (32L << 30) + (64L << 20);
    static final int MAX_FILES = 20000;

    interface OpenFile { InputStream open(String relativePath) throws IOException; }

    private SaveArchive() { }

    /** A size of -1 reads a SAF document to EOF. A framed transfer reads exactly its declared size. */
    static Path stage(Path directory, InputStream source, long size) throws IOException {
        return stage(directory, source, size, ".s2asave");
    }

    /** Keeps the picked file's extension so the service can tell a single save file from a damaged .s2asave. */
    static String extension(String name) {
        if (name == null) return ".bin";
        int dot = name.lastIndexOf('.');
        if (dot < 0 || dot == name.length() - 1) return ".bin";
        String ext = name.substring(dot);
        return ext.matches("\\.[A-Za-z0-9]{1,15}") ? ext : ".bin";
    }

    static Path stage(Path directory, InputStream source, long size, String suffix) throws IOException {
        if (size < -1 || size == 0 || size > MAX_BYTES) throw new IOException("save_size");
        Files.createDirectories(directory);
        Path archive = Files.createTempFile(directory, ".save-", suffix == null || suffix.isEmpty() ? ".bin" : suffix);
        try {
            long count = 0;
            byte[] buffer = new byte[1 << 20];
            try (OutputStream output = Files.newOutputStream(archive)) {
                while (size == -1 || count < size) {
                    int limit = size == -1 ? buffer.length : (int) Math.min(buffer.length, size - count);
                    int read = source.read(buffer, 0, limit);
                    if (read < 0) {
                        if (size != -1) throw new EOFException("save_truncated");
                        break;
                    }
                    if (read == 0) throw new IOException("save_read");
                    count += read;
                    if (count > MAX_BYTES) throw new IOException("save_size");
                    output.write(buffer, 0, read);
                }
                if (count == 0) throw new IOException("save_size");
            }
            return archive;
        } catch (IOException | RuntimeException error) {
            try { Files.deleteIfExists(archive); }
            catch (IOException cleanup) { error.addSuppressed(cleanup); }
            throw error;
        }
    }

    /** Copies a SAF folder (ACTION_OPEN_DOCUMENT_TREE) into a private staging folder for the shared save service. */
    static Path stageFolder(Path directory, Collection<String> directories, Collection<String> files, OpenFile source) throws IOException {
        Files.createDirectories(directory);
        Path root = Files.createTempDirectory(directory, ".save-");
        try {
            Set<String> seen = new HashSet<>();
            if (directories != null) for (String rel : directories) {
                ImportReceiver.safePath(rel);
                if (!seen.add("d:" + rel)) throw new IOException("save_duplicate");
                Files.createDirectories(root.resolve(rel));
            }
            long total = 0;
            int count = 0;
            if (files != null) for (String rel : files) {
                ImportReceiver.safePath(rel);
                if (!seen.add("f:" + rel)) throw new IOException("save_duplicate");
                if (++count > MAX_FILES) throw new IOException("save_size");
                Path target = root.resolve(rel);
                Files.createDirectories(target.getParent());
                try (InputStream input = source.open(rel); OutputStream output = Files.newOutputStream(target)) {
                    if (input == null) throw new IOException("save_open");
                    byte[] buffer = new byte[1 << 20];
                    while (true) {
                        int read = input.read(buffer);
                        if (read < 0) break;
                        if (read == 0) continue;
                        total += read;
                        if (total > MAX_BYTES) throw new IOException("save_size");
                        output.write(buffer, 0, read);
                    }
                }
            }
            return root;
        } catch (IOException | RuntimeException error) {
            deleteTree(root);
            throw error;
        }
    }

    /** Recursive delete for staging files and folders; never follows a symbolic link. */
    static void deleteTree(Path path) {
        if (path == null) return;
        if (Files.isSymbolicLink(path)) {
            try { Files.deleteIfExists(path); } catch (IOException ignored) { }
            return;
        }
        if (Files.isDirectory(path)) {
            try (Stream<Path> children = Files.list(path)) {
                for (Path child : (Iterable<Path>) children::iterator) deleteTree(child);
            } catch (IOException ignored) { }
        }
        try { Files.deleteIfExists(path); } catch (IOException ignored) { }
    }
}
