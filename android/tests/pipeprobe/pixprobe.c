// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// pixprobe.c — draw one pixel with a fragment SPIR-V module on a real Vulkan device and read it back, case by case.
//   pixprobe <frag.spv> <cases.txt> [--words <set>:<binding>]
// cases.txt: one case per line, "<id> <u32> <u32> ...": the words go into the uniform buffer at --words (default 0:4,
// constant buffer 3 in both the pack layout (DshVk, _b.json) and the shader_cases translator accessor: cbuf i -> binding
// i + 1), from word 0, rest of the buffer zero. Every other uniform / storage buffer the module declares (reflected
// with pipeprobe_spv.h, the same reflection the pipeline probe uses) is bound to a zero-filled buffer.
// Target: 1x1, format from Output Location 0 (uint / sint -> R32G32B32A32_UINT / _SINT, float -> R32G32B32A32_SFLOAT),
// cleared to 0xDEADBEEF in every channel before each case, so "nothing written" never reads as a plausible value.
// Output: first line "device <name> driver <driverVersion> api <x.y.z>", then per case "<id> <c0> <c1> <c2> <c3>"
// (raw 32-bit words, decimal). Judging is left to the caller, whose expectations do not come from this program.
// Refused (exit 3, reason on stderr), never guessed: user Input variables (the paired vertex shader writes only
// gl_Position), images / samplers, push constants, no uvec4/ivec4/vec4 at Location 0.
// Runs on Android (android/tools/pipeprobe.py pixel) and on Linux lavapipe (tests/switch_chain_vk_test.sh).
#include <vulkan/vulkan.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"   // pipeprobe_spv.h also carries the vertex-shader emitter this program does not use
#include "pipeprobe_spv.h"
#pragma GCC diagnostic pop
#include "pixprobe_vs.h"

#define CK(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { fprintf(stderr, "FAIL %s = %d (line %d)\n", #x, r_, __LINE__); exit(2); } } while (0)
#define MAXD 32

static void refuse(const char *why) { fprintf(stderr, "refused: %s\n", why); exit(3); }

static uint32_t *read_words(const char *p, size_t *nb) {
    FILE *f = fopen(p, "rb");
    if (!f) { perror(p); exit(2); }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    uint32_t *w = n > 0 && n % 4 == 0 ? malloc((size_t)n) : NULL;
    if (!w || fread(w, 1, (size_t)n, f) != (size_t)n) { fprintf(stderr, "cannot read %s as SPIR-V words\n", p); exit(2); }
    fclose(f); *nb = (size_t)n; return w;
}

static uint32_t mem_type(VkPhysicalDevice pd, uint32_t bits, VkMemoryPropertyFlags want) {
    VkPhysicalDeviceMemoryProperties mp; vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) return i;
    fprintf(stderr, "no memory type with flags 0x%x\n", want); exit(2);
}

struct buf { VkBuffer b; VkDeviceMemory m; void *p; };
static struct buf mkbuf(VkPhysicalDevice pd, VkDevice d, VkDeviceSize n, VkBufferUsageFlags u) {
    struct buf r;
    VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = n, .usage = u};
    CK(vkCreateBuffer(d, &bi, NULL, &r.b));
    VkMemoryRequirements mr; vkGetBufferMemoryRequirements(d, r.b, &mr);
    VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size,
        .memoryTypeIndex = mem_type(pd, mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)};
    CK(vkAllocateMemory(d, &ai, NULL, &r.m)); CK(vkBindBufferMemory(d, r.b, r.m, 0));
    CK(vkMapMemory(d, r.m, 0, VK_WHOLE_SIZE, 0, &r.p)); memset(r.p, 0, (size_t)n);
    return r;
}

static VkShaderModule mkmod(VkDevice d, const uint32_t *w, size_t nb) {
    VkShaderModuleCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = nb, .pCode = w};
    VkShaderModule m; CK(vkCreateShaderModule(d, &ci, NULL, &m)); return m;
}

int main(int argc, char **argv) {
    uint32_t wset = 0, wbind = 4;
    if (!(argc == 3 || (argc == 5 && !strcmp(argv[3], "--words") && sscanf(argv[4], "%u:%u", &wset, &wbind) == 2))) {
        fprintf(stderr, "usage: pixprobe <frag.spv> <cases.txt> [--words <set>:<binding>]\n"); return 2;
    }
    // ---- module: reflect before touching the device, so a refused layout never reaches the driver
    size_t fnb; uint32_t *fw = read_words(argv[1], &fnb);
    struct pp_mod m = {0}; char why[256];
    if (pp_parse(&m, fw, (uint32_t)(fnb / 4))) refuse("SPIR-V does not parse");
    if (m.model != 4) refuse("not a fragment module");
    struct pp_loc in[32], out[32]; uint32_t nin = 0, nout = 0;
    if (pp_locations(&m, 1, in, &nin, why, sizeof why)) refuse(why);
    for (uint32_t i = 0; i < nin; i++) if (in[i].used) refuse("fragment has user Input variables");
    if (pp_locations(&m, 3, out, &nout, why, sizeof why)) refuse(why);
    if (!nout || !out[0].used || out[0].comps != 4 || out[0].width != 32) refuse("Location 0 is not a 32-bit 4-component output");
    for (uint32_t i = 1; i < nout; i++) if (out[i].used) refuse("more than one colour output");
    if (pp_push_bytes(&m)) refuse("push constants");
    struct pp_desc ds[MAXD]; uint32_t nd = 0;
    if (pp_descriptors(&m, ds, MAXD, &nd, why, sizeof why)) refuse(why);
    int words_at = -1; uint32_t nset = 0;
    for (uint32_t i = 0; i < nd; i++) {
        if (ds[i].type != PP_D_UNIFORM_BUFFER && ds[i].type != PP_D_STORAGE_BUFFER) refuse("images / samplers are not supported");
        if (ds[i].count != 1) refuse("descriptor arrays are not supported");
        if (ds[i].set >= 8) refuse("descriptor set >= 8");
        if (ds[i].set + 1 > nset) nset = ds[i].set + 1;
        if (ds[i].set == wset && ds[i].binding == wbind) {
            if (ds[i].type != PP_D_UNIFORM_BUFFER) refuse("--words target is not a uniform buffer");
            words_at = (int)i;
        }
    }
    if (words_at < 0) fprintf(stderr, "note: module declares no uniform buffer at %u:%u; case words are not visible to it\n", wset, wbind);
    VkFormat fmt = out[0].kind == PP_K_FLOAT ? VK_FORMAT_R32G32B32A32_SFLOAT : out[0].kind == PP_K_SINT ? VK_FORMAT_R32G32B32A32_SINT : VK_FORMAT_R32G32B32A32_UINT;

    // ---- device
    VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_1};
    VkInstanceCreateInfo ici = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    VkInstance inst; CK(vkCreateInstance(&ici, NULL, &inst));
    uint32_t n = 1; VkPhysicalDevice pd; VkResult er = vkEnumeratePhysicalDevices(inst, &n, &pd);
    if ((er != VK_SUCCESS && er != VK_INCOMPLETE) || !n) { fprintf(stderr, "no Vulkan device\n"); return 2; }
    VkPhysicalDeviceProperties pp; vkGetPhysicalDeviceProperties(pd, &pp);
    printf("device %s driver %u api %u.%u.%u\n", pp.deviceName, pp.driverVersion, VK_VERSION_MAJOR(pp.apiVersion),
           VK_VERSION_MINOR(pp.apiVersion), VK_VERSION_PATCH(pp.apiVersion));
    uint32_t nq = 0; vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, NULL);
    VkQueueFamilyProperties qf[16]; if (nq > 16) nq = 16; vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, qf);
    uint32_t q = 0; while (q < nq && !(qf[q].queueFlags & VK_QUEUE_GRAPHICS_BIT)) q++;
    if (q == nq) { fprintf(stderr, "no graphics queue\n"); return 2; }
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = q, .queueCount = 1, .pQueuePriorities = &prio};
    VkPhysicalDeviceFeatures have; vkGetPhysicalDeviceFeatures(pd, &have);
    VkPhysicalDeviceFeatures en = {.shaderInt64 = have.shaderInt64, .shaderInt16 = have.shaderInt16, .shaderFloat64 = have.shaderFloat64,
                                   .fragmentStoresAndAtomics = have.fragmentStoresAndAtomics};
    VkDeviceCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qci, .pEnabledFeatures = &en};
    VkDevice d; CK(vkCreateDevice(pd, &dci, NULL, &d));
    VkQueue queue; vkGetDeviceQueue(d, q, 0, &queue);

    // ---- buffers: one per reflected binding; the --words one is refilled per case
    const VkDeviceSize ubo = pp.limits.maxUniformBufferRange < 65536 ? pp.limits.maxUniformBufferRange : 65536;
    struct buf bufs[MAXD];
    for (uint32_t i = 0; i < nd; i++)
        bufs[i] = mkbuf(pd, d, ubo, ds[i].type == PP_D_UNIFORM_BUFFER ? VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT : VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    struct buf rb = mkbuf(pd, d, 16, VK_BUFFER_USAGE_TRANSFER_DST_BIT);

    // ---- 1x1 target
    VkImageCreateInfo ii = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = fmt,
        .extent = {1, 1, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT};
    VkImage img; CK(vkCreateImage(d, &ii, NULL, &img));
    VkMemoryRequirements mr; vkGetImageMemoryRequirements(d, img, &mr);
    VkMemoryAllocateInfo mai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size,
        .memoryTypeIndex = mem_type(pd, mr.memoryTypeBits, 0)};
    VkDeviceMemory im; CK(vkAllocateMemory(d, &mai, NULL, &im)); CK(vkBindImageMemory(d, img, im, 0));
    VkImageViewCreateInfo vci = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = img, .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = fmt, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    VkImageView iv; CK(vkCreateImageView(d, &vci, NULL, &iv));
    VkAttachmentDescription ad = {.format = fmt, .samples = VK_SAMPLE_COUNT_1_BIT, .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED, .finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL};
    VkAttachmentReference ar = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sp = {.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS, .colorAttachmentCount = 1, .pColorAttachments = &ar};
    VkSubpassDependency dep = {.srcSubpass = 0, .dstSubpass = VK_SUBPASS_EXTERNAL, .srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT, .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT};
    VkRenderPassCreateInfo rpi = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .attachmentCount = 1, .pAttachments = &ad,
        .subpassCount = 1, .pSubpasses = &sp, .dependencyCount = 1, .pDependencies = &dep};
    VkRenderPass rp; CK(vkCreateRenderPass(d, &rpi, NULL, &rp));
    VkFramebufferCreateInfo fbi = {.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = rp, .attachmentCount = 1, .pAttachments = &iv,
        .width = 1, .height = 1, .layers = 1};
    VkFramebuffer fb; CK(vkCreateFramebuffer(d, &fbi, NULL, &fb));

    // ---- descriptor sets 0..nset-1 (empty layouts fill the gaps)
    VkDescriptorSetLayout dsl[8]; VkDescriptorSet dset[8];
    for (uint32_t s = 0; s < nset; s++) {
        VkDescriptorSetLayoutBinding lb[MAXD]; uint32_t nb = 0;
        for (uint32_t i = 0; i < nd; i++) if (ds[i].set == s)
            lb[nb++] = (VkDescriptorSetLayoutBinding){ds[i].binding, ds[i].type == PP_D_UNIFORM_BUFFER ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                                      1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
        VkDescriptorSetLayoutCreateInfo dli = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = nb, .pBindings = lb};
        CK(vkCreateDescriptorSetLayout(d, &dli, NULL, &dsl[s]));
    }
    VkPipelineLayoutCreateInfo pli = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = nset, .pSetLayouts = dsl};
    VkPipelineLayout pl; CK(vkCreatePipelineLayout(d, &pli, NULL, &pl));
    if (nset) {
        VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, MAXD}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, MAXD}};
        VkDescriptorPoolCreateInfo dpi = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = nset, .poolSizeCount = 2, .pPoolSizes = ps};
        VkDescriptorPool dp; CK(vkCreateDescriptorPool(d, &dpi, NULL, &dp));
        VkDescriptorSetAllocateInfo dai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = dp, .descriptorSetCount = nset, .pSetLayouts = dsl};
        CK(vkAllocateDescriptorSets(d, &dai, dset));
        VkDescriptorBufferInfo bis[MAXD]; VkWriteDescriptorSet wr[MAXD];
        for (uint32_t i = 0; i < nd; i++) {
            bis[i] = (VkDescriptorBufferInfo){bufs[i].b, 0, VK_WHOLE_SIZE};
            wr[i] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = dset[ds[i].set], .dstBinding = ds[i].binding,
                .descriptorCount = 1, .descriptorType = ds[i].type == PP_D_UNIFORM_BUFFER ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                .pBufferInfo = &bis[i]};
        }
        vkUpdateDescriptorSets(d, nd, wr, 0, NULL);
    }

    // ---- pipeline
    VkShaderModule vsm = mkmod(d, PIXPROBE_VS, sizeof PIXPROBE_VS), fsm = mkmod(d, fw, fnb);
    VkPipelineShaderStageCreateInfo st[2] = {
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vsm, .pName = "main"},
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fsm, .pName = "main"}};
    VkPipelineVertexInputStateCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkViewport vp = {0, 0, 1, 1, 0, 1}; VkRect2D sc = {{0, 0}, {1, 1}};
    VkPipelineViewportStateCreateInfo vps = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .pViewports = &vp, .scissorCount = 1, .pScissors = &sc};
    VkPipelineRasterizationStateCreateInfo rs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .polygonMode = VK_POLYGON_MODE_FILL,
        .cullMode = VK_CULL_MODE_NONE, .lineWidth = 1};
    VkPipelineMultisampleStateCreateInfo ms = {.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    VkPipelineColorBlendAttachmentState cba = {.colorWriteMask = 0xf};
    VkPipelineColorBlendStateCreateInfo cb = {.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1, .pAttachments = &cba};
    VkGraphicsPipelineCreateInfo gpi = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .stageCount = 2, .pStages = st, .pVertexInputState = &vi,
        .pInputAssemblyState = &ia, .pViewportState = &vps, .pRasterizationState = &rs, .pMultisampleState = &ms, .pColorBlendState = &cb,
        .layout = pl, .renderPass = rp};
    VkPipeline pipe; CK(vkCreateGraphicsPipelines(d, VK_NULL_HANDLE, 1, &gpi, NULL, &pipe));

    VkCommandPoolCreateInfo cpi = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = q};
    VkCommandPool cp; CK(vkCreateCommandPool(d, &cpi, NULL, &cp));
    VkCommandBufferAllocateInfo cai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = cp, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    VkCommandBuffer cmd; CK(vkAllocateCommandBuffers(d, &cai, &cmd));
    VkFenceCreateInfo fci = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fe; CK(vkCreateFence(d, &fci, NULL, &fe));

    // ---- cases
    FILE *cf = fopen(argv[2], "r"); if (!cf) { perror(argv[2]); return 2; }
    static char line[1 << 16];
    while (fgets(line, sizeof line, cf)) {
        char *s = line, *e; long id = strtol(s, &e, 10); if (e == s) continue; s = e;
        if (words_at >= 0) {
            uint32_t *w = bufs[words_at].p; memset(w, 0, (size_t)ubo); size_t k = 0;
            for (;;) { unsigned long v = strtoul(s, &e, 10); if (e == s) break; s = e;
                       if (k * 4 >= ubo) { fprintf(stderr, "case %ld: more words than the uniform buffer holds\n", id); return 2; } w[k++] = (uint32_t)v; }
        }
        CK(vkResetCommandBuffer(cmd, 0));
        VkCommandBufferBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        CK(vkBeginCommandBuffer(cmd, &bi));
        VkClearValue cv = {.color = {.uint32 = {0xDEADBEEFu, 0xDEADBEEFu, 0xDEADBEEFu, 0xDEADBEEFu}}};
        VkRenderPassBeginInfo rbi = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = rp, .framebuffer = fb, .renderArea = sc, .clearValueCount = 1, .pClearValues = &cv};
        vkCmdBeginRenderPass(cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
        if (nset) vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pl, 0, nset, dset, 0, NULL);
        vkCmdDraw(cmd, 3, 1, 0, 0);
        vkCmdEndRenderPass(cmd);
        VkBufferImageCopy rg = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {1, 1, 1}};
        vkCmdCopyImageToBuffer(cmd, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb.b, 1, &rg);
        VkMemoryBarrier hb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &hb, 0, NULL, 0, NULL);
        CK(vkEndCommandBuffer(cmd));
        VkSubmitInfo si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd};
        CK(vkQueueSubmit(queue, 1, &si, fe)); CK(vkWaitForFences(d, 1, &fe, VK_TRUE, 10000000000ull)); CK(vkResetFences(d, 1, &fe));
        const uint32_t *o = rb.p;
        printf("%ld %u %u %u %u\n", id, o[0], o[1], o[2], o[3]); fflush(stdout);
    }
    fclose(cf);
    vkDeviceWaitIdle(d);
    pp_free(&m);
    return 0;
}
