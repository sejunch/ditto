/*
 * vkcheck.exe: a Windows program that draws with Vulkan, the way a game
 * sets it up: an instance with VK_KHR_win32_surface, a device with
 * VK_KHR_swapchain, a window and its surface, a swapchain, a render pass
 * and a pipeline (SPIR-V written out below, no shader compiler needed),
 * then a turning triangle presented frame after frame.  Before that the
 * same pipeline draws once into an image that is read back, to see that
 * the right pixels are there.
 *
 *   vkcheck.exe [FRAMES] [--hold SECONDS]
 *
 * FRAMES (120 by default) are drawn and timed; --hold keeps the window
 * with the last frame for a while (for a screen dump).  Built with clang
 * for x86_64-pc-windows-msvc and lld-link against msvcrt.dll and an
 * import library for vulkan-1.dll (vulkan-1.def), with Khronos' headers
 * in user/w64/inc.  It prints a line per check ("통과" or "실패") and
 * exits with the number of failures.  The same source built for
 * i686-pc-windows-msvc is vkcheck32.exe, for the 32-bit vulkan-1.dll
 * (user/w64/vulkan32.c), with import libraries from user/w64/test/pe32.
 *
 * SPDX-License-Identifier: MIT
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "win.h"
#include "wingui.h"
#include "crt32.h"

/* its name in what it prints: vkcheck, or vkcheck32 built for 32-bit Windows */
#ifdef _WIN64
#define NAME "vkcheck"
#else
#define NAME "vkcheck32"
#endif

typedef HANDLE HMONITOR;
#define VK_USE_PLATFORM_WIN32_KHR 1
#include "../inc/vulkan/vulkan_core.h"
#include "../inc/vulkan/vulkan_win32.h"

int _fltused;


IMP int __getmainargs(int *argc, char ***argv, char ***envp, int glob, void *startinfo);

#define W 320
#define H 240

static int passed, failed;

static void check(int ok, const char *what)
{
    printf("  %s %s\n", ok ? "통과" : "실패", what);
    if (ok) passed++;
    else failed++;
}

static double seconds(void)
{
    LONGLONG c, f;
    QueryPerformanceCounter(&c);
    QueryPerformanceFrequency(&f);
    return (double)c / (double)f;
}

/* ---- the shaders, in SPIR-V ---- */

static unsigned spv[512];
static int nspv;

static void w(unsigned v) { spv[nspv++] = v; }
static void op(unsigned code, int n, const unsigned *a)
{
    w((unsigned)(n + 1) << 16 | code);
    for (int i = 0; i < n; i++) w(a[i]);
}
#define OP(code, ...) do { const unsigned a_[] = {__VA_ARGS__}; op(code, (int)(sizeof a_ / sizeof *a_), a_); } while (0)
/* an instruction with a string in it (OpEntryPoint "main") */
static void op_str(unsigned code, unsigned a, unsigned b, const char *s, int n, const unsigned *more)
{
    int sw = (int)(strlen(s) / 4 + 1);
    w((unsigned)(3 + sw + n) << 16 | code);
    w(a), w(b);
    unsigned words[8] = {0};
    memcpy(words, s, strlen(s));
    for (int i = 0; i < sw; i++) w(words[i]);
    for (int i = 0; i < n; i++) w(more[i]);
}

enum {
    OpMemoryModel = 14, OpEntryPoint = 15, OpExecutionMode = 16, OpCapability = 17, OpTypeVoid = 19, OpTypeFloat = 22,
    OpTypeVector = 23, OpTypePointer = 32, OpTypeFunction = 33, OpConstant = 43, OpFunction = 54, OpFunctionEnd = 56,
    OpVariable = 59, OpLoad = 61, OpStore = 62, OpDecorate = 71, OpCompositeConstruct = 80, OpCompositeExtract = 81,
    OpLabel = 248, OpReturn = 253,
};
#define ONE 0x3f800000u
#define ZERO 0u

static void header(unsigned bound)
{
    nspv = 0;
    w(0x07230203), w(0x00010000), w(0), w(bound), w(0);
    OP(OpCapability, 1);                /* Shader */
    OP(OpMemoryModel, 0, 1);            /* Logical GLSL450 */
}

/* in vec2 pos (0), in vec3 col (1); out vec3 color (0); gl_Position = vec4(pos, 0, 1) */
static size_t vertex_shader(void)
{
    enum { main_ = 1, pos, col, ocol, glpos, tvoid, tfn, tf, tv2, tv3, tv4, pin2, pin3, pout3, pout4, c0, c1, lab, p, x, y,
           v, c, bound };
    header(bound);
    const unsigned io[] = {pos, col, ocol, glpos};
    op_str(OpEntryPoint, 0, main_, "main", 4, io);
    OP(OpDecorate, pos, 30, 0);         /* Location */
    OP(OpDecorate, col, 30, 1);
    OP(OpDecorate, ocol, 30, 0);
    OP(OpDecorate, glpos, 11, 0);       /* BuiltIn Position */
    OP(OpTypeVoid, tvoid);
    OP(OpTypeFunction, tfn, tvoid);
    OP(OpTypeFloat, tf, 32);
    OP(OpTypeVector, tv2, tf, 2);
    OP(OpTypeVector, tv3, tf, 3);
    OP(OpTypeVector, tv4, tf, 4);
    OP(OpTypePointer, pin2, 1, tv2);    /* Input */
    OP(OpTypePointer, pin3, 1, tv3);
    OP(OpTypePointer, pout3, 3, tv3);   /* Output */
    OP(OpTypePointer, pout4, 3, tv4);
    OP(OpVariable, pin2, pos, 1);
    OP(OpVariable, pin3, col, 1);
    OP(OpVariable, pout3, ocol, 3);
    OP(OpVariable, pout4, glpos, 3);
    OP(OpConstant, tf, c0, ZERO);
    OP(OpConstant, tf, c1, ONE);
    OP(OpFunction, tvoid, main_, 0, tfn);
    OP(OpLabel, lab);
    OP(OpLoad, tv2, p, pos);
    OP(OpCompositeExtract, tf, x, p, 0);
    OP(OpCompositeExtract, tf, y, p, 1);
    OP(OpCompositeConstruct, tv4, v, x, y, c0, c1);
    OP(OpStore, glpos, v);
    OP(OpLoad, tv3, c, col);
    OP(OpStore, ocol, c);
    OP(OpReturn);
    OP(OpFunctionEnd);
    return (size_t)nspv * 4;
}

/* in vec3 color (0); out vec4 (0) = vec4(color, 1) */
static size_t fragment_shader(void)
{
    enum { main_ = 1, icol, out, tvoid, tfn, tf, tv3, tv4, pin3, pout4, c1, lab, c, r, g, b, v, bound };
    header(bound);
    const unsigned io[] = {icol, out};
    op_str(OpEntryPoint, 4, main_, "main", 2, io);
    OP(OpExecutionMode, main_, 7);      /* OriginUpperLeft */
    OP(OpDecorate, icol, 30, 0);
    OP(OpDecorate, out, 30, 0);
    OP(OpTypeVoid, tvoid);
    OP(OpTypeFunction, tfn, tvoid);
    OP(OpTypeFloat, tf, 32);
    OP(OpTypeVector, tv3, tf, 3);
    OP(OpTypeVector, tv4, tf, 4);
    OP(OpTypePointer, pin3, 1, tv3);
    OP(OpTypePointer, pout4, 3, tv4);
    OP(OpVariable, pin3, icol, 1);
    OP(OpVariable, pout4, out, 3);
    OP(OpConstant, tf, c1, ONE);
    OP(OpFunction, tvoid, main_, 0, tfn);
    OP(OpLabel, lab);
    OP(OpLoad, tv3, c, icol);
    OP(OpCompositeExtract, tf, r, c, 0);
    OP(OpCompositeExtract, tf, g, c, 1);
    OP(OpCompositeExtract, tf, b, c, 2);
    OP(OpCompositeConstruct, tv4, v, r, g, b, c1);
    OP(OpStore, out, v);
    OP(OpReturn);
    OP(OpFunctionEnd);
    return (size_t)nspv * 4;
}

/* ---- Vulkan ---- */

static VkInstance inst;
static VkPhysicalDevice phys;
static VkDevice dev;
static VkQueue queue;
static uint32_t family;
static VkPhysicalDeviceMemoryProperties memprops;
static VkRenderPass pass;
static VkPipelineLayout layout;
static VkPipeline pipe;
static VkCommandPool pool;
static VkBuffer vbuf;
static VkDeviceMemory vmem;
static float *verts;

static const VkClearValue CLEAR = {.color = {{0.0625f, 0.09375f, 0.1875f, 1.0f}}};     /* 10 18 30 */

static int mem_type(uint32_t bits, VkMemoryPropertyFlags want)
{
    for (uint32_t i = 0; i < memprops.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (memprops.memoryTypes[i].propertyFlags & want) == want) return (int)i;
    return -1;
}

static int has_ext(const VkExtensionProperties *e, uint32_t n, const char *name)
{
    for (uint32_t i = 0; i < n; i++)
        if (!strcmp(e[i].extensionName, name)) return 1;
    return 0;
}

/* the triangle turned by a (top red, lower left green, lower right blue) */
static void place(float a)
{
    static const float base[3][2] = {{0.0f, -0.7f}, {-0.7f, 0.6f}, {0.7f, 0.6f}};
    static const float col[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    float c = cosf(a), s = sinf(a);
    for (int i = 0; i < 3; i++) {
        float x = base[i][0], y = base[i][1] - 0.0f;
        verts[i * 5 + 0] = c * x - s * y;
        verts[i * 5 + 1] = s * x + c * y;
        memcpy(&verts[i * 5 + 2], col[i], sizeof col[i]);
    }
}

static int make_buffer(VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer *b, VkDeviceMemory *m, void **map)
{
    VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = usage};
    if (vkCreateBuffer(dev, &bi, NULL, b)) return 0;
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(dev, *b, &req);
    int t = mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size,
                               .memoryTypeIndex = (uint32_t)t};
    return t >= 0 && !vkAllocateMemory(dev, &ai, NULL, m) && !vkBindBufferMemory(dev, *b, *m, 0) &&
           !vkMapMemory(dev, *m, 0, VK_WHOLE_SIZE, 0, map);
}

static VkShaderModule module(size_t (*make)(void))
{
    size_t n = make();
    VkShaderModuleCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = n, .pCode = spv};
    VkShaderModule m = VK_NULL_HANDLE;
    vkCreateShaderModule(dev, &ci, NULL, &m);
    return m;
}

static int make_pipeline(VkFormat format, VkImageLayout final_layout)
{
    VkAttachmentDescription at = {
        .format = format, .samples = VK_SAMPLE_COUNT_1_BIT, .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
        .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE, .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        .finalLayout = final_layout,
    };
    VkAttachmentReference ref = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sub = {.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS, .colorAttachmentCount = 1,
                                .pColorAttachments = &ref};
    VkSubpassDependency dep = {
        .srcSubpass = VK_SUBPASS_EXTERNAL, .dstSubpass = 0,
        .srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, .dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
    };
    VkRenderPassCreateInfo rp = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .attachmentCount = 1,
                                 .pAttachments = &at, .subpassCount = 1, .pSubpasses = &sub, .dependencyCount = 1,
                                 .pDependencies = &dep};
    if (vkCreateRenderPass(dev, &rp, NULL, &pass)) return 0;
    VkPipelineLayoutCreateInfo pl = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    if (vkCreatePipelineLayout(dev, &pl, NULL, &layout)) return 0;
    VkShaderModule vs = module(vertex_shader), fs = module(fragment_shader);
    if (!vs || !fs) return 0;
    VkPipelineShaderStageCreateInfo st[2] = {
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vs, .pName = "main"},
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fs, .pName = "main"},
    };
    VkVertexInputBindingDescription bind = {0, 5 * sizeof(float), VK_VERTEX_INPUT_RATE_VERTEX};
    VkVertexInputAttributeDescription attr[2] = {{0, 0, VK_FORMAT_R32G32_SFLOAT, 0},
                                                 {1, 0, VK_FORMAT_R32G32B32_SFLOAT, 2 * sizeof(float)}};
    VkPipelineVertexInputStateCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
                                               .vertexBindingDescriptionCount = 1, .pVertexBindingDescriptions = &bind,
                                               .vertexAttributeDescriptionCount = 2, .pVertexAttributeDescriptions = attr};
    VkPipelineInputAssemblyStateCreateInfo ia = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                 .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkPipelineViewportStateCreateInfo vp = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
                                            .viewportCount = 1, .scissorCount = 1};
    VkPipelineRasterizationStateCreateInfo rs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                 .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE,
                                                 .lineWidth = 1.0f};
    VkPipelineMultisampleStateCreateInfo ms = {.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                               .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    VkPipelineColorBlendAttachmentState cba = {.colorWriteMask = 0xf};
    VkPipelineColorBlendStateCreateInfo cb = {.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                              .attachmentCount = 1, .pAttachments = &cba};
    VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
                                           .dynamicStateCount = 2, .pDynamicStates = dyn};
    VkGraphicsPipelineCreateInfo gp = {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .stageCount = 2, .pStages = st,
        .pVertexInputState = &vi, .pInputAssemblyState = &ia, .pViewportState = &vp, .pRasterizationState = &rs,
        .pMultisampleState = &ms, .pColorBlendState = &cb, .pDynamicState = &ds, .layout = layout, .renderPass = pass,
    };
    VkResult r = vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gp, NULL, &pipe);
    vkDestroyShaderModule(dev, vs, NULL);
    vkDestroyShaderModule(dev, fs, NULL);
    return r == VK_SUCCESS;
}

/* the commands of one frame into fb */
static void record(VkCommandBuffer cb, VkFramebuffer fb, VkExtent2D e)
{
    VkCommandBufferBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                   .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    vkBeginCommandBuffer(cb, &bi);
    VkRenderPassBeginInfo rb = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = pass, .framebuffer = fb,
                                .renderArea = {{0, 0}, e}, .clearValueCount = 1, .pClearValues = &CLEAR};
    vkCmdBeginRenderPass(cb, &rb, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    VkViewport v = {0, 0, (float)e.width, (float)e.height, 0, 1};
    VkRect2D sc = {{0, 0}, e};
    vkCmdSetViewport(cb, 0, 1, &v);
    vkCmdSetScissor(cb, 0, 1, &sc);
    VkDeviceSize off = 0;
    vkCmdBindVertexBuffers(cb, 0, 1, &vbuf, &off);
    vkCmdDraw(cb, 3, 1, 0, 0);
    vkCmdEndRenderPass(cb);
}

static VkImageView view_of(VkImage img, VkFormat f)
{
    VkImageViewCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = img,
                                .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = f,
                                .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    VkImageView v = VK_NULL_HANDLE;
    vkCreateImageView(dev, &vi, NULL, &v);
    return v;
}

static VkFramebuffer fb_of(VkImageView v, VkExtent2D e)
{
    VkFramebufferCreateInfo fi = {.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = pass,
                                  .attachmentCount = 1, .pAttachments = &v, .width = e.width, .height = e.height,
                                  .layers = 1};
    VkFramebuffer f = VK_NULL_HANDLE;
    vkCreateFramebuffer(dev, &fi, NULL, &f);
    return f;
}

static int submit_wait(VkCommandBuffer cb)
{
    VkFenceCreateInfo fi = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence f;
    if (vkCreateFence(dev, &fi, NULL, &f)) return 0;
    VkSubmitInfo si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb};
    int ok = !vkQueueSubmit(queue, 1, &si, f) && !vkWaitForFences(dev, 1, &f, VK_TRUE, UINT64_MAX);
    vkDestroyFence(dev, f, NULL);
    return ok;
}

static int near(unsigned a, unsigned b, int tol)
{
    for (int s = 0; s < 24; s += 8) {
        int d = (int)(a >> s & 255) - (int)(b >> s & 255);
        if (d < -tol || d > tol) return 0;
    }
    return 1;
}

/* One frame drawn into an image of its own and read back (BGRA). */
static void offscreen(VkFormat f)
{
    VkExtent2D e = {64, 64};
    VkImageCreateInfo ii = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = f,
                            .extent = {64, 64, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                            .tiling = VK_IMAGE_TILING_OPTIMAL,
                            .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT};
    VkImage img;
    VkDeviceMemory mem;
    VkMemoryRequirements req;
    int ok = !vkCreateImage(dev, &ii, NULL, &img);
    vkGetImageMemoryRequirements(dev, img, &req);
    VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size,
                               .memoryTypeIndex = (uint32_t)mem_type(req.memoryTypeBits, 0)};
    ok = ok && !vkAllocateMemory(dev, &ai, NULL, &mem) && !vkBindImageMemory(dev, img, mem, 0);
    VkBuffer buf;
    VkDeviceMemory bm;
    unsigned *px;
    ok = ok && make_buffer(64 * 64 * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &buf, &bm, (void **)&px);
    VkImageView v = view_of(img, f);
    VkFramebuffer fb = fb_of(v, e);
    VkCommandBufferAllocateInfo ca = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool,
                                      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    VkCommandBuffer cb;
    ok = ok && v && fb && !vkAllocateCommandBuffers(dev, &ca, &cb);
    check(ok, "그릴 그림과 읽어 올 버퍼 만들기");
    if (!ok) return;
    place(0);
    record(cb, fb, e);
    VkImageMemoryBarrier drawn = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                  .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                                  .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
                                  .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                  .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                  .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                  .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = img,
                                  .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0,
                         NULL, 1, &drawn);
    VkBufferImageCopy copy = {.bufferRowLength = 64, .bufferImageHeight = 64,
                              .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {64, 64, 1}};
    vkCmdCopyImageToBuffer(cb, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf, 1, &copy);
    vkEndCommandBuffer(cb);
    check(submit_wait(cb), "vkQueueSubmit, vkWaitForFences");
    /* BGRA in memory: 0xAARRGGBB as a 32-bit number */
    unsigned corner = px[2 * 64 + 2] & 0xffffff, mid = px[36 * 64 + 32] & 0xffffff;
    unsigned top = px[(int)(64 * 0.25) * 64 + 32] & 0xffffff;
    unsigned left = px[(int)(64 * 0.78) * 64 + (int)(64 * 0.18)] & 0xffffff;
    unsigned right = px[(int)(64 * 0.78) * 64 + (int)(64 * 0.82)] & 0xffffff;
    printf("    모서리 %06X, 가운데 %06X, 위 %06X, 왼쪽 아래 %06X, 오른쪽 아래 %06X\n", corner, mid, top, left, right);
    check(near(corner, 0x101830, 2), "지운 색이 삼각형 밖에");
    check((top >> 16 & 255) > 180 && (top >> 8 & 255) < 70 && (top & 255) < 70, "위 꼭짓점 가까이 빨강");
    check((left >> 8 & 255) > 180 && (left >> 16 & 255) < 70, "왼쪽 아래 꼭짓점 가까이 초록");
    check((right & 255) > 180 && (right >> 16 & 255) < 70, "오른쪽 아래 꼭짓점 가까이 파랑");
    check(near(mid, 0x555555, 40), "가운데는 세 색이 섞임 (꼭짓점 색 보간)");
    vkFreeCommandBuffers(dev, pool, 1, &cb);
    vkDestroyFramebuffer(dev, fb, NULL);
    vkDestroyImageView(dev, v, NULL);
    vkDestroyImage(dev, img, NULL);
    vkFreeMemory(dev, mem, NULL);
    vkDestroyBuffer(dev, buf, NULL);
    vkFreeMemory(dev, bm, NULL);
}

static LRESULT WINAPI proc(HWND wnd, UINT m, WPARAM wp, LPARAM lp) { return DefWindowProcW(wnd, m, wp, lp); }

static void pump(void)
{
    MSG msg;
    while (PeekMessageW(&msg, NULL, 0, 0, 1)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

static int run(int frames, int hold)
{
    printf(NAME ": Ditto의 Vulkan (vulkan-1.dll, VK_KHR_win32_surface, %d비트)\n", (int)sizeof(void *) * 8);
    uint32_t n = 0;
    VkResult r = vkEnumerateInstanceExtensionProperties(NULL, &n, NULL);
    VkExtensionProperties ie[256];
    if (n > 256) n = 256;
    if (!r) r = vkEnumerateInstanceExtensionProperties(NULL, &n, ie);
    check(r == VK_SUCCESS && has_ext(ie, n, "VK_KHR_surface") && has_ext(ie, n, "VK_KHR_win32_surface"),
          "인스턴스 확장에 VK_KHR_surface, VK_KHR_win32_surface");
    check(!has_ext(ie, n, "VK_KHR_wayland_surface") && !has_ext(ie, n, "VK_KHR_xcb_surface"),
          "리눅스 창 확장(Wayland, XCB)은 보이지 않음");
    if (r) return failed;
    const char *iext[] = {"VK_KHR_surface", "VK_KHR_win32_surface"};
    VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "vkcheck",
                             .apiVersion = VK_API_VERSION_1_1};
    VkInstanceCreateInfo ici = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app,
                                .enabledExtensionCount = 2, .ppEnabledExtensionNames = iext};
    r = vkCreateInstance(&ici, NULL, &inst);
    check(r == VK_SUCCESS, "vkCreateInstance");
    if (r) return failed;
    check(vkGetInstanceProcAddr(inst, "vkNoSuchCommand") == NULL &&
              vkGetInstanceProcAddr(inst, "vkCreateWin32SurfaceKHR") != NULL &&
              vkGetInstanceProcAddr(inst, "vkCmdDraw") != NULL,
          "vkGetInstanceProcAddr: 없는 이름은 NULL, 있는 것은 함수");
    uint32_t nd = 1;
    r = vkEnumeratePhysicalDevices(inst, &nd, &phys);
    check((r == VK_SUCCESS || r == VK_INCOMPLETE) && nd >= 1, "vkEnumeratePhysicalDevices");
    if (nd < 1) return failed;
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(phys, &props);
    printf("    장치: %s (종류 %d, API %u.%u.%u)\n", props.deviceName, props.deviceType, VK_API_VERSION_MAJOR(props.apiVersion),
           VK_API_VERSION_MINOR(props.apiVersion), VK_API_VERSION_PATCH(props.apiVersion));
    vkGetPhysicalDeviceMemoryProperties(phys, &memprops);
    VkExtensionProperties de[512];
    n = 512;
    r = vkEnumerateDeviceExtensionProperties(phys, NULL, &n, de);
    check((r == VK_SUCCESS || r == VK_INCOMPLETE) && has_ext(de, n, "VK_KHR_swapchain") &&
              !has_ext(de, n, "VK_KHR_external_memory_fd"),
          "장치 확장에 VK_KHR_swapchain (리눅스 파일 디스크립터 확장은 없음)");
    uint32_t nq = 8;
    VkQueueFamilyProperties qf[8];
    vkGetPhysicalDeviceQueueFamilyProperties(phys, &nq, qf);
    family = 0;
    for (uint32_t i = nq; i-- > 0;)
        if (qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) family = i;

    RECT rc = {0, 0, W, H};
    AdjustWindowRect(&rc, 0x00CF0000, FALSE);
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = proc;
    wc.lpszClassName = L"vkcheck";
    RegisterClassExW(&wc);
    HWND win = CreateWindowExW(0, L"vkcheck", L"vkcheck", 0x00CF0000 | 0x10000000, 60, 60, rc.right - rc.left,
                               rc.bottom - rc.top, NULL, NULL, GetModuleHandleW(NULL), NULL);
    check(win != NULL, "창 만들기");
    pump();
    VkWin32SurfaceCreateInfoKHR sci = {.sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR,
                                       .hinstance = GetModuleHandleW(NULL), .hwnd = win};
    VkSurfaceKHR surface;
    r = vkCreateWin32SurfaceKHR(inst, &sci, NULL, &surface);
    check(r == VK_SUCCESS, "vkCreateWin32SurfaceKHR");
    if (r) return failed;
    VkBool32 sup = VK_FALSE;
    vkGetPhysicalDeviceSurfaceSupportKHR(phys, family, surface, &sup);
    check(sup && vkGetPhysicalDeviceWin32PresentationSupportKHR(phys, family), "큐가 창에 보낼 수 있음");

    float prio = 1;
    VkDeviceQueueCreateInfo qci = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = family,
                                   .queueCount = 1, .pQueuePriorities = &prio};
    const char *dext[] = {"VK_KHR_swapchain"};
    VkDeviceCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1,
                              .pQueueCreateInfos = &qci, .enabledExtensionCount = 1, .ppEnabledExtensionNames = dext};
    r = vkCreateDevice(phys, &dci, NULL, &dev);
    check(r == VK_SUCCESS, "vkCreateDevice (VK_KHR_swapchain)");
    if (r) return failed;
    vkGetDeviceQueue(dev, family, 0, &queue);
    PFN_vkQueuePresentKHR present = (PFN_vkQueuePresentKHR)vkGetDeviceProcAddr(dev, "vkQueuePresentKHR");
    check(present != NULL && vkGetDeviceProcAddr(dev, "vkNoSuchCommand") == NULL, "vkGetDeviceProcAddr");

    VkSurfaceCapabilitiesKHR caps;
    r = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(phys, surface, &caps);
    check(r == VK_SUCCESS && caps.currentExtent.width == W && caps.currentExtent.height == H && caps.minImageCount >= 1,
          "창의 크기가 표면의 크기");
    uint32_t nf = 16;
    VkSurfaceFormatKHR fmts[16];
    vkGetPhysicalDeviceSurfaceFormatsKHR(phys, surface, &nf, fmts);
    VkFormat format = VK_FORMAT_UNDEFINED;
    for (uint32_t i = 0; i < nf; i++)
        if (fmts[i].format == VK_FORMAT_B8G8R8A8_UNORM) format = fmts[i].format;
    check(format == VK_FORMAT_B8G8R8A8_UNORM, "표면 형식에 B8G8R8A8_UNORM");

    VkCommandPoolCreateInfo pci = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                   .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = family};
    check(!vkCreateCommandPool(dev, &pci, NULL, &pool), "vkCreateCommandPool");
    check(make_buffer(3 * 5 * sizeof(float), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, &vbuf, &vmem, (void **)&verts),
          "꼭짓점 버퍼 (CPU가 쓰는 메모리)");
    check(make_pipeline(format, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL), "렌더 패스와 파이프라인 (SPIR-V 셰이더)");
    offscreen(format);
    vkDestroyPipeline(dev, pipe, NULL);
    vkDestroyRenderPass(dev, pass, NULL);
    vkDestroyPipelineLayout(dev, layout, NULL);
    check(make_pipeline(format, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR), "창에 보낼 렌더 패스와 파이프라인");

    VkSwapchainCreateInfoKHR swi = {
        .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, .surface = surface,
        .minImageCount = caps.minImageCount > 2 ? caps.minImageCount : 2, .imageFormat = format,
        .imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR, .imageExtent = caps.currentExtent, .imageArrayLayers = 1,
        .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR, .compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
        .presentMode = VK_PRESENT_MODE_FIFO_KHR, .clipped = VK_TRUE,
    };
    VkSwapchainKHR sc;
    r = vkCreateSwapchainKHR(dev, &swi, NULL, &sc);
    check(r == VK_SUCCESS, "vkCreateSwapchainKHR");
    if (r) return failed;
    uint32_t ni = 8;
    VkImage imgs[8];
    VkImageView views[8];
    VkFramebuffer fbs[8];
    vkGetSwapchainImagesKHR(dev, sc, &ni, imgs);
    check(ni >= 2, "스왑체인 그림이 둘 이상");
    for (uint32_t i = 0; i < ni; i++) {
        views[i] = view_of(imgs[i], format);
        fbs[i] = fb_of(views[i], caps.currentExtent);
    }
    VkCommandBuffer cb;
    VkCommandBufferAllocateInfo ca = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool,
                                      .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    vkAllocateCommandBuffers(dev, &ca, &cb);
    VkSemaphoreCreateInfo semi = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkFenceCreateInfo fi = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = VK_FENCE_CREATE_SIGNALED_BIT};
    VkSemaphore got, done;
    VkFence fence;
    vkCreateSemaphore(dev, &semi, NULL, &got);
    vkCreateSemaphore(dev, &semi, NULL, &done);
    vkCreateFence(dev, &fi, NULL, &fence);

    int bad = 0, shown = 0;
    double t0 = seconds();
    for (int f = 0; f < frames; f++) {
        vkWaitForFences(dev, 1, &fence, VK_TRUE, UINT64_MAX);
        vkResetFences(dev, 1, &fence);
        uint32_t idx;
        r = vkAcquireNextImageKHR(dev, sc, UINT64_MAX, got, VK_NULL_HANDLE, &idx);
        if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) {
            bad++;
            break;
        }
        place(f == frames - 1 ? 0.0f : 0.05f * (float)f);
        vkResetCommandBuffer(cb, 0);
        record(cb, fbs[idx], caps.currentExtent);
        vkEndCommandBuffer(cb);
        VkPipelineStageFlags stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        VkSubmitInfo si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .waitSemaphoreCount = 1, .pWaitSemaphores = &got,
                           .pWaitDstStageMask = &stage, .commandBufferCount = 1, .pCommandBuffers = &cb,
                           .signalSemaphoreCount = 1, .pSignalSemaphores = &done};
        if (vkQueueSubmit(queue, 1, &si, fence)) {
            bad++;
            break;
        }
        VkPresentInfoKHR pi = {.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .waitSemaphoreCount = 1,
                               .pWaitSemaphores = &done, .swapchainCount = 1, .pSwapchains = &sc, .pImageIndices = &idx};
        r = present(queue, &pi);
        if (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR) shown++;
        else bad++;
        pump();
    }
    double t = seconds() - t0;
    check(!bad && shown == frames, "vkAcquireNextImageKHR, vkQueueSubmit, vkQueuePresentKHR: 모든 장이 창에");
    printf(NAME ": %d장, %.2f초, 초당 %.1f장 (%ux%u)\n", shown, t, t > 0 ? shown / t : 0.0, caps.currentExtent.width,
           caps.currentExtent.height);
    fflush(stdout);
    for (int i = 0; i < hold * 10; i++) {
        pump();
        Sleep(100);
    }
    vkDeviceWaitIdle(dev);
    vkDestroyFence(dev, fence, NULL);
    vkDestroySemaphore(dev, got, NULL);
    vkDestroySemaphore(dev, done, NULL);
    for (uint32_t i = 0; i < ni; i++) {
        vkDestroyFramebuffer(dev, fbs[i], NULL);
        vkDestroyImageView(dev, views[i], NULL);
    }
    vkDestroySwapchainKHR(dev, sc, NULL);
    vkDestroyPipeline(dev, pipe, NULL);
    vkDestroyPipelineLayout(dev, layout, NULL);
    vkDestroyRenderPass(dev, pass, NULL);
    vkDestroyBuffer(dev, vbuf, NULL);
    vkFreeMemory(dev, vmem, NULL);
    vkDestroyCommandPool(dev, pool, NULL);
    vkDestroyDevice(dev, NULL);
    vkDestroySurfaceKHR(inst, surface, NULL);
    vkDestroyInstance(inst, NULL);
    DestroyWindow(win);
    check(1, "모두 치우기");
    printf(NAME ": %d개 통과, %d개 실패\n", passed, failed);
    fflush(stdout);
    return failed;
}

void start(void)
{
    int argc;
    char **argv, **envp;
    int si = 0;
    __getmainargs(&argc, &argv, &envp, 0, &si);
    int frames = 120, hold = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--hold") && i + 1 < argc) hold = atoi(argv[++i]);
        else frames = atoi(argv[i]);
    }
    if (frames < 1) frames = 1;
    exit(run(frames, hold));
}
