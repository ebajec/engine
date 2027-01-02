#include "shared/project_mounts.h"

#include <ev2/core.h>

#include <ev2/editor.h>
#include <ev2/viewport.h>
#include <ev2/motion_camera.h>

#include <ev2/utils/log.h>
#include <ev2/utils/camera_math.h>
#include <ev2/utils/geometry.h>

// glm
#include <glm/mat4x4.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <glm/gtc/packing.hpp>

// std
#include <memory>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <algorithm>
#include <queue>

#include "cgltf.h"
#include "stb_image.h"

namespace fs = std::filesystem;

static uint32_t ico_vindex(glm::ivec2 p, int N)
{
        return 2 * p.y <= N ? p.y * (N + 1) + p.x
                            : (N + 1 - p.y) * (N + 1) + p.x + p.y;
}

static glm::ivec2 ico_vcoord(uint32_t idx, int N)
{
	uint32_t r = idx / (N + 1);
	uint32_t c = idx - r * (N + 1);

	return c <= N - r ?
		glm::ivec2(c, r) : 
		glm::ivec2(c - (N + 1 - r), N + 1 - r);
}

static void ico_face_vertices(uint32_t f, int n, uint32_t out[3])
{
	int N = 1 << n;

	glm::ivec2 o{0,0}, u{N, 0}, v{0, N};

	for (int k = n - 1; k >= 0; --k) {
		glm::ivec2 hu = u/2, hv = v/2;
		switch ((f >> 2 * k) & 0x3) {
			case 0:
				o += hu, u = hv, v = hv - hu;
				break;
			case 1:
				u = hu, v = hv;
				break;
			case 2:
				o += hu, u = hu, v = hv;
				break;
			case 3:
				o += hv, u = hu, v = hv;
				break;
		}
	}

	out[0] = ico_vindex(o, N);
	out[1] = ico_vindex(o + u, N);
	out[2] = ico_vindex(o + v, N);
}

const float ico_phi = 1.618033988749895f; // golden ratio

const glm::vec3 ico_verts[12] = {
    {-1,  ico_phi,  0}, { 1,  ico_phi,  0}, {-1, -ico_phi,  0}, { 1, -ico_phi,  0},
    { 0, -1,  ico_phi}, { 0,  1,  ico_phi}, { 0, -1, -ico_phi}, { 0,  1, -ico_phi},
    { ico_phi,  0, -1}, { ico_phi,  0,  1}, {-ico_phi,  0, -1}, {-ico_phi,  0,  1},
};

const uint32_t ico_faces[20][3] = {
    // 5 faces around vertex 0
    {0, 11, 5}, {0, 5, 1}, {0, 1, 7}, {0, 7, 10}, {0, 10, 11},
    // 5 adjacent faces
    {1, 5, 9}, {5, 11, 4}, {11, 10, 2}, {10, 7, 6}, {7, 1, 8},
    // 5 faces around vertex 3
    {3, 9, 4}, {3, 4, 2}, {3, 2, 6}, {3, 6, 8}, {3, 8, 9},
    // 5 adjacent faces
    {4, 9, 5}, {2, 4, 11}, {6, 2, 10}, {8, 6, 7}, {9, 8, 1},
};

static void tri_subdiv_sizes(uint32_t *p_nfaces, uint32_t *p_nverts, int n)
{
	uint32_t nfaces = 1;
	uint32_t nverts = 3;

	// from Euler's formula
	for (int i = 0; i < n; ++i) {
		nverts = 2 * nverts + nfaces - 1;
		nfaces *= 4;
	}

	*p_nfaces = nfaces;
	*p_nverts = nverts;
}

#define quantize16u(x) (uint16_t)(roundf(((float)UINT16_MAX * (x))))
#define quantize16s(x) (int16_t)(roundf(((float)(UINT16_MAX >> 1) * (x))))

static ev2::VertexPNUV16 cvt_vtx_pnuv32f_pnuv16(
	const float pos_scale[3],
	const float pos_offset[3],
	const float uv_scale[2],
	const float uv_offset[2],
	const ev2::VertexPNUV32f &vtx)
{
	return ev2::VertexPNUV16{
		.position = {
			quantize16u((vtx.position[0] - pos_offset[0]) / pos_scale[0]),
			quantize16u((vtx.position[1] - pos_offset[1]) / pos_scale[1]),
			quantize16u((vtx.position[2] - pos_offset[2]) / pos_scale[2])
		},
		.normal = {
			quantize16s(vtx.normal[0]),
			quantize16s(vtx.normal[1]),
			quantize16s(vtx.normal[2]),
		},
		.uv = {
			quantize16u((vtx.uv[0] - uv_offset[0])/uv_scale[0]),
			quantize16u((vtx.uv[1] - uv_offset[1])/uv_scale[1]),
		}
	};
}

static constexpr glm::vec3 ico_pos_scale(2,2,2);
static constexpr glm::vec3 ico_pos_offset(-1,-1,-1);
static constexpr glm::vec2 ico_uv_scale(1,1);
static constexpr glm::vec2 ico_uv_offset(0,0);

static void ico_sphere_mesh(
	uint32_t *indices,
	ev2::VertexPNUV16 *vertices,
	int n
)
{
	uint32_t nfaces, nverts;
	tri_subdiv_sizes(&nfaces, &nverts, n);

	size_t vidx = 0, iidx = 0;
	
	const uint32_t N = 1 << n;
	const float inv_N = 1.f/(float)N;

	// NOTE: Vertices are duped on icosahedron face boundaries.

	// icosahedron faces
	for (uint32_t F = 0; F < 20; ++F) {
		// subdivisions
		for (uint32_t f = 0; f < nfaces; ++f) {
			uint32_t verts[3];
			ico_face_vertices(f, n, verts);

			indices[iidx++] = verts[0] + F * nverts;
			indices[iidx++] = verts[1] + F * nverts;
			indices[iidx++] = verts[2] + F * nverts;
		}

		glm::vec3
			A = ico_verts[ico_faces[F][0]],
			B = ico_verts[ico_faces[F][1]],
			C = ico_verts[ico_faces[F][2]];

		for (uint32_t v = 0; v < nverts; ++v) {
			glm::vec2 b = glm::vec2(ico_vcoord(v, N)) * inv_N;
			glm::vec3 V = A + b.x * (B - A) + b.y * (C - A);
			V = glm::normalize(V);

			 ev2::VertexPNUV32f vtx = {
				.position = {V.x, V.y, V.z},
				.normal = {V.x, V.y, V.z},
				.uv = {(PIf + atan2f(V.y, V.x))/TWOPIf, (0.5f * PIf - atan2f(V.z, fabsf(V.x)))/PIf}
			};
			
	  		vertices[vidx++] = cvt_vtx_pnuv32f_pnuv16(
				glm::value_ptr(ico_pos_scale),
				glm::value_ptr(ico_pos_offset),
				glm::value_ptr(ico_uv_scale),
				glm::value_ptr(ico_uv_offset), 
				vtx);
		}
	}
}

static ev2::MeshID ico_mesh(ev2::GfxContext *ctx, int subdivs)
{
	uint32_t nfaces, nverts;

	tri_subdiv_sizes(&nfaces, &nverts, subdivs);
	nfaces *= 20;
	nverts *= 20;

	std::unique_ptr<uint32_t[]> indices (new uint32_t[6 * nfaces]);
	std::unique_ptr<ev2::VertexPNUV16[]> vertices (new ev2::VertexPNUV16[nverts]); 

	ico_sphere_mesh(indices.get(), vertices.get(), subdivs);

	ev2::MeshGeometry geom = {
		.vtx_format = ev2::VERTEX_FORMAT_PNUV16,
		.vtx_count = nverts,
		.vtx_data = vertices.get(),
		.idx_type = ev2::INDEX_TYPE_UINT32,
		.idx_count = 3 * nfaces,
		.idx_data = indices.get(),
		.pos_extent = {ico_pos_scale.x, ico_pos_scale.y, ico_pos_scale.z},
		.pos_offset = {ico_pos_offset.x, ico_pos_offset.y, ico_pos_offset.z},
		.uv_scale = {ico_uv_scale.x, ico_uv_scale.y},
		.uv_offset = {ico_uv_offset.x, ico_uv_offset.y},
	};

	return ev2::create_mesh(ctx, &geom);
}

struct alignas(16) DrawInstanceGPU
{
	uint32_t mesh_id;
	uint32_t material_id;
	uint32_t loc_transform_id = ev2::TRANSFORM_IDENTITY.id;
	uint32_t world_transform_id;
};
static_assert(sizeof(DrawInstanceGPU) == 16);

static constexpr uint32_t NO_SHADOW = 0xFFFFFFFF;

struct alignas(16) LocalLightGPU
{
	glm::vec3 pos;
	float radius;
	glm::vec3 dir;
	uint color;
	uint shadow;
	float cone;
	float intensity;
	uint _pad;
};
static_assert(offsetof(LocalLightGPU, dir) == 16);
static_assert(sizeof(LocalLightGPU) == 48);

struct alignas(16) DirLightGPU
{
	glm::vec3 dir;
	uint color;
	uint shadow;
	float intensity;
	uint _pad[2];
};

struct alignas(16) ShadowViewGPU
{
	glm::mat4 T;
	glm::vec2 uv_scale;
	glm::vec2 uv_offset;
	uint map;
	float tex_scale;
	uint _pad[2];
};

struct alignas(16) LightBufferGPU
{
	uint num_loc_lights;
	uint num_dir_lights;
	VkDeviceAddress loc_lights;
	VkDeviceAddress dir_lights;
	VkDeviceAddress shadows;
};

enum LightType
{
	LIGHT_TYPE_LOCAL,
	LIGHT_TYPE_DIRECTIONAL,
};

struct ShadowRequest
{
	uint32_t first_view : 16;
	uint32_t num_views : 8;
	LightType type : 8;
	float radius;
	glm::vec3 pos;
	float weight;
};

struct DrawList
{
	std::unordered_map<ev2::MeshID, uint32_t> index_map;
	std::vector<ev2::MeshID> mesh_ids;
	std::vector<uint32_t> mesh_counts;
	std::vector<uint32_t> mesh_starts;
	std::vector<DrawInstanceGPU> instances;
	ev2::BufferID instance_buffer {};

	bool dirty = false;

	ev2::GfxContext *ctx;

	DrawList(ev2::GfxContext *in_ctx) : ctx(in_ctx) {} 

	bool ready() {
		return !dirty;
	}

	void add(const ev2::ModelDraw &draw, ev2::TransformID T) {
		dirty = true;

		auto [it, inserted] = index_map.emplace(draw.mesh, (uint32_t)index_map.size());
		if (inserted) {
			mesh_counts.push_back(0);
			mesh_ids.push_back(draw.mesh);
		}

		uint32_t index = it->second;
		++mesh_counts[index];

		// the mesh_id gets re-mapped back to the real id in prepare_draws
		instances.emplace_back(DrawInstanceGPU{
			.mesh_id = index,
			.material_id = draw.material.id,
			.loc_transform_id = draw.transform.id,
			.world_transform_id = T.id,
		});
	}

	void prepare()
	{
		size_t num_meshes = mesh_counts.size();
		if (!num_meshes)
			return;

		mesh_starts.resize(num_meshes);

		uint32_t offset = 0;
		for (size_t i = 0; i < mesh_counts.size(); ++i) {
			mesh_starts[i] = offset;
			offset += mesh_counts[i];
		}

		size_t instance_buffer_size = instances.size() * sizeof(DrawInstanceGPU); 

		instance_buffer = ev2::resize_buffer(ctx, instance_buffer, instance_buffer_size,
									   ev2::BUFFER_USAGE_STORAGE_BUFFER_BIT, alignof(DrawInstanceGPU));

		std::vector<uint32_t> mesh_offsets = mesh_starts;

		ev2::UploadContext uc = ev2::begin_upload(ctx, instance_buffer_size,
			alignof(DrawInstanceGPU));

		for (size_t i = 0; i < instances.size(); ++i) {
			DrawInstanceGPU inst = instances[i];
			uint32_t index = inst.mesh_id;
			inst.mesh_id = mesh_ids[index].id;

			uint32_t dst = mesh_offsets[index]++;

			((DrawInstanceGPU*)uc.ptr)[dst] = inst;
		}
		ev2::commit_buffer_uploads(ctx, uc, instance_buffer,
			ev2::BufferUpload{.size = instance_buffer_size});

		dirty = false;
	}


	void clear()
	{
		if (instance_buffer.is_valid())
			ev2::destroy_buffer(ctx, instance_buffer);
		instance_buffer = {};
		instances.clear();

		mesh_counts.clear();
		mesh_starts.clear();
		mesh_ids.clear();
		index_map.clear();

		dirty = false;
	}

	void record_draws(ev2::PassID pass, ev2::GfxPipelineID pipeline)
	{
		size_t num_meshes = mesh_ids.size();
		if (!num_meshes)
			return;

		if (!instance_buffer.is_valid()) {
			log_error("SceneContext::record_draws called without prior prepare_draws");
			return;
		}

		struct PushConstants {
			VkDeviceAddress instances;	
		} pc = {
			.instances = ev2::get_buffer_device_address(ctx, instance_buffer)
		};

		ev2::cmd_bind_gfx_pipeline(pass, pipeline);
		ev2::cmd_push_constant(pass, pipeline, 0, sizeof(pc), &pc);
		ev2::cmd_use_buffer(pass, instance_buffer, ev2::USAGE_STORAGE_READ_GRAPHICS);
		for (size_t i = 0; i < num_meshes; ++i) {
			ev2::cmd_draw_mesh(pass, mesh_ids[i], mesh_starts[i], mesh_counts[i]);
		}
	}
};

constexpr float morton_x(uint32_t code, int lvl)
{
	float x = 0.f;
	for (; lvl > 0; --lvl) {
        uint xi = code & 0x1;
		code >>= 2;
		x += xi ? 1.f/(float)(1 << lvl) : 0.f;
	}
	return x;
}

constexpr float morton_y(uint32_t code, int lvl)
{
	float y = 0.f;
	for (; lvl > 0; --lvl) {
        uint yi = code & 0x2;
		code >>= 2;
		y += yi ? 1.f/(float)(1 << lvl) : 0.f;
	}
	return y;
}

void cube_faces(glm::vec3 pos, glm::vec3 dir, glm::mat4 out[6])
{
	for (int i = 0; i < 6; ++i) {
		glm::vec3 up = glm::vec3(0,0,1); // TODO: not this
		out[i] = 
			camera_proj_3d_reverse(PIf/2, 1, 1e-3) * 
			glm::lookAt(pos, pos + dir, up);  
	}
}

struct LightID
{
	uint32_t index : 31;
	uint32_t type : 1;
};

struct SceneContext
{
	LightBufferGPU light_hdr;
	std::vector<LocalLightGPU> loc_lights;
	std::vector<DirLightGPU> dir_lights;
	std::vector<ShadowViewGPU> shadow_views;
	std::vector<ShadowRequest> shadow_requests;

	ev2::BufferID light_buffer {};

	ev2::RenderTargetID shadow_target;
	ev2::TextureID shadow_atlas;

	DrawList opaque, transparent;

	ev2::GfxContext *ctx;
	
	static constexpr uint32_t shadow_res = 4096;

	SceneContext(ev2::GfxContext *ctx) : ctx(ctx), opaque(ctx), transparent(ctx) {
		shadow_target = ev2::create_render_target(ctx, shadow_res, shadow_res,
			ev2::RENDER_TARGET_CREATE_DEPTH_BIT);
		ev2::ImageID image = ev2::get_render_target_depth_image(shadow_target);
		ev2::set_image_name(ctx, image, "shadow_atlas");

		VkSamplerCreateInfo create_info = {
			.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
			.flags = 0,
			.magFilter = VK_FILTER_LINEAR,
			.minFilter = VK_FILTER_LINEAR,
			.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
			.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER,
			.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER,
			.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER,
			.mipLodBias = 0.f,
			.anisotropyEnable = false,
			.compareEnable = true,
			.compareOp = VK_COMPARE_OP_GREATER_OR_EQUAL,
			.minLod = 0.f,
			.maxLod = VK_LOD_CLAMP_NONE,
			.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK,
			.unnormalizedCoordinates = false,
		};
		shadow_atlas = ev2::create_texture(ctx, image, &create_info);
	}

	// @param res - requested texel resolution 
	uint32_t add_shadow(uint32_t num_views, LightType type) {
		uint32_t id = (uint32_t)shadow_requests.size();

		shadow_requests.push_back({
			.first_view = (uint32_t)shadow_views.size(),
			.num_views = num_views,
			.type = type,
		});

		uint32_t atlas = ev2::get_bindless_handle(ctx, shadow_atlas); 

		for (int i = 0; i < num_views; ++i)
			shadow_views.push_back(ShadowViewGPU{
				.map = atlas,
			});

		return id;
	}

	void clear_lights()
	{
		if (light_buffer.is_valid())
			ev2::destroy_buffer(ctx, light_buffer);
		light_buffer = {};

		loc_lights.clear();
		dir_lights.clear();
		shadow_views.clear();
		shadow_requests.clear();
	}

	void clear_draws()
	{
		opaque.clear();
		transparent.clear();
	}

	void clear()
	{
		clear_lights();
		clear_draws();
	}

	LightID add_light(const ev2::LocalLight &light,
		ev2::TransformID T = ev2::TRANSFORM_IDENTITY, bool has_shadow = false)
	{
		uint32_t shadow = NO_SHADOW;
		if (has_shadow) {
			shadow = add_shadow(6, LIGHT_TYPE_LOCAL);
		}

		uint32_t index = (uint32_t)loc_lights.size();
		loc_lights.emplace_back(LocalLightGPU{
			.shadow = shadow
		});

		LightID id = LightID{index, LIGHT_TYPE_LOCAL}; 
		update_light(id, light, T);

		return id;
	}

	void update_light(LightID id, const ev2::LocalLight &light,
		ev2::TransformID T = ev2::TRANSFORM_IDENTITY) {

		LocalLightGPU & l = loc_lights[id.index];

		glm::vec3 pos = glm::make_vec3(light.pos);
		glm::vec3 dir = glm::make_vec3(light.dir);

		glm::mat4 M;
		ev2::get_transform(ctx, T, glm::value_ptr(M));

		float scale = powf(glm::determinant(glm::mat3(M)), 1.f/3.f);

		uint32_t shadow = l.shadow;

		if (shadow != NO_SHADOW) {
			glm::mat4 cube[6];
			cube_faces(pos, dir, cube);

			ShadowRequest &req = shadow_requests[shadow];

			req.radius = light.radius;
			req.pos = pos;
			for (int i = 0; i < req.num_views; ++i) {
				cube[i] *= M;
				shadow_views[req.first_view + i].T = M;
			}
		}

		l = LocalLightGPU{
			.pos = glm::vec3(M * glm::vec4(glm::make_vec3(light.pos), 1.f)),
			.radius = light.radius * scale,
			.dir = glm::normalize(glm::mat3(M) * glm::make_vec3(light.dir)),
			.color = light.color,
			.shadow = shadow,
			.cone = light.cone,
			.intensity = light.intensity * scale * scale,
		};
	}

	LightID add_light(const ev2::DirLight &light,
		ev2::TransformID T = ev2::TRANSFORM_IDENTITY, bool has_shadow = false)
	{
		uint32_t shadow = NO_SHADOW;
		if (has_shadow) {
			shadow = add_shadow(1, LIGHT_TYPE_DIRECTIONAL);
		}

		uint32_t index = (uint32_t)dir_lights.size();
		dir_lights.emplace_back(DirLightGPU{
			.shadow = shadow
		});
		LightID id = LightID{index, LIGHT_TYPE_DIRECTIONAL};
		update_light(id, light, T);
		return id;
	}

	void update_light(LightID id, const ev2::DirLight &light,
		ev2::TransformID T = ev2::TRANSFORM_IDENTITY)
	{
		DirLightGPU &l = dir_lights[id.index];

		glm::mat4 M;
		ev2::get_transform(ctx, T, glm::value_ptr(M));
		glm::vec3 dir = glm::normalize(glm::mat3(M) * glm::make_vec3(light.dir)); 

		uint32_t shadow = l.shadow;
		if (shadow != NO_SHADOW) {
			float w = light.width;
			glm::mat4 camera = 
				glm::orthoRH_ZO(-w, w, -w, w, 2.f*w, 0.f) *
				glm::lookAt(-w*dir, w * dir, glm::vec3(0,0,1));

			ShadowRequest &req = shadow_requests[shadow];

			req.radius = light.width;
			shadow_views[req.first_view].T = camera;
		}

		l = DirLightGPU{
			.dir = dir,
			.color = light.color,
			.shadow = shadow,
			.intensity = light.intensity,
		};
	}

	void add_model(const ev2::ModelID model, ev2::TransformID T)
	{
		const ev2::ModelDraw *draws;
		uint32_t count;
		ev2::get_model_draws(ctx, model, &draws, &count);

		for (uint32_t i = 0; i < count; ++i) {
			add_draw(draws[i], T);
		}

		const ev2::LocalLight *loc_lights;
		uint32_t num_loc_lights;
		ev2::get_model_loc_lights(ctx, model, &loc_lights, &num_loc_lights);

		for (uint32_t i = 0; i < num_loc_lights; ++i) {
			add_light(loc_lights[i], T);
		}

		const ev2::DirLight *dir_lights;
		uint32_t num_dir_lights;

		ev2::get_model_dir_lights(ctx, model, &dir_lights, &num_dir_lights);
		for (uint32_t i = 0; i < num_dir_lights; ++i) {
			add_light(dir_lights[i], T);
		}
	}

	void add_draw(const ev2::ModelDraw &draw, ev2::TransformID T) {
		ev2::AlphaMode mode = ev2::get_material_alpha_mode(ctx, draw.material);
		switch (mode) {
			case ev2::ALPHA_MODE_MASK:
			case ev2::ALPHA_MODE_OPAQUE:
				opaque.add(draw, T);
				break;
			case ev2::ALPHA_MODE_BLEND:
				transparent.add(draw, T);
				break;
		}
	}

	void allocate_shadows(const glm::mat4 &view, const glm::mat4 &proj)
	{
		glm::vec3 center = glm::inverse(glm::mat3(view)) * glm::vec3(view[3]);

		struct HeapEntry
		{
			uint32_t id;
			float wt;
			float radius;
			uint32_t res;
			uint32_t cells;
			uint32_t num_rects;

			constexpr bool operator <(const HeapEntry &other) const {
				return wt / (float)res < other.wt / (float)other.res;
			}
		};

		const uint32_t max_tile = shadow_res / 2;
		const uint32_t min_tile = 32;
		const uint32_t cell_res = (shadow_res / min_tile);
		const uint32_t total_cells = cell_res * cell_res;
		const uint32_t max_lvl = std::bit_width(cell_res) - 1;

		std::priority_queue<HeapEntry> heap;

		uint32_t used_cells = 0;

		for (size_t i = 0; i < shadow_requests.size(); ++i) {
			const ShadowRequest &req = shadow_requests[i];
			float r = glm::length(req.pos - center);

			float wt;
			switch (req.type) {
				// Directional lights get equal weight
				case LIGHT_TYPE_DIRECTIONAL:
					wt = 1.f;
					break;
				case LIGHT_TYPE_LOCAL:
					wt = req.radius / glm::max(r, req.radius); 
					break;
			}

			heap.push(HeapEntry{
				.id = req.first_view,
				.wt = wt,
				.radius = req.radius,
				.res = min_tile,
				.cells = 1,
				.num_rects = req.num_views
			});

			used_cells += req.num_views;
		}

		struct ReqEntry
		{
			uint32_t id;
			uint32_t cells;
			uint32_t num_rects;
			float scale;

			constexpr bool operator < (const ReqEntry &other) const {
				return cells > other.cells;
			}
		};
		std::vector<ReqEntry> reqs;
		reqs.reserve(shadow_requests.size());

		while (!heap.empty()) {
			HeapEntry ent = heap.top();
			heap.pop();

			// additional space taken if res is doubled 
			uint32_t extra = 3 * ent.cells * ent.num_rects;
			if (2 * ent.res > max_tile || used_cells + extra > total_cells) {
				reqs.push_back(ReqEntry{
					.id = ent.id,
					.cells = ent.cells,
					.num_rects = ent.num_rects,
					.scale = 3 * ent.radius / ent.res,
				});
				continue;
			}

			used_cells += extra;

			ent.res *= 2;
			ent.cells *= 4;

			heap.push(ent);
		}

		std::sort(reqs.begin(), reqs.end());

		uint32_t count = 0;

		const float cell_scale = 1.f / (float)cell_res; 

		for (size_t i = 0; i < reqs.size(); ++i) {
			const ReqEntry req = reqs[i]; 

			float scale = sqrtf(req.cells);

			for (uint32_t i = 0; i < req.num_rects; ++i) {
				ShadowViewGPU &view = shadow_views[req.id + i];
				view.uv_offset = glm::vec2(morton_x(count, max_lvl), morton_y(count, max_lvl));
				view.uv_scale = glm::vec2(cell_scale * scale, cell_scale * scale);
				view.tex_scale = req.scale;
				count += req.cells;
			}
		}
	}

	void prepare_lights(const glm::mat4 &view, const glm::mat4 &proj)
	{
		allocate_shadows(view, proj);

		size_t loc_lights_size = loc_lights.size() * sizeof(LocalLightGPU);
		size_t dir_lights_size = dir_lights.size() * sizeof(DirLightGPU);
		size_t shadows_size = shadow_views.size() * sizeof(ShadowViewGPU);

		size_t light_buffer_size =
			sizeof(LightBufferGPU) + 
			loc_lights_size + 
			dir_lights_size + 
			shadows_size;


		// [ header ] | [ local lights ] | [ directional lights ] | [ shadows ]
		light_buffer = ev2::resize_buffer(ctx, light_buffer, light_buffer_size,
									ev2::BUFFER_USAGE_STORAGE_BUFFER_BIT, 16);

		VkDeviceAddress addr = ev2::get_buffer_device_address(ctx, light_buffer);

		size_t loc_lights_off = sizeof(LightBufferGPU);
		size_t dir_lights_off = loc_lights_off + loc_lights_size;
		size_t shadows_off = dir_lights_off + dir_lights_size;

		light_hdr = LightBufferGPU{
			.num_loc_lights = (uint32_t) loc_lights.size(),
			.num_dir_lights = (uint32_t) dir_lights.size(),
			.loc_lights = addr + loc_lights_off,
			.dir_lights = addr + dir_lights_off,
			.shadows = addr + shadows_off,
		};

		ev2::UploadContext uc = ev2::begin_upload(ctx, light_buffer_size, 16);
		memcpy(uc.ptr, &light_hdr, sizeof(light_hdr));
		memcpy((char*)uc.ptr + loc_lights_off, loc_lights.data(), loc_lights_size);
		memcpy((char*)uc.ptr + dir_lights_off, dir_lights.data(), dir_lights_size);
		memcpy((char*)uc.ptr + shadows_off, shadow_views.data(), shadows_size);
		ev2::commit_buffer_uploads(ctx, uc, light_buffer, ev2::BufferUpload{.size = light_buffer_size});
	}

	void prepare_draws()
	{
		opaque.prepare();
		transparent.prepare();
	}

	struct BasePushConstants
	{
		VkDeviceAddress inst;
	};

	struct ForwardShadingPushConstants
	{
		BasePushConstants base;
		VkDeviceAddress lights;
	};

	void shadow_depth_pass()
	{
		ev2::GfxPipelineID depth_pipe = ev2::load_graphics_pipeline(ctx, "core://pipeline/mesh3d_depth.yaml");

		ev2::GfxPassInfo info = {
			.target = shadow_target,
			.view = {},

			.viewport = ev2::WHOLE_IMAGE,
			.scissor = ev2::WHOLE_IMAGE,

			.clear_color = false,
			.clear_depth = true,

			.depth_clear_value = 0.f,

			.name = "shadow_pass",
		};

		struct ShadowPushConstants {
			BasePushConstants base;
			VkDeviceAddress shadow_views;
			uint32_t index;
		} pc;

		ev2::PassID pass = ev2::begin_gfx_pass(ctx, &info);
		ev2::cmd_use_buffer(pass, light_buffer, ev2::USAGE_STORAGE_READ_GRAPHICS);
		ev2::cmd_push_constant(pass, depth_pipe, offsetof(decltype(pc), shadow_views),
			sizeof(pc.shadow_views), &light_hdr.shadows);

		for (uint32_t i = 0; i < shadow_views.size(); ++i) {
			ev2::cmd_push_constant(pass, depth_pipe, offsetof(decltype(pc), index),
				sizeof(pc.index), &i);

			const ShadowViewGPU &view = shadow_views[i];

			float x = (float)shadow_res * view.uv_offset.x;
			float y = (float)shadow_res * view.uv_offset.y;
			float w = (float)shadow_res * view.uv_scale.x;
			float h = (float)shadow_res * view.uv_scale.y;

			ev2::cmd_custom(pass, [x,y,w,h](VkCommandBuffer cmds) {
				VkViewport view{
					.x = x,
					.y = y + h,
					.width = w,
					.height = -h,
					.minDepth = 0,
					.maxDepth = 1,
				};
				vkCmdSetViewport(cmds, 0, 1, &view); 
			});
			opaque.record_draws(pass, depth_pipe);
		}
		ev2::end_pass(ctx, pass);
	}

	void render(ev2::RenderTargetID target, ev2::ViewID view)
	{
		if (!opaque.ready() || !transparent.ready() || !light_buffer.is_valid()) {
			log_error("SceneContext::render called without prior prepare_draws");
			return;
		}
		
		//---------------------------------------------------------------------------
		// shadows

		shadow_depth_pass();

		//---------------------------------------------------------------------------
		// forward shading

		ev2::GfxPipelineID opaque_fwd =
			ev2::load_graphics_pipeline(ctx, "core://pipeline/mesh3d_forward.yaml");
		ev2::GfxPipelineID trans_fwd =
			ev2::load_graphics_pipeline(ctx, "core://pipeline/mesh3d_forward_transparent.yaml");

		ev2::GfxPassInfo pass_info = {
			.target = target,
			.view = view,
			.name = "forward",
		};

		ev2::PassID pass = ev2::begin_gfx_pass(ctx, &pass_info);

		assert(light_buffer.is_valid());

		ForwardShadingPushConstants pc {
			.base = {},
			.lights = ev2::get_buffer_device_address(ctx, light_buffer)
		};
		ev2::cmd_push_constant(pass, opaque_fwd,
			offsetof(ForwardShadingPushConstants, lights), 
			sizeof(ForwardShadingPushConstants::lights), 
			&pc.lights
		);
		ev2::cmd_use_buffer(pass, light_buffer, ev2::USAGE_STORAGE_READ_GRAPHICS);
		ev2::cmd_use_image(pass, 
			ev2::get_render_target_depth_image(shadow_target), ev2::USAGE_SAMPLED_GRAPHICS);

		opaque.record_draws(pass, opaque_fwd);
		transparent.record_draws(pass, trans_fwd);
		ev2::end_pass(ctx, pass); 
	}
};

struct MeshViewer
{
	ev2::GfxContext *ctx = nullptr;

	std::unique_ptr<ev2::Viewport> main_viewport;
	std::shared_ptr<ev2::MotionCamera> main_camera;

	ev2::ImageAssetID test_image;

	ev2::ModelID model = {};
	std::unique_ptr<SceneContext> scene;

	ev2::TransformID single_transform;
	std::vector<ev2::TransformID> transforms;
	std::vector<glm::quat> ang_vel;

	LightID sun;

	int instance_count = 1024;
	int ico_subdivs = 1;
	float sigma_scale = 0.1f;
	float mu_scale = 0.5f;

	float zenith_deg = 45.f;
	float azimuth_deg = 0.0f;
	uint32_t sun_color = 0xFFFFFFFF;
	float sun_intensity = 1.f;
	bool sun_moves = true;

	std::vector<std::string> mesh_paths;
	const char *selected_mesh = nullptr;

	~MeshViewer();

	int initialize(int argc, char **argv);
	int update();

	void render();
	void generate_random_objects(const ev2::ModelID model, int count);
	void generate_single_object(const ev2::ModelID model);
	int regen_mesh();
	int load_model(const char* path);
	void mesh_dropdown();
};

int MeshViewer::load_model(const char *path)
{
	char buf[2048];
	if (ev2::virtualize_path(ctx, path, buf, sizeof(buf)) != ev2::SUCCESS)
		return -1;

	// Acquire before releasing, so a failure keeps the current model and anything
	// shared by both stays loaded.
	ev2::ModelID new_model = ev2::acquire_model(ctx, buf);
	if (!new_model.is_valid())
		return -1;

	if (model.is_valid())
		ev2::release_model(ctx, model);

	model = new_model;
	return 0;

	/*
	if (!path) {
		ev2::MeshID mesh = ico_mesh(ctx, ico_subdivs);
		ev2::TextureID tex = ev2::create_texture(ctx, 
			ev2::get_image_resource(ctx, test_image), ev2::FILTER_BILINEAR);
		ev2::MaterialInfo info = {
			.base_color_tex = tex,
		};
		ev2::MaterialID material = ev2::create_material(ctx, &info); 

		model.reset(new Model{
			.draws = {
				ModelDraw{
					.mesh = mesh,
					.transform = ev2::TRANSFORM_IDENTITY,
					.material = material,
				},
			},
			.meshes = {
				mesh
			},
			.textures = {
				tex
			},
			.materials = {
				material
			},
		});

		return 0;
	}

	cgltf_options opts{};
	cgltf_data *data = nullptr;

	int status = 0;

	if (cgltf_parse_file(&opts, path, &data) != cgltf_result_success)
		goto failure;
	if (cgltf_load_buffers(&opts, data, path) != cgltf_result_success)
		goto failure;
	if (cgltf_validate(data) != cgltf_result_success)
		goto failure;

	model.reset(load_gltf(ctx, data, path));

	if (!model)
		goto failure;

cleanup:
	if (data)
		cgltf_free(data);

	return status;
failure:
	log_error("Failed to load model: %s", path);
	status = -1;
	goto cleanup;
	*/
}

int MeshViewer::regen_mesh()
{
	int status = load_model(selected_mesh);
	if (status < 0)
		return status;
	return status;
}

int MeshViewer::initialize(int argc, char **argv)
{
	ctx = ev2::editor::ctx();

	std::string mesh_path;

	for (int i = 1; i < argc; ++i) {
		if (!strcmp(argv[i], "-m") && i + 1 < argc) {
			mesh_path = argv[i + 1];	
			log_info("Mesh path: %s", mesh_path.c_str());
			break;
		}
	}

	if (fs::is_regular_file(mesh_path) && mesh_path.ends_with(".gltf")) {
		mesh_paths.emplace_back(mesh_path);
	}

	if (fs::is_directory(mesh_path)) {
		ev2::add_mount(ctx, "mesh_viewer", mesh_path.c_str());
		for (const fs::path &path : fs::recursive_directory_iterator(mesh_path)) {
			if (path.extension() == ".gltf") {
				mesh_paths.emplace_back(path.string());
			}
		}
		std::sort(mesh_paths.begin(), mesh_paths.end());
	}

	if (!mesh_paths.empty()) {
		selected_mesh = mesh_paths[0].c_str();
	} else {
		log_warn("No meshes passed");
		return -1;
	}

	single_transform = ev2::create_transform(ctx, nullptr);

	scene.reset(new SceneContext(ctx));
	main_camera = std::make_shared<ev2::MotionCamera>(
		glm::dvec3(0,0,0), glm::dvec3(1,1,1), glm::dvec3(0,0,1));
	main_camera->speed = 5;
	
	main_viewport.reset(
		new ev2::Viewport("Viewport", 0, 0, 800, 800,
		ev2::RENDER_TARGET_CREATE_DEPTH_BIT | ev2::RENDER_TARGET_CREATE_COLOR_BIT
	));
	main_viewport->set_closable(false);
	main_viewport->set_camera(main_camera);

	test_image = ev2::acquire_image_asset(ctx, "core://image/catof.jpg");

	int status = regen_mesh();
	if (status < 0)
		return status;

	generate_single_object(model);

	return ev2::SUCCESS;
}

float urandf()
{
	return (float)(rand() + 1.f)/(float)(RAND_MAX + 1.f);
}

glm::vec3 randvec()
{
	return glm::vec3(
		1.f - 2.f * urandf(),
		1.f - 2.f * urandf(),
		1.f - 2.f * urandf()
	);
}

float abs_gaussianf(float mu, float sigma)
{

    float u = urandf();
    float r  = sqrtf(-2.0 * logf(u));
    return mu + sigma * r;
}

glm::mat3 random_frame()
{
	glm::vec3 e1 = glm::normalize(randvec());
	glm::vec3 e2 = randvec();
	e2 = glm::normalize(e2 - glm::dot(e1, e2) * e1);
	glm::vec3 e3 = glm::cross(e1, e2);
	return glm::mat3(e1, e2, e3);
}

void MeshViewer::generate_single_object(const ev2::ModelID model)
{
	const float r = ev2::get_model_radius(ctx, model);
	scene->clear();
	glm::mat4 T = glm::mat4(10.f/r);
	ev2::update_transform(ctx, single_transform, glm::value_ptr(T));
	scene->add_model(model, single_transform);

	sun = scene->add_light(ev2::DirLight{
		.dir = {0,0,1},
		.color = 0xFFFFFFFF,
		.intensity = 1.f,
		.width = 10.f,
	}, ev2::TRANSFORM_IDENTITY, true);
	scene->prepare_draws();
}

void MeshViewer::generate_random_objects(const ev2::ModelID model, int count)
{
	for (ev2::TransformID transform : transforms)
		ev2::destroy_transform(ctx, transform);

	srand(10);

	const float r = ev2::get_model_radius(ctx, model);

	scene->clear();
	ang_vel.resize(count, glm::quat(1.f,0,0,0));
	transforms.resize(count);
	for (int i = 0; i < count; ++i) {
		glm::vec3 c = randvec(); 
		float scale = abs_gaussianf(mu_scale, sigma_scale) / r;
		glm::mat3 T = scale*random_frame();

		glm::mat4 M = glm::mat4(T);
		M[3] = glm::vec4(10.f * randvec(),1);

		transforms[i] = ev2::create_transform(ctx, glm::value_ptr(M));
		scene->add_model(model, transforms[i]);

	}
	scene->prepare_draws();
}

void MeshViewer::render()
{
	scene->render(main_viewport->get_target(), main_viewport->get_view());
}

// "<parent dir>/<file>", since many models are just called scene.gltf
static std::string mesh_label(const char *path)
{
	const fs::path p(path);
	return (p.parent_path().filename() / p.filename()).string();
}

void MeshViewer::mesh_dropdown()
{
	if (!ImGui::BeginCombo("Mesh", mesh_label(selected_mesh).c_str()))
		return;

	for (const std::string &path : mesh_paths) {
		const bool selected = path.c_str() == selected_mesh;

		ImGui::PushID(path.c_str());
		if (ImGui::Selectable(mesh_label(path.c_str()).c_str(), selected) && !selected) {
			if (load_model(path.c_str()) == 0) {
				selected_mesh = path.c_str();
				// Rebuild the draws, which still refer to the old model
				generate_single_object(model);
			} else {
				log_error("Failed to load %s", path.c_str());
			}
		}
		if (selected)
			ImGui::SetItemDefaultFocus();
		ImGui::PopID();
	}

	ImGui::EndCombo();
}

int MeshViewer::update()
{
	int result = ev2::SUCCESS;
	if (result = main_viewport->update(nullptr); result != ev2::SUCCESS)
		return result;

	ImGui::Begin("Editor");
	mesh_dropdown();
	if (ImGui::SliderInt("Instances", &instance_count, 1, 1000000)) {
		generate_random_objects(model, instance_count);
	}
	if (ImGui::SliderInt("Subdivisions", &ico_subdivs, 1, 8)) {
		ico_subdivs = glm::clamp(ico_subdivs, 1, 8);
		result = regen_mesh();
		if (result < ev2::SUCCESS)
			return result;
		generate_random_objects(model, instance_count);
	}
	if (ImGui::SliderFloat("sigma_scale", &sigma_scale, 0, 1)) {
		generate_random_objects(model, instance_count);
	}

	if (ImGui::SliderFloat("mu_scale", &mu_scale, 0, 2)) {
		generate_random_objects(model, instance_count);
	}

	if (ImGui::SliderFloat("azimuth", &azimuth_deg, 0, 260)) {
	}

	if (ImGui::SliderFloat("zenith", &zenith_deg, 0, 89)) {
	}

	ImVec4 col = ImGui::ColorConvertU32ToFloat4(sun_color);
	if (ImGui::ColorPicker4("sun color", &col.x, ImGuiColorEditFlags_NoAlpha)) {
		sun_color = ImGui::ColorConvertFloat4ToU32(col);
	}
	ImGui::SliderFloat("sun intensity", &sun_intensity, 0, 2.f);

	if (ImGui::Button("Render single object")) {
		generate_single_object(model);
	}

	ImGui::Checkbox("Sun moves", &sun_moves);

	ImGui::End();

	for (size_t idx = 0; idx < transforms.size(); ++idx) {
		glm::mat4 T;
		ev2::get_transform(ctx, transforms[idx], glm::value_ptr(T));

		glm::mat4 X = T * glm::mat4_cast(ang_vel[idx]);
		ev2::update_transform(ctx, transforms[idx], glm::value_ptr(X));

		glm::vec3 axis = glm::normalize(glm::vec3(1) - 2.f * glm::vec3(urandf(), urandf(), urandf()));
		glm::quat q = glm::rotate(ang_vel[idx], 0.004f, axis);

		ang_vel[idx] = glm::slerp(glm::quat(1.f,0.f,0.f,0.f), q, 0.99f);
	}
	
	double az = PIf * azimuth_deg / 180.f + 0.05*ev2::get_current_time(ctx) * (float)sun_moves;
	double zn = PIf * zenith_deg / 180.f;

	scene->update_light(sun, ev2::DirLight{
		.dir = {
			-cosf(zn) * cosf(az), 
			-cosf(zn) * sinf(az), 
			-sinf(zn)
		},
		.color = sun_color,
		.intensity = sun_intensity,
		.width = 10.f,
	});

	glm::ivec2 res = main_viewport->get_size();

	scene->prepare_lights(main_camera->view(), main_camera->proj(res));
	render();

	return ev2::SUCCESS;
}

MeshViewer::~MeshViewer()
{
	if (model.is_valid())
		ev2::release_model(ctx, model);
	if (test_image.is_valid())
		ev2::release_image_asset(ctx, test_image);
}

int main(int argc, char *argv[])
{
	std::unique_ptr<MeshViewer> app (new MeshViewer{});

	int result = ev2::editor::init(argc, argv, "Audio Visualization", 1200, 800);
	if (result < ev2::SUCCESS)
		return result;

	add_project_mounts(ev2::editor::ctx());

	if (app->initialize(argc, argv) != ev2::SUCCESS)
		return EXIT_FAILURE;

	int status;

	for (;;)
	{
		status = ev2::editor::begin_frame();
		if (status != ev2::SUCCESS)
			break;

		status = app->update();
		if (status != ev2::SUCCESS)
			break;

		status = ev2::editor::end_frame();
		if (status != ev2::SUCCESS)
			break;
	}

	app.reset(nullptr);
	ev2::editor::shutdown();

	return status < 0 ? status : 0;
}
