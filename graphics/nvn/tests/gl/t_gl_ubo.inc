// V 命名统一块反射（#2283 一款塔防游戏 010013E02116C000：引擎按 glGetProgramiv(ACTIVE_UNIFORM_BLOCKS) / glGetActiveUniformsiv 找块、找成员偏移，
//   再 glUniformBlockBinding + glBindBufferBase；这几个查询没实现时引擎当没有统一块、不绑缓冲，每笔都因「绑定点上没有缓冲」被丢、整局黑屏）。
// t_gl_api.m（着色器在离线库：gl_shaders.py 出的 m: 字段）与 t_gl_rt.m（不在库里：gl_xlate.c 现编出的 m: 字段）共用这一组，两条链同一份期望。
// 期望按 std140（GLES 3.2 §7.6.2.2）与 GLES 3.2 §7.3.1 / §7.6 手算，不跑被测实现：
// api_ubo.vert：layout(std140) uniform Xform { mat4 uMvp; float uW[4]; vec3 uC; } xf;（有实例名）
//   uMvp 偏移 0、矩阵步长 16（每列 vec4）；uW 偏移 4 × 16 = 64、数组步长 16（std140 标量数组元素按 vec4 对齐）；uC 偏移 64 + 4 × 16 = 128；块大小 128 + 12 = 140
// api_ubo.frag：layout(std140) uniform Tint { vec4 uTint; float uGain; };（无实例名）+ 默认块 uniform float uBias
//   uTint 偏移 0、uGain 偏移 16；块大小 16 + 4 = 20
// 下标（本层约定，gl_prog.m「统一块反射」）：默认块成员在前（uBias = 0，没有采样器），命名块成员按链接序接在后面：
//   顶点 Xform.uMvp 1、Xform.uW 2、Xform.uC 3，片元 uTint 4、uGain 5 → ACTIVE_UNIFORMS 6；块下标 Xform 0、Tint 1 → ACTIVE_UNIFORM_BLOCKS 2
// 名字：有实例名报「块名.成员」（「Xform.uMvp」，「uMvp」查不到），没有实例名报「成员」（「uGain」，「Tint.uGain」查不到）；数组带「[0]」：
//   Xform.uW[0] 11 字 + 结尾 0 = 12 = 最长活动 uniform 名；Xform.uMvp 11、Xform.uC 9、uBias / uTint / uGain 6；最长块名 Xform 5 + 1 = 6、Tint 4 + 1 = 5
// 块：Xform 只在顶点用（REFERENCED_BY_VERTEX 1、FRAGMENT 0），Tint 反之；链接后绑定点 0；块成员没有位置（glGetUniformLocation −1）
// 画：按查到的偏移 / 步长填两个统一缓冲（uMvp 单位阵、uW[1] = 1、其余 uW 0、uC 0；uTint = (0, 0.5, 0, 0.5)、uGain = 2），绑到 2 / 3 号绑定点，uBias = 0，
//   清红后画满 8×8 → (0, 0.5, 0, 0.5) × 2 = (0, 1, 0, 1) = 0 255 0 255。数组步长错（按 4 字节紧排）读到 uW[1] = 0、顶点全落到 w = 0、画不出（仍红）；
//   uGain 偏移错读到 0 → 黑；没绑缓冲 → 本层丢这笔（仍红）
#define UG(name, ret, ...) ret (*name)(__VA_ARGS__) = (ret (*)(__VA_ARGS__))gpa(#name); if (!name) { checks++; fails++; printf("  败 取不到 %s（本组跳过）\n", #name); return; }
static void t_ubo_reflect(GLuint p) {
    printf("V 命名统一块反射\n");
    UG(glGetIntegerv, void, GLenum, GLint *) UG(glGetActiveUniform, void, GLuint, GLuint, GLsizei, GLsizei *, GLint *, GLenum *, GLchar *)
    UG(glGetUniformBlockIndex, GLuint, GLuint, const GLchar *) UG(glUniformBlockBinding, void, GLuint, GLuint, GLuint) UG(glBindBufferBase, void, GLenum, GLuint, GLuint)
    UG(glGetUniformIndices, void, GLuint, GLsizei, const GLchar *const *, GLuint *) UG(glGetActiveUniformsiv, void, GLuint, GLsizei, const GLuint *, GLenum, GLint *)
    UG(glGetActiveUniformBlockiv, void, GLuint, GLuint, GLenum, GLint *) UG(glGetActiveUniformBlockName, void, GLuint, GLuint, GLsizei, GLsizei *, GLchar *)
    const GLuint INV = 0xFFFFFFFFu; while (glGetError()) {}
    GLint nb = -1, bl = -1, nu = -1, ul = -1; glGetProgramiv(p, 0x8A36, &nb); glGetProgramiv(p, 0x8A35, &bl); glGetProgramiv(p, 0x8B86, &nu); glGetProgramiv(p, 0x8B87, &ul); GLenum e0 = glGetError();
    CHECK(nb == 2 && bl == 6 && nu == 6 && ul == 12 && !e0, "glGetProgramiv：ACTIVE_UNIFORM_BLOCKS %d（期望 2）、块名最长 %d（6）、ACTIVE_UNIFORMS %d（6）、名字最长 %d（12）、错 %#x", nb, bl, nu, ul, e0);
    GLuint bx = glGetUniformBlockIndex(p, "Xform"), bt = glGetUniformBlockIndex(p, "Tint"), bi = glGetUniformBlockIndex(p, "xf");
    char n0[32] = {0}, n1[32] = {0}; GLsizei l0 = -1, l1 = -1; glGetActiveUniformBlockName(p, 0, sizeof n0, &l0, n0); glGetActiveUniformBlockName(p, 1, sizeof n1, &l1, n1);
    CHECK(bx == 0 && bt == 1 && bi == INV && !strcmp(n0, "Xform") && l0 == 5 && !strcmp(n1, "Tint") && l1 == 4 && !glGetError(),
          "块下标 Xform %u / Tint %u / 实例名 xf %#x（期望 0 / 1 / 0xffffffff）；块名 0「%s」长 %d、1「%s」长 %d", bx, bt, bi, n0, l0, n1, l1);
    static const GLenum bpn[6] = {0x8A3F, 0x8A40, 0x8A41, 0x8A42, 0x8A44, 0x8A46};   // BINDING / DATA_SIZE / NAME_LENGTH / ACTIVE_UNIFORMS / REFERENCED_BY_VERTEX / _FRAGMENT
    static const GLint bwant[2][6] = {{0, 140, 6, 3, 1, 0}, {0, 20, 5, 2, 0, 1}}, iwant[2][3] = {{1, 2, 3}, {4, 5, -1}};
    for (GLuint k = 0; k < 2; k++) {
        GLint g[6], ix[3] = {-1, -1, -1}; int ok = 1; for (int j = 0; j < 6; j++) { g[j] = -7; glGetActiveUniformBlockiv(p, k, bpn[j], &g[j]); ok &= g[j] == bwant[k][j]; }
        glGetActiveUniformBlockiv(p, k, 0x8A43, ix); for (int j = 0; j < 3; j++) ok &= ix[j] == iwant[k][j];
        CHECK(ok && !glGetError(), "glGetActiveUniformBlockiv 块 %u：绑定 %d、大小 %d、名长 %d、成员 %d 个 {%d %d %d}、顶点用 %d、片元用 %d（期望 %d %d %d %d {%d %d %d} %d %d）",
              k, g[0], g[1], g[2], g[3], ix[0], ix[1], ix[2], g[4], g[5], bwant[k][0], bwant[k][1], bwant[k][2], bwant[k][3], iwant[k][0], iwant[k][1], iwant[k][2], bwant[k][4], bwant[k][5]);
    }
    {   const GLchar *q[9] = {"uBias", "Xform.uMvp", "Xform.uW", "Xform.uW[0]", "Xform.uC", "uTint", "uGain", "uMvp", "Tint.uGain"};
        const GLuint want[9] = {0, 1, 2, 2, 3, 4, 5, INV, INV}; GLuint got[9]; int ok = 1; memset(got, 0x55, sizeof got); glGetUniformIndices(p, 9, q, got);
        for (int j = 0; j < 9; j++) ok &= got[j] == want[j];
        CHECK(ok && !glGetError(), "glGetUniformIndices uBias / Xform.uMvp / Xform.uW / Xform.uW[0] / Xform.uC / uTint / uGain / uMvp / Tint.uGain → %d %d %d %d %d %d %d %d %d（期望 0 1 2 2 3 4 5 −1 −1）",
              (int)got[0], (int)got[1], (int)got[2], (int)got[3], (int)got[4], (int)got[5], (int)got[6], (int)got[7], (int)got[8]); }
    static const char *const uname[8] = {"TYPE", "SIZE", "NAME_LENGTH", "BLOCK_INDEX", "OFFSET", "ARRAY_STRIDE", "MATRIX_STRIDE", "IS_ROW_MAJOR"};
    static const GLint uwant[8][6] = {{0x1406, 0x8B5C, 0x1406, 0x8B51, 0x8B52, 0x1406}, {1, 1, 4, 1, 1, 1}, {6, 11, 12, 9, 6, 6}, {-1, 0, 0, 0, 1, 1},
                                      {-1, 0, 64, 128, 0, 16}, {-1, 0, 16, 0, 0, 0}, {-1, 16, 0, 0, 0, 0}, {0, 0, 0, 0, 0, 0}};
    const GLuint all[6] = {0, 1, 2, 3, 4, 5};
    for (int k = 0; k < 8; k++) {
        GLint g[6]; for (int j = 0; j < 6; j++) g[j] = -7; glGetActiveUniformsiv(p, 6, all, 0x8A37 + (GLenum)k, g); int ok = !memcmp(g, uwant[k], sizeof g);
        CHECK(ok && !glGetError(), "glGetActiveUniformsiv %s（%#x）下标 0–5 → %#x %#x %#x %#x %#x %#x（期望 %#x %#x %#x %#x %#x %#x）", uname[k], 0x8A37 + k,
              g[0], g[1], g[2], g[3], g[4], g[5], uwant[k][0], uwant[k][1], uwant[k][2], uwant[k][3], uwant[k][4], uwant[k][5]);
    }
    {   const GLuint bad[2] = {0, 6}; GLint g[2] = {77, 77}; glGetActiveUniformsiv(p, 2, bad, 0x8A3B, g); GLenum ea = glGetError();
        glGetActiveUniformsiv(p, 1, all, 0x1234, g); GLenum eb = glGetError(); GLint h = 77; glGetActiveUniformBlockiv(p, 2, 0x8A40, &h); GLenum ec = glGetError();
        char nm[8] = "keep"; glGetActiveUniformBlockName(p, 2, sizeof nm, NULL, nm); GLenum ed = glGetError();
        CHECK(ea == 0x501 && g[0] == 77 && g[1] == 77 && eb == 0x500 && ec == 0x501 && h == 77 && ed == 0x501 && !strcmp(nm, "keep"),
              "下标 6 越界 INVALID_VALUE 且整批不写（%#x，%d %d）；坏 pname INVALID_ENUM（%#x）；块 2 越界 INVALID_VALUE、不写（%#x %d / %#x「%s」）", ea, g[0], g[1], eb, ec, h, ed, nm); }
    {   char a[32], b[32], c[32]; GLint sa = -1, sb = -1, sc = -1; GLenum ta = 0, tb = 0, tc = 0; GLsizei la = -1;
        glGetActiveUniform(p, 2, sizeof a, &la, &sa, &ta, a); glGetActiveUniform(p, 1, sizeof b, NULL, &sb, &tb, b); glGetActiveUniform(p, 5, sizeof c, NULL, &sc, &tc, c);
        GLint lm = glGetUniformLocation(p, "Xform.uMvp"), lg = glGetUniformLocation(p, "uGain"), lb = glGetUniformLocation(p, "uBias");
        CHECK(!strcmp(a, "Xform.uW[0]") && la == 11 && sa == 4 && ta == 0x1406 && !strcmp(b, "Xform.uMvp") && sb == 1 && tb == 0x8B5C && !strcmp(c, "uGain") && sc == 1 && tc == 0x1406
              && lm == -1 && lg == -1 && lb >= 0 && !glGetError(),
              "glGetActiveUniform 2「%s」长 %d 大小 %d 类型 %#x、1「%s」%d %#x、5「%s」%d %#x；位置 Xform.uMvp %d / uGain %d（期望 −1 −1）、uBias %d（≥ 0）",
              a, la, sa, ta, b, sb, tb, c, sc, tc, lm, lg, lb); }
    // 照引擎的做法：按名字查下标 → 查偏移 / 步长 → 填缓冲 → 绑定 → 画
    GLuint ix[5]; const GLchar *q5[5] = {"Xform.uMvp", "Xform.uW", "Xform.uC", "uTint", "uGain"}; glGetUniformIndices(p, 5, q5, ix);
    GLint off[5] = {-1, -1, -1, -1, -1}, as[5] = {-1, -1, -1, -1, -1}, ms[5] = {-1, -1, -1, -1, -1}, vsz = 0, fsz = 0;
    glGetActiveUniformsiv(p, 5, ix, 0x8A3B, off); glGetActiveUniformsiv(p, 5, ix, 0x8A3C, as); glGetActiveUniformsiv(p, 5, ix, 0x8A3D, ms);
    glGetActiveUniformBlockiv(p, bx, 0x8A40, &vsz); glGetActiveUniformBlockiv(p, bt, 0x8A40, &fsz);
    int sane = vsz > 0 && vsz <= 256 && fsz > 0 && fsz <= 256 && ms[0] >= 16 && as[1] >= 4; for (int j = 0; j < 5; j++) sane &= off[j] >= 0 && off[j] + 64 <= 256;
    if (!sane) { glGetError(); CHECK(0, "反射值不可用，不画（偏移 %d %d %d %d %d、步长 %d、矩阵步长 %d、块大小 %d / %d）", off[0], off[1], off[2], off[3], off[4], as[1], ms[0], vsz, fsz); return; }
    uint8_t vb[256] = {0}, fbuf[256] = {0}; const float one = 1, tint[4] = {0, .5f, 0, .5f}, gain = 2;
    for (int c = 0; c < 4; c++) memcpy(vb + off[0] + c * ms[0] + c * 4, &one, 4);   // 单位阵：第 c 列第 c 行
    memcpy(vb + off[1] + 1 * as[1], &one, 4); memcpy(fbuf + off[3], tint, sizeof tint); memcpy(fbuf + off[4], &gain, 4);
    GLint prev_fb = 0, prev_vp[4] = {0}; glGetIntegerv(0x8CA6, &prev_fb); glGetIntegerv(0x0BA2, prev_vp);
    GLuint ub[2], vao, vbo, fb, rb; glGenBuffers(2, ub); glBindBuffer(0x8A11, ub[0]); glBufferData(0x8A11, 256, vb, 0x88E4); glBindBuffer(0x8A11, ub[1]); glBufferData(0x8A11, 256, fbuf, 0x88E4);
    glUniformBlockBinding(p, bx, 2); glUniformBlockBinding(p, bt, 3); glBindBufferBase(0x8A11, 2, ub[0]); glBindBufferBase(0x8A11, 3, ub[1]);
    GLint b2 = -1, b3 = -1; glGetActiveUniformBlockiv(p, bx, 0x8A3F, &b2); glGetActiveUniformBlockiv(p, bt, 0x8A3F, &b3);
    glGenFramebuffers(1, &fb); glBindFramebuffer(0x8D40, fb); glGenRenderbuffers(1, &rb); glBindRenderbuffer(0x8D41, rb);
    glRenderbufferStorage(0x8D41, 0x8058, 8, 8); glFramebufferRenderbuffer(0x8D40, 0x8CE0, 0x8D41, rb); glViewport(0, 0, 8, 8);
    glUseProgram(p); glGenVertexArrays(1, &vao); glBindVertexArray(vao); glGenBuffers(1, &vbo); glBindBuffer(0x8892, vbo);
    const float quad[] = {-1, -1, 1, -1, -1, 1, 1, -1, 1, 1, -1, 1}; glBufferData(0x8892, sizeof quad, quad, 0x88E4);
    GLint ap = glGetAttribLocation(p, "aPos"); glVertexAttribPointer((GLuint)ap, 2, 0x1406, 0, 8, 0); glEnableVertexAttribArray((GLuint)ap);
    glUniform1f(glGetUniformLocation(p, "uBias"), 0);
    glClearColor(1, 0, 0, 1); glClear(0x4000); glDrawArrays(4, 0, 6); glFinish();
    uint8_t px[4] = {0}; glReadPixels(4, 4, 1, 1, 0x1908, 0x1401, px); GLenum ed = glGetError();
    CHECK(b2 == 2 && b3 == 3 && near(px[0], 0) && near(px[1], 255) && near(px[2], 0) && near(px[3], 255) && !ed,
          "按反射填缓冲、绑到 %d / %d（期望 2 / 3）后画满：中心 %u %u %u %u（期望 0 255 0 255）、错 %#x", b2, b3, px[0], px[1], px[2], px[3], ed);
    // 绑的缓冲比块短（#2123：块 300、缓冲 288）：Tint 块 20 字节、绑定点 3 只给 16 字节（uTint，uGain 在缓冲外）。约定同 Switch 越界读常量缓冲得 0：
    //   uGain = 0 → (0, 0.5, 0, 0.5) × 0 = 0 0 0 0。先在本层设备上反复建 / 放 512 字节全是 2.0f 的缓冲：Metal 小缓冲按 512 字节切片子分配，
    //   新建的 16 字节缓冲大多落进放掉的切片，尾部是 2.0f 残留——不补 0 时读到 uGain = 2 → 0 255 0 255（12-09 实测 M6 尾部残留 199 / 200）
    {   float two[128]; for (int j = 0; j < 128; j++) two[j] = 2.0f;
        for (int j = 0; j < 64; j++) @autoreleasepool { id<MTLBuffer> t = [gl_dev newBufferWithBytes:two length:sizeof two options:MTLResourceStorageModeShared]; (void)t; }
        GLuint sb; glGenBuffers(1, &sb); glBindBuffer(0x8A11, sb); glBufferData(0x8A11, 16, fbuf + off[3], 0x88E4); glBindBufferBase(0x8A11, 3, sb);
        glClearColor(1, 0, 0, 1); glClear(0x4000); glDrawArrays(4, 0, 6); glFinish();
        uint8_t q[4] = {9, 9, 9, 9}; glReadPixels(4, 4, 1, 1, 0x1908, 0x1401, q); GLenum es = glGetError();
        CHECK(off[3] == 0 && off[4] == 16 && q[0] == 0 && q[1] == 0 && q[2] == 0 && q[3] == 0 && !es,
              "块 20 字节、缓冲只给 16 字节：越界的 uGain 按 0 读，中心 %u %u %u %u（期望 0 0 0 0；读到残留 2.0 是 0 255 0 255）、错 %#x", q[0], q[1], q[2], q[3], es); }
    glBindFramebuffer(0x8D40, (GLuint)prev_fb); glViewport(prev_vp[0], prev_vp[1], prev_vp[2], prev_vp[3]);
}
#undef UG
