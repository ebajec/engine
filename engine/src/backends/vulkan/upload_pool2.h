#ifndef EV2_UPLOAD_POOL2_H
#define EV2_UPLOAD_POOL2_H

#include <cstddef>
#include <cstdint>
#include <atomic>
#include <mutex>

#include "frame_graph.h"
#include "resource.h"

#define UPLOAD_POOL_DESTROY_TIMEOUT 2000000000

namespace ev2 {

struct GfxContext;
struct QueueFamily;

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

	// Timeline semaphore value that must be reached
	// to reset this chunk.  This value is only set when a
	// chunk is done being used.
	uint64_t done_value;
};

struct UploadEntry
{
	// set at allocation time
	uint64_t offset;

	UploadChunk *chunk;

	// set at commit time
	uint64_t done_value;

	TaggedResource resource = 0;

	uint64_t size;           // size in bytes of upload
	uint32_t first_region;   // index of the first copy region in copies[].buffers/images
	uint32_t count;          // number of upload regions
	UploadType2 type = UPLOAD_TYPE_2_NONE;
};

struct UploadPool2
{
	enum {
		FORE,
		BACK
	};

	std::string name;

	// filled but not yet flushed.  Always has at least one chunk; the last element
	// may be partially filled.
	std::vector<UploadChunk*> pending_chunks;

	// Filled chunks which may be reused when the timeline counter
	// reaches the appropirate value.
	std::deque<UploadChunk*> retired_chunks;

	// big_chunks pending for destruction
	std::deque<UploadChunk*> big_chunks;

	// counters for determining chunk ranges to flush
	uint64_t flush_start = 0;
	// counter mod chunk_size for tracking usage of current chunk
	uint64_t chunk_fill = 0;

	// stat counters
	uint64_t last_flush_size = 0;
	uint64_t flushed_bytes_ctr = 0;
	uint64_t alloc_size = 0;

	// alloc_ctr value of the last flush.  For determining if
	// something was added after the last flush.
	std::atomic_uint64_t submitted_ctr {};

	// Number of total allocations made to this pool
	std::atomic_uint64_t alloc_ctr {};

	std::vector<UploadEntry> entries[2];
	struct {
		std::vector<VkBufferCopy2> buffers;
		std::vector<VkBufferImageCopy2> images;
	} copies[2] {};

	mutable std::mutex sync{};

	VkSemaphore semaphore;

	size_t chunk_size;

	// maximum number of bytes in unused chunks
	size_t max_unused_size;

	QueueFamily *queue_family;
	GfxContext *ctx;

	// Node for this pool's GPU commands
	PassNode *fg_node;

	// @param queue_family - queue family this pools upload commands should live on
	// @param chunk_size - number of bytes per staging chunk
	// @param max_unusued_size - max number of bytes to leave in unused chunks.
	// Defaults to 2 * chunk_size
	static UploadPool2 *create(
		GfxContext *ctx, 
		QueueFamily *queue_family,
		size_t chunk_size,
		size_t max_unusued_size = 0
	);

	~UploadPool2();

	void post_commit_sync(UploadEntry &ent, ResourceState &state);

	UploadChunk *get_new_chunk();
	UploadChunk *create_chunk(size_t size);
	void destroy_chunk(UploadChunk *chunk);
	void reset_chunk(UploadChunk *chunk);
	void retire_chunk(UploadChunk *chunk);

	VkResult record_commands(VkCommandBuffer cmds);

	UploadRegion alloc(size_t nbytes, size_t align);
	uint64_t commit(uint64_t idx, BufferID buf, const BufferUpload *regions, uint32_t count);
	uint64_t commit(uint64_t idx, ImageID buf, const ImageUpload *regions, uint32_t count);

	// @brief Must be called at the beginning of each frame.  Places a node
	// this pool in the frame graph and store a reference to it, which gets cleared
	// on flush.
	Result prepare(FrameGraph *fg);

	// @brief Flush all pending writes to this pool and prepares the necessary GPU
	// commands.
	Result flush(FrameGraph *fg);
};

}

#endif // EV2_UPLOAD_POOL2_H
