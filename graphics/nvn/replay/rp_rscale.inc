// 内部分辨率的状态与动作（接口与开关见 rp_rscale.h）。由 rp_res.c 在文件末尾 include：换存储要动存储表（g_by_serial）、
//   视图缓存（g_vf / 登记表）和建图描述，这些都是 rp_res.c 私有的。对照 Metal 的 nvn_rscale.inc / nvn_rscale_ops.inc：
//   · 换存储（rs_swap_locked，同 rs_rescale）：同一份 rp_tex 的后端贴图换成按比例建的新贴图（建图描述照旧、host_w / host_h 给存储尺寸），
//     内容用 nvn_gpu_blit 带过去（颜色线性、深度模板最近点），它名下的视图（视图表 / 登记表）一并放掉，下次取用按新存储重建；
//   · 定比例（rp_rs_pass_pre，同 rs_rts）：第一次当渲染目标时；同一遍的附件比例一致，有一个不可缩全遍退回；
//   · 退回原尺寸（rp_rs_native*，同 rs_bad / rs_flush / rs_pre_compute）：被非片元阶段读、被不能证明只按归一化坐标采样的片元着色器读、
//     被句柄数组 / 整池数组读、被存储图像槽绑、被缓冲 ↔ 贴图拷贝或贴图拷贝碰到、当多重采样解析目标、游戏用 CPU 写了内容。
// S1 比 Metal 窄的地方（都记成「不缩」的原因，覆盖面报告里看得到）：只缩单级单层二维、不缩 D32F / D16（后端深度缩放拷贝只认 D24S8 / D32FS8）、
//   贴图之间的拷贝不做缩放拷贝（两边先退回原尺寸）、取图倍率（render_scale[1..]）不按贴图写（Vulkan 这边没有着色器的倍率表，见 rp_draw.c）。
// 线程：都在 [提交]；状态都在 g_rmu 里改。

// 设定比例：进程内第一次用到时按开关定（rp_rscale.h rp_rs_pct_from_flags），并打一行说明
static float g_rs_s = -1.0f; static int g_rs_pct = 100;
static float rs_s(void) {
    if (g_rs_s < 0) {
        const int raw = nvn_plat_flag("nvk_res_scale", 100);
        g_rs_pct = rp_rs_pct_from_flags(); g_rs_s = (float)g_rs_pct / 100.0f;
        char b[200];
        if (raw > 100) { snprintf(b, sizeof b, "内部分辨率：nvk_res_scale=%d 大于 100（放大）还没接，按 100", raw); nvn_plat_log(NVN_PLAT_LOG_WARN, "rscale", b); }
        snprintf(b, sizeof b, "内部分辨率：%s（nvk_res_scale=%d → %d%%，nvk_res_scale_report=%d）", rp_rs_on() == RP_RS_SCALE ? "可缩的渲染目标按比例画" : "只出覆盖面报告，比例照旧 1",
                 raw, g_rs_pct, nvn_plat_flag("nvk_res_scale_report", 0));
        nvn_plat_log(NVN_PLAT_LOG_INFO, "rscale", b);
    }
    return g_rs_s;
}
int rp_rs_live(void) { return __atomic_load_n(&g_rs_live, __ATOMIC_RELAXED); }

// ---------- 覆盖面读数：不缩 / 退回按原因累计（原因是字符串常量，按内容认；满了并进最后一格「其它」）----------
enum { RS_WHYN = 24, RS_LOG_CAND = 256, RS_LOG_BACK = 128, RS_LOG_UP = 64, RS_FAIL_MAX = 3 };
typedef struct { const char *why; uint64_t n; } rs_why_t;
static rs_why_t g_rs_skip[RS_WHYN], g_rs_back[RS_WHYN];
static uint64_t g_rs_cand, g_rs_elig, g_rs_up, g_rs_down, g_rs_fail, g_rs_decides, g_rs_exact, g_rs_last_sum = UINT64_MAX, g_rs_last_ns;
static unsigned g_rs_log_cand, g_rs_log_back, g_rs_log_up;
static void rs_why_put(rs_why_t *tb, const char *why) {   // 持 g_rmu
    if (!why) why = "?";
    int k = 0; while (k < RS_WHYN - 1 && tb[k].why && tb[k].why != why && strcmp(tb[k].why, why)) k++;
    if (k == RS_WHYN - 1 && tb[k].why && strcmp(tb[k].why, why)) why = "其它";
    tb[k].why = why; tb[k].n++;
}
static void rs_set_state(struct rp_tex *x, int st) {   // 持 g_rmu：live 计数跟着状态走
    const int was = x->rs == RS_SCALED || x->rs == RS_WOULD, now = st == RS_SCALED || st == RS_WOULD;
    x->rs = (uint8_t)st; rev_uid(x->uid);
    if (was != now) __atomic_fetch_add(&g_rs_live, now ? 1 : -1, __ATOMIC_RELAXED);
}
// S0：每份存储第一次被当渲染目标时打一行（尺寸、格式、标志、可不可缩与原因）。持 g_rmu
static void rs_note_candidate(const tex_t *t, struct rp_tex *x, const char *why) {
    if (x->rs_logged & 1) return;
    x->rs_logged |= 1; g_rs_cand++; if (!why) g_rs_elig++;
    if (g_rs_log_cand++ >= RS_LOG_CAND) return;
    char b[256];
    snprintf(b, sizeof b, "内部分辨率 候选 ser=%llu %ux%u 格式 %#x 标志 %#x 目标 %d 级 %u 采样 %u：%s%s%s", (unsigned long long)t->serial, (unsigned)t->d.width, (unsigned)t->d.height,
             (unsigned)t->d.format, (unsigned)t->d.flags, t->d.target, (unsigned)(t->d.levels ? t->d.levels : 1), (unsigned)(t->d.samples ? t->d.samples : 1),
             why ? "不缩（" : "可缩", why ? why : "", why ? "）" : "");
    nvn_plat_log(NVN_PLAT_LOG_INFO, "rscale", b);
}
static void rs_note_back(const tex_t *t, const struct rp_tex *x, const char *why, const char *what) {   // 持 g_rmu
    rs_why_put(g_rs_back, why); g_rs_down++;
    if (g_rs_log_back++ >= RS_LOG_BACK) return;
    char b[256];
    snprintf(b, sizeof b, "内部分辨率 退回 ser=%llu %ux%u 格式 %#x：%s（%s）", t ? (unsigned long long)t->serial : 0ull, (unsigned)x->gd.d.width, (unsigned)x->gd.d.height,
             (unsigned)x->gd.d.format, why ? why : "?", what);
    nvn_plat_log(NVN_PLAT_LOG_INFO, "rscale", b);
}
// 汇总行：数字变了、且距上一行满 10 秒（或从没打过）才打。持 g_rmu
static size_t rs_why_line(char *b, size_t o, size_t cap, const rs_why_t *tb) {
    int any = 0;
    for (int k = 0; k < RS_WHYN && o + 1 < cap; k++) { if (!tb[k].why || !tb[k].n) continue;
        o += (size_t)snprintf(b + o, cap - o, "%s%s ×%llu", any ? "、" : "", tb[k].why, (unsigned long long)tb[k].n); any = 1; }
    if (!any && o + 1 < cap) o += (size_t)snprintf(b + o, cap - o, "无");
    return o < cap ? o : cap - 1;
}
static void rs_report_maybe(void) {
    uint64_t sum = g_rs_cand + g_rs_elig + g_rs_up + g_rs_down + g_rs_fail + g_rs_exact;
    for (int k = 0; k < RS_WHYN; k++) sum += g_rs_skip[k].n + g_rs_back[k].n;
    if (sum == g_rs_last_sum) return;
    const uint64_t now = res_now();
    if (g_rs_last_sum != UINT64_MAX && now - g_rs_last_ns < 10000000000ull) return;
    g_rs_last_sum = sum; g_rs_last_ns = now;
    static char b[1536];
    size_t o = (size_t)snprintf(b, sizeof b, "内部分辨率 汇总 第 %llu 次定比例 比例 %d%%%s：候选 %llu / 可缩 %llu / 缩了 %llu / 退回 %llu / 换存储失败 %llu / 现存已缩 %d / 按倍率表读 %llu 份；不缩（按原因）：",
                                (unsigned long long)g_rs_decides, g_rs_pct, rp_rs_on() == RP_RS_REPORT ? "（只报告）" : "", (unsigned long long)g_rs_cand, (unsigned long long)g_rs_elig,
                                (unsigned long long)g_rs_up, (unsigned long long)g_rs_down, (unsigned long long)g_rs_fail, rp_rs_live(), (unsigned long long)g_rs_exact);
    if (o > sizeof b - 1) o = sizeof b - 1;
    o = rs_why_line(b, o, sizeof b, g_rs_skip);
    if (o + 1 < sizeof b) o += (size_t)snprintf(b + o, sizeof b - o, "；退回（按原因）：");
    if (o > sizeof b - 1) o = sizeof b - 1;
    rs_why_line(b, o, sizeof b, g_rs_back);
    nvn_plat_log(NVN_PLAT_LOG_INFO, "rscale", b);
}

// 这份存储能不能缩（S1 规则；Ryujinx IsUpscaleCompatible + UpscaleSafeMode，再加 Vulkan 这边缩放拷贝画得了的条件）。返回 NULL = 可缩，否则是原因。持 g_rmu
static const char *rs_ineligible(const tex_t *t, const struct rp_tex *x) {
    const uint32_t bad = NVN_TEXTURE_FLAGS_DISPLAY | NVN_TEXTURE_FLAGS_VIDEO_DECODE | NVN_TEXTURE_FLAGS_LINEAR | NVN_TEXTURE_FLAGS_SPARSE | NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET;
    // 没有可压缩标志：Metal 一律不缩。nvk_res_scale_nocomp=1 时，颜色 / 深度目标也放进来——它们只有当渲染目标时才会走到这里，
    // CPU 写、读回、非归一化采样等用法照样退回原尺寸（诊断开关，缺省关）
    { static int nc = -1; if (nc < 0) nc = nvn_plat_flag("nvk_res_scale_nocomp", 0) != 0;
      if (!(t->d.flags & NVN_TEXTURE_FLAGS_COMPRESSIBLE) && !nc) return "没有可压缩标志（不是游戏的渲染目标）"; }
    if (t->d.flags & bad) return "标志（上屏 / 视频 / 线性 / 稀疏）";
    if (t->d.target != NVN_TEXTURE_TARGET_2D) return "类型（S1 只缩二维）";
    if (t->d.samples > 1) return "多重采样";
    if ((t->d.levels ? t->d.levels : 1) > 1) return "多级（S1 只缩单级）";
    if (t->has_layout) return "随包贴图";
    if (x->cpu) return "内容来自游戏内存";
    nvn_fmt_info fi;
    if (!nvn_fmt_info_of((uint32_t)t->d.format, &fi)) return "格式不认识";
    if (fi.bw > 1 || fi.bh > 1) return "压缩格式";
    if (fi.expand) return "存储展开的格式";
    nvn_gpu_caps cp; nvn_gpu_caps_get(&cp);
    const int depth = fi.depth || fi.stencil;
    if (depth) {
        if (t->d.format != NVN_FORMAT_DEPTH24_STENCIL8 && t->d.format != NVN_FORMAT_DEPTH32F_STENCIL8 && t->d.format != NVN_FORMAT_DEPTH32F && t->d.format != NVN_FORMAT_DEPTH16) return "深度格式（只缩 D24S8 / D32FS8 / D32F / D16：后端深度缩放拷贝只认这四种）";
        if (!(cp.caps & NVN_GPU_CAP_BLIT_DEPTH_STENCIL)) return "设备没有深度模板缩放拷贝";
    } else {
        if (fi.kind == NVN_FMT_UINT || fi.kind == NVN_FMT_SINT) return "整数格式（缩放拷贝画不了）";
        if (!(cp.caps & NVN_GPU_CAP_BLIT_SCALED) || !(nvn_gpu_format_caps((uint32_t)t->d.format) & NVN_GPU_FMT_BLIT)) return "这个格式做不了缩放拷贝";
    }
    const uint32_t gw = t->d.width, gh = t->d.height;
    if (gw < 8 || gh < 8) return "太小";
    // 小目标多半是数据 / 查找表（真机一款开放世界游戏：90x17、170x40、360x70 这类 RGBA8 目标是角色染色调色板，按归一化坐标采样也会丢纹素，角色变色）。
    //   短边 ≥ nvk_res_scale_min（缺省 360）且宽 ≥ 640 才缩
    { static int mn = -1; if (mn < 0) { mn = nvn_plat_flag("nvk_res_scale_min", 360); if (mn < 0) mn = 0; }
      if ((gw < gh ? gw : gh) < (uint32_t)mn || gw < 640) return "太小（数据 / 查找表类目标）"; }
    if (!depth && fi.channels > 1 && gw == gh) return "方形（多半是查找表 / 阴影图）";
    if (gh < 360 && fabs((double)gw - gh * 16.0 / 9.0) <= 16) return "高 < 360 的 16:9（模糊 / 泛光）";
    if (gw == gh * gh) return "宽 = 高²（查色表）";
    return NULL;
}

// 把存储 x 换成按比例（to_scaled）或原尺寸的新后端贴图（Ryujinx SetScale：GetScaledHostTexture(copy) + ReplaceStorage）。持 g_rmu。
//   copy：c 非空时把旧内容用缩放拷贝带过去（c 必须不在通道里）；0 = 不带（内容马上会被整张重传）。0 = 成功；失败旧存储不动。
static int rs_swap_locked(struct rp_tex *x, int to_scaled, nvn_gpu_cmd c, int copy) {
    if (to_scaled && x->need_init) return -1;
    if (!tex_spare_node(x)) return -1;   // 换存储先备好新句柄的节点（放出路径不分配）   // 初始内容还没定（没有段时建的）：不缩，免得之后按原尺寸往缩小的存储里传
    nvn_gpu_tex_desc d = x->gd;
    const uint32_t ow = x->rs == RS_SCALED ? x->rs_w : d.d.width, oh = x->rs == RS_SCALED ? x->rs_h : d.d.height;
    const uint32_t nw = to_scaled ? rp_rs_up(d.d.width, rs_s()) : d.d.width, nh = to_scaled ? rp_rs_up(d.d.height, rs_s()) : d.d.height;
    d.host_w = to_scaled ? nw : 0; d.host_h = to_scaled ? nh : 0;
    nvn_gpu_tex g = NULL; nvn_gpu_err err = {0};
    if (!nvn_gpu_ok(nvn_gpu_tex_create(&d, &g, &err)) || !g) {
        g_rs_fail++;
        if (g_rs_fail <= 4) { char b[320]; snprintf(b, sizeof b, "内部分辨率：%ux%u 格式 %#x 的存储换成 %ux%u 失败：%s", (unsigned)ow, (unsigned)oh, (unsigned)d.d.format, (unsigned)nw, (unsigned)nh, err.why); nvn_plat_log(NVN_PLAT_LOG_RED, "rscale", b); }
        return -1;
    }
    if (copy && c && !x->zero_pending) {   // 待清零的：新存储开通道时一样清成零（rp_tex_take_zero），不用带内容
        nvn_fmt_info fi; const int depth = nvn_fmt_info_of((uint32_t)d.d.format, &fi) && (fi.depth || fi.stencil);
        nvn_gpu_view sv = NULL, dv = NULL;
        int ok = nvn_gpu_ok(view_make(VTAG_OTHER, x->g, NULL, &sv, &err)) && nvn_gpu_ok(view_make(VTAG_OTHER, g, NULL, &dv, &err));
        if (ok) {
            NVNcopyRegion sr = {0, 0, 0, (int)ow, (int)oh, 1}, dr = {0, 0, 0, (int)nw, (int)nh, 1};
            nvn_gpu_blit(c, sv, &sr, dv, &dr, !depth);   // 深度模板只能最近点（后端 depth_blit）
        }
        if (sv) nvn_gpu_view_release(sv);
        if (dv) nvn_gpu_view_release(dv);
        if (!ok) { nvn_gpu_tex_release(g); g_rs_fail++; return -1; }
    }
    // 名下的视图一并放（同 tex_free）：视图表按存储 uid 认、登记表按 of 认；钉住的视图由各自的表挪进钉住链，窗口结束时放
    vf_drop_of(x);
    for (int r = 0; r < g_ntreg && x->nreg > 0; r++) if (g_treg[r].of == x) treg_drop_view(&g_treg[r]);
    tex_handle_release(x);
    tex_adopt_handle(x, g); x->rs_w = nw; x->rs_h = nh;
    rs_set_state(x, to_scaled ? RS_SCALED : RS_BLACK);
    g_ser_gen++; __atomic_fetch_add(&g_treg_gen, 1, __ATOMIC_RELEASE);   // 池快照、整组沿用按这两个代号重验：都得换成新存储的视图
    return 0;
}
// 退回原尺寸（持 g_rmu）。报告模式：只记状态与原因。返回 0 = 已退回 / 不用退
static int rs_back_locked(const tex_t *t, struct rp_tex *x, nvn_gpu_cmd c, const char *why) {
    if (x->rs == RS_WOULD) { rs_set_state(x, RS_BLACK); rs_note_back(t, x, why, "报告模式：会退回原尺寸"); return 0; }
    if (x->rs != RS_SCALED) return 0;
    if (x->rs_fails >= RS_FAIL_MAX) return -1;   // 退回失败满 3 次不再试（每试一次建一份新存储）
    if (rs_swap_locked(x, 0, c, 1)) {
        if (++x->rs_fails == RS_FAIL_MAX) { char b[200]; snprintf(b, sizeof b, "内部分辨率：%ux%u 格式 %#x 的缩放存储退不回原尺寸（%s），之后按缩放存储照旧用", (unsigned)x->gd.d.width, (unsigned)x->gd.d.height, (unsigned)x->gd.d.format, why ? why : "?"); nvn_plat_log(NVN_PLAT_LOG_RED, "rscale", b); }
        return -1;
    }
    rs_note_back(t, x, why, "已换回原尺寸");
    return 0;
}
// 游戏用 CPU 写了缩放存储的内容（rp_tex_resolve，持 g_rmu）：接下来要按原尺寸整张重传，换回原尺寸存储、内容不用带
static void rs_cpu_back_locked(const tex_t *t, struct rp_tex *x) {
    if (x->rs != RS_SCALED || x->rs_fails >= RS_FAIL_MAX) return;
    if (rs_swap_locked(x, 0, NULL, 0)) { x->rs_fails++; return; }
    rs_note_back(t, x, "游戏用 CPU 写了内容", "已换回原尺寸，内容整张重传");
}
static int rs_up_locked(const tex_t *t, struct rp_tex *x, nvn_gpu_cmd c) {   // 缩（持 g_rmu）
    if (rs_swap_locked(x, 1, c, 1)) return -1;
    g_rs_up++;
    if (g_rs_log_up++ < RS_LOG_UP) { char b[200]; snprintf(b, sizeof b, "内部分辨率 缩 ser=%llu %ux%u → %ux%u 格式 %#x", (unsigned long long)t->serial, (unsigned)t->d.width, (unsigned)t->d.height, (unsigned)x->rs_w, (unsigned)x->rs_h, (unsigned)t->d.format); nvn_plat_log(NVN_PLAT_LOG_INFO, "rscale", b); }
    return 0;
}

// 同一组目标定比例（同 Metal rs_rts）：virt = 报告模式（只记状态）。xs[k] 是 ts[k] 的存储（没建成 = NULL）。持 g_rmu。返回 1 = 全遍原尺寸
static int rs_decide_locked(nvn_gpu_cmd c, const tex_t *const *ts, const char *const *why, struct rp_tex **xs, int n, int virt) {
    int block = 0; g_rs_decides++; (void)rs_s();
    for (int k = 0; k < n; k++) {
        struct rp_tex *x = xs[k]; if (!x) continue;
        const char *w = x->rs == RS_NONE ? (why && why[k] ? why[k] : rs_ineligible(ts[k], x)) : NULL;
        if (!(x->rs_logged & 1)) rs_note_candidate(ts[k], x, x->rs == RS_NONE ? w : x->rs == RS_BLACK ? "之前已定成不缩" : NULL);
        if (x->rs == RS_BLACK) block = 1;
        else if (x->rs == RS_NONE && w) { rs_set_state(x, RS_BLACK); rs_why_put(g_rs_skip, w); block = 1; }
    }
    for (int k = 0; k < n && !block; k++) {
        struct rp_tex *x = xs[k]; if (!x || x->rs != RS_NONE) continue;
        if (virt) rs_set_state(x, RS_WOULD);
        else if (rs_up_locked(ts[k], x, c)) { rs_set_state(x, RS_BLACK); rs_why_put(g_rs_skip, "换存储失败"); block = 1; }
    }
    if (block && !virt) {   // 诊断：被挡住的大通道（宽 ≥ 960）列出每个附件，看是谁挡的（前 12 次）
        static int said; int big = 0;
        int some_ok = 0;   // 只记「混合」通道：至少有一个附件本身可缩，却被别的附件挡住
        for (int k = 0; k < n; k++) if (ts[k] && xs[k] && !rs_ineligible(ts[k], xs[k])) some_ok = 1;
        for (int k = 0; k < n; k++) if (ts[k] && ts[k]->d.width >= 960 && some_ok) big = 1;
        if (big && said < 12) { said++; char b[640]; int o = snprintf(b, sizeof b, "内部分辨率 挡住的通道：");
            for (int k = 0; k < n && o < (int)sizeof b - 80; k++) if (ts[k]) {
                const char *w = xs[k] && xs[k]->rs == RS_BLACK ? "不缩" : xs[k] ? "可缩" : "无存储";
                o += snprintf(b + o, sizeof b - o, " [%d %ux%u 格式 %#x 标志 %#x %s%s%s]", k, (unsigned)ts[k]->d.width, (unsigned)ts[k]->d.height, (unsigned)ts[k]->d.format, (unsigned)ts[k]->d.flags, w,
                    xs[k] && rs_ineligible(ts[k], xs[k]) ? "：" : "", xs[k] && rs_ineligible(ts[k], xs[k]) ? rs_ineligible(ts[k], xs[k]) : ""); }
            nvn_plat_log(NVN_PLAT_LOG_INFO, "rscale", b); }
    }
    if (block) for (int k = 0; k < n; k++) {   // 同一遍的附件尺寸必须一致：已缩的退回，没定的记成不缩
        struct rp_tex *x = xs[k]; if (!x) continue;
        if (x->rs == RS_SCALED || x->rs == RS_WOULD) rs_back_locked(ts[k], x, c, "同一遍有不缩的附件");
        else if (x->rs == RS_NONE) { rs_set_state(x, RS_BLACK); rs_why_put(g_rs_skip, "同一遍有不缩的附件"); }
    }
    int scaled = 0;   // 退回失败的还是缩放存储：照它的比例画（尺寸才对得上）
    for (int k = 0; k < n; k++) if (xs[k] && xs[k]->rs == RS_SCALED) scaled = 1;
    rs_report_maybe();
    return !scaled;
}

// ---------- 待退回队列：整池数组建表时发现的缩放图（那时在取视图的窗口里，不能换存储）----------
enum { RS_QN = 64 };
static uint64_t g_rs_q[RS_QN]; static int g_rs_nq;
static void rs_queue_locked(uint64_t serial) {
    for (int k = 0; k < g_rs_nq; k++) if (g_rs_q[k] == serial) return;
    if (g_rs_nq < RS_QN) g_rs_q[g_rs_nq++] = serial;
}
int rp_rs_queued(void) { return __atomic_load_n(&g_rs_nq, __ATOMIC_RELAXED) != 0; }
void rp_rs_flush(nvn_gpu_cmd c) {
    if (!rp_rs_on() || !rp_rs_queued()) return;
    pthread_mutex_lock(&g_rmu);
    for (int k = 0; k < g_rs_nq; k++) { struct rp_tex *x = nvn_hm_get(&g_by_serial, &g_rs_q[k]); if (x) rs_back_locked(NULL, x, c, "被整池数组读"); }
    g_rs_nq = 0;
    pthread_mutex_unlock(&g_rmu);
}
// 整池数组建表之后（rp_pool_table）：池里有缩放图就排进待退回队列
static void rs_pool_note(int base, uint32_t n) {
    if (!rp_rs_on() || !rp_rs_live()) return;
    pthread_mutex_lock(&g_rmu);
    for (uint32_t i = 0; i < n; i++) {
        int id = base + (int)i; if (id < 0 || id >= g_ntreg || !g_treg[id].ok) continue;
        struct rp_tex *x = nvn_hm_get(&g_by_serial, &g_treg[id].t.serial);
        if (x && (x->rs == RS_SCALED || x->rs == RS_WOULD)) rs_queue_locked(g_treg[id].t.serial);
    }
    pthread_mutex_unlock(&g_rmu);
}

// ---------- 入口 ----------
float rp_rs_pass_pre(nvn_gpu_cmd c, const tex_t *const *ts, const char *const *why, int n) {
    if (rp_rs_on() != RP_RS_SCALE || !c || n <= 0) return 1.0f;
    rp_rs_flush(c);
    // 先把存储建好（与随后开通道取附件视图同一种取法：颜色槽带附件意图，待清零留给通道的清除载入）
    for (int k = 0; k < n; k++) if (ts[k]) { g_attach_intent = !(why && why[k]); (void)rp_tex_resolve(ts[k], c); g_attach_intent = 0; }   // 深度图带附件意图也无妨：待清零只认单级颜色图（zero_deferrable）
    struct rp_tex *xs[9] = {0}; if (n > 9) n = 9;
    pthread_mutex_lock(&g_rmu);
    for (int k = 0; k < n; k++) xs[k] = ts[k] && ts[k]->serial ? nvn_hm_get(&g_by_serial, &ts[k]->serial) : NULL;
    int full = rs_decide_locked(c, ts, why, xs, n, 0);
    pthread_mutex_unlock(&g_rmu);
    return full ? 1.0f : rs_s();
}
void rp_rs_pass_post(const tex_t *const *ts, const char *const *why, int n) {
    if (rp_rs_on() != RP_RS_REPORT || n <= 0) return;
    struct rp_tex *xs[9] = {0}; if (n > 9) n = 9;
    pthread_mutex_lock(&g_rmu);
    for (int k = 0; k < n; k++) xs[k] = ts[k] && ts[k]->serial ? nvn_hm_get(&g_by_serial, &ts[k]->serial) : NULL;   // 只认已建的存储，不新建
    (void)rs_decide_locked(NULL, ts, why, xs, n, 1);
    pthread_mutex_unlock(&g_rmu);
}
int rp_rs_state_id(int id) {
    if (!rp_rs_on() || !rp_rs_live()) return 0;
    int r = 0;
    pthread_mutex_lock(&g_rmu);
    if (id >= 0 && id < g_ntreg && g_treg[id].ok) {
        struct rp_tex *x = nvn_hm_get(&g_by_serial, &g_treg[id].t.serial);
        r = x && x->rs == RS_SCALED ? 2 : x && x->rs == RS_WOULD ? 1 : 0;
    }
    pthread_mutex_unlock(&g_rmu);
    return r;
}
static void rs_native_x(nvn_gpu_cmd c, const tex_t *t, struct rp_tex *x, const char *why, int mark_none) {   // 持 g_rmu
    if (!x) return;
    if (x->rs == RS_SCALED || x->rs == RS_WOULD) { (void)rs_back_locked(t, x, c, why); rs_report_maybe(); }
    else if (x->rs == RS_NONE && mark_none) { rs_set_state(x, RS_BLACK); rs_why_put(g_rs_skip, why); }
}
void rp_rs_native_id(nvn_gpu_cmd c, int id, const char *why, int mark_none) {
    if (!rp_rs_on() || (!mark_none && !rp_rs_live())) return;
    pthread_mutex_lock(&g_rmu);
    if (id >= 0 && id < g_ntreg && g_treg[id].ok) { tex_t t = g_treg[id].t; rs_native_x(c, &t, nvn_hm_get(&g_by_serial, &t.serial), why, mark_none); }
    pthread_mutex_unlock(&g_rmu);
}
void rp_rs_native(nvn_gpu_cmd c, const tex_t *t, const char *why) {
    if (!rp_rs_on() || !rp_rs_live() || !t || !t->serial) return;
    pthread_mutex_lock(&g_rmu);
    rs_native_x(c, t, nvn_hm_get(&g_by_serial, &t->serial), why, 0);
    pthread_mutex_unlock(&g_rmu);
}
// 这个贴图号的存储比例（已缩 = 设定比例，其余 = 1）：片元取图倍率按它写（rp_draw.c rs_tex_scales）
float rp_rs_scale_id(int id) {
    if (rp_rs_on() != RP_RS_SCALE || !rp_rs_live()) return 1.0f;
    float s = 1.0f;
    pthread_mutex_lock(&g_rmu);
    if (id >= 0 && id < g_ntreg && g_treg[id].ok) { struct rp_tex *x = nvn_hm_get(&g_by_serial, &g_treg[id].t.serial); if (x && x->rs == RS_SCALED) s = rs_s(); }
    pthread_mutex_unlock(&g_rmu);
    return s;
}
// 覆盖面读数：缩放（报告模式：会缩）的贴图被倍率表精确的片元着色器取纹素 / 查尺寸——不退回，按倍率读。每份存储打一行（最多 RS_LOG_BACK 行）
void rp_rs_exact_note(int id, int si) {
    if (!rp_rs_on()) return;
    pthread_mutex_lock(&g_rmu);
    if (id >= 0 && id < g_ntreg && g_treg[id].ok) {
        struct rp_tex *x = nvn_hm_get(&g_by_serial, &g_treg[id].t.serial);
        if (x && (x->rs == RS_SCALED || x->rs == RS_WOULD) && !(x->rs_logged & 2)) {
            x->rs_logged |= 2; g_rs_exact++;
            if (g_rs_exact <= RS_LOG_BACK) { char b[200]; snprintf(b, sizeof b, "内部分辨率 精确取纹素 ser=%llu %ux%u 格式 %#x：倍率槽 render_scale[%d]（%s）", (unsigned long long)g_treg[id].t.serial,
                (unsigned)x->gd.d.width, (unsigned)x->gd.d.height, (unsigned)x->gd.d.format, si, x->rs == RS_SCALED ? "已缩，按倍率读" : "报告模式：会按倍率读"); nvn_plat_log(NVN_PLAT_LOG_INFO, "rscale", b); }
            rs_report_maybe();
        }
    }
    pthread_mutex_unlock(&g_rmu);
}
float rp_rs_scale_of(const tex_t *t) {
    if (rp_rs_on() != RP_RS_SCALE || !rp_rs_live() || !t || !t->serial) return 1.0f;
    pthread_mutex_lock(&g_rmu);
    struct rp_tex *x = nvn_hm_get(&g_by_serial, &t->serial); float s = x && x->rs == RS_SCALED ? rs_s() : 1.0f;
    pthread_mutex_unlock(&g_rmu);
    return s;
}
// 上屏的贴图是缩放存储（S1 不缩带上屏标志的图；游戏拿不带这个标志的图上屏时会走到这里）：报一次红，裁剪按游戏尺寸算会错
static void rs_present_check(const tex_t *t) {
    static int said;
    if (said || !t || !t->serial) return;
    pthread_mutex_lock(&g_rmu);
    struct rp_tex *x = nvn_hm_get(&g_by_serial, &t->serial); int sc = x && x->rs == RS_SCALED;
    pthread_mutex_unlock(&g_rmu);
    if (sc) { said = 1; char b[160]; snprintf(b, sizeof b, "内部分辨率：上屏的贴图 ser=%llu %ux%u 是缩放存储（没带上屏标志），上屏裁剪按游戏尺寸算、画面不对", (unsigned long long)t->serial, (unsigned)t->d.width, (unsigned)t->d.height); nvn_plat_log(NVN_PLAT_LOG_RED, "rscale", b); }
}
// 会话收尾（rp_res_reset，持 g_rmu，存储已全部放掉）：状态随存储走（累计读数保留，开关按进程只读一次）
static void rs_reset_locked(void) {
    __atomic_store_n(&g_rs_live, 0, __ATOMIC_RELAXED); g_rs_nq = 0;
}
