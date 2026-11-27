#ifdef EV2_ENABLE_IMGUI

#include <ev2/core.h>
#include "backends/vulkan/resource.h"

#include "utils/pool.h"

namespace ev2 {
	struct FrameGraphSubmission;
	struct FrameGraph;
};

namespace ev2::imgui {

struct ImageCallback {
	void *usr;
	void (*callback)(void *, ImageID);

	void exec(ev2::ImageID image) {
		if (!callback)
			return;
		callback(usr, image);
	};
};

extern struct InspectorPanelState
{
	PoolID selected;

	ImageCallback image_viewer_open = {};
	ImageCallback image_viewer_close = {};

	bool frame_graph_window_open = false;
	uint32_t selected_edge = UINT32_MAX;
	uint32_t hovered_edge = UINT32_MAX;
} g_state;

extern void on_destroy_image(ev2::ImageID image);

extern void post_frame_submission_stats(const FrameGraphSubmission *submissions, uint32_t count);
extern void frame_graph_imgui(const FrameGraph *rg);

}

#endif
