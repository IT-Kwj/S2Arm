// Draw through the existing replay/backend fixture. Probe only the prepared slots.
#define nvn_gpu_set_vbuf real_set_vbuf
#define nvn_gpu_view_create_buf real_create_buf
#define main replay_main
#include "t_nvn_replay.c"
#undef main
#undef nvn_gpu_view_create_buf
#undef nvn_gpu_set_vbuf

static unsigned sent[32], nsent;
static uint64_t offsets[32];
void nvn_gpu_set_vbuf(nvn_gpu_cmd c, uint32_t st, nvn_gpu_buf b, uint64_t off) {
    if (nsent < 32) { sent[nsent] = st; offsets[nsent++] = off; }
    real_set_vbuf(c, st, b, off);
}

static unsigned scaled, probes, decoded;
uint32_t nvn_vk_vattr_scaled_ok_mask(void) { return scaled; }
int nvn_vattr_must_cpu_decode(uint32_t fmt) { probes++; return fmt == NVN_FORMAT_RGBA8 && !scaled; }
int nvn_vattr_cpu_decode(uint32_t fmt, const uint8_t *src, float out[4]) {
    if (fmt != NVN_FORMAT_RGBA8) return 0;
    decoded++;
    for (int i = 0; i < 4; i++) out[i] = src[i];
    return 4;
}

int test_park;
static struct nvn_gpu_tex_s poison_tex;
static struct nvn_gpu_view_s poison_view = {.of = &poison_tex};
nvn_gpu_view test_poison_view(void) { return &poison_view; }
static int nreads;
static rp_pass_read reads[8];
void test_reads(const rp_pass_read *rd, int n) {
    nreads = n;
    if (n <= 8) memcpy(reads, rd, sizeof *rd * n);
}
void test_poison_buffers(void);
int test_unused_slots(void);

static int created[8], ncreated, fail_second;
nvn_gpu_rc nvn_gpu_view_create_buf(nvn_gpu_buf b, uint64_t off, uint64_t bytes, uint32_t fmt, nvn_gpu_view *out, nvn_gpu_err *err) {
    if (fail_second && ncreated == 1) { *out = NULL; return (nvn_gpu_rc){NVN_GPU_E_UNSUPPORTED}; }
    nvn_gpu_rc rc = real_create_buf(b, off, bytes, fmt, out, err);
    if (*out && ncreated < 8) created[ncreated++] = (*out)->rid;
    return rc;
}

unsigned test_draw_prep_uboa_count(void);
unsigned test_draw_prep_indirect_clears(void);
int test_draw_prep_overflow_slots(void);

static void require_prep(int ok, const char *case_name) {
    if (!ok) printf("RED %s\n", case_name);
    CHECK(ok);
}

static void prep_submit(stream *s) {
    q_draw(s); end(s); submit1(s); fake_complete(NVN_GPU_DONE_OK);
}

static void prep_expect_empty(void) {
    stream s = {0}; q_env(&s);
    const int before = g_gdraws;
    prep_submit(&s);
    require_prep(g_gdraws == before + 1 && test_draw_prep_uboa_count() == 0, "empty-preparation");
}

static void prep_push(stream *s, uint64_t target) {
    p_push_const *pc = put(s, OP_PUSH_CONST, sizeof *pc + 12);
    pc->compute = 0; pc->slot = 0; pc->offset = 0; pc->size = 12;
    const uint64_t addr = target - 0x1000;
    const uint32_t bytes = 32;
    memcpy(pc + 1, &addr, sizeof addr);
    memcpy((uint8_t *)(pc + 1) + sizeof addr, &bytes, sizeof bytes);
}

static void prep_indirect(void) {
    pass_fresh(); g_arena_used = 0; g_resolve_rc = 0;
    memset(g_pmem, 0, sizeof g_pmem);
    nvn_be_pool_add(g_pmem, sizeof g_pmem);
    const uint64_t base = (uintptr_t)g_pmem, ptr = base + PG + 64 - 0x1000;
    memcpy(g_pmem + 3 * PG + 8, &ptr, sizeof ptr);
    stream s = {0}; q_env(&s);
    g_fprog.nent[1] = 2;
    g_fprog.ent[1][0] = (nvn_gpu_layout_ent){.cls = NVN_GPU_RES_SSBO, .src_kind = NVN_RB_UBOA, .src_off = 8, .access = NVN_GPU_ACC_R, .count = 1};
    g_fprog.ent[1][1] = (nvn_gpu_layout_ent){.cls = NVN_GPU_RES_SSBO, .src_kind = NVN_RB_SBUFQ, .access = NVN_GPU_ACC_R, .count = 1};
    p_bind_buf *ub = put(&s, OP_BIND_UBO, sizeof *ub);
    *ub = (p_bind_buf){.stage = 1, .index = 0, .addr = base + 3 * PG, .size = 32};
    prep_push(&s, base + PG + 128);
    const int before = g_gdraws;
    prep_submit(&s);
    require_prep(g_gdraws == before + 1 && test_draw_prep_uboa_count() == 2 &&
                 g_nfb[1] == 2 && g_fb[1][0].u.b.off == PG + 64 &&
                 g_fb[1][1].u.b.off == PG + 128 && g_fb[1][1].u.b.len == 32, "prepare-uboa-sbufq");
    prep_expect_empty();
    const unsigned clears = test_draw_prep_indirect_clears();
    prep_expect_empty();
    const unsigned extra_clears = test_draw_prep_indirect_clears() - clears;
    printf("empty draw indirect state clears=%u (expect 0)\n", extra_clears);
    require_prep(extra_clears == 0, "empty-no-indirect-clear");
    nvn_be_pool_del(g_pmem);
    pass_fresh();
}

static void prep_overflow(void) {
    pass_fresh(); g_arena_used = 0; g_resolve_rc = 0; g_pg_tracked = 1;
    memset(g_pmem, 0, sizeof g_pmem);
    nvn_be_pool_add(g_pmem, sizeof g_pmem);
    const uint64_t base = (uintptr_t)g_pmem;
    uint64_t key = 0;
    CHECK(rp_buf_gpu_write_note(base + PG, 64, &key) != 0);
    stream s = {0}; q_env(&s);
    for (int i = 0; i < RP_PROG_ENT_MAX; i++) {
        g_fprog.ent[0][i] = (nvn_gpu_layout_ent){.cls = NVN_GPU_RES_SSBO, .src_kind = NVN_RB_SBUFP, .access = NVN_GPU_ACC_R, .count = 1};
        g_fprog.ent[1][i] = (nvn_gpu_layout_ent){.cls = NVN_GPU_RES_UBO, .src_kind = NVN_RB_CBUF, .access = NVN_GPU_ACC_R, .count = 1};
    }
    g_fprog.nent[0] = g_fprog.nent[1] = RP_PROG_ENT_MAX;
    rp_prog_read_mask_update(&g_fprog);
    p_bind_buf *sb = put(&s, OP_BIND_SSBO, sizeof *sb);
    *sb = (p_bind_buf){.stage = 0, .index = 0, .addr = base + 2 * PG, .size = 64};
    p_bind_buf *ub = put(&s, OP_BIND_UBO, sizeof *ub);
    *ub = (p_bind_buf){.stage = 1, .index = 0, .addr = base + PG, .size = 64};
    const int before = g_gdraws;
    prep_submit(&s);
    require_prep(g_gdraws == before + 1 && test_draw_prep_overflow_slots() == 3 &&
                 g_nfb[0] == RP_PROG_ENT_MAX && g_nfb[1] == RP_PROG_ENT_MAX, "prepare-overflow-tail");
    nvn_be_pool_del(g_pmem);
    pass_fresh();
}

static void prep_rebind(void) {
    pass_fresh(); res_fresh(); g_arena_used = 0; g_resolve_rc = 0;
    g_gresolve_next = NULL; g_lib_reject_calls = 0;
    nvn_be_pool_add(g_pmem, sizeof g_pmem);
    const uint64_t base = (uintptr_t)g_pmem;
    tex_t sampled = mk_tex(673, 0, NVN_FORMAT_RGBA8, 16, 16, 4, 0); sampled.d.target = NVN_TEXTURE_TARGET_3D;
    tex_t img = mk_tex(674, 0x8000, NVN_FORMAT_RGBA8, 8, 8, 1, NVN_TEXTURE_FLAGS_IMAGE);
    samp_par samp = {0};
    nvn_be_reg_tex(7, &sampled, NULL); nvn_be_reg_tex(5, &img, NULL); nvn_be_reg_samp(3, &samp);
    nvn_be_set_tex_pool_n(8);
    stream s = {0}; q_env(&s);
    // 顶点阶段先建两种临时视图，随后片元阶段的类型不匹配使整笔换程序。
    static pool_t pool;
    pool.mem = g_pmem; pool.size = sizeof g_pmem;
    tex_t buf = mk_tex(675, 0, NVN_FORMAT_R32UI, 4, 1, 1, 0);
    buf.d.target = NVN_TEXTURE_TARGET_BUFFER; buf.mem = g_pmem + 2 * PG; buf.off = 2 * PG; buf.pool = &pool;
    nvn_tex_layout(&buf.d, &buf.L); nvn_be_reg_tex(3, &buf, NULL);
    p_bind_handles *tb = put(&s, OP_BIND_TEX, sizeof *tb);
    tb->stage = 0; tb->first = 130; tb->n = 1; tb->h[0] = 3;
    rp_S.img[0][2] = 3;
    g_fprog.nent[0] = 2;
    g_fprog.ent[0][0] = (nvn_gpu_layout_ent){.cls = NVN_GPU_RES_TBUF, .src_kind = NVN_RB_TBUF, .src_reg = 130,
                                           .src_reg2 = UINT16_MAX, .count = 1, .access = NVN_GPU_ACC_R};
    g_fprog.ent[0][1] = (nvn_gpu_layout_ent){.cls = NVN_GPU_RES_IMAGE_TBUF, .src_kind = NVN_RB_IMG, .src_reg = 2,
                                           .src_reg2 = UINT16_MAX, .count = 1, .access = NVN_GPU_ACC_R};
    g_fprog.dtt[0][0] = g_fprog.dtt[0][1] = NVN_TEXTURE_TARGET_BUFFER + 1;
    g_fprog.dcls[0][0] = g_fprog.dcls[0][1] = 1; g_fprog.difmt[0][1] = 33;
    g_fprog.nent[1] = 1;
    g_fprog.ent[1][0] = (nvn_gpu_layout_ent){.cls = NVN_GPU_RES_TEX_SAMP, .src_kind = NVN_RB_TEX, .src_reg = 5,
                                           .src_reg2 = UINT16_MAX, .count = 1, .access = NVN_GPU_ACC_R};
    g_fprog.dtt[1][0] = NVN_TEXTURE_TARGET_2D + 1;
    g_fprog.lib_sourced = 1;
    g_gprog2 = g_fprog;
    g_gprog2.lib_sourced = 0;
    g_gprog2.dtt[1][0] = NVN_TEXTURE_TARGET_3D + 1;
    g_gprog2.nent[1] = 3;
    g_gprog2.ent[1][1] = (nvn_gpu_layout_ent){.cls = NVN_GPU_RES_SSBO, .src_kind = NVN_RB_SBUFQ, .access = NVN_GPU_ACC_R, .count = 1};
    g_gprog2.ent[1][2] = (nvn_gpu_layout_ent){.cls = NVN_GPU_RES_IMAGE, .src_kind = NVN_RB_IMG, .src_reg = 2,
                                           .count = 1, .access = NVN_GPU_ACC_RW};
    p_bind_handles *bh = put(&s, OP_BIND_TEX, sizeof *bh);
    bh->stage = 1; bh->first = 5; bh->n = 1; bh->h[0] = 7 | 3 << 20;
    rp_S.img[1][2] = 5;
    prep_push(&s, base + PG + 128);
    rp_prog_read_mask_update(&g_fprog);
    rp_prog_read_mask_update(&g_gprog2);
    const int before = g_gdraws;
    ncreated = 0;
    prep_submit(&s);
    require_prep(ncreated == 4, "rebind-views-created");
    for (int k = 0; k < ncreated; k++) {
        int releases = 0;
        for (int i = 0; i < g_nrel; i++) releases += g_released_id[i] == created[k];
        printf("texel view %d released %d times\n", k, releases);
        require_prep(releases == 1, "rebind-views-released-once");
    }

    require_prep(g_lib_reject_calls == 1 && g_gdraws == before + 1 && g_nfb[1] == 3 &&
                 test_draw_prep_uboa_count() == 1 && g_fb[1][1].u.b.len == 32, "prepare-after-rebind");
    require_prep((rp_tex_debug_state(img.serial) & 4) != 0, "image-write-after-rebind");
    // 同一份程序在取视图中途失败，随后换底重试。旧表中的第二项已经释放，不能再交一次。
    g_fprog = g_gprog2;
    for (int retry = 0; retry < 2; retry++) {
        ncreated = 0; fail_second = !retry;
        g_store_afbc = retry; g_store_afbc_calls = 0;
        const int start = g_gdraws;
        submit1(&s); fake_complete(NVN_GPU_DONE_OK);
        require_prep(g_gdraws == start + retry && ncreated == (retry ? 4 : 1), "failure-retry-count");
        for (int k = 0; k < ncreated; k++) {
            int n = 0;
            for (int j = 0; j < g_nrel; j++) n += g_released_id[j] == created[k];
            require_prep(n == 1, "failure-retry-release");
        }
    }
    g_store_afbc = 0; rp_S.img[0][2] = 0;
    g_gresolve_next = NULL; g_lib_reject_calls = 0; rp_S.img[1][2] = 0;
    nvn_be_pool_del(g_pmem);
    pass_fresh();
}

static void prep_reads(void) {
    pass_fresh(); res_fresh(); g_arena_used = 0;
    tex_t a = mk_tex(910, 0, NVN_FORMAT_RGBA8, 8, 8, 1, 0);
    tex_t b = mk_tex(911, 0x8000, NVN_FORMAT_RGBA8, 8, 8, 1, 0);
    samp_par sp = {0};
    nvn_be_reg_tex(6, &a, NULL); nvn_be_reg_tex(7, &b, NULL);
    nvn_be_reg_samp(3, &sp); nvn_be_set_tex_pool_n(8);
    stream s = {0}; q_env(&s);
    p_bind_handles *bh = put(&s, OP_BIND_TEX, sizeof *bh);
    bh->stage = 1; bh->first = 5; bh->n = 2;
    bh->h[0] = 6 | 3 << 20; bh->h[1] = 7 | 3 << 20;
    g_fprog.nent[1] = 3;
    g_fprog.ent[1][0] = (nvn_gpu_layout_ent){.cls = NVN_GPU_RES_TEX_SAMP, .src_kind = NVN_RB_TEX,
        .src_reg = 9, .src_reg2 = UINT16_MAX, .count = 2, .access = NVN_GPU_ACC_R};
    g_fprog.ent[1][1] = (nvn_gpu_layout_ent){.cls = NVN_GPU_RES_UBO, .src_kind = NVN_RB_CBUF, .count = 1};
    g_fprog.ent[1][2] = g_fprog.ent[1][0];
    g_fprog.ent[1][2].src_reg = 5; g_fprog.ent[1][2].count = 1;
    rp_prog_read_mask_update(&g_fprog);
    test_park = 1; nreads = 0;
    test_poison_buffers();
    const int before = g_gdraws;
    prep_submit(&s);
    test_park = 0;
    require_prep(g_gdraws == before + 1 && g_nfb[1] == 4 && nreads == 3, "parked-array-count");
    require_prep(test_unused_slots(), "poison-buffer-slots");
    if (nreads == 3) {
        nvn_gpu_tex ta = rp_tex_backend_by_serial(a.serial), tb = rp_tex_backend_by_serial(b.serial);
        require_prep(ta && tb && ta != tb && reads[0].tex == ta && reads[1].tex == tb && reads[2].tex == ta,
                     "parked-array-order");
        for (int i = 0; i < 3; i++) {
            nvn_gpu_binding *v = &g_fb[1][i == 2 ? 3 : i];
            require_prep(v->u.ts.samp && v->u.ts.view == reads[i].view, "parked-array-view");
        }
    }
    pass_fresh();
}

// 0、1、4、16 条流。属性按流号的逆序给出，绑定必须仍按流号升序。
// 同一布局只改地址，第二笔沿用分配方案但必须重新解析偏移。
static void prep_vertices(void) {
    pass_fresh(); res_fresh();
    const uint64_t base = (uintptr_t)g_pmem;
    nvn_be_pool_add(g_pmem, sizeof g_pmem);
    memset(g_pmem, 0, sizeof g_pmem);
    const int counts[] = {0, 1, 4, 16};
    for (int k = 0; k < 4; k++) {
        const int n = counts[k];
        nvn_gpu_pipe_desc first = {0};
        for (int round = 0; round < 2; round++) {
            stream s = {0}; q_env(&s);
            g_fprog.attr_mask = (1u << n) - 1;
            p_bind_vattr *va = put(&s, OP_BIND_VATTR, sizeof *va); va->n = n;
            p_bind_vstream *vs = put(&s, OP_BIND_VSTREAM, sizeof *vs); vs->n = 16;
            for (int i = 0; i < n; i++) {
                int j = 15 - i;
                va_st a = {.fmt = NVN_FORMAT_RGBA32F, .stream = j};
                memcpy(&va->st[i], &a, sizeof a);
                vs->st[j].stride = 16;
                p_bind_vbuf_single *vb = put(&s, OP_BIND_VBUF, sizeof *vb);
                vb->first = j; vb->size = 64; vb->addr = base + PG + j * 64 + round * 1024 - 0x1000;
            }
            if (k == 2) {
                p_draw_idx *d = put(&s, OP_DRAW_IDX, sizeof *d);
                d->prim = 4; d->count = 3; d->instances = 1; d->itype = 1; d->ibuf = base + 3 * PG;
            } else {
                p_draw *d = put(&s, OP_DRAW, sizeof *d);
                d->prim = 4; d->count = 3; d->instances = 1;
                if (k == 1) d->ind = base + 3 * PG + 64;
            }
            rp_prog_read_mask_update(&g_fprog);
            nsent = probes = 0;
            const int before = g_gdraws;
            end(&s); submit1(&s); fake_complete(NVN_GPU_DONE_OK);
            require_prep(g_gdraws == before + 1 && nsent == (unsigned)n, "vertex-count");
            for (int i = 0; i < n; i++) {
                unsigned j = 16 - n + i;
                require_prep(sent[i] == j && offsets[i] == PG + j * 64 + round * 1024, "vertex-stream-order");
                require_prep(g_last_pdesc.attr[i].stream == (unsigned)(15 - i), "vertex-pipeline-stream");
            }
            if (!round) first = g_last_pdesc;
            else {
                require_prep(!memcmp(&first, &g_last_pdesc, sizeof first), "vertex-pipeline-key");
                require_prep(!probes, "vertex-plan-reuse");
            }
        }
    }
    nvn_be_pool_del(g_pmem);
    pass_fresh();
}

// 流 0 虽未被程序读取仍占位，流 5 可原生取数，流 6 按设备能力解码。
// 缺失属性补到 1，解码结果补到 2。每次仍要从当前源数据生成三个顶点。
static void prep_decode(void) {
    pass_fresh(); res_fresh(); g_arena_used = 0;
    nvn_be_pool_add(g_pmem, sizeof g_pmem);
    const uint64_t base = (uintptr_t)g_pmem;
    for (int round = 0; round < 8; round++) {
        stream s = {0}; q_env(&s);
        scaled = round == 2;
        const int full = round == 4 || round == 5;
        g_fprog.attr_mask = full ? (round == 4 ? 1u << 16 : 1u << 2) : 14;
        p_bind_vattr *va = put(&s, OP_BIND_VATTR, sizeof *va); va->n = full ? 16 : 3;
        p_bind_vstream *vs = put(&s, OP_BIND_VSTREAM, sizeof *vs); vs->n = 16;
        for (int i = 0; i < va->n; i++) {
            const int j = full || !i ? i : i + 4;
            va_st a = {.fmt = i == 2 ? NVN_FORMAT_RGBA8 : NVN_FORMAT_RGBA32F, .stream = j};
            if (round == 6 && i == 1) a.stream = 17;
            memcpy(&va->st[i], &a, sizeof a);
            vs->st[j].stride = 16;
            p_bind_vbuf_single *vb = put(&s, OP_BIND_VBUF, sizeof *vb);
            vb->first = j; vb->size = 64; vb->addr = base + PG + j * 64 - 0x1000;
        }
        g_pmem[PG + 6 * 64] = (uint8_t)(71 + round);
        const int before = g_gdraws;
        nsent = decoded = probes = 0;
        rp_prog_read_mask_update(&g_fprog);
        if (round == 7) {
            p_draw *d = put(&s, OP_DRAW, sizeof *d);
            d->prim = 4; d->ind = base + 3 * PG;
        } else q_draw(&s);
        end(&s); submit1(&s); fake_complete(NVN_GPU_DONE_OK);
        if (round >= 4) {
            const char *errors[] = {"zero_attr_no_free_stream", "vertex_cpu_decode_no_free_stream",
                                    "vertex_stream_invalid", "vertex_cpu_decode_indirect"};
            require_prep(g_gdraws == before && nvn_unimpl_count("draw", errors[round - 4]) == 1, "vertex-skip");
            continue;
        }
        require_prep(g_gdraws == before + 1 && nsent == 3 && sent[0] == 5 && sent[1] == (scaled ? 6u : 2u) &&
                     sent[2] == 1, "vertex-fill-order");
        require_prep(g_last_pdesc.attr[3].stream == 1 && g_last_pdesc.attr[3].fmt == NVN_FORMAT_RGBA32F &&
                     g_last_pdesc.stream[1].stride == 0 && g_last_pdesc.attr[2].stream == (scaled ? 6u : 2u) &&
                     g_last_pdesc.attr[2].fmt == (scaled ? NVN_FORMAT_RGBA8 : NVN_FORMAT_RGBA32F), "vertex-fill-key");
        require_prep(decoded == (scaled ? 0u : 3u) && (round != 1 || !probes), "vertex-decode-count");
        if (!scaled && nsent == 3 && offsets[1] < sizeof g_arena - 16) {
            float x;
            memcpy(&x, g_arena + offsets[1], sizeof x);
            require_prep(x == 71 + round, "vertex-data-current");
        }
    }
    nvn_be_pool_del(g_pmem);
    pass_fresh();
}

int main(void) {
    prep_indirect();
    prep_overflow();
    prep_rebind();
    prep_reads();
    prep_vertices();
    prep_decode();
    printf("%s t_draw_prep: %d checks, %d failures\n", g_fail ? "FAIL" : "✓", g_checks, g_fail);
    return g_fail != 0;
}
