#include "ev2/core.h"

#include "backends/vulkan/context.h"

#include "mesh.h"

namespace ev2 {

static bool validate_geometry(const MeshGeometry *geom)
{
	const bool is_custom = geom->vtx_format == VERTEX_FORMAT_CUSTOM; 

	if (is_custom && geom->vtx_size == 0) {
		log_error( 
			"If vtx_type is VERTEX_FORMAT_CUSTOM, vtx_size (%d) and vtx_align (%d) must be nonzero",
			geom->vtx_size, geom->vtx_align);
		return false;
	}

	if (!is_custom && geom->vtx_size != 0) {
		log_error( 
			"If vtx_type is NOT VERTEX_FORMAT_CUSTOM, vtx_size must be zero, is %d",
			geom->vtx_size);
		return false;
	}

	uint32_t idx_align = get_idx_type_align(geom->idx_type);

	if (reinterpret_cast<uintptr_t>(geom->idx_data) % idx_align != 0) {
		log_error("idx_data is misaligned, should be %d", geom->vtx_align);
		return false;
	}

	uint32_t vtx_size = geom->vtx_size ? 
		geom->vtx_size : get_vtx_type_size(geom->vtx_format);
	uint32_t vtx_align = geom->vtx_align ? 
		geom->vtx_align : get_vtx_type_align(geom->vtx_format);

	if (reinterpret_cast<uintptr_t>(geom->vtx_data) % vtx_align != 0) {
		log_error("vtx_data is misaligned, should be %d", geom->vtx_align);
		return false;
	}

	return true;
}

// @brief Fill out the CPU-side data for a mesh
static bool init_mesh_cpu(Mesh *out, const MeshGeometry *geom)
{
	if (!validate_geometry(geom))
		return false;

	size_t idx_size_bytes = (size_t)geom->idx_count * 
		(size_t)get_idx_type_size(geom->idx_type);

	void *idx_data = new (std::align_val_t{get_idx_type_align(geom->idx_type)}) char[idx_size_bytes];

	uint32_t vtx_size = geom->vtx_size ? 
		geom->vtx_size : get_vtx_type_size(geom->vtx_format);
	uint32_t vtx_align = geom->vtx_align ? 
		geom->vtx_align : get_vtx_type_align(geom->vtx_format);
	uint32_t vtx_count = geom->vtx_count;
	size_t vtx_size_bytes = (size_t)vtx_count * (size_t)vtx_size;

	void *vtx_data = ::operator new (vtx_size_bytes, std::align_val_t{vtx_align});

	assert(geom->idx_data);
	assert(geom->vtx_data);

	memcpy(vtx_data, geom->vtx_data, vtx_size_bytes);
	memcpy(idx_data, geom->idx_data, idx_size_bytes);

	*out = Mesh{
		.geom = *geom
	};

	out->geom.vtx_size = vtx_size;
	out->geom.vtx_align = vtx_align;
	out->geom.vtx_data = vtx_data;
	out->geom.idx_data = idx_data;

	return true;
}

// @brief Free both the cpu resource and gpu buffer
static void free_mesh(GfxContext *ctx, Mesh *mesh)
{
	::operator delete (mesh->geom.vtx_data, std::align_val_t{mesh->geom.vtx_align});
	::operator delete[] (mesh->geom.idx_data, std::align_val_t{get_idx_type_align(mesh->geom.idx_type)});

	if (mesh->buffer.is_valid())
		ev2::destroy_buffer(ctx, mesh->buffer);

	*mesh = Mesh{};
}

MeshID create_mesh(GfxContext *ctx, const MeshGeometry *geom)
{
	Mesh mesh;
	if (!init_mesh_cpu(&mesh, geom))
		return EV2_NULL_HANDLE(Mesh);

	MeshID id = ctx->emplace_mesh(std::move(mesh));
	// use the default mesh on the gpu until this is actually loaded. 
	
	MeshInfoGPU info = ctx->mesh_info.data[0];
	
	ctx->mesh_info.place(id.id, info);

	return id;
}

void destroy_mesh(GfxContext *ctx, MeshID id)
{
	free_mesh(ctx, ctx->get_mesh(id));

	ctx->mesh_pool->deallocate(to_pool_id(id));
	ctx->mesh_info.place(id.id, ctx->mesh_info.data[0]);
}

Mesh *get_mesh_or_default(GfxContext *ctx, MeshID id)
{
	return id.is_valid() ? ctx->get_mesh(id) : &ctx->default_mesh;
}

static void fill_gpu_hdr(MeshBufferHeaderGPU *hdr, const Mesh* mesh)
{
	hdr->format = mesh->geom.vtx_format;
	hdr->count = mesh->geom.vtx_count;

	memcpy(hdr->uv_scale, mesh->geom.uv_scale, sizeof(hdr->uv_scale));
	memcpy(hdr->uv_offset, mesh->geom.uv_offset, sizeof(hdr->uv_offset));
}

static void upload_mesh_gpu(GfxContext *ctx, Mesh *mesh, uint32_t gpu_idx)
{
	// TODO: if an upload is required, have this run asychronously

	size_t hdr_start = 0, vbo_start, ibo_start;
	size_t bufsize = mesh->prepare_offsets(hdr_start, &vbo_start, &ibo_start);

	mesh->buffer_offset = hdr_start;
	mesh->buffer = ev2::create_buffer(ctx, bufsize, 
		ev2::BUFFER_USAGE_TRANSFER_DST_BIT | 
		ev2::BUFFER_USAGE_VERTEX_BUFFER_BIT |
		ev2::BUFFER_USAGE_INDEX_BUFFER_BIT);

	//---------------------------------------------------------------------------------------
	// update table
	
	glm::vec3 extent = glm::make_vec3(mesh->geom.pos_extent);
	glm::vec3 offset = glm::make_vec3(mesh->geom.pos_offset);

	ctx->mesh_info.place(gpu_idx, MeshInfoGPU{
		.pos_extent = {extent.x, extent.y, extent.z},
		.first_index = 0,
		.pos_offset = {offset.x, offset.y, offset.z},
		.index_count = mesh->geom.idx_count,
		.buffer = ev2::get_buffer_device_address(ctx, mesh->buffer),
	});

	//---------------------------------------------------------------------------------------
	// upload

	size_t vbo_size = mesh->vbo_size_bytes();
	size_t ibo_size = mesh->ibo_size_bytes();
	
	ev2::UploadContext uc = ev2::begin_upload(ctx, bufsize, 16); 

	MeshBufferHeaderGPU gpu_hdr;
	fill_gpu_hdr(&gpu_hdr, mesh);

	memcpy(uc.ptr, &gpu_hdr, sizeof(gpu_hdr));
	memcpy((char*)uc.ptr + vbo_start, mesh->geom.vtx_data, vbo_size);
	memcpy((char*)uc.ptr + ibo_start, mesh->geom.idx_data, ibo_size);

	BufferUpload up = {
		.src_offset = 0,
		.dst_offset = hdr_start, 
		.size = bufsize,
	};

	ev2::commit_buffer_uploads(ctx, uc, mesh->buffer, &up, 1);
}

Result mesh_ensure_loaded_gpu(GfxContext *ctx, MeshID mesh_id)
{
	if (!mesh_id.is_valid())
		return SUCCESS;

	Mesh *mesh = ctx->get_mesh(mesh_id);

	// For now, just create buffers owned by the mesh
	if (!mesh->buffer.is_valid())
		upload_mesh_gpu(ctx, mesh, mesh_id.id);

	return SUCCESS;
}

//------------------------------------------------------------------------------
// Default mesh is a unit cube centered at the origin

Result create_default_mesh(GfxContext *ctx)
{
	struct Face { glm::vec3 n, u, v; }; // u x v == n
	const Face faces[6] = {
		{{ 1, 0, 0}, {0, 1, 0}, {0, 0, 1}},
		{{-1, 0, 0}, {0, 0, 1}, {0, 1, 0}},
		{{ 0, 1, 0}, {0, 0, 1}, {1, 0, 0}},
		{{ 0,-1, 0}, {1, 0, 0}, {0, 0, 1}},
		{{ 0, 0, 1}, {1, 0, 0}, {0, 1, 0}},
		{{ 0, 0,-1}, {0, 1, 0}, {1, 0, 0}},
	};
	const glm::vec2 corners[4] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};

	VertexPNUV32f verts[24];
	uint16_t indices[36];

	for (uint32_t f = 0; f < 6; ++f) {
		const Face &F = faces[f];

		for (uint32_t c = 0; c < 4; ++c) {
			glm::vec2 uv = corners[c];
			glm::vec3 p = 0.5f * F.n + (uv.x - 0.5f) * F.u + (uv.y - 0.5f) * F.v;

			VertexPNUV32f &vtx = verts[4 * f + c];
			memcpy(vtx.position, &p, sizeof(vtx.position));
			memcpy(vtx.normal, &F.n, sizeof(vtx.normal));
			memcpy(vtx.uv, &uv, sizeof(vtx.uv));
		}

		const uint16_t base = (uint16_t)(4 * f);
		const uint16_t quad[6] = {0, 1, 2, 0, 2, 3};
		for (uint32_t i = 0; i < 6; ++i)
			indices[6 * f + i] = base + quad[i];
	}

	MeshGeometry geom = {
		.vtx_format = VERTEX_FORMAT_PNUV32F,
		.vtx_count = 24,
		.vtx_data = verts,
		.idx_type = INDEX_TYPE_UINT16,
		.idx_count = 36,
		.idx_data = indices,
	};

	if (!init_mesh_cpu(&ctx->default_mesh, &geom))
		return set_error(ev2::EINIT_FAILED, "Failed to create default mesh");

	upload_mesh_gpu(ctx, &ctx->default_mesh, 0);

	return SUCCESS;
}

void destroy_default_mesh(GfxContext *ctx)
{
	if (ctx->default_mesh.geom.vtx_data)
		free_mesh(ctx, &ctx->default_mesh);
}

}
