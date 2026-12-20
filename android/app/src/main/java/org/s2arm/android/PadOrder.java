// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
package org.s2arm.android;

import java.util.ArrayList;
import java.util.List;

/**
 * Manual player assignment (#3180): the order controllers were registered in becomes player 1..N.
 * Pure model, no Android types. A controller is identified by its stable key (Android InputDevice descriptor);
 * the label is what the assignment panel shows. Saved as one escaped key/label pair per line.
 */
final class PadOrder {
    static final int MAX = 4;   // switch to slots 0..3 like iOS / Mac (kAssignMax), native slots beyond stay auto-only
    static final class Entry {
        final String key, label;
        Entry(String key, String label) { this.key = key; this.label = label; }
    }

    private final List<Entry> entries = new ArrayList<>();

    static PadOrder parse(String saved) {
        PadOrder out = new PadOrder();
        if (saved == null) return out;
        for (String line : saved.split("\n", -1)) {
            if (line.isEmpty()) continue;
            String[] fields = line.split("\t", -1);
            if (fields.length != 2) continue;
            String key = unescape(fields[0]), label = unescape(fields[1]);
            if (!key.isEmpty()) out.add(key, label.isEmpty() ? key : label);
        }
        return out;
    }

    String serialize() {
        StringBuilder out = new StringBuilder();
        for (Entry e : entries) out.append(escape(e.key)).append('\t').append(escape(e.label)).append('\n');
        return out.toString();
    }

    boolean active() { return !entries.isEmpty(); }
    int count() { return entries.size(); }
    Entry entry(int slot) { return entries.get(slot); }
    boolean contains(String key) { return slotOf(key) >= 0; }

    /** Slot of a registered controller, or -1. */
    int slotOf(String key) {
        if (key == null) return -1;
        for (int i = 0; i < entries.size(); i++) if (entries.get(i).key.equals(key)) return i;
        return -1;
    }

    /** Register the next controller; returns false for duplicate / full / empty key. */
    boolean add(String key, String label) {
        if (key == null || key.isEmpty() || entries.size() >= MAX || contains(key)) return false;
        entries.add(new Entry(key, label == null || label.isEmpty() ? key : label));
        return true;
    }

    void clear() { entries.clear(); }

    private static String escape(String s) {
        StringBuilder out = new StringBuilder(s.length());
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            switch (c) {
                case '\\': out.append("\\\\"); break;
                case '\t': out.append("\\t"); break;
                case '\n': out.append("\\n"); break;
                case '\r': out.append("\\r"); break;
                default: out.append(c);
            }
        }
        return out.toString();
    }

    private static String unescape(String s) {
        StringBuilder out = new StringBuilder(s.length());
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            if (c != '\\' || i + 1 >= s.length()) { out.append(c); continue; }
            char n = s.charAt(++i);
            out.append(n == 't' ? '\t' : n == 'n' ? '\n' : n == 'r' ? '\r' : n);
        }
        return out.toString();
    }
}
