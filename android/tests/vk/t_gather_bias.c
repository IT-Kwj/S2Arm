// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 纹素值为 y * W + x。用同一份输入核对偏移开关两档的完整四元组。
#include <vulkan/vulkan.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CK(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { printf("FAIL %s = %d (line %d)\n", #x, (int)r_, __LINE__); exit(2); } } while (0)
enum { W = 16, H = 8, L = 1 };
static VkDevice d; static VkPhysicalDevice pd; static VkQueue q; static uint32_t qf; static VkCommandPool cp;
static uint32_t mem_type(uint32_t bits, VkMemoryPropertyFlags want) {
    VkPhysicalDeviceMemoryProperties mp; vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
        if ((bits >> i & 1) && (mp.memoryTypes[i].propertyFlags & want) == want) return i;
    printf("FAIL no memory type\n"); exit(2);
}
typedef struct { VkBuffer b; VkDeviceMemory m; void *p; } buf_t;
static buf_t buf(VkDeviceSize n, VkBufferUsageFlags u) {
    buf_t r; VkBufferCreateInfo bi = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = n, .usage = u };
    CK(vkCreateBuffer(d, &bi, NULL, &r.b)); VkMemoryRequirements mr; vkGetBufferMemoryRequirements(d, r.b, &mr);
    VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size,
        .memoryTypeIndex = mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) };
    CK(vkAllocateMemory(d, &ai, NULL, &r.m)); CK(vkBindBufferMemory(d, r.b, r.m, 0)); CK(vkMapMemory(d, r.m, 0, VK_WHOLE_SIZE, 0, &r.p));
    return r;
}
static VkCommandBuffer cmd_begin(void) {
    VkCommandBufferAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = cp, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1 };
    VkCommandBuffer c; CK(vkAllocateCommandBuffers(d, &ai, &c));
    VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    CK(vkBeginCommandBuffer(c, &bi)); return c;
}
static void cmd_end(VkCommandBuffer c) {
    CK(vkEndCommandBuffer(c)); VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &c };
    CK(vkQueueSubmit(q, 1, &si, VK_NULL_HANDLE)); CK(vkQueueWaitIdle(q)); vkFreeCommandBuffers(d, cp, 1, &c);
}
static uint32_t *load(const char *path, size_t *nw) {
    FILE *f = fopen(path, "rb"); if (!f) { perror(path); exit(2); }
    if (fseek(f, 0, SEEK_END)) exit(2);
    long n = ftell(f);
    if (n < 20 || n % 4 || fseek(f, 0, SEEK_SET)) exit(2);
    uint32_t *w = malloc(n); if (!w || fread(w, 1, n, f) != (size_t)n) exit(2); fclose(f); *nw = (size_t)n / 4; return w;
}
static VkPipeline make_pipe(const uint32_t *code, size_t nw, VkPipelineLayout pl) {
    VkShaderModuleCreateInfo si = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = nw * 4, .pCode = code };
    VkShaderModule m; CK(vkCreateShaderModule(d, &si, NULL, &m));
    VkComputePipelineCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main" }, .layout = pl };
    VkPipeline p; CK(vkCreateComputePipelines(d, VK_NULL_HANDLE, 1, &ci, NULL, &p)); vkDestroyShaderModule(d, m, NULL); return p;
}
static void release_buf(buf_t b) {
    vkUnmapMemory(d, b.m);
    vkDestroyBuffer(d, b.b, NULL);
    vkFreeMemory(d, b.m, NULL);
}
int main(int argc, char **argv) {
    if (argc != 3) return 64;
    VkApplicationInfo ai = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_1 };
    const char *validation = "VK_LAYER_KHRONOS_validation";
    VkInstanceCreateInfo ici = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &ai,
        .enabledLayerCount = 1, .ppEnabledLayerNames = &validation };
    VkInstance inst; CK(vkCreateInstance(&ici, NULL, &inst));
    uint32_t np = 1; VkResult er = vkEnumeratePhysicalDevices(inst, &np, &pd); if ((er && er != VK_INCOMPLETE) || !np) { printf("FAIL no device\n"); return 2; }
    VkPhysicalDeviceProperties props; vkGetPhysicalDeviceProperties(pd, &props);
    uint32_t nq = 0; vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, NULL); VkQueueFamilyProperties qp[16]; if (nq > 16) nq = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, qp); for (qf = 0; qf < nq && !(qp[qf].queueFlags & VK_QUEUE_COMPUTE_BIT); qf++) {}
    if (qf == nq) return 2;
    float pri = 1.f; VkDeviceQueueCreateInfo qci = { .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = qf, .queueCount = 1, .pQueuePriorities = &pri };
    VkDeviceCreateInfo dci = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qci };
    CK(vkCreateDevice(pd, &dci, NULL, &d)); vkGetDeviceQueue(d, qf, 0, &q);
    VkCommandPoolCreateInfo pci = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = qf };
    CK(vkCreateCommandPool(d, &pci, NULL, &cp));
    VkImageCreateInfo ii = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R32_SFLOAT,
        .extent = {W, H, 1}, .mipLevels = 1, .arrayLayers = L, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT };
    VkImage img; CK(vkCreateImage(d, &ii, NULL, &img)); VkMemoryRequirements mr; vkGetImageMemoryRequirements(d, img, &mr);
    VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = mem_type(mr.memoryTypeBits, 0) };
    VkDeviceMemory im; CK(vkAllocateMemory(d, &mai, NULL, &im)); CK(vkBindImageMemory(d, img, im, 0));
    float data[H][W];
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) data[y][x] = (float)(y * W + x);
    buf_t st = buf(sizeof data, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    memcpy(st.p, data, sizeof data);
    VkCommandBuffer c = cmd_begin();
    VkImageMemoryBarrier b1 = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = img, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, L} };
    vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b1);
    VkBufferImageCopy bic = { .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, L}, .imageExtent = {W, H, 1} };
    vkCmdCopyBufferToImage(c, st.b, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bic);
    VkImageMemoryBarrier b2 = b1; b2.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; b2.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    b2.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; b2.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, NULL, 0, NULL, 1, &b2);
    cmd_end(c);
    VkImageViewCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = img, .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = VK_FORMAT_R32_SFLOAT, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, L} };
    VkImageView view; CK(vkCreateImageView(d, &vi, NULL, &view));
    buf_t out = buf(sizeof(float) * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    VkDescriptorSetLayoutBinding lb[] = {
        {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL} };
    VkDescriptorSetLayoutCreateInfo lci = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 2, .pBindings = lb };
    VkDescriptorSetLayout dsl; CK(vkCreateDescriptorSetLayout(d, &lci, NULL, &dsl));
    VkPipelineLayoutCreateInfo pli = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &dsl };
    VkPipelineLayout pl; CK(vkCreatePipelineLayout(d, &pli, NULL, &pl));
    VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1}};
    VkDescriptorPoolCreateInfo dpi = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1, .poolSizeCount = 2, .pPoolSizes = ps };
    VkDescriptorPool dp; CK(vkCreateDescriptorPool(d, &dpi, NULL, &dp));
    VkDescriptorSetAllocateInfo dai = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = dp, .descriptorSetCount = 1, .pSetLayouts = &dsl };
    VkDescriptorSet ds; CK(vkAllocateDescriptorSets(d, &dai, &ds));
    VkSamplerCreateInfo sci = { .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
        .magFilter = VK_FILTER_NEAREST, .minFilter = VK_FILTER_NEAREST };
    VkSampler smp; CK(vkCreateSampler(d, &sci, NULL, &smp));
    VkDescriptorImageInfo dii = { smp, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    VkDescriptorBufferInfo dbi = {out.b, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet wr[] = {
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = 0, .descriptorCount = 1,
          .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &dii },
        { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = 1, .descriptorCount = 1,
          .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &dbi } };
    vkUpdateDescriptorSets(d, 2, wr, 0, NULL);
    int bad = 0;
    printf("%s subTexelPrecisionBits=%u\n", props.deviceName, props.limits.subTexelPrecisionBits);
    for (int pass = 0; pass < 2; pass++) {
        size_t nw;
        uint32_t *code = load(argv[pass+1], &nw);
        VkPipeline pipe = make_pipe(code, nw, pl);
        free(code);
        memset(out.p, 0, 4 * sizeof(float));
        c = cmd_begin();
        vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
        vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &ds, 0, NULL);
        vkCmdDispatch(c, 1, 1, 1);
        VkMemoryBarrier mb = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT };
        vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
        cmd_end(c);
        const int x = 4 + pass, y = 2 + pass;
        const float expected[] = {data[y+1][x], data[y+1][x+1], data[y][x+1], data[y][x]};
        const float *got = out.p;
        printf("bias=%d expected.w=%.0f (%d,%d) got=(%.0f,%.0f,%.0f,%.0f)\n", pass, expected[3], x, y, got[0], got[1], got[2], got[3]);
        if (memcmp(got, expected, sizeof expected)) bad++;
        vkDestroyPipeline(d, pipe, NULL);
    }
    vkDestroyDescriptorPool(d, dp, NULL);
    vkDestroyPipelineLayout(d, pl, NULL);
    vkDestroyDescriptorSetLayout(d, dsl, NULL);
    vkDestroySampler(d, smp, NULL);
    vkDestroyImageView(d, view, NULL);
    vkDestroyImage(d, img, NULL);
    vkFreeMemory(d, im, NULL);
    release_buf(st); release_buf(out);
    vkDestroyCommandPool(d, cp, NULL);
    vkDestroyDevice(d, NULL);
    vkDestroyInstance(inst, NULL);
    printf("gather-bias: %d failures\n", bad);
    return bad != 0;
}
