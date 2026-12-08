/*
 * SPDX-License-Identifier: MIT
 * Copyright 2026, Beacon authors.
 *
 * vkcube_beacon: a minimal Vulkan test for Beacon (Haiku riscv64).
 * Renders a rotating, depth-tested cube offscreen with the first Vulkan
 * device, copies each frame to a host-visible buffer and shows it in a
 * BWindow (Haiku has no Vulkan WSI platform in the loader; the image is
 * blitted into a BBitmap). Shaders: cube.vert / cube.frag, SPIR-V built on
 * the host with glslangValidator.
 *
 *   vkcube_beacon                 window, fps in the title, until closed
 *   vkcube_beacon --headless N    N frames, no window; checks pixels, prints fps
 *   vkcube_beacon --clear N       N clear-only frames, checks pixel-exact colour
 */

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>

#include <vulkan/vulkan.h>

#include <Application.h>
#include <Bitmap.h>
#include <OS.h>
#include <View.h>
#include <Window.h>

#include "cube_frag.h"
#include "cube_vert.h"

static const uint32_t kW = 512, kH = 512;

#define CHECK(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { \
	fprintf(stderr, "%s failed: %d (line %d)\n", #x, r_, __LINE__); exit(1); } } while (0)

struct Gpu {
	VkInstance inst;
	VkPhysicalDevice phys;
	VkDevice dev;
	VkQueue queue;
	uint32_t qfam;
	VkPhysicalDeviceMemoryProperties memProps;
	VkImage color, depth;
	VkDeviceMemory colorMem, depthMem, bufMem;
	VkImageView colorView, depthView;
	VkBuffer buf;
	void* mapped;
	VkRenderPass rp;
	VkFramebuffer fb;
	VkPipelineLayout layout;
	VkPipeline pipe;
	VkCommandPool pool;
	VkCommandBuffer cmd;
	VkFence fence;
};

static uint32_t
FindMem(Gpu& g, uint32_t bits, VkMemoryPropertyFlags want)
{
	for (uint32_t i = 0; i < g.memProps.memoryTypeCount; i++)
		if ((bits & (1u << i)) && (g.memProps.memoryTypes[i].propertyFlags & want) == want)
			return i;
	fprintf(stderr, "no memory type for bits 0x%x flags 0x%x\n", bits, want);
	exit(1);
}

static void
MakeImage(Gpu& g, VkFormat fmt, VkImageUsageFlags usage, VkImageAspectFlags aspect,
	VkImage* img, VkDeviceMemory* mem, VkImageView* view)
{
	VkImageCreateInfo ici = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
	ici.imageType = VK_IMAGE_TYPE_2D;
	ici.format = fmt;
	ici.extent = { kW, kH, 1 };
	ici.mipLevels = 1;
	ici.arrayLayers = 1;
	ici.samples = VK_SAMPLE_COUNT_1_BIT;
	ici.tiling = VK_IMAGE_TILING_OPTIMAL;
	ici.usage = usage;
	CHECK(vkCreateImage(g.dev, &ici, NULL, img));
	VkMemoryRequirements req;
	vkGetImageMemoryRequirements(g.dev, *img, &req);
	VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
	mai.allocationSize = req.size;
	mai.memoryTypeIndex = FindMem(g, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	CHECK(vkAllocateMemory(g.dev, &mai, NULL, mem));
	CHECK(vkBindImageMemory(g.dev, *img, *mem, 0));
	VkImageViewCreateInfo vci = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
	vci.image = *img;
	vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
	vci.format = fmt;
	vci.subresourceRange = { aspect, 0, 1, 0, 1 };
	CHECK(vkCreateImageView(g.dev, &vci, NULL, view));
}

static VkShaderModule
Shader(Gpu& g, const uint32_t* code, size_t size)
{
	VkShaderModuleCreateInfo ci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
	ci.codeSize = size;
	ci.pCode = code;
	VkShaderModule m;
	CHECK(vkCreateShaderModule(g.dev, &ci, NULL, &m));
	return m;
}

static void
InitGpu(Gpu& g)
{
	VkApplicationInfo ai = { VK_STRUCTURE_TYPE_APPLICATION_INFO };
	ai.pApplicationName = "vkcube_beacon";
	ai.apiVersion = VK_API_VERSION_1_1;
	VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
	ici.pApplicationInfo = &ai;
	CHECK(vkCreateInstance(&ici, NULL, &g.inst));
	uint32_t n = 0;
	CHECK(vkEnumeratePhysicalDevices(g.inst, &n, NULL));
	if (n == 0) {
		fprintf(stderr, "no Vulkan devices\n");
		exit(1);
	}
	std::vector<VkPhysicalDevice> devs(n);
	CHECK(vkEnumeratePhysicalDevices(g.inst, &n, devs.data()));
	g.phys = devs[0];
	VkPhysicalDeviceProperties pp;
	vkGetPhysicalDeviceProperties(g.phys, &pp);
	printf("device: %s (Vulkan %u.%u.%u)\n", pp.deviceName, VK_API_VERSION_MAJOR(pp.apiVersion),
		VK_API_VERSION_MINOR(pp.apiVersion), VK_API_VERSION_PATCH(pp.apiVersion));
	vkGetPhysicalDeviceMemoryProperties(g.phys, &g.memProps);

	uint32_t qn = 0;
	vkGetPhysicalDeviceQueueFamilyProperties(g.phys, &qn, NULL);
	std::vector<VkQueueFamilyProperties> qf(qn);
	vkGetPhysicalDeviceQueueFamilyProperties(g.phys, &qn, qf.data());
	g.qfam = UINT32_MAX;
	for (uint32_t i = 0; i < qn; i++)
		if (qf[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
			g.qfam = i;
			break;
		}
	if (g.qfam == UINT32_MAX) {
		fprintf(stderr, "no graphics queue\n");
		exit(1);
	}
	float prio = 1.0f;
	VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
	qci.queueFamilyIndex = g.qfam;
	qci.queueCount = 1;
	qci.pQueuePriorities = &prio;
	VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
	dci.queueCreateInfoCount = 1;
	dci.pQueueCreateInfos = &qci;
	CHECK(vkCreateDevice(g.phys, &dci, NULL, &g.dev));
	vkGetDeviceQueue(g.dev, g.qfam, 0, &g.queue);

	const VkFormat colorFmt = VK_FORMAT_B8G8R8A8_UNORM;
	const VkFormat depthFmt = VK_FORMAT_D32_SFLOAT;
	MakeImage(g, colorFmt, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
		VK_IMAGE_ASPECT_COLOR_BIT, &g.color, &g.colorMem, &g.colorView);
	MakeImage(g, depthFmt, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, VK_IMAGE_ASPECT_DEPTH_BIT,
		&g.depth, &g.depthMem, &g.depthView);

	VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
	bci.size = kW * kH * 4;
	bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	CHECK(vkCreateBuffer(g.dev, &bci, NULL, &g.buf));
	VkMemoryRequirements req;
	vkGetBufferMemoryRequirements(g.dev, g.buf, &req);
	VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
	mai.allocationSize = req.size;
	mai.memoryTypeIndex = FindMem(g, req.memoryTypeBits,
		VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
	CHECK(vkAllocateMemory(g.dev, &mai, NULL, &g.bufMem));
	CHECK(vkBindBufferMemory(g.dev, g.buf, g.bufMem, 0));
	CHECK(vkMapMemory(g.dev, g.bufMem, 0, VK_WHOLE_SIZE, 0, &g.mapped));

	VkAttachmentDescription att[2] = {};
	att[0].format = colorFmt;
	att[0].samples = VK_SAMPLE_COUNT_1_BIT;
	att[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
	att[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	att[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	att[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	att[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	att[0].finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	att[1] = att[0];
	att[1].format = depthFmt;
	att[1].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	att[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
	VkAttachmentReference cref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
	VkAttachmentReference dref = { 1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
	VkSubpassDescription sp = {};
	sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	sp.colorAttachmentCount = 1;
	sp.pColorAttachments = &cref;
	sp.pDepthStencilAttachment = &dref;
	VkSubpassDependency dep = {};
	dep.srcSubpass = 0;
	dep.dstSubpass = VK_SUBPASS_EXTERNAL;
	dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	dep.dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
	dep.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	dep.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	VkRenderPassCreateInfo rpci = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO };
	rpci.attachmentCount = 2;
	rpci.pAttachments = att;
	rpci.subpassCount = 1;
	rpci.pSubpasses = &sp;
	rpci.dependencyCount = 1;
	rpci.pDependencies = &dep;
	CHECK(vkCreateRenderPass(g.dev, &rpci, NULL, &g.rp));

	VkImageView views[2] = { g.colorView, g.depthView };
	VkFramebufferCreateInfo fci = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
	fci.renderPass = g.rp;
	fci.attachmentCount = 2;
	fci.pAttachments = views;
	fci.width = kW;
	fci.height = kH;
	fci.layers = 1;
	CHECK(vkCreateFramebuffer(g.dev, &fci, NULL, &g.fb));

	VkPushConstantRange pcr = { VK_SHADER_STAGE_VERTEX_BIT, 0, 64 };
	VkPipelineLayoutCreateInfo plci = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
	plci.pushConstantRangeCount = 1;
	plci.pPushConstantRanges = &pcr;
	CHECK(vkCreatePipelineLayout(g.dev, &plci, NULL, &g.layout));

	VkShaderModule vs = Shader(g, cube_vert_spv, sizeof(cube_vert_spv));
	VkShaderModule fs = Shader(g, cube_frag_spv, sizeof(cube_frag_spv));
	VkPipelineShaderStageCreateInfo st[2] = {};
	st[0].sType = st[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	st[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
	st[0].module = vs;
	st[0].pName = "main";
	st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
	st[1].module = fs;
	st[1].pName = "main";
	VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
	VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
	ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
	VkViewport vp = { 0, 0, (float)kW, (float)kH, 0, 1 };
	VkRect2D sc = { { 0, 0 }, { kW, kH } };
	VkPipelineViewportStateCreateInfo vps = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
	vps.viewportCount = 1;
	vps.pViewports = &vp;
	vps.scissorCount = 1;
	vps.pScissors = &sc;
	VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
	rs.polygonMode = VK_POLYGON_MODE_FILL;
	rs.cullMode = VK_CULL_MODE_NONE;
	rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
	rs.lineWidth = 1.0f;
	VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
	ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
	VkPipelineDepthStencilStateCreateInfo ds = { VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
	ds.depthTestEnable = VK_TRUE;
	ds.depthWriteEnable = VK_TRUE;
	ds.depthCompareOp = VK_COMPARE_OP_LESS;
	VkPipelineColorBlendAttachmentState cba = {};
	cba.colorWriteMask = 0xf;
	VkPipelineColorBlendStateCreateInfo cb = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
	cb.attachmentCount = 1;
	cb.pAttachments = &cba;
	VkGraphicsPipelineCreateInfo gpci = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
	gpci.stageCount = 2;
	gpci.pStages = st;
	gpci.pVertexInputState = &vi;
	gpci.pInputAssemblyState = &ia;
	gpci.pViewportState = &vps;
	gpci.pRasterizationState = &rs;
	gpci.pMultisampleState = &ms;
	gpci.pDepthStencilState = &ds;
	gpci.pColorBlendState = &cb;
	gpci.layout = g.layout;
	gpci.renderPass = g.rp;
	CHECK(vkCreateGraphicsPipelines(g.dev, VK_NULL_HANDLE, 1, &gpci, NULL, &g.pipe));
	vkDestroyShaderModule(g.dev, vs, NULL);
	vkDestroyShaderModule(g.dev, fs, NULL);

	VkCommandPoolCreateInfo cpci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
	cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
	cpci.queueFamilyIndex = g.qfam;
	CHECK(vkCreateCommandPool(g.dev, &cpci, NULL, &g.pool));
	VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
	cbai.commandPool = g.pool;
	cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	cbai.commandBufferCount = 1;
	CHECK(vkAllocateCommandBuffers(g.dev, &cbai, &g.cmd));
	VkFenceCreateInfo fnci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
	CHECK(vkCreateFence(g.dev, &fnci, NULL, &g.fence));
}

static void
FreeGpu(Gpu& g)
{
	vkDeviceWaitIdle(g.dev);
	vkDestroyFence(g.dev, g.fence, NULL);
	vkDestroyCommandPool(g.dev, g.pool, NULL);
	vkDestroyPipeline(g.dev, g.pipe, NULL);
	vkDestroyPipelineLayout(g.dev, g.layout, NULL);
	vkDestroyFramebuffer(g.dev, g.fb, NULL);
	vkDestroyRenderPass(g.dev, g.rp, NULL);
	vkUnmapMemory(g.dev, g.bufMem);
	vkDestroyBuffer(g.dev, g.buf, NULL);
	vkFreeMemory(g.dev, g.bufMem, NULL);
	vkDestroyImageView(g.dev, g.colorView, NULL);
	vkDestroyImageView(g.dev, g.depthView, NULL);
	vkDestroyImage(g.dev, g.color, NULL);
	vkDestroyImage(g.dev, g.depth, NULL);
	vkFreeMemory(g.dev, g.colorMem, NULL);
	vkFreeMemory(g.dev, g.depthMem, NULL);
	vkDestroyDevice(g.dev, NULL);
	vkDestroyInstance(g.inst, NULL);
}

// column-major 4x4
static void
Mul(float* r, const float* a, const float* b)
{
	float t[16];
	for (int c = 0; c < 4; c++)
		for (int rr = 0; rr < 4; rr++) {
			float s = 0;
			for (int k = 0; k < 4; k++)
				s += a[k * 4 + rr] * b[c * 4 + k];
			t[c * 4 + rr] = s;
		}
	memcpy(r, t, sizeof(t));
}

static void
Mvp(float* m, float angle)
{
	float f = 1.0f / tanf(0.5f * 0.9f), n = 0.1f, fa = 100.0f;
	float proj[16] = { f, 0, 0, 0,  0, -f, 0, 0,  0, 0, fa / (n - fa), -1,  0, 0, n * fa / (n - fa), 0 };
	float c = cosf(angle), s = sinf(angle), c2 = cosf(angle * 0.7f), s2 = sinf(angle * 0.7f);
	float ry[16] = { c, 0, -s, 0,  0, 1, 0, 0,  s, 0, c, 0,  0, 0, 0, 1 };
	float rx[16] = { 1, 0, 0, 0,  0, c2, s2, 0,  0, -s2, c2, 0,  0, 0, 0, 1 };
	float tr[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, 0, -5, 1 };
	float t[16];
	Mul(t, rx, ry);
	Mul(t, tr, t);
	Mul(m, proj, t);
}

// Records and runs one frame; waits for it. clearOnly: no draw.
static void
Frame(Gpu& g, float angle, bool clearOnly, const float* clearColor)
{
	VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
	bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	CHECK(vkResetCommandBuffer(g.cmd, 0));
	CHECK(vkBeginCommandBuffer(g.cmd, &bi));
	VkClearValue cv[2];
	memcpy(cv[0].color.float32, clearColor, 16);
	cv[1].depthStencil = { 1.0f, 0 };
	VkRenderPassBeginInfo rbi = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
	rbi.renderPass = g.rp;
	rbi.framebuffer = g.fb;
	rbi.renderArea = { { 0, 0 }, { kW, kH } };
	rbi.clearValueCount = 2;
	rbi.pClearValues = cv;
	vkCmdBeginRenderPass(g.cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
	if (!clearOnly) {
		float m[16];
		Mvp(m, angle);
		vkCmdBindPipeline(g.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, g.pipe);
		vkCmdPushConstants(g.cmd, g.layout, VK_SHADER_STAGE_VERTEX_BIT, 0, 64, m);
		vkCmdDraw(g.cmd, 36, 1, 0, 0);
	}
	vkCmdEndRenderPass(g.cmd);
	VkBufferImageCopy copy = {};
	copy.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
	copy.imageExtent = { kW, kH, 1 };
	vkCmdCopyImageToBuffer(g.cmd, g.color, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, g.buf, 1, &copy);
	VkBufferMemoryBarrier bmb = { VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER };
	bmb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	bmb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
	bmb.srcQueueFamilyIndex = bmb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	bmb.buffer = g.buf;
	bmb.size = VK_WHOLE_SIZE;
	vkCmdPipelineBarrier(g.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0,
		0, NULL, 1, &bmb, 0, NULL);
	CHECK(vkEndCommandBuffer(g.cmd));
	VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
	si.commandBufferCount = 1;
	si.pCommandBuffers = &g.cmd;
	CHECK(vkQueueSubmit(g.queue, 1, &si, g.fence));
	CHECK(vkWaitForFences(g.dev, 1, &g.fence, VK_TRUE, 5000000000ull));
	CHECK(vkResetFences(g.dev, 1, &g.fence));
}

static const float kBg[4] = { 0.1f, 0.1f, 0.15f, 1.0f };

// BGRA bytes of the background
static uint32_t
BgPixel()
{
	uint8_t b = (uint8_t)lrintf(kBg[2] * 255), gg = (uint8_t)lrintf(kBg[1] * 255),
		r = (uint8_t)lrintf(kBg[0] * 255);
	return b | (gg << 8) | (r << 16) | (0xffu << 24);
}

static int
Headless(int frames)
{
	Gpu g;
	InitGpu(g);
	const uint32_t* px = (const uint32_t*)g.mapped;
	int bad = 0;
	bigtime_t t0 = system_time();
	for (int i = 0; i < frames; i++) {
		Frame(g, i * 0.05f, false, kBg);
		// corner = background, centre = cube (not background)
		if (px[0] != BgPixel() || px[(kH / 2) * kW + kW / 2] == BgPixel()) {
			if (bad < 5)
				fprintf(stderr, "frame %d: corner 0x%08x centre 0x%08x\n", i, px[0],
					px[(kH / 2) * kW + kW / 2]);
			bad++;
		}
	}
	double s = (system_time() - t0) / 1e6;
	printf("headless: %d frames %ux%u in %.2f s = %.1f fps (render + copy + wait), %d bad\n",
		frames, kW, kH, s, frames / s, bad);
	FreeGpu(g);
	printf(bad == 0 ? "PASS\n" : "FAIL\n");
	return bad == 0 ? 0 : 1;
}

static int
Clears(int frames)
{
	Gpu g;
	InitGpu(g);
	const uint32_t* px = (const uint32_t*)g.mapped;
	int bad = 0;
	for (int i = 0; i < frames; i++) {
		float c[4] = { (i % 7) / 6.0f, (i % 5) / 4.0f, (i % 3) / 2.0f, 1.0f };
		Frame(g, 0, true, c);
		uint32_t want = (uint32_t)lrintf(c[2] * 255) | ((uint32_t)lrintf(c[1] * 255) << 8)
			| ((uint32_t)lrintf(c[0] * 255) << 16) | 0xff000000u;
		for (uint32_t p = 0; p < kW * kH; p++)
			if (px[p] != want) {
				if (bad < 5)
					fprintf(stderr, "clear %d: pixel %u 0x%08x want 0x%08x\n", i, p, px[p], want);
				bad++;
				break;
			}
	}
	printf("clears: %d frames, %d bad\n", frames, bad);
	FreeGpu(g);
	printf(bad == 0 ? "PASS\n" : "FAIL\n");
	return bad == 0 ? 0 : 1;
}

class CubeView : public BView {
public:
	CubeView(BRect r, BBitmap* bmp) : BView(r, "cube", B_FOLLOW_ALL, B_WILL_DRAW), fBitmap(bmp)
	{
		SetViewColor(B_TRANSPARENT_COLOR);
	}
	void Draw(BRect) override { DrawBitmap(fBitmap, B_ORIGIN); }
private:
	BBitmap* fBitmap;
};

class CubeWindow : public BWindow {
public:
	CubeWindow()
		: BWindow(BRect(100, 100, 100 + kW - 1, 100 + kH - 1), "vkcube_beacon",
			B_TITLED_WINDOW, B_NOT_RESIZABLE | B_QUIT_ON_WINDOW_CLOSE),
		fQuit(false)
	{
		fBitmap = new BBitmap(BRect(0, 0, kW - 1, kH - 1), B_RGB32);
		fView = new CubeView(Bounds(), fBitmap);
		AddChild(fView);
		fThread = spawn_thread(RenderEntry, "vk render", B_DISPLAY_PRIORITY, this);
		resume_thread(fThread);
	}
	bool QuitRequested() override
	{
		fQuit = true;
		status_t st;
		Unlock();
		wait_for_thread(fThread, &st);
		Lock();
		return true;
	}
private:
	static status_t RenderEntry(void* p) { ((CubeWindow*)p)->Render(); return 0; }
	void Render()
	{
		Gpu g;
		InitGpu(g);
		int frames = 0, total = 0;
		fprintf(stderr, "render thread: GPU ready\n");
		bigtime_t t0 = system_time(), start = t0;
		while (!fQuit) {
			::Frame(g, (system_time() - start) / 1e6f, false, kBg);
			if (++total == 1) fprintf(stderr, "render thread: first frame done\n");
			if (LockWithTimeout(100000) != B_OK)
				continue;
			// B_RGB32 is BGRA in memory, as the Vulkan image
			memcpy(fBitmap->Bits(), g.mapped, kW * kH * 4);
			fView->Invalidate();
			frames++;
			bigtime_t now = system_time();
			if (now - t0 >= 1000000) {
				char title[96];
				snprintf(title, sizeof(title), "vkcube_beacon: %.1f fps", frames * 1e6 / (now - t0));
				SetTitle(title);
				printf("%s\n", title);
				fflush(stdout);
				frames = 0;
				t0 = now;
			}
			Unlock();
		}
		FreeGpu(g);
	}
	BBitmap* fBitmap;
	CubeView* fView;
	thread_id fThread;
	volatile bool fQuit;
};

int
main(int argc, char** argv)
{
	if (argc >= 2 && strcmp(argv[1], "--headless") == 0)
		return Headless(argc >= 3 ? atoi(argv[2]) : 300);
	if (argc >= 2 && strcmp(argv[1], "--clear") == 0)
		return Clears(argc >= 3 ? atoi(argv[2]) : 100);
	setvbuf(stdout, NULL, _IOLBF, 0);
	BApplication app("application/x-vnd.Beacon-vkcube");
	(new CubeWindow())->Show();
	app.Run();
	return 0;
}
