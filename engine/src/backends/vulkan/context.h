#ifndef DEVICE_INTERNAL_H
#define DEVICE_INTERNAL_H

#include "def_vulkan.h"
#include "vk_mem_alloc.h"

#include "utils/asset_table.h"
#include "utils/pool.h"
#include "utils/gpu_table.h"
#include "utils/thread_pool.h"
#include "utils/array.h"

#include "backends/vulkan/resource.h"
#include "backends/vulkan/frame_graph.h"
#include "backends/vulkan/pipeline.h"
#include "backends/vulkan/mesh.h"
#include "backends/vulkan/model.h"

#include "backends/vulkan/upload_pool2.h"

#include <glm/mat4x4.hpp>
#include <list>

#define ENV_MOUNTS "EV2_MOUNTS"

#define EV2_MAX_FRAMES_IN_FLIGHT 2
#define EV2_FRAME_TIMEOUT 1e9
#define DEFAULT_UPLOAD_CHUNK_SIZE (1 << 24)

#define MAKE_VERSIONED_HANDLE_ACCESS(Type, TypeLower)\
inline Type##ID emplace_##TypeLower(Type &&val) {\
	PoolID id = TypeLower##_pool->allocate(std::move(val));\
	return Type##ID{\
		.id = id.slot,\
		.gen = id.gen\
	};\
}\
inline Type *get_##TypeLower(Type##ID h) {\
	PoolID id = {.slot = h.id, .gen = h.gen};\
	Type *ptr = TypeLower##_pool->get_checked(id);\
	if (!ptr) {\
		log_error("Invalid " #Type "ID passed : id=%d, gen=%d", h.id, h.gen);\
		throw std::runtime_error("Invalid handle");\
	}\
	return ptr;\
}\
inline bool is_valid_##TypeLower(Type##ID h) {\
	return TypeLower##_pool->is_valid(to_pool_id(h));\
}\
__attribute__((noinline)) Type *get_##TypeLower##_unchecked(Type##ID h) {\
	PoolID id = {.slot = h.id, .gen = h.gen};\
	return TypeLower##_pool->get_unchecked(id);\
}

#define MAKE_ASSET_HANDLE_ACCESS(Type, TypeLower)\
inline Type *get_##TypeLower(Type##ID h) {\
	AssetID id = static_cast<uint32_t>(h.id);\
	AssetEntry *ent = assets->get_entry(id);\
	return ent ? (Type*)ent->usr : nullptr;\
}\
inline const char *get_##TypeLower##_name(Type##ID h) {\
	AssetID id = static_cast<uint32_t>(h.id);\
	AssetEntry *ent = assets->get_entry(id);\
	return (Type*)ent ? ent->path : nullptr;\
}

namespace ev2 {

MAKE_POOL_ID_CONVERSION(Buffer)
MAKE_POOL_ID_CONVERSION(Image)
MAKE_POOL_ID_CONVERSION(Texture)
MAKE_POOL_ID_CONVERSION(Bindings)
MAKE_POOL_ID_CONVERSION(View)
MAKE_POOL_ID_CONVERSION(Mesh)
MAKE_POOL_ID_CONVERSION(Material)

//------------------------------------------------------------------------------
// Misc Vulkan support

extern struct VulkanGlobals
{
	bool allow_resource_inspection = true;
} g_vk;

extern VkInstance g_vk_instance;
extern VkDebugUtilsMessengerEXT g_vk_messenger;
extern bool g_enable_reloading;

struct VulkanOptions
{
    std::vector<const char*> requiredExtensions = {
        VK_KHR_SWAPCHAIN_EXTENSION_NAME,
    };
    std::vector<const char*> optionalExtensions = {
		// This isn't always supported and doens't actually
		// have a tangible effect on anything. Since image
		// layout tracking isn't implemented, it could be added
		// here so a message is logged when it isn't supported
		//VK_KHR_UNIFIED_IMAGE_LAYOUTS_EXTENSION_NAME,

		VK_EXT_SHADER_ATOMIC_FLOAT_EXTENSION_NAME,
		VK_EXT_SHADER_ATOMIC_FLOAT_2_EXTENSION_NAME,
		VK_EXT_DYNAMIC_RENDERING_UNUSED_ATTACHMENTS_EXTENSION_NAME
	};
};

struct SwapChain
{
	VkSwapchainKHR              swapchain;
    VkFormat                    image_format;
    VkExtent2D                  extent;
    std::vector<VkImage>        images;
    std::vector<VkImageView>    image_views;
    std::vector<ImageID>        image_ids;
	std::vector<RenderTarget*>	targets;
	std::vector<VkSemaphore> 	semaphores;
};

struct QueueSubmitter
{
	std::mutex 	sync;

	VkQueue 	queue;

	VkResult submit(uint32_t count, const VkSubmitInfo2 *info, VkFence fence) {
		std::unique_lock<std::mutex> lock(sync);
		return vkQueueSubmit2(queue, count, info, fence);
	}
};

struct QueueFamily
{
	uint32_t 							index;
	uint32_t 							queue_count;
	std::unique_ptr<QueueSubmitter[]> 	queues;
};

//------------------------------------------------------------------------------
// Frame context

struct SyncKey {
	TaggedResource resource;
	VkQueue queue;

	constexpr bool operator == (const SyncKey &other) const {
		return resource == other.resource && queue == other.queue;
	}

	struct Hash {
        size_t operator()(const SyncKey& k) const noexcept {
			size_t h1 = std::hash<uint64_t>{}(k.resource);
			size_t h2 = std::hash<VkQueue>{}(k.queue);

			return h1 ^ (h2 + 0x9e3779b9 + (h1 << 6) + (h1 >> 2));
        }
    };
};

struct TransientCommands
{
	VkDevice device;
	VkCommandPool command_pool;
	std::vector<VkCommandBuffer> free_cmds;
	std::vector<VkCommandBuffer> in_use_cmds;

	VkResult init(VkDevice device, uint32_t queue_family_index);
	void destroy();
	VkResult reset();
	VkResult get_cmds(uint32_t count, VkCommandBuffer *out_cmds);
};

// @brief Shell that provides a context pointer with a node 
// so that on the user side only a single handle is required. 
struct UserPass
{
	GfxContext *ctx;
	PassNode node;
};

struct FrameContext
{
	ev2::GfxContext *ctx;

	uint64_t index = 0;
	uint64_t image_use_count = 0;

	uint32_t image_index;

	double t; 
	double dt;
	ev2::BufferID ubo;

	std::deque<UserPass> pending_passes;

	// One entry per graphics pass recorded this frame.
	GPUPool<PassInfoGPU> gpu_pass_info;

	std::vector<TransientCommands> commands;

	VkSemaphore image_available_sempahore;

	// owned by the swapchain
	VkSemaphore render_finished_semaphore;

	VkDescriptorPool descriptor_pool;

	VkDescriptorSet frame_set;
	// each pass indexes into this 
	VkDescriptorSet pass_set;

	// render target for current swapchain image
	const ev2::RenderTarget *screen_target;

	std::unique_ptr<FrameGraph> frame_graph;

	std::unordered_map<SyncKey, ResourceSync, SyncKey::Hash>
		sync_map;

	ResourceSync *get_resource_sync(TaggedResource resource, VkQueue queue);

	// Destroy any semaphores for resources not used by this frame
	void cull_unused_syncs();
};

struct GPUFramedata 
{
	uint32_t t_sec;
	float t_fract;
	float t;
	float dt;
	alignas(8) glm::ivec2 resolution;
};

//------------------------------------------------------------------------------
// Graphics context

typedef void (*ResourceDeleteFn)(GfxContext *, TaggedResource);

struct DeferredDeleteQueue
{
	struct Entry {
		TaggedResource resource;
		ResourceDeleteFn delete_fn;
		uint64_t enqueued_frame_index;
		uint32_t sync_count;
	};
	std::list<Entry> queue;
	robin_hood::unordered_map<TaggedResource, std::function<void()>> callbacks; 

	void enqueue(GfxContext *ctx, TaggedResource resource, ResourceDeleteFn fn);
	Result process(GfxContext *ctx);
};

extern const char * g_register_string(const char *s);

struct GfxContext
{
	//-----------------------------------------------------------------------------
	
    VkInstance                  instance;
    VkDebugUtilsMessengerEXT    debugMessenger;

    VkPhysicalDevice            physicalDevice = VK_NULL_HANDLE;
    VkDevice                    device;

	std::vector<QueueFamily> 	queue_families;

	QueueFamily * 		graphics_family;
	QueueFamily * 		transfer_family;
	QueueFamily * 		compute_family;

	QueueSubmitter * 		graphics_queue;

    VkQueue                     present_queue;

    VkSurfaceKHR                surface;   

	VmaAllocator 				allocator;

	SwapChain 					swap_chain;

	ImageID depth_buffer;
	VkImageView depth_buffer_view;

	VkDescriptorSetLayout 		base_descriptor_set_layouts[EV2_BASE_SET_COUNT];
	VkPipelineLayout 			base_pipeline_layouts[EV2_BASE_SET_COUNT];

	VkDescriptorPool static_descriptor_pool;
	VkDescriptorPool bindless_descriptor_pool;

	VkDescriptorSet bindless_set;

	uint64_t frame_counter;
	VkSemaphore frame_semaphore;

	//-----------------------------------------------------------------------------
	
	struct {
		uint32_t max_workers;
		VkPhysicalDeviceLimits limits;
	} caps;
	
	std::thread::id main_thread_id;

	uint32_t physical_device_index;
	
	uint32_t max_frames_in_flight;
	int framerate_hz = 240;

	uint64_t start_time_ns;
	struct timespec last_frame_ts;
	double last_frame_secs = 0;

	uint32_t current_swap_chain_index;
	uint32_t desired_surface_width;
	uint32_t desired_surface_height;

	bool is_swap_chain_valid;

	uint32_t max_mips = 8;

	//-----------------------------------------------------------------------------
	
	// Workers
	std::unique_ptr<ThreadPool> worker_pool;

	// Per-frame data
	FrameContext frames[EV2_MAX_FRAMES_IN_FLIGHT];
	
	// Upload pools 
	// TODO: Convert this to Pool<T,1> and add iterator for it
	std::vector<std::unique_ptr<UploadPool2>> upload_pools;

	std::unique_ptr<Vfs> vfs = nullptr;
	// Assets
	std::unique_ptr<AssetTable, void(*)(AssetTable*)> assets = {
		nullptr, AssetTable::destroy
	};

	// Resource pools
	std::unique_ptr<Pool<Buffer>> buffer_pool;
	std::unique_ptr<Pool<Image>> image_pool;
	std::unique_ptr<Pool<Texture>> texture_pool;
	std::unique_ptr<Pool<Bindings>> bindings_pool;
	std::unique_ptr<Pool<View>> view_pool;
	std::unique_ptr<Pool<Mesh>> mesh_pool;
	std::unique_ptr<Pool<Material>> material_pool;

	DeferredDeleteQueue deferred_delete;

	// Special GPU Resources
	//
	// mesh_info and material_info are indexed by pool slot (MeshID.id,
	// MaterialID.id). Slot 0 holds a default.
	GPUPool<glm::mat4> transforms_gpu;
	GPUPool<MeshInfoGPU> mesh_info;
	GPUPool<MaterialGPU> material_info;

	// 1x1 white texture.  User-create textures are replaced with this when deleted.
	Texture default_texture{};
	// Unit cube in mesh_info[0]. A null MeshID draws this.
	Mesh default_mesh{};

	// defaults to identity matrix
	ViewID default_view;

	//------------------------------------------------------------------------------
	
	void assert_inside_frame();
	void assert_outside_frame();
	bool is_inside_frame() {return get_current_frame()->index >= frame_counter;}
	bool is_outside_frame() {return !frame_counter || get_current_frame()->index < frame_counter;}

	VkDescriptorSetLayout get_base_descriptor_set_layout(uint32_t level);
	VkPipelineLayout get_base_pipeline_layout(uint32_t level);

	ev2::Result reset_swap_chain();
	ev2::Result wait_for_frame_completion(uint64_t frame_index);

	constexpr double seconds_since_start(struct timespec ts) {
		uint64_t time_ns = (uint64_t)(ts.tv_sec) * 1000000000 + (uint64_t)ts.tv_nsec; 
		return (double)(time_ns - start_time_ns)/1e9;
	}

	constexpr FrameContext *get_current_frame() {
		return &frames[frame_counter % max_frames_in_flight];
	}

	constexpr FrameContext *get_frame(uint64_t idx) {
		return &frames[idx % max_frames_in_flight];
	}

	void queue_delete(TaggedResource resource, ResourceDeleteFn fn);
	void process_deferred_deletions();

	MAKE_VERSIONED_HANDLE_ACCESS(Buffer, buffer);
	MAKE_VERSIONED_HANDLE_ACCESS(Image, image);
	MAKE_VERSIONED_HANDLE_ACCESS(Texture, texture);
	MAKE_VERSIONED_HANDLE_ACCESS(Bindings, bindings);
	MAKE_VERSIONED_HANDLE_ACCESS(View, view);
	MAKE_VERSIONED_HANDLE_ACCESS(Mesh, mesh);
	MAKE_VERSIONED_HANDLE_ACCESS(Material, material);

	MAKE_ASSET_HANDLE_ACCESS(GfxPipeline, gfx_pipeline);
	MAKE_ASSET_HANDLE_ACCESS(ComputePipeline, compute_pipeline);
	MAKE_ASSET_HANDLE_ACCESS(Shader, shader);
	MAKE_ASSET_HANDLE_ACCESS(Model, model);
};

extern VkPipelineRenderingCreateInfoKHR get_swapchain_rendering_info(GfxContext *ctx);
extern std::vector<VkDynamicState> get_dynamic_states(GfxContext *ctx);

};

#endif //DEVICE_
