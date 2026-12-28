#include "upload_pool2.h"
#include "frame_graph.h"
#include "context.h"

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

	VkDeviceSize align = ctx->caps.limits.nonCoherentAtomSize;

	VmaAllocationCreateInfo alloc_ci = {
		.flags = 
			VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | 
			VMA_ALLOCATION_CREATE_MAPPED_BIT,
		.usage = VMA_MEMORY_USAGE_AUTO,
		.requiredFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, 
		.preferredFlags = 0,
		.memoryTypeBits = UINT32_MAX,
		.pool = nullptr,
		.minAlignment = align,
	};

	VmaAllocationInfo alloc_info;

	VkResult result = vmaCreateBuffer(ctx->allocator, 
								   &buf_ci, &alloc_ci, &buffer, 
								   &allocation, &alloc_info); 

	alloc_size += size;

	if (check_vk_result(result, "vmaCreateBuffer")) {
		return nullptr;
	}

	assert(alloc_info.pMappedData);

	return new UploadChunk{
		.buffer = buffer,
		.allocation = allocation,
		.memory = alloc_info.deviceMemory,
		.memory_offset = alloc_info.offset,
		.size = size,
		.mapped_ptr = alloc_info.pMappedData,
		.done_value = 0
	};
}

void UploadPool2::destroy_chunk(UploadChunk *chunk)
{
	vmaDestroyBuffer(ctx->allocator, chunk->buffer, chunk->allocation);
	alloc_size -= chunk->size;

	delete chunk;
}

void UploadPool2::retire_chunk(UploadChunk *chunk)
{
	chunk->done_value = alloc_ctr;
	retired_chunks.emplace_back(chunk);
}

UploadChunk *UploadPool2::get_new_chunk()
{
	uint64_t value = 0;
	VkResult result = vkGetSemaphoreCounterValue(ctx->device, semaphore, &value);

	if (check_vk_result(result, "vkGetSemaphoreCounterValue"))
		return nullptr;

	if (retired_chunks.empty() || retired_chunks.front()->done_value > value) {
		return create_chunk(chunk_size);
	} else {
		UploadChunk *chunk = retired_chunks.front();
		retired_chunks.pop_front();
		//log_info("Reused chunk %p", chunk);
		return chunk;
	}
}

UploadPool2 *UploadPool2::create(
	GfxContext *ctx, 
	QueueFamily *queue_family,
	size_t chunk_size,
	size_t max_unused_size
)
{
	static std::atomic_uint64_t id_ctr;

	if (!is_pow2(chunk_size)) {
		log_fatal("UploadPool2::chunk_size must be a power of two, is %zu", chunk_size);
	}

	if (max_unused_size && max_unused_size <= chunk_size) {
		log_warn(
			"UploadPool2::max_unused_size must be > chunk_size. Defaulting to 2*chunk_size."
		   "max_unused_size=%zu, chunk_size=%zu",
			max_unused_size,
			chunk_size
		);

		max_unused_size = 2*chunk_size;
	}

	VkSemaphore sem;

	VkSemaphoreTypeCreateInfo timeline = {
		.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
		.pNext = NULL,
		.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE,
		.initialValue = 0,
	};
	VkSemaphoreCreateInfo create_info {
		.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
		.pNext = &timeline
	};	
	VkResult result = vkCreateSemaphore(
		ctx->device, &create_info, nullptr, &sem);

	if (check_vk_result(result, "vkCreateSemaphore") != SUCCESS)
		return nullptr;

	return new UploadPool2{
		.name = std::format("pool{}", id_ctr++),
		.semaphore = sem,
		.chunk_size = chunk_size,
		.max_unused_size = max_unused_size ? max_unused_size : (2 * chunk_size),
		.queue_family = queue_family,
		.ctx = ctx,
	};
}

UploadPool2::~UploadPool2()
{
	uint64_t wait_value = submitted_ctr.load();
	VkSemaphoreWaitInfo wait_info {
		.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO,
		.flags = 0,
		.semaphoreCount = 1,
		.pSemaphores = &semaphore,
		.pValues = &wait_value,
	};

	VkResult result = vkWaitSemaphores(ctx->device, &wait_info, UPLOAD_POOL_DESTROY_TIMEOUT);

	if (result == VK_TIMEOUT) {
		log_error(
			"UploadPool2: Timed out while waiting for uploads to complete:"
			" Could not free buffers."
		);
		return;
	} else if (check_vk_result(result, "vkWaitSemaphores")) {
		return;
	}

	for (UploadChunk *chunk : pending_chunks) {
		destroy_chunk(chunk);
	}

	for (UploadChunk *chunk : retired_chunks) {
		destroy_chunk(chunk);
	}

	for (UploadChunk *chunk : big_chunks) {
		destroy_chunk(chunk);
	}

	vkDestroySemaphore(ctx->device, semaphore, nullptr);
}

UploadRegion UploadPool2::alloc(size_t nbytes, size_t align)
{
	if (!nbytes) {
		log_fatal("Upload size must be nonzero");
	}
	if (!is_pow2(align) || align > chunk_size) {
		log_fatal(
			"Upload alignment must be a power of two less than the chunk size."
			" align=%zu, chunk_size=%zu", align, chunk_size);
	}

	size_t min_align = ctx->caps.limits.nonCoherentAtomSize;
	align = std::max(align, min_align);
	nbytes = align_up(nbytes, align);

	UploadChunk *chunk = nullptr;

	uint64_t done_value = ++alloc_ctr;
	uint64_t index = entries[FORE].size();

	uint64_t chunk_offset = 0;

	// Not enough space in current chunk
	if (nbytes > chunk_size) {
		// a big chunk is single use; set the done value right away.
		chunk = big_chunks.emplace_back(create_chunk(nbytes));
		if (chunk)
			chunk->done_value = done_value;
	}
	else {
		chunk_fill = align_up(chunk_fill, align);

		if (pending_chunks.empty() || chunk_fill + nbytes >= chunk_size) {
			chunk = pending_chunks.emplace_back(get_new_chunk());
			chunk_fill = 0;
		} else {
			chunk = pending_chunks.back();
		}

		chunk_offset = chunk_fill % chunk_size;
		chunk_fill += nbytes;
	}

	if (!chunk) {
		log_fatal("UploadPool2: Failed to allocate chunk of size %zu", nbytes);
	}

	entries[FORE].push_back(UploadEntry{
		.offset = chunk_offset,
		.chunk = chunk,
		.done_value = done_value,
		.size = nbytes,
	});

	flushed_bytes_ctr += nbytes;

	return UploadRegion{
		.ptr = (void*)((char*)chunk->mapped_ptr + chunk_offset),
		.size = nbytes,
		.index = index,
	};
}

uint64_t UploadPool2::commit(uint64_t idx, BufferID buf, const BufferUpload *regions, uint32_t count)
{
	UploadEntry &ent = entries[FORE][idx];

	if (ent.resource) {
		log_fatal("An upload may only be committed once");
	}

	ent.resource = buf;
	ent.count = count;
	ent.type = UPLOAD_TYPE_2_BUFFER;

	uint64_t chunk_offset = ent.offset;

	std::unique_lock<std::mutex> lock(sync);
	ent.first_region = (uint32_t)copies[FORE].buffers.size();
	for (size_t i = 0; i < count; ++i) {
		VkBufferCopy2 copy = {
			.sType = VK_STRUCTURE_TYPE_BUFFER_COPY_2,
			.pNext = nullptr,
			.srcOffset = chunk_offset + regions[i].src_offset,
			.dstOffset = regions[i].dst_offset,
			.size = regions[i].size,
		};
		copies[0].buffers.push_back(copy);
	}

	return ent.done_value;
}

uint64_t UploadPool2::commit(uint64_t idx, ImageID img, const ImageUpload *regions, uint32_t count)
{
	UploadEntry &ent = entries[FORE][idx];

	if (ent.resource) {
		log_fatal("An upload may only be committed once");
	}

	ent.resource = img;
	ent.count = count;
	ent.type = UPLOAD_TYPE_2_IMAGE;

	uint64_t chunk_offset = ent.offset;

	std::unique_lock<std::mutex> lock(sync);
	ent.first_region = (uint32_t)copies[FORE].images.size();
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
		copies[0].images.push_back(copy);
	}
	
	return ent.done_value;
}

Result UploadPool2::prepare(FrameGraph *fg)
{
	if (fg_node) {
		log_error("UploadPool2::prepare called without a prior flush");
		return EUNKNOWN;
	}
	fg_node = fg_place_node(fg, PassNode{
		.name = std::format("{}_upload_pass", name),
		.queue_family_index = queue_family->index,
	});

	//----------------------------------------------------------------------
	// Maintenance

	uint64_t value;
	VkResult result = vkGetSemaphoreCounterValue(ctx->device, semaphore, &value);
	if (result != VK_SUCCESS)
		return EUNKNOWN;

	// always free any big chunks which have finished
	while (!big_chunks.empty()) {
		UploadChunk *chunk = big_chunks.front();
		if (chunk->done_value < value) {
			big_chunks.pop_front();
			destroy_chunk(chunk);
		} else {
			break;
		}
	}

	assert(chunk_size > 0 && max_unused_size > chunk_size);
	size_t max_num_chunks = max_unused_size / chunk_size;

	while (!retired_chunks.empty() && retired_chunks.size() > max_num_chunks) {
		UploadChunk *chunk = retired_chunks.front();
		if (chunk->done_value < value) {
			retired_chunks.pop_front();
			destroy_chunk(chunk);
		} else {
			break;
		}
	}
	
	return SUCCESS;
}

Result UploadPool2::flush(FrameGraph *fg)
{
	if (alloc_ctr == submitted_ctr) {
		fg_node = nullptr;
		return SUCCESS;
	}

	size_t to_flush_count = pending_chunks.size();

	for (auto it = big_chunks.rbegin(); it != big_chunks.rend(); ++it) {
		UploadChunk *chunk = *it;
		if (chunk->done_value > submitted_ctr) {
			++to_flush_count;
		} else {
			break;
		}
	}

	std::vector<VkMappedMemoryRange> ranges;
	ranges.reserve(to_flush_count);

	for (auto it = big_chunks.rbegin(); it != big_chunks.rend(); ++it) {
		UploadChunk *chunk = *it;
		if (chunk->done_value > submitted_ctr) {
			ranges.push_back(VkMappedMemoryRange{
				.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE,
				.memory = chunk->memory,
				.offset = chunk->memory_offset,
				.size = chunk->size,
			});
		} else {
			break;
		}
	}

	if (pending_chunks.size() == 1 && chunk_fill > flush_start) {
		ranges.push_back(VkMappedMemoryRange{
			.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE,
			.memory = pending_chunks[0]->memory,
			.offset = pending_chunks[0]->memory_offset + flush_start,
			.size = chunk_fill - flush_start,
		});
	} else if (pending_chunks.size() > 1) {
		ranges.push_back(VkMappedMemoryRange{
			.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE,
			.memory = pending_chunks[0]->memory,
			.offset = pending_chunks[0]->memory_offset + flush_start,
			.size = pending_chunks[0]->size - flush_start,
		});
		for (size_t i = 1; i < pending_chunks.size() - 1; ++i) {
			ranges.push_back(VkMappedMemoryRange{
				.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE,
				.memory = pending_chunks[i]->memory,
				.offset = pending_chunks[i]->memory_offset,
				.size = pending_chunks[i]->size,
			});
		}
		ranges.push_back(VkMappedMemoryRange{
			.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE,
			.memory = pending_chunks.back()->memory,
			.offset = pending_chunks.back()->memory_offset,
			.size = chunk_fill,
		});
	}

	VkResult vk_result = vkFlushMappedMemoryRanges(ctx->device, (uint32_t)ranges.size(), ranges.data());
	Result result = check_vk_result(vk_result, "Failed to flush upload pool");
	if (result != ev2::SUCCESS) {
		return result;
	}

	if (!fg_node) {
		log_error("Upload pool %s has no active pass node", name.c_str());
		return ev2::EUNKNOWN;
	}

	for (size_t i = 0; i < entries[FORE].size(); ++i) {
		constexpr VkPipelineStageFlags2 dst_stage = VK_PIPELINE_STAGE_2_TRANSFER_BIT;
		constexpr VkAccessFlags2 dst_access = VK_ACCESS_2_TRANSFER_WRITE_BIT;

		UploadEntry *ent = &entries[FORE][i];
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
			case UPLOAD_TYPE_2_NONE:
				break;
		}
	}

	fg_node->usr_commands.push_back(CmdCustom{
		.callback_id = (uint32_t)fg_node->custom_callbacks.size(),
	});

	fg_node->custom_callbacks.push_back([this](VkCommandBuffer cmds){
		record_commands(cmds);
	});

	fg_add_signal(fg, fg_node, VkSemaphoreSubmitInfo{
		.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
		.semaphore = semaphore,
		.value = alloc_ctr,
		.stageMask = VK_PIPELINE_STAGE_2_COPY_BIT,
		.deviceIndex = DEFAULT_DEVICE_INDEX,
	});

	// Retire any pending chunks, except the last one.  Last always has remaining space. 
	if (!pending_chunks.empty()) {
		UploadChunk *last_chunk = pending_chunks.back();
		for (size_t i = 0; i + 1 < pending_chunks.size(); ++i) {
			retire_chunk(pending_chunks[i]);
		}
		pending_chunks.clear();
		pending_chunks.push_back(std::move(last_chunk));
	}
	

	std::swap(copies[FORE], copies[BACK]);
	std::swap(entries[FORE], entries[BACK]);

	fg_node = nullptr;

	flush_start = chunk_fill;
	last_flush_size = flushed_bytes_ctr;
	flushed_bytes_ctr = 0;

	submitted_ctr.store(alloc_ctr.load());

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
	for (size_t i = 0; i < entries[BACK].size(); ++i) {
		UploadEntry *ent = &entries[BACK][i];
		uint32_t count = ent->count;

		switch (ent->type) {
			case UPLOAD_TYPE_2_BUFFER: {
				Buffer *dst_buf = ctx->get_buffer(ent->resource.to_buffer());
				const VkBufferCopy2 *regions = &copies[BACK].buffers[ent->first_region];

				record_buffer_copy(cmds, ent->chunk->buffer, dst_buf, count, regions);
				break;
			}
			case UPLOAD_TYPE_2_IMAGE: {
				Image *dst_img = ctx->get_image(ent->resource.to_image());
				const VkBufferImageCopy2 *regions = &copies[BACK].images[ent->first_region];

				record_image_copy(cmds, ent->chunk->buffer, dst_img, count, regions);
				break;
			}
			case UPLOAD_TYPE_2_NONE:
				break;
		}
	}

	copies[BACK].buffers.clear();
	copies[BACK].images.clear();
	entries[BACK].clear();

	return VK_SUCCESS;
}

}
