/*
 * kk-fan-repro: frame time of many small draws inside one dynamic
 * rendering instance, as triangle lists, as triangle fans and both
 * interleaved. No window: offscreen colour + depth, one command buffer a
 * frame, submitted and waited for.
 *
 * Metal has no triangle fans, so KosmicKrisp unrolls a fan draw with a
 * compute dispatch. Since Mesa 0126f4388a5 ("kk: One MTL4CommandBuffer per
 * VkCommandBuffer"), compute work mid render splits the render pass, so a
 * fan-heavy frame costs many times what it did before that commit.
 *
 *   kk-fan-repro [draws] [frames] [width height]
 *   (defaults: 600 draws, 200 frames, 1024x768)
 *
 * Run it once per driver: VK_ICD_FILENAMES=<the driver's ICD json>.
 *
 * SPDX-License-Identifier: MIT
 */
#include <vulkan/vulkan.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "shaders.h"    /* vs_spv[], fs_spv[] from build.sh */

#define FAN_TRIS 6                      /* triangles per draw */
#define FAN_VERTS (FAN_TRIS + 2)
#define LIST_VERTS (FAN_TRIS * 3)

#define CHECK(x)                                                        \
    do {                                                                \
        VkResult r_ = (x);                                              \
        if (r_ != VK_SUCCESS) {                                         \
            fprintf(stderr, "%s:%d: %s = %d\n", __FILE__, __LINE__, #x, r_); \
            exit(1);                                                    \
        }                                                               \
    } while (0)

static VkDevice dev;
static VkPhysicalDevice phys;

static double now_ms(void)
{
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static uint32_t mem_type(uint32_t bits, VkMemoryPropertyFlags want)
{
    VkPhysicalDeviceMemoryProperties mp;

    vkGetPhysicalDeviceMemoryProperties(phys, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
        if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) {
            return i;
        }
    }
    fprintf(stderr, "no memory type for %x\n", want);
    exit(1);
}

static void make_buffer(VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer *buf,
                        VkDeviceMemory *mem, void **map)
{
    VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, size, usage,
                              VK_SHARING_MODE_EXCLUSIVE };
    VkMemoryRequirements mr;

    CHECK(vkCreateBuffer(dev, &bi, NULL, buf));
    vkGetBufferMemoryRequirements(dev, *buf, &mr);
    VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mr.size,
        mem_type(mr.memoryTypeBits,
                 VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) };
    CHECK(vkAllocateMemory(dev, &ai, NULL, mem));
    CHECK(vkBindBufferMemory(dev, *buf, *mem, 0));
    CHECK(vkMapMemory(dev, *mem, 0, size, 0, map));
}

static void make_image(VkFormat fmt, VkImageUsageFlags usage, VkImageAspectFlags aspect,
                       uint32_t w, uint32_t h, VkImage *img, VkImageView *view)
{
    VkImageCreateInfo ii = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
    VkMemoryRequirements mr;
    VkDeviceMemory mem;

    ii.imageType = VK_IMAGE_TYPE_2D;
    ii.format = fmt;
    ii.extent = (VkExtent3D){ w, h, 1 };
    ii.mipLevels = 1;
    ii.arrayLayers = 1;
    ii.samples = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling = VK_IMAGE_TILING_OPTIMAL;
    ii.usage = usage;
    CHECK(vkCreateImage(dev, &ii, NULL, img));
    vkGetImageMemoryRequirements(dev, *img, &mr);
    VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mr.size,
        mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) };
    CHECK(vkAllocateMemory(dev, &ai, NULL, &mem));
    CHECK(vkBindImageMemory(dev, *img, mem, 0));
    VkImageViewCreateInfo vi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
    vi.image = *img;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = fmt;
    vi.subresourceRange = (VkImageSubresourceRange){ aspect, 0, 1, 0, 1 };
    CHECK(vkCreateImageView(dev, &vi, NULL, view));
}

static VkShaderModule shader(const uint32_t *code, size_t size)
{
    VkShaderModuleCreateInfo si = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, size, code };
    VkShaderModule m;

    CHECK(vkCreateShaderModule(dev, &si, NULL, &m));
    return m;
}

static VkPipeline pipeline(VkPipelineLayout layout, VkPrimitiveTopology topo, VkFormat cfmt,
                           VkFormat dfmt)
{
    VkShaderModule vs = shader(vs_spv, sizeof vs_spv), fs = shader(fs_spv, sizeof fs_spv);
    VkPipelineShaderStageCreateInfo st[2] = {
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT, vs, "main" },
        { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main" },
    };
    VkVertexInputBindingDescription vb = { 0, sizeof(float) * 3, VK_VERTEX_INPUT_RATE_VERTEX };
    VkVertexInputAttributeDescription va = { 0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0 };
    VkPipelineVertexInputStateCreateInfo vin = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
                                                 NULL, 0, 1, &vb, 1, &va };
    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                  NULL, 0, topo, VK_FALSE };
    VkPipelineViewportStateCreateInfo vp = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
                                             NULL, 0, 1, NULL, 1, NULL };
    VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo ds = { VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
    ds.depthTestEnable = VK_TRUE;
    ds.depthWriteEnable = VK_TRUE;
    ds.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
    VkPipelineColorBlendAttachmentState cba = { 0 };
    cba.colorWriteMask = 0xf;
    VkPipelineColorBlendStateCreateInfo cb = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
    cb.attachmentCount = 1;
    cb.pAttachments = &cba;
    VkDynamicState dyn[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dy = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, NULL, 0, 2, dyn };
    VkPipelineRenderingCreateInfo ri = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
    ri.colorAttachmentCount = 1;
    ri.pColorAttachmentFormats = &cfmt;
    ri.depthAttachmentFormat = dfmt;
    VkGraphicsPipelineCreateInfo gi = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &ri };
    gi.stageCount = 2;
    gi.pStages = st;
    gi.pVertexInputState = &vin;
    gi.pInputAssemblyState = &ia;
    gi.pViewportState = &vp;
    gi.pRasterizationState = &rs;
    gi.pMultisampleState = &ms;
    gi.pDepthStencilState = &ds;
    gi.pColorBlendState = &cb;
    gi.pDynamicState = &dy;
    gi.layout = layout;
    VkPipeline p;
    CHECK(vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gi, NULL, &p));
    vkDestroyShaderModule(dev, vs, NULL);
    vkDestroyShaderModule(dev, fs, NULL);
    return p;
}

enum mode { M_LIST, M_FAN, M_MIXED, M_FAN_INDEXED, M_COUNT };
static const char *mode_name[M_COUNT] = { "list", "fan", "mixed (1 in 4 a fan)", "indexed fan" };

int main(int argc, char **argv)
{
    int draws = argc > 1 ? atoi(argv[1]) : 600;
    int frames = argc > 2 ? atoi(argv[2]) : 200;
    uint32_t w = argc > 4 ? (uint32_t)atoi(argv[3]) : 1024, h = argc > 4 ? (uint32_t)atoi(argv[4]) : 768;
    const VkFormat cfmt = VK_FORMAT_R8G8B8A8_UNORM, dfmt = VK_FORMAT_D32_SFLOAT;

    /* instance: the portability enumeration KosmicKrisp may need */
    const char *iext[1];
    uint32_t niext = 0, n = 0;
    vkEnumerateInstanceExtensionProperties(NULL, &n, NULL);
    VkExtensionProperties *ep = calloc(n, sizeof *ep);
    vkEnumerateInstanceExtensionProperties(NULL, &n, ep);
    VkInstanceCreateFlags iflags = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (!strcmp(ep[i].extensionName, VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME)) {
            iext[niext++] = VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME;
            iflags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
        }
    }
    free(ep);
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "kk-fan-repro", 1, NULL, 0,
                              VK_API_VERSION_1_3 };
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, iflags, &app, 0, NULL,
                                 niext, iext };
    VkInstance inst;
    CHECK(vkCreateInstance(&ici, NULL, &inst));
    n = 1;
    VkResult er = vkEnumeratePhysicalDevices(inst, &n, &phys);
    if ((er != VK_SUCCESS && er != VK_INCOMPLETE) || n == 0) {
        fprintf(stderr, "no Vulkan device\n");
        return 1;
    }
    VkPhysicalDeviceProperties pp;
    vkGetPhysicalDeviceProperties(phys, &pp);
    VkPhysicalDeviceDriverProperties drv = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES };
    VkPhysicalDeviceProperties2 pp2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &drv };
    vkGetPhysicalDeviceProperties2(phys, &pp2);
    printf("device: %s, driver %s %s\n", pp.deviceName, drv.driverName, drv.driverInfo);
    printf("%d draws of %d triangles, %ux%u, %d frames\n", draws, FAN_TRIS, w, h, frames);

    /* device: dynamic rendering (1.3); the portability subset when offered,
     * whose triangleFans must be on for fans to be legal */
    const char *dext[1];
    uint32_t ndext = 0;
    vkEnumerateDeviceExtensionProperties(phys, NULL, &n, NULL);
    ep = calloc(n, sizeof *ep);
    vkEnumerateDeviceExtensionProperties(phys, NULL, &n, ep);
    int portability = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (!strcmp(ep[i].extensionName, "VK_KHR_portability_subset")) {
            dext[ndext++] = "VK_KHR_portability_subset";
            portability = 1;
        }
    }
    free(ep);
    VkPhysicalDeviceVulkan13Features f13 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES };
    f13.dynamicRendering = VK_TRUE;
    struct {
        VkStructureType sType;
        void *pNext;
        VkBool32 f[15];
    } port = { (VkStructureType)1000163000, NULL, { 0 } }; /* VkPhysicalDevicePortabilitySubsetFeaturesKHR */
    if (portability) {
        VkPhysicalDeviceFeatures2 q = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &port };
        vkGetPhysicalDeviceFeatures2(phys, &q);
        if (!port.f[14]) {      /* triangleFans */
            fprintf(stderr, "the portability subset has no triangle fans\n");
            return 1;
        }
        f13.pNext = &port;
    }
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, 0, 1, &prio };
    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f13, 0, 1, &qci, 0, NULL, ndext, dext };
    CHECK(vkCreateDevice(phys, &dci, NULL, &dev));
    VkQueue queue;
    vkGetDeviceQueue(dev, 0, 0, &queue);

    /* geometry: each draw a ring of FAN_TRIS triangles around a centre, as a
     * fan (FAN_VERTS) and the same triangles as a list (LIST_VERTS), spread
     * over the screen at increasing depth */
    size_t vsize = (size_t)draws * (FAN_VERTS + LIST_VERTS) * 3 * sizeof(float);
    VkBuffer vbuf, ibuf;
    VkDeviceMemory vmem, imem;
    float *v;
    uint32_t *idx;
    make_buffer(vsize, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, &vbuf, &vmem, (void **)&v);
    make_buffer((size_t)draws * FAN_VERTS * sizeof(uint32_t), VK_BUFFER_USAGE_INDEX_BUFFER_BIT, &ibuf, &imem,
                (void **)&idx);
    float *fan = v, *list = v + (size_t)draws * FAN_VERTS * 3;
    for (int d = 0; d < draws; d++) {
        float cx = -0.9f + 1.8f * (float)((d * 37) % 64) / 63.0f;
        float cy = -0.9f + 1.8f * (float)((d * 11) % 48) / 47.0f;
        float z = (float)d / (float)draws, r = 0.12f, px[FAN_VERTS], py[FAN_VERTS];

        px[0] = cx;
        py[0] = cy;
        for (int k = 0; k <= FAN_TRIS; k++) {
            float a = 6.2831853f * (float)k / FAN_TRIS;
            px[k + 1] = cx + r * __builtin_cosf(a);
            py[k + 1] = cy + r * __builtin_sinf(a);
        }
        for (int k = 0; k < FAN_VERTS; k++) {
            float *o = fan + ((size_t)d * FAN_VERTS + k) * 3;
            o[0] = px[k], o[1] = py[k], o[2] = z;
            idx[d * FAN_VERTS + k] = (uint32_t)k;
        }
        for (int t = 0; t < FAN_TRIS; t++) {
            int tri[3] = { 0, t + 1, t + 2 };
            for (int k = 0; k < 3; k++) {
                float *o = list + ((size_t)d * LIST_VERTS + t * 3 + k) * 3;
                o[0] = px[tri[k]], o[1] = py[tri[k]], o[2] = z;
            }
        }
    }

    VkImage cimg, dimg;
    VkImageView cview, dview;
    make_image(cfmt, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
               VK_IMAGE_ASPECT_COLOR_BIT, w, h, &cimg, &cview);
    make_image(dfmt, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, VK_IMAGE_ASPECT_DEPTH_BIT, w, h, &dimg, &dview);

    VkPushConstantRange pcr = { VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(float) * 4 };
    VkPipelineLayoutCreateInfo pli = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 0, NULL, 1, &pcr };
    VkPipelineLayout layout;
    CHECK(vkCreatePipelineLayout(dev, &pli, NULL, &layout));
    VkPipeline p_list = pipeline(layout, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, cfmt, dfmt);
    VkPipeline p_fan = pipeline(layout, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN, cfmt, dfmt);

    VkCommandPoolCreateInfo cpi = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL,
                                    VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, 0 };
    VkCommandPool pool;
    CHECK(vkCreateCommandPool(dev, &cpi, NULL, &pool));
    VkCommandBufferAllocateInfo cai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, pool,
                                        VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
    VkCommandBuffer cmd;
    CHECK(vkAllocateCommandBuffers(dev, &cai, &cmd));
    VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkFence fence;
    CHECK(vkCreateFence(dev, &fci, NULL, &fence));

    for (int m = 0; m < M_COUNT; m++) {
        double total = 0;
        int warm = frames / 10 + 2;

        for (int f = 0; f < warm + frames; f++) {
            double t0 = now_ms();
            VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL,
                                            VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
            CHECK(vkBeginCommandBuffer(cmd, &bi));
            VkImageMemoryBarrier2 bar[2] = { { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2 },
                                             { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2 } };
            bar[0].srcStageMask = bar[1].srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            bar[0].dstStageMask = bar[1].dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            bar[0].dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
            bar[1].dstAccessMask = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
            bar[0].oldLayout = bar[1].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            bar[0].newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            bar[1].newLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
            bar[0].image = cimg;
            bar[1].image = dimg;
            bar[0].subresourceRange = (VkImageSubresourceRange){ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
            bar[1].subresourceRange = (VkImageSubresourceRange){ VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1 };
            VkDependencyInfo di = { VK_STRUCTURE_TYPE_DEPENDENCY_INFO };
            di.imageMemoryBarrierCount = 2;
            di.pImageMemoryBarriers = bar;
            vkCmdPipelineBarrier2(cmd, &di);

            VkRenderingAttachmentInfo ca = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
            ca.imageView = cview;
            ca.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            ca.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            ca.clearValue.color = (VkClearColorValue){ { 0.1f, 0.1f, 0.2f, 1.0f } };
            VkRenderingAttachmentInfo da = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
            da.imageView = dview;
            da.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
            da.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            da.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            da.clearValue.depthStencil = (VkClearDepthStencilValue){ 1.0f, 0 };
            VkRenderingInfo rinfo = { VK_STRUCTURE_TYPE_RENDERING_INFO };
            rinfo.renderArea = (VkRect2D){ { 0, 0 }, { w, h } };
            rinfo.layerCount = 1;
            rinfo.colorAttachmentCount = 1;
            rinfo.pColorAttachments = &ca;
            rinfo.pDepthAttachment = &da;
            vkCmdBeginRendering(cmd, &rinfo);
            VkViewport vpt = { 0, 0, (float)w, (float)h, 0, 1 };
            VkRect2D sc = { { 0, 0 }, { w, h } };
            vkCmdSetViewport(cmd, 0, 1, &vpt);
            vkCmdSetScissor(cmd, 0, 1, &sc);
            VkDeviceSize off = 0;
            vkCmdBindVertexBuffers(cmd, 0, 1, &vbuf, &off);
            vkCmdBindIndexBuffer(cmd, ibuf, 0, VK_INDEX_TYPE_UINT32);
            VkPipeline bound = VK_NULL_HANDLE;
            for (int d = 0; d < draws; d++) {
                int as_fan = m == M_FAN || m == M_FAN_INDEXED || (m == M_MIXED && d % 4 == 0);
                VkPipeline want = as_fan ? p_fan : p_list;
                float col[4] = { (float)(d % 7) / 7, (float)(d % 5) / 5, (float)(d % 3) / 3, 1 };

                if (want != bound) {
                    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, want);
                    bound = want;
                }
                vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof col, col);
                if (m == M_FAN_INDEXED) {
                    vkCmdDrawIndexed(cmd, FAN_VERTS, 1, (uint32_t)(d * FAN_VERTS), d * FAN_VERTS, 0);
                } else if (as_fan) {
                    vkCmdDraw(cmd, FAN_VERTS, 1, (uint32_t)(d * FAN_VERTS), 0);
                } else {
                    vkCmdDraw(cmd, LIST_VERTS, 1, (uint32_t)(draws * FAN_VERTS + d * LIST_VERTS), 0);
                }
            }
            vkCmdEndRendering(cmd);
            CHECK(vkEndCommandBuffer(cmd));
            VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cmd };
            CHECK(vkQueueSubmit(queue, 1, &si, fence));
            CHECK(vkWaitForFences(dev, 1, &fence, VK_TRUE, UINT64_MAX));
            CHECK(vkResetFences(dev, 1, &fence));
            CHECK(vkResetCommandBuffer(cmd, 0));
            if (f >= warm) {
                total += now_ms() - t0;
            }
        }
        printf("  %-22s %8.3f ms/frame\n", mode_name[m], total / frames);
    }
    vkDeviceWaitIdle(dev);
    return 0;
}
