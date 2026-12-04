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

struct UnitPrefix {
	const char *name;
	double min;
};

enum class TrackStyle {
	Lines,
	// Each sample fills the time since the previous one with its height
	Bars,
};

struct Track {
	std::string name;
	std::unique_ptr<double[]> ts;
	std::unique_ptr<double[]> xs;
	uint64_t counter;
	uint64_t count;

	std::string suffix;
	std::vector<UnitPrefix> prefixes;

	TrackStyle style = TrackStyle::Lines;

	// Opacity of the shaded area under a Bars track
	float fill_alpha = 0.25f;

	Track() = default;
	Track(const std::string_view in_name, uint64_t in_count,
		const std::string_view in_suffix = "",
		std::vector<UnitPrefix> in_prefixes = {},
		TrackStyle in_style = TrackStyle::Lines);
	void plot();
	void add(double t, double x);

	// Changes how many samples are kept, keeping the most recent ones
	void resize(uint64_t new_count);
};

extern struct InspectorPanelState
{
	PoolID selected;

	ImageCallback image_viewer_open = {};
	ImageCallback image_viewer_close = {};

	struct {
		Track upload_bytes = Track("Uploaded Bytes", 256, "B", {
			{"K", 1024.},
			{"M", 1024. * 1024.},
			{"Gi", 1024. * 1024. * 1024.},
		}, TrackStyle::Bars);
		Track upload_alloc = Track("Staging region size", 256, "B", {
			{"K", 1024.},
			{"M", 1024. * 1024.},
			{"Gi", 1024. * 1024. * 1024.},
		}, TrackStyle::Bars);
	} tracks;

	bool frame_graph_window_open = false;
	uint32_t selected_edge = UINT32_MAX;
	uint32_t hovered_edge = UINT32_MAX;
} g_state;

extern void on_destroy_image(ev2::ImageID image);

extern void post_frame_submission_stats(const FrameGraphSubmission *submissions, uint32_t count);
extern void frame_graph_imgui(const FrameGraph *rg);

}

#endif
