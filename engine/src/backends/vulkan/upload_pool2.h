#ifndef EV2_UPLOAD_POOL2_H
#define EV2_UPLOAD_POOL2_H

#include <cstddef>
#include <cstdint>

#include "context.h"
#include "resource.h"

namespace ev2 {

enum UploadType2 {
	UPLOAD_TYPE_2_NONE,
	UPLOAD_TYPE_2_BUFFER,
	UPLOAD_TYPE_2_IMAGE,
};

struct UploadRegion
{
	void *ptr;
	size_t size;
	uint64_t index;
};

struct UploadChunk
{
	VkBuffer buffer;
	VmaAllocation allocation;
	VkDeviceMemory memory;
	VkDeviceSize memory_offset;

	VkDeviceSize size;

	void *mapped_ptr;

	// Incremented for each allocation
	size_t top;

	// Timeline semaphore value that must be reached
	// to reset this chunk
	uint64_t done_value;
};

struct UploadEntry
{
	// set at allocation time
	uint64_t base;

	UploadChunk *chunk;

	// set at commit time
	uint64_t done_value;

	TaggedResource resource;

	ResourceStateFlags prev_state;

	uint64_t size : 45;  // size in bytes of upload
	uint64_t count : 16; // number of upload regions
	uint64_t type : 2;   // upload type
	uint64_t has_semaphore : 1;
};

struct FlushParams
{
	VkCommandBuffer cmds;
};

struct UploadPool2
{
	std::string name;

	// filled but not yet flushed.  Always has at least one chunk; the last element
	// may be partially filled.
	std::vector<std::unique_ptr<UploadChunk>> pending_chunks;

	// Filled chunks which may be reused when the timeline counter
	// reaches the appropirate value.
	std::queue<std::unique_ptr<UploadChunk>> retired_chunks;

	uint64_t last_flush_value;
	uint64_t curr_flush_value;

	// Number of completed uploads made to this pool
	std::atomic_uint64_t done_ctr {};

	// Number of total allocations made to this pool
	std::atomic_uint64_t alloc_ctr {};

	std::vector<UploadEntry> entries;

	struct {
		std::vector<VkBufferCopy2> buffers;
		std::vector<VkBufferImageCopy2> images;
		std::vector<VkSemaphoreSubmitInfo> waits;
	} queues[2] {};

	mutable std::mutex sync{};

	VkSemaphore semaphore;

	size_t chunk_size;

	VkCommandPool command_pool;
	std::vector<VkCommandBuffer> free_command_buffers;

	QueueFamily *queue_family;
	GfxContext *ctx;

	// Node for this pool's GPU commands
	PassNode *fg_node;

	static UploadPool2 *create(
		GfxContext *ctx, 
		QueueFamily *queue_family,
		size_t chunk_size
	);

	void post_commit_sync(UploadEntry &ent, ResourceState &state);

	UploadChunk *get_new_chunk();
	UploadChunk *create_chunk(size_t size);
	void destroy_chunk(UploadChunk *chunk);
	void reset_chunk(UploadChunk *chunk);

	VkResult record_commands(VkCommandBuffer cmds);

	UploadRegion alloc(size_t nbytes, size_t align);
	void commit(uint64_t idx, BufferID buf, const BufferUpload *regions, uint32_t count);
	void commit(uint64_t idx, ImageID buf, const ImageUpload *regions, uint32_t count);

	// @brief Must be called at the beginning of each frame.  Places a node
	// this pool in the frame graph and store a reference to it, which gets cleared
	// on flush.
	Result prepare(FrameGraph *fg);

	// @brief Flushed all pending writes to this pool and prepares the necessary GPU
	// commands.
	Result flush(FrameGraph *fg);
};

}

#endif // EV2_UPLOAD_POOL2_H
