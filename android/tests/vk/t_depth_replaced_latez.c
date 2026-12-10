// SPDX-License-Identifier: Apache-2.0
#include "nvn_backend.h"
#include "nvn_plat_vk.h"
#include "vk_device.h"
#include "vk_die.h"
#include "../../../graphics/third_party/spirv_cross/spirv.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static nvn_gpu_err err;
static int dq;
static unsigned checks, failures;
static uint64_t next_signal;
static _Atomic unsigned depth_modules;
static _Atomic(VkShaderModule) latest_depth_module;
static _Atomic unsigned depth_pipeline_builds;
extern __typeof__(vkCreateShaderModule) __real_vkCreateShaderModule;
VKAPI_ATTR VkResult VKAPI_CALL __wrap_vkCreateShaderModule(VkDevice dev, const VkShaderModuleCreateInfo *ci,
                                     const VkAllocationCallbacks *allocator, VkShaderModule *out) {
    VkResult r = __real_vkCreateShaderModule(dev, ci, allocator, out);
    const uint32_t *w = ci->pCode;
    const size_t n = ci->codeSize / sizeof *w;
    for (size_t i = 5; r == VK_SUCCESS && i < n;) {
        const unsigned wc = w[i] >> 16;
        if (!wc || wc > n - i) break;
        if (wc >= 3 && (w[i] & 0xffffu) == SpvOpExecutionMode && w[i+2] == SpvExecutionModeDepthReplacing) {
            atomic_store(&latest_depth_module, *out);
            depth_modules++;
            break;
        }
        i += wc;
    }
    return r;
}
extern __typeof__(vkCreateGraphicsPipelines) __real_vkCreateGraphicsPipelines;
VKAPI_ATTR VkResult VKAPI_CALL __wrap_vkCreateGraphicsPipelines(VkDevice dev, VkPipelineCache cache, uint32_t count,
                                        const VkGraphicsPipelineCreateInfo *ci, const VkAllocationCallbacks *allocator,
                                        VkPipeline *out) {
    const VkShaderModule depth = atomic_load(&latest_depth_module);
    for (uint32_t i = 0; depth && i < count; i++)
        for (uint32_t j = 0; j < ci[i].stageCount; j++)
            if (ci[i].pStages[j].stage == VK_SHADER_STAGE_FRAGMENT_BIT && ci[i].pStages[j].module == depth)
                depth_pipeline_builds++;
    return __real_vkCreateGraphicsPipelines(dev, cache, count, ci, allocator, out);
}
#define REQUIRE(x) do { if (!(x)) { fprintf(stderr, "fixture line %d: %s (%s)\n", __LINE__, #x, err.why); s2a_vk_die(2); } } while (0)
#define GPU(x) REQUIRE(nvn_gpu_ok(x))
#define CHECK(x, msg) do { checks++; if (!(x)) { failures++; fprintf(stderr, "FAIL %s\n", msg); } } while (0)

int nvn_gpu_clear_att_image(nvn_gpu_cmd, nvn_gpu_view, uint32_t, const void *, float, uint32_t);   // 通道外清（backend_vulkan.c，头文件未声明）
int nvn_vk_depth_latez_needed(nvn_gpu_cmd, nvn_gpu_shader, const ds_st *, const poly_st *,
                              unsigned) __attribute__((weak));

const char *const *nvn_plat_vk_instance_exts(uint32_t *n) { *n = 0; return NULL; }
VkResult nvn_plat_vk_surface_create(VkInstance i, void *w, VkSurfaceKHR *s) { *s = VK_NULL_HANDLE; return VK_ERROR_EXTENSION_NOT_PRESENT; }
int nvn_plat_window_size(void *w, uint32_t *x, uint32_t *y) { return 0; }
void nvn_plat_safepoint(void) {}
int nvn_plat_flag(const char *name, int fallback) { return !strcmp(name, "nvk_dq") ? dq : fallback; }
void nvn_plat_log(int level, const char *topic, const char *line) { fprintf(stderr, "[%s] %s\n", topic, line); }

static nvn_gpu_shader shader(const char *dir, const char *file, nvn_gpu_stage stage, const nvn_gpu_layout *layout) {
    char path[1024];
    REQUIRE(snprintf(path, sizeof path, "%s/%s.spv", dir, file) < (int)sizeof path);
    FILE *fp = fopen(path, "rb");
    REQUIRE(fp && !fseek(fp, 0, SEEK_END));
    const long bytes = ftell(fp);
    REQUIRE(bytes > 0 && !fseek(fp, 0, SEEK_SET));
    void *blob = malloc((size_t)bytes);
    REQUIRE(blob && fread(blob, 1, (size_t)bytes, fp) == (size_t)bytes);
    fclose(fp);
    nvn_gpu_shader_src desc = {.stage = stage, .kind = NVN_GPU_BLOB_SPIRV, .blob = blob, .bytes = (size_t)bytes, .entry = "main", .layout = layout};
    nvn_gpu_shader sh = NULL;
    GPU(nvn_gpu_shader_load(&desc, &sh, &err));
    free(blob);
    return sh;
}

static nvn_gpu_tex image(int format, int levels, int layers) {
    nvn_gpu_tex_desc desc = {0};
    desc.d.width = desc.d.height = 32;
    desc.d.depth = layers;
    desc.d.levels = levels;
    desc.d.format = format;
    desc.d.target = layers > 1 ? NVN_TEXTURE_TARGET_2D_ARRAY : NVN_TEXTURE_TARGET_2D;
    desc.usage = NVN_GPU_TEX_RENDER | NVN_GPU_TEX_SAMPLED;
    nvn_gpu_tex t = NULL;
    GPU(nvn_gpu_tex_create(&desc, &t, &err));
    return t;
}

static nvn_gpu_view slice(nvn_gpu_tex t, unsigned mip, unsigned layer) {
    view_t v = {.set_levels = 1, .base_level = mip, .nlevels = 1, .set_layers = 1,
                .min_layer = layer, .nlayers = 1, .set_target = 1, .target = NVN_TEXTURE_TARGET_2D};
    nvn_gpu_view view = NULL;
    GPU(nvn_gpu_view_create(t, &v, &view, &err));
    return view;
}

static nvn_gpu_cmd command(void) {
    nvn_gpu_cmd c = NULL;
    GPU(nvn_gpu_cmd_begin(NULL, &c, &err));
    return c;
}

static void submit(nvn_gpu_cmd c) {
    GPU(nvn_gpu_cmd_commit(c, ++next_signal, NULL, NULL, &err));
    GPU(nvn_gpu_fence_wait(next_signal, S2A_TEST_FENCE_NS, &err));
}

static void pass(nvn_gpu_cmd c, nvn_gpu_view depth, nvn_gpu_view color, unsigned load, unsigned w) {
    nvn_gpu_pass_desc desc = {.depth = {.view=depth, .load=load, .store=NVN_GPU_STORE_STORE},
        .clear_depth = 1, .w = w, .h = w, .layers = 1};
    if (color) {
        desc.ncolor = 1;
        desc.color[0] = (nvn_gpu_att){.view=color, .load=NVN_GPU_LOAD_CLEAR, .store=NVN_GPU_STORE_STORE, .clear.f={0,0,0,1}};
    }
    nvn_gpu_pass_begin(c, &desc);
}

static nvn_gpu_pipe_desc recipe_fmt(nvn_gpu_shader vs, nvn_gpu_shader fs, int write, int color, unsigned dfmt) {
    nvn_gpu_pipe_desc desc = {.dfmt=dfmt, .samples=1, .prim=4,
        .ds={.dt=1, .dw=write, .df=write ? NVN_DEPTH_FUNC_ALWAYS : NVN_DEPTH_FUNC_LEQUAL},
        .poly={.mode=NVN_POLYGON_MODE_FILL}, .color={.logic_op=NVN_LOGIC_OP_COPY}};
    desc.st[NVN_GPU_SH_VS].sh = vs;
    desc.st[NVN_GPU_SH_FS].sh = fs;
    if (color) { desc.cfmt[0] = NVN_FORMAT_RGBA8; desc.chmask.mask = 15; }
    return desc;
}

static nvn_gpu_pipe_desc recipe(nvn_gpu_shader vs, nvn_gpu_shader fs, int write, int color) {
    return recipe_fmt(vs, fs, write, color, NVN_FORMAT_DEPTH32F);
}

static nvn_gpu_pipe pipeline(const nvn_gpu_pipe_desc *desc) {
    nvn_gpu_pipe p = NULL;
    GPU(nvn_gpu_pipe_get(desc, NVN_GPU_PIPE_SYNC, &p, &err));
    return p;
}

static void draw(nvn_gpu_cmd c, nvn_gpu_pipe p, unsigned w) {
    nvn_gpu_dyn dyn = {.nvp=1, .vp={{0,0,w,w,0,1}}, .has_sc=1, .sc={0,0,w,w}};
    nvn_gpu_set_pipe(c, p);
    nvn_gpu_set_dyn(c, &dyn);
    const nvn_gpu_draw_args args = {.prim=4, .count=3, .instances=1};
    nvn_gpu_draw(c, &args);
}

static int needed(nvn_gpu_cmd c, const nvn_gpu_pipe_desc *p) {
    return nvn_vk_depth_latez_needed &&
        nvn_vk_depth_latez_needed(c, p->st[NVN_GPU_SH_FS].sh, &p->ds, &p->poly, 0);
}

static void expect(nvn_gpu_cmd c, nvn_gpu_view depth, unsigned w, const nvn_gpu_pipe_desc *p,
                   int value, const char *message) {
    pass(c, depth, NULL, NVN_GPU_LOAD_LOAD, w);
    CHECK(needed(c, p) == value, message);
    nvn_gpu_pass_end(c);
}

static void paint(nvn_gpu_cmd c, nvn_gpu_view depth, nvn_gpu_pipe producer) {
    pass(c, depth, NULL, NVN_GPU_LOAD_CLEAR, 32);
    draw(c, producer, 32);
    nvn_gpu_pass_end(c);
}

int main(int argc, char **argv) {
    if (argc != 3) return 2;
    dq = atoi(argv[2]);
    struct s2a_vk_device device;
    char why[256];
    if (s2a_vk_device_create(&device, why, sizeof why)) { fprintf(stderr,"%s\n",why); return 2; }
    const nvn_gpu_open_desc open = {.host_device=&device, .app_label="depth-replaced-latez"};
    GPU(nvn_gpu_open(&open, &err));

    nvn_gpu_shader vs = shader(argv[1], "fullscreen", NVN_GPU_SH_VS, NULL);
    nvn_gpu_shader equal = shader(argv[1], "equal", NVN_GPU_SH_VS, NULL);
    nvn_gpu_shader far = shader(argv[1], "far", NVN_GPU_SH_VS, NULL);
    nvn_gpu_shader fs = shader(argv[1], "consumer", NVN_GPU_SH_FS, NULL);
    nvn_gpu_shader writer = shader(argv[1], "writer", NVN_GPU_SH_FS, NULL);
    nvn_gpu_shader early = shader(argv[1], "early", NVN_GPU_SH_FS, NULL);
    const nvn_gpu_layout_ent bind = {.binding=0, .cls=NVN_GPU_RES_SSBO, .access=NVN_GPU_ACC_R|NVN_GPU_ACC_W,
        .count=1, .stages=1u<<NVN_GPU_SH_FS};
    const nvn_gpu_layout layout = {.ent=&bind,.nent=1};
    nvn_gpu_shader effects = shader(argv[1], "effects", NVN_GPU_SH_FS, &layout);
    const nvn_gpu_pipe_desc pd_write = recipe(vs, writer, 1, 0);
    const nvn_gpu_pipe_desc pd_read = recipe(vs, fs, 0, 1);
    nvn_gpu_pipe writer_pipe = pipeline(&pd_write);
    nvn_gpu_tex depth = image(NVN_FORMAT_DEPTH32F, 2, 2);
    nvn_gpu_tex color = image(NVN_FORMAT_RGBA8, 1, 1);
    nvn_gpu_view d0 = slice(depth, 0, 0), d1 = slice(depth, 0, 1), mip1 = slice(depth, 1, 0);
    nvn_gpu_view cv = slice(color, 0, 0);
    nvn_gpu_buf readback = NULL;
    GPU(nvn_gpu_buf_create(16, NVN_GPU_MEM_SHARED, NULL, &readback, &err));

    nvn_gpu_cmd c = command();
    expect(c, d0, 32, &pd_read, 0, "never written starts clean");
    paint(c, d0, writer_pipe);
    expect(c, d0, 32, &pd_read, 1, "pending producer selects consumer variant");
    expect(c, d1, 32, &pd_read, 0, "other layer remains clean");
    expect(c, mip1, 16, &pd_read, 0, "other mip remains clean");
    nvn_gpu_cmd_abort(c);

    c = command();
    expect(c, d0, 32, &pd_read, 0, "aborted writer is not published");
    paint(c, d0, writer_pipe);
    submit(c);

    c = command();
    expect(c, d0, 32, &pd_read, 1, "submitted producer selects consumer variant");
    nvn_gpu_pipe_desc exempt = pd_read;
    exempt.st[NVN_GPU_SH_FS].sh = writer;
    expect(c, d0, 32, &exempt, 0, "producer FS exempt");
    exempt.st[NVN_GPU_SH_FS].sh = early;
    expect(c, d0, 32, &exempt, 0, "early FS exempt");
    exempt.st[NVN_GPU_SH_FS].sh = effects;
    expect(c, d0, 32, &exempt, 0, "storage side effects exempt");
    exempt = pd_read;
    exempt.ds.df = NVN_DEPTH_FUNC_ALWAYS;
    expect(c, d0, 32, &exempt, 0, "ALWAYS exempt");
    exempt = pd_read;
    exempt.ds.dw = 1;
    expect(c, d0, 32, &exempt, 0, "depth-writing consumer exempt");
    nvn_gpu_clear_view(c, d1, (const float[4]){1,0,0,0}, NULL, 0);
    expect(c, d0, 32, &pd_read, 1, "clearing other layer keeps mark");
    pass(c, d0, NULL, NVN_GPU_LOAD_LOAD, 32);
    nvn_gpu_clear partial = {.color=-1, .depth=1, .depth_value=0.5f, .x=0, .y=0, .w=4, .h=4};
    nvn_gpu_clear_rect(c, &partial);
    nvn_gpu_pass_end(c);
    expect(c, d0, 32, &pd_read, 1, "partial clear keeps mark");
    submit(c);

    nvn_gpu_pipe base = pipeline(&pd_read);
    for (int arm = 0; arm < 3; arm++) {
        c = command();
        pass(c, d0, cv, NVN_GPU_LOAD_LOAD, 32);
        nvn_gpu_pipe_desc pd = pd_read;
        if (arm) pd.st[NVN_GPU_SH_VS].sh = arm == 1 ? equal : far;
        const int late = needed(c, &pd);
        CHECK(late, "LOAD read-only consumer needs variant");
#if S2A_TEST_DEPTH_LATEZ_FIELD
        pd.late_depth = late;
#endif
        const unsigned before = depth_modules;
        const unsigned builds_before = depth_pipeline_builds;
        nvn_gpu_pipe selected = pipeline(&pd);
        if (!arm) {
            CHECK(selected != base, "variant pipe key differs from baseline");
            CHECK(depth_modules == before + 1, "variant shader writes fragment depth");
            CHECK(depth_pipeline_builds > builds_before, "variant shader reaches graphics pipeline or fragment library");
        }
        draw(c, selected, 32);
        nvn_gpu_pass_end(c);
        const NVNcopyRegion roi = {0,0,0,4,1,1};
        nvn_gpu_copy_tex_buf(c, color, 0, 0, &roi, readback, 0, 16, 16);
        submit(c);
        const unsigned char *pixels = nvn_gpu_buf_cpu(readback);
        int correct = pixels != NULL;
        for (unsigned i = 0; correct && i < 4; i++)
            correct = pixels[4*i] == (arm == 2 ? 0 : 255) && pixels[4*i+3] == 255;
        CHECK(correct, "variant preserves depth compare and pixel result");
    }

    c = command();
    pass(c, d0, NULL, NVN_GPU_LOAD_CLEAR, 32);
    nvn_gpu_pass_end(c);
    expect(c, d0, 32, &pd_read, 0, "whole render-pass clear removes mark");
    nvn_gpu_cmd_abort(c);
    c = command();
    expect(c, d0, 32, &pd_read, 1, "aborted clear preserves published mark");
    nvn_gpu_clear_view(c, d0, (const float[4]){1,0,0,0}, NULL, 0);
    expect(c, d0, 32, &pd_read, 0, "whole image clear removes mark");
    submit(c);
    c = command();
    paint(c, d0, writer_pipe);
    pass(c, d0, NULL, NVN_GPU_LOAD_LOAD, 32);
    const nvn_gpu_clear whole = {.color=-1,.depth=1,.depth_value=1,.w=32,.h=32};
    nvn_gpu_clear_rect(c, &whole);
    nvn_gpu_pass_end(c);
    expect(c, d0, 32, &pd_read, 0, "whole in-pass depth clear removes mark");
    submit(c);
    // 通道外清（纯清零通道改走 vkCmdClearDepthStencilImage）：只清模板不撤标记，清深度撤标记。
    //   只清模板要带模板的深度图（纯深度图上后端按格式拒收，那是对的），读写管线同格式
    const nvn_gpu_pipe_desc pd_write_ds = recipe_fmt(vs, writer, 1, 0, NVN_FORMAT_DEPTH32F_STENCIL8);
    const nvn_gpu_pipe_desc pd_read_ds = recipe_fmt(vs, fs, 0, 1, NVN_FORMAT_DEPTH32F_STENCIL8);
    nvn_gpu_pipe writer_ds = pipeline(&pd_write_ds);
    nvn_gpu_tex dstex = image(NVN_FORMAT_DEPTH32F_STENCIL8, 1, 1);
    nvn_gpu_view s0 = slice(dstex, 0, 0);
    c = command();
    CHECK(!nvn_gpu_clear_att_image(c, d0, VK_IMAGE_ASPECT_STENCIL_BIT, NULL, 1.0f, 0), "stencil clear on depth-only image refused");
    paint(c, s0, writer_ds);
    CHECK(nvn_gpu_clear_att_image(c, s0, VK_IMAGE_ASPECT_STENCIL_BIT, NULL, 1.0f, 0), "outside stencil clear accepted");
    expect(c, s0, 32, &pd_read_ds, 1, "outside stencil-only clear keeps mark");
    CHECK(nvn_gpu_clear_att_image(c, s0, VK_IMAGE_ASPECT_DEPTH_BIT, NULL, 1.0f, 0), "outside depth clear accepted");
    expect(c, s0, 32, &pd_read_ds, 0, "outside depth clear removes mark");
    submit(c);

    nvn_gpu_buf_release(readback, NULL, NULL);
    nvn_gpu_view_release(cv); nvn_gpu_view_release(mip1); nvn_gpu_view_release(d1); nvn_gpu_view_release(d0);
    nvn_gpu_view_release(s0); nvn_gpu_tex_release(dstex);
    nvn_gpu_tex_release(color); nvn_gpu_tex_release(depth);
    nvn_gpu_shader_release(effects); nvn_gpu_shader_release(early); nvn_gpu_shader_release(writer);
    nvn_gpu_shader_release(fs); nvn_gpu_shader_release(far); nvn_gpu_shader_release(equal); nvn_gpu_shader_release(vs);
    GPU(nvn_gpu_close(S2A_TEST_FENCE_NS, &err));
    REQUIRE(!s2a_vk_device_destroy(&device, 1));
    printf("depth-replaced-latez DQ=%d checks=%u failures=%u\n", dq, checks, failures);
    return failures != 0;
}
