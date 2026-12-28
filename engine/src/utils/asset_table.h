#ifndef EV2_ASSET_TABLE_H
#define EV2_ASSET_TABLE_H

#include <ev2/core.h>
#include <ev2/utils/monitor.h>
#include <ev2/utils/log.h>

#include <robin_hood.h>

#include <shared_mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <format>
#include <stack>
#include <atomic>
#include <cstdint>

typedef uint32_t AssetID;
static constexpr AssetID ASSET_ID_NULL = 0;

enum MountType
{
	MOUNT_TYPE_FILESYSTEM,
};

static inline bool matches_mount(std::string_view mount, std::string_view path)
{
	return 
		path.starts_with(mount) && 
		path.substr(mount.length(), std::string::npos).starts_with("://");
}

static inline std::string_view get_mount(const std::string_view path)
{
	if (path.empty())
		return {};

	size_t pos = path.find_first_of(":");

	if (pos == std::string::npos) {
		return {};
	}

	return path.substr(0, pos);
}

static inline std::string pathcat(const std::string_view a, const std::string_view b)
{
	if (a.ends_with('/'))
		return std::format("{}{}", a, b);
	return std::format("{}/{}", a, b);
}

struct VfsStringHash {
    using is_transparent = void;
    size_t operator()(std::string_view s) const { return std::hash<std::string_view>{}(s); }
    size_t operator()(const std::string& s) const { return std::hash<std::string_view>{}(s); }
    size_t operator()(const char* s) const { return std::hash<std::string_view>{}(s); }
};

struct VfsMount
{
	std::string name;
	std::string system_path;
	MountType type;

	// @brief Resolve vfs path of a path relative to this mount.
	std::string resolve_vfs_path(std::string_view rel_path) const;
	
	// @brief Resolve system path for a vfs path under this mount,
	// otherwise return an empty string.
	std::string resolve_sys_path(std::string_view path) const;

	std::string_view get_relative(std::string_view path) const;
};

struct VfsMonitor
{
	const VfsMount *mount;
	std::unique_ptr<utils::FileMonitor> monitor;

	// Contains vfs paths owned by mount
	std::vector<std::string> queue;
	mutable std::mutex mut;

	int flush(std::vector<std::string> &out);
	static VfsMonitor *create(const VfsMount *mount);
};

typedef std::function<unsigned char*(size_t size)> VfsAllocFunc;

struct Vfs
{
	std::unordered_map<std::string, VfsMount, VfsStringHash, std::equal_to<>> mounts;

	std::vector<std::unique_ptr<VfsMonitor>> monitors;

	static Vfs *create();

	VfsMount *add_mount(std::string_view name, std::string_view path, MountType type, bool monitor = false);
	const VfsMount *find_mount(std::string_view path);

	// @brief Read entire contents of the data at path and write the output into
	// the pointer returned by allocator
	//
	// @note allocator must return nullptr on failure
	//
	// @note This may fail if the file changes during the read, in which case the allocated
	// memory will not be freed in this call.  The caller is responsible for the lifetime 
	// of the allocation made by this call.
	ev2::Result read_all(std::string_view path, VfsAllocFunc &&allocator);

	// @brief Inverse of VfsMount::resolve_sys_path, using the deepest mount
	// containing sys_path. See ev2::virtualize_path.
	ev2::Result virtualize_path(const char *sys_path, std::string *out) const;

	int flush_updates(std::vector<std::string> &out);

	std::string list_mounts();
};

//------------------------------------------------------------------------------
// Table

enum AssetStatus : uint64_t
{
	ASSET_STATUS_EMPTY = 0,
	ASSET_STATUS_LOADING = 1LLU << 32,
	ASSET_STATUS_READY = 2LLU << 32,
	ASSET_STATUS_DELETING = 3LLU << 32,
};

constexpr uint64_t ASSET_REFS_MASK = 0xFFFFFFFFull;
constexpr uint64_t ASSET_STATUS_MASK = ~0xFFFFFFFFull;

struct AssetVTable
{
	ev2::Result (*reload)(ev2::GfxContext *ctx, void** usr, const char *path);
	void (*destroy)(ev2::GfxContext *ctx, void* usr);
	ev2::Result (*create)(ev2::GfxContext *ctx, void** usr, const char *path);
};

struct AssetEntry
{
	void *usr;
	const AssetVTable *vtbl;
	char *path;

	// low 32: refs
	// high 32: status
	std::atomic_uint64_t state;

	inline AssetStatus get_status() {return (AssetStatus)(state.load() & ASSET_STATUS_MASK);}
};

struct AssetTable
{
	ev2::GfxContext *ctx;

	// TODO: Allocate entries in larger blocks instead of like this
	std::vector<std::unique_ptr<AssetEntry>> entries;
	std::stack<AssetID> free_slots;
	std::unordered_map<std::string, AssetID> map;

	// parent -> children
	std::unordered_map<AssetID, std::unordered_set<AssetID>> fwd_graph;
	// child -> parents
	std::unordered_map<AssetID, std::unordered_set<AssetID>> bkwd_graph;

	bool b_reloading_enabled = false;

	mutable std::shared_mutex mut;

	static AssetTable *create(ev2::GfxContext *ctx);
	static void destroy(AssetTable *tbl);

	// @brief Get unique handle for a resource, or ASSET_ID_NULL if the asset has not
	// been loaded yet. 
	// @return ev2::EBAD_PATH if the path is ill-formed or the mount does not exist
	ev2::Result load(const char *path, const AssetVTable *vtbl, AssetID *out);

	// @brief Increment refcount
	ev2::Result acquire(AssetID id);
	// @return The number of references remanining. If the refcount reaches zero,
	// the asset will be queued for deletion.
	uint32_t release(AssetID id);

	ev2::Result ensure_loaded(AssetID id);

	/// @brief allocate an entry for an asset without loading it.  The resulting
	/// entry is inserted with ASSET_STATUS_EMPTY.
	AssetID allocate(const AssetVTable *vtbl, const char *path);
	void deallocate(AssetID id);

	ev2::Result reload(AssetID id);

	void add_dependency(AssetID parent, AssetID child);

	// @brief only does anything if reloading is active (i.e., the vfs has
	// any active monitors
	ev2::Result process_reloads();

	AssetID find(const char *path) const;

	AssetEntry *get_entry(AssetID id) {
		if (!id || id > entries.size()) {
			log_error("Invalid asset id: %d", id);
			return nullptr;
		}
		return entries[id - 1].get();
	}

	template<typename T> T *get(AssetID id) const;
};

//------------------------------------------------------------------------------
// Templates

template<typename T> T *AssetTable::get(AssetID id) const
{
	if (!id) {
		return nullptr;
	}

	if (id > entries.size()) 
		return nullptr;

	AssetEntry *ent = entries[id - 1].get(); 

	if (!ent) {
		log_error("Asset does not exist with id %d!",id);
		return nullptr;
	}

	if (!ent->usr) {
		log_fatal("Unimplemented");
	}

	return static_cast<T*>(ent->usr);
}

#endif //EV2_ASSET_TABLE_H
