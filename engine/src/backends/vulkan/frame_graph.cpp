#include "frame_graph.h"
#include "context.h"
#include "mesh.h"

namespace ev2 {

static void fg_use_buffer(FrameGraph &fg, GfxContext *ctx, uint32_t pass_idx, const CmdUseBuffer &cmd);
static void fg_use_image(FrameGraph &fg, GfxContext *ctx, uint32_t pass_idx, const CmdUseImage &cmd);

static void populate_rendering_info(
	const RenderTarget *p_target,
	const RenderPass *pass,
	VkRenderingInfo *p_rendering_info,
	VkRenderingAttachmentInfo *p_color_info,
	VkRenderingAttachmentInfo *p_depth_info,
	VkRenderingAttachmentInfo *p_stencil_info
)
{
	const GfxPassInfo &info = pass->info;

	bool has_color = p_target->color_view != VK_NULL_HANDLE;
	bool has_depth = p_target->depth_view != VK_NULL_HANDLE;
	bool has_stencil = has_depth;

	if (has_color) {
		*p_color_info = VkRenderingAttachmentInfo{
			.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
			.imageView = p_target->color_view,
			.imageLayout = VK_IMAGE_LAYOUT_GENERAL,
			.resolveMode = VK_RESOLVE_MODE_NONE,
			.resolveImageLayout = VK_IMAGE_LAYOUT_UNDEFINED,
			.loadOp = info.clear_color ? 
				VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD,
			.storeOp = VK_ATTACHMENT_STORE_OP_STORE,
			.clearValue = VkClearValue{
				.color = {
					.float32 = {
						info.color_clear_value[0],
						info.color_clear_value[1],
						info.color_clear_value[2],
						info.color_clear_value[3],
					}
				}
			},
		};
	}

	if (has_depth) {
		*p_depth_info = VkRenderingAttachmentInfo{
			.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
			.imageView = p_target->depth_view,
			.imageLayout = VK_IMAGE_LAYOUT_GENERAL,
			.resolveMode = VK_RESOLVE_MODE_NONE,
			.resolveImageView = VK_NULL_HANDLE,
			.resolveImageLayout = VK_IMAGE_LAYOUT_UNDEFINED,
			.loadOp = pass->info.clear_depth ? 
				VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD,
			.storeOp = VK_ATTACHMENT_STORE_OP_STORE,
			.clearValue = VkClearValue{
				.depthStencil = {
					.depth = info.depth_clear_value,
					.stencil = 0
				}
			},
		};
	}
	if (has_stencil) {
		*p_stencil_info = VkRenderingAttachmentInfo{
			.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
			.imageView = p_target->depth_view,
			.imageLayout = VK_IMAGE_LAYOUT_GENERAL,
			.resolveMode = VK_RESOLVE_MODE_NONE,
			.resolveImageLayout = VK_IMAGE_LAYOUT_UNDEFINED,
			.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
			.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
			.clearValue = VkClearValue{
				.depthStencil = {
					.depth = 0,
					.stencil = 0
				}
			},
		};
	}

	*p_rendering_info = VkRenderingInfo{
		.sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
		.flags = 0,
		.renderArea = VkRect2D{
			.offset = {.x = 0, .y = 0,},
			.extent = {.width = p_target->w, .height = p_target->h}
		},
		.layerCount = 1,
		.viewMask = 0,
		.colorAttachmentCount = has_color ? 1U : 0U,
		.pColorAttachments = has_color ? p_color_info : nullptr,
		.pDepthAttachment = has_depth ? p_depth_info : nullptr,
		.pStencilAttachment = has_stencil ? p_stencil_info : nullptr,
	};
}

static bool access_contains_write(VkAccessFlags2 access)
{
    constexpr VkAccessFlags2 writeMask =
        VK_ACCESS_2_SHADER_WRITE_BIT |
        VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT |
        VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
        VK_ACCESS_2_TRANSFER_WRITE_BIT |
        VK_ACCESS_2_HOST_WRITE_BIT |
        VK_ACCESS_2_MEMORY_WRITE_BIT |
        VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR |
        VK_ACCESS_2_TRANSFORM_FEEDBACK_WRITE_BIT_EXT |
        VK_ACCESS_2_TRANSFORM_FEEDBACK_COUNTER_WRITE_BIT_EXT |
        VK_ACCESS_2_COMMAND_PREPROCESS_WRITE_BIT_NV |
        VK_ACCESS_2_VIDEO_DECODE_WRITE_BIT_KHR |
        VK_ACCESS_2_VIDEO_ENCODE_WRITE_BIT_KHR |
        VK_ACCESS_2_OPTICAL_FLOW_WRITE_BIT_NV;

    return (access & writeMask) != 0;
}

static ResourceStateFlags usage_to_state_flags(Usage usage)
{
	switch(usage) {
		case USAGE_TRANSFER_SRC:
			return ResourceStateFlags{
				.access = VK_ACCESS_2_TRANSFER_READ_BIT, 
				.stage = VK_PIPELINE_STAGE_2_TRANSFER_BIT
			};
		case USAGE_TRANSFER_DST:
			return ResourceStateFlags{
				.access = VK_ACCESS_2_TRANSFER_WRITE_BIT, 
				.stage = VK_PIPELINE_STAGE_2_TRANSFER_BIT
			};
		case USAGE_UNIFORM_READ:
			return ResourceStateFlags{
				.access = VK_ACCESS_2_UNIFORM_READ_BIT, 
				.stage = 
					VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | 
					VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | 
					VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT
			};
		case USAGE_SAMPLED_GRAPHICS:
			return ResourceStateFlags{
				.access = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, 
				.stage = VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT
			};
		case USAGE_SAMPLED_COMPUTE:
			return ResourceStateFlags{
				.access = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, 
				.stage = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT
			};
			
		case USAGE_COLOR_ATTACHMENT:
			return ResourceStateFlags{
				.access = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, 
				.stage = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT
			};
		case USAGE_DEPTH_ATTACHMENT:
			return ResourceStateFlags{
				.access = 
					VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
					VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT, 
				.stage = 
					VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT_KHR |
					VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT_KHR
			};
    	case USAGE_STORAGE_READ_GRAPHICS:
			return ResourceStateFlags{
				.access = VK_ACCESS_2_SHADER_STORAGE_READ_BIT,
				.stage = VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT
			};
		case USAGE_STORAGE_READ_COMPUTE:
			return ResourceStateFlags{
				.access = VK_ACCESS_2_SHADER_STORAGE_READ_BIT,
				.stage = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT
			};
		case USAGE_STORAGE_WRITE_COMPUTE:
			return ResourceStateFlags{
				.access = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
				.stage = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT
			};
		case USAGE_STORAGE_READ_WRITE_COMPUTE:
			return ResourceStateFlags{
				.access = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
				.stage = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT
			};
		case USAGE_INDEX_INPUT:
			return ResourceStateFlags{
				.access = VK_ACCESS_2_INDEX_READ_BIT,
				.stage = VK_PIPELINE_STAGE_2_INDEX_INPUT_BIT,
			};
		case USAGE_VERTEX_INPUT:
			return ResourceStateFlags{
				.access = VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT,
				.stage = VK_PIPELINE_STAGE_2_VERTEX_ATTRIBUTE_INPUT_BIT,
			};
		case USAGE_MAX_ENUM:
		case USAGE_UNDEFINED:
		default:
			return {};
	}
	return {};
}

enum PassReadWrite{
	PASS_READ = 0x1,
	PASS_WRITE = 0x2,
	PASS_RW = 0x3,
};

static uint8_t usage_to_rw_flags(Usage usage)
{
	switch(usage) {
		case USAGE_TRANSFER_SRC:
		case USAGE_UNIFORM_READ:
		case USAGE_VERTEX_INPUT:
		case USAGE_INDEX_INPUT:
		case USAGE_SAMPLED_GRAPHICS:
		case USAGE_STORAGE_READ_GRAPHICS:
		case USAGE_STORAGE_READ_COMPUTE:
		case USAGE_SAMPLED_COMPUTE:
			return PASS_READ;

		case USAGE_TRANSFER_DST:
		case USAGE_COLOR_ATTACHMENT:
		case USAGE_STORAGE_WRITE_COMPUTE:
			return PASS_WRITE;

		case USAGE_DEPTH_ATTACHMENT:
		case USAGE_STORAGE_READ_WRITE_COMPUTE:
			return PASS_READ | PASS_WRITE;

		case USAGE_MAX_ENUM:
		case USAGE_UNDEFINED:
		default:
			return {};
			break;
	}
	return {};
}

static ResourceStateFlags update_resource_state(ResourceState *state, Usage usage, uint32_t queue_family)
{
	ResourceStateFlags flags = usage_to_state_flags(usage);
	uint8_t rw = usage_to_rw_flags(usage);

	if (rw & PASS_WRITE) {
		return state->set_write(flags.access, flags.stage, queue_family);
	}
	else if (rw & PASS_READ) {
		return state->set_read(flags.access, flags.stage, queue_family);
	}

	return {};
}

static PassEdge *get_or_insert_edge(FrameGraph *fg, const PassEdge& edge)
{
	auto [it, inserted] = fg->edge_idx_map.emplace(edge.get_key(), (uint32_t)fg->edges.size());

	if (edge.src_node != PASS_NODE_INDEX_OUT_OF_FRAME) {
		fg->nodes[edge.src_node].has_outgoing_edge = true;
	}

	if (inserted) {
		fg->edges.push_back(edge);
	}

	return &fg->edges.back();
}

/// @brief Adds an edge to the frame graph if the use constitues a dependency between passes,
/// and insert the relevant barriers.
static void use_resource_internal(
	FrameGraph &fg,
	uint32_t src_node_idx, 
	uint32_t dst_node_idx,
	ResourceState *state, 
	TaggedResource resource, 
	Usage usage
)
{
	state->last_used_by_frame = fg.ctx->frame_counter;

	PassNode &dst_node = fg.nodes[dst_node_idx];

	ResourceStateFlags src_flags = update_resource_state(state, usage, dst_node.queue_family_index);
	ResourceStateFlags dst_flags = state->get_current();

	const bool is_dst_write = (bool)(usage_to_rw_flags(usage) & PASS_WRITE);

	auto [it, inserted] = fg.last_written_by_node.emplace(
		resource, PASS_NODE_INDEX_OUT_OF_FRAME
	);

	src_node_idx = it->second;

	if (is_dst_write) {
		it->second = dst_node_idx;
	}

	if (!state->written && !is_dst_write) {
		//log_warn("Pass %s reads from %s %d with no prior write; likely needs intialization!", 
		//   dst_node.name.c_str(), resource.type_str(), resource.id());
	}

	PassBarrier barrier = {
		.src_state = src_flags,
		.dst_state = dst_flags,
		.resource = resource,
		.is_write = is_dst_write 
	};

	bool needs_queue_transfer = 
		barrier.dst_state.queue_family_index != barrier.src_state.queue_family_index; 

	// TODO: Handle situation where resource had been used by another queue family 
	// not in this frame.

	if (needs_queue_transfer) {
		if (src_node_idx != PASS_NODE_INDEX_OUT_OF_FRAME) {
			fg.nodes[src_node_idx].barriers.push_back(barrier);
		} else {
			log_warn(
				"%s %d acquired on queue family %d without release on queue family %d",
				resource.type_str(), resource.id(), 
				barrier.dst_state.queue_family_index, barrier.src_state.queue_family_index
			); 
		}
	}

	PassEdge *edge = src_node_idx == dst_node_idx ?
		nullptr :
		get_or_insert_edge(&fg, PassEdge{
			.src_node = src_node_idx,
			.dst_node = dst_node_idx,
			.src_state = src_flags,
			.dst_state = dst_flags,
			.resource = resource,
			.src_write = access_contains_write(src_flags.access),
		});

	// When there was previously a read barrier on the resource, and we're
	// doing another read, we will union the destination flags of the existing
	// barrier with the new destination flags instead of adding a redundant
	// barrier.

	PassBarrier *final_barrier;
	if (
		final_barrier = dst_node.barriers.empty() ? nullptr : &dst_node.barriers.back();

		!is_dst_write && final_barrier && 
		!final_barrier->is_write && final_barrier->resource == resource
	) {
		final_barrier->dst_state.access |= barrier.dst_state.access;
		final_barrier->dst_state.stage |= barrier.dst_state.stage;

		// update the barrier for the edge. Note that this is only for subsequent
		// reads at the beginning.
		if (edge) {
			edge->dst_state = final_barrier->dst_state;
			edge->src_state = final_barrier->src_state;
		}
	} else {
		dst_node.barriers.push_back(barrier);
		final_barrier = &dst_node.barriers.back();
	}

	if (edge) {
		edge->dst_write = is_dst_write;
	}
	dst_node.final_states[resource] = final_barrier->dst_state;
}

/// @brief inserts a new command in the pass and accumulates all preceeding barriers.
static PassCommand &fg_new_pass_command(PassNode &node, const Command cmd)
{
	uint32_t barrier_count = (uint32_t)node.barriers.size();
	uint32_t barrier_offset = node.barrier_offset;

	uint32_t cmd_barrier_count = barrier_count > barrier_offset ? 
		barrier_count - barrier_offset : 0;

	node.barrier_offset = barrier_count;

	return node.commands.emplace_back(PassCommand{
		.base = cmd,
		.barrier_count = cmd_barrier_count
	});
}

void fg_use_buffer(FrameGraph &fg, GfxContext *ctx, uint32_t dst_node_idx, const CmdUseBuffer& cmd)
{
	auto [it, inserted] = fg.buffer_last_used_node.emplace(cmd.buffer.id, dst_node_idx);

	Buffer *buf = ctx->get_buffer(cmd.buffer);
	uint32_t src_node_idx = inserted ? PASS_NODE_INDEX_OUT_OF_FRAME : it->second;
	if (!inserted)
		it->second = dst_node_idx;

	use_resource_internal(fg, src_node_idx, dst_node_idx, &buf->state, cmd.buffer, cmd.usage);
}

void fg_use_image(FrameGraph &fg, GfxContext *ctx, uint32_t dst_node_idx, const CmdUseImage& cmd)
{
	auto [it, inserted] = fg.image_last_used_node.emplace(cmd.image.id, dst_node_idx);

	Image *img = ctx->get_image(cmd.image);
	uint32_t src_node_idx = inserted ? PASS_NODE_INDEX_OUT_OF_FRAME : it->second;
	if (!inserted)
		it->second = dst_node_idx;

	ResourceState *state = &img->state;

	use_resource_internal(fg, src_node_idx, dst_node_idx, state, cmd.image, cmd.usage);

	assert(state->get_current().layout != VK_IMAGE_LAYOUT_UNDEFINED);
}

ev2::Result fg_compile(FrameGraph *fg)
{
	GfxContext *ctx = fg->ctx; 
	FrameContext *frame = ctx->get_current_frame();

	uint32_t node_count = (uint32_t)fg->nodes.size();

	for (uint32_t node_idx = 0; node_idx < node_count; ++node_idx) {
		PassNode &node = fg->nodes[node_idx];

		if (node.gfx) {
			if (ctx->mesh_info.buffer.is_valid()) {
				fg_use_buffer(*fg, ctx, node_idx, CmdUseBuffer{
					.buffer = ctx->mesh_info.buffer,
					.usage = USAGE_STORAGE_READ_GRAPHICS
				});
			}
			if (ctx->transforms_gpu.buffer.is_valid()) {
				fg_use_buffer(*fg, ctx, node_idx, CmdUseBuffer{
					.buffer = ctx->transforms_gpu.buffer,
					.usage = USAGE_STORAGE_READ_GRAPHICS
				});
			}
			if (ctx->material_info.buffer.is_valid()) {
				fg_use_buffer(*fg, ctx, node_idx, CmdUseBuffer{
					.buffer = ctx->material_info.buffer,
					.usage = USAGE_STORAGE_READ_GRAPHICS
				});
			}
		}

		uint32_t cmd_count = (uint32_t)node.usr_commands.size();

		for (uint32_t i = 0; i < cmd_count; ++i) {
			const Command &cmd = node.usr_commands[i];

			switch(cmd.type) {
				case BindComputePipeline:
				case BindGfxPipeline:
				case BindResources:
				case BindVertexBuffer:
				case BindIndexBuffer:
				case DrawIndirect:
				case PushConstant:
				case Custom:
				case Clear:
				case SetView:
				case Dispatch: {
					fg_new_pass_command(node, cmd);
					break;
				}
				case DrawMesh: {
					const Mesh * mesh = get_mesh_or_default(ctx, cmd.draw_mesh.mesh);
					CmdUseBuffer use_cmd = {
						.buffer = mesh->buffer,
						.usage = USAGE_STORAGE_READ_GRAPHICS
					};
					fg_use_buffer(*fg, ctx, node_idx, use_cmd);
					fg_new_pass_command(node, cmd);
					break;
				}
				case UseBuffer: {
					fg_use_buffer(*fg, ctx, node_idx, cmd.use_buffer);
					break;
				} 
				case UseImage: {
					fg_use_image(*fg, ctx, node_idx, cmd.use_image);
					break;
				}
			}
		}
	}

	//------------------------------------------------------------------------------
	// Assign submission groups
	//
	// Naive approach: For starters, just assign every node it's own submission group;
	// TODO: Mefge sequential node dependencies into a single command buffer
	
	uint32_t last_screen_submission_index = INDEX_NONE;
	PassNode *last_screen_node = nullptr;

	for (PassNode &node : fg->nodes) {
		uint32_t queue_family_index = node.queue_family_index;

		FrameGraphSubmission &submission = fg->submissions.emplace_back(
			FrameGraphSubmission{
				.nodes = {&node},
				.queue_index = queue_family_index
			});

		if (!fg->queues[submission.queue_index]) {
			return set_error(ev2::EFRAME_GRAPH, "Frame graph queue index %d is invalid");
		}

		uint32_t submission_index = (uint32_t)fg->submissions.size() - 1;

		// Add image layout transition barrier for swapchain image, and
		// wait on image available semaphore 
		if (node.gfx && node.gfx->render_to_swapchain()) {
			if (!frame->image_use_count++) {
				ImageID swap_img_id = 
					ctx->swap_chain.image_ids[frame->image_index]; 

				node.pre_barriers.push_back(PassBarrier{
					.src_state = ResourceStateFlags{
						.access = VK_ACCESS_2_NONE,
						.stage = VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT,
						.queue_family_index = VK_QUEUE_FAMILY_IGNORED,
						.layout = VK_IMAGE_LAYOUT_UNDEFINED,
					},
					.dst_state = ResourceStateFlags{
						.access = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
						.stage = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
						.queue_family_index = VK_QUEUE_FAMILY_IGNORED,
						.layout = VK_IMAGE_LAYOUT_GENERAL,
					},
					.resource = swap_img_id,
					.is_write = true,
				});

				submission.wait.push_back(VkSemaphoreSubmitInfo{
					.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
					.semaphore = frame->image_available_sempahore,
					.stageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
					.deviceIndex = DEFAULT_DEVICE_INDEX,
				});
			}
			last_screen_submission_index = submission_index;
			last_screen_node = &node;
		}
	}

	// TODO: This will work for now, but if nodes are to be merged then 
	// there will need to be a way to specify when the ones with custom
	// semaphore signals must be put into their own submission
	for (const FrameGraph::CustomSignal &signal : fg->custom_signals) {
		uint32_t idx = signal.node->submission_idx;
		fg->submissions[idx].signal.push_back(signal.info);
	}

	//-----------------------------------------------------------------------------
	// Necessary synchronization for swapchain

	if (last_screen_node) {
		ImageID swap_img_id = 
			ctx->swap_chain.image_ids[frame->image_index]; 
		last_screen_node->post_barriers.push_back(PassBarrier{
			.src_state = ResourceStateFlags{
				.access = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
				.stage = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
				.queue_family_index = VK_QUEUE_FAMILY_IGNORED,
				.layout = VK_IMAGE_LAYOUT_GENERAL,
			},
			.dst_state = ResourceStateFlags{
				.access = VK_ACCESS_2_NONE,
				.stage = VK_PIPELINE_STAGE_2_NONE,
				.queue_family_index = VK_QUEUE_FAMILY_IGNORED,
				.layout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
			},
			.resource = swap_img_id,
			.is_write = true,
		});
	}

	if (last_screen_submission_index != INDEX_NONE) {
		fg->submissions[last_screen_submission_index].signal.push_back(VkSemaphoreSubmitInfo{
			.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
			.semaphore = frame->render_finished_semaphore,
			.stageMask = VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
			.deviceIndex = DEFAULT_DEVICE_INDEX,
		});
		fg->submissions[last_screen_submission_index].signal.push_back(VkSemaphoreSubmitInfo{
			.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
			.semaphore = ctx->frame_semaphore,
			.value = 1 + frame->index,
			.stageMask = VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
			.deviceIndex = DEFAULT_DEVICE_INDEX,
		});
	} else {
		return set_error(ev2::EFRAME_GRAPH, "Incomplete frame graph: does not render to display");
	}

	// Node with no outgoing edges get an edge going to 'OUT_OF_FRAME'
	// so the appropriate semaphore can be signaled.
	for (uint32_t node_idx = 0; node_idx < fg->nodes.size(); ++node_idx) {
		const PassNode &node = fg->nodes[node_idx];

		if (!node.has_outgoing_edge) {
			for (auto [resource_id, src_flags] : node.final_states) {
				get_or_insert_edge(fg, PassEdge{
					.src_node = node_idx,
					.dst_node = PASS_NODE_INDEX_OUT_OF_FRAME,

					.src_state = src_flags,

					.resource = resource_id,

					.src_write = access_contains_write(src_flags.access),
				});
			}
		}
	}

	//------------------------------------------------------------------------------
	// Populate semaphores

	for (const PassEdge &edge : fg->edges) {
		const bool is_cross_queue_edge = edge.is_cross_queue(); 

		ResourceState *state = nullptr;
		switch (edge.resource.type) {
			case RESOURCE_TYPE_BUFFER: {
				Buffer *buffer = ctx->get_buffer(edge.resource.to_buffer());
				state = &buffer->state;
				break;
			}
			case RESOURCE_TYPE_IMAGE: {
				Image *image = ctx->get_image(edge.resource.to_image());
				state = &image->state;
				break;
			}
		}
		assert(state);

		// Assigns semaphore waits to the destination submission of the edge,
		// and signals to the source submission.  The synchronization state
		// of the resource is updated to the state at the end of the src
		// submission.
		//
		// If the src node is outside of the frame, the dst node waits on the
		// semaphores held by the resource at the beginning of the frame,
		// otherwise, we only add the SINGLE semaphore signaled by the src
		// submission for this edge.
		//
		// i.e., if we two edges requiring a semaphore: 
		//
		// 	(read A on pass 0, write A on pass 2), 
		// 	(read A on pass 1, write A on pass 2),
		//
		// this would signal two different semaphores at the end of pass 0 and 1,
		// and both of these would be waited on by pass 2. Assuming pass 2 is the
		// last one in the frame, there would be an edge:
		//
		// 	(write A on pass 2, OUT_OF_FRAME),
		//
		// and this would signal another semaphore a the end of pass 2 and add
		// it to A's state tracking, which would then be picked up at the 
		// beginning of the next frame.
		//
		// If the resource stays on the same queue, the destination does not 
		// need to wait on anything because the appropriate barriers will have 
		// been inserted.

		PassNode *src_node = edge.src_node == PASS_NODE_INDEX_OUT_OF_FRAME ? 
			nullptr : &fg->nodes[edge.src_node];
		PassNode *dst_node = edge.dst_node == PASS_NODE_INDEX_OUT_OF_FRAME ? 
			nullptr : &fg->nodes[edge.dst_node];

		FrameGraphSubmission *dst_submission = dst_node ? 
			&fg->submissions[dst_node->submission_idx] : nullptr;
		FrameGraphSubmission *src_submission = src_node ? 
			&fg->submissions[src_node->submission_idx] : nullptr;

		if (!(src_node || dst_node)) {
			return set_error(EFRAME_GRAPH, "Frame graph edge does not have a src or dst node!");	
		}

		std::vector<ResourceSync> wait_buf;

		uint32_t dst_wait_count = 0;
		const ResourceSync *dst_waits = nullptr;

		if (!src_node) {
			if (edge.src_write) {
				state->get_wait_syncs_for_write(wait_buf);
				dst_wait_count = (uint32_t)wait_buf.size();
				dst_waits = wait_buf.data();
			} else {
				state->get_wait_syncs_for_read(&dst_wait_count, &dst_waits);
			}
		} else if (!dst_node || is_cross_queue_edge) {
			assert(src_submission != dst_submission);

			ResourceSync *sync = frame->get_resource_sync(
				edge.resource, 
				fg->queues[src_submission->queue_index]->queue
			);

			++sync->wait_value;

			src_submission->signal.push_back(VkSemaphoreSubmitInfo{
				.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
				.semaphore = sync->semaphore,
				.value = sync->wait_value,
				.stageMask = edge.src_state.stage,
				.deviceIndex = DEFAULT_DEVICE_INDEX,
			});

			if (edge.src_write) {
				state->sync_write(sync->semaphore, sync->wait_value);
			} else {
				state->sync_read(sync->semaphore, sync->wait_value);
			}

			if (dst_node && is_cross_queue_edge) {
				dst_wait_count = 1;
				dst_waits = sync;
			}
		}

		assert(!dst_wait_count || dst_node);

		//if (dst_wait_count)
		//	log_info("%s %d: %d waits", 
		//   		edge.resource.type_str(), edge.resource.id(), dst_wait_count);

		for (uint32_t i = 0; i < dst_wait_count; ++i) {
			assert(!src_node || is_cross_queue_edge);

			dst_submission->wait.push_back(VkSemaphoreSubmitInfo{
				.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
				.semaphore = dst_waits[i].semaphore,
				.value = dst_waits[i].wait_value,
				.stageMask = edge.dst_state.stage,
				.deviceIndex = DEFAULT_DEVICE_INDEX,
		  });
		}
	}

	return ev2::SUCCESS;
}

static VkImageMemoryBarrier2 pass_barrier_to_vk_image(GfxContext *ctx, const PassBarrier &barrier)
{
	const Image *image = ctx->get_image(barrier.resource.to_image());
	assert(barrier.resource.type == RESOURCE_TYPE_IMAGE);

	return VkImageMemoryBarrier2{
		.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,

		.srcStageMask = barrier.src_state.stage,
		.srcAccessMask = barrier.src_state.access,

		.dstStageMask = barrier.dst_state.stage,
		.dstAccessMask = barrier.dst_state.access,

		.oldLayout = barrier.src_state.layout,
		.newLayout = barrier.dst_state.layout,

		.srcQueueFamilyIndex = barrier.is_queue_transfer() ?
			barrier.src_state.queue_family_index : VK_QUEUE_FAMILY_IGNORED,
		.dstQueueFamilyIndex = barrier.is_queue_transfer() ?
			barrier.dst_state.queue_family_index : VK_QUEUE_FAMILY_IGNORED,

		.image = image->image,
		.subresourceRange = VkImageSubresourceRange{
			.aspectMask = image->aspect_mask,
			.baseMipLevel = 0,
			.levelCount = image->levels,
			.baseArrayLayer = 0,
			.layerCount = image->d,
		}
	};
}

static VkBufferMemoryBarrier2 pass_barrier_to_vk_buffer(GfxContext *ctx, const PassBarrier &barrier)
{
	const Buffer *buffer = ctx->get_buffer(barrier.resource.to_buffer());
	assert(barrier.resource.type == RESOURCE_TYPE_BUFFER);

	return VkBufferMemoryBarrier2{
		.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2,

		.srcStageMask = barrier.src_state.stage,
		.srcAccessMask = barrier.src_state.access,

		.dstStageMask = barrier.dst_state.stage,
		.dstAccessMask = barrier.dst_state.access,

		.srcQueueFamilyIndex = barrier.is_queue_transfer() ?
			barrier.src_state.queue_family_index : VK_QUEUE_FAMILY_IGNORED,
		.dstQueueFamilyIndex = barrier.is_queue_transfer() ?
			barrier.dst_state.queue_family_index : VK_QUEUE_FAMILY_IGNORED,

		.buffer = buffer->buffer,
		.offset = 0,
		.size = buffer->size
	};
}

static void translate_barriers(
	GfxContext *ctx,
	const PassBarrier *barriers,
	uint32_t count,
	std::vector<VkBufferMemoryBarrier2>& buffer_barriers,
	std::vector<VkImageMemoryBarrier2>& image_barriers
)
{
	for (const PassBarrier *p_barrier = barriers; p_barrier < barriers + count; ++p_barrier) {
		const PassBarrier &barrier = *p_barrier;

		switch (barrier.resource.type) {
			case RESOURCE_TYPE_BUFFER: {
				buffer_barriers.push_back(pass_barrier_to_vk_buffer(ctx, barrier));
				break; 
			}
			case RESOURCE_TYPE_IMAGE: {
				image_barriers.push_back(pass_barrier_to_vk_image(ctx, barrier));
				break;
			}
		}
	}
}

static VkDependencyInfo generate_dependency_info(
	GfxContext *ctx,
	std::vector<VkBufferMemoryBarrier2>& buffer_barriers,
	std::vector<VkImageMemoryBarrier2>& image_barriers
)
{
	return VkDependencyInfo{
		.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
		.dependencyFlags = 0,
		.bufferMemoryBarrierCount = (uint32_t)buffer_barriers.size(),
		.pBufferMemoryBarriers = buffer_barriers.data(),
		.imageMemoryBarrierCount = (uint32_t)image_barriers.size(),
		.pImageMemoryBarriers = image_barriers.data(),

	};
}

static void fg_record_gfx_pass_begin(FrameGraph*fg, const PassNode &node, VkCommandBuffer cmds)
{
	GfxContext *ctx = fg->ctx;

	const FrameContext *frame = ctx->get_current_frame(); 
	const RenderPass *render_pass = node.gfx.get();

	assert(render_pass);
	assert(cmds);

	//------------------------------------------------------------------------------
	// Can record commands now

	VkPipelineLayout base_layout = ctx->get_base_pipeline_layout(EV2_BASE_SET_PER_PASS);
	std::array<VkDescriptorSet,3> base_sets = {
		ctx->bindless_set,
		frame->frame_set,
		frame->pass_set,
	};

	uint32_t pass_data_offset = node.gfx->pass_info_idx * sizeof(PassInfoGPU);

	VkBindDescriptorSetsInfo info = {
		.sType = VK_STRUCTURE_TYPE_BIND_DESCRIPTOR_SETS_INFO,
		.layout = base_layout,
		.firstSet = EV2_BASE_SET_BINDLESS,
		.descriptorSetCount = (uint32_t)base_sets.size(),
		.pDescriptorSets = base_sets.data(),
		.dynamicOffsetCount = 1,
		.pDynamicOffsets = &pass_data_offset,
	};

	vkCmdBindDescriptorSets(
		cmds, 
		VK_PIPELINE_BIND_POINT_GRAPHICS,
		info.layout, info.firstSet, 
		info.descriptorSetCount, info.pDescriptorSets, 
		info.dynamicOffsetCount, info.pDynamicOffsets
	);

	// if the handle passed is null, use the target for the current swapchain image
	const RenderTarget *target = render_pass->target.is_valid() ? 
		EV2_TYPE_PTR_CAST(RenderTarget, render_pass->target) : 
		frame->screen_target; 

	assert(target);

	VkRenderingAttachmentInfo color_info, depth_info, stencil_info;
	VkRenderingInfo rendering_info;

	populate_rendering_info(target, render_pass,
		&rendering_info, &color_info, &depth_info, &stencil_info);

	vkCmdBeginRendering(cmds, &rendering_info);

	// negative viewport height so +y is up in clip space 
	const float viewport_h = (float)std::min(render_pass->viewport.h, target->h);

	VkViewport viewport{};
    viewport.x = 0.0f;
    viewport.y = viewport_h;
    viewport.width = (float)std::min(render_pass->viewport.w, target->w);
    viewport.height = -viewport_h;
    viewport.minDepth = 0.0f;
    viewport.maxDepth = 1.0f;
    vkCmdSetViewport(cmds, 0, 1, &viewport);

    VkRect2D scissor{};
    scissor.offset = {0, 0};
    scissor.extent = VkExtent2D{
		.width = std::min(render_pass->scissor.w, target->w),
		.height = std::min(render_pass->scissor.h, target->h)
	};
    vkCmdSetScissor(cmds, 0, 1, &scissor);
}

static void fg_record_gfx_pass_end(FrameGraph*fg, const PassNode &node, VkCommandBuffer cmds)
{
	vkCmdEndRendering(cmds);
}

static VkResult fg_record_node(FrameGraph*fg, const PassNode &node, VkCommandBuffer cmds)
{
	if (node.commands.empty())
		return VK_SUCCESS;

	GfxContext *ctx = fg->ctx;

	uint32_t barrier_offset = 0;

	std::vector<VkImageMemoryBarrier2> image_barriers;
	std::vector<VkBufferMemoryBarrier2> buffer_barriers;

	const RenderPass *render_pass = node.gfx.get();

	if (!node.pre_barriers.empty()) {
		translate_barriers(
			ctx, 
			node.pre_barriers.data(),
			(uint32_t)node.pre_barriers.size(),
			buffer_barriers,
			image_barriers
		);
	}

	// TODO: This is fairly hacky.  Could move barriers into 'pre_barriers' instead.
	if (render_pass && !node.barriers.empty()) {
		const PassCommand &first_cmd = node.commands[0];
		translate_barriers(
			ctx, 
			&node.barriers[barrier_offset],
			first_cmd.barrier_count,
			buffer_barriers,
			image_barriers
		);
		barrier_offset += first_cmd.barrier_count;
	}

	if (!buffer_barriers.empty() || !image_barriers.empty()) {
		VkDependencyInfo dependency_info = 
			generate_dependency_info(ctx, buffer_barriers, image_barriers);

		vkCmdPipelineBarrier2(cmds, &dependency_info);
	}
	
	if (render_pass) {
		fg_record_gfx_pass_begin(fg, node, cmds);
	}

	for (size_t cmd_idx = 0; cmd_idx < node.commands.size(); ++cmd_idx) {
		const ev2::Command &base_cmd = node.commands[cmd_idx].base;
		uint32_t barrier_count = node.commands[cmd_idx].barrier_count;

		// Without certain device features, barriers may not be recorded inside of
		// a render pass.
		if (!render_pass && barrier_count) {
			image_barriers.clear();
			buffer_barriers.clear();

			translate_barriers(
				ctx, 
				&node.barriers[barrier_offset],
				barrier_count,
				buffer_barriers,
				image_barriers
			);

			VkDependencyInfo dependency_info = 
				generate_dependency_info(ctx, buffer_barriers, image_barriers);

			vkCmdPipelineBarrier2(cmds, &dependency_info);

			barrier_offset += barrier_count;
		}

		switch(base_cmd.type) {
			case BindComputePipeline: {
				CmdBindComputePipeline cmd = base_cmd.bind_compute_pipeline;
				ComputePipeline *pipeline = ctx->get_compute_pipeline(cmd.pipeline);

				vkCmdBindPipeline(cmds, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline->pipeline);
				break;
			}
			case BindGfxPipeline: {
				CmdBindGfxPipeline cmd = base_cmd.bind_gfx_pipeline;
				GfxPipeline *pipeline = ctx->get_gfx_pipeline(cmd.pipeline);

				vkCmdBindPipeline(cmds, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline->pipeline);
				break;
			}
			case BindResources: {
				CmdBindResources cmd = base_cmd.bind_resources;
				const Bindings *bindings = ctx->get_bindings(cmd.bindings);

				if (!bindings->descriptor_set) {
					log_error("%s, CmdBindResources: VkDescriptorSet = 0x0", node.name.c_str());
				}

				vkCmdBindDescriptorSets(
					cmds, 
					bindings->bind_point, 
					bindings->pipeline_layout,
					bindings->index, 
					1, &bindings->descriptor_set, 
					0, nullptr
				); 
				break;
			}
			case BindIndexBuffer: {
				CmdBindIndexBuffer cmd = base_cmd.bind_index_buffer;
				Buffer *buffer = ctx->get_buffer(cmd.buffer);
				vkCmdBindIndexBuffer(cmds, buffer->buffer, cmd.offset, VK_INDEX_TYPE_UINT32);
				break;
			}
			case BindVertexBuffer: {
				CmdBindVertexBuffer cmd = base_cmd.bind_vertex_buffer;
				Buffer *buffer = ctx->get_buffer(cmd.buffer);
				vkCmdBindVertexBuffers(cmds, 0, 1, &buffer->buffer, &cmd.offset);
				break;
			}
			case DrawIndirect: {
				break;
			}
			case PushConstant: {
				CmdPushConstant cmd = base_cmd.push_constant;
				const char *bytes = &node.push_constant_data[cmd.src_offset];

				const BasePipeline *pipeline = cmd.pipeline;

				VkPipelineStageFlags stage_mask = pipeline->stage_mask;
		
				vkCmdPushConstants(
					cmds, pipeline->layout, stage_mask, cmd.offset, cmd.size, (const void*)bytes);
				break;
			}
			case Clear: {
				CmdClear cmd = base_cmd.clear;
				Image *image = ctx->get_image(cmd.image);

				VkClearColorValue value{
					.float32 = {0.f, 0.f, 0.f, 0.f}
				};

				VkImageSubresourceRange range = image->whole_image_range();

				vkCmdClearColorImage(cmds, image->image, VK_IMAGE_LAYOUT_GENERAL, &value, 1, &range);
				break;
			}
			case Dispatch: {
				CmdDispatch cmd = base_cmd.dispatch;
				vkCmdDispatch(cmds, cmd.counts[0], cmd.counts[1], cmd.counts[2]);
				break;
			}
			case DrawMesh: {
				CmdDrawMesh cmd = base_cmd.draw_mesh;
				Mesh *mesh = get_mesh_or_default(ctx, cmd.mesh);
				Buffer *buffer = ctx->get_buffer(mesh->buffer);

				size_t ibo_start;
				mesh->prepare_offsets(0, nullptr, &ibo_start);

				// TODO: Would there every be a good reason to avoid re-binding every time?
				vkCmdBindIndexBuffer(cmds, buffer->buffer, ibo_start, idx_type_to_vk(mesh->geom.idx_type));
				vkCmdDrawIndexed(cmds, mesh->geom.idx_count, cmd.instance_count, 0, 0, cmd.first_instance);
				break;
			}
			case SetView: {
				log_fatal("Unimplemented");
				break;
			}
			case Custom: {
				CmdCustom cmd = base_cmd.custom;
				node.custom_callbacks[cmd.callback_id](cmds);

				break;
			}
			case UseBuffer:
			case UseImage:
			default:
				break;
		}
	}

	if (render_pass) {
		fg_record_gfx_pass_end(fg, node, cmds);
	}

	buffer_barriers.clear();
	image_barriers.clear();

	// TODO: This is fairly hacky.  Could move barriers into 'post_barriers' instead.
	if (render_pass && node.barriers.size() > barrier_offset) {

		uint32_t barrier_count = (uint32_t)node.barriers.size() - barrier_offset;
		translate_barriers(
			ctx, 
			&node.barriers[barrier_offset],
			barrier_count,
			buffer_barriers,
			image_barriers
		);
	}

	if (!node.post_barriers.empty()) {
		translate_barriers(
			ctx, 
			node.post_barriers.data(),
			(uint32_t)node.post_barriers.size(),
			buffer_barriers,
			image_barriers
		);
	}

	if (!buffer_barriers.empty() || !image_barriers.empty()) {
		VkDependencyInfo dependency_info = 
			generate_dependency_info(ctx, buffer_barriers,image_barriers);
		vkCmdPipelineBarrier2(cmds, &dependency_info);
	}

	return VK_SUCCESS;
}

PassNode *fg_place_node(FrameGraph *fg, PassNode &&node)
{
	return &fg->nodes.emplace_back(std::move(node));
}

void fg_add_signal(FrameGraph *fg, PassNode *node, const VkSemaphoreSubmitInfo &info)
{
	fg->custom_signals.push_back({
		node,
		info
	});
}

VkResult fg_record(FrameGraph *fg)
{
	GfxContext *ctx = fg->ctx;
	FrameContext *frame = ctx->get_current_frame();
	uint32_t submission_count = (uint32_t)fg->submissions.size();

	VkResult result = VK_SUCCESS;

	std::vector<VkCommandBuffer> cmds (submission_count);

	result = frame->commands[0].get_cmds(submission_count, cmds.data()); 

	if (result != VK_SUCCESS)
		return result;

	for (uint32_t i = 0; i < submission_count; ++i) {
		fg->submissions[i].cmds = cmds[i];
	}

	for (FrameGraphSubmission& submission : fg->submissions) {
		VkCommandBufferBeginInfo begin_info = {
			.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
			.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
			.pInheritanceInfo = nullptr,
		};

		result = vkBeginCommandBuffer(submission.cmds, &begin_info); 

		if (result != VK_SUCCESS)
			break;

		for (uint32_t i = 0; i < (uint32_t)submission.nodes.size(); ++i) {
			const PassNode *node = submission.nodes[i];
			result = fg_record_node(fg, *node, submission.cmds);
			if (result != VK_SUCCESS)
				break;
		}

		result = vkEndCommandBuffer(submission.cmds);

		if (result != VK_SUCCESS)
			break;

	}

	if (result != VK_SUCCESS) {
		log_error("Frame graph command recording failed");
	}
	return result;

}

VkResult fg_submit(const FrameGraph *fg)
{
	GfxContext *ctx = fg->ctx;

	std::vector<VkCommandBufferSubmitInfo> cmd_infos (fg->submissions.size());

	for (size_t i = 0; i < cmd_infos.size(); ++i) {
		cmd_infos[i] = VkCommandBufferSubmitInfo{
			.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO,
			.commandBuffer = fg->submissions[i].cmds,
			.deviceMask = 0,
		};
	}

	// queue_index -> submit infos
	std::unordered_map<uint32_t, std::vector<VkSubmitInfo2>> submission_map;

	for (size_t i = 0; i <  fg->submissions.size(); ++i) {
		const FrameGraphSubmission &submission = fg->submissions[i];

		auto [it, exists] = submission_map.emplace(
			submission.queue_index, std::vector<VkSubmitInfo2>());

		std::vector<VkSubmitInfo2>& submissions = it->second;

		uint32_t wait_count = (uint32_t)submission.wait.size();
		uint32_t signal_count =(uint32_t)submission.signal.size(); 

		submissions.emplace_back(VkSubmitInfo2{
			.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
			.flags = 0,

			.waitSemaphoreInfoCount = wait_count,
			.pWaitSemaphoreInfos = submission.wait.data(),

			.commandBufferInfoCount = 1,
			.pCommandBufferInfos = &cmd_infos[i],

			.signalSemaphoreInfoCount = signal_count,
			.pSignalSemaphoreInfos = submission.signal.data()
		});
	}

	VkResult result = VK_SUCCESS;

	for (const auto& [queue_index, submit_infos] : submission_map) {
		if (!fg->queues[queue_index]) {
			log_error("queue %d is not initialized!");
			abort();
		}
		
		result = fg->queues[queue_index]->submit(
			(uint32_t)submit_infos.size(), 
			submit_infos.data(), 
			VK_NULL_HANDLE
		);


		if (result != VK_SUCCESS) {
			break;
		}
	}

	if (result != VK_SUCCESS) {
		log_error("Frame graph submission failed");
	}

	FrameContext *frame = ctx->get_current_frame();

	VkResult present_result = VK_SUCCESS;

	VkPresentInfoKHR present_info = {
		.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
		.waitSemaphoreCount = 1,
		.pWaitSemaphores = &frame->render_finished_semaphore,
		.swapchainCount = 1,
		.pSwapchains = &ctx->swap_chain.swapchain,
		.pImageIndices = &frame->image_index,
		.pResults = &present_result,
	};

	result = vkQueuePresentKHR(ctx->present_queue, &present_info);
	for (VkResult status : {result, present_result}) {
		if (status == VK_ERROR_OUT_OF_DATE_KHR || status == VK_SUBOPTIMAL_KHR) {
			// Submission succeeded; finish this frame and rebuild before the next.
			ctx->is_swap_chain_valid = false;
		} else if (status != VK_SUCCESS) {
			log_error("Present submission failed");
			return status;
		}
	}
	return VK_SUCCESS;
}

FrameGraph *fg_create(GfxContext *ctx)
{
	FrameGraph *fg = new FrameGraph{};
	fg->ctx = ctx;

	uint32_t queue_family_count = (uint32_t)ctx->queue_families.size(); 

	fg->queues.resize(queue_family_count, nullptr);

	for (uint32_t i = 0; i < queue_family_count; ++i) {
		QueueFamily &queue_family = ctx->queue_families[i];

		if (!queue_family.queues)
			continue;

		fg->queues[queue_family.index] = queue_family.queues ? 
			&queue_family.queues[0] : nullptr;
	}

	return fg;
}
}
