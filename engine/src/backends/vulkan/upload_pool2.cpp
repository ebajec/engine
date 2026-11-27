#include "upload_pool2.h"
namespace ev2 {

UploadChunk *UploadPool2::create_chunk()
{

}

void UploadPool2::destroy_chunk(UploadChunk *chunk)
{

}

void UploadPool2::reset_chunk(UploadChunk *chunk)
{

}

static UploadPool2 *create(
	GfxContext *ctx, 
	QueueFamily *queue_family,
	size_t chunk_size
)
{
	return new UploadPool2{
		.chunk_size = chunk_size,
		.queue_family = queue_family,
		.ctx = ctx,
	};
}

UploadRegion UploadPool2::alloc(size_t nbytes, size_t align)
{
	uint64_t base = curr_flush_value;
	uint64_t offset = base % chunk_size;

	UploadChunk *chunk = nullptr;

	// Not enough space in current chunk
	if (nbytes > chunk_size) {
	}
	else if (pending_chunks.empty()) {
		chunk = pending_chunks.emplace_back(create_chunk()).get();
	} 
	else if (offset + nbytes > chunk_size) {
		chunk = pending_chunks.emplace_back(get_new_chunk()).get();
		curr_flush_value = align_up(curr_flush_value, chunk_size);
	} else {
		chunk = pending_chunks.back().get();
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

	post_commit_sync(ent, buffer->state);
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

	post_commit_sync(ent, image->state);
}

Result UploadPool2::flush(RenderGraph *rg)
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

	vk_result = record_commands(VK_NULL_HANDLE);
	result = check_vk_result(vk_result, "Failed to submit uploads");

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

	uint64_t done_value = alloc_ctr;

	VkCommandBufferSubmitInfo cmd_info = {
		.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO,
		.commandBuffer = cmds
	};

	VkSemaphoreSubmitInfo signal_info = {
		.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
		.semaphore = semaphore,
		.value = done_value,
		.stageMask = VK_PIPELINE_STAGE_2_COPY_BIT,
		.deviceIndex = 0,
	};

	VkSubmitInfo2 submit_info = {
		.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,

		.flags = 0,

		.waitSemaphoreInfoCount = (uint32_t)queues[1].waits.size(),
		.pWaitSemaphoreInfos = queues[1].waits.data(),

		.commandBufferInfoCount = 1,
		.pCommandBufferInfos = &cmd_info,

		.signalSemaphoreInfoCount = 1,
		.pSignalSemaphoreInfos = &signal_info,
	};

	//log_info(
	//	"Flushed uploads:\n"
	//	"	epoch=%lld\n"
	//	"	size=%lld\n"
	//	"	start=%lld",
	//	(unsigned long long)epoch.id, 
	//	(unsigned long long)epoch.size, 
	//	(unsigned long long)flush_start
	//);

	queues[1].buffers.clear();
	queues[1].images.clear();
	queues[1].waits.clear();

}

}
