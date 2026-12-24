#include <ev2/defines.h>

#include "frame_graph.h"

#include "backends/vulkan/context.h"
#include "backends/vulkan/pipeline.h"

#include "utils/platform.h"

#include <glm/gtc/type_ptr.hpp>
#include "imgui/inspector.h"

#include <cstring>

namespace ev2 {

//------------------------------------------------------------------------------
// Impl

static Result reset_frame_context(GfxContext *ctx, FrameContext *frame)
{
	VkResult vk_result = VK_SUCCESS;
	//------------------------------------------------------------------------------
	// cleaup previous state

	frame->pending_passes.clear();
	frame->frame_graph.reset();

	for (TransientCommands &commands : frame->commands) {
		vk_result = commands.reset();

		if (vk_result != VK_SUCCESS)
			return EUNKNOWN;
	}

	vk_result = vkResetDescriptorPool(ctx->device, frame->descriptor_pool, 0);

	if (vk_result != VK_SUCCESS)
		return EUNKNOWN;

	return SUCCESS;
}

VkResult create_depth_stencil_image(GfxContext *ctx, uint32_t w, uint32_t h,
									  ImageID* out_image, VkImageView *out_view)
{
	VkImageCreateInfo create_info  = {
		.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
    	.flags = 0,
    	.imageType = VK_IMAGE_TYPE_2D, 
    	.format = VK_FORMAT_D32_SFLOAT_S8_UINT,
    	.extent = VkExtent3D{
			.width = w,
			.height = h,
			.depth = 1,
		},
    	.mipLevels = 1, 
    	.arrayLayers = 1,
    	.samples = VK_SAMPLE_COUNT_1_BIT,
    	.tiling = VK_IMAGE_TILING_OPTIMAL,
    	.usage = 
			VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
			VK_IMAGE_USAGE_SAMPLED_BIT,
    	.sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    	.queueFamilyIndexCount = 0,
    	.pQueueFamilyIndices = nullptr,
    	.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
	};

	VmaAllocationCreateInfo alloc_info = {
		.flags = 0,
		.usage = VMA_MEMORY_USAGE_AUTO,
		.requiredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
		.preferredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
	};

	VkImage vk_image = VK_NULL_HANDLE;
	VmaAllocation allocation = VK_NULL_HANDLE;

	VkResult result = 
		vmaCreateImage(ctx->allocator, &create_info, &alloc_info, &vk_image, &allocation, nullptr);

	if (result != VK_SUCCESS) {
		log_error("Failed to create depth + stencil image");
		return result;
	}

	VkImageAspectFlags aspect_mask = 
		VK_IMAGE_ASPECT_DEPTH_BIT |
		VK_IMAGE_ASPECT_STENCIL_BIT;

	VkFormat format = VK_FORMAT_D32_SFLOAT_S8_UINT;

	Image image = {
		.image = vk_image,
		.allocation = allocation,
		.aspect_mask = aspect_mask,
		.format = format,
		.w = w,
		.h = h,
		.d = 1,
		.levels = 1,
	};

	*out_image = ctx->emplace_image(std::move(image));

	Image *p_image = ctx->get_image_unchecked(*out_image);

	ImageViewKey view_key = {
		.type = VK_IMAGE_VIEW_TYPE_2D,
		.aspectMask = aspect_mask,
		.baseMipLevel = 0,
		.levelCount = 1,
		.baseArrayLayer = 0,
		.layerCount = 1,
		.format = format,
	};

	VkImageView view = get_image_view(ctx, p_image, view_key);
	if (view == VK_NULL_HANDLE) {
		log_error("Failed to create depth + stencil image view");
		return result;
	}

	*out_view = view;

	return result;
}

static VkResult create_color_image(GfxContext *ctx, uint32_t w, uint32_t h,
									  ImageID* out_image, VkImageView *out_view)
{
	VkImageCreateInfo create_info  = {
		.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
    	.flags = 0,
    	.imageType = VK_IMAGE_TYPE_2D, 
    	.format = ctx->swap_chain.image_format,
    	.extent = VkExtent3D{
			.width = w,
			.height = h,
			.depth = 1,
		},
    	.mipLevels = 1, 
    	.arrayLayers = 1,
    	.samples = VK_SAMPLE_COUNT_1_BIT,
    	.tiling = VK_IMAGE_TILING_OPTIMAL,
    	.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
    	.sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    	.queueFamilyIndexCount = 0,
    	.pQueueFamilyIndices = nullptr,
    	.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
	};

	VmaAllocationCreateInfo alloc_info = {
		.flags = 0,
		.usage = VMA_MEMORY_USAGE_AUTO,
		.requiredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
		.preferredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
	};

	VkImage vk_image = VK_NULL_HANDLE;
	VmaAllocation allocation = VK_NULL_HANDLE;

	VkResult result = 
		vmaCreateImage(ctx->allocator, &create_info, &alloc_info, &vk_image, &allocation, nullptr);

	if (result != VK_SUCCESS) {
		log_error("Failed to create color image");
		return result;
	}

	VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT;

	Image image = {
		.image = vk_image,
		.allocation = allocation,
		.aspect_mask = VK_IMAGE_ASPECT_COLOR_BIT,
		.format = create_info.format,
		.w = w,
		.h = h,
		.d = 1,
		.levels = 1,
	};

	ImageID handle = ctx->emplace_image(std::move(image));

	*out_image = handle;

	Image *p_image = ctx->get_image_unchecked(*out_image);

	ImageViewKey view_key = {
		.type = VK_IMAGE_VIEW_TYPE_2D,
		.aspectMask = aspect,
		.baseMipLevel = 0,
		.levelCount = 1,
		.baseArrayLayer = 0,
		.layerCount = 1,
		.format = create_info.format,
	};

	VkImageView view = get_image_view(ctx, p_image, view_key);
	if (view == VK_NULL_HANDLE) {
		log_error("Failed to create depth + stencil image view");
		return result;
	}

	*out_view = view;

	return result;
}

//------------------------------------------------------------------------------
// Interface

RenderTarget *create_render_target_internal(
	GfxContext *ctx,
	uint32_t w, uint32_t h,
	VkImageView color_view,
	VkImageView depth_view,
	RenderTargetFlags flags
)
{
	RenderTarget *target = new RenderTarget{
		.w = w,
		.h = h,
		.flags = flags,
	};

	VkResult result = VK_SUCCESS; 

	if (flags & RENDER_TARGET_CREATE_DEPTH_BIT) {
		if (depth_view) {
			log_error(
				"RENDER_TARGET_CREATE_DEPTH_BIT set while depth_view is not VK_NULL_HANDLE"); 
			return nullptr;
		}
		result = create_depth_stencil_image(ctx, w, h, &target->depth_img, &target->depth_view);
		if (result != VK_SUCCESS)
			goto cleanup;
	} else {
		target->depth_view = depth_view;
	}

	if (flags & RENDER_TARGET_CREATE_COLOR_BIT) {
		if (color_view) {
			log_error(
				"RENDER_TARGET_CREATE_COLOR_BIT set while and color_view is not VK_NULL_HANDLE"); 
			return nullptr;
		}
		result = create_color_image(ctx, w, h, &target->color_img, &target->color_view);
		if (result != VK_SUCCESS)
			goto cleanup;
	} else {
		target->color_view = color_view;
	}

	return target;
cleanup:
	log_error(
		"Failed to create render target:\n"
		"\t w=%d\n"
		"\t h=%d\n",
		"\t color=%b\n",
		"\t depth=%b\n",
		w, h, 
		flags & RENDER_TARGET_CREATE_COLOR_BIT, 
		flags & RENDER_TARGET_CREATE_DEPTH_BIT 
	);

	if (target->flags & RENDER_TARGET_CREATE_DEPTH_BIT &&
		target->depth_img.is_valid())
			destroy_image_internal(ctx, target->depth_img);

	if (target->flags & RENDER_TARGET_CREATE_COLOR_BIT &&
		target->color_img.is_valid())
			destroy_image_internal(ctx, target->color_img);
	return {};
}

void destroy_render_target_internal(
	GfxContext *ctx, 
	RenderTarget* target
)
{
	if (target->flags & RENDER_TARGET_CREATE_DEPTH_BIT) {
		if (target->depth_img.is_valid())
			destroy_image(ctx, target->depth_img);
	}

	if (target->flags & RENDER_TARGET_CREATE_COLOR_BIT) {
		if (target->color_img.is_valid())
			destroy_image(ctx, target->color_img);
	}

	delete target;
}

RenderTargetID create_render_target(
	GfxContext *ctx, 
	uint32_t w, 
	uint32_t h, 
	RenderTargetFlags flags
)
{
	RenderTarget * target = create_render_target_internal(
		ctx, 
		w, h, 
		VK_NULL_HANDLE, 
		VK_NULL_HANDLE, 
		flags
	);

	return EV2_HANDLE_CAST(RenderTarget, target);
}

void destroy_render_target(
	GfxContext *ctx, 
	RenderTargetID h
)
{
	RenderTarget *target = EV2_TYPE_PTR_CAST(RenderTarget, h);
	destroy_render_target_internal(ctx, target);
}

VkImageView get_render_target_color_view(RenderTargetID handle)
{
	RenderTarget *target = EV2_TYPE_PTR_CAST(RenderTarget, handle);
	return target->color_view;
}

ImageID get_render_target_color_image(RenderTargetID handle)
{
	RenderTarget *target = EV2_TYPE_PTR_CAST(RenderTarget, handle);
	assert(target);
	return target->color_img;
}

ImageID get_render_target_depth_image(RenderTargetID handle)
{
	RenderTarget *target = EV2_TYPE_PTR_CAST(RenderTarget, handle);
	assert(target);
	return target->depth_img;
}

void get_render_target_views(RenderTargetID handle,
							 VkImageView *color, VkImageView *depth)
{
	RenderTarget *target = EV2_TYPE_PTR_CAST(RenderTarget, handle);
	assert(target);

	if (color && (target->flags & RENDER_TARGET_CREATE_COLOR_BIT))
		*color = target->color_view;
	if (depth && (target->flags & 
		(RENDER_TARGET_CREATE_DEPTH_BIT | RENDER_TARGET_CREATE_STENCIL_BIT)))
		*depth = target->depth_view;
}

void get_render_target_images(RenderTargetID handle,
	ev2::ImageID *color, ev2::ImageID *depth)
{
	RenderTarget *target = EV2_TYPE_PTR_CAST(RenderTarget, handle);
	assert(target);

	if (color && (target->flags & RENDER_TARGET_CREATE_COLOR_BIT))
		*color = target->color_img;
	if (depth && (target->flags & 
		(RENDER_TARGET_CREATE_DEPTH_BIT | RENDER_TARGET_CREATE_STENCIL_BIT)))
		*depth = target->depth_img;
}

ViewID create_view(GfxContext *ctx, const float view[], const float proj[])
{
	View data = view_data_from_matrices(view, proj);

	return ctx->emplace_view(std::move(data));
}

void update_view(GfxContext *ctx, ViewID handle, const float view[], const float proj[])
{
	View *data = ctx->view_pool->get_checked(to_pool_id(handle));

	if (!data) {
		log_error("ViewID %lu is invalid", (unsigned long)handle.id);
		return;
	}

	*data = view_data_from_matrices(view, proj);
}

void destroy_view(GfxContext *ctx, ViewID handle)
{
	ctx->view_pool->deallocate(to_pool_id(handle));
}

TransformID create_transform(GfxContext *ctx, const float T[])
{
	glm::mat4 mat = T ? glm::make_mat4(T) : glm::mat4(1.f);
	uint32_t id = ctx->transforms_gpu.add(mat);
	return TransformID{.id = id, .gen = 0};
}

void get_transform(GfxContext *ctx, TransformID id, float T[])
{
	memcpy(T, glm::value_ptr(ctx->transforms_gpu.data[id.id]), sizeof(glm::mat4));
}

void update_transform(GfxContext *ctx, TransformID id, const float T[])
{
	glm::mat4 mat = glm::make_mat4(T);
	ctx->transforms_gpu.set(id.id, mat);
}

void destroy_transform(GfxContext *ctx, TransformID id)
{
	ctx->transforms_gpu.remove(id.id);
}

static UserPass *create_pass(GfxContext *ctx, FrameContext *frame,
							std::string &&name, uint32_t queue_family_index)
{
	UserPass *pass = &frame->pending_passes.emplace_back(UserPass{
		.ctx = ctx,
		.node = PassNode{
			.name = std::move(name),
			.queue_family_index = queue_family_index
		}
	});

	return pass;
}

PassID begin_gfx_pass(
	GfxContext *ctx, 
	RenderTargetID target_handle, ViewID view_handle,
	Rect in_viewport, Rect in_scissor
)
{
	GfxPassInfo info = {
		.target = target_handle,
		.view = view_handle,
		.viewport = in_viewport,
		.scissor = in_scissor,
	};

	return begin_gfx_pass(ctx, &info);
}

// @brief Pixel dimensions a pass actually renders into: its viewport rect when
// one was given, otherwise the full extent of the target (or the swapchain, for
// a pass that draws straight to the screen).
static glm::uvec2 resolve_pass_resolution(GfxContext *ctx, const GfxPassInfo *info)
{
	glm::uvec2 target_size = glm::uvec2(
		ctx->swap_chain.extent.width, ctx->swap_chain.extent.height);

	if (info->target.is_valid()) {
		if (const RenderTarget *t = EV2_TYPE_PTR_CAST(RenderTarget, info->target))
			target_size = glm::uvec2(t->w, t->h);
	}

	const Rect &vp = info->viewport;

	const bool whole = vp.w == 0 || vp.h == 0 ||
		vp.w == WHOLE_IMAGE.w || vp.h == WHOLE_IMAGE.h;

	return whole ? target_size : glm::uvec2(vp.w, vp.h);
}

PassID begin_gfx_pass(GfxContext *ctx, const GfxPassInfo *info)
{
	ctx->assert_inside_frame();

	ViewID view_id = info->view.is_valid() ? info->view : ctx->default_view;

	FrameContext *frame = ctx->get_current_frame();

	std::string name = info->name ? 
		info->name : ("graphics" + std::to_string((int)frame->pending_passes.size())); 

	UserPass *pass = create_pass(
		ctx, frame,
		std::move(name),
		ctx->graphics_family->index
	);

	Rect scissor = info->scissor;

	if (info->scissor.h == 0 || info->scissor.w == 0) {
		scissor = info->viewport;
	}

	std::unique_ptr<RenderPass> gfx (new RenderPass{
		.target = info->target,
		.view = view_id,
		.viewport = info->viewport,
		.scissor = scissor,
		.info = *info
	});

	VkDescriptorSetLayout layout = 
		ctx->get_base_descriptor_set_layout(EV2_BASE_SET_PER_PASS); 

	VkDescriptorSetAllocateInfo alloc_info = {
		.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
		.descriptorPool = frame->descriptor_pool,
		.descriptorSetCount = 1,
		.pSetLayouts = &layout,
	};

	VkResult result =
		vkAllocateDescriptorSets(ctx->device, &alloc_info, &gfx->descriptor_set);

	if (result != VK_SUCCESS)
		return EV2_NULL_HANDLE(Pass);

	// The set is written in end_frame: gpu_pass_info may reallocate its buffer
	// as passes are added, so the buffer handle isn't final until then.
	const View *view_data = ctx->view_pool->get_checked(to_pool_id(view_id));

	if (!view_data) {
		log_error("begin_gfx_pass: invalid ViewID %lu", (unsigned long)view_id.id);
		return EV2_NULL_HANDLE(Pass);
	}

	gfx->pass_data_idx = frame->gpu_pass_info.add(
		pass_data_from_view(*view_data, resolve_pass_resolution(ctx, info)));

	pass->node.gfx = std::move(gfx);

	const bool render_to_swapchain = !info->target.is_valid();

	PassID pass_id = EV2_HANDLE_CAST(Pass, pass); 

	if (render_to_swapchain) {
		ev2::cmd_use_image(pass_id, ctx->depth_buffer, ev2::USAGE_DEPTH_ATTACHMENT);
	} else if (RenderTarget *target = EV2_TYPE_PTR_CAST(RenderTarget,info->target)){
		if (target->depth_img.is_valid())
			ev2::cmd_use_image(pass_id, target->depth_img, ev2::USAGE_DEPTH_ATTACHMENT);
		if (target->color_img.is_valid())
			ev2::cmd_use_image(pass_id, target->color_img, ev2::USAGE_COLOR_ATTACHMENT);
	}

	return pass_id; 
}

PassID begin_compute_pass(GfxContext *ctx, const char *name)
{
	ctx->assert_inside_frame();
	FrameContext *frame = ctx->get_current_frame();

	std::string name_str = name ? 
		name : ("compute" + std::to_string((int)frame->pending_passes.size()));

	UserPass *pass = create_pass(
		ctx,
		frame,
		std::move(name_str),
		ctx->graphics_family->index
	);

	return EV2_HANDLE_CAST(Pass, pass);
}

void end_pass(GfxContext *ctx, PassID pass_handle)
{
	assert(pass_handle.is_valid());

	FrameContext *frame = ctx->get_current_frame();

	UserPass *pass = EV2_TYPE_PTR_CAST(UserPass, pass_handle);

	// The emptied shell stays in pending_passes until the frame context is
	// reset; the handle must not be used after this.
	fg_place_node(frame->frame_graph.get(), std::move(pass->node));
}

#define check_input(input) assert(input.is_valid())

void cmd_use_buffer(
	PassID pass_id,
	BufferID buf_id,
	Usage usage
)
{
	check_input(pass_id);
	check_input(buf_id);

	UserPass *pass = EV2_TYPE_PTR_CAST(UserPass, pass_id);

	assert(!pass->ctx->get_buffer(buf_id)->state.deleted);

	pass->node.usr_commands.push_back(CmdUseBuffer{
		.buffer = buf_id,
		.usage = usage
	});
}

void cmd_use_image(
	PassID pass_id,
	ImageID img_id,
	Usage usage
)
{
	check_input(pass_id);
	check_input(img_id);

	UserPass *pass = EV2_TYPE_PTR_CAST(UserPass, pass_id);

	assert(!pass->ctx->get_image(img_id)->state.deleted);

	pass->node.usr_commands.push_back(CmdUseImage{
		.image = img_id,
		.usage = usage
	});
}

void cmd_bind_resources(PassID pass_id, BindingsID bindings_id)
{
	check_input(pass_id);
	check_input(bindings_id);

	UserPass *pass = EV2_TYPE_PTR_CAST(UserPass, pass_id);

	Bindings *bindings = pass->ctx->get_bindings(bindings_id);

	if (!bindings->writes.empty()) {
		log_warn("Binding resources with pending writes. Remember to call flush_bindings");
	}

	pass->node.usr_commands.push_back(CmdBindResources{
		.bindings = bindings_id
	});
}

void cmd_bind_compute_pipeline(PassID pass_id, ComputePipelineID pipeline_id)
{
	check_input(pass_id);
	check_input(pipeline_id);

	UserPass *pass = EV2_TYPE_PTR_CAST(UserPass, pass_id);
	ComputePipeline *pipeline = pass->ctx->get_compute_pipeline(pipeline_id);

	if (!pipeline) {
		log_error("Invalid pipeline handle %lld", (unsigned long long)pipeline_id.id);
		return;
	}

	pass->node.usr_commands.push_back(CmdBindComputePipeline{
		.pipeline = pipeline_id
	});
}

static void cmd_push_constant_internal(
	UserPass* pass,
	BasePipeline *pipeline, 
	uint32_t offset, 
	uint32_t size, 
	void *data
)
{
	uint32_t max_size = pass->ctx->caps.limits.maxPushConstantsSize; 

	if (offset & 0x3) {
		log_error("Push constant byte offset must be a multiple of 4");
		return;
	}

	if (size & 0x3) {
		log_error("Push constant size must be a multiple of 4");
		return;
	}

	if (offset >= max_size) {
		log_error("Push constant byte offset must be less than %d (offset=%d)", 
			max_size, offset);
		return;
	}

	if (size > max_size - offset) {
		log_error("Push constant size exceed range limits (offset=%d, size=%d, max=%d",
			offset, size, max_size);
		return;
	}

	uint32_t src_offset = pass->node.push_constant_data.size();

	pass->node.push_constant_data.push_range((char*)data, size);
	pass->node.usr_commands.push_back(CmdPushConstant{
		.pipeline = pipeline,
		.src_offset = src_offset,
		.offset = offset,
		.size = size,
	});
}

void cmd_push_constant(
	PassID pass_id, 
	ComputePipelineID pipeline_id, 
	uint32_t offset, 
	uint32_t size, 
	void *data
)
{
	check_input(pass_id);
	check_input(pipeline_id);

	UserPass *pass = EV2_TYPE_PTR_CAST(UserPass, pass_id);
	ComputePipeline *pipeline = pass->ctx->get_compute_pipeline(pipeline_id);
	cmd_push_constant_internal(pass, &pipeline->base, offset, size, data);
}

void cmd_push_constant(
	PassID pass_id, 
	GfxPipelineID pipeline_id, 
	uint32_t offset, 
	uint32_t size, 
	void *data
)
{
	check_input(pass_id);
	check_input(pipeline_id);

	UserPass *pass = EV2_TYPE_PTR_CAST(UserPass, pass_id);
	GfxPipeline *pipeline = pass->ctx->get_gfx_pipeline(pipeline_id);
	cmd_push_constant_internal(pass, &pipeline->base, offset, size, data);
}

void cmd_dispatch(
	PassID pass_id,
	uint32_t countx, 
	uint32_t county, 
	uint32_t countz
)
{
	check_input(pass_id);

	UserPass *pass = EV2_TYPE_PTR_CAST(UserPass, pass_id);

	pass->node.usr_commands.push_back(CmdDispatch{
		.counts = {
			countx, county, countz
		}
	});
}

void cmd_custom(
	PassID pass_id,
	std::function<void(VkCommandBuffer)>&& callback
) 
{
	check_input(pass_id);

	UserPass *pass = EV2_TYPE_PTR_CAST(UserPass, pass_id);

	pass->node.usr_commands.push_back(CmdCustom{
		.callback_id = (uint32_t)pass->node.custom_callbacks.size()
	});
	pass->node.custom_callbacks.push_back(std::move(callback));
}

void cmd_bind_gfx_pipeline(PassID pass_id, GfxPipelineID pipeline_id)
{
	UserPass *pass = EV2_TYPE_PTR_CAST(UserPass, pass_id);
	GfxPipeline *pipeline = pass->ctx->get_gfx_pipeline(pipeline_id);

	if (!pipeline) {
		log_error("Invalid pipeline handle %lld", (unsigned long long)pipeline_id.id);
		return;
	}

	pass->node.usr_commands.push_back(CmdBindGfxPipeline{
		.pipeline = pipeline_id
	});
}

void cmd_bind_index_buffer(PassID pass_id, BufferID buf_id, size_t offset)
{
	check_input(pass_id);
	check_input(buf_id);

	UserPass *pass = EV2_TYPE_PTR_CAST(UserPass, pass_id);
	pass->node.usr_commands.push_back(CmdBindIndexBuffer{
		.buffer = buf_id,
		.offset = offset
	});
}

void cmd_bind_vertex_buffer(PassID pass_id, BufferID buf_id, size_t offset)
{
	check_input(pass_id);
	check_input(buf_id);

	UserPass *pass = EV2_TYPE_PTR_CAST(UserPass, pass_id);
	pass->node.usr_commands.push_back(CmdBindVertexBuffer{
		.buffer = buf_id,
		.offset = offset
	});
}

void cmd_draw_indirect(PassID pass_id, BufferID buf_id, size_t offset, uint32_t count, uint32_t stride) 
{
	check_input(pass_id);
	check_input(buf_id);

	UserPass *pass = EV2_TYPE_PTR_CAST(UserPass, pass_id);
	pass->node.usr_commands.push_back(CmdDrawIndirect{
		.buffer = buf_id,
		.offset = offset,
		.count = count, 
		.stride = stride,
	});
}

void cmd_draw_mesh(PassID pass_id, MeshID mesh, uint32_t first_instance, uint32_t instance_count)
{
	assert(pass_id.is_valid());

	UserPass *pass = EV2_TYPE_PTR_CAST(UserPass, pass_id);

	mesh_ensure_loaded_gpu(pass->ctx, mesh);

	pass->node.usr_commands.push_back(CmdDrawMesh{
		.mesh = mesh,
		.first_instance = first_instance,
		.instance_count = instance_count,
	});
}

double get_current_time(GfxContext *ctx)
{
	return ctx->last_frame_secs;
}

Result begin_frame(GfxContext *ctx)
{
	ctx->assert_outside_frame();

	FrameContext *frame = ctx->get_current_frame();
	uint64_t old_frame_index = frame->index;
	Result result = ev2::SUCCESS; 

	if (!ctx->is_swap_chain_valid)
		result = ctx->reset_swap_chain();
	
	if (result != ev2::SUCCESS)
		return result;

	if (ctx->frame_counter >= ctx->max_frames_in_flight)
		result = ctx->wait_for_frame_completion(old_frame_index);


	//----------------------------------------------------------------------------
	// Manage timing

	uint32_t interval_ns = 1000000000/ctx->framerate_hz;

	struct timespec ts_prev = ctx->last_frame_ts; 
	struct timespec ts_wait = {
		.tv_sec = ts_prev.tv_sec,
		.tv_nsec = ts_prev.tv_nsec + interval_ns 
	};

	if (ts_wait.tv_nsec >= 1000000000) {
		++ts_wait.tv_sec;
		ts_wait.tv_nsec -= 1000000000;
	}

	result = platform::sleep_until(&ts_wait);
	if (result != ev2::SUCCESS)
		return result;

	struct timespec ts_now = platform::monotonic_clock_time();
	ctx->last_frame_ts = ts_now;

	double now_sec = ctx->seconds_since_start(ts_now);
	ctx->last_frame_secs = now_sec;

	frame->dt = now_sec - ctx->seconds_since_start(ts_prev);
	frame->t = now_sec;

	if (result != ev2::SUCCESS)
		return result;

	//----------------------------------------------------------------------------
	// Acquire swapchain image
	
	constexpr uint64_t timeout_ns = 1e9;

	VkAcquireNextImageInfoKHR acquire_info = {
		.sType = VK_STRUCTURE_TYPE_ACQUIRE_NEXT_IMAGE_INFO_KHR,
		.swapchain = ctx->swap_chain.swapchain,
		.timeout = timeout_ns,
		.semaphore = frame->image_available_sempahore,
		.fence = VK_NULL_HANDLE,
		.deviceMask = (uint32_t)(1 << ctx->physical_device_index),
	};

	uint32_t image_index;
	for (;;) {
		acquire_info.swapchain = ctx->swap_chain.swapchain;
		VkResult vk_result = vkAcquireNextImage2KHR(ctx->device, &acquire_info, &image_index);

		if (vk_result == VK_ERROR_OUT_OF_DATE_KHR) {
			result = ctx->reset_swap_chain();
			if (result != SUCCESS)
				return result;
			// No image was acquired. Retry against the replacement swapchain.
			continue;
		}
		if (vk_result != VK_SUCCESS && vk_result != VK_SUBOPTIMAL_KHR)
			return set_error(ev2::EBAD_SWAPCHAIN, "failed to acquire swap chain image!");
		if (vk_result == VK_SUBOPTIMAL_KHR)
			ctx->is_swap_chain_valid = false;
		break;
	}

	//------------------------------------------------------------------------------
	// Cleanup frame context if previously used
	
	if (old_frame_index >= ctx->max_frames_in_flight) {
		result = reset_frame_context(ctx, frame);

		if (result != SUCCESS)
			return set_error(result, "Failed to reset frame context");
	}

	frame->frame_graph.reset(fg_create(ctx));

	frame->index = ctx->frame_counter;
	frame->image_index = image_index; frame->image_use_count = 0;
	frame->screen_target = ctx->swap_chain.targets[image_index];
	frame->render_finished_semaphore = ctx->swap_chain.semaphores[image_index];

	for (std::unique_ptr<UploadPool2> &pool : ctx->upload_pools) {
		result = pool->prepare(frame->frame_graph.get());
		if (result != SUCCESS)
			return result;
	}

	//------------------------------------------------------------------------------
	// Update stuff

	ctx->assets->process_reloads();

	ctx->transforms_gpu.update(ctx);

	// Rebuilt from scratch below as passes are recorded. The GPU buffer is kept,
	// so this only resets the CPU side bookkeeping.
	frame->gpu_pass_info.clear();

	GPUFramedata gpu_data = {
		.t_sec = static_cast<uint32_t>(frame->t),
		.t_fract = (float)fmod(frame->t, 1.),
		.t = (float)frame->t,
		.dt = (float)frame->dt,
		.resolution = glm::ivec2(ctx->swap_chain.extent.width, ctx->swap_chain.extent.height)
	};

	UploadContext uc = begin_upload(ctx, sizeof(GPUFramedata), alignof(GPUFramedata));
	memcpy(uc.ptr, &gpu_data, sizeof(GPUFramedata));
	BufferUpload up = {
		.src_offset = 0,
		.dst_offset = 0,
		.size = sizeof(GPUFramedata),
	};
	commit_buffer_uploads(ctx, uc, frame->ubo, &up, 1);
	flush_uploads(ctx);

	return SUCCESS;
}

static void update_builtin_descriptor_sets(GfxContext *ctx, FrameContext *frame)
{
	FrameGraph *fg = frame->frame_graph.get();
	
	VkDescriptorBufferInfo 
		mesh_info_buffer_info,
		transform_buffer_info, 
		material_buffer_info;
	std::vector<VkWriteDescriptorSet> writes;
	writes.reserve(8);

	if (ctx->mesh_info.buffer.is_valid()) {
		mesh_info_buffer_info = {
			.buffer = ctx->get_buffer(ctx->mesh_info.buffer)->buffer,
			.offset = 0,
			.range = ctx->mesh_info.size()
		};

		writes.push_back(VkWriteDescriptorSet{
			.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
			.dstSet = frame->descriptor_set,
			.dstBinding = EV2_MESH_INFO_BINDING,
			.dstArrayElement = 0,
			.descriptorCount = 1,
			.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
			.pBufferInfo = &mesh_info_buffer_info,
		});
	}
	
	if (ctx->transforms_gpu.buffer.is_valid()) {
		transform_buffer_info = {
			.buffer = ctx->get_buffer(ctx->transforms_gpu.buffer)->buffer,
			.offset = 0,
			.range = ctx->transforms_gpu.size()
		};

		writes.push_back(VkWriteDescriptorSet{
			.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
			.dstSet = frame->descriptor_set,
			.dstBinding = EV2_TRANSFORM_BINDING,
			.dstArrayElement = 0,
			.descriptorCount = 1,
			.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
			.pBufferInfo = &transform_buffer_info,
		});
	}

	if (ctx->material_info.buffer.is_valid()) {
		material_buffer_info = {
			.buffer = ctx->get_buffer(ctx->material_info.buffer)->buffer,
			.offset = 0,
			.range = ctx->material_info.size()
		};

		writes.push_back(VkWriteDescriptorSet{
			.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
			.dstSet = frame->descriptor_set,
			.dstBinding = EV2_MATERIAL_BINDING,
			.dstArrayElement = 0,
			.descriptorCount = 1,
			.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
			.pBufferInfo = &material_buffer_info,
		});
	}

	std::vector<VkDescriptorBufferInfo> buffer_infos;

	if (frame->gpu_pass_info.buffer.is_valid()) {
		Buffer *buf = ctx->get_buffer(frame->gpu_pass_info.buffer);

		buffer_infos.reserve(fg->nodes.size());
		writes.reserve(fg->nodes.size());

		for (const ev2::PassNode &pass : fg->nodes) {
			if (!pass.gfx)
				continue;

			buffer_infos.push_back(VkDescriptorBufferInfo{
				.buffer = buf->buffer,
				.offset = frame->gpu_pass_info.get_offset(pass.gfx->pass_data_idx),
				.range = frame->gpu_pass_info.stride
			});
		}

		// Filled in a second pass so the pBufferInfo pointers stay valid: the
		// vector must not reallocate between taking a pointer and the call.
		size_t i = 0;
		for (const ev2::PassNode &pass : fg->nodes) {
			if (!pass.gfx)
				continue;

			writes.push_back(VkWriteDescriptorSet{
				.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
				.dstSet = pass.gfx->descriptor_set,
				.dstBinding = 0,
				.dstArrayElement = 0,
				.descriptorCount = 1,
				.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
				.pBufferInfo = &buffer_infos[i++]
			});
		}
	}

	if (!writes.empty()) {
		vkUpdateDescriptorSets(ctx->device,
			(uint32_t)writes.size(), writes.data(), 0, nullptr);
	}
}
ev2::Result end_frame(GfxContext *ctx)
{
	ev2::Result result = ev2::SUCCESS;

	FrameContext *frame = ctx->get_current_frame();
	FrameGraph *fg = frame->frame_graph.get();

	// Every graphics pass for this frame has now been recorded, so the pass data
	// table has its final size. Upload it, then point each pass's descriptor set
	// at its own slot - this is deferred to here because add() may reallocate the
	// buffer, invalidating any handle written earlier.
	frame->gpu_pass_info.update(ctx);
	ctx->mesh_info.update(ctx);
	ctx->transforms_gpu.update(ctx);
	ctx->material_info.update(ctx);

	for (std::unique_ptr<UploadPool2> &pool : ctx->upload_pools) {
		result = pool->flush(frame->frame_graph.get());
		if (result != SUCCESS)
			return result;
	}

	update_builtin_descriptor_sets(ctx, frame);

	result = fg_compile(fg);
	if (result != ev2::SUCCESS) {
		return set_error(ev2::EFRAME_GRAPH,"Failed to compile frame graph");
	}

	VkResult vk_result = VK_SUCCESS;

	vk_result = fg_record(fg);
	if (vk_result != VK_SUCCESS) {
		return set_error(ev2::EFRAME_GRAPH,"Failed to record frame graph");
	}

	vk_result = fg_submit(fg);
	if (vk_result != VK_SUCCESS) {
		return set_error(ev2::EFRAME_GRAPH,"Failed to submit frame graph");
	}

	// After recording the frame graph, any semaphores corresponding to deleted
	// resources are cleaned up.
	//
	// TODO: Investigate if it's worth making this more aggressive by tracking 
	// semaphore usage
	frame->cull_unused_syncs();

	ctx->process_deferred_deletions();

	++ctx->frame_counter;
	return ev2::SUCCESS;
}

//------------------------------------------------------------------------------
// TransientCommands

VkResult TransientCommands::init(VkDevice _device, uint32_t queue_family_index)
{
	this->device = _device;
	VkCommandPoolCreateInfo create_info = {
		.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
		.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT,
		.queueFamilyIndex = queue_family_index,
	};

	VkResult result = vkCreateCommandPool(device, &create_info, nullptr, &command_pool);
	return result;
}
void TransientCommands::destroy()
{
	vkDestroyCommandPool(device, command_pool, nullptr);
}

VkResult TransientCommands::reset()
{
	VkResult result = vkResetCommandPool(device, command_pool, 0);

	if (result != VK_SUCCESS)
		return result;

	for (VkCommandBuffer cmds : in_use_cmds) {
		free_cmds.push_back(cmds);
	}
	in_use_cmds.clear();

	return result;
}

VkResult TransientCommands::get_cmds(uint32_t count, VkCommandBuffer *out_cmds)
{
	VkResult result = VK_SUCCESS; 

	uint32_t free_count = (uint32_t)free_cmds.size(); 
	if (count > free_count) {
		VkCommandBufferAllocateInfo alloc_info = {
			.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
			.commandPool = command_pool,
			.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
			.commandBufferCount = count - free_count,
		};

		result = vkAllocateCommandBuffers(device, &alloc_info, &out_cmds[free_count]);
		if (result != VK_SUCCESS)
			return result;

		if (free_count)
			std::copy(free_cmds.begin(), free_cmds.end(), out_cmds);   

		free_cmds.clear();
	} else {
		for (uint32_t i = 0; i < count; ++i) {
			VkCommandBuffer cmds = free_cmds.back();
			free_cmds.pop_back();
			out_cmds[i] = cmds;
		}
	}

	for (uint32_t i = 0; i < count; ++i) {
		in_use_cmds.push_back(out_cmds[i]);
	}

	return result;
}
};

