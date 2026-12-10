#ifndef EV2_IMAGE_VIEWER_H
#define EV2_IMAGE_VIEWER_H

#include "ev2/viewport.h"

#include <ev2/core.h>

#include <glm/mat4x4.hpp>

namespace ev2 {

struct PanningCamera;

class ImageViewer : public Viewport
{
public:
	enum FlagsBits 
	{
		// Whether the editor will keep a pointer and call update each frame.
		// Always set for viewers created by the editor.  If this is set and
		// a shared pointer is held somewhere, the viewer will not actually
		// close until that reference is gone.  Use std::weak_ptr if not
		// calling update and catching the SHOULD_CLOSE manually.
		EDITOR_OWNED_BIT = 0x1,

		// Whether the editor will render the image each frame via "render()"
		AUTO_RENDERED_BIT = 0x2
	};
private:
	std::shared_ptr<PanningCamera> camera;

	std::string pipeline_path;

	ev2::ImageID image;
	uint32_t level = 0;
	uint32_t layer = 0;

	uint32_t flags = 0;

	struct RenderData {
		ev2::TextureID tex {};
		ev2::TextureFilter filter = ev2::FILTER_NEAREST;

		ev2::GfxPipelineID pipeline {};
		ev2::BindingsID bindings {};
	} rd;

	void destroy(ev2::GfxContext *ctx);
public:

	ImageViewer(
		uint32_t x,
		uint32_t y,
		uint32_t w,
		uint32_t h, 
		uint32_t in_flags = 0,
		const char * pipeline = "core://pipeline/screen_quad.yaml",
		const char *name = nullptr
	);
	~ImageViewer();

	// @param p_flags receives Viewport2::UpdateFlagBits; SHOULD_CLOSE_BIT means
	// this panel was closed in the gui, not that the application should exit.
	ev2::Result update(ev2::GfxContext *ctx, int *p_flags = nullptr);

	constexpr bool is_auto_rendered() const {return flags & AUTO_RENDERED_BIT;}

	ev2::Result set_pipeline(const char *path);
	void set_texture_filter(ev2::TextureFilter filter);
	ev2::Result set_image(ev2::GfxContext *ctx, ev2::ImageID img, uint32_t lvl, uint32_t lyr);

	ev2::GfxPipelineID get_pipeline() const { return rd.pipeline; }
	ev2::ImageID get_image() const { return image; }
	// Cursor position as a uv starting from (0,0) inthe bottom left.
	glm::vec2 get_grid_cursor_pos();

	// Render into the underlying viewport's target, clearing old values
	void render(ev2::GfxContext *ctx);
	void record_draw(ev2::PassID pass);
};

} // namespace ev2

#endif // EV2_IMAGE_VIEWER_H
