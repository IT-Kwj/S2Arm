// 本像素证明（scr_proof / uv_proof）的拒绝条件（10-30 帧率能耗线；画面线审：左下角原点、视口 swizzle 都会把 y 翻成镜像行，必须拒）。
// 直接编生产源码 nvn_mtl.m，只摆状态、调函数，不替换任何生产符号；期望值按条件手写：正例 1 个，其余每一条单独破坏一个条件，期望 0；
//   push_late = 1（⑤ 片上读取，外推参数在 draw_widen 后核）时带外推尾段可证（11-02 塞尔达：被一刀切拒的笔外推参数 405/405 为 0）
#ifndef NVN_PROOF_SOURCE
#define NVN_PROOF_SOURCE "../gfx/nvn/nvn_mtl.m"
#endif
#include NVN_PROOF_SOURCE

static unsigned checks, failures;
#define CHECK(c, ...) do { checks++; int ok_ = !!(c); failures += !ok_; printf("%s ", ok_ ? "PASS" : "FAIL"); printf(__VA_ARGS__); putchar('\n'); fflush(stdout); } while (0)

static NvProg *g_tp; static NvShader *g_tvs;
static void base_state(void) {   // 正例：左上角原点、视口不 swizzle、视口 = 0,0,1280,720 = 目标、顶点 locn6 是屏幕坐标、宽屏关、无几何 / 曲面 / 图层
    atomic_store(&g_origin_ll, 0); memset(S.vp_sw, 0, sizeof S.vp_sw);
    S.has_vp = 1; S.vp[0][0] = 0; S.vp[0][1] = 0; S.vp[0][2] = 1280; S.vp[0][3] = 720;
    g_pass.tw = 1280; g_pass.th = 720; g_pass.cw = 1280; g_pass.ch = 720; g_pass.rs = RS_XY_ONE; g_wd = 0;   // 开遍时三者一起定（rp_begin_ex_）：画布 = 存储 / 比例，没缩时画布就是存储
    g_tvs->rf.scr_uv = 1u << 6; g_tvs->rf.scr_pos = 0; g_tvs->layer_out = 0; g_tvs->push = 0;
    for (int st = 0; st < 6; st++) g_tp->sh[st] = nil;
    g_tp->sh[0] = g_tvs;
}

int main(void) {
    @autoreleasepool {
        g_tp = [NvProg new]; g_tvs = [NvShader new]; g_tvs->stage = 0;
        {
            base_state();
            // 没有设备的单测入口：不能假定能在片元程序取重心坐标。
            char why[256];
            NSArray *calls = @[@{@"fc": @0, @"tex_reg": @2, @"varying_locn": @6, @"proj": @1},
                               @{@"fc": @1, @"tex_reg": @1, @"varying_locn": @6, @"proj": @1}];
            NSDictionary *outputs = @{@"outputs": @[@{@"color": @0}], @"primitive_gradients": @2, @"calls":calls};
            NvShader *fs = [NvShader new];
            NSDictionary *fsJson = @{@"route":@"B", @"bindings":@[], @"fetch":outputs};
            int rc = nvn_refl_from_json(fsJson, &fs->rf, why, sizeof why);
            shader_projection_proof(fs, fsJson, 1);
            uint64_t state = g_fbr[FBR_STATE];
            int tile = fb_tile_try(g_tp, fs, 0, 1, nil, 1, NVN_DRAW_PRIMITIVE_TRIANGLES);
            CHECK(!rc && !tile && g_fbr[FBR_STATE] == state + 1, "无重心坐标能力先回退，不尝试特化依赖图元梯度的入口");
            int fx[32] = {0, -1};
            CHECK(!bf_uses_gradients(fs, fx), "只读第一项不要求重心坐标");
            fx[1] = 0;
            CHECK(bf_uses_gradients(fs, fx), "第二项读颜色槽 0 时也要求重心坐标");
            fs->primitive_gradients |= 1u << 31;
            fx[1] = -1;
            CHECK(!bf_uses_gradients(fs, fx), "清单中超出实际采样数的位忽略");
            fs->primitive_gradients = 2;
            state = g_fbr[FBR_STATE];
            tile = fb_tile_try(g_tp, fs, 0, 2, nil, 1, NVN_DRAW_PRIMITIVE_TRIANGLES);
            CHECK(!tile && g_fbr[FBR_STATE] == state, "其它槽不要求片元重心坐标");
            g_barycentric = 1; S.poly.mode = NVN_POLYGON_MODE_FILL;
            CHECK(fb_gradient_ok(NVN_DRAW_PRIMITIVE_TRIANGLES) && fb_gradient_ok(NVN_DRAW_PRIMITIVE_TRIANGLE_STRIP),
                  "有重心坐标能力的两种实心三角形");
            CHECK(!fb_gradient_ok(NVN_DRAW_PRIMITIVE_LINES) && !fb_gradient_ok(NVN_DRAW_PRIMITIVE_POINTS) &&
                  !fb_gradient_ok(-1), "其它与未知图元仍保留原采样");
            S.poly.mode = NVN_POLYGON_MODE_LINE;
            CHECK(!fb_gradient_ok(NVN_DRAW_PRIMITIVE_TRIANGLES), "线框不使用重心坐标");
            S.poly.mode = NVN_POLYGON_MODE_FILL; g_barycentric = 0;
            NvShader *plain = [NvShader new];
            NSDictionary *plainJson = @{@"route":@"B", @"bindings":@[], @"fetch":@{@"outputs":outputs[@"outputs"]}};
            rc = nvn_refl_from_json(plainJson, &plain->rf, why, sizeof why);
            shader_projection_proof(plain, plainJson, 1);
            for (id invalid in @[@(-1), @0.5, @YES, @"2", @4294967296ULL]) {
                NvShader *unknown = [NvShader new]; unknown->rf.nfc = 2;
                shader_projection_proof(unknown, @{@"fetch":@{@"primitive_gradients":invalid}}, 1);
                CHECK(!unknown->rf.nfc && !unknown->primitive_gradients, "梯度标记不完整，不选瓦片专用入口");
            }
            uint64_t plain_count = g_fbr[FBR_NO_FC];
            tile = fb_tile_try(g_tp, plain, 0, 1, nil, 1, NVN_DRAW_PRIMITIVE_TRIANGLES);
            CHECK(!rc && !tile && g_fbr[FBR_NO_FC] == plain_count + 1, "旧版清单沿用既有的逐槽判断");
        }
        {
            tex_t next = {0};
            next.d.target = NVN_TEXTURE_TARGET_2D;
            next.d.width = 1280; next.d.height = 720;
            base_state(); g_pass.cw = 320; g_pass.ch = 180;
            CHECK(fb_scr_proof(g_tp, g_tvs, 6, 0, &next, 1, -1), "开遍前：新附件匹配视口，旧遍只有四分之一宽高");
            CHECK(!fb_scr_proof(g_tp, g_tvs, 6, 0, &next, 0, -1), "遍已开：实际画布较小，不拿附件尺寸替代");
            S.vp[0][2] = 320; S.vp[0][3] = 180;
            CHECK(!fb_scr_proof(g_tp, g_tvs, 6, 0, &next, 1, -1), "开遍前：只有旧遍匹配，不能用瓦片值代替采样");
            CHECK(fb_scr_proof(g_tp, g_tvs, 6, 0, &next, 0, -1), "遍已开：仍按当前画布核对视口");
            base_state(); S.vp[0][0] = 1;
            CHECK(!fb_scr_proof(g_tp, g_tvs, 6, 0, &next, 1, -1), "开遍前：视口有偏移，拒绝");
            base_state(); atomic_store(&g_origin_ll, 1);
            CHECK(!fb_scr_proof(g_tp, g_tvs, 6, 0, &next, 1, -1), "开遍前：坐标原点不符，拒绝");
        }
        {
            base_state();
            char why[256];
            NvShader *test = [NvShader new];
            NSDictionary *attrs = @{@"scr_instance_uv": @[@2], @"scr_instance_attrs": @[@5, @9]};
            NSDictionary *testJson = @{@"route":@"B", @"bindings":@[], @"raster":attrs};
            int rc = nvn_refl_from_json(testJson, &test->rf, why, sizeof why);
            shader_projection_proof(test, testJson, 0);
            CHECK(!rc && test->scr_instance_uv == 4 && test->scr_instance_attrs == 544 && !test->rf.scr_uv,
                  "逐实例条件和无条件屏幕坐标分别读取（%s）", why);
            S.nattr = 10; S.nstream = 3; S.poly.mode = NVN_POLYGON_MODE_FILL;
            S.attr[5] = (va_st){.stream=1, .fmt=NVN_FORMAT_RGBA32F};
            S.attr[9] = (va_st){.stream=2, .fmt=NVN_FORMAT_RGBA32F};
            S.stream[1] = (vs_st){.stride=16, .divisor=1};
            S.stream[2] = (vs_st){.stride=32, .divisor=2};
            const int tri = NVN_DRAW_PRIMITIVE_TRIANGLES;
            CHECK(instance_uv_ok(test, 2, tri), "三角形的两个条件输入都按实例取");
            CHECK(fb_scr_proof(g_tp, test, 2, 0, NULL, 0, tri), "同一遍已开：带图元与逐实例条件的屏幕投影");
            CHECK(!fb_scr_proof(g_tp, test, 2, 1, NULL, 0, tri), "不能把投影视为原始裁剪坐标");
            S.vp[0][3] = 719;
            CHECK(!fb_scr_proof(g_tp, test, 2, 0, NULL, 0, tri), "条件证明仍需整屏视口");
            S.vp[0][3] = 720;
            CHECK(!instance_uv_ok(test, 3, tri), "其它插值量不借用此证明");
            CHECK(!instance_uv_ok(test, 2, NVN_DRAW_PRIMITIVE_POINTS), "点图元不可用退化三角形证明");
            CHECK(!instance_uv_ok(test, 2, NVN_DRAW_PRIMITIVE_LINES), "线图元不可用退化三角形证明");
            CHECK(!scr_proof(g_tp, test, 2, 0, 1, NULL), "普通投影证明不受条件标记影响");
            S.stream[2].divisor = 0; CHECK(!instance_uv_ok(test, 2, tri), "有一项逐顶点取就不能省略快照");
            S.stream[2].divisor = 1; S.nstream = 2; CHECK(!instance_uv_ok(test, 2, tri), "流尚未绑定则拒绝");
            S.nstream = 3; S.nattr = 9; CHECK(!instance_uv_ok(test, 2, tri), "未绑定属性拒绝");
            S.nattr = 10; S.poly.mode = NVN_POLYGON_MODE_LINE;
            CHECK(!instance_uv_ok(test, 2, tri), "线框仍走原采样");
            S.poly.mode = NVN_POLYGON_MODE_FILL; g_wd = 1;
            CHECK(!instance_uv_ok(test, 2, tri), "加宽可能外推顶点，仍走原采样");
            NvShader *bad = [NvShader new];
            NSDictionary *invalid = @{@"scr_instance_uv": @[@2], @"scr_instance_attrs": @[@5, @17]};
            NSDictionary *badJson = @{@"route":@"B", @"bindings":@[], @"raster":invalid};
            rc = nvn_refl_from_json(badJson, &bad->rf, why, sizeof why);
            shader_projection_proof(bad, badJson, 0);
            CHECK(!projection_mask(@[@1, @2.5], 16) && !projection_mask(@[@YES], 16) &&
                  !projection_mask(@[@(-1)], 16) && !projection_mask(@[], 16), "不把部分有效的属性表当作证明");
            NvShader *missing = [NvShader new];
            shader_projection_proof(missing, @{@"raster":@{@"scr_instance_uv":@[@2]}}, 0);
            CHECK(!missing->scr_instance_uv && !missing->scr_instance_attrs, "缺少输入属性时不接受按实例的投影");
            CHECK(!rc && !bad->scr_instance_uv && !bad->scr_instance_attrs, "无效属性不可丢一项后继续证明");
        }
        base_state(); CHECK(scr_proof(g_tp, g_tvs, 6, 0, 0, NULL) == 1, "正例：左上角原点、无 swizzle、视口满、locn6 屏幕坐标 → 可证");
        base_state(); CHECK(scr_proof(g_tp, g_tvs, 5, 0, 0, NULL) == 0, "插值量 locn5 没有屏幕坐标事实 → 不证");
        base_state(); atomic_store(&g_origin_ll, 1); CHECK(scr_proof(g_tp, g_tvs, 6, 0, 0, NULL) == 0, "左下角原点（视口上下翻转）→ 不证");
        base_state(); S.vp_sw[0][1] = 1; CHECK(scr_proof(g_tp, g_tvs, 6, 0, 0, NULL) == 0, "视口 swizzle 非零（y 取反）→ 不证");
        base_state(); S.vp_sw[0][3] = 2; CHECK(scr_proof(g_tp, g_tvs, 6, 0, 0, NULL) == 0, "视口 swizzle 非零（w 分量）→ 不证");
        base_state(); S.vp[0][2] = 1279; CHECK(scr_proof(g_tp, g_tvs, 6, 0, 0, NULL) == 0, "视口没覆盖整个目标 → 不证");
        base_state(); S.has_vp = 0; CHECK(scr_proof(g_tp, g_tvs, 6, 0, 0, NULL) == 0, "没设视口 → 不证");
        base_state(); g_wd = 1; g_tvs->push = 1; CHECK(scr_proof(g_tp, g_tvs, 6, 0, 0, NULL) == 0, "宽屏开且顶点带外推尾段 → 不证");
        base_state(); g_wd = 1; g_tvs->push = 0; CHECK(scr_proof(g_tp, g_tvs, 6, 0, 0, NULL) == 1, "宽屏开但顶点不读外推参数 → 可证");
        // push_late（⑤ 片上读取：判定早于 draw_widen，外推参数改由 draw() 在算出后核、非零则这一笔不外推）：带外推尾段不再在这里拒；其余条件照旧
        base_state(); g_wd = 1; g_tvs->push = 1; CHECK(scr_proof(g_tp, g_tvs, 6, 0, 1, NULL) == 1, "push_late：宽屏开且顶点带外推尾段 → 可证（外推参数事后核）");
        base_state(); g_wd = 1; g_tvs->push = 1; g_tvs->layer_out = 1; CHECK(scr_proof(g_tp, g_tvs, 6, 0, 1, NULL) == 0, "push_late：带外推尾段但写图层 → 不证");
        base_state(); g_wd = 1; g_tvs->push = 1; S.vp[0][2] = 1279; CHECK(scr_proof(g_tp, g_tvs, 6, 0, 1, NULL) == 0, "push_late：视口没覆盖整个目标 → 不证");
        base_state(); g_tvs->layer_out = 1; CHECK(scr_proof(g_tp, g_tvs, 6, 0, 0, NULL) == 0, "顶点写图层 → 不证");
        base_state(); g_tp->sh[2] = g_tvs; CHECK(scr_proof(g_tp, g_tvs, 6, 0, 0, NULL) == 0, "带几何阶段 → 不证");
        // #1152 片元自算 NDC→uv（ndc = 1）：证明看顶点 scr_pos（插值量 = gl_Position），不看 scr_uv；其余前提同
        base_state(); g_tvs->rf.scr_uv = 0; g_tvs->rf.scr_pos = 1u << 6; CHECK(scr_proof(g_tp, g_tvs, 6, 1, 0, NULL) == 1, "ndc：locn6 = gl_Position、视口满 → 可证");
        base_state(); CHECK(scr_proof(g_tp, g_tvs, 6, 1, 0, NULL) == 0, "ndc：locn6 只有屏幕坐标事实（scr_uv）、不是 gl_Position → 不证");
        base_state(); g_tvs->rf.scr_uv = 0; g_tvs->rf.scr_pos = 1u << 6; CHECK(scr_proof(g_tp, g_tvs, 6, 0, 0, NULL) == 0, "非 ndc 采样：locn6 只是 gl_Position、没有屏幕坐标事实 → 不证");
        base_state(); g_tvs->rf.scr_pos = 1u << 6; S.vp[0][2] = 1279; CHECK(scr_proof(g_tp, g_tvs, 6, 1, 0, NULL) == 0, "ndc：视口没覆盖整个目标 → 不证");
        base_state(); g_tvs->rf.scr_pos = 1u << 6; atomic_store(&g_origin_ll, 1); CHECK(scr_proof(g_tp, g_tvs, 6, 1, 0, NULL) == 0, "ndc：左下角原点 → 不证");
        // 满屏加宽了读的附件的存储（画布 1600×1125），这一笔视口仍是游戏尺寸 1600×900（11-12 Mac 1920×1350 满屏局实测形态）：带附件可证，期望按条件手写
        {   tex_t a = {0}; a.d.width = 1600; a.d.height = 900;
            #define WD_STATE() do { base_state(); g_wd = 2; g_pass.cw = 1600; g_pass.ch = 1125; S.vp[0][2] = 1600; S.vp[0][3] = 900; } while (0)
            WD_STATE(); CHECK(scr_proof(g_tp, g_tvs, 6, 0, 1, &a) == 1, "满屏加宽、视口 = 附件游戏尺寸 1600×900、原点左上 → 可证");
            WD_STATE(); CHECK(scr_proof(g_tp, g_tvs, 6, 0, 1, NULL) == 0, "同上但不给附件（跨遍合并的调用）→ 不证");
            WD_STATE(); g_wd = 0; CHECK(scr_proof(g_tp, g_tvs, 6, 0, 1, &a) == 0, "满屏没在加宽（g_wd 0）→ 不证");
            WD_STATE(); S.vp[0][3] = 899; CHECK(scr_proof(g_tp, g_tvs, 6, 0, 1, &a) == 0, "视口比附件游戏尺寸少一行 → 不证");
            WD_STATE(); S.vp[0][1] = 225; CHECK(scr_proof(g_tp, g_tvs, 6, 0, 1, &a) == 0, "视口原点不在 0,0 → 不证");
            WD_STATE(); g_pass.rs = (rs_xy_t){0.5, 0.5}; CHECK(scr_proof(g_tp, g_tvs, 6, 0, 1, &a) == 0, "内部分辨率缩放中（画布单位另算）→ 不证");
            WD_STATE(); g_pass.ch = 900; S.vp[0][3] = 900; CHECK(scr_proof(g_tp, g_tvs, 6, 0, 1, &a) == 1, "画布没加宽、视口盖满画布 → 照原规则可证");
            WD_STATE(); atomic_store(&g_origin_ll, 1); CHECK(scr_proof(g_tp, g_tvs, 6, 0, 1, &a) == 0, "满屏视口但左下角原点 → 不证");
            #undef WD_STATE
        }
        base_state(); atomic_store(&g_origin_ll, 1); CHECK(vp_y_upper_left() == 0, "uv_proof 同一约定：左下角原点 → 不满足");
        base_state(); S.vp_sw[0][0] = 1; CHECK(vp_y_upper_left() == 0, "uv_proof 同一约定：视口 swizzle 非零 → 不满足");
    }
    {   // 片上读的视图通道顺序（swz_ident_for）：格式有的分量必须原样，缺的分量取贴图读缺省 0 / 0 / 1（帧缓冲按 float4 读缺的分量苹果 GPU 给 0 / 0 / 1，11-02 实测）。期望按规则手写
        #define SW(r, g, b, a) ((MTLTextureSwizzleChannels){MTLTextureSwizzle##r, MTLTextureSwizzle##g, MTLTextureSwizzle##b, MTLTextureSwizzle##a})
        CHECK(swz_ident_for(MTLPixelFormatR32Float, SW(Red, Zero, Zero, One)) == 1, "R32Float 视图 (R,0,0,1)：等于恒等（塞尔达附件 7）");
        CHECK(swz_ident_for(MTLPixelFormatR32Float, SW(Red, Green, Blue, Alpha)) == 1, "R32Float 严格恒等");
        CHECK(swz_ident_for(MTLPixelFormatR32Float, SW(Red, Zero, Zero, Zero)) == 0, "R32Float 视图 A 给 0：帧缓冲读得 1 → 不等");
        CHECK(swz_ident_for(MTLPixelFormatR32Float, SW(Red, One, Zero, One)) == 0, "R32Float 视图 G 给 1：帧缓冲读得 0 → 不等");
        CHECK(swz_ident_for(MTLPixelFormatR32Float, SW(Zero, Zero, Zero, One)) == 0, "R32Float 视图 R 换成 0：有的分量没原样 → 不等");
        CHECK(swz_ident_for(MTLPixelFormatRG11B10Float, SW(Red, Green, Blue, One)) == 1, "RG11B10Float 视图 (R,G,B,1)：缺 A 补 1 → 等");
        CHECK(swz_ident_for(MTLPixelFormatRG32Float, SW(Red, Green, Zero, One)) == 1, "RG32Float 视图 (R,G,0,1) → 等");
        CHECK(swz_ident_for(MTLPixelFormatRG32Float, SW(Red, Red, Zero, One)) == 0, "RG32Float 视图 G 换成 R → 不等");
        CHECK(swz_ident_for(MTLPixelFormatRGBA8Unorm, SW(Red, Green, Blue, One)) == 0, "RGBA8 视图 A 给 1（RGBX）：格式有 A、帧缓冲读真 A → 不等");
        CHECK(swz_ident_for(MTLPixelFormatBGRA8Unorm, SW(Blue, Green, Red, Alpha)) == 0, "BGRA8 视图换 R/B → 不等");
        CHECK(swz_ident_for(MTLPixelFormatRGBA16Float, SW(Red, Green, Blue, Alpha)) == 1, "四分量严格恒等 → 等");
        #undef SW
        atomic_store(&g_origin_ll, 0);
    }
    printf("%s t_nvn_screen_proof：%u 项，%u 处不符\n", failures ? "✗" : "✓", checks, failures);
    return failures ? 1 : 0;
}
