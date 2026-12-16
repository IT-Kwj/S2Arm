/*
 * SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 S2Arm contributors
 */
#ifndef S2A_ARCHANGEL_WINGS_01001B300B9BE000_H
#define S2A_ARCHANGEL_WINGS_01001B300B9BE000_H

#if defined(__ANDROID__)
#if __has_include(<android/log.h>)
#include <android/log.h>
#else   // 宿主侧 APK 装载单测（android/core-link/runtime-tests/apk-loader/run.py）在 macOS 上按安卓分支编 module.c，没有 NDK 头：日志改走 stderr
#define ANDROID_LOG_INFO 4
#define ANDROID_LOG_WARN 5
#define __android_log_print(prio, tag, ...) ((void)(prio), (void)(tag), fprintf(stderr, __VA_ARGS__), fputc('\n', stderr))
#endif
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static volatile uintptr_t g_aw_main_base = 0;

// --- Mod 10: 4 Custom NPC Archangel Wings (奥莉尔 / 伊瑟瑞尔 / 英普瑞斯 / 泰瑞尔) ---
//   Adds 4 standalone equippable wings into the Wings wardrobe tab (0x63) using 4 skipped/unused
//   GameBalance 0x63 Wing GBIDs (zero save corruption, zero RomFS mutation, 100% persistent).
//   Redirects spawned 3D wing Actors to the 4 globally-resident NPC Archangel wing Actors:
//     0: 奥莉尔   -> Hope_angelWings_model
//     1: 伊瑟瑞尔 -> Fate_angelWings_model
//     2: 英普瑞斯 -> hero_angelWings_Imperius_model
//     3: 泰瑞尔   -> hero_angelWings_model
//   Inherits parent hero scale/transform natively via one-time spawn calibration (zero per-frame hooks).
struct d3_archangel_slot {
    const char *display_name;
    const char *display_desc;
    const char *target_actor_name;
    int prefer_gold_icon;
    int32_t gbid;
    char internal_name[96];
    int32_t power_sno;
    char power_name[96];
    char power_desc_key[112];
    char template_actor_stem[96];
    int32_t target_actor_sno;
    int32_t active_actor_sno;
    float scale;
    float dx, dy, dz; // one-time mount offset per unit of final wing scale: dx = back (attach block +0x64), dz = down (+0x6c), dy unused
    float pitch_deg, yaw_deg, roll_deg;
    int fallback_mode;
    int snap_mode;
};

static struct d3_archangel_slot g_d3_archangel[4] = {
    { "\xe5\xa5\xa5\xe8\x8e\x89\xe5\xb0\x94", "\xe5\xb8\x8c\xe6\x9c\x9b\xe5\xa4\xa7\xe5\xa4\xa9\xe4\xbd\xbf\xe5\xa5\xa5\xe8\x8e\x89\xe5\xb0\x94\xe7\x9a\x84\xe5\x9c\xa3\xe5\x85\x89\xe4\xb9\x8b\xe7\xbf\xbc", "Hope_angelWings_model", 0, -1, "", -1, "", "", "", -1, -1, 0.46f, 0.93f, 0.0f, 0.62f, 0.0f, 0.0f, 0.0f, 0, 0 },
    { "\xe4\xbc\x8a\xe7\x91\x9f\xe7\x91\x9e\xe5\xb0\x94", "\xe5\x91\xbd\xe8\xbf\x90\xe5\xa4\xa7\xe5\xa4\xa9\xe4\xbd\xbf\xe4\xbc\x8a\xe7\x91\x9f\xe7\x91\x9e\xe5\xb0\x94\xe7\x9a\x84\xe6\x98\x9f\xe7\xa9\xb9\xe4\xb9\x8b\xe7\xbf\xbc", "Fate_angelWings_model", 0, -1, "", -1, "", "", "", -1, -1, 0.50f, 1.6729f, 0.0f, 2.4002f, 0.0f, 0.0f, 0.0f, 0, 0 },
    { "\xe8\x8b\xb1\xe6\x99\xae\xe7\x91\x9e\xe6\x96\xaf", "\xe5\x8b\x87\xe6\xb0\x94\xe5\xa4\xa7\xe5\xa4\xa9\xe4\xbd\xbf\xe8\x8b\xb1\xe6\x99\xae\xe7\x91\x9e\xe6\x96\xaf\xe7\x9a\x84\xe7\x83\x88\xe7\x84\xb0\xe4\xb9\x8b\xe7\xbf\xbc", "hero_angelWings_Imperius_model", 1, -1, "", -1, "", "", "", -1, -1, 1.45f, -0.4408f, 0.0f, -0.0776f, 0.0f, 0.0f, 0.0f, 0, 0 },
    { "\xe6\xb3\xb0\xe7\x91\x9e\xe5\xb0\x94", "\xe6\xad\xa3\xe4\xb9\x89\xe5\xa4\xa7\xe5\xa4\xa9\xe4\xbd\xbf\xe6\xb3\xb0\xe7\x91\x9e\xe5\xb0\x94\xe7\x9a\x84\xe5\x9c\xa3\xe6\xb4\x81\xe4\xb9\x8b\xe7\xbf\xbc", "hero_angelWings_model", 0, -1, "", -1, "", "", "", -1, -1, 1.45f, -0.4408f, 0.0f, -0.0776f, 0.0f, 0.0f, 0.0f, 0, 0 },
};

static volatile int g_d3_archangel_ready = 0;
static int32_t g_d3_sno_item_flavor = -1;
static int d3_archangel_ensure_init(uintptr_t base);

struct d3_archangel_eff_tag {
    void *eff_inst;
    int32_t slot;
    int32_t wing_handle;
    float last_scale;
};
static volatile int g_d3_archangel_init_lock = 0;
#define D3_ARCHANGEL_MAX_TAGS 32
static struct d3_archangel_eff_tag g_d3_archangel_tags[D3_ARCHANGEL_MAX_TAGS];
static volatile uint32_t g_d3_archangel_tag_cursor = 0;
static volatile int g_d3_archangel_tag_count = 0;

static const char *d3_sno_get_name_fast(uintptr_t base, int32_t expected_group, int32_t sno_id) {
    if (!base || sno_id <= 0) return NULL;
    const uint8_t *toc = *(const uint8_t *const *)(base + 0x1a216f0ull);
    if (!toc) return NULL;
    uint32_t max_sno = *(const uint32_t *)(toc + 0x11e8ull);
    if ((uint32_t)sno_id >= max_sno) return NULL;
    const uint8_t *const *arr = *(const uint8_t *const *const *)(toc + 0x11e0ull);
    if (!arr) return NULL;
    const uint8_t *entry = arr[(uint32_t)sno_id];
    if (!entry) return NULL;
    int8_t grp = *(const int8_t *)entry;
    if (expected_group >= 0 && (int32_t)grp != expected_group) return NULL;
    if (grp != 1 && grp != 29 && grp != 42) return NULL;
    return *(const char *const *)(entry + 0x8ull);
}

static int32_t d3_sno_find_by_name(uintptr_t base, int32_t expected_group, const char *target_name) {
    if (!base || !target_name || !target_name[0]) return -1;
    const uint8_t *toc = *(const uint8_t *const *)(base + 0x1a216f0ull);
    if (!toc) return -1;
    uint32_t max_sno = *(const uint32_t *)(toc + 0x11e8ull);
    const uint8_t *const *arr = *(const uint8_t *const *const *)(toc + 0x11e0ull);
    if (!arr || max_sno > 0x200000u) return -1;
    for (uint32_t id = 1; id < max_sno; id++) {
        const uint8_t *entry = arr[id];
        if (!entry) continue;
        if ((int32_t)(*(const int8_t *)entry) != expected_group) continue;
        const char *nm = *(const char *const *)(entry + 0x8ull);
        if (nm && strcasecmp(nm, target_name) == 0) {
            return (int32_t)id;
        }
    }
    return -1;
}

static float d3_actor_get_base_scale(uintptr_t base, int32_t sno_actor) {
    if (!base || sno_actor <= 0) return -1.0f;
    void *const *grp_ptr = *(void *const *const *)(base + 0x114b778ull);
    if (!grp_ptr || !*grp_ptr) return -1.0f;
    typedef void *(*fn_sno_get_t)(void *, int32_t, int32_t);
    typedef void (*fn_sno_rel_t)(void *, void **);
    typedef float (*fn_tag_f_t)(void *, int32_t);
    fn_sno_get_t sno_get = (fn_sno_get_t)(base + 0x6c3bb0ull);
    fn_sno_rel_t sno_rel = (fn_sno_rel_t)(base + 0x6c3db0ull);
    fn_tag_f_t tag_f = (fn_tag_f_t)(base + 0x75eab0ull);
    void *rec = sno_get(*grp_ptr, sno_actor, 0);
    if (!rec) return -1.0f;
    void *tagmap = *(void *const *)((const uint8_t *)rec + 0x60ull);
    float sc = tagmap ? tag_f(tagmap, 0x10007) : -1.0f;
    sno_rel(*grp_ptr, &rec);
    return sc;
}

static int d3_str_icontains(const char *hay, const char *needle) {
    if (!hay || !needle || !needle[0]) return 0;
    size_t nlen = strlen(needle);
    for (const char *q = hay; *q; q++) {
        if (strncasecmp(q, needle, nlen) == 0) return 1;
    }
    return 0;
}

static void d3_archangel_reload_tuning(int force) { (void)force; }

static _Thread_local int t_d3_archangel_apply_slot = -1;
struct d3_archangel_hero_map {
    int32_t hero_handle;
    int32_t slot;
};
#define D3_ARCHANGEL_MAX_HEROES 16
static struct d3_archangel_hero_map g_d3_archangel_heroes[D3_ARCHANGEL_MAX_HEROES];
static volatile uint32_t g_d3_archangel_hero_cursor = 0;

static void d3_archangel_set_hero_slot(int32_t hero_handle, int32_t slot) {
    if (hero_handle == -1) return;
    for (int i = 0; i < D3_ARCHANGEL_MAX_HEROES; i++) {
        if (g_d3_archangel_heroes[i].hero_handle == hero_handle) {
            g_d3_archangel_heroes[i].slot = slot;
            return;
        }
    }
    if (slot < 0) return;
    uint32_t idx = __atomic_fetch_add(&g_d3_archangel_hero_cursor, 1u, __ATOMIC_RELAXED) % D3_ARCHANGEL_MAX_HEROES;
    g_d3_archangel_heroes[idx].hero_handle = hero_handle;
    g_d3_archangel_heroes[idx].slot = slot;
}

static int d3_archangel_get_hero_slot(int32_t hero_handle) {
    if (hero_handle == -1) return -1;
    for (int i = 0; i < D3_ARCHANGEL_MAX_HEROES; i++) {
        if (g_d3_archangel_heroes[i].hero_handle == hero_handle) {
            return g_d3_archangel_heroes[i].slot;
        }
    }
    return -1;
}

static void d3_archangel_apply_cosmetic_hook(void *hero_ractor, int32_t cos_slot, int32_t gbid, int32_t flag) {
    uintptr_t base = __atomic_load_n(&g_aw_main_base, __ATOMIC_ACQUIRE);
    if (base && cos_slot == 1 && !__atomic_load_n(&g_d3_archangel_ready, __ATOMIC_ACQUIRE)) {
        d3_archangel_ensure_init(base);
    }
    int slot = -1;
    if (__atomic_load_n(&g_d3_archangel_ready, __ATOMIC_ACQUIRE) && cos_slot == 1) {
        for (int i = 0; i < 4; i++) {
            if (g_d3_archangel[i].gbid != -1 && g_d3_archangel[i].gbid == gbid) {
                slot = i;
                break;
            }
        }
        int32_t h = hero_ractor ? *(const int32_t *)hero_ractor : -1;
        d3_archangel_set_hero_slot(h, slot);
        __android_log_print(ANDROID_LOG_INFO, "S2Arm",
                            "01001B300B9BE000 Archangel ApplyCosmetic: hero=%p(0x%08x) cos_slot=%d gbid=0x%08x -> arch_slot=%d",
                            hero_ractor, (uint32_t)h, cos_slot, (uint32_t)gbid, slot);
    }
    int prev = t_d3_archangel_apply_slot;
    t_d3_archangel_apply_slot = slot;
    typedef void (*fn_apply_t)(void *, int32_t, int32_t, int32_t);
    ((fn_apply_t)(base + 0x309fd0ull))(hero_ractor, cos_slot, gbid, flag);
    t_d3_archangel_apply_slot = prev;
}

static int d3_archangel_ensure_init(uintptr_t base) {
    if (__atomic_load_n(&g_d3_archangel_ready, __ATOMIC_ACQUIRE)) return 1;
    if (!base) return 0;
    int expected = 0;
    if (!__atomic_compare_exchange_n(&g_d3_archangel_init_lock, &expected, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        return __atomic_load_n(&g_d3_archangel_ready, __ATOMIC_ACQUIRE);
    }
    if (__atomic_load_n(&g_d3_archangel_ready, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&g_d3_archangel_init_lock, 0, __ATOMIC_RELEASE);
        return 1;
    }

    int all_ok = 1;
    for (int i = 0; i < 4; i++) {
        int32_t sno = d3_sno_find_by_name(base, 1, g_d3_archangel[i].target_actor_name);
        g_d3_archangel[i].target_actor_sno = sno;
        g_d3_archangel[i].active_actor_sno = sno;
        float sc = d3_actor_get_base_scale(base, sno);
        __android_log_print(ANDROID_LOG_INFO, "S2Arm",
                            "01001B300B9BE000 Archangel target[%d] %s -> actor=%s sno=%d baseScale=%.3f",
                            i, g_d3_archangel[i].display_name, g_d3_archangel[i].target_actor_name, sno, sc);
        if (sno <= 0) all_ok = 0;
    }
    if (!all_ok) { __atomic_store_n(&g_d3_archangel_init_lock, 0, __ATOMIC_RELEASE); return 0; }

    const uint8_t *glob = *(const uint8_t *const *)(base + 0x114a840ull);
    if (!glob) { __atomic_store_n(&g_d3_archangel_init_lock, 0, __ATOMIC_RELEASE); return 0; }
    const uint8_t *gb_tbl = *(const uint8_t *const *)(glob + 0x2178ull);
    if (!gb_tbl) { __atomic_store_n(&g_d3_archangel_init_lock, 0, __ATOMIC_RELEASE); return 0; }
    const uint8_t *inner = *(const uint8_t *const *)gb_tbl;
    if (!inner) { __atomic_store_n(&g_d3_archangel_init_lock, 0, __ATOMIC_RELEASE); return 0; }
    inner += 0x100ull;
    uint32_t nbuckets = *(const uint32_t *)inner + 1u;
    const uint8_t *const *buckets = *(const uint8_t *const *const *)(inner + 0x10ull);
    if (!buckets || nbuckets == 0u || nbuckets > 0x20000u) { __atomic_store_n(&g_d3_archangel_init_lock, 0, __ATOMIC_RELEASE); return 0; }

    typedef int32_t (*fn_gb_enum_t)(int32_t);
    typedef uint8_t *(*fn_gb_get_t)(uint32_t *, void *, int *);
    typedef void (*fn_gb_rel_t)(void *);
    fn_gb_enum_t gb_enum = (fn_gb_enum_t)(base + 0x4e5f80ull);
    fn_gb_get_t gb_get = (fn_gb_get_t)(base + 0x6ca860ull);
    fn_gb_rel_t gb_rel = (fn_gb_rel_t)(base + 0x6ca9e0ull);

    int32_t wing_type = gb_enum(0x63);
    if (g_d3_sno_item_flavor <= 0) {
        g_d3_sno_item_flavor = d3_sno_find_by_name(base, 42, "ItemFlavor");
    }

    int32_t icon_angel_sno = -1;
    int32_t icon_imperius_sno = -1;
    int32_t icon_purple_sno = -1;
    int32_t icon_fallback_sno = -1;
    int32_t tpl_legendary_gbid = -1;

    static const char *const slot_item_names[4] = {
        "Art_Test_Wings_1", "Art_Test_Wings_2", "Art_Test_Wings_3", "Art_Test_Wings_4"
    };
    static const char *const tpl_item_names[4] = {
        "Cosmetic_Wings_Blue", "Cosmetic_Wings_Blue", "Cosmetic_Wings_Imperius", "Cosmetic_Wings_Blue"
    };
    static const char *const tpl_actor_stems[4] = {
        "hero_angelWings_", "hero_angelWings_", "hero_angelWings_", "hero_angelWings_"
    };
    int32_t slot_gbids[4] = { -1, -1, -1, -1 };
    int32_t tpl_efg_snos[4] = { -1, -1, -1, -1 };
    int32_t tpl_gbids[4] = { -1, -1, -1, -1 };

    for (uint32_t b = 0; b < nbuckets; b++) {
        for (const uint8_t *node = buckets[b]; node; node = *(const uint8_t *const *)node) {
            int32_t gbid = *(const int32_t *)(node + 0x8ull);
            if (gbid == -1) continue;
            uint32_t key[2] = { 2u, (uint32_t)gbid };
            void *ref[3] = { NULL, NULL, NULL };
            int flag = 1;
            uint8_t *item = gb_get(key, ref, &flag);
            ref[1] = item;
            if (item && *(const int32_t *)(item + 0x1cull) == wing_type) {
                const char *iname = *(const char *const *)(item + 0x8ull);
                int32_t isno = *(const int32_t *)(item + 0x18ull);
                int32_t p2fc = *(const int32_t *)(item + 0x2fcull);

                if (iname && isno > 0) {
                    if (strcmp(iname, "Cosmetic_Wings_Imperius") == 0) {
                        icon_imperius_sno = isno;
                        tpl_legendary_gbid = gbid;
                    } else if (strcmp(iname, "Cosmetic_Wings_Blue") == 0) {
                        icon_angel_sno = isno;
                        if (tpl_legendary_gbid == -1) tpl_legendary_gbid = gbid;
                    } else if (d3_str_icontains(iname, "Cosmic") || d3_str_icontains(iname, "Purple") || d3_str_icontains(iname, "Mercy")) {
                        if (icon_purple_sno <= 0) icon_purple_sno = isno;
                    }
                    if (icon_fallback_sno <= 0 && p2fc > 0) icon_fallback_sno = isno;
                }
                if (iname) {
                    for (int s = 0; s < 4; s++) {
                        if (strcmp(iname, slot_item_names[s]) == 0) slot_gbids[s] = gbid;
                        if (strcmp(iname, tpl_item_names[s]) == 0 && p2fc > 0) {
                            tpl_efg_snos[s] = p2fc;
                            tpl_gbids[s] = gbid;
                        }
                    }
                }
            }
            if (ref[0]) gb_rel(ref);
        }
    }

    if (icon_angel_sno <= 0) icon_angel_sno = icon_fallback_sno;
    if (icon_imperius_sno <= 0) icon_imperius_sno = icon_angel_sno;

    // Fetch Legendary golden template scalar block (+0x20..+0x5c) from Cosmetic_Wings_Imperius
    uint8_t leg_scalars[0x40];
    int32_t leg_quality = 9; // fallback Legendary = 9
    int has_leg_scalars = 0;
    if (tpl_legendary_gbid != -1) {
        uint32_t lkey[2] = { 2u, (uint32_t)tpl_legendary_gbid };
        void *lref[3] = { NULL, NULL, NULL };
        int lflag = 1;
        uint8_t *lrec = gb_get(lkey, lref, &lflag);
        lref[1] = lrec;
        if (lrec) {
            memcpy(leg_scalars, lrec + 0x20ull, sizeof(leg_scalars));
            leg_quality = *(const int32_t *)(lrec + 0x118ull);
            has_leg_scalars = 1;
            __android_log_print(ANDROID_LOG_INFO, "S2Arm",
                                "01001B300B9BE000 Archangel Legendary template: +0x20=0x%08x +0x84=%d +0x118=%d",
                                *(const uint32_t *)(lrec + 0x20ull),
                                *(const int32_t *)(lrec + 0x84ull),
                                leg_quality);
        }
        if (lref[0]) gb_rel(lref);
    }

    int assigned = 0;
    for (int i = 0; i < 4; i++) {
        if (slot_gbids[i] == -1 || tpl_efg_snos[i] <= 0) continue;
        struct d3_archangel_slot *sl = &g_d3_archangel[i];
        sl->gbid = slot_gbids[i];
        snprintf(sl->internal_name, sizeof(sl->internal_name), "%s", slot_item_names[i]);
        sl->power_sno = tpl_efg_snos[i]; // EffectGroup SNO stored at ItemRecord + 0x2fc
        snprintf(sl->template_actor_stem, sizeof(sl->template_actor_stem), "%s", tpl_actor_stems[i]);
        sl->fallback_mode = 0;

        // Patch ItemRecord in-memory:
        //   +0x18: icon Actor SNO
        //   +0x20..+0x5c: Legendary golden quality, flags, sell value, etc. cloned from Cosmetic_Wings_Imperius!
        //   +0x2fc: EffectGroup SNO (Cosmetic_Wings_Blue / Cosmetic_Wings_Imperius)
        {
            int32_t icon_sno = sl->prefer_gold_icon ? icon_imperius_sno : icon_angel_sno;
            uint32_t ikey[2] = { 2u, (uint32_t)sl->gbid };
            void *iref[3] = { NULL, NULL, NULL };
            int iflag = 1;
            uint8_t *irec = gb_get(ikey, iref, &iflag);
            iref[1] = irec;
            if (irec) {
                if (icon_sno > 0) *(int32_t *)(irec + 0x18ull) = icon_sno;
                if (has_leg_scalars) {
                    memcpy(irec + 0x20ull, leg_scalars, sizeof(leg_scalars));
                    *(int32_t *)(irec + 0x118ull) = (leg_quality > 0) ? leg_quality : 9;
                }
                *(int32_t *)(irec + 0x2fcull) = sl->power_sno;
            }
            if (iref[0]) gb_rel(iref);
        }
        __android_log_print(ANDROID_LOG_INFO, "S2Arm",
                            "01001B300B9BE000 Archangel slot[%d] %s: gbid=0x%08x item=%s efg=%d leg=%d -> target=%s(%d)",
                            i, sl->display_name, (uint32_t)sl->gbid, sl->internal_name,
                            sl->power_sno, has_leg_scalars,
                            sl->target_actor_name, sl->target_actor_sno);
        assigned++;
    }

    if (assigned > 0) {
        d3_archangel_reload_tuning(1);
        __atomic_store_n(&g_d3_archangel_ready, 1, __ATOMIC_RELEASE);
    }
    __android_log_print(ANDROID_LOG_INFO, "S2Arm",
                        "01001B300B9BE000 Archangel init done: assigned=%d/4 iconA=%d iconI=%d iconP=%d flavorSno=%d",
                        assigned, icon_angel_sno, icon_imperius_sno, icon_purple_sno, g_d3_sno_item_flavor);
    __atomic_store_n(&g_d3_archangel_init_lock, 0, __ATOMIC_RELEASE);
    return assigned > 0;
}

static void d3_archangel_on_cosmetic_load(void *cosmetic_data) {
    if (!cosmetic_data) return;
    uintptr_t base = __atomic_load_n(&g_aw_main_base, __ATOMIC_ACQUIRE);
    if (!base) return;

    int32_t *gbids = (int32_t *)cosmetic_data;
    uint32_t *count_ptr = (uint32_t *)((uint8_t *)cosmetic_data + 0x800ull);
    uint32_t count = *count_ptr;
    if (count > 0x200u) return;

    d3_archangel_ensure_init(base);

    if (__atomic_load_n(&g_d3_archangel_ready, __ATOMIC_ACQUIRE)) {
        typedef int32_t (*fn_gb_enum_t)(int32_t);
        typedef uint8_t *(*fn_gb_get_t)(uint32_t *, void *, int *);
        typedef void (*fn_gb_rel_t)(void *);
        typedef const char *(*fn_stl_t)(int32_t, const char *, int32_t *);
        int32_t wing_type = ((fn_gb_enum_t)(base + 0x4e5f80ull))(0x63);
        fn_gb_get_t gb_get = (fn_gb_get_t)(base + 0x6ca860ull);
        fn_gb_rel_t gb_rel = (fn_gb_rel_t)(base + 0x6ca9e0ull);
        int32_t stl_items = d3_sno_find_by_name(base, 42, "Items");
        fn_stl_t stl_get = (fn_stl_t)(base + 0x6f1280ull);

        // Pass 1: exact GBID dedup + drop redundant P5_/Console_ duplicate-name wings
        //         (keep the authentic Cosmetic_Wings_* record whenever two GBIDs share a display name)
        char seen_names[96][64];
        int  seen_idx[96];
        int  seen_prio[96];
        int  nseen = 0;
        uint32_t w = 0;

        for (uint32_t j = 0; j < count; j++) {
            int32_t g = gbids[j];
            int skip = 0;
            for (int i = 0; i < 4; i++) {
                if (g_d3_archangel[i].gbid != -1 && g == g_d3_archangel[i].gbid) { skip = 1; break; }
            }
            if (!skip) {
                for (uint32_t k = 0; k < w; k++) {
                    if (gbids[k] == g) { skip = 1; break; }
                }
            }
            if (skip) continue;

            // Check if this is a wing with a duplicate localized display name
            uint32_t key[2] = { 2u, (uint32_t)g };
            void *ref[3] = { NULL, NULL, NULL };
            int flag = 1;
            uint8_t *item = gb_get(key, ref, &flag);
            ref[1] = item;
            int replaced_existing = 0;
            if (item && *(const int32_t *)(item + 0x1cull) == wing_type) {
                const char *iname = *(const char *const *)(item + 0x8ull);
                int32_t p2fc = *(const int32_t *)(item + 0x2fcull);
                int32_t found = 0;
                const char *dname = (stl_items > 0 && iname) ? stl_get(stl_items, iname, &found) : NULL;
                if (dname && dname[0]) {
                    // Priority: prefer authentic non-P5_/non-Console_ wings and unique non-447738 efg
                    int prio = 2;
                    if (iname && (strncasecmp(iname, "P5_", 3) == 0 || strncasecmp(iname, "Console_", 8) == 0)) prio -= 1;
                    if (p2fc == 447738) prio -= 1;

                    int dup = -1;
                    for (int s = 0; s < nseen; s++) {
                        if (strcmp(seen_names[s], dname) == 0) { dup = s; break; }
                    }
                    if (dup >= 0) {
                        if (prio > seen_prio[dup]) {
                            gbids[seen_idx[dup]] = g;
                            seen_prio[dup] = prio;
                        }
                        replaced_existing = 1;
                    } else if (nseen < 96) {
                        snprintf(seen_names[nseen], sizeof(seen_names[nseen]), "%s", dname);
                        seen_idx[nseen] = (int)w;
                        seen_prio[nseen] = prio;
                        nseen++;
                    }
                }
            }
            if (ref[0]) gb_rel(ref);
            if (!replaced_existing) {
                gbids[w++] = g;
            }
        }

        // Prepend our 4 Archangel wings at [0..3] (paired with T8 sort hook at 0x1fc060)
        int32_t front[4];
        uint32_t nfront = 0;
        for (int i = 0; i < 4; i++) {
            if (g_d3_archangel[i].gbid != -1 && g_d3_archangel[i].power_sno > 0) {
                front[nfront++] = g_d3_archangel[i].gbid;
            }
        }
        if (nfront > 0) {
            uint32_t keep = w;
            if (keep + nfront > 0x200u) keep = 0x200u - nfront;
            memmove(gbids + nfront, gbids, keep * sizeof(int32_t));
            for (uint32_t i = 0; i < nfront; i++) gbids[i] = front[i];
            count = keep + nfront;
        } else {
            count = w;
        }
        *count_ptr = count;
        __android_log_print(ANDROID_LOG_INFO, "S2Arm",
                            "01001B300B9BE000 Archangel wardrobe: %u total cosmetics, %d unique normal wings + %u Archangel wings (top-4)",
                            count, nseen, nfront);
    }
}

static int32_t d3_archangel_sort_cmp(const int32_t *a, const int32_t *b) {
    if (!a || !b || !__atomic_load_n(&g_d3_archangel_ready, __ATOMIC_ACQUIRE)) return 2;
    int32_t ga = *a, gb = *b;
    int ra = 100, rb = 100;
    for (int i = 0; i < 4; i++) {
        if (g_d3_archangel[i].gbid != -1) {
            if (ga == g_d3_archangel[i].gbid) ra = i;
            if (gb == g_d3_archangel[i].gbid) rb = i;
        }
    }
    if (ra == rb) return (ra < 4) ? 0 : 2; // both normal -> delegate to native 0x1fc060
    return (ra < rb) ? -1 : 1;
}

static const char *d3_archangel_string_override(int32_t sno_stl, const char *key, int32_t *out_found) {
    if (!key || !key[0]) return NULL;
    if (!__atomic_load_n(&g_d3_archangel_ready, __ATOMIC_ACQUIRE)) {
        if (strncmp(key, "Art_Test_Wings_", 15) == 0) {
            uintptr_t base = __atomic_load_n(&g_aw_main_base, __ATOMIC_ACQUIRE);
            if (base) d3_archangel_ensure_init(base);
        }
        if (!__atomic_load_n(&g_d3_archangel_ready, __ATOMIC_ACQUIRE)) return NULL;
    }
    for (int i = 0; i < 4; i++) {
        if (g_d3_archangel[i].internal_name[0] && strcmp(key, g_d3_archangel[i].internal_name) == 0) {
            if (out_found) *out_found = 1;
            if (g_d3_sno_item_flavor > 0 && sno_stl == g_d3_sno_item_flavor && g_d3_archangel[i].display_desc[0]) {
                return g_d3_archangel[i].display_desc;
            }
            return g_d3_archangel[i].display_name;
        }
    }
    return NULL;
}

static int32_t d3_archangel_power_override(int32_t gbid) {
    // Modern 2.4+ wings use ItemRecord+0x2fc (EffectGroup SNO), NOT GetCosmeticPowerFromGbid!
    // Return -1 so native 0x4f33b0 handles legacy wings untouched.
    (void)gbid;
    return -1;
}

static int d3_archangel_find_tag_slot(void *eff_inst) {
    if (!eff_inst || !__atomic_load_n(&g_d3_archangel_tag_count, __ATOMIC_ACQUIRE)) return -1;
    for (int i = 0; i < D3_ARCHANGEL_MAX_TAGS; i++) {
        if (__atomic_load_n(&g_d3_archangel_tags[i].eff_inst, __ATOMIC_ACQUIRE) == eff_inst) {
            return __atomic_load_n(&g_d3_archangel_tags[i].slot, __ATOMIC_ACQUIRE);
        }
    }
    return -1;
}

static void d3_archangel_record_tag(void *eff_inst, int32_t slot) {
    for (int i = 0; i < D3_ARCHANGEL_MAX_TAGS; i++) {
        if (__atomic_load_n(&g_d3_archangel_tags[i].eff_inst, __ATOMIC_ACQUIRE) == eff_inst) {
            __atomic_store_n(&g_d3_archangel_tags[i].wing_handle, -1, __ATOMIC_RELEASE);
            __atomic_store_n(&g_d3_archangel_tags[i].slot, slot, __ATOMIC_RELEASE);
            return;
        }
    }
    uint32_t idx = __atomic_fetch_add(&g_d3_archangel_tag_cursor, 1u, __ATOMIC_RELAXED) % D3_ARCHANGEL_MAX_TAGS;
    __atomic_store_n(&g_d3_archangel_tags[idx].wing_handle, -1, __ATOMIC_RELEASE);
    __atomic_store_n(&g_d3_archangel_tags[idx].slot, slot, __ATOMIC_RELEASE);
    __atomic_store_n(&g_d3_archangel_tags[idx].eff_inst, eff_inst, __ATOMIC_RELEASE);
    __atomic_store_n(&g_d3_archangel_tag_count, 1, __ATOMIC_RELEASE);
}

static void d3_archangel_set_tag_handle(void *eff_inst, int32_t wing_handle) {
    if (!eff_inst) return;
    for (int i = 0; i < D3_ARCHANGEL_MAX_TAGS; i++) {
        if (__atomic_load_n(&g_d3_archangel_tags[i].eff_inst, __ATOMIC_ACQUIRE) == eff_inst) {
            __atomic_store_n(&g_d3_archangel_tags[i].wing_handle, wing_handle, __ATOMIC_RELEASE);
            return;
        }
    }
}

static void d3_archangel_clear_tag(void *eff_inst) {
    if (!eff_inst) return;
    for (int i = 0; i < D3_ARCHANGEL_MAX_TAGS; i++) {
        if (__atomic_load_n(&g_d3_archangel_tags[i].eff_inst, __ATOMIC_ACQUIRE) == eff_inst) {
            __atomic_store_n(&g_d3_archangel_tags[i].wing_handle, -1, __ATOMIC_RELEASE);
            __atomic_store_n(&g_d3_archangel_tags[i].slot, -1, __ATOMIC_RELEASE);
            __atomic_store_n(&g_d3_archangel_tags[i].eff_inst, NULL, __ATOMIC_RELEASE);
        }
    }
}

static void d3_archangel_on_eg_actor(void *eff_inst, int32_t sno_actor) {
    if (!eff_inst || sno_actor <= 0 || !__atomic_load_n(&g_d3_archangel_ready, __ATOMIC_ACQUIRE)) return;
    uintptr_t base = __atomic_load_n(&g_aw_main_base, __ATOMIC_ACQUIRE);
    const char *aname = d3_sno_get_name_fast(base, 1, sno_actor);
    if (!aname || !aname[0]) return;

    // Identify active Archangel slot from synchronous VisualEquipmentSync (T9) or parent hero handle.
    // Normal Cosmetic_Wings_Blue & Cosmetic_Wings_Imperius have slot == -1 and are NEVER touched!
    int slot = t_d3_archangel_apply_slot;
    if (slot < 0) {
        int32_t ph = *(const int32_t *)((const uint8_t *)eff_inst + 0xbcull);
        slot = d3_archangel_get_hero_slot(ph);
    }
    if (slot >= 0 && slot < 4 && strncmp(aname, "hero_angelWings_", 16) == 0) {
        d3_archangel_reload_tuning(0);
        int32_t target = g_d3_archangel[slot].active_actor_sno;
        if (target > 0) {
            *(int32_t *)((uint8_t *)eff_inst + 0x1b8ull) = target;
            d3_archangel_record_tag(eff_inst, slot);
            __android_log_print(ANDROID_LOG_INFO, "S2Arm",
                                "01001B300B9BE000 Archangel EG swap (native Angel EFG): slot=%d (%s) %s(%d) -> actor=%d scale=%.3f eff=%p",
                                slot, g_d3_archangel[slot].display_name, aname, sno_actor, target,
                                g_d3_archangel[slot].scale, eff_inst);
        }
        return;
    }
    if (__atomic_load_n(&g_d3_archangel_tag_count, __ATOMIC_ACQUIRE)) {
        d3_archangel_clear_tag(eff_inst);
    }
}


static void d3_quat_mul(const float a[4], const float b[4], float out[4]) {
    out[0] = a[3]*b[0] + a[0]*b[3] + a[1]*b[2] - a[2]*b[1];
    out[1] = a[3]*b[1] - a[0]*b[2] + a[1]*b[3] + a[2]*b[0];
    out[2] = a[3]*b[2] + a[0]*b[1] - a[1]*b[0] + a[2]*b[3];
    out[3] = a[3]*b[3] - a[0]*b[0] - a[1]*b[1] - a[2]*b[2];
}

static int d3_quat_valid(const float *q) {
    if (!q) return 0;
    float n2 = q[0]*q[0] + q[1]*q[1] + q[2]*q[2] + q[3]*q[3];
    return isfinite(n2) && n2 > 0.5f && n2 < 2.0f;
}

static void d3_apply_euler_deg(const float q_in[4], float pitch_deg, float yaw_deg, float roll_deg, float q_out[4]) {
    if (pitch_deg == 0.0f && yaw_deg == 0.0f && roll_deg == 0.0f) {
        q_out[0] = q_in[0]; q_out[1] = q_in[1]; q_out[2] = q_in[2]; q_out[3] = q_in[3];
        return;
    }
    const float kDeg = 3.14159265358979323846f / 360.0f;
    float cx = cosf(pitch_deg * kDeg), sx = sinf(pitch_deg * kDeg);
    float cy = cosf(roll_deg * kDeg),  sy = sinf(roll_deg * kDeg);
    float cz = cosf(yaw_deg * kDeg),   sz = sinf(yaw_deg * kDeg);
    float qe[4] = {
        sx*cy*cz - cx*sy*sz,
        cx*sy*cz + sx*cy*sz,
        cx*cy*sz - sx*sy*cz,
        cx*cy*cz + sx*sy*sz
    };
    d3_quat_mul(q_in, qe, q_out);
}

static uint8_t *d3_lookup_ractor(uintptr_t base, int32_t handle) {
    if (!base || handle == -1) return NULL;
    const uint8_t *glob = *(const uint8_t *const *)(base + 0x114a840ull);
    if (!glob) return NULL;
    const uint8_t *cli = *(const uint8_t *const *)(glob + 0x10ull);
    if (!cli) return NULL;
    const uint8_t *cont = *(const uint8_t *const *)(cli + 0xa98ull);
    if (!cont) return NULL;
    uint32_t max_cnt = *(const uint32_t *)(cont + 0x100ull);
    uint32_t idx = (uint32_t)handle & 0xffffu;
    if (idx >= max_cnt) return NULL;
    uint32_t shift = *(const uint32_t *)(cont + 0x168ull);
    uint8_t *const *chunks = *(uint8_t *const *const *)(cont + 0x120ull);
    if (!chunks) return NULL;
    uint8_t *chunk = chunks[idx >> shift];
    if (!chunk) return NULL;
    uint32_t mask = (1u << shift) - 1u;
    uint8_t *ra = chunk + (size_t)(idx & mask) * 0x410ull;
    if (*(const int32_t *)ra != handle) return NULL;
    return ra;
}

static uint8_t *d3_find_parent_hero_ractor(uintptr_t base, void *eff_inst, void *wing_ractor) {
    if (!base || !eff_inst) return NULL;
    int32_t ph = *(const int32_t *)((const uint8_t *)eff_inst + 0xbcull);
    if (ph != -1) {
        uint8_t *p = d3_lookup_ractor(base, ph);
        if (p && p != (uint8_t *)wing_ractor) return p;
    }
    if (wing_ractor) {
        typedef int32_t (*fn_root_t)(int32_t, int32_t, int32_t);
        fn_root_t get_root = (fn_root_t)(base + 0x307430ull);
        int32_t wh = *(const int32_t *)wing_ractor;
        int32_t rh = get_root(wh, 0, 1);
        if (rh != -1 && rh != wh) {
            uint8_t *p = d3_lookup_ractor(base, rh);
            if (p && p != (uint8_t *)wing_ractor) return p;
        }
        if (ph != -1) {
            int32_t rh2 = get_root(ph, 1, 0);
            if (rh2 != -1 && rh2 != wh) {
                uint8_t *p = d3_lookup_ractor(base, rh2);
                if (p && p != (uint8_t *)wing_ractor) return p;
            }
        }
    }
    return NULL;
}

// Query 01001B300B9BE000 native Spine/Wings hardpoint transform via AttachmentGetWorldTransform (0x485c0).
// Returns 1 and writes hp_xform[7] = { quat[4], pos[3] } when eff_inst->attachment (+0xb8) is active.
static int d3_archangel_get_native_hardpoint(uintptr_t base, void *eff_inst, const uint8_t *hero, float hp_xform[7]) {
    if (!base || !eff_inst || !hero) return 0;
    typedef int32_t (*fn_is_att_t)(const void *);
    typedef void (*fn_get_att_t)(const void *, float *);
    const void *att = (const uint8_t *)eff_inst + 0xb8ull;
    if (!((fn_is_att_t)(base + 0x48440ull))(att)) return 0;
    float xf[8] = { 0, 0, 0, 1, 0, 0, 0, 0 };
    ((fn_get_att_t)(base + 0x485c0ull))(att, xf);
    const float *hpos = (const float *)(hero + 0x30ull);
    float ddx = xf[4] - hpos[0];
    float ddy = xf[5] - hpos[1];
    float ddz = xf[6] - hpos[2];
    if (!isfinite(ddx) || !isfinite(ddy) || !isfinite(ddz)) return 0;
    if (ddx*ddx + ddy*ddy + ddz*ddz > 144.0f) return 0; // guard > 12 ft bogus hardpoint
    for (int i = 0; i < 7; i++) hp_xform[i] = xf[i];
    return 1;
}

// Compute native-hardpoint-anchored world position and orientation:
// - Anchor: hero exact Spine/Wings hardpoint world pos from 0x485c0 (100% identical to native native wings
//   across all 7 classes, breathing, running lean, Strafe, Inventory 3D preview & Character Select!)
// - Orientation: exact Spine-bone quaternion (quat_in / hp_xform[0..3])
// - Mesh-origin compensation: horizontal (dx, dy) rotated by yaw-only facing + vertical dz along world +Z
//   (guarantees ZERO pendulum swing during 40-deg forward run lean!)
static int d3_archangel_compute_snap(uintptr_t base, const struct d3_archangel_slot *sl, void *eff_inst,
                                     const uint8_t *hero, const float *q_spine_in,
                                     float out_pos[3], float out_q[4], float out_hp[3], int *out_has_hp) {
    if (out_has_hp) *out_has_hp = 0;
    if (!sl || !hero || !sl->snap_mode) return 0;
    const float *hpos = (const float *)(hero + 0x30ull);
    const float *hq   = (const float *)(hero + 0x20ull);
    float hsc = *(const float *)(hero + 0x3c0ull);
    if (!isfinite(hsc) || hsc < 0.2f || hsc > 5.0f) hsc = 1.0f;

    float hp[7];
    int has_hp = d3_archangel_get_native_hardpoint(base, eff_inst, hero, hp);
    if (out_has_hp) *out_has_hp = has_hp;
    if (out_hp && has_hp) { out_hp[0] = hp[4]; out_hp[1] = hp[5]; out_hp[2] = hp[6]; }

    const float *q_base = hq;
    if (sl->snap_mode == 1) {
        if (d3_quat_valid(q_spine_in)) q_base = q_spine_in;
        else if (has_hp && d3_quat_valid(hp)) q_base = hp;
    }

    // Horizontal forward (+X) & left (+Y) basis from q_base projected onto XY plane (ZERO pitch pendulum!)
    float fx = 1.0f - 2.0f * (q_base[1]*q_base[1] + q_base[2]*q_base[2]);
    float fy = 2.0f * (q_base[0]*q_base[1] + q_base[3]*q_base[2]);
    float flen = sqrtf(fx*fx + fy*fy);
    if (flen > 1e-4f) { fx /= flen; fy /= flen; } else { fx = 1.0f; fy = 0.0f; }
    float lx = -fy, ly = fx;

    float ax, ay, az;
    if (has_hp) {
        ax = hp[4]; ay = hp[5]; az = hp[6];
    } else {
        // Fallback if hardpoint unavailable: shoulder height ~4.4 * hsc above hero feet
        ax = hpos[0]; ay = hpos[1]; az = hpos[2] + 4.40f * hsc;
    }

    out_pos[0] = ax + (sl->dx * fx + sl->dy * lx) * hsc;
    out_pos[1] = ay + (sl->dx * fy + sl->dy * ly) * hsc;
    out_pos[2] = az + sl->dz * hsc;
    d3_apply_euler_deg(q_base, sl->pitch_deg, sl->yaw_deg, sl->roll_deg, out_q);
    return 1;
}

static int d3_archangel_strip_ragdoll(uintptr_t base, uint8_t *ra) {
    if (!base || !ra) return 0;
    int stripped = 0;
    if (*(void **)(ra + 0x1e8ull) != NULL) {
        typedef void (*fn_rm_phys_t)(void *);
        ((fn_rm_phys_t)(base + 0x2fa170ull))(ra);
        *(void **)(ra + 0x1e8ull) = NULL;
        stripped |= 1;
    }
    uint8_t *panim = *(uint8_t **)(ra + 0x148ull);
    if (panim) {
        uint8_t *prag = *(uint8_t **)(panim + 0x180ull);
        if (prag) {
            // Exact native ~Ragdoll() + operator delete sequence from 0x2ee950..0x2ee974:
            // frees ragdoll physics while keeping pAnimData (+0x148) playing full wing animations!
            uintptr_t *vtable = *(uintptr_t **)prag;
            ptrdiff_t top_off = *(const ptrdiff_t *)((const uint8_t *)vtable - 0x10);
            typedef void (*fn_dtor_t)(void *);
            typedef void (*fn_del_t)(void *);
            ((fn_dtor_t)(vtable[0]))(prag);
            ((fn_del_t)(base + 0xa37180ull))(prag + top_off);
            *(void **)(panim + 0x180ull) = NULL;
            stripped |= 2;
        }
    }
    return stripped;
}

static int32_t d3_archangel_ractor_create_hook(int32_t sno_actor, void *xform, int32_t flags, int32_t eg_sno, int32_t a4, void *eff_inst, float scale, float s1) {
    uintptr_t base = __atomic_load_n(&g_aw_main_base, __ATOMIC_ACQUIRE);
    int slot = d3_archangel_find_tag_slot(eff_inst);
    void *actor_grp = NULL;
    void *actor_rec = NULL;
    int32_t orig_phys = -1;
    int patched_phys = 0;

    if (slot >= 0 && slot < 4 && sno_actor != g_d3_archangel[slot].active_actor_sno) {
        d3_archangel_clear_tag(eff_inst);
        slot = -1;
    }
    if (slot >= 0 && slot < 4) {
        d3_archangel_reload_tuning(0);
        const struct d3_archangel_slot *sl = &g_d3_archangel[slot];
        // One-time native scale. The caller (0x10c3f0..0x10c540) builds the attach block on its
        // stack at xform+0x50 and copies it into RActor+0x128 after this call. The engine derives
        // the per-frame attach scale from block+0x18 (actor scale tag) * EFG item scale * hero size,
        // so scaling +0x18 and +0xd4 once here keeps the wing proportional on every class with no
        // per-frame hook. Guard: block+0xd4 must equal the scale argument (same stack frame).
        if (xform && sl->scale > 0.f) {
            float *blk = (float *)((uint8_t *)xform + 0x50ull);
            float *s18 = (float *)((uint8_t *)blk + 0x18ull), *sd4 = (float *)((uint8_t *)blk + 0xd4ull);
            if (*sd4 == scale) {
                *s18 *= sl->scale;
                *sd4 *= sl->scale;
                scale = *sd4;
                // One-time native mount offset. The Angel EFG stores the wing's local mount offset at
                // block+0x64 (positive = back) / +0x68 (sideways) / +0x6c (positive = down), with copies
                // at +0x7c..0x84; the engine re-applies it every frame. It is authored for the root of
                // hero_angelWings_model (model space x=-1.42 z=-0.25, native final scale 1.535). Other
                // models / scales move that root, so shift it back onto the same point of the back:
                //   dx = (root.x*S + 1.42*1.535)/S,  dz = (root.z*S + 0.25*1.535)/S
                //   Hope is seated deeper than the formula gives: its ribbons start at the back face of the
                //   root, so dx is tuned until the inner ribbons sit as deep in the back as Tyrael's.
                //   roots: Hope (-0.45, 0.30) bind pose, Fate (-0.60, 2.00), hero/Imperius (-1.42, -0.25)
                float *o64 = (float *)((uint8_t *)blk + 0x64ull), *o6c = (float *)((uint8_t *)blk + 0x6cull);
                float *o7c = (float *)((uint8_t *)blk + 0x7cull), *o84 = (float *)((uint8_t *)blk + 0x84ull);
                if (isfinite(*o64) && isfinite(*o6c) && fabsf(*o64 - *o7c) < 1e-3f && fabsf(*o6c - *o84) < 1e-3f) {
                    *o64 += sl->dx * scale; *o7c += sl->dx * scale;
                    *o6c += sl->dz * scale; *o84 += sl->dz * scale;
                } else {
                    __android_log_print(ANDROID_LOG_WARN, "S2Arm", "01001B300B9BE000 Archangel slot=%d mount offset block mismatch, offset left native", slot);
                }
            } else {
                __android_log_print(ANDROID_LOG_WARN, "S2Arm", "01001B300B9BE000 Archangel slot=%d attach block mismatch, scale left native", slot);
            }
        }

        // Frame-0 snap so wings spawn directly on the shoulder blades (zero 1-frame pop/blink)
        if (sl->snap_mode && xform) {
            uint8_t *hero = d3_find_parent_hero_ractor(base, eff_inst, NULL);
            float *xf = (float *)xform;
            float spos[3], sq[4];
            if (hero && d3_archangel_compute_snap(base, sl, eff_inst, hero, xf, spos, sq, NULL, NULL)) {
                xf[0] = sq[0]; xf[1] = sq[1]; xf[2] = sq[2]; xf[3] = sq[3];
                xf[4] = spos[0]; xf[5] = spos[1]; xf[6] = spos[2];
            }
        }

        // Temporarily clear Appearance->flags bit 2 (HAS_RAGDOLL @ 0x2ee990) during RActorCreate
        // so Hope & Fate keep their full AnimSet wing animations WITHOUT creating a ragdoll that
        // blocks RActorSetPosition (0x306600)! Restored immediately after RActorCreate.
        void *const *act_grp_p = *(void *const *const *)(base + 0x114b778ull);
        void *const *app_grp_p = *(void *const *const *)(base + 0x114a860ull);
        if (act_grp_p && *act_grp_p && app_grp_p && *app_grp_p) {
            typedef void *(*fn_sno_get_t)(void *, int32_t, int32_t);
            typedef void (*fn_sno_rel_t)(void *, void **);
            fn_sno_get_t sno_get = (fn_sno_get_t)(base + 0x6c3bb0ull);
            fn_sno_rel_t sno_rel = (fn_sno_rel_t)(base + 0x6c3db0ull);
            void *arec = sno_get(*act_grp_p, sno_actor, 0);
            if (arec) {
                int32_t app_sno = *(const int32_t *)((const uint8_t *)arec + 0x14ull);
                sno_rel(*act_grp_p, &arec);
                if (app_sno > 0) {
                    actor_grp = *app_grp_p;
                    actor_rec = sno_get(actor_grp, app_sno, 0);
                    if (actor_rec) {
                        uint8_t *fl = (uint8_t *)actor_rec + 0x10ull;
                        if (*fl & 0x04u) {
                            orig_phys = (int32_t)(*fl);
                            *fl = (uint8_t)(*fl & ~0x04u);
                            patched_phys = 1;
                        }
                    }
                }
            }
        }
    }

    // Create-scoped Actor data swap for our wing instance only, restored right after RActorCreate:
    //   +0xfc ragdoll SNO -> -1, exactly like native's own *_noRagdoll wing actors, so the wing
    //         stays a plain attached actor and follows the hero natively;
    //   +0x68 AnimSet: Hope (Auriel)'s own idle is one static key that only poses the left wing, and
    //         the engine does not draw the rig without any AnimSet. Slot 0 therefore uses the static
    //         cos_wings_Shiva_Beads set: none of its bones exist in the wing rig, so the wing stays in
    //         its symmetric bind pose with both roots on the spine. Never use Fate's set here: it
    //         carries Fate's joint positions and pushes Hope's wings apart.
    void *swap_ar = NULL;
    int32_t swap_fc = 0, swap_68 = 0;
    void *const *swap_grp = *(void *const *const *)(base + 0x114b778ull);
    if (slot >= 0 && slot < 4 && swap_grp && *swap_grp) {
        typedef void *(*fn_sno_get_t)(void *, int32_t, int32_t);
        swap_ar = ((fn_sno_get_t)(base + 0x6c3bb0ull))(*swap_grp, sno_actor, 0);
        if (swap_ar) {
            swap_fc = *(int32_t *)((uint8_t *)swap_ar + 0xfcull);
            swap_68 = *(int32_t *)((uint8_t *)swap_ar + 0x68ull);
            *(int32_t *)((uint8_t *)swap_ar + 0xfcull) = -1;
            if (slot == 0) *(int32_t *)((uint8_t *)swap_ar + 0x68ull) = 443696; // cos_wings_Shiva_Beads AnimSet
        }
    }

    typedef int32_t (*fn_create_t)(int32_t, void *, int32_t, int32_t, int32_t, float, float);
    int32_t handle = ((fn_create_t)(base + 0x2ff350ull))(sno_actor, xform, flags, eg_sno, a4, scale, s1);

    if (swap_ar) {
        typedef void (*fn_sno_rel_t)(void *, void **);
        *(int32_t *)((uint8_t *)swap_ar + 0xfcull) = swap_fc;
        *(int32_t *)((uint8_t *)swap_ar + 0x68ull) = swap_68;
        ((fn_sno_rel_t)(base + 0x6c3db0ull))(*swap_grp, &swap_ar);
    }

    if (actor_rec) {
        if (patched_phys) {
            *((uint8_t *)actor_rec + 0x10ull) = (uint8_t)orig_phys;
        }
        typedef void (*fn_sno_rel_t)(void *, void **);
        ((fn_sno_rel_t)(base + 0x6c3db0ull))(actor_grp, &actor_rec);
    }

    if (slot >= 0 && slot < 4) {
        d3_archangel_set_tag_handle(eff_inst, handle);
        uint8_t *ra = d3_lookup_ractor(base, handle);
        int removed_body = d3_archangel_strip_ragdoll(base, ra);
        __android_log_print(ANDROID_LOG_INFO, "S2Arm",
                            "01001B300B9BE000 Archangel RActorCreate: slot=%d (%s) sno=%d handle=0x%08x scale=%.3f appNoRag=%d strip=%d",
                            slot, g_d3_archangel[slot].display_name, sno_actor, (uint32_t)handle, scale, patched_phys, removed_body);
    }
    return handle;
}


static int32_t d3_archangel_is_gbid(int32_t gbid) {
    if (!__atomic_load_n(&g_d3_archangel_ready, __ATOMIC_ACQUIRE)) {
        uintptr_t base = __atomic_load_n(&g_aw_main_base, __ATOMIC_ACQUIRE);
        if (base) d3_archangel_ensure_init(base);
    }
    for (int i = 0; i < 4; i++) {
        if (g_d3_archangel[i].gbid != -1 && g_d3_archangel[i].gbid == gbid) return 1;
    }
    return 0;
}

static void s2a_01001b300b9be000_apply_archangel_wings(const char *what, uint8_t *base, uint64_t image_len) {
    // Opt-in via S2A_01001B300B9BE000_ARCHANGEL_WINGS=1 (default off so vanilla builds are untouched).
    const char *env = getenv("S2A_01001B300B9BE000_ARCHANGEL_WINGS");
    if (!env || env[0] != '1' || env[1] != '\0') return;
    if (!base || image_len <= 0xc73000ull) return;

    // Exact build-ID anchor check (01001B300B9BE000 v2.7.7.92380 main, buildId 2607a74f5df7754cc0357b5df7e49693).
    const uint32_t *wg_ep   = (const uint32_t *)(base + 0x4b1098ull);
    const uint32_t *rm_cosm = (const uint32_t *)(base + 0x4acb90ull);
    const uint32_t *h_stl_c = (const uint32_t *)(base + 0x6f1280ull);
    const uint32_t *h_pow_c = (const uint32_t *)(base + 0x4f33b0ull);
    const uint32_t *h_eg_c  = (const uint32_t *)(base + 0x106348ull);
    const uint32_t *h_cr_c  = (const uint32_t *)(base + 0x10c498ull);
    const uint32_t *h_srt_c = (const uint32_t *)(base + 0x1fc060ull);
    const uint32_t *h_app_c = (const uint32_t *)(base + 0x0d8460ull);
    if (wg_ep[0] != 0xa9417bfdu || wg_ep[1] != 0xa8c24ff4u || wg_ep[2] != 0xd65f03c0u ||
        rm_cosm[0] != 0xf81d0ff5u || rm_cosm[1] != 0xa9014ff4u ||
        rm_cosm[2] != 0xa9027bfdu || rm_cosm[3] != 0x910083fdu ||
        *h_stl_c != 0xd10203ffu || *h_pow_c != 0xd10103ffu || *h_eg_c != 0xb9000109u ||
        *h_cr_c != 0x9407cbaeu || *h_srt_c != 0xd10203ffu || *h_app_c != 0x9408c6dcu) {
        fprintf(stderr, "[s2a] 【红】01001B300B9BE000 翅膀 Mod 已开（S2A_01001B300B9BE000_ARCHANGEL_WINGS=1），%s 的 8 处锚点指令与 2.7.7.92380 主程序对不上，整组没装\n", what ? what : "main");
        return;
    }

    const uint64_t aw_cave_off = 0x1adfda0ull;
    const uint64_t up16_sz = (image_len + 0x3fffull) & ~0x3fffull;
    uint32_t *acave = (uint32_t *)(base + aw_cave_off);
    int cave_ok = image_len <= aw_cave_off && up16_sz >= aw_cave_off + 0x1b8ull;
    for (int i = 0; cave_ok && i < (0x1b8 / 4); i++) cave_ok = acave[i] == 0;
    if (!cave_ok) {
        fprintf(stderr, "[s2a] 【红】01001B300B9BE000 翅膀 Mod 已开，锚点对上但尾页空洞 0x1adfda0..0x1adff58 不在映像尾页或不是全零（镜像长 %#llx），整组没装\n",
                (unsigned long long)image_len);
        return;
    }

    __atomic_store_n(&g_aw_main_base, (uintptr_t)base, __ATOMIC_RELEASE);

    uint32_t tr[0x1b8 / 4];
    memset(tr, 0, sizeof(tr));

    // T1 @ +0x00 (0x1adfda0): CosmeticItemData::LoadFromProto epilogue (0x4b1098)
    tr[0] = 0xaa1303e0u; tr[1] = 0x580000b0u; tr[2] = 0xd63f0200u;
    tr[3] = 0xa9417bfdu; tr[4] = 0xa8c24ff4u; tr[5] = 0xd65f03c0u;
    uint64_t fn1 = (uint64_t)(uintptr_t)&d3_archangel_on_cosmetic_load;
    tr[6] = (uint32_t)(fn1 & 0xffffffffull); tr[7] = (uint32_t)(fn1 >> 32);

    // T2 @ +0x20 (0x1adfdc0): StringListLookup_Impl (0x6f1280)
    tr[8]  = 0xa9bd7bfdu; tr[9]  = 0xa90107e0u; tr[10] = 0xf90013e2u;
    tr[11] = 0x58000170u; tr[12] = 0xd63f0200u; tr[13] = 0xb50000e0u;
    tr[14] = 0xa94107e0u; tr[15] = 0xf94013e2u; tr[16] = 0xa8c37bfdu;
    tr[17] = 0xd10203ffu; tr[18] = 0x17b04527u;   // b 0x6f1284（原入口 +4）；0x17b0451f 落到 0x6f1264 的 bl 0x6f1280，不命中的查表会无限递归 tr[19] = 0xd503201fu;
    tr[20] = 0xa8c37bfdu; tr[21] = 0xd65f03c0u;
    uint64_t fn2 = (uint64_t)(uintptr_t)&d3_archangel_string_override;
    tr[22] = (uint32_t)(fn2 & 0xffffffffull); tr[23] = (uint32_t)(fn2 >> 32);

    // T3 @ +0x60 (0x1adfe00): GetCosmeticPowerFromGbid (0x4f33b0)
    tr[24] = 0xa9be7bfdu; tr[25] = 0xf9000be0u; tr[26] = 0x58000150u;
    tr[27] = 0xd63f0200u; tr[28] = 0x3100041fu; tr[29] = 0x540000a1u;
    tr[30] = 0xf9400be0u; tr[31] = 0xa8c27bfdu;
    tr[32] = 0xd10103ffu; tr[33] = 0x17a84d64u; tr[34] = 0xa8c27bfdu; tr[35] = 0xd65f03c0u;
    uint64_t fn3 = (uint64_t)(uintptr_t)&d3_archangel_power_override;
    tr[36] = (uint32_t)(fn3 & 0xffffffffull); tr[37] = (uint32_t)(fn3 >> 32);

    // T4 @ +0xa0 (0x1adfe40): CreateEffectGroup snoActor store (0x106348)
    tr[40] = 0xb9000109u; tr[41] = 0xa9bf7bfdu; tr[42] = 0xd106e100u; tr[43] = 0x2a0903e1u;
    tr[44] = 0x58000090u; tr[45] = 0xd63f0200u; tr[46] = 0xa8c17bfdu; tr[47] = 0xd65f03c0u;
    uint64_t fn4 = (uint64_t)(uintptr_t)&d3_archangel_on_eg_actor;
    tr[48] = (uint32_t)(fn4 & 0xffffffffull); tr[49] = (uint32_t)(fn4 >> 32);

    // T7 @ +0x110 (0x1adfeb0): SpawnAttachedActor RActorCreate (0x10c498)
    tr[68] = 0xaa1303e5u; tr[69] = 0x58000070u; tr[70] = 0xd61f0200u; tr[71] = 0xd503201fu;
    uint64_t fn7 = (uint64_t)(uintptr_t)&d3_archangel_ractor_create_hook;
    tr[72] = (uint32_t)(fn7 & 0xffffffffull); tr[73] = (uint32_t)(fn7 >> 32);

    // T8 @ +0x130 (0x1adfed0): Wardrobe Wing Sort Comparator (0x1fc060)
    tr[76] = 0xa9be7bfdu; tr[77] = 0xa90107e0u; tr[78] = 0x58000150u; tr[79] = 0xd63f0200u;
    tr[80] = 0x7100081fu; tr[81] = 0x540000a1u; tr[82] = 0xa94107e0u; tr[83] = 0xa8c27bfdu;
    tr[84] = 0xd10203ffu; tr[85] = 0x179c705cu; tr[86] = 0xa8c27bfdu; tr[87] = 0xd65f03c0u;
    uint64_t fn8 = (uint64_t)(uintptr_t)&d3_archangel_sort_cmp;
    tr[88] = (uint32_t)(fn8 & 0xffffffffull); tr[89] = (uint32_t)(fn8 >> 32);

    // T9 @ +0x170 (0x1adff10): VisualEquipmentSync wings apply (0x0d8460)
    tr[92] = 0x58000050u; tr[93] = 0xd61f0200u;
    uint64_t fn9 = (uint64_t)(uintptr_t)&d3_archangel_apply_cosmetic_hook;
    tr[94] = (uint32_t)(fn9 & 0xffffffffull); tr[95] = (uint32_t)(fn9 >> 32);

    // T0 @ +0x180 (0x1adff20): RemoveCosmeticAndUnequip (0x4acb90) — preserve only our 4 wing GBIDs on EnterGame
    tr[96]  = 0xa9be7bfdu; // stp x29, x30, [sp, #-0x20]!
    tr[97]  = 0xa90107e0u; // stp x0, x1, [sp, #0x10]
    tr[98]  = 0x2a0103e0u; // mov w0, w1
    tr[99]  = 0x58000130u; // ldr x16, .+0x24 (tr[108..109])
    tr[100] = 0xd63f0200u; // blr x16 -> d3_archangel_is_gbid(gbid)
    tr[101] = 0x350000a0u; // cbnz w0, +0x14 (tr[106])
    tr[102] = 0xa94107e0u; // ldp x0, x1, [sp, #0x10]
    tr[103] = 0xa8c27bfdu; // ldp x29, x30, [sp], #0x20
    tr[104] = 0xf81d0ff5u; // str x21, [sp, #-0x30]! (orig 0x4acb90)
    tr[105] = 0x17a73314u; // b 0x4acb94
    tr[106] = 0xa8c27bfdu; // ldp x29, x30, [sp], #0x20
    tr[107] = 0xd65f03c0u; // ret
    uint64_t fn0 = (uint64_t)(uintptr_t)&d3_archangel_is_gbid;
    tr[108] = (uint32_t)(fn0 & 0xffffffffull); tr[109] = (uint32_t)(fn0 >> 32);

    memcpy(acave, tr, sizeof(tr));
    *(uint32_t *)(base + 0x4b1098ull) = 0x1458bb42u; // 0x4b1098: b  0x1adfda0
    *(uint32_t *)(base + 0x6f1280ull) = 0x144fbad0u; // 0x6f1280: b  0x1adfdc0
    *(uint32_t *)(base + 0x4f33b0ull) = 0x1457b294u; // 0x4f33b0: b  0x1adfe00
    *(uint32_t *)(base + 0x106348ull) = 0x946766beu; // 0x106348: bl 0x1adfe40
    *(uint32_t *)(base + 0x10c498ull) = 0x94674e86u; // 0x10c498: bl 0x1adfeb0
    *(uint32_t *)(base + 0x1fc060ull) = 0x14638f9cu; // 0x1fc060: b  0x1adfed0
    *(uint32_t *)(base + 0x0d8460ull) = 0x94681eacu; // 0x0d8460: bl 0x1adff10
    *(uint32_t *)(base + 0x4acb90ull) = 0x1458cce4u; // 0x4acb90: b  0x1adff20

    fprintf(stderr, "[s2a] 01001B300B9BE000 archangel wings mod (%s): 4 native-mount wings hooked (8 spawn-time hooks, cave=0x1adfda0)\n",
            what ? what : "main");
    __android_log_print(ANDROID_LOG_INFO, "S2Arm",
                        "01001B300B9BE000 archangel wings mod (%s): 4 native-mount wings hooked (8 spawn-time hooks, cave=0x1adfda0)",
                        what ? what : "main");
}
#endif
#endif
