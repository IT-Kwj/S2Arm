#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "direct/input_identity.h"
#include "direct/texture_facts.h"

static const char *const formats[] = {
    "R8Unorm", "R8Snorm", "R8Uint", "R8Sint",
    "R16Float", "R16Unorm", "R16Snorm", "R16Uint", "R16Sint", "R32Float", "R32Uint", "R32Sint",
    "R8G8Unorm", "R8G8Snorm", "R8G8Uint", "R8G8Sint",
    "R16G16Float", "R16G16Unorm", "R16G16Snorm", "R16G16Uint", "R16G16Sint", "R32G32Float", "R32G32Uint", "R32G32Sint",
    "R8G8B8A8Unorm", "R8G8B8A8Snorm", "R8G8B8A8Uint", "R8G8B8A8Sint",
    "R16G16B16A16Float", "R16G16B16A16Unorm", "R16G16B16A16Snorm", "R16G16B16A16Uint", "R16G16B16A16Sint",
    "R32G32B32A32Float", "R32G32B32A32Uint", "R32G32B32A32Sint",
    "R10G10B10A2Unorm", "R10G10B10A2Uint", "R11G11B10Float", "Unknown", "Bgra8Unorm",
};
static const char *const targets[] = {
    "1d", "2d", "3d", "1d-array", "2d-array", "2d-ms", "2d-ms-array", "cube", "cube-array", "2d", "buffer",
};
static unsigned compares;
// Only texture_facts.c is compiled with strcmp redirected here.
int counted_strcmp(const char *a, const char *b) { ++compares; return strcmp(a, b); }

#define REQUIRE(cond, message) do { if (!(cond)) { fprintf(stderr, "FAIL: %s\n", message); return 1; } } while (0)

int main(int argc, char **argv) {
    struct s2a_compile_graphics_src gfx = {.topology = "Triangles"};
    struct s2a_compile_texture_src textures[S2A_COMPILE_TEXTURE_MAX];
    struct s2a_input_identity in = {.stage_mask=3, .source_present=3, .gfx=&gfx, .textures=textures,
                                    .source_code_bytes={112,112}, .source_control_bytes={1888,1888},
                                    .direct_abi=1, .translator_closure="texture-fact-compat"};
    struct s2a_nvn_texture_fact empty[2];
    unsigned worst = 0;
    for (unsigned fi = 0; fi < sizeof formats / sizeof *formats; ++fi) {
        for (unsigned ti = 0; ti < sizeof targets / sizeof *targets; ++ti) {
            uint16_t fmt = UINT16_MAX;
            uint8_t target = UINT8_MAX;
            compares = 0;
            REQUIRE(!s2a_nvn_texture_format_index(formats[fi], &fmt) && fmt == fi, "canonical format index");
            if (compares > worst) worst = compares;
            compares = 0;
            REQUIRE(!s2a_nvn_texture_target_index(targets[ti], &target) && target == (ti == 9 ? 1 : ti),
                    "canonical target index including RECTANGLE");
            if (compares > worst) worst = compares;
            textures[in.texture_count++] = (struct s2a_compile_texture_src){
                .stage=fi < 20 ? "vs" : "fs", .handle=8 + 2 * (fi * 11 + ti),
                .cbuf_slot=ti % 2 ? 2 : -1, .separate=ti % 2, .sampler_type=targets[ti],
                .format=formats[fi], .is_buffer=(ti == 10), .normalized=(ti != 9), .array_length=1,
            };
        }
    }
    for (int i = 0; i < 2; ++i) {
        memset(&empty[i], 0xaf, sizeof empty[i]);
        REQUIRE(s2a_nvn_default_texture_fact(10 + i, 10, 1, &empty[i]) == (i == 0), "unbound pool classification");
        textures[in.texture_count++] = (struct s2a_compile_texture_src){
            .stage="fs", .handle=2 * i, .cbuf_slot=2, .format=empty[i].format, .sampler_type=empty[i].sampler_type,
            .is_buffer=empty[i].is_buffer, .normalized=empty[i].normalized, .separate=1, .array_length=empty[i].array_length,
        };
    }
    REQUIRE(s2a_nvn_texture_format_at(sizeof formats / sizeof *formats, NULL, NULL) < 0, "all formats covered");
    REQUIRE(s2a_nvn_texture_target_at(sizeof targets / sizeof *targets, NULL) < 0, "all targets covered");
    for (unsigned i = 0; i < sizeof formats / sizeof *formats; ++i) {
        const char *name = NULL;
        REQUIRE(!s2a_nvn_texture_format_at(i, NULL, &name) && !strcmp(name, formats[i]), "format table order");
    }
    for (unsigned i = 0; i < sizeof targets / sizeof *targets; ++i) {
        const char *name = NULL;
        REQUIRE(!s2a_nvn_texture_target_at(i, &name) && !strcmp(name, targets[i]), "target table order");
    }
    uint16_t fmt = 1234;
    uint8_t target = 123;
    REQUIRE(s2a_nvn_texture_format_index("unknown", &fmt) < 0 && fmt == 1234, "invalid format preserves output");
    REQUIRE(s2a_nvn_texture_target_index("2d-array!", &target) < 0 && target == 123, "invalid target preserves output");
    uint8_t actual[S2A_INPUT_IDENTITY_MAX], golden[S2A_INPUT_IDENTITY_MAX];
    size_t bytes;
    REQUIRE(!s2a_input_identity_encode(&in, actual, sizeof actual, &bytes), "encode format/target/default/c2 matrix");
    if (argc == 2 && !strcmp(argv[1], "--emit")) return fwrite(actual, 1, bytes, stdout) != bytes;
    REQUIRE(argc == 2, "expected canonical fixture path");
    FILE *f = fopen(argv[1], "rb");
    REQUIRE(f, "open canonical fixture");
    size_t got = fread(golden, 1, sizeof golden, f);
    REQUIRE(!ferror(f) && fgetc(f) == EOF && fclose(f) == 0 && got == bytes &&
            !memcmp(actual, golden, got), "S2AI1 bytes equal pre-optimization fixture");
    printf("S2AI1 matrix: %zu bytes equal, worst lookup %u string comparisons\n", bytes, worst);
    REQUIRE(worst <= 1, "name lookup verifies at most one candidate");
    return 0;
}
