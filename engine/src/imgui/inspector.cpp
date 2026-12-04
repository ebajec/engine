
#include <ev2/imgui/inspector.h>
#include "inspector.h"
#include "backends/vulkan/context.h"

#include <vulkan/vk_enum_string_helper.h>

#ifdef EV2_ENABLE_IMGUI

#include <imgui.h>
#include <implot.h>
#include <implot_internal.h>
#include "imgui_internal.h"

#include "backends/vulkan/context.h"

namespace ev2::imgui {

InspectorPanelState g_state;

void on_destroy_image(ev2::ImageID image)
{
	if (g_vk.allow_resource_inspection) {
		g_state.image_viewer_close.exec(image);
	}
}

static void state_info_imgui(const ResourceState *state)
{
	ImGui::Text("Read syncs: %d\n", (uint32_t)state->read_syncs.size());
	ImGui::Text("write sync: %llx\n", (unsigned long long)state->write_sync.semaphore);
}

static void image_entry_imgui(PoolID id, const Image *image)
{
	bool isSelected = (g_state.selected == id);

	char namebuf[100];
	if (!image->name) {
		sprintf(namebuf, "image_%d", id.slot);
	}

	if (ImGui::Selectable(image->name ? image->name : namebuf, isSelected)) {
		g_state.selected = id;
	}

	ImageID img_id = ImageID{
		.id = id.slot,
		.gen = id.gen
	};

	if (ImGui::BeginPopupContextItem()) {
		if (ImGui::MenuItem("Open viewer")) {
			if (g_state.image_viewer_open.callback)
				g_state.image_viewer_open.exec(img_id);
		}
		ImGui::Separator();
		if (ImGui::MenuItem("Close viewer")) {
			if (g_state.image_viewer_close.callback)
				g_state.image_viewer_close.exec(img_id);
		}
		ImGui::EndPopup();
	}
	if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0)) {
		if (g_state.image_viewer_open.callback)
			g_state.image_viewer_open.callback(g_state.image_viewer_open.usr, img_id);
	}

	bool is_selected =  g_state.selected == id;

	if (is_selected) {
        ImGui::Indent();
		ImGui::Text("width: %d\n", image->w);
		ImGui::Text("height: %d\n", image->h);
		ImGui::Text("depth: %d\n", image->d);
		ImGui::Text("levels: %d\n", image->levels);
		ImGui::Text("format: %s\n", string_VkFormat(image->format));
		state_info_imgui(&image->state);
        ImGui::Unindent();
	}
}

static void buffer_entry_imgui(GfxContext *ctx, PoolID id, const Buffer *buffer)
{
	bool isSelected = (g_state.selected == id);

	char namebuf[100];
	sprintf(namebuf, "buffer_%d", id.slot);

	if (ImGui::Selectable(namebuf, isSelected)) {
		g_state.selected = id;
	}

	bool is_selected =  g_state.selected == id;

	if (is_selected) {

		VkBufferDeviceAddressInfo addr_info = {
			.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO,
			.buffer = buffer->buffer
		};
		VkDeviceAddress addr = vkGetBufferDeviceAddress(ctx->device, &addr_info);

        ImGui::Indent();
		ImGui::Text("addr: 0x%llx\n", (unsigned long long)addr);
		ImGui::Text("size: %lld\n", (unsigned long long)buffer->size);
		state_info_imgui(&buffer->state);
        ImGui::Unindent();
	}
}

static void buffer_list_imgui(GfxContext *ctx)
{
	typedef decltype(GfxContext::buffer_pool)::element_type PoolType;
	constexpr uint32_t PageSize = 
		decltype(GfxContext::buffer_pool)::element_type::PageSizeValue;

	if (ImGui::CollapsingHeader("Buffers")) {

		size_t cap = ctx->buffer_pool->cap;

		for (size_t i = 0; i < ctx->buffer_pool->pages.size(); ++i) {
			const PoolType::Page *page = ctx->buffer_pool->pages[i].get();
			for (uint32_t j = 0; j < PageSize; ++j) {
				uint32_t idx = (uint32_t)(i * PageSize + j);
				if (idx >= cap)
					break;

				if (!page->in_use(j))
					continue;

				PoolID id = {
					.slot = 1 + idx,
					.gen = page->generation[j]
				};

				buffer_entry_imgui(ctx, id, &page->values[j]);
			}
		}

	}
	//ImGui::EndChild();
}

static void image_list_imgui(GfxContext *ctx)
{
	typedef decltype(GfxContext::image_pool)::element_type PoolType;
	constexpr uint32_t PageSize = 
		decltype(GfxContext::image_pool)::element_type::PageSizeValue;

	//if (ImGui::BeginChild("Images", ImVec2(0, 300), true)) {
	if (ImGui::CollapsingHeader("Images")) {

		size_t cap = ctx->image_pool->cap;

		for (size_t i = 0; i < ctx->image_pool->pages.size(); ++i) {
			const PoolType::Page *page = ctx->image_pool->pages[i].get();
			for (uint32_t j = 0; j < PageSize; ++j) {
				uint32_t idx = (uint32_t)(i * PageSize + j);
				if (idx >= cap)
					break;

				if (!page->in_use(j))
					continue;

				PoolID id = {
					.slot = 1 + idx,
					.gen = page->generation[j]
				};

				image_entry_imgui(id, &page->values[j]);
			}
		}

	}
	//ImGui::EndChild();
}

void post_frame_submission_stats(const FrameGraphSubmission *submissions, uint32_t count)
{
	char buf[100];

	if (ImGui::Begin(INSPECTOR_PANEL_NAME)) {

		if (ImGui::CollapsingHeader("Submissions")) {
			for (uint32_t i = 0; i < count; ++i) {
				sprintf(buf, "Submission %d", i);

				const FrameGraphSubmission &submission = submissions[i];

				ImGui::Text("%s",buf);
				ImGui::Text("\tWait   : %d", (uint32_t)submission.wait.size());
				ImGui::Text("\tSignal : %d", (uint32_t)submission.signal.size());
			}
		}
	}
	ImGui::End();
}

void set_image_viewer_open_callback(void* usr, void (*callback)(void *, ev2::ImageID))
{
	assert(g_vk.allow_resource_inspection);
	g_state.image_viewer_open = {
		.usr = usr,
		.callback = callback
	};
}

void set_image_viewer_close_callback(void* usr, void (*callback)(void *, ev2::ImageID))
{
	assert(g_vk.allow_resource_inspection);
	g_state.image_viewer_close = {
		.usr = usr,
		.callback = callback
	};
}

constexpr ImVec2 ImVec2_Add(const ImVec2& a, const ImVec2 &b)
{
	return ImVec2(a.x + b.x, a.y + b.y);
}
constexpr ImVec2 ImVec2_Sub(const ImVec2& a, const ImVec2 &b)
{
	return ImVec2(a.x - b.x, a.y - b.y);
}

static void resource_state_text(const char *header, const ResourceStateFlags &state)
{
	std::string access = string_VkAccessFlags2(state.access);
	std::string stage = string_VkPipelineStageFlags2(state.stage);

	ImGui::Text(
		"%s:\n"
		"\tAccess: %s\n"
		"\tStage: %s",
		header,
		access.c_str(),
		stage.c_str()
	);
}

static void edge_tooltip(const FrameGraph *fg, const PassEdge *edge, const char *name)
{
	ImGui::BeginTooltip();
	ImGui::Text("%s", name);
	ImGui::Separator();
	resource_state_text("Producer", edge->src_state);
	resource_state_text("Consumer", edge->dst_state);
	ImGui::EndTooltip();
}

static void get_resource_name(GfxContext *ctx, std::string &out, TaggedResource resource)
{
	switch (resource.type) {
		case RESOURCE_TYPE_IMAGE: {
			const Image *img = ctx->get_image(resource.to_image());
			if (img->name) {
				out += img->name;
				break;
			}
		}
 		[[fallthrough]];
		default:
			out += resource.type_str() + std::to_string(resource.id());
			break;
	}
}

static bool is_same_resource(const FrameGraph *fg, uint32_t edge1, uint32_t edge2)
{
	if (edge1 > fg->edges.size() || edge2 > fg->edges.size())
		return false;
	return fg->edges[edge1].resource == fg->edges[edge2].resource;
}

void frame_graph_imgui(const FrameGraph *fg)
{

	if (!g_state.frame_graph_window_open)
		return;

	uint32_t node_count = (uint32_t)fg->nodes.size(); 
	uint32_t edge_count = (uint32_t)fg->edges.size(); 
	std::vector<std::vector<uint32_t>> incoming(node_count);

	for (uint32_t e = 0; e < fg->edges.size(); ++e) {
		const PassEdge &edge = fg->edges[e];

		if (edge.dst_node == PASS_NODE_INDEX_OUT_OF_FRAME)
			continue;
		incoming[edge.dst_node].push_back(e);
	}

	std::vector<uint32_t> depths(node_count, 0);

	uint32_t longest_chain = 0;

	for (uint32_t n = 0; n < node_count; ++n) {
		if (incoming[n].empty())
			continue;

		uint32_t max_depth = 0;
		for (uint32_t e : incoming[n]) {
			const PassEdge &edge = fg->edges[e];
			if (edge.src_node != PASS_NODE_INDEX_OUT_OF_FRAME)
				max_depth = std::max(max_depth, depths[edge.src_node]);
		}
		uint32_t depth = 1 + max_depth; 
		depths[n] = depth;
		longest_chain = std::max(depth, longest_chain);
	}

	std::vector<std::vector<uint32_t>> levels (1 + longest_chain);

	for (uint32_t n = 0; n < node_count; ++n) {
		levels[depths[n]].push_back(n);
	}

	struct NodeDrawData {
		ImVec2 pos;
		ImVec2 size;
		const char *name;
	};

	struct EdgeDrawData {
		ImVec2 src_pos;
		ImVec2 dst_pos;
		TaggedResource resource;
	};

	std::vector<NodeDrawData> node_data (node_count);
	std::vector<EdgeDrawData> edge_data (edge_count);

	constexpr float node_x_spacing = 300.f;
	constexpr float node_y_spacing = 125.f;

	float x_level = 0;
	for (const std::vector<uint32_t> &level : levels) {
		float h = 0;

		for (uint32_t n : level) {
			const PassNode &node = fg->nodes[n];

			ImVec2 size (100, 100);

			NodeDrawData data{
				.pos = ImVec2_Sub(
					ImVec2(x_level, h),
					ImVec2(0.5f*size.x, 0.5f*size.y)
				),
				.size = size,
				.name = node.name.c_str(),
			};

			node_data[n] = data;

			uint32_t in_count = (uint32_t)incoming[n].size();

			float dy = size.y/(float)in_count;
			float y = data.pos.y + 0.5f*dy;

			for (uint32_t e : incoming[n]) {
				edge_data[e].dst_pos = ImVec2(
					data.pos.x,
					y
				);

				y += dy;
			}

			h += node_y_spacing;
		}

		x_level += node_x_spacing;
	}

	for (uint32_t e = 0; e < edge_count; ++e) {
		const PassEdge &edge = fg->edges[e];
		
		const NodeDrawData *src_node = edge.src_node == PASS_NODE_INDEX_OUT_OF_FRAME ?
			nullptr : &node_data[edge.src_node];
		const NodeDrawData *dst_node = edge.dst_node == PASS_NODE_INDEX_OUT_OF_FRAME ?
			nullptr : &node_data[edge.dst_node];

		if (src_node && dst_node) {
			edge_data[e].src_pos = ImVec2_Add(
				src_node->pos,
				ImVec2(src_node->size.x, 0.5f*src_node->size.y)
			); 		
		} else if (dst_node) {
			ImVec2 dst_pos = edge_data[e].dst_pos;
			edge_data[e].src_pos = ImVec2(
				dst_pos.x - dst_node->size.x - 0.025f*node_x_spacing,
				dst_pos.y
			); 		
		}	

		edge_data[e].resource = edge.resource;
	}

	static ImVec2 pan = ImVec2(0,0);
	const ImGuiIO &io = ImGui::GetIO();

	static float scale = 1.f;

	if (ImGui::Begin("FrameGraph", &g_state.frame_graph_window_open,
				  ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)
	) {

		ImVec2 origin = ImGui::GetCursorScreenPos();
		ImVec2 content = ImGui::GetContentRegionAvail();

		if (ImGui::IsWindowHovered() && ImGui::GetMousePos().y >= origin.y) {
			ImGui::GetCurrentWindow()->Flags |= ImGuiWindowFlags_NoMove;

			scale *= powf(1.5f, io.MouseWheel);
			
			if (io.MouseDown[0]) {
				pan.x -= io.MouseDelta.x/scale;
				pan.y -= io.MouseDelta.y/scale;
			}
		} 

		auto to_screen = [=](ImVec2 graph_pos) -> ImVec2 {
			return ImVec2(
				origin.x + 0.5f*content.x + (graph_pos.x  - pan.x) * scale,
				origin.y + 0.5f*content.y + (graph_pos.y  - pan.y) * scale
			);
		};

		ImDrawList* dl = ImGui::GetWindowDrawList();
		dl->ChannelsSplit(2); // 0 = links, 1 = nodes
		
		constexpr uint32_t node_color = 0xAA333333;
		constexpr uint32_t border_color = 0xBB000000;
		constexpr uint32_t selected_border_color = 0xFFFFFFFF;
		constexpr uint32_t text_color = 0xFFFFFFFF;
		constexpr uint32_t edge_color = 0xFFCCCCCC;

		for (const NodeDrawData &node : node_data) {

			dl->ChannelsSetCurrent(1);
			ImVec2 p_min = to_screen(node.pos);
			ImVec2 p_max = to_screen(ImVec2_Add(node.pos, node.size));
			dl->AddRectFilled(p_min, p_max, node_color, 4.0f);
			dl->AddRect(p_min, p_max, border_color, 4.0f);
			dl->AddText(ImVec2_Add(p_min , ImVec2(6,6)), text_color, node.name);
		}

		constexpr uint32_t selected_bg_color = 0xDD663333;
		constexpr uint32_t hover_bg_color = 0xDD994444;
		constexpr uint32_t resource_bg_color = 0xDD000000;

		bool has_hovered_edge = false;

		std::string name;

		g_state.hovered_edge = UINT32_MAX;

		bool double_clicked = ImGui::IsMouseDoubleClicked(0);

		if (double_clicked)
			g_state.selected_edge = UINT32_MAX;

		for (uint32_t e = 0; e < edge_count; ++e) {
			if (fg->edges[e].dst_node == PASS_NODE_INDEX_OUT_OF_FRAME)
				continue;

			const EdgeDrawData &edge = edge_data[e];

			dl->ChannelsSetCurrent(0);
			ImVec2 p1 = to_screen(edge.src_pos);
			ImVec2 p2 = to_screen(edge.dst_pos);
			float dx = std::max(50.0f, fabsf(p2.x - p1.x) * 0.5f);
			dl->AddBezierCubic(p1, 
				ImVec2_Add(p1 , ImVec2(dx,0)), 
				ImVec2_Sub(p2 , ImVec2(dx,0)), 
				p2, 
				edge_color, 
				2.0f
			);

			get_resource_name(fg->ctx, name, edge.resource);

			ImVec2 mid = ImVec2(0.5f*(p1.x + p2.x), 0.5f*(p1.y + p2.y));
			ImVec2 text_size = ImGui::CalcTextSize(name.c_str());
			ImVec2 pad(4.0f, 2.0f);
			ImVec2 box_min = ImVec2_Sub(mid, ImVec2_Add(ImVec2(text_size.x * 0.5f, text_size.y * 0.5f), pad));
			ImVec2 box_max = ImVec2_Add(mid, ImVec2_Add(ImVec2(text_size.x * 0.5f, text_size.y * 0.5f), pad));

			dl->ChannelsSetCurrent(1);

			// hit-test / selection
			ImGui::SetCursorScreenPos(box_min);
			ImGui::PushID((int)e);
			ImGui::InvisibleButton("resource_box", ImVec2_Sub(box_max, box_min));
			bool hovered = ImGui::IsItemHovered();
			bool clicked = ImGui::IsItemClicked();
			ImGui::PopID();

			if (clicked)
				g_state.selected_edge = e;
			if (hovered) {
				g_state.hovered_edge = e;
				has_hovered_edge = true;

				if (hovered) {
					edge_tooltip(fg, &fg->edges[e], name.c_str());
				}
			}

			bool matches_selection = is_same_resource(fg, e, g_state.selected_edge);
			bool matches_hover = is_same_resource(fg, e, g_state.hovered_edge);
			bool is_selected = (g_state.selected_edge == e);

			ImU32 box_bg = (is_selected || matches_selection) ? selected_bg_color
						 : ((hovered || matches_hover) ? hover_bg_color
										: resource_bg_color);

			dl->AddRectFilled(box_min, box_max, box_bg, 3.0f);
			dl->AddRect(box_min, box_max, is_selected ? selected_border_color : border_color, 3.0f);
			dl->AddText(ImVec2_Add(box_min, pad), text_color, name.c_str());

			name.clear();
		}

		dl->ChannelsMerge();

		if (!has_hovered_edge) {
			g_state.hovered_edge = UINT32_MAX;
		}
	}
	ImGui::End(); 

}

void inspector_panel_imgui(GfxContext *ctx)
{
	size_t tot_bytes = 0;
	size_t tot_alloc = 0;

	for (std::unique_ptr<UploadPool2> &pool : ctx->upload_pools) {
		tot_bytes += pool->last_flush_size;
		tot_alloc += pool->alloc_size;
	}
	g_state.tracks.upload_bytes.add(ctx->get_current_frame()->t, (double)tot_bytes);
	g_state.tracks.upload_alloc.add(ctx->get_current_frame()->t, (double)tot_alloc);

	const FrameContext *prev_frame = ctx->frame_counter ? 
		ctx->get_frame(ctx->frame_counter - 1) : nullptr;

	if (ImGui::Begin(INSPECTOR_PANEL_NAME)) {
		if (prev_frame) {
			ev2::imgui::post_frame_submission_stats(
				prev_frame->frame_graph->submissions.data(), 
				(uint32_t)prev_frame->frame_graph->submissions.size()
			);
		}
		image_list_imgui(ctx);
		buffer_list_imgui(ctx);

		if (ImGui::RadioButton("Show frame graph", g_state.frame_graph_window_open)) {
			g_state.frame_graph_window_open = !g_state.frame_graph_window_open;
		}

		Track &uploads = g_state.tracks.upload_bytes;

		int history = (int)uploads.count;
		if (ImGui::SliderInt("Upload history", &history, 16, 8192, "%d samples",
				ImGuiSliderFlags_Logarithmic | ImGuiSliderFlags_AlwaysClamp)) {
			uploads.resize((uint64_t)history);
			g_state.tracks.upload_alloc.resize((uint64_t)history);
		}

		uploads.plot();
		g_state.tracks.upload_alloc.plot();
	}
	ImGui::End();

	if (prev_frame) {
		frame_graph_imgui(prev_frame->frame_graph.get());
	}
}

void editor_panel_imgui(GfxContext *ctx)
{
	if (ImGui::Begin(EDITOR_PANEL_NAME)) {
		if (ImGui::SliderInt("Target framerate", &ctx->framerate_hz, 10, 240)) {
			ctx->framerate_hz = std::max(ctx->framerate_hz, 1);
		}
	}
	ImGui::End();
}

Track::Track(const std::string_view in_name, uint64_t in_count,
		const std::string_view in_suffix, std::vector<UnitPrefix> in_prefixes,
		TrackStyle in_style) :
	name(in_name), counter(0), count(in_count),
	suffix(in_suffix), prefixes(std::move(in_prefixes)), style(in_style)
{
	ts.reset(new double[count]);
	xs.reset(new double[count]);
}

void Track::plot()
{
	const int n = (int)std::min(counter, count);
	const int oldest = counter > count ? (int)(counter % count) : 0;

	double max = 0;
	for (int i = 0; i < n; ++i)
		max = std::max(max, std::abs(xs[i]));

	UnitPrefix unit = {"", 1.};
	for (const UnitPrefix &prefix : prefixes) {
		if (max >= prefix.min)
			unit = prefix;
	}

	const std::string label = unit.name + suffix;

	struct Samples {
		const Track *track;
		int oldest;
		double scale;
	} samples = {this, oldest, unit.min};

	auto get_sample = [](int i, void *usr) {
		const Samples *s = static_cast<const Samples *>(usr);
		const uint64_t idx = (uint64_t)(s->oldest + i) % s->track->count;
		return ImPlotPoint(s->track->ts[idx], s->track->xs[idx] / s->scale);
	};

	if (ImPlot::BeginPlot(name.c_str(), ImVec2(-1, 200))) {
		ImPlot::SetupAxes("t", label.c_str(),
			ImPlotAxisFlags_AutoFit, ImPlotAxisFlags_AutoFit);
		switch (style) {
			case TrackStyle::Lines:
				ImPlot::PlotLineG(name.c_str(), get_sample, &samples, n);
				break;
			case TrackStyle::Bars:
				// Fit to [0, 2 * max] so the peak (and a constant rate) sits
				// in the middle of the plot instead of on its top edge.
				ImPlot::FitPointY(0);
				ImPlot::FitPointY(2. * max / unit.min);
				ImPlot::PlotStairsG(name.c_str(), get_sample, &samples, n,
					ImPlotSpec(ImPlotProp_Flags,
						ImPlotStairsFlags_PreStep | ImPlotStairsFlags_Shaded,
						ImPlotProp_FillAlpha, fill_alpha));
				break;
		}
		ImPlot::EndPlot();
	}
}

void Track::resize(uint64_t new_count)
{
	new_count = std::max<uint64_t>(new_count, 1);

	if (new_count == count)
		return;

	std::unique_ptr<double[]> new_ts(new double[new_count]);
	std::unique_ptr<double[]> new_xs(new double[new_count]);

	// Copy the newest samples that fit, oldest first, so the ring starts over
	// at index 0.
	const uint64_t kept = std::min({counter, count, new_count});

	for (uint64_t i = 0; i < kept; ++i) {
		const uint64_t idx = (counter - kept + i) % count;
		new_ts[i] = ts[idx];
		new_xs[i] = xs[idx];
	}

	ts = std::move(new_ts);
	xs = std::move(new_xs);
	count = new_count;
	counter = kept;
}

void Track::add(double t, double x)
{
	uint64_t idx = (counter++) % count;
	ts[idx] = t;
	xs[idx] = x;
}

}

#endif
