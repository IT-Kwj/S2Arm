// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
package org.s2arm.android;

import java.util.Arrays;

/** 手动分配玩家（#3180）的纯模型：顺序表、去重、上限、序列化往返，以及 PadSlots 按固定槽绑定 / 清空。 */
public final class PadOrderTest {
    private static int checks;
    private static void eq(Object got, Object want, String what) { checks++; if (!want.equals(got)) throw new AssertionError(what + ": got " + got + " want " + want); }
    private static void demand(boolean ok, String what) { checks++; if (!ok) throw new AssertionError(what); }

    public static void main(String[] args) {
        PadOrder order = new PadOrder();
        demand(!order.active(), "empty order is automatic");
        eq(order.count(), 0, "empty count");
        eq(order.slotOf("a"), -1, "unknown controller has no slot");

        demand(order.add("desc-a", "Pad A"), "first controller registers at P1");
        demand(order.add("desc-b", "Pad B"), "second controller registers at P2");
        demand(!order.add("desc-a", "Pad A again"), "same controller cannot register twice");
        eq(order.slotOf("desc-a"), 0, "first registered is P1");
        eq(order.slotOf("desc-b"), 1, "second registered is P2");
        eq(order.entry(0).label, "Pad A", "P1 label");
        eq(order.entry(1).label, "Pad B", "P2 label");
        demand(order.add("desc-c", "Pad C") && order.add("desc-d", "Pad D"), "up to four players");
        demand(!order.add("desc-e", "Pad E"), "fifth controller is not registered");
        eq(order.count(), PadOrder.MAX, "capped at four");
        eq(order.entry(3).label, "Pad D", "P4 label");
        order.clear();
        eq(order.count(), 0, "clear empties the order");

        // 序列化：特殊字符往返；空 key / 坏行不当成有效条目；缺失标签回退成 key
        PadOrder odd = new PadOrder();
        demand(odd.add("key\\with\ttab\nline", "Name\t\\slash\r"), "odd characters accepted");
        demand(odd.add("plain", ""), "empty label accepted");
        PadOrder back = PadOrder.parse(odd.serialize());
        eq(back.count(), 2, "round trip keeps both entries");
        eq(back.entry(0).key, "key\\with\ttab\nline", "escaped key round trip");
        eq(back.entry(0).label, "Name\t\\slash\r", "escaped label round trip");
        eq(back.entry(1).label, "plain", "empty label falls back to key");
        PadOrder broken = PadOrder.parse("\n\tmissing-key\nonly-one-field\ndesc\tName\textra\n");
        eq(broken.count(), 0, "broken lines ignored");
        PadOrder duplicate = PadOrder.parse("k\tOne\nk\tTwo\n");
        eq(duplicate.count(), 1, "duplicate saved rows collapse to one");
        eq(duplicate.entry(0).label, "One", "first row wins");

        // PadSlots 固定绑定：手动槽不按低级空闲槽取，重绑会挪走旧槽，离线和清空归零
        PadSlots slots = new PadSlots();
        slots.bind(1, 42);
        slots.bind(0, 7);
        eq(slots.at(0), 7, "P1 bound to device 7");
        eq(slots.find(7), 0, "find returns P1 slot");
        eq(slots.find(42), 1, "find returns P2 slot");
        eq(slots.occupied(), 3, "bits 0 and 1 occupied");
        slots.bind(2, 42);
        eq(slots.at(1), PadSlots.NONE, "rebinding device 42 frees old slot 1");
        eq(slots.at(2), 42, "rebind puts device 42 in slot 2");
        slots.remove(7);
        eq(slots.occupied(), 4, "removing P1 leaves only slot 2");
        slots.bind(PadSlots.MAX, 9);
        eq(slots.find(9), PadSlots.NONE, "out-of-range slot ignored");
        slots.clear();
        eq(slots.occupied(), 0, "clear frees all slots");
        eq(slots.take(5), 0, "automatic take after clear starts at P1");

        System.out.println("PASS PadOrderTest: " + checks + " checks");
    }
}
