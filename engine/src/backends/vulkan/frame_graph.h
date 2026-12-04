#ifndef EV2_FRAME_GRAPH_H
#define EV2_FRAME_GRAPH_H

#include "ev2/core.h"
#include "resource.h"
#include "pipeline.h"
#include "utils/array.h"

#include <deque>

#define DEFAULT_DEVICE_INDEX 0

namespace ev2 {

//------------------------------------------------------------------------------
// Frame graph

static constexpr uint32_t PASS_NODE_INDEX_OUT_OF_FRAME = UINT32_MAX;
constexpr uint32_t INDEX_NONE = (uint32_t)-1;

struct PassBarrier 
{
	ResourceStateFlags src_state;
	ResourceStateFlags dst_state;
	TaggedResource resource;

	// write flag for destination
	bool is_write : 1;

	inline bool is_queue_transfer() const {
		return src_state.queue_family_index != dst_state.queue_family_index;
	}
};

struct PassEdge
{
	uint32_t src_node;
	uint32_t dst_node;

	ResourceStateFlags src_state;
	ResourceStateFlags dst_state;
	TaggedResource resource;

	bool src_write : 1;
	bool dst_write : 1;

	struct Key
	{
		uint32_t src_pass;
		uint32_t dst_pass;
		uint64_t resource;
	};

	constexpr bool operator == (const PassEdge &other) {
		return 
			resource == other.resource && 
			src_node == other.src_node &&
			dst_node == other.dst_node;
	}

	struct KeyHash {
		using is_transparent = void;
		size_t operator()(const Key& k) const noexcept {
			size_t h1 = std::hash<uint64_t>{}(k.src_pass);
			size_t h2 = std::hash<uint64_t>{}(k.dst_pass);
			size_t h3 = std::hash<uint64_t>{}(k.resource);

			return hash_combine(hash_combine(h1, h2), h3);
		}
    };

	struct KeyEquals {
		using is_transparent = void;

		bool operator()(const PassEdge& a, const Key &key) const {
			return 
				a.src_node == key.src_pass &&
				a.dst_node == key.dst_pass &&
				a.resource.u64 == key.resource;
		}

		bool operator()(const Key& a, const Key &b) const {
			return 
				a.src_pass == b.src_pass &&
				a.dst_pass == b.dst_pass &&
				a.resource == b.resource;
		}
	};

	Key get_key() const {
		return Key{
			.src_pass = src_node,
			.dst_pass = dst_node,
			.resource = resource
		};
	}

	bool is_cross_queue() const {
		return 
			src_state.queue_family_index != dst_state.queue_family_index;
	}

	bool is_out_of_frame() const {
		return 
			src_node == PASS_NODE_INDEX_OUT_OF_FRAME ||
			dst_node == PASS_NODE_INDEX_OUT_OF_FRAME;
	}
};

struct PassCommand
{
	ev2::Command base;
	uint32_t barrier_count;
};

struct RenderPass
{
	RenderTargetID target;
	ViewID view;
	Rect viewport;
	Rect scissor;

	GfxPassInfo info;

	// Contains UBO with this pass's PassData. The set is allocated in
	// begin_gfx_pass but only written in end_frame, once gpu_pass_info has been
	// uploaded and its buffer is known not to move.
	VkDescriptorSet descriptor_set;

	// Index into FrameContext::gpu_pass_info.
	uint32_t pass_data_idx = 0;

	bool render_to_swapchain() {
		return !target.is_valid();
	}
};

struct PassNode
{
	std::vector<Command> usr_commands;
	std::vector<PassCommand> commands;

	std::vector<PassBarrier> barriers;
	std::vector<PassBarrier> pre_barriers;
	std::vector<PassBarrier> post_barriers;

	robin_hood::unordered_flat_map<uint64_t, ResourceStateFlags> 
		final_states;

	std::vector<std::function<void(VkCommandBuffer)>> custom_callbacks;
	Array<char, uint32_t, 256> push_constant_data;

	std::unique_ptr<RenderPass> gfx;

	std::string name;

	uint32_t submission_idx;
	uint32_t barrier_offset;
	uint32_t queue_family_index;
	bool has_outgoing_edge : 1 = false;

	bool is_gfx_node() const {
		return gfx.get();
	}
};

struct FrameGraphSubmission
{
	std::vector<const PassNode *> nodes;

	std::vector<VkSemaphoreSubmitInfo> wait;
	std::vector<VkSemaphoreSubmitInfo> signal;

	VkCommandBuffer cmds;

	uint32_t queue_index;
};

struct QueueSubmitter;

struct FrameGraph
{
	struct CustomSignal
	{
		PassNode *node;
		VkSemaphoreSubmitInfo info;
	};

	ev2::GfxContext *ctx;

	std::vector<FrameGraphSubmission> submissions;
	std::vector<CustomSignal> custom_signals;

	// Satisfies a valid topological order given by the order of the input passes
	std::deque<PassNode> nodes;

	std::vector<PassEdge> edges;

	robin_hood::unordered_map<
		PassEdge::Key,
		uint32_t,
		PassEdge::KeyHash,
		PassEdge::KeyEquals
	> edge_idx_map;

	// buffer id -> last used by pass
	std::unordered_map<uint64_t, uint32_t> buffer_last_used_node;
	// image id -> last used by pass
	std::unordered_map<uint64_t, uint32_t> image_last_used_node;

	robin_hood::unordered_map<TaggedResource, uint32_t> 
		last_written_by_node;

	std::vector<QueueSubmitter *> queues;

	uint32_t gfx_counter;
	uint32_t compute_counter;
};

extern FrameGraph *fg_create(GfxContext *ctx);
extern Result fg_compile(FrameGraph *fg);
extern VkResult fg_record(FrameGraph *fg);
extern VkResult fg_submit(const FrameGraph *fg);

// @brief Place a node into the render graph.
// @return Stable pointer to the node until the graph is submitted.
extern PassNode *fg_place_node(FrameGraph *fg, PassNode &&node);
extern void fg_add_signal(FrameGraph *fg, PassNode *node, const VkSemaphoreSubmitInfo &info);

}

#endif //EV2_FRAME_GRAPH_H
