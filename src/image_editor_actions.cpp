// Copyright (c) 2026, Aegisub-smzase contributors
//
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.

#include "image_editor_actions.h"

#include "image_editor_adjustments.h"
#include "image_editor_canvas.h"
#include "image_editor_commands.h"
#include "image_editor_controls.h"
#include "image_editor_dialogs.h"
#include "image_editor_files.h"
#include "image_editor_fill.h"
#include "image_editor_gradient.h"
#include "image_editor_layer_commands.h"
#include "image_editor_more_filters.h"
#include "image_editor_project.h"

#include <algorithm>
#include <bit>
#include <boost/scope_exit.hpp>
#include <cmath>
#include <exception>
#include <iomanip>
#include <numbers>
#include <sstream>

#include <wx/dialog.h>
#include <wx/dirdlg.h>
#include <wx/display.h>
#include <wx/file.h>
#include <wx/filedlg.h>
#include <wx/filename.h>
#include <wx/frame.h>
#include <wx/log.h>
#include <wx/msgdlg.h>
#include <wx/progdlg.h>
#include <wx/stattext.h>
#include <wx/vlbox.h>
#include <wx/weakref.h>
#include <wx/wfstream.h>

namespace image_editor::ui {
namespace {

enum { PlayAction = ActionsCommand + 1, BatchAction, StopAction, PlayStep };
constexpr size_t max_actions = 256, max_steps = 512;
constexpr size_t max_profile_size = 8 * 1024 * 1024;
constexpr size_t adjustment_header = 11; // Kind, opacity, clipping and two RGBA endpoints.

struct Step {
	int command = 0;
	bool enabled = true;
	std::vector<int> values;
};

struct Action {
	wxString name;
	std::vector<Step> steps;
};

bool NewAdjustment(int id) {
	return id > ID_NEW_ADJUSTMENT_LAYER && id < ID_NEW_ADJUSTMENT_LAYER + int(AdjustmentKind::Count);
}

bool Filter(int id) {
	if (id == ID_FLT_SHARPEN_MORE || id == ID_FLT_FIND_EDGES) return false;
	return (id >= ID_FLT_GAUSSIAN && id <= ID_FLT_MIN) || id == RepeatFilterCommand || FilterActionName(id);
}

// Only completed, reproducible editing operations are eligible. In particular,
// playback cannot open/close files or start another action from a profile.
wxString StepLabel(Step const& step) {
	int id = step.command;
	if (Filter(id) && !step.values.empty()) {
		if (auto name = FilterActionName(step.values.front())) return wxGetTranslation(name);
	}
	if (Filter(id)) return _("Filter");
	if (NewAdjustment(id)) {
		return id <= ID_NEW_ADJUSTMENT_LAYER + int(AdjustmentKind::Pattern)
			? _("New Fill Layer") : _("New Adjustment Layer");
	}
	switch (id) {
	case ID_EDIT_FADE: return _("Fade");
	case ID_EDIT_CLEAR: return _("Clear");
	case ID_EDIT_FILL: return _("Fill");
	case ID_EDIT_FREE_TRANSFORM: return _("Free Transform");
	case ID_TRANSFORM_COPY: return _("Free Transform Copy");
	case ID_EDIT_FLIP_H: return _("Flip Horizontal");
	case ID_EDIT_FLIP_V: return _("Flip Vertical");
	case ID_EDIT_ROT_90CW: return _("Rotate 90 Clockwise");
	case ID_EDIT_ROT_90CCW: return _("Rotate 90 Counter Clockwise");
	case ID_EDIT_ROT_180: return _("Rotate 180 deg");
	case ID_IMG_BRIGHTNESS: return _("Brightness/Contrast");
	case ID_IMG_LEVELS: return _("Levels");
	case ID_IMG_CURVES: return _("Curves");
	case ID_IMG_EXPOSURE: return _("Exposure");
	case ID_IMG_HUESAT: return _("Hue/Saturation");
	case ID_IMG_COLORBAL: return _("Color Balance");
	case ID_IMG_BW: return _("Black & White");
	case ID_IMG_INVERT: return _("Invert");
	case ID_IMG_THRESHOLD: return _("Threshold");
	case ID_IMG_POSTERIZE: return _("Posterize");
	case ID_IMG_DESATURATE: return _("Desaturate");
	case ID_IMG_AUTO_TONE: return _("Auto Tone");
	case ID_IMG_AUTO_CONTRAST: return _("Auto Contrast");
	case ID_IMG_AUTO_COLOR: return _("Auto Color");
	case ID_IMG_SIZE: return _("Image Size");
	case ID_IMG_CANVAS_SIZE: return _("Canvas Size");
	case ID_IMG_ROT_90CW: return _("Rotate Canvas 90 CW");
	case ID_IMG_ROT_90CCW: return _("Rotate Canvas 90 CCW");
	case ID_IMG_ROT_180: return _("Rotate Canvas 180");
	case ID_IMG_FLIP_H: return _("Flip Canvas Horizontal");
	case ID_IMG_FLIP_V: return _("Flip Canvas Vertical");
	case ID_IMG_CROP_SEL: return _("Crop");
	case ID_IMG_TRIM: return _("Trim Transparent Pixels");
	case ID_IMG_TRIM_OPTIONS: return _("Trim");
	case ID_IMG_REVEAL_ALL: return _("Reveal All");
	case ID_IMG_ROT_ARBITRARY: return _("Rotate Canvas");
	case ID_LAYER_NEW: case ID_LAYER_NEW_DIALOG: return _("New Layer");
	case ID_LAYER_NEW_GROUP: return _("New Group");
	case ID_LAYER_GROUP: return _("Group Layers");
	case ID_LAYER_UNGROUP: return _("Ungroup Layers");
	case ID_LAYER_DUP: return step.values.size() > 1 ? _("Duplicate Layers") : _("Duplicate Layer");
	case ID_LAYER_DELETE: return _("Delete Layer");
	case ID_LAYER_RENAME: return _("Rename Layer");
	case ID_LAYER_VIA_COPY: return _("Layer via Copy");
	case ID_LAYER_VIA_CUT: return _("Layer via Cut");
	case ID_LAYER_STYLE: return _("Layer Style");
	case ID_STYLE_PASTE: return _("Paste Layer Style");
	case ID_LAYER_MASK_REVEAL: return _("Reveal All");
	case ID_LAYER_MASK_HIDE: return _("Hide All");
	case ID_LAYER_MASK_APPLY: return _("Apply Layer Mask");
	case ID_LAYER_MASK_DELETE: return _("Delete Layer Mask");
	case ID_LAYER_MASK_INVERT: return _("Invert Layer Mask");
	case ID_LAYER_FRONT: return _("Bring to Front");
	case ID_LAYER_MOVE_UP: return _("Bring Forward");
	case ID_LAYER_MOVE_DOWN: return _("Send Backward");
	case ID_LAYER_BACK: return _("Send to Back");
	case ID_LAYER_MERGE_DOWN: return step.values.size() > 1 ? _("Merge Layers") : _("Merge Down");
	case ID_LAYER_MERGE_VISIBLE: return _("Merge Visible");
	case ID_LAYER_FLATTEN: return _("Flatten Image");
	case ID_STAMP_VISIBLE: return _("Stamp Visible");
	case ID_STYLE_CLEAR: return _("Clear Layer Style");
	case ID_STYLE_TOGGLE: return _("Toggle Layer Effects");
	case ID_EDIT_ADJUSTMENT_LAYER: return _("Layer Content Options...");
	case ID_TOGGLE_CLIPPING_MASK: return _("Clipping Mask");
	case ID_RASTERIZE_FILL_LAYER: return _("Rasterize Fill Layer");
	case ID_SEL_ALL: return _("Select All");
	case ID_SEL_DESELECT: return _("Deselect");
	case ID_SEL_RESELECT: return _("Reselect");
	case ID_SEL_INVERSE: return _("Inverse Selection");
	case ID_SEL_SUBJECT: return _("Select Subject");
	case ID_SEL_FEATHER: return _("Feather Selection");
	case ID_SEL_EXPAND: return _("Expand Selection");
	case ID_SEL_CONTRACT: return _("Contract Selection");
	case ID_FLT_SHARPEN_MORE: return _("Sharpen More");
	case ID_FLT_FIND_EDGES: return _("Find Edges");
	case LiquifyCommand: return _("Liquify");
	default: return {};
	}
}

// One entry per line. The version fixes command IDs and parameter order.
bool DecodeActions(std::string const& data, std::vector<Action>& actions, int& selected) {
	std::istringstream stream(data);
	std::string tag;
	size_t count;
	int version;
	if (!(stream >> tag >> version >> selected >> count) || tag != "ImageActions" || version != 1 ||
		count > max_actions || selected < 0 || selected >= static_cast<int>(std::max<size_t>(count, 1))) return false;
	std::vector<Action> result(count);
	for (auto& action : result) {
		std::string name;
		size_t steps;
		if (!(stream >> std::quoted(name) >> steps) || steps > max_steps || name.size() > 1024) return false;
		action.name = wxString::FromUTF8(name);
		if (action.name.empty()) return false;
		action.steps.resize(steps);
		for (auto& step : action.steps) {
			size_t length;
			if (!(stream >> step.command >> step.enabled >> length) || StepLabel(step).empty()) return false;
			size_t max_values = 1024;
			if (step.command == ID_LAYER_RENAME) max_values = 65536;
			if (step.command == ID_LAYER_NEW_DIALOG) max_values = 65536 + 4;
			if (step.command == ID_LAYER_MERGE_DOWN || step.command == ID_LAYER_DUP || step.command == ID_LAYER_VIA_COPY ||
				step.command == ID_LAYER_FRONT || step.command == ID_LAYER_MOVE_UP ||
				step.command == ID_LAYER_MOVE_DOWN || step.command == ID_LAYER_BACK) max_values = 4096;
			if (length > max_values) return false;
			step.values.resize(length);
			bool transform = step.command == ID_EDIT_FREE_TRANSFORM || step.command == ID_TRANSFORM_COPY;
			bool adjustment = NewAdjustment(step.command) || step.command == ID_EDIT_ADJUSTMENT_LAYER;
			for (size_t i = 0; i < length; ++i) {
				int& n = step.values[i];
				if (!(stream >> n)) return false;
				bool gradient_offset = adjustment && step.values[0] == int(AdjustmentKind::Gradient) &&
					(i == adjustment_header + 5 || i == adjustment_header + 6);
				int limit = gradient_offset ? 1000000 : 65536;
				if (i < 2 && (step.command == ID_IMG_SIZE || step.command == ID_IMG_CANVAS_SIZE))
					limit = 8193 * 100 * ActionPercentScale;
				if (!transform && (n < -limit || n > limit)) return false;
			}
		}
	}
	if (!(stream >> std::ws).eof()) return false;
	actions = std::move(result);
	return true;
}

// Retain the address of the snapshot's layer array as an identity token. A
// push can replace the oldest state even when the history index stays fixed.
uintptr_t HistoryState(Document const& doc) {
	if (doc.history_index < 0) return 0;
	return reinterpret_cast<uintptr_t>(doc.history[doc.history_index].layers.data());
}

thread_local std::vector<int> *capture = nullptr;

// Store the committed geometry rather than interactive handles or source
// pixels. Preserve floats bit-for-bit, including the nonuniform mesh knots.
Step TransformStep(FreeTransformSession const& transform, RectI bounds, bool copy) {
	auto const& g = transform.geometry;
	Step step{copy ? ID_TRANSFORM_COPY : ID_EDIT_FREE_TRANSFORM, true,
		{bounds.x, bounds.y, bounds.w, bounds.h, int(transform.method), transform.content_aware,
		std::bit_cast<int>(transform.scale_x), std::bit_cast<int>(transform.scale_y),
		int(g.grid_x.size()), int(g.grid_y.size())}};
	auto append = [&](float n) { step.values.push_back(std::bit_cast<int>(n)); };
	for (auto p : g.corners) { append(p.x); append(p.y); }
	for (auto u : g.grid_x) append(u);
	for (auto v : g.grid_y) append(v);
	for (auto p : g.grid) { append(p.x); append(p.y); }
	for (auto sharp : g.sharp) step.values.push_back(sharp);
	return step;
}

bool ReplayTransform(PsCanvasPanel& canvas, Step const& step) {
	auto const& v = step.values;
	if (v.size() < 18 || v[2] <= 0 || v[3] <= 0 || v[2] > 16384 || v[3] > 16384 ||
		v[4] < 0 || v[4] > int(ResampleMethod::Bicubic) || v[8] < 0 || v[8] > 17 || v[9] < 0 || v[9] > 17)
		return false;
	size_t nx = v[8], ny = v[9], count = nx * ny;
	if ((nx == 0) != (ny == 0) || (v.size() != 18 + nx + ny + 2 * count && v.size() != 18 + nx + ny + 3 * count))
		return false;
	FreeTransformSession next;
	next.active = true;
	next.method = static_cast<ResampleMethod>(v[4]);
	next.content_aware = v[5] != 0;
	next.scale_x = std::bit_cast<float>(v[6]);
	next.scale_y = std::bit_cast<float>(v[7]);
	for (auto scale : {next.scale_x, next.scale_y})
		if (!std::isfinite(scale) || scale == 0 || std::abs(scale) > 16384) return false;
	auto& g = next.geometry;
	auto it = v.begin() + 10;
	auto read = [&] { return std::bit_cast<float>(*it++); };
	for (auto& corner : g.corners) corner = {read(), read()};
	g.grid_x.resize(nx);
	g.grid_y.resize(ny);
	for (auto& x : g.grid_x) x = read();
	for (auto& y : g.grid_y) y = read();
	g.grid.resize(count);
	for (auto& point : g.grid) point = {read(), read()};
	while (it != v.end()) g.sharp.push_back(*it++ != 0);
	if (!IsValidTransform(g)) return false;
	if (canvas.ApplyRecordedTransform(std::move(next), {v[0], v[1], v[2], v[3]}, step.command == ID_TRANSFORM_COPY))
		return true;
	canvas.CancelFreeTransform();
	return false;
}

std::vector<int> AdjustmentParameters(Layer const& layer) {
	auto const& adjustment = layer.adjustment;
	if (adjustment.kind == AdjustmentKind::Gradient && !ValidGradient(adjustment)) return {};
	auto a = adjustment.color, b = adjustment.color2;
	std::vector<int> values{int(adjustment.kind), layer.opacity, layer.clipped, a.r, a.g, a.b, a.a, b.r, b.g, b.b, b.a};
	values.insert(values.end(), adjustment.values.begin(), adjustment.values.end());
	// Preserve the original 23 integers when both tracks use the endpoints.
	if (adjustment.kind != AdjustmentKind::Gradient ||
		(adjustment.gradient_colors.empty() && adjustment.gradient_opacity.empty())) return values;
	for (auto track : {&adjustment.gradient_colors, &adjustment.gradient_opacity}) {
		values.push_back(static_cast<int>(track->size()));
		for (auto const& stop : *track) {
			auto c = stop.color;
			values.insert(values.end(), {stop.position, stop.midpoint, c.r, c.g, c.b, c.a});
		}
	}
	return values;
}

bool ReadActionColor(std::span<int const, 4> values, RGBA& color) {
	for (int channel : values) if (channel < 0 || channel > 255) return false;
	color = {uint8_t(values[0]), uint8_t(values[1]), uint8_t(values[2]), uint8_t(values[3])};
	return true;
}

bool ReadGradientTrack(std::span<int const>& values, std::vector<GradientStop>& stops) {
	if (values.empty()) return false;
	int count = values.front();
	values = values.subspan(1);
	if (count < 0 || size_t(count) > MaxGradientStops || size_t(count) > values.size() / 6) return false;
	stops.resize(count);
	for (auto& stop : stops) {
		stop.position = values[0];
		stop.midpoint = values[1];
		if (!ReadActionColor(values.subspan<2, 4>(), stop.color)) return false;
		values = values.subspan(6);
	}
	return true;
}

bool ReplayAdjustment(Document& doc, Step const& step) {
	std::span<int const> v = step.values;
	LayerAdjustment adjustment;
	size_t base_length = adjustment_header + adjustment.values.size();
	if (v.size() < base_length || v[0] <= 0 || v[0] >= int(AdjustmentKind::Count) ||
		v[1] < 0 || v[1] > 100 || v[2] < 0 || v[2] > 1) return false;
	adjustment.kind = static_cast<AdjustmentKind>(v[0]);
	if (!ReadActionColor(v.subspan<3, 4>(), adjustment.color) ||
		!ReadActionColor(v.subspan<7, 4>(), adjustment.color2)) return false;
	std::copy_n(v.begin() + adjustment_header, adjustment.values.size(), adjustment.values.begin());
	if (v.size() > base_length) {
		auto tracks = v.subspan(base_length);
		if (adjustment.kind != AdjustmentKind::Gradient ||
			!ReadGradientTrack(tracks, adjustment.gradient_colors) ||
			!ReadGradientTrack(tracks, adjustment.gradient_opacity) || !tracks.empty()) return false;
	}
	if (adjustment.kind == AdjustmentKind::Gradient && !ValidGradient(adjustment)) return false;
	bool create = NewAdjustment(step.command);
	if (create) {
		if (step.command != ID_NEW_ADJUSTMENT_LAYER + v[0]) return false;
		bool old = std::exchange(doc.previewing_filter, true);
		BOOST_SCOPE_EXIT_ALL(&) { doc.previewing_filter = old; };
		if (doc.AddAdjustmentLayer(StepLabel(step).utf8_string(), adjustment) < 0) return false;
	}
	auto *layer = doc.ActiveLayer();
	if (!layer || layer->lock_all || layer->adjustment.kind != adjustment.kind) return false;
	layer->adjustment = adjustment;
	layer->opacity = v[1];
	layer->clipped = v[2] != 0 && doc.CanToggleClippingMask(doc.active_layer);
	if (!create && layer->IsFill()) doc.UpdateFillLayer(*layer);
	if (create) doc.PushHistory(layer->IsFill() ? "New Fill Layer" : "New Adjustment Layer");
	else doc.PushHistory(layer->IsFill() ? "Edit Fill Layer" : "Edit Adjustment Layer");
	return true;
}

bool ReplayLayerSettings(Document& doc, Step const& step) {
	auto *layer = doc.ActiveLayer();
	if (!layer || layer->is_reference || step.values.empty()) return false;
	auto const& values = step.values;
	if (!std::all_of(values.begin(), values.end(), [](int n) { return n >= 0 && n <= 255; })) return false;
	if (step.command == ID_LAYER_RENAME) {
		std::string name(values.begin(), values.end());
		if (name.find('\0') != std::string::npos || wxString::FromUTF8(name).empty()) return false;
		layer->name = std::move(name);
		doc.PushHistory("Rename Layer");
		return true;
	}
	if (layer->is_group || layer->IsAdjustment() || layer->lock_all || values.size() < 4 ||
		values[0] >= int(BlendMode::Count) || values[1] > 100 || values[2] > 100) return false;
	std::vector<uint8_t> data(values.begin() + 3, values.end());
	auto effects = DeserializeLayerEffects(data);
	if (!effects) return false;
	if (step.command == ID_LAYER_STYLE) {
		layer->blend_mode = static_cast<BlendMode>(values[0]);
		layer->opacity = values[1];
		layer->fill_opacity = values[2];
	}
	layer->effects = *effects;
	doc.PushHistory("Layer Style");
	return true;
}

bool GeometryCommand(int id) {
	return (id >= ID_IMG_SIZE && id <= ID_IMG_TRIM) || id == ID_IMG_ROT_ARBITRARY ||
		id == ID_IMG_TRIM_OPTIONS || id == ID_IMG_REVEAL_ALL;
}

bool ReplayGeometry(Step const& step, Document& doc) {
	std::span<int const> v = step.values;
	auto flag = [](int n) { return n == 0 || n == 1; };
	auto dimension = [](int value, int extent, bool percent, bool relative) {
		double pixels = percent ? double(value) * extent / (100 * ActionPercentScale) : double(value);
		if (relative) pixels += extent;
		if (pixels < .5 || pixels >= 8192.5) return 0;
		return int(std::lround(pixels));
	};
	// The original three- and nine-value records use absolute pixel sizes.
	switch (step.command) {
	case ID_IMG_SIZE: {
		if ((v.size() != 3 && v.size() != 7) || v[2] < 0 || v[2] > int(ResampleMethod::Bicubic)) return false;
		bool extended = v.size() == 7;
		if (extended && (v[3] < 0 || v[3] > 1200 || !flag(v[4]) || !flag(v[5]) || !flag(v[6]))) return false;
		bool percent = extended && v[6];
		bool resample = !extended || v[5];
		int w = resample ? dimension(v[0], doc.width, percent, false) : doc.width;
		int h = resample ? dimension(v[1], doc.height, percent, false) : doc.height;
		return doc.ResizeImage(w, h, static_cast<ResampleMethod>(v[2]), extended ? v[3] : 0, extended && v[4]);
	}
	case ID_IMG_CANVAS_SIZE: {
		if ((v.size() != 9 && v.size() != 11) || v[2] < -1 || v[2] > 1 || v[3] < -1 || v[3] > 1 || !flag(v[4])) return false;
		if (v.size() == 11 && (!flag(v[9]) || !flag(v[10]))) return false;
		bool relative = v.size() == 11 && v[9];
		bool percent = v.size() == 11 && v[10];
		int w = dimension(v[0], doc.width, percent, relative);
		int h = dimension(v[1], doc.height, percent, relative);
		RGBA color;
		if (!ReadActionColor(v.subspan<5, 4>(), color)) return false;
		return doc.ResizeCanvas(w, h, v[2], v[3], v[4] ? std::optional<RGBA>(color) : std::nullopt,
			_("Canvas Extension").utf8_string());
	}
	case ID_IMG_ROT_ARBITRARY:
		return v.size() == 2 && std::abs(v[0]) <= 36000 && flag(v[1]) &&
			doc.RotateCanvas(v[0] * std::numbers::pi / 18000, v[1] != 0);
	case ID_IMG_TRIM_OPTIONS:
		if (v.size() != 5 || v[0] < 0 || v[0] > int(Document::TrimSource::BottomRight) ||
			!std::all_of(v.begin() + 1, v.end(), flag)) return false;
		return doc.Trim(static_cast<Document::TrimSource>(v[0]), v[1] != 0, v[2] != 0, v[3] != 0, v[4] != 0);
	case ID_IMG_REVEAL_ALL: return v.empty() && doc.RevealAll();
	case ID_IMG_TRIM: return v.empty() && doc.TrimTransparent();
	case ID_IMG_CROP_SEL: return v.empty() && doc.selection.active && doc.Crop(doc.selection.Bounds());
	case ID_IMG_ROT_180: return v.empty() && doc.RotateCanvas180();
	case ID_IMG_ROT_90CW: return v.empty() && doc.RotateCanvas90CW();
	case ID_IMG_ROT_90CCW: return v.empty() && doc.RotateCanvas90CCW();
	case ID_IMG_FLIP_H: return v.empty() && doc.FlipCanvasHorizontal();
	case ID_IMG_FLIP_V: return v.empty() && doc.FlipCanvasVertical();
	default: return false;
	}
}

bool ApplyStep(Step const& step, Document& doc, std::function<void(int)> const& run) {
	int id = step.command;
	auto const& v = step.values;
	if (id == ID_EDIT_FADE) {
		if (v.size() != 2 || v[1] < 0 || v[1] >= int(BlendMode::Count)) return false;
		return ApplyFade(doc, v[0], static_cast<BlendMode>(v[1]));
	}
	if (Filter(id) && !v.empty()) return ReplayFilter(doc, v);
	if (NewAdjustment(id) || id == ID_EDIT_ADJUSTMENT_LAYER) return ReplayAdjustment(doc, step);
	if (id == ID_LAYER_RENAME || id == ID_LAYER_STYLE || id == ID_STYLE_PASTE) return ReplayLayerSettings(doc, step);
	if (!v.empty() && (id == ID_LAYER_MERGE_DOWN || id == ID_LAYER_DUP || id == ID_LAYER_VIA_COPY))
		return ReplayLayerCommand(id, doc, v);
	if (id == ID_LAYER_NEW_DIALOG || id == ID_LAYER_FRONT || id == ID_LAYER_MOVE_UP ||
		id == ID_LAYER_MOVE_DOWN || id == ID_LAYER_BACK) return ReplayLayerCommand(id, doc, v);
	auto before = HistoryState(doc);
	if (v.empty()) {
		run(id);
		if (id == ID_SEL_DESELECT) return true;
		return before != HistoryState(doc);
	}
	switch (id) {
	case ID_IMG_BRIGHTNESS:
		if (v.size() != 2) return false;
		doc.AdjustBrightnessContrast(v[0], v[1]);
		break;
	case ID_IMG_LEVELS:
		if (v.size() != 6 || v[2] <= v[0] || v[1] <= 0 || v[5] < 0 || v[5] > 3) return false;
		doc.AdjustLevels(v[0], v[1] / 100.f, v[2], v[3], v[4], v[5]);
		break;
	case ID_IMG_CURVES: {
		if (v.size() != 1024) return false;
		CurvesParams curves;
		auto p = v.begin();
		for (auto *lut : {&curves.rgb, &curves.r, &curves.g, &curves.b})
			for (auto& level : *lut) level = static_cast<uint8_t>(*p++);
		doc.AdjustCurves(curves);
		break;
	}
	case ID_IMG_EXPOSURE:
		if (v.size() != 3 || v[2] <= 0) return false;
		doc.AdjustExposure(v[0] * 0.1f, v[1] * 0.01f, v[2] * 0.01f);
		break;
	case ID_IMG_HUESAT:
		if (v.size() != 4) return false;
		doc.AdjustHueSaturation(v[0], v[1], v[2], v[3] != 0);
		break;
	case ID_IMG_COLORBAL:
		if (v.size() != 10) return false;
		doc.AdjustColorBalance({{v[0], v[1], v[2]}, {v[3], v[4], v[5]}, {v[6], v[7], v[8]}, v[9] != 0});
		break;
	case ID_IMG_BW:
		if (v.size() != 6) return false;
		doc.AdjustBlackAndWhite({v[0], v[1], v[2], v[3], v[4], v[5]});
		break;
	case ID_IMG_THRESHOLD:
		if (v.size() != 1) return false;
		doc.AdjustThreshold(v[0]);
		break;
	case ID_IMG_POSTERIZE:
		if (v.size() != 1 || v[0] < 2) return false;
		doc.AdjustPosterize(v[0]);
		break;
	case ID_EDIT_FILL:
		return ReplayFill(doc, v);
	case ID_SEL_FEATHER: case ID_SEL_EXPAND: case ID_SEL_CONTRACT:
		if (v.size() != 1 || !doc.selection.active || v[0] < 1 || v[0] > 100) return false;
		if (id == ID_SEL_FEATHER) doc.FeatherSelection(v[0]);
		else if (id == ID_SEL_EXPAND) doc.ExpandSelection(v[0]);
		else doc.ContractSelection(v[0]);
		break;
	default: return false;
	}
	return before != HistoryState(doc);
}

bool ExportCopy(wxString const& directory, wxString const& stem, Document const& doc) {
	auto image = RGBAToWxImage(doc.Composite(false, false), doc.width, doc.height);
	if (!image.IsOk()) return false;
	image.SetOption(wxIMAGE_OPTION_RESOLUTIONUNIT, wxIMAGE_RESOLUTION_INCHES);
	image.SetOption(wxIMAGE_OPTION_RESOLUTION, doc.dpi);
	for (int i = 1; i <= 9999; ++i) {
		auto suffix = i == 1 ? wxString("-edited.png") : wxString::Format("-edited-%d.png", i);
		auto path = wxFileName(directory, stem + suffix).GetFullPath();
		wxFile file;
		wxLogNull quiet;
		// Exclusive creation protects the originals as well as previous runs.
		if (!file.Create(path, false)) {
			if (wxFileExists(path)) continue;
			return false;
		}
		bool saved = false;
		BOOST_SCOPE_EXIT_ALL(&) {
			if (!saved) {
				file.Close();
				wxRemoveFile(path);
			}
		};
		wxFileOutputStream stream(file);
		saved = image.SaveFile(stream, wxBITMAP_TYPE_PNG) && stream.IsOk() && file.Flush() && file.Close();
		return saved;
	}
	return false;
}

} // namespace

void CaptureActionParameters(std::vector<int> values) {
	if (capture) *capture = std::move(values);
}

struct EditorActions::State {
	struct StepList final : wxVListBox {
		State& state;
		StepList(wxWindow *parent, State& owner)
		: wxVListBox(parent, wxID_ANY, wxDefaultPosition, parent->FromDIP(wxSize(280, 200)), wxBORDER_NONE)
		, state(owner) {
			SetBackgroundColour(kPanelBodyBg);
			SetSelectionBackground(kPanelRowSel);
			Bind(wxEVT_LEFT_DOWN, [this](wxMouseEvent& e) {
				int n = VirtualHitTest(e.GetY());
				if (n == wxNOT_FOUND || e.GetX() >= FromDIP(26)) { e.Skip(); return; }
				SetSelection(n);
				Toggle();
			});
			Bind(wxEVT_LEFT_DCLICK, [this](wxMouseEvent& e) {
				if (e.GetX() >= FromDIP(26)) e.Skip();
			});
			Bind(wxEVT_KEY_DOWN, [this](wxKeyEvent& e) {
				if (e.GetKeyCode() == WXK_SPACE) Toggle();
				else if (e.GetKeyCode() == WXK_DELETE) this->state.DeleteStep();
				else e.Skip();
			});
			Bind(wxEVT_LISTBOX, [this](wxCommandEvent&) { this->state.UpdateButtons(); });
			Bind(wxEVT_LISTBOX_DCLICK, [this](wxCommandEvent&) { this->state.Dispatch(PlayStep); });
		}

		void Toggle() {
			if (GetSelection() < 0 || state.busy || state.recording) return;
			auto& step = state.Current().steps[GetSelection()];
			step.enabled = !step.enabled;
			state.Save();
			state.UpdateButtons();
			Refresh(false);
		}

		wxCoord OnMeasureItem(size_t) const override { return FromDIP(25); }
		void OnDrawItem(wxDC& dc, wxRect const& rect, size_t row) const override {
			auto const& step = state.Current().steps[row];
			int cy = rect.y + rect.height / 2;
			dc.SetPen(wxPen(kPanelBorder));
			dc.DrawLine(0, rect.GetBottom(), rect.width, rect.GetBottom());
			dc.DrawLine(FromDIP(24), rect.y, FromDIP(24), rect.GetBottom());
			if (step.enabled) {
				dc.SetPen(wxPen(kTextPrimary, FromDIP(2)));
				dc.DrawLine(FromDIP(6), cy, FromDIP(10), cy + FromDIP(4));
				dc.DrawLine(FromDIP(10), cy + FromDIP(4), FromDIP(18), cy - FromDIP(5));
			}
			auto label = StepLabel(step);
			if (step.command == LiquifyCommand) label += "...";
			dc.SetFont(GetFont());
			dc.SetTextForeground(step.enabled ? kTextPrimary : kTextDim);
			auto area = rect;
			area.x += FromDIP(35);
			area.width -= FromDIP(40);
			dc.DrawLabel(wxControl::Ellipsize(label, dc, wxELLIPSIZE_END, area.width), area, wxALIGN_CENTER_VERTICAL);
		}
	};

	wxString profile;
	std::vector<Action> actions;
	int selected = 0;
	bool recording = false;
	bool busy = false;
	bool saved = true;
	wxWeakRef<PsCanvasPanel> canvas;
	wxWeakRef<wxDialog> panel;
	EditorChoice *choices = nullptr;
	StepList *list = nullptr;
	wxStaticText *status = nullptr;
	EditorButton *record = nullptr, *stop = nullptr, *play = nullptr, *batch = nullptr;
	EditorButton *create = nullptr, *rename = nullptr, *remove = nullptr;
	EditorButton *up = nullptr, *down = nullptr, *erase = nullptr;

	~State() {
		if (canvas) canvas->SetTransformRecorder({});
		if (panel) delete panel.get();
	}

	void Append(Step step) {
		auto& steps = Current().steps;
		steps.push_back(std::move(step));
		if (steps.size() == max_steps) recording = false;
		Save();
		UpdateList(static_cast<int>(steps.size()) - 1);
	}

	Action& Current() { return actions[selected]; }
	bool CanPlay() const {
		if (recording || busy || actions.empty()) return false;
		auto const& steps = actions[selected].steps;
		return std::any_of(steps.begin(), steps.end(), [](Step const& step) { return step.enabled; });
	}

	void Load(wxString const& directory) {
		if (directory.empty()) return;
		profile = wxFileName(directory, "image-editor-actions.txt").GetFullPath();
		if (!wxFileExists(profile)) return;
		wxLogNull quiet;
		wxFile file(profile, wxFile::read);
		auto length = file.IsOpened() ? file.Length() : wxInvalidOffset;
		if (length > 0 && length <= static_cast<wxFileOffset>(max_profile_size)) {
			std::string data(static_cast<size_t>(length), '\0');
			if (file.Read(data.data(), data.size()) == length && DecodeActions(data, actions, selected)) return;
		}
		selected = 0;
		saved = false;
		// Keep a damaged/newer profile intact if the user creates new actions.
		profile.clear();
	}

	void Save() {
		saved = false;
		if (profile.empty()) return;
		std::ostringstream stream;
		stream << "ImageActions 1 " << selected << ' ' << actions.size() << '\n';
		for (auto const& action : actions) {
			stream << std::quoted(action.name.utf8_string()) << ' ' << action.steps.size() << '\n';
			for (auto const& step : action.steps) {
				stream << step.command << ' ' << step.enabled << ' ' << step.values.size();
				for (int n : step.values) stream << ' ' << n;
				stream << '\n';
			}
		}
		auto data = stream.str();
		if (data.size() > max_profile_size) return;
		wxLogNull quiet;
		auto directory = wxFileName(profile).GetPath();
		if (!wxDirExists(directory) && !wxFileName::Mkdir(directory, wxS_DIR_DEFAULT, wxPATH_MKDIR_FULL)) return;
		wxTempFile file(profile);
		saved = file.IsOpened() && file.Write(data.data(), data.size()) && file.Commit();
	}

	void Dispatch(int id) {
		if (busy || !panel) return;
		wxCommandEvent event(wxEVT_MENU, id);
		panel->GetParent()->ProcessWindowEvent(event);
	}

	void UpdateButtons() {
		if (!panel) return;
		bool exists = !actions.empty();
		int row = list->GetSelection();
		bool has_step = exists && row >= 0 && row < static_cast<int>(Current().steps.size()) && !recording;
		choices->Enable(exists && !recording);
		create->Enable(!recording && actions.size() < max_actions);
		rename->Enable(exists && !recording);
		remove->Enable(exists && !recording);
		record->Enable(!recording && (!exists || Current().steps.size() < max_steps));
		record->SetSelected(recording);
		stop->Enable(recording);
		play->Enable(CanPlay());
		batch->Enable(CanPlay());
		up->Enable(has_step && row > 0);
		down->Enable(has_step && row + 1 < static_cast<int>(Current().steps.size()));
		erase->Enable(has_step);
		status->SetForegroundColour(recording ? wxColour(255, 122, 107) : kTextMuted);
		if (!saved) status->SetLabel(_("Actions could not be saved."));
		else if (recording) status->SetLabel(_("Recording"));
		else if (!exists) status->SetLabel(_("Create an action to start recording."));
		else status->SetLabel(wxString::Format(_("Steps: %d"), static_cast<int>(Current().steps.size())));
		panel->Layout();
	}

	void UpdateList(int row = -1) {
		if (!panel) return;
		size_t count = actions.empty() ? 0 : Current().steps.size();
		list->SetItemCount(count);
		if (count) list->SetSelection(std::clamp(row, 0, static_cast<int>(count) - 1));
		list->Refresh(false);
		UpdateButtons();
	}

	void UpdateActions() {
		choices->Clear();
		for (auto const& action : actions) choices->Append(action.name);
		if (!actions.empty()) choices->SetSelection(selected);
		UpdateList();
	}

	void EditName(bool add) {
		if (recording || (add ? actions.size() >= max_actions : actions.empty())) return;
		wxDialog dialog(panel, wxID_ANY, add ? _("New Action") : _("Rename Action"));
		dialog.SetBackgroundColour(kPanelBodyBg);
		dialog.SetFont(EditorFont(&dialog, 12));
		ApplyDarkTitleBar(&dialog);
		auto *root = new wxBoxSizer(wxVERTICAL);
		auto name = add ? wxString::Format(_("Action %d"), static_cast<int>(actions.size() + 1)) : Current().name;
		auto *input = new wxTextCtrl(&dialog, wxID_ANY, name, wxDefaultPosition,
			dialog.FromDIP(wxSize(285, 24)), wxBORDER_SIMPLE);
		input->SetBackgroundColour(kInputBg);
		input->SetForegroundColour(kTextPrimary);
		input->SetMaxLength(128);
		input->SelectAll();
		input->SetFocus();
		root->Add(input, 0, wxEXPAND | wxALL, dialog.FromDIP(12));
		auto *buttons = new wxBoxSizer(wxHORIZONTAL);
		buttons->AddStretchSpacer();
		auto *confirm = new EditorButton(&dialog, wxID_OK, add ? _("Record") : _("OK"), ButtonStyle::Primary, wxSize(82, 25));
		confirm->SetDefault();
		buttons->Add(confirm, 0, wxRIGHT, dialog.FromDIP(8));
		buttons->Add(new EditorButton(&dialog, wxID_CANCEL, _("Cancel"), ButtonStyle::Outline, wxSize(82, 25)));
		root->Add(buttons, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, dialog.FromDIP(12));
		dialog.SetSizerAndFit(root);
		dialog.CenterOnParent();
		if (dialog.ShowModal() != wxID_OK) return;
		name = input->GetValue().Trim().Trim(false);
		if (name.empty()) return;
		if (add) {
			selected = static_cast<int>(actions.size());
			actions.push_back({name, {}});
			recording = true;
		}
		else Current().name = name;
		Save();
		UpdateActions();
		if (recording) panel->GetParent()->Raise();
	}

	void DeleteAction() {
		if (actions.empty() || recording) return;
		if (wxMessageBox(wxString::Format(_("Delete action “%s”?"), Current().name), _("Actions"),
			wxYES_NO | wxNO_DEFAULT | wxICON_QUESTION, panel) != wxYES) return;
		actions.erase(actions.begin() + selected);
		selected = std::max(0, selected - 1);
		Save();
		UpdateActions();
	}

	void DeleteStep() {
		int row = list->GetSelection();
		if (recording || busy || actions.empty() || row < 0) return;
		auto& steps = Current().steps;
		steps.erase(steps.begin() + row);
		Save();
		UpdateList(row);
	}

	void MoveStep(int delta) {
		int row = list->GetSelection();
		if (recording || busy || actions.empty() || row < 0) return;
		auto& steps = Current().steps;
		if (row + delta < 0 || row + delta >= static_cast<int>(steps.size())) return;
		std::swap(steps[row], steps[row + delta]);
		Save();
		UpdateList(row + delta);
	}

	void Show(wxWindow *parent) {
		if (panel) {
			panel->Show();
			panel->Raise();
			return;
		}
		panel = new wxDialog(parent, wxID_ANY, _("Actions"), wxDefaultPosition, wxDefaultSize,
			wxCAPTION | wxCLOSE_BOX | wxRESIZE_BORDER | wxFRAME_TOOL_WINDOW | wxFRAME_FLOAT_ON_PARENT);
		panel->SetFont(EditorFont(panel, 12));
		panel->SetBackgroundColour(kPanelHeaderBg);
		panel->SetForegroundColour(kTextPrimary);
		ApplyDarkTitleBar(panel, kPanelHeaderBg);
		panel->SetEscapeId(wxID_NONE);
		panel->Bind(wxEVT_CLOSE_WINDOW, [this](wxCloseEvent&) {
			recording = false;
			UpdateButtons();
			panel->Hide();
		});
		auto *root = new wxBoxSizer(wxVERTICAL);
		auto *header = new wxBoxSizer(wxHORIZONTAL);
		choices = new EditorChoice(panel, {}, panel->FromDIP(wxSize(166, 22)));
		choices->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) {
			int n = choices->GetSelection();
			if (n < 0 || recording) return;
			selected = n;
			Save();
			UpdateList();
		});
		header->Add(choices, 1, wxALIGN_CENTER_VERTICAL);
		auto button = [&](wxSizer *bar, wxBitmap const& icon, wxString const& title, auto fn) {
			auto *b = IconButton(panel, icon, title, wxSize(26, 24));
			b->Bind(wxEVT_BUTTON, [fn](wxCommandEvent&) { fn(); });
			bar->Add(b, 0, wxALIGN_CENTER_VERTICAL);
			return b;
		};
		int size = panel->FromDIP(15);
		create = button(header, MakeLayerAddIcon(size), _("New Action"), [this] { EditName(true); });
		rename = button(header, MakeToolIcon(ToolId::Pencil, size), _("Rename Action"), [this] { EditName(false); });
		remove = button(header, MakeLayerTrashIcon(size), _("Delete Action"), [this] { DeleteAction(); });
		root->Add(header, 0, wxEXPAND | wxALL, panel->FromDIP(5));
		list = new StepList(panel, *this);
		root->Add(list, 1, wxEXPAND);
		auto *footer = new wxBoxSizer(wxHORIZONTAL);
		stop = button(footer, MakeSvgIcon(R"(<rect x="5" y="5" width="14" height="14" fill="#ddd"/>)", size),
			_("Stop Recording"), [this] { Dispatch(StopAction); });
		record = button(footer, MakeSvgIcon(R"(<circle cx="12" cy="12" r="8" fill="#fa5a52"/>)", size),
			_("Record"), [this] {
				if (actions.empty()) EditName(true);
				else {
					recording = true;
					UpdateButtons();
					panel->GetParent()->Raise();
				}
			});
		play = button(footer, MakeSvgIcon(R"(<path d="M6 3L21 12L6 21Z" fill="#ddd"/>)", size),
			_("Play Action"), [this] { Dispatch(PlayAction); });
		footer->AddStretchSpacer();
		up = button(footer, MakeLayerUpIcon(size), _("Move Step Up"), [this] { MoveStep(-1); });
		down = button(footer, MakeLayerDownIcon(size), _("Move Step Down"), [this] { MoveStep(1); });
		erase = button(footer, MakeLayerTrashIcon(size), _("Delete Step"), [this] { DeleteStep(); });
		batch = new EditorButton(panel, wxID_ANY, _("Batch..."), ButtonStyle::Tool);
		batch->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { Dispatch(BatchAction); });
		footer->Add(batch, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, panel->FromDIP(4));
		root->Add(footer, 0, wxEXPAND | wxALL, panel->FromDIP(4));
		status = new wxStaticText(panel, wxID_ANY, {}, wxDefaultPosition, wxDefaultSize, wxST_NO_AUTORESIZE);
		status->SetMinSize(panel->FromDIP(wxSize(265, 18)));
		root->Add(status, 0, wxEXPAND | wxLEFT | wxRIGHT, panel->FromDIP(9));
		panel->SetSizerAndFit(root);
		UpdateActions();
		auto bounds = wxDisplay(parent).GetClientArea();
		auto area = parent->GetScreenRect().Intersect(bounds);
		panel->Move(std::max(bounds.x, area.GetRight() - panel->GetSize().x - parent->FromDIP(275)),
			std::max(bounds.y, area.y + parent->FromDIP(80)));
		panel->Show();
	}

	int Run(Document& doc, std::function<void(int)> const& run, int only = -1,
		std::function<bool(int)> const& proceed = {}) {
		auto const& steps = Current().steps;
		for (int i = 0; i < static_cast<int>(steps.size()); ++i) {
			if ((only >= 0 && only != i) || !steps[i].enabled) continue;
			if (proceed && !proceed(i)) return -2;
			if (list) list->SetSelection(i);
			if (steps[i].command == ID_EDIT_FREE_TRANSFORM || steps[i].command == ID_TRANSFORM_COPY) {
				if (!canvas || canvas->GetDocument() != &doc || !ReplayTransform(*canvas, steps[i])) return i;
			}
			else if (GeometryCommand(steps[i].command)) {
				int w = doc.width, h = doc.height;
				if (!ReplayGeometry(steps[i], doc)) return i;
				// The batch progress dialog can dispatch a paint before the next step.
				if (canvas && canvas->GetDocument() == &doc) {
					canvas->RebuildComposite();
					canvas->RebuildSelectionOutline();
					if (w != doc.width || h != doc.height) canvas->FitToWindow();
				}
			}
			else if (!ApplyStep(steps[i], doc, run)) return i;
		}
		return -1;
	}

	void Batch(wxWindow *parent, std::function<void(int)> const& run,
		std::function<void(Document *)> const& batch_document) {
		wxFileDialog input(parent, _("Choose images for batch processing"), {}, {}, ImageFileWildcard(),
			wxFD_OPEN | wxFD_FILE_MUST_EXIST | wxFD_MULTIPLE);
		if (input.ShowModal() != wxID_OK) return;
		wxArrayString files;
		input.GetPaths(files);
		if (files.empty()) return;
		wxDirDialog output(parent, _("Choose a folder for the processed PNG copies"), input.GetDirectory());
		if (output.ShowModal() != wxID_OK) return;
		int count = static_cast<int>(files.size());
		int saved_files = 0, failed = 0;
		wxString problem;
		{
			int per_file = static_cast<int>(Current().steps.size()) + 2;
			wxProgressDialog progress(_("Batch"), Current().name, count * per_file, parent, wxPD_CAN_ABORT | wxPD_AUTO_HIDE);
			Document working;
			BOOST_SCOPE_EXIT_ALL(&) { batch_document(nullptr); };
			for (int i = 0; i < count; ++i) {
				wxFileName source(files[i]);
				if (!progress.Update(i * per_file, source.GetFullName())) break;
				auto loaded = LoadImageFile(nullptr, files[i], false);
				if (!loaded) {
					if (problem.empty()) problem = wxString::Format(_("Failed to load image: %s"), source.GetFullName());
					++failed;
					continue;
				}
				working = std::move(*loaded);
				batch_document(&working);
				int stopped = Run(working, run, -1, [&](int step) {
					return progress.Update(i * per_file + step + 1, source.GetFullName() + "  " + StepLabel(Current().steps[step]));
				});
				if (stopped == -2) break;
				if (stopped >= 0) {
					problem = wxString::Format(_("Stopped at “%s” for %s."), StepLabel(Current().steps[stopped]), source.GetFullName());
					++failed;
					break;
				}
				if (!progress.Update((i + 1) * per_file - 1, source.GetFullName())) break;
				if (ExportCopy(output.GetPath(), source.GetName(), working)) ++saved_files;
				else {
					if (problem.empty()) problem = wxString::Format(_("Could not save a PNG copy of %s."), source.GetFullName());
					++failed;
				}
			}
		}
		auto summary = wxString::Format(_("Saved %d of %d PNG copies."), saved_files, count);
		if (!problem.empty()) summary += "\n" + problem;
		summary += "\n" + output.GetPath();
		wxMessageBox(summary, _("Batch"), wxOK | (failed ? wxICON_WARNING : wxICON_INFORMATION), parent);
	}
};

EditorActions::EditorActions() : state(std::make_unique<State>()) {}
EditorActions::~EditorActions() = default;

void EditorActions::SetDirectory(wxString const& path) { state->Load(path); }

void EditorActions::SetCanvas(PsCanvasPanel *canvas) {
	if (state->canvas) state->canvas->SetTransformRecorder({});
	state->canvas = canvas;
	if (!canvas) return;
	canvas->SetTransformRecorder([this](FreeTransformSession const& session, RectI source, bool copy) {
		if (state->recording && !state->busy && !capture) state->Append(TransformStep(session, source, copy));
	});
}

void EditorActions::AppendActionCommands(wxMenu& menu, Document const *doc) {
	menu.Append(ActionsCommand, _("Actions") + "\tAlt+F9");
	if (state->recording) menu.Append(StopAction, _("Stop Recording"));
	else {
		menu.Append(PlayAction, _("Play Action"))->Enable(doc && state->CanPlay());
		menu.Append(BatchAction, _("Batch..."))->Enable(state->CanPlay());
	}
}

bool EditorActions::HandleCommand(int id, wxWindow *parent, Document *doc,
	std::function<void(int)> const& run, std::function<void()> const& refresh,
	std::function<void(Document *)> const& batch_document) {
	if (id < ActionsCommand || id > PlayStep) return false;
	if (state->busy) return true;
	if (id == ActionsCommand) state->Show(parent);
	else if (id == StopAction) {
		state->recording = false;
		state->Save();
		state->UpdateButtons();
	}
	else if (state->CanPlay()) {
		state->busy = true;
		if (state->panel) state->panel->Disable();
		BOOST_SCOPE_EXIT_ALL(&) {
			state->busy = false;
			if (state->panel) state->panel->Enable();
			state->UpdateButtons();
		};
		if (id == BatchAction) state->Batch(parent, run, batch_document);
		else if (doc) {
			int row = id == PlayStep && state->list ? state->list->GetSelection() : -1;
			int stopped = state->Run(*doc, run, row);
			refresh();
			if (stopped >= 0) wxMessageBox(wxString::Format(_("Action stopped at “%s”."),
				StepLabel(state->Current().steps[stopped])), _("Actions"), wxOK | wxICON_INFORMATION, parent);
		}
		else wxMessageBox(_("Open an image to play this action."), _("Actions"), wxOK | wxICON_INFORMATION, parent);
	}
	return true;
}

EditorActions::Recording::Recording(State *state, int id, Document const *document)
: owner(state), doc(document), command(id) {
	if (!owner) return;
	previous_state = HistoryState(*doc);
	capture = &parameters;
}

EditorActions::Recording::~Recording() {
	if (!owner) return;
	capture = nullptr;
	if (std::uncaught_exceptions() || !owner->recording || previous_state == HistoryState(*doc)) return;
	if (command == ID_EDIT_FILL && parameters.empty()) return; // Interactive content-aware fill.
	if (command == ID_EDIT_FADE) {
		parameters = LastFadeParameters();
		if (parameters.empty()) return;
	}
	else if (Filter(command)) {
		parameters = LastFilterParameters();
		if (parameters.empty()) return;
		command = parameters.front();
	}
	else if (NewAdjustment(command) || command == ID_EDIT_ADJUSTMENT_LAYER) {
		if (!doc->ActiveLayer() || !doc->ActiveLayer()->IsParametric()) return;
		parameters = AdjustmentParameters(*doc->ActiveLayer());
		if (parameters.empty()) return;
	}
	else if (command == ID_LAYER_RENAME) {
		auto *layer = doc->ActiveLayer();
		if (!layer || layer->name.empty() || layer->name.size() > 65536) return;
		for (unsigned char c : layer->name) parameters.push_back(c);
	}
	else if (command == ID_LAYER_STYLE || command == ID_STYLE_PASTE) {
		auto *layer = doc->ActiveLayer();
		if (!layer) return;
		auto data = SerializeLayerEffects(layer->effects);
		if (data.empty()) return;
		parameters = {int(layer->blend_mode), layer->opacity, layer->fill_opacity};
		parameters.insert(parameters.end(), data.begin(), data.end());
	}
	owner->Append({command, true, std::move(parameters)});
}

EditorActions::Recording EditorActions::Record(int id, Document const *doc) {
	bool record = state->recording && doc && !capture && !state->busy && id != ID_EDIT_FREE_TRANSFORM &&
		id != ID_TRANSFORM_COPY && !StepLabel({id, true, {}}).empty();
	return Recording(record ? state.get() : nullptr, id, doc);
}

void EditorActions::RecordGradient(Document const& doc, bool create) {
	if (!state->recording || state->busy || capture) return;
	auto *layer = doc.ActiveLayer();
	if (!layer || layer->adjustment.kind != AdjustmentKind::Gradient) return;
	auto parameters = AdjustmentParameters(*layer);
	if (parameters.empty()) return;
	int id = create ? ID_NEW_ADJUSTMENT_LAYER + int(AdjustmentKind::Gradient) : ID_EDIT_ADJUSTMENT_LAYER;
	state->Append({id, true, std::move(parameters)});
}

} // namespace image_editor::ui
