#include <ev2/core.h>
#include <ev2/utils/log.h>

#include "ev2/utils/common.h"

#include <algorithm>
#include <vector>
#include <queue>

template<typename T>
struct GPUPool
{
	std::vector<uint32_t> free;
	std::vector<T> data;

	// sizeof(T) aligned to some value
	size_t stride = 0;
	size_t capacity = 0;

	ev2::BufferID buffer = EV2_NULL_HANDLE(Buffer);
	ev2::BufferUsageFlags usage = 0;

	// A better data structure could be used - this works for now
	std::vector<uint32_t> updates;

	//@brief allocate a new entry
	//@return id of entry
	uint32_t add(const T& val);

	// @brief free up an entryj
	// @return true if a valid id was passed
	bool remove(uint32_t idx);

	// @brief set a new value for an entry
	// @return true if a valid id was passed
	bool set(uint32_t idx, const T& mat);

	// @brief Set the entry at idx, growing the table if needed (new entries
	// before idx are value-initialized). For tables indexed by an id that is
	// allocated elsewhere (e.g. a Pool slot) avoids mixing with add()/remove().
	void place(uint32_t idx, const T& val);

	/// @brief Upload new data to the GPU if anything has changed.
	/// @return True if buffer was resized, false otherwise
	bool update(ev2::GfxContext *ctx);

	/// @brief Drop every entry without releasing the GPU buffer, so the next
	/// round of add() calls reuses the allocation. Intended for tables whose
	/// contents are rebuilt from scratch each frame.
	void clear()
	{
		data.clear();
		free.clear();
		updates.clear();
	}

	/// @brief Get the offset in the buffer for a given element.
	size_t get_offset(uint32_t idx)
	{
		return (size_t)idx * (size_t)stride;
	}

	size_t size() {return capacity * stride;}

	GPUPool() = default;
	
	// @param alignment - alignment of data in GPU buffer
	GPUPool(size_t _alignment, ev2::BufferUsageFlags usage);

	void destroy(ev2::GfxContext *ctx);
};

//------------------------------------------------------------------------------
// GPUTTable

template<typename T>
GPUPool<T>::GPUPool(size_t _alignment, ev2::BufferUsageFlags _usage) : 
	stride(align_up(sizeof(T), _alignment)), usage(_usage) {
}

template<typename T>
void GPUPool<T>::destroy(ev2::GfxContext *ctx)
{
	if (!EV2_IS_NULL(buffer)) {
		destroy_buffer(ctx, buffer);
	}
}

template<typename T>
uint32_t GPUPool<T>::add(const T& mat)
{
	uint32_t idx;
	if (!free.empty()) {
		idx = free.back();
		free.pop_back();
		data[idx] = mat;
	} else {
		idx = (uint32_t)data.size();
		data.push_back(mat);
	}

	updates.push_back(idx);

	return idx;
}

template<typename T>
bool GPUPool<T>::remove(uint32_t idx)
{
	if (idx >= data.size()) {
		return false;
	}

	free.push_back(idx);

	return true;
}

template<typename T>
bool GPUPool<T>::set(uint32_t idx, const T& mat)
{
	if (idx >= data.size()) {
		log_error("Invalid matrix cache index %d", idx);
		return false;
	}

	data[idx] = mat;

	updates.push_back(idx);

	return true;
}

template<typename T>
void GPUPool<T>::place(uint32_t idx, const T& val)
{
	T tmp = val;

	if (idx >= data.size())
		data.resize(std::max(5 * data.size() / 4, (size_t)idx + 1));

	data[idx] = std::move(tmp);

	updates.push_back(idx);
}

template<typename T>
bool GPUPool<T>::update(ev2::GfxContext *ctx)
{
	bool resized = false;

	if (updates.empty())
		return false;

	size_t min_cap = std::max(data.size(),(size_t)4);

	if (capacity < min_cap) {
		//could make growth behaviour configurable 
		size_t growth = capacity ? capacity << 1 : 1;

		capacity = ((min_cap + growth - 1)/growth) * growth;

		if (buffer.id)
			destroy_buffer(ctx, buffer);

		buffer = create_buffer(ctx, 
						 capacity * stride, 
						 usage
						 );

		resized = true;
	}

	// Data on the gpu can be strided to fit alignment requirements
	// (UBO's, for example).
	//
	// to allow consolidation of upload regions, we allocate stride
	// bytes per element in the staging region

	ev2::UploadContext uc;

	std::vector<ev2::BufferUpload> regions;
	if (resized) {
		size_t nbytes = (size_t)data.size() * stride; 
 		uc = ev2::begin_upload(ctx, nbytes, alignof(T));

		regions.push_back(ev2::BufferUpload{
			.src_offset = 0,
			.dst_offset = 0,
			.size = nbytes,
		});
		for (size_t i = 0; i < data.size(); ++i)
			memcpy((char*)uc.ptr + i*stride, &data[i], sizeof(T));
	} else {
 		uc = ev2::begin_upload(ctx, updates.size() * stride, alignof(T));

		// Not great, but should be ok for now.
		std::sort(updates.begin(), updates.end());
		updates.erase(std::unique(updates.begin(), updates.end()), updates.end());

		uint32_t region_count = 0;

		for (uint32_t i = 0, prev_idx = UINT32_MAX - 1; i < updates.size(); ++i) {
			uint32_t idx = updates[i];
			if (idx != prev_idx + 1) { // does not overflow b/c UINT32_MAX - 1
				++region_count;
			}
			prev_idx = idx;
		}

		regions.reserve(region_count);

		ev2::BufferUpload *upload = nullptr;
		for (uint32_t i = 0, prev_idx = UINT32_MAX - 1; i < updates.size(); ++i) {
			uint32_t idx = updates[i];

			if (idx == prev_idx + 1) { // does not overflow b/c UINT32_MAX - 1
				assert(upload);
				upload->size += stride;
			} else {
				upload = &regions.emplace_back(ev2::BufferUpload{
					.src_offset = i * stride,
					.dst_offset = idx * stride,
					.size = stride,
				});
			}
			memcpy((char*)uc.ptr + i*stride, &data[idx], sizeof(T));
			prev_idx = idx;
		}
	}

	ev2::commit_buffer_uploads(
		ctx, uc, buffer, regions.data(), (uint32_t)regions.size());

	updates.clear();

	return resized;
}
