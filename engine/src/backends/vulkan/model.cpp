#include "ev2/core.h"
#include "context.h"
#include "model.h"

#include "cgltf.h"

#include <cfloat>
#include <glm/gtc/packing.hpp>
#include <glm/packing.hpp>
#include <glm/exponential.hpp>

#include <cassert>
#include <numeric>

namespace ev2 {

template<typename VtxType, int Dim>
constexpr void quantize_float_16u(
	void *out, uint16_t (VtxType:: *attr)[Dim], size_t count,
	const float *data, const float scale[Dim], const float offset[Dim])
{
	VtxType *dst = reinterpret_cast<VtxType*>(out);
	for (size_t i = 0; i < count; ++i) {
		// TODO: This probably won't auto vectorize (not that it matters really),
		// but would be interesting to see if this can vectorize well
		for (unsigned j = 0; j < Dim; ++j)
			(dst[i].*attr)[j] = glm::packUnorm1x16((data[Dim * i + j] - offset[j]) / scale[j]);
	}
}

template<typename VtxType, int Dim>
constexpr void quantize_float_16s(
	void *out, int16_t (VtxType:: *attr)[Dim], size_t count,
	const float *data, const float scale[Dim], const float offset[Dim])
{
	VtxType *dst = reinterpret_cast<VtxType*>(out);
	for (size_t i = 0; i < count; ++i) {
		// TODO: This probably won't auto vectorize (not that it matters really),
		// but would be interesting to see if this can vectorize well
		for (unsigned j = 0; j < Dim; ++j)
			(dst[i].*attr)[j] = glm::packSnorm1x16((data[Dim * i + j] - offset[j]) / scale[j]);
	}
}

template<typename VtxType, int Dim>
constexpr void write_floats(
	void *out, float (VtxType:: *attr)[Dim], size_t count,
	const float *data, const float scale[Dim], const float offset[Dim])
{
	VtxType *dst = reinterpret_cast<VtxType*>(out);
	for (size_t i = 0; i < count; ++i) {
		for (unsigned j = 0; j < Dim; ++j)
			(dst[i].*attr)[j] = (data[Dim * i + j] - offset[j]) / scale[j];
	}
}

// @brief For the given data, compute the 'Dim'-dimensional
// offset and scales so that (x - offset)/scale is in [0,1] for each component
template<int Dim, float MinScale = 1e-5f>
constexpr void get_offset_scale(const float *data, size_t count, float offset[Dim], float scale[Dim]) 
{
	float min[Dim], max[Dim];
	std::fill_n(min, Dim, FLT_MAX);
	std::fill_n(max, Dim, -FLT_MAX);

	for (size_t i = 0; i < count; ++i) {
		for (int j = 0; j < Dim; ++j) {
	  		float x = data[Dim * i + j];
			min[j] = std::min(min[j], x);
			max[j] = std::max(max[j], x);
		}
	}

	for (int j = 0; j < Dim; ++j) {
		offset[j] = min[j];
		scale[j] = std::max(max[j] - min[j], MinScale);
	}
}

struct MeshLoader
{
	const cgltf_primitive *prim = nullptr;
	ev2::VertexFormat format;

	size_t nverts;

	glm::vec3 uv_scale{1}, uv_offset{0};
	glm::vec3 pos_scale{1}, pos_offset{0};
	std::vector<float> buf;

	std::unique_ptr<void, decltype(&free)> vert_data {nullptr, free};
	std::vector<uint32_t> indices;

	int intialize(const cgltf_primitive *in_prim, ev2::VertexFormat in_format)
	{
		if (!in_prim || in_prim->type != cgltf_primitive_type_triangles)
			return ev2::ELOAD_FAILED;

		const cgltf_accessor *pos = cgltf_find_accessor(in_prim, cgltf_attribute_type_position, 0);

		if (!pos)
			return ev2::ELOAD_FAILED;

		prim = in_prim;
		format = in_format;
		nverts = pos->count;
		vert_data.reset(calloc(nverts, ev2::get_vtx_type_size(format)));

		buf.resize(nverts * 3);

		return 0;
	}

	int load_position() {
		assert(prim && vert_data && buf.data());

		const cgltf_accessor *pos = cgltf_find_accessor(prim, cgltf_attribute_type_position, 0);

		if (!pos)
			return ev2::ELOAD_FAILED;

		cgltf_accessor_unpack_floats(pos, buf.data(), nverts * 3);

		get_offset_scale<3>(buf.data(), nverts, 
			glm::value_ptr(pos_offset), glm::value_ptr(pos_scale));

		const glm::vec3 offset = pos_offset;
		const glm::vec3 scale = pos_scale;

		switch (format) {
			case ev2::VERTEX_FORMAT_PN32F:
				write_floats(vert_data.get(), &ev2::VertexPN32f::position, nverts,
					buf.data(), glm::value_ptr(scale), glm::value_ptr(offset));
				break;
			case ev2::VERTEX_FORMAT_PNUV32F:
				write_floats(vert_data.get(), &ev2::VertexPNUV32f::position, nverts,
					buf.data(), glm::value_ptr(scale), glm::value_ptr(offset));
				break;
			case ev2::VERTEX_FORMAT_PN16:
				quantize_float_16u(vert_data.get(), &ev2::VertexPN16::position, nverts,
					buf.data(), glm::value_ptr(scale), glm::value_ptr(offset));
				break;
			case ev2::VERTEX_FORMAT_PNUV16:
				quantize_float_16u(vert_data.get(), &ev2::VertexPNUV16::position, nverts, 
					buf.data(), glm::value_ptr(scale), glm::value_ptr(offset));
				break;
			default:
				break;
		}

		return 0;
	}

	int load_uvs() {
		assert(prim && vert_data && buf.data());

		if (format == ev2::VERTEX_FORMAT_PN16 || format == ev2::VERTEX_FORMAT_PN32F)
			return ev2::SUCCESS;

		const cgltf_accessor *uv = cgltf_find_accessor(prim, cgltf_attribute_type_texcoord, 0);
 		
		if (!uv)
			return ev2::SUCCESS;

		cgltf_accessor_unpack_floats(uv, buf.data(), nverts * 2);

		get_offset_scale<2>(buf.data(), nverts, 
			glm::value_ptr(uv_offset), glm::value_ptr(uv_scale));

		const glm::vec2 offset = uv_offset;
		const glm::vec2 scale = uv_scale;

		switch (format) {
			case ev2::VERTEX_FORMAT_PNUV32F:
				write_floats(vert_data.get(), &ev2::VertexPNUV32f::uv, nverts,
					buf.data(), glm::value_ptr(scale), glm::value_ptr(offset));
				break;
			case ev2::VERTEX_FORMAT_PNUV16:
				quantize_float_16u(vert_data.get(), &ev2::VertexPNUV16::uv, nverts, 
					buf.data(), glm::value_ptr(scale), glm::value_ptr(offset));
				break;
			case ev2::VERTEX_FORMAT_PN16:
			case ev2::VERTEX_FORMAT_PN32F:
			default:
				break;
		}

		return 0;
	}

	int load_normals() {
		assert(prim && vert_data && buf.data());

		const cgltf_accessor *nrm = cgltf_find_accessor(prim, cgltf_attribute_type_normal, 0);

		if (!nrm)
			return ev2::SUCCESS;

		cgltf_accessor_unpack_floats(nrm, buf.data(), nverts * 3);

		glm::vec3 offset = glm::vec3(0,0,0);
		glm::vec3 scale = glm::vec3(1,1,1);

		switch (format) {
			case ev2::VERTEX_FORMAT_PN32F:
				write_floats(vert_data.get(), &ev2::VertexPN32f::normal, nverts,
					buf.data(), glm::value_ptr(scale), glm::value_ptr(offset));
				break;
			case ev2::VERTEX_FORMAT_PNUV32F:
				write_floats(vert_data.get(), &ev2::VertexPNUV32f::normal, nverts,
					buf.data(), glm::value_ptr(scale), glm::value_ptr(offset));
				break;
			case ev2::VERTEX_FORMAT_PN16:
				quantize_float_16s(vert_data.get(), &ev2::VertexPN16::normal, nverts,
					buf.data(), glm::value_ptr(scale), glm::value_ptr(offset));
				break;
			case ev2::VERTEX_FORMAT_PNUV16:
				quantize_float_16s(vert_data.get(), &ev2::VertexPNUV16::normal, nverts, 
					buf.data(), glm::value_ptr(scale), glm::value_ptr(offset));
				break;
			default:
				break;
		}

		return 0;

	}

	int finalize(ev2::MeshGeometry *out)
	{
		buf = std::vector<float>();

		size_t nindex = prim->indices ? prim->indices->count : nverts;
		indices.resize(nindex);

		if (prim->indices) {
			cgltf_accessor_unpack_indices(prim->indices, indices.data(), sizeof(uint32_t), nindex);
		} else {
			std::iota(indices.begin(), indices.end(), 0);
		}

		*out = ev2::MeshGeometry{
			.vtx_format = format,
			.vtx_count = (uint32_t)nverts,
			.vtx_data = vert_data.get(),
			.idx_type = ev2::INDEX_TYPE_UINT32,
			.idx_count = (uint32_t)nindex,
			.idx_data = indices.data(),
		};

		memcpy(out->pos_extent, glm::value_ptr(pos_scale), sizeof(out->pos_extent));
		memcpy(out->pos_offset, glm::value_ptr(pos_offset), sizeof(out->pos_offset));

		memcpy(out->uv_scale, glm::value_ptr(uv_scale), sizeof(out->uv_scale));
		memcpy(out->uv_offset, glm::value_ptr(uv_offset), sizeof(out->uv_offset));

		return 0;
	}


	ev2::MeshID load(ev2::GfxContext *ctx, const cgltf_primitive *prim, ev2::VertexFormat format)
	{
		int status = intialize(prim, format);
		if (status < ev2::SUCCESS)
			return {};

		status = load_position();
		if (status < ev2::SUCCESS)
			return {};

		status = load_normals();
		if (status < ev2::SUCCESS)
			return {};

		status = load_uvs();
		if (status < ev2::SUCCESS)
			return {};

		ev2::MeshGeometry geom;

		status = finalize(&geom);
		if (status < ev2::SUCCESS)
			return {};

		return ev2::create_mesh(ctx, &geom);
	}
};

static ev2::MeshID load_primitive(ev2::GfxContext *ctx, const cgltf_primitive *prim)
{
	MeshLoader loader;
	return loader.load(ctx, prim, ev2::VERTEX_FORMAT_PNUV16);
}

static VkFilter gltf_to_vk_filter(cgltf_filter_type f)
{
	switch (f) {
		case cgltf_filter_type_nearest:
		case cgltf_filter_type_nearest_mipmap_nearest:
		case cgltf_filter_type_nearest_mipmap_linear:
			return VK_FILTER_NEAREST;
		default:
			return VK_FILTER_LINEAR;
	}
}

static VkSamplerMipmapMode gltf_to_vk_mipmap_mode(cgltf_filter_type min_filter)
{
	switch (min_filter) {
		case cgltf_filter_type_nearest_mipmap_nearest:
		case cgltf_filter_type_linear_mipmap_nearest:
			return VK_SAMPLER_MIPMAP_MODE_NEAREST;
		default:
			return VK_SAMPLER_MIPMAP_MODE_LINEAR;
	}
}

static VkSamplerAddressMode gltf_to_vk_address_mode(cgltf_wrap_mode w)
{
	switch (w) {
		case cgltf_wrap_mode_clamp_to_edge:
			return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
		case cgltf_wrap_mode_mirrored_repeat:
			return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
		default: // repeat by default
			return VK_SAMPLER_ADDRESS_MODE_REPEAT;
	}
}

struct GeomKey {
        const cgltf_accessor *pos, *nrm, *uv0, *idx;
        cgltf_primitive_type type;
        bool operator==(const GeomKey&) const = default;
};
struct GeomKeyHash {
        size_t operator()(const GeomKey &k) const {
                size_t h = std::hash<const void*>{}(k.pos);
                for (const void *p : {(const void*)k.nrm, (const void*)k.uv0, (const void*)k.idx})
                        h = h * 31 + std::hash<const void*>{}(p);
                return h * 31 + k.type;
        }
};

static ev2::AlphaMode cgltf_to_ev2_alpha_mode(cgltf_alpha_mode mode)
{
	return (ev2::AlphaMode)mode;
}

struct ModelLoadContext
{
	ev2::GfxContext *gfx;
	Model *model;
	std::unordered_map<GeomKey, ev2::MeshID, GeomKeyHash> mesh_map;
	std::unordered_map<const cgltf_texture *, ev2::TextureID> tex_map;
	std::unordered_map<const cgltf_image *, ev2::ImageID> img_map;
	std::unordered_map<const cgltf_material *, ev2::MaterialID> material_map;

	std::string gltf_dir;

	float max_radius = 0.f;

	ModelLoadContext(Model *in_model, ev2::GfxContext *in_gfx, const std::string_view in_gltf_dir) :
		gfx(in_gfx), model(in_model), gltf_dir(in_gltf_dir)
	{
	}

	ev2::MeshID get_mesh(const cgltf_primitive *prim)
	{
		GeomKey key = {
				cgltf_find_accessor(prim, cgltf_attribute_type_position, 0),
				cgltf_find_accessor(prim, cgltf_attribute_type_normal, 0),
				cgltf_find_accessor(prim, cgltf_attribute_type_texcoord, 0),
				prim->indices,
				prim->type,
		};

		auto it = mesh_map.find(key);
		if (it == mesh_map.end()) {
			ev2::MeshID mesh = load_primitive(gfx, prim);
			if (mesh.is_valid()) {
				it = mesh_map.emplace(key, mesh).first;
			} else {
				return {};
			}
			model->meshes.emplace_back(it->second);
		}		
		return it->second;
	}

	ev2::ImageID get_image(const cgltf_image *img)
	{
		auto it = img_map.find(img);
		if (it != img_map.end())
			return it->second;

		//int w, h, c;
		//stbi_uc *rgba = nullptr;

		ev2::ImageID image;

		if (img && img->buffer_view) {
			log_fatal("Unimlplemented: Will need to also generate mips here");
			//rgba = stbi_load_from_memory(cgltf_buffer_view_data(img->buffer_view), 
			//	img->buffer_view->size, &w, &h, &c, STBI_rgb_alpha);
		} else if (img && img->uri && strncmp(img->uri, "data:", 5) != 0) {
			// URIs are relative to the .gltf and percent-encoded (e.g. %20)
			std::string uri = img->uri;
			uri.resize(cgltf_decode_uri(uri.data()));
			std::string path = pathcat(gltf_dir, uri);

			ev2::ImageAssetID file = ev2::acquire_image_asset(gfx, path.c_str());
			image = get_image_resource(gfx, file);

			model->image_assets.push_back(file);
		}

		//if (!rgba)
		//	return {};

		//size_t nbytes = (size_t)w * h * 4;

		//ev2::ImageID image = ev2::create_image(gfx, w, h, 1, 
		//	ev2::IMAGE_FORMAT_RGBA8, ev2::IMAGE_USAGE_SAMPLED_BIT);
		//ev2::UploadContext uc = ev2::begin_upload(gfx, nbytes, alignof(uint32_t));
		//memcpy(uc.ptr, rgba, nbytes);
		//ev2::ImageUpload up = {
		//	.w = (uint32_t)w,
		//	.h = (uint32_t)h,
		//};
		//ev2::commit_image_uploads(gfx, uc, image, &up, 1);
		//free(rgba);

		img_map.emplace(img, image);

		return image;
	}

	ev2::TextureID load_texture(const cgltf_texture *tex)
	{
		if (!tex)
			return {};

		ev2::ImageID image = get_image(tex->image);
		if (!image.is_valid())
			return {};

		auto it = tex_map.find(tex);
		if (it != tex_map.end())
			return it->second;

		const cgltf_image *img = tex->image;
		cgltf_sampler default_sampler = {
			.mag_filter = cgltf_filter_type_undefined,
			.min_filter = cgltf_filter_type_undefined,
			.wrap_s = cgltf_wrap_mode_repeat,
			.wrap_t = cgltf_wrap_mode_repeat,
		};
		const cgltf_sampler *s = tex->sampler ? tex->sampler : &default_sampler;

		VkSamplerCreateInfo sampler_info = {
			.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
			.flags = 0,
			.magFilter = gltf_to_vk_filter(s->mag_filter),
			.minFilter = gltf_to_vk_filter(s->min_filter),
			.mipmapMode = gltf_to_vk_mipmap_mode(s->min_filter),
			.addressModeU = gltf_to_vk_address_mode(s->wrap_s),
			.addressModeV = gltf_to_vk_address_mode(s->wrap_t),
			.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT,
			.mipLodBias = 0.f,
			.anisotropyEnable = VK_FALSE,
			.maxAnisotropy = 1.f,
			.compareEnable = VK_FALSE,
			.compareOp = VK_COMPARE_OP_NEVER,
			.minLod = 0.f,
			.maxLod = VK_LOD_CLAMP_NONE,
			.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK,
			.unnormalizedCoordinates = VK_FALSE,
		};

		ev2::TextureID texture = ev2::create_texture(gfx, image, &sampler_info);

		tex_map.emplace(tex, texture);
		model->textures.push_back(texture);

		return texture;
	}

	ev2::MaterialID get_material(const cgltf_primitive *prim)
	{
		ev2::MaterialInfo info{};

		const cgltf_material *mat = prim->material;

		if (!mat)
			return {};

		auto it = material_map.find(mat);
		
		if (it != material_map.end())
			return it->second;

		info.alpha_mode = cgltf_to_ev2_alpha_mode(mat->alpha_mode);

		info.normal_tex = load_texture(mat->normal_texture.texture); 

		memcpy(info.emissive_factor, mat->emissive_factor, sizeof(info.emissive_factor));
		info.emissive_tex = load_texture(mat->emissive_texture.texture);

		if (mat->has_emissive_strength) {
			for (float &x : info.emissive_factor)
				x *= mat->emissive_strength.emissive_strength;
		}

		const cgltf_pbr_metallic_roughness &pbr = mat->pbr_metallic_roughness; 
		if (mat->has_pbr_metallic_roughness) {
			memcpy(info.base_color_factor, pbr.base_color_factor, sizeof(info.base_color_factor));
			info.base_color_tex = load_texture(pbr.base_color_texture.texture); 
			info.metallic_roughness_tex = load_texture(pbr.metallic_roughness_texture.texture); 
			info.metallic_factor = pbr.metallic_factor;
			info.roughness_factor = pbr.roughness_factor;
		}

		ev2::MaterialID material = ev2::create_material(gfx, &info); 

		material_map.emplace(mat, material);
		model->materials.push_back(material);

		return material;
	}

	// @param M the node's transform, for measuring the model's size
	ev2::Result load_mesh(const cgltf_mesh *mesh, ev2::TransformID transform, const glm::mat4 &M) {
		for (size_t i = 0; i < mesh->primitives_count; ++i) {
			const cgltf_primitive *prim = &mesh->primitives[i];

			const cgltf_accessor *pos = cgltf_find_accessor(prim, cgltf_attribute_type_position, 0);
			if (pos && pos->has_min && pos->has_max) {
				glm::vec3 lo = glm::make_vec3(pos->min), hi = glm::make_vec3(pos->max);
				for (int c = 0; c < 8; ++c) {
					glm::vec3 corner(c & 1 ? hi.x : lo.x, c & 2 ? hi.y : lo.y, c & 4 ? hi.z : lo.z);
					max_radius = std::max(max_radius, glm::length(glm::vec3(M * glm::vec4(corner, 1.f))));
				}
			}

			ev2::MeshID mesh_id = get_mesh(prim);
			if (!mesh_id.is_valid())
				return ev2::ELOAD_FAILED;

			ev2::MaterialID material = get_material(prim);

			if (!material.is_valid())
				return ev2::ELOAD_FAILED;

			model->draws.emplace_back(ModelDraw{
				.mesh = mesh_id,
				.transform = transform,
				.material = material
			});
		}

		return ev2::SUCCESS;
	}

	ev2::Result load_gltf_node(const cgltf_node *node, const glm::mat4 &T)
	{
		ev2::Result result = ev2::SUCCESS;

		glm::mat4 M;
		cgltf_node_transform_local(node, glm::value_ptr(M));

		M = T * M;

		if (node->mesh) {
			ev2::TransformID transform = ev2::create_transform(gfx, glm::value_ptr(M));
			model->transforms.emplace_back(transform);
			result = load_mesh(node->mesh, transform, M);
			if (result != ev2::SUCCESS)
				return result;
		}

		if (node->light) {
			cgltf_light &light = *node->light;

			glm::vec4 rgba = {light.color[0], light.color[1], light.color[2], 1.f};
			glm::vec3 dir = -glm::normalize(glm::vec3(M[2]));
			glm::vec3 pos = glm::vec3(M[3]);

			switch (light.type) {
				case cgltf_light_type_directional:
					model->dir_lights.emplace_back(ev2::DirLight{
						.dir = {dir[0], dir[1], dir[2]},
						.color = glm::packUnorm4x8(rgba),
						.intensity = light.intensity,
						.width = light.range,
					});
					break;
				case cgltf_light_type_point:
					model->loc_lights.emplace_back(ev2::LocalLight{
						.pos = {pos[0], pos[1], pos[2]},
						.dir = {dir[0], dir[1], dir[2]},
						.color = glm::packUnorm4x8(rgba),
						.intensity = light.intensity,
						.radius = light.range,
					});
					break;
				case cgltf_light_type_spot:
					model->loc_lights.emplace_back(ev2::LocalLight{
						.pos = {pos[0], pos[1], pos[2]},
						.dir = {dir[0], dir[1], dir[2]},
						.color = glm::packUnorm4x8(rgba),
						.cone = cosf(light.spot_outer_cone_angle),
						.intensity = light.intensity,
						.radius = light.range,
					});
					break;
				case cgltf_light_type_invalid:
				case cgltf_light_type_max_enum:
				default:
					break;
			}
		}

		for (size_t i = 0; i < node->children_count && result == ev2::SUCCESS; ++i) {
			result = load_gltf_node(node->children[i], M);
			if (result != ev2::SUCCESS)
				return result;
		}
		return result;
	}
};

static void model_destroy_callback(ev2::GfxContext *ctx, void* usr)
{
	Model *model = (Model*)usr;

	if (!model)
		return;

	// The order is important. Delete things before the things they reference.
	for (ev2::MaterialID material : model->materials)
		if (material.is_valid())
			ev2::destroy_material(ctx, material);

	for (ev2::TextureID texture : model->textures)
		if (texture.is_valid())
			ev2::destroy_texture(ctx, texture);

	for (ev2::ImageID image : model->images)
		if (image.is_valid())
			ev2::destroy_image(ctx, image);

	for (ev2::ImageAssetID asset : model->image_assets)
		if (asset.is_valid())
			ev2::release_image_asset(ctx, asset);

	for (ev2::MeshID mesh : model->meshes)
		if (mesh.is_valid())
			ev2::destroy_mesh(ctx, mesh);

	for (ev2::TransformID transform : model->transforms)
		if (transform.is_valid())
			ev2::destroy_transform(ctx, transform);

	delete model;
}

static Model *load_gltf(ev2::GfxContext *ctx, const cgltf_data *data, const std::string_view path)
{
	const cgltf_scene *scene = data->scenes ? 
		&data->scenes[0] : data->scene;

	Model *model = new Model{};

	// The asset path is the .gltf file, but the loader needs the parent dir. Keep the
	// trailing '/' so a file at the root of a mount still gives "mount://".
	ModelLoadContext loader(model, ctx, path.substr(0, path.find_last_of('/') + 1));

	// rotation so that y-up -> z-up
	const glm::mat4 T_base = glm::mat4(
		glm::vec4(1, 0, 0, 0),
		glm::vec4(0, 0, 1, 0),
		glm::vec4(0,-1, 0, 0),
		glm::vec4(0, 0, 0, 1)
	);

	ev2::Result result = ev2::SUCCESS;

	if (scene) {
		for (cgltf_size i = 0; i < scene->nodes_count; ++i) {
			result = loader.load_gltf_node(scene->nodes[i], T_base);
			if (result < ev2::SUCCESS)
				goto failure;
		}
	} else if (data->nodes_count) {
		for (cgltf_size i = 0; i < data->nodes_count; ++i) {
			const cgltf_node &node = data->nodes[i];
			if (!node.parent) {
				result = loader.load_gltf_node(&node, T_base);
				if (result < ev2::SUCCESS)
					goto failure;
			}
		}
	} else {
		ev2::TransformID transform = model->transforms.emplace_back(
			ev2::create_transform(ctx, glm::value_ptr(T_base)));
		for (cgltf_size i = 0; i < data->meshes_count; ++i) {
			result = loader.load_mesh(&data->meshes[i], transform, T_base);
			if (result < ev2::SUCCESS)
				goto failure;
		}
	}

	if (loader.max_radius > 0.f)
		model->radius = loader.max_radius;

	return model;
failure:
	model_destroy_callback(ctx, model);
	return nullptr;
}

//------------------------------------------------------------------------------
// Loading interface

static ev2::Result model_create_callback(ev2::GfxContext *ctx, ev2::Model **pp_model, const char *path)
{
	const VfsMount *mnt = ctx->vfs->find_mount(path);

	if (!mnt)
		return ev2::EBAD_PATH;

	const std::string sys_path = mnt->resolve_sys_path(path);

	cgltf_options opts{};
	cgltf_data *data = nullptr;
	ev2::Model *model = nullptr;

	if (cgltf_parse_file(&opts, sys_path.c_str(), &data) == cgltf_result_success &&
		cgltf_load_buffers(&opts, data, sys_path.c_str()) == cgltf_result_success &&
		cgltf_validate(data) == cgltf_result_success
	) {
		model = load_gltf(ctx, data, path);
	}

	if (data)
		cgltf_free(data);

	if (!model)
		return set_error(ev2::ELOAD_FAILED, "Failed to load model: %s", path);

	*pp_model = model;

	return ev2::SUCCESS;
}

static ev2::Result model_reload_callback(ev2::GfxContext *ctx, void** usr, const char *path)
{
	ev2::Model *new_model = nullptr;
	ev2::Result res = model_create_callback(ctx, &new_model, path);

	if (res != ev2::SUCCESS)
		return res;

	model_destroy_callback(ctx, *usr);
	*usr = new_model;

	return res;
}

ModelID acquire_model(GfxContext *ctx, const char *path)
{

	static AssetVTable vtbl = {
		.reload = model_reload_callback,
		.destroy = model_destroy_callback,
		.create = model_reload_callback,
	};

	AssetID id;
	if (ctx->assets->load(path, &vtbl, &id) < ev2::SUCCESS)
		return EV2_NULL_HANDLE(Model);

	if (!id)
		return ModelID{id};

	ctx->assets->acquire(id);

	return ModelID{id};
}

void release_model(GfxContext *ctx, ModelID id)
{
	ctx->assets->release((AssetID)id.id);
}

void get_model_draws(GfxContext *ctx, ModelID id, const ModelDraw **out, uint32_t *count)
{
	Model *model = ctx->get_model(id);
	if (out)
		*out = model->draws.data();
	if (count)
		*count = (uint32_t)model->draws.size();
}

void get_model_dir_lights(GfxContext *ctx, ModelID id, const DirLight **out, uint32_t *count)
{
	Model *model = ctx->get_model(id);
	if (out)
		*out = model->dir_lights.data();
	if (count)
		*count = (uint32_t)model->dir_lights.size();
}

void get_model_loc_lights(GfxContext *ctx, ModelID id, const LocalLight **out, uint32_t *count)
{
	Model *model = ctx->get_model(id);
	if (out)
		*out = model->loc_lights.data();
	if (count)
		*count = (uint32_t)model->loc_lights.size();
}

float get_model_radius(GfxContext *ctx, ModelID id)
{
	return ctx->get_model(id)->radius;
}

}
