#include "upload_pool2.h"
#include "frame_graph.h"

#include <format>

namespace ev2 {

UploadChunk *UploadPool2::create_chunk(size_t size)
{
	VkBuffer buffer;
	VmaAllocation allocation;

	VkBufferCreateInfo buf_ci = {
		.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
		.pNext = nullptr,
		.flags = 0,
		.size = (VkDeviceSize)size,
		.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
		.sharingMode = VK_SHARING_MODE_EXCLUSIVE,
	};

	VmaAllocationCreateInfo alloc_ci = {
		.flags = 
			VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | 
			VMA_ALLOCATION_CREATE_MAPPED_BIT,
		.usage = VMA_MEMORY_USAGE_AUTO,
		.requiredFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, 
		.preferredFlags = VK_MEMORY_PROPERTY_HOST_CACHED_BIT,
		.memoryTypeBits = UINT32_MAX,
		.pool = nullptr,
		.minAlignment = 0,
	};

	VmaAllocationInfo alloc_info;

	VkResult result = vmaCreateBuffer(ctx->allocator, 
								   &buf_ci, &alloc_ci, &buffer, 
								   &allocation, &alloc_info); 

	if (result != VK_SUCCESS) {
		log_error("Failed to create buffer for upload pool");
		return nullptr;
	}

	return new UploadChunk{
		.buffer = buffer,
		.allocation = allocation,
		.memory = alloc_info.deviceMemory,
		.memory_offset = alloc_info.offset,
		.size = size,
		.mapped_ptr = alloc_info.pMappedData,
		.top = 0,
		.done_value = 0
	};
}

void UploadPool2::destroy_chunk(UploadChunk *chunk)
{
	vkUnmapMemory(ctx->device,chunk->memory);
	vmaDestroyBuffer(ctx->allocator, chunk->buffer, chunk->allocation);
}

void UploadPool2::reset_chunk(UploadChunk *chunk)
{
	chunk->top = 0;
}

UploadChunk *UploadPool2::get_new_chunk()
{
	uint64_t value = 0;
	VkResult result = vkGetSemaphoreCounterValueKHR(ctx->device, semaphore, &value);

	if (result != VK_SUCCESS)
		return nullptr;

	if (retired_chunks.empty() || retired_chunks.front()->done_value < value) {
		return create_chunk(chunk_size);
	} else {
		UploadChunk *chunk = retired_chunks.front().release();
		reset_chunk(chunk);
		return chunk;
	}
}

UploadPool2 *UploadPool2::create(
	GfxContext *ctx, 
	QueueFamily *queue_family,
	size_t chunk_size
)
{
	static std::atomic_uint64_t id_ctr;
	return new UploadPool2{
		.name = std::format("pool{}", id_ctr++),
		.chunk_size = chunk_size,
		.queue_family = queue_family,
		.ctx = ctx,
	};
}

UploadRegion UploadPool2::alloc(size_t nbytes, size_t align)
{
	const bool has_pending = !pending_chunks.empty();
	uint64_t base = curr_flush_value;
	uint64_t offset = base % chunk_size;

	UploadChunk *chunk = nullptr;

	// Not enough space in current chunk
	if (nbytes > chunk_size) {
		log_error("Unimplemented");
		abort();
	}
	if (pending_chunks.empty()) {
		chunk = pending_chunks.emplace_back(get_new_chunk()).get();
		curr_flush_value = 0;
	}
	else if (offset + nbytes > chunk_size) {
		retired_chunks.push(std::move(pending_chunks.back()));
		pending_chunks.pop_back();
		chunk = pending_chunks.emplace_back(get_new_chunk()).get();
		curr_flush_value = align_up(curr_flush_value, chunk_size);
	} else {
		chunk = pending_chunks.back().get();
	}

	if (!chunk) {
		log_error("Failed to allocate new upload region");
	}

	uint64_t done_value = ++alloc_ctr;

	chunk->done_value = done_value;
	chunk->top += nbytes;
	curr_flush_value += nbytes;

	uint64_t index = entries.size();

	entries.push_back(UploadEntry{
		.base = base,
		.chunk = chunk,
		.done_value = done_value,
		.size = nbytes,
	});

	return UploadRegion{
		.ptr = nullptr,
		.size = nbytes,
		.index = index,
	};
}

void UploadPool2::post_commit_sync(UploadEntry &ent, ResourceState &state)
{
	size_t size = ent.size;
	VkPipelineStageFlags2 dst_stage = VK_PIPELINE_STAGE_2_COPY_BIT; 
	VkAccessFlags2 dst_access = VK_ACCESS_2_TRANSFER_WRITE_BIT; 

	ResourceStateFlags old_state = state.set_write(
		dst_access,
		dst_stage,
		queue_family->index
	);

	std::vector<ResourceSync> syncs;
	state.get_wait_syncs_for_write(syncs);

	uint32_t sync_count = (uint32_t)syncs.size();

	const bool has_semaphore = sync_count && old_state.queue_family_index == queue_family->index; 

	ent.prev_state = old_state;
	ent.has_semaphore = has_semaphore;

	if (has_semaphore) {
		for (uint32_t i = 0; i < sync_count; ++i) {
			if (syncs[i].semaphore != semaphore) {
				assert(syncs[i].semaphore);
				queues[0].waits.push_back(VkSemaphoreSubmitInfo{
					.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
					.semaphore = syncs[i].semaphore,
					.value = syncs[i].wait_value,
					.stageMask = dst_stage,
					.deviceIndex = 0, 
				});
			}
		}
	}
	state.sync_write(semaphore, ent.done_value);
	state.last_used_by_frame = ctx->frame_counter;

}

void UploadPool2::commit(uint64_t idx, BufferID buf, const BufferUpload *regions, uint32_t count)
{
	UploadEntry &ent = entries[idx];

	if (ent.resource) {
		log_error("An upload may only be committed once");
		return;
	}

	ent.resource = buf;
	ent.count = count;
	ent.type = UPLOAD_TYPE_2_BUFFER;

	uint64_t chunk_offset = ent.base % chunk_size;

	std::unique_lock<std::mutex> lock(sync);
	for (size_t i = 0; i < count; ++i) {
		VkBufferCopy2 copy = {
			.sType = VK_STRUCTURE_TYPE_BUFFER_COPY_2,
			.pNext = nullptr,
			.srcOffset = chunk_offset + regions[i].src_offset,
			.dstOffset = regions[i].dst_offset,
			.size = regions[i].size,
		};
		queues[0].buffers.push_back(copy);
	}

	Buffer *buffer = ctx->get_buffer(buf);

	//post_commit_sync(ent, buffer->state);
}

void UploadPool2::commit(uint64_t idx, ImageID img, const ImageUpload *regions, uint32_t count)
{
	UploadEntry &ent = entries[idx];

	if (ent.resource) {
		log_error("An upload may only be committed once");
		return;
	}

	ent.resource = img;
	ent.count = count;
	ent.type = UPLOAD_TYPE_2_IMAGE;

	uint64_t chunk_offset = ent.base % chunk_size;

	std::unique_lock<std::mutex> lock(sync);
	for (size_t i = 0; i < count; ++i) {
		const Image * image = ctx->get_image(img);

		assert(image->aspect_mask);

		VkBufferImageCopy2 copy = {
			.sType = VK_STRUCTURE_TYPE_BUFFER_IMAGE_COPY_2,
			.pNext = nullptr,
			.bufferOffset = regions[i].src_offset + chunk_offset,
			.bufferRowLength= 0,
			.bufferImageHeight = 0,
			.imageSubresource = VkImageSubresourceLayers{
				.aspectMask = image->aspect_mask,
				.mipLevel = regions[i].level,
				.baseArrayLayer = regions[i].z,
				.layerCount = regions[i].d,
			},
			.imageOffset = VkOffset3D{
				.x = (int32_t)regions[i].x,
				.y = (int32_t)regions[i].y,
				.z = 0,
			},
			.imageExtent = VkExtent3D{
				.width = regions[i].w,
				.height = regions[i].h,
				.depth = 1,
			},
		};
		queues[0].images.push_back(copy);
	}

	Image *image = ctx->get_image(img);

	//post_commit_sync(ent, image->state);
}

Result UploadPool2::prepare(FrameGraph *fg)
{
	fg_node = fg_place_node(fg, PassNode{
		.name = std::format("{}_upload", name),
		.queue_family_index = queue_family->index,
	});

	return SUCCESS;
}

Result UploadPool2::flush(FrameGraph *rg)
{
	if (pending_chunks.empty()) {
		return SUCCESS;
	}

	uint64_t flush_start = last_flush_value % chunk_size;
	uint64_t flush_end = curr_flush_value % chunk_size;

	std::vector<VkMappedMemoryRange> ranges (pending_chunks.size());

	if (pending_chunks.size() == 1) {
		ranges[0] = VkMappedMemoryRange{
			.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE,
			.memory = pending_chunks[0]->memory,
			.offset = pending_chunks[0]->memory_offset,
			.size = flush_end - flush_start,
		};
	} else {
		ranges[0] = VkMappedMemoryRange{
			.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE,
			.memory = pending_chunks[0]->memory,
			.offset = pending_chunks[0]->memory_offset,
			.size = pending_chunks[0]->size - flush_start,
		};
		for (size_t i = 1; i < pending_chunks.size() - 1; ++i) {
			ranges[i] = VkMappedMemoryRange{
				.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE,
				.memory = pending_chunks[i]->memory,
				.offset = pending_chunks[i]->memory_offset,
				.size = pending_chunks[i]->size,
			};
		}
		ranges.back() = VkMappedMemoryRange{
			.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE,
			.memory = pending_chunks.back()->memory,
			.offset = pending_chunks.back()->memory_offset,
			.size = flush_end,
		};
	}
	VkResult vk_result = vkFlushMappedMemoryRanges(ctx->device, (uint32_t)ranges.size(), ranges.data());
	Result result = check_vk_result(vk_result, "Failed to flush upload pool");
	if (result != ev2::SUCCESS) {
		return result;
	}

	if (!fg_node) {
		log_error("Upload pool %s has no active pass node");
		return ev2::EUNKNOWN;
	}

	for (size_t i = 0; i < entries.size(); ++i) {
		constexpr VkPipelineStageFlags2 dst_stage = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
		constexpr VkAccessFlags2 dst_access = VK_ACCESS_2_TRANSFER_WRITE_BIT;

		UploadEntry *ent = &entries[i];
		if (ent->has_semaphore)
			continue;

		switch (ent->type) {
			case UPLOAD_TYPE_2_BUFFER: {
				fg_node->usr_commands.push_back(CmdUseBuffer{
					.buffer = ent->resource.to_buffer(),
					.usage = USAGE_TRANSFER_DST
				});
				break;
			}
			case UPLOAD_TYPE_2_IMAGE: {
				fg_node->usr_commands.push_back(CmdUseImage{
					.image = ent->resource.to_image(),
					.usage = USAGE_TRANSFER_DST
				});
				break;
			}
		}
	}

	fg_node->usr_commands.push_back(CmdCustom{
		.callback_id = (uint32_t)fg_node->custom_callbacks.size(),
	});

	fg_node->custom_callbacks.push_back([this](VkCommandBuffer cmds){
		record_commands(cmds);
	});

	//vk_result = record_commands(VK_NULL_HANDLE);
	//result = check_vk_result(vk_result, "Failed to submit uploads");
	
	fg_node = nullptr;

	return result;
}

static inline void record_buffer_copy(VkCommandBuffer cmds,
	VkBuffer staging, Buffer *dst, uint32_t count, const VkBufferCopy2 *regions)
{
	VkCopyBufferInfo2 copy_info = {
		.sType = VK_STRUCTURE_TYPE_COPY_BUFFER_INFO_2,
		.pNext = nullptr,
		.srcBuffer = staging,
		.dstBuffer = dst->buffer,
		.regionCount = count,
		.pRegions = regions,
	};
	
	vkCmdCopyBuffer2(cmds, &copy_info);  
}

static inline void record_image_copy(VkCommandBuffer cmds,
	VkBuffer staging, Image *img, uint32_t count, const VkBufferImageCopy2 *regions)
{
	VkImageLayout layout = img->state.get_current().layout;
	assert(layout);

	VkCopyBufferToImageInfo2 copy_info = {
		.sType = VK_STRUCTURE_TYPE_COPY_BUFFER_TO_IMAGE_INFO_2,
		.pNext = nullptr,
		.srcBuffer = staging,
		.dstImage = img->image,
		.dstImageLayout = layout,
		.regionCount = count,
		.pRegions = regions,
	};
	
	vkCmdCopyBufferToImage2(cmds, &copy_info);  
}

VkResult UploadPool2::record_commands(VkCommandBuffer cmds)
{
	/*
	std::vector<VkImageMemoryBarrier2> image_barriers;
	std::vector<VkBufferMemoryBarrier2> buffer_barriers;

	for (size_t i = 0; i < entries.size(); ++i) {
		constexpr VkPipelineStageFlags2 dst_stage = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
		constexpr VkAccessFlags2 dst_access = VK_ACCESS_2_TRANSFER_WRITE_BIT;

		UploadEntry *ent = &entries[i];
		if (ent->has_semaphore)
			continue;

		switch (ent->type) {
			case UPLOAD_TYPE_2_BUFFER: {
				Buffer *dst_buf = ctx->get_buffer(ent->resource.to_buffer());
				buffer_barriers.push_back(VkBufferMemoryBarrier2{
					.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2,
					.srcStageMask = ent->prev_state.stage,
					.srcAccessMask = ent->prev_state.access,

					.dstStageMask = dst_stage,
					.dstAccessMask = dst_access,
					
					.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
					.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,

					.buffer = dst_buf->buffer,
					.offset = 0,
					.size = dst_buf->size,
				});
				break;
			} 
			case UPLOAD_TYPE_2_IMAGE: {
				Image *dst_img = ctx->get_image(ent->resource.to_image());
				image_barriers.push_back(VkImageMemoryBarrier2{
					.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
					.srcStageMask = ent->prev_state.stage,
					.srcAccessMask = ent->prev_state.access,

					.dstStageMask = dst_stage,
					.dstAccessMask = dst_access,

					.oldLayout = ent->prev_state.layout,
					.newLayout = VK_IMAGE_LAYOUT_GENERAL,

					.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
					.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,

					.image = dst_img->image,
					.subresourceRange = VkImageSubresourceRange{
						.aspectMask = dst_img->aspect_mask,
						.baseMipLevel = 0,
						.levelCount = dst_img->levels,
						.baseArrayLayer = 0,
						.layerCount = dst_img->d,
					}
				});
				break;
			}
		}
	}

	//-----------------------------------------------------------------------------
	// Record and submit the uploads
	
	VkDependencyInfo dependency_info = {
		.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
		.bufferMemoryBarrierCount = (uint32_t)buffer_barriers.size(),
		.pBufferMemoryBarriers = buffer_barriers.data(),
		.imageMemoryBarrierCount  = (uint32_t)image_barriers.size(),
		.pImageMemoryBarriers = image_barriers.data(),
	};

	vkCmdPipelineBarrier2(cmds, &dependency_info);

	*/

	size_t buf_idx = 0;
	size_t img_idx = 0;

	for (size_t i = 0; i < entries.size(); ++i) {
		UploadEntry *ent = &entries[i];
		uint32_t count = ent->count;


		switch (ent->type) {
			case UPLOAD_TYPE_2_BUFFER: {
				Buffer *dst_buf = ctx->get_buffer(ent->resource.to_buffer());
				const VkBufferCopy2 *regions = &queues[1].buffers[buf_idx]; 

				record_buffer_copy(cmds, ent->chunk->buffer, dst_buf, count, regions);

				buf_idx += count;
				break;
			} 
			case UPLOAD_TYPE_2_IMAGE: {
				Image *dst_img = ctx->get_image(ent->resource.to_image());
				const VkBufferImageCopy2 *regions = &queues[1].images[img_idx]; 

				record_image_copy(cmds, ent->chunk->buffer, dst_img, count, regions);

				img_idx += count;
				break;
			}
		}
	}

	queues[1].buffers.clear();
	queues[1].images.clear();
	entries.clear();

	//uint64_t done_value = alloc_ctr;

	//VkCommandBufferSubmitInfo cmd_info = {
	//	.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO,
	//	.commandBuffer = cmds
	//};

	//VkSemaphoreSubmitInfo signal_info = {
	//	.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
	//	.semaphore = semaphore,
	//	.value = done_value,
	//	.stageMask = VK_PIPELINE_STAGE_2_COPY_BIT,
	//	.deviceIndex = 0,
	//};

	//VkSubmitInfo2 submit_info = {
	//	.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,

	//	.flags = 0,

	//	.waitSemaphoreInfoCount = (uint32_t)queues[1].waits.size(),
	//	.pWaitSemaphoreInfos = queues[1].waits.data(),

	//	.commandBufferInfoCount = 1,
	//	.pCommandBufferInfos = &cmd_info,

	//	.signalSemaphoreInfoCount = 1,
	//	.pSignalSemaphoreInfos = &signal_info,
	//};

	//queues[1].waits.clear();

	return VK_SUCCESS;
}

}
