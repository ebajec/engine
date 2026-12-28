#include <ev2/utils/ansi_colors.h>

#include "context.h"
#include "resource.h"

#include <glm/packing.hpp>

#include "stb_image.h"

namespace ev2 {

static ev2::Result create(GfxContext *ctx, ImageAsset * asset, const char *path);

static void destroy(GfxContext *ctx, void *usr)
{
	ImageAsset * asset = reinterpret_cast<ImageAsset*>(usr);

	if (asset->gpu_img.is_valid()) {
		ev2::destroy_image(ctx, asset->gpu_img);
	}

	if (asset->rgba)
		free(asset->rgba);

	delete asset;
}

static ev2::Result reload(GfxContext *ctx, void **usr, const char *path)
{
	std::unique_ptr<ImageAsset> asset (new ImageAsset{});
	
	ev2::Result res = create(ctx, asset.get(), path);

	if (res != ev2::SUCCESS)
		return res;

	ImageAsset *old = reinterpret_cast<ImageAsset*>(*usr);

	if (old)
		destroy(ctx, old);

	*usr = asset.release();

	return res;
}

static ev2::Result create(GfxContext *ctx, ImageAsset * image, const char *path)
{
	std::vector<unsigned char> bytes;

	ev2::Result result = ctx->vfs->read_all(path, [&bytes](size_t size) -> unsigned char*{
		bytes.resize(size);
		return bytes.data();
	});

	int width, height, channels;
	int stbi_res = stbi_info_from_memory(bytes.data(), (int)bytes.size(), &width, &height, &channels);

	if (!stbi_res) {
		log_error("Failed to load image_file : %s",path);
		return ev2::ELOAD_FAILED;
	}

	uint8_t* pix = stbi_load_from_memory(bytes.data(), (int)bytes.size(), 
									  &width, &height, &channels, STBI_rgb_alpha);

	if (!pix) {
		log_error("Failed to load image_file : %s",path);
		return ev2::ELOAD_FAILED;
	}

	image->rgba = reinterpret_cast<uint32_t*>(pix);
	image->w = width;
	image->h = height;
	image->ch = STBI_rgb_alpha;

	log_info(
		"Image: " COLORIZE_PATH(%s)"\n"
		"\tw=%d\n\th=%d\n"
		"\tchannels=%d"
		, path, width, height, channels);

	return ev2::SUCCESS;
}

//------------------------------------------------------------------------------
// Interface

ImageAssetID acquire_image_asset(GfxContext *ctx, const char *path)
{
	static AssetVTable vtbl = {
		.reload = reload,
		.destroy = destroy,
		.create = reload
	};

	AssetID id;
	if (ctx->assets->load(path, &vtbl, &id) < ev2::SUCCESS)
		return EV2_NULL_HANDLE(ImageAsset);

	if (!id)
		return ImageAssetID{id};

	ctx->assets->acquire(id);
	return ImageAssetID{id};
}

void release_image_asset(GfxContext *ctx, ImageAssetID id)
{
	ctx->assets->release(AssetID{(uint32_t)id.id});
}

static ev2::ImageFormat channels_to_format(int ch)
{
	switch (ch) {
		case 1: return ev2::IMAGE_FORMAT_R8_UNORM;
		case 4: return ev2::IMAGE_FORMAT_RGBA8;
		default:
			log_fatal("Unimplemented");
	}
	return {};
}

static void generate_mips_rgba8(
	int max_lvl,
	const uint32_t *rgba, 
	uint32_t w,
	uint32_t h,
	uint32_t *out,
	int lvl = 0
)
{
	if (lvl + 1 >= max_lvl)
		return;

	const uint32_t ow = w >> 1;
	const uint32_t oh = h >> 1;

	for (uint32_t y = 0; y + 2 <= h; y += 2) {
		for (uint32_t x = 0; x + 2 <= w; x += 2) {
			glm::vec4 p00 = glm::unpackUnorm4x8(rgba[y * w + x]);		
			glm::vec4 p01 = glm::unpackUnorm4x8(rgba[y * w + x + 1]);		
			glm::vec4 p10 = glm::unpackUnorm4x8(rgba[(y + 1) * w + x]);		
			glm::vec4 p11 = glm::unpackUnorm4x8(rgba[(y + 1) * w + x + 1]);		

			out[(y >> 1) * ow + (x >> 1)] = glm::packUnorm4x8(
				0.25f * (p00 + p01 + p10 + p11));
		}
	}

	if (w && h) {
		generate_mips_rgba8(max_lvl, out, ow, oh, out + ow * oh, lvl + 1);
	}
}

static uint32_t get_mip_tail_size(int max_lvl, uint32_t w, uint32_t h, int lvl = 0)
{
	if (!(w && h))
		return 0;

	return w * h + (lvl < max_lvl ? 
		get_mip_tail_size(max_lvl, w, h, lvl + 1) : 0);
}

ImageID get_image_resource(GfxContext *ctx, ImageAssetID id)
{
	ImageAsset *image = ctx->assets->get<ImageAsset>((uint32_t)id.id);

	if (!image->gpu_img.is_valid()) {
		if (!image->rgba)
			log_fatal("Unimplemented: need to add path for loading images"
			 " from disk outside of creation time");

		const uint32_t w = image->w;
		const uint32_t h = image->h;
		const uint32_t ch = image->ch;

	   	const uint32_t num_mips = std::min(ctx->max_mips, (uint32_t)std::min(std::bit_width(w), std::bit_width(h)));

		std::vector<uint32_t> mip_tail (get_mip_tail_size(num_mips, w >> 1, h >> 1));

		generate_mips_rgba8(num_mips, image->rgba, w, h, mip_tail.data());

		image->gpu_img = create_image(ctx, 
			(uint32_t)w, (uint32_t)h, 1,
			channels_to_format(ch), 
			ev2::IMAGE_USAGE_SAMPLED_BIT,
			num_mips
		);

		std::vector<ImageUpload> uploads(num_mips);

		size_t mip_tail_bytes = mip_tail.size() * sizeof(uint32_t);
		size_t img_bytes = w * h * sizeof(uint32_t);

		ev2::UploadContext uc = ev2::begin_upload(ctx, 
			mip_tail_bytes + img_bytes, alignof(uint32_t));
		memcpy(uc.ptr, image->rgba, img_bytes);
		memcpy((char*)uc.ptr + w * h * sizeof(uint32_t), mip_tail.data(), mip_tail_bytes);

		size_t offset = 0;
		for (uint32_t mw = w, mh = h, l = 0; mw && mh && l < num_mips;
			++l, mw >>= 1, mh >>= 1) {
			uploads[l] = {
				.src_offset = offset, 
				.w = mw,
				.h = mh,
				.level = l,
			};

			offset += mw * mh * sizeof(uint32_t);
		}

		ev2::commit_image_uploads(ctx, uc, image->gpu_img, 
						uploads.data(), (uint32_t)uploads.size());

		free(image->rgba);
		image->rgba = nullptr;
	}

	return image->gpu_img;
}

};
