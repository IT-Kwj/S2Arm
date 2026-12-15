// DLSS 求值（NVN2 OP_DLSS）的安卓回放：输入色 → 输出色的空间放大。
// 安卓没有 MetalFX（iOS nvn_dlss.inc 的时域放大），这里用后端已有的 FSR1 EASU 核（nvn_gpu_easu，张量核顶替同一份）把输入色子矩形
// 放大进 RGBA16F 临时图，再 nvn_gpu_blit 落到输出色子矩形；不累计历史、不看深度 / 运动向量 / 曝光 / 抖动。
// 区域按 p_dlss 字段：输入 base[DLT_COLOR] + (in_w,in_h)，输出 base[DLT_OUTPUT] + (out_w,out_h)；0 的尺寸按整张图算，越界夹到图内。
// 只收单采样二维颜色图（输入可采样、非整数 / 深度模板；输出非整数 / 深度模板 / 块压缩且设备能 blit）。写完整输出子矩形后
// rp_tex_mark_gpu_written(输出图)，与透传 / 计算写同口径。视图带层级 / 层 / 格式字段时按 iOS 同口径只处理第 0 级第 0 层整张图（报一次告警）。
struct dlss_tmp { nvn_gpu_tex t; nvn_gpu_view v; uint32_t w, h; };
static struct dlss_tmp g_dlss_tmp[4];
static unsigned g_dlss_tmp_n;
static uint32_t g_dlss_said;   // 日志去重位：0/1 输入 / 输出视图、2 区域不成立、3 退线性 blit、4 首行

static void rp_dlss_reset(void) {
    for (int i = 0; i < 4; i++) {
        if (g_dlss_tmp[i].v) nvn_gpu_view_release(g_dlss_tmp[i].v);
        if (g_dlss_tmp[i].t) nvn_gpu_tex_release(g_dlss_tmp[i].t);
    }
    memset(g_dlss_tmp, 0, sizeof g_dlss_tmp);
    g_dlss_tmp_n = 0; g_dlss_said = 0;
}

static int dlss_view_size(nvn_gpu_view v, uint32_t *w, uint32_t *h) {
    nvn_gpu_tex t = v ? nvn_gpu_view_texture(v) : NULL;
    if (!t) return 0;
    nvn_gpu_tex_info i; memset(&i, 0, sizeof i);
    nvn_gpu_tex_info_get(t, &i);
    *w = i.w; *h = i.h;
    return i.w && i.h;
}

static struct dlss_tmp *dlss_tmp_get(uint32_t w, uint32_t h) {
    for (int i = 0; i < 4; i++)
        if (g_dlss_tmp[i].v && g_dlss_tmp[i].t && g_dlss_tmp[i].w == w && g_dlss_tmp[i].h == h) return &g_dlss_tmp[i];
    nvn_gpu_tex_desc d; memset(&d, 0, sizeof d);
    d.d.target = NVN_TEXTURE_TARGET_2D; d.d.format = NVN_FORMAT_RGBA16F; d.d.width = w; d.d.height = h;
    d.d.depth = 1; d.d.levels = 1;
    d.usage = NVN_GPU_TEX_SAMPLED | NVN_GPU_TEX_STORAGE;
    nvn_gpu_tex t = NULL; nvn_gpu_view v = NULL; nvn_gpu_err e = {0};
    if (!nvn_gpu_ok(nvn_gpu_tex_create(&d, &t, &e)) || !nvn_gpu_ok(nvn_gpu_view_create(t, NULL, &v, &e))) {
        if (v) nvn_gpu_view_release(v);
        if (t) nvn_gpu_tex_release(t);
        return NULL;
    }
    struct dlss_tmp *s = &g_dlss_tmp[g_dlss_tmp_n++ & 3];
    if (s->v) nvn_gpu_view_release(s->v);
    if (s->t) nvn_gpu_tex_release(s->t);
    s->t = t; s->v = v; s->w = w; s->h = h;
    return s;
}

// 游戏坐标矩形（原点 + 宽高）→ 宿主存储坐标；宽高 0 按整张图剩余算，越出图边夹到图内。0 = 空 / 非法。
static int dlss_map_rect(int32_t bx, int32_t by, int32_t bw, int32_t bh,
                         uint32_t gtw, uint32_t gth, uint32_t htw, uint32_t hth, int32_t out[4]) {
    if (!gtw || !gth || !htw || !hth || bx < 0 || by < 0) return 0;
    if (bw <= 0) bw = (int32_t)gtw - bx;
    if (bh <= 0) bh = (int32_t)gth - by;
    if ((uint64_t)bx >= gtw || (uint64_t)by >= gth) return 0;
    if ((uint64_t)bx + (uint64_t)bw > gtw) bw = (int32_t)gtw - bx;
    if ((uint64_t)by + (uint64_t)bh > gth) bh = (int32_t)gth - by;
    if (bw <= 0 || bh <= 0) return 0;
    const double sx = (double)htw / (double)gtw, sy = (double)hth / (double)gth;
    int64_t x0 = (int64_t)floor((double)bx * sx), y0 = (int64_t)floor((double)by * sy);
    int64_t x1 = (int64_t)ceil((double)(bx + bw) * sx - 1e-9), y1 = (int64_t)ceil((double)(by + bh) * sy - 1e-9);
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > (int64_t)htw) x1 = htw;
    if (y1 > (int64_t)hth) y1 = hth;
    if (x1 <= x0 || y1 <= y0) return 0;
    out[0] = (int32_t)x0; out[1] = (int32_t)y0; out[2] = (int32_t)(x1 - x0); out[3] = (int32_t)(y1 - y0);
    return 1;
}

static int dlss_color_ok(uint32_t fmt) {
    nvn_fmt_info fi;
    return nvn_fmt_info_of(fmt, &fi) && !fi.depth && !fi.stencil &&
           fi.kind != NVN_FMT_UINT && fi.kind != NVN_FMT_SINT && fi.bw == 1 && fi.bh == 1 && !fi.expand;
}

static void dlss_view_note(int k, const view_t *v, int has) {
    if (!has || (g_dlss_said & (1u << k))) return;
    if (!v->set_levels && !v->set_layers && !v->set_format) return;
    g_dlss_said |= 1u << k;
    char b[180];
    snprintf(b, sizeof b, "DLSS：第 %d 张图带视图（级 %d/%d 层 %d/%d 格式 %#x），按整张第 0 级第 0 层做", k,
             v->set_levels ? v->base_level : 0, v->set_levels ? v->nlevels : 0,
             v->set_layers ? v->min_layer : 0, v->set_layers ? v->nlayers : 0,
             v->set_format ? (unsigned)v->format : 0u);
    nvn_plat_log(NVN_PLAT_LOG_WARN, "dlss", b);
}

void rp_op_dlss(nvn_gpu_cmd c, const p_dlss *d, const void *rec) {
    struct rp_rec *const R = rp_rec_cur;
    if (!c) return;
    const tex_t *tc = d ? d->tex[DLT_COLOR] : NULL, *to = d ? d->tex[DLT_OUTPUT] : NULL;
    if (!tc || !to || !tc->serial || !to->serial) { nvn_unimpl("dlss", "missing_texture", rec); return; }
    if (rp_fold_1d_target(tc->d.target) != NVN_TEXTURE_TARGET_2D || tc->d.samples > 1 ||
        rp_fold_1d_target(to->d.target) != NVN_TEXTURE_TARGET_2D || to->d.samples > 1) {
        nvn_unimpl("dlss", "target_not_2d", rec); return;
    }
    if (!dlss_color_ok(tc->d.format)) { nvn_unimpl("dlss", "input_format", rec); return; }
    if (!dlss_color_ok(to->d.format)) { nvn_unimpl("dlss", "output_format", rec); return; }
    nvn_gpu_caps caps; nvn_gpu_caps_get(&caps);
    const uint32_t ocaps = nvn_gpu_format_caps(to->d.format);
    if (!(caps.caps & NVN_GPU_CAP_BLIT_SCALED) || !(ocaps & NVN_GPU_FMT_BLIT)) { nvn_unimpl("dlss", "output_format", rec); return; }

    // 内部分辨率（rp_rscale.h）：S1 不做缩放存储与超分混在一起，碰到缩放存储先换回原尺寸（通道已由回放循环收掉）
    if (rp_rs_on() && rp_rs_native) {
        rp_rs_native(c, tc, "DLSS 求值的输入");
        rp_rs_native(c, to, "DLSS 求值的输出");
    }
    dlss_view_note(DLT_COLOR, &d->view[DLT_COLOR], d->has_view[DLT_COLOR]);
    dlss_view_note(DLT_OUTPUT, &d->view[DLT_OUTPUT], d->has_view[DLT_OUTPUT]);

    view_t vk; memset(&vk, 0, sizeof vk);
    vk.set_levels = 1; vk.base_level = 0; vk.nlevels = 1;
    vk.set_layers = 1; vk.min_layer = 0; vk.nlayers = 1;
    rp_view_pin_begin();
    nvn_gpu_view sv = rp_view_for_plain(tc, &vk, c), ov = rp_view_for_plain(to, &vk, c);
    uint32_t iw = 0, ih = 0, ow_tex = 0, oh_tex = 0;
    if (!sv || !ov || !dlss_view_size(sv, &iw, &ih) || !dlss_view_size(ov, &ow_tex, &oh_tex)) {
        rp_view_pin_end(); nvn_unimpl("dlss", "texture_view", rec); return;
    }
    const int32_t gtw = tc->d.width, gth = tc->d.height, otw = to->d.width, oth = to->d.height;
    int32_t sr[4], dr[4];
    if (!gtw || !gth || !otw || !oth ||
        !dlss_map_rect(d->base[DLT_COLOR][0], d->base[DLT_COLOR][1], d->in_w, d->in_h,
                       (uint32_t)gtw, (uint32_t)gth, iw, ih, sr) ||
        !dlss_map_rect(d->base[DLT_OUTPUT][0], d->base[DLT_OUTPUT][1], d->out_w, d->out_h,
                       (uint32_t)otw, (uint32_t)oth, ow_tex, oh_tex, dr)) {
        rp_view_pin_end();
        if (!(g_dlss_said & (1u << 2))) {
            g_dlss_said |= 1u << 2;
            char b[220];
            snprintf(b, sizeof b, "DLSS：子矩形不成立（输入 %dx%d 基准 %d,%d、内容 %dx%d；输出 %dx%d 基准 %d,%d、内容 %dx%d），这一遍不做",
                     gtw, gth, d->base[DLT_COLOR][0], d->base[DLT_COLOR][1], d->in_w, d->in_h,
                     otw, oth, d->base[DLT_OUTPUT][0], d->base[DLT_OUTPUT][1], d->out_w, d->out_h);
            nvn_plat_log(NVN_PLAT_LOG_RED, "dlss", b);
        }
        nvn_unimpl("dlss", "region", rec);
        return;
    }
    // 1:1 同格式直拷最省也保 alpha；缩放 / 换格式走 EASU + blit。
    const int same_size = sr[2] == dr[2] && sr[3] == dr[3];
    const int same_fmt = tc->d.format == to->d.format;
    const uint32_t icaps = nvn_gpu_format_caps(tc->d.format);
    int done = 0;
    if (same_size && same_fmt && (icaps & NVN_GPU_FMT_BLIT)) {
        NVNcopyRegion a = {sr[0], sr[1], 0, sr[2], sr[3], 1}, b = {dr[0], dr[1], 0, dr[2], dr[3], 1};
        nvn_gpu_blit(c, sv, &a, ov, &b, 0);
        done = 1;
    }
    if (!done && nvn_gpu_easu) {
        struct dlss_tmp *ut = dlss_tmp_get((uint32_t)dr[2], (uint32_t)dr[3]);
        if (ut) {
            const int32_t ir[4] = {sr[0], sr[1], sr[2], sr[3]};
            nvn_gpu_easu(c, sv, ir, ut->v);
            NVNcopyRegion a = {0, 0, 0, dr[2], dr[3], 1}, b = {dr[0], dr[1], 0, dr[2], dr[3], 1};
            nvn_gpu_blit(c, ut->v, &a, ov, &b, 0);
            done = 1;
        }
    }
    if (!done) {
        // EASU / 临时图不可用：退同格式/可 blit 的线性 blit（画面软，但不是黑屏）
        if ((icaps & NVN_GPU_FMT_BLIT) && (ocaps & NVN_GPU_FMT_BLIT)) {
            NVNcopyRegion a = {sr[0], sr[1], 0, sr[2], sr[3], 1}, b = {dr[0], dr[1], 0, dr[2], dr[3], 1};
            nvn_gpu_blit(c, sv, &a, ov, &b, same_size ? 0 : 1);
            done = 1;
            if (!(g_dlss_said & (1u << 3))) {
                g_dlss_said |= 1u << 3;
                nvn_plat_log(NVN_PLAT_LOG_WARN, "dlss", "DLSS：EASU 核或临时图不可用，退回直拷 / 线性 blit");
            }
        }
    }
    rp_view_pin_end();
    if (!done) { nvn_unimpl("dlss", "no_blit", rec); return; }
    rp_tex_mark_gpu_written(to);
    g_pipe = NULL; g_pipe_cmd = NULL; g_pipe_seg = 0; rp_dirty_all();   // 后端刚录了 EASU 计算核 / blit：下一笔绘制全部重发
    if (!(g_dlss_said & (1u << 4))) {
        g_dlss_said |= 1u << 4;
        char b[240];
        snprintf(b, sizeof b, "DLSS 求值：FSR1 EASU 空间放大 %dx%d → %dx%d（格式 %#x → %#x；不累计历史 / 不看深度运动）",
                 sr[2], sr[3], dr[2], dr[3], (unsigned)tc->d.format, (unsigned)to->d.format);
        nvn_plat_log(NVN_PLAT_LOG_INFO, "dlss", b);
    }
}
