// Copyright (c) 2026, Aegisub-smzase contributors
//
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.

#pragma once

#include "image_editor_doc.h"

#include <algorithm>
#include <string_view>

class wxDC;
class wxRect;
class wxString;
class wxWindow;

namespace image_editor {

// Gradient fill storage in LayerAdjustment::values
//   [0] GradientStyle, [1] whole degrees, [2] whole percent, [3] reverse
//   [4] signed hundredths of a degree, [5,6] right/down offsets from the
//       alignment box center (10000 units per box width/height)
//   [7] interpolation (classic, perceptual, linear, smooth), [8] dither
//   [9] 0 aligns to layer/mask, 1 to document, [10] 100 - smoothness
//   [11] 0 preserves legacy geometry, otherwise 1 + the fractional part of
//        the scale percentage in ten-thousandths (e.g. 71.25% -> 71,2501).
// Color and opacity tracks are independent. Each missing track takes its
// endpoints from color and color2. Midpoints belong to the left stop.
inline constexpr size_t MaxGradientStops = 64;
// A crop can preserve a ramp that is much larger than the new canvas.
inline constexpr int MaxGradientScale = 65536;

inline bool LegacyGradient(LayerAdjustment const& gradient) {
	return gradient.kind == AdjustmentKind::Gradient &&
		gradient.gradient_colors.empty() && gradient.gradient_opacity.empty() &&
		std::all_of(gradient.values.begin() + 4, gradient.values.end(), [](int value) { return !value; });
}

inline bool ValidGradientStops(std::span<GradientStop const> stops) {
	if (stops.empty()) return true;
	if (stops.size() < 2 || stops.size() > MaxGradientStops) return false;
	int previous = 0;
	for (auto const& stop : stops) {
		if (stop.position < previous || stop.position > 4096 || stop.midpoint < 1 || stop.midpoint > 99) return false;
		previous = stop.position;
	}
	return true;
}

inline bool ValidGradient(LayerAdjustment const& gradient) {
	auto const& v = gradient.values;
	return gradient.kind == AdjustmentKind::Gradient && v[0] >= 0 && v[0] <= 4 &&
		v[1] >= -360 && v[1] <= 360 && v[4] >= -99 && v[4] <= 99 &&
		v[2] >= 0 && v[2] <= MaxGradientScale && v[11] >= 0 && v[11] <= 10000 &&
		(v[2] > 0 || v[11] > 1) && (v[2] < MaxGradientScale || v[11] <= 1) &&
		(v[11] || v[2] <= 1000) &&
		v[5] >= -1000000 && v[5] <= 1000000 && v[6] >= -1000000 && v[6] <= 1000000 &&
		v[7] >= 0 && v[7] <= 3 && v[10] >= 0 && v[10] <= 100 &&
		(v[3] == 0 || v[3] == 1) && (v[8] == 0 || v[8] == 1) && (v[9] == 0 || v[9] == 1) &&
		ValidGradientStops(gradient.gradient_colors) && ValidGradientStops(gradient.gradient_opacity);
}

LayerAdjustment GradientFromDrag(PointF from, PointF to, int width, int height, LayerAdjustment gradient);
RectI GradientBounds(Layer const& layer, int width, int height);
std::pair<PointF, PointF> GradientEndpoints(LayerAdjustment const& gradient, RectI bounds);

// Map the gradient from one alignment box to another using a source-to-
// destination affine matrix in document pixels. Call after moving the mask.
struct GradientTransform {
	double xx = 1, xy = 0, dx = 0;
	double yx = 0, yy = 1, dy = 0;
};
void TransformGradient(LayerAdjustment& gradient, RectI before, RectI after, GradientTransform transform);
void RenderGradient(Layer& layer, int width, int height);

// Both rectangles are in document pixels. The preview samples region at
// target.width x target.height using target.adjustment and the full gradient
// alignment bounds. Only target.rgba is written. No layer mask copy needed.
void RenderGradientPreview(Layer& target, RectI bounds, RectI region);
std::vector<RGBA> GradientRamp(LayerAdjustment const& gradient, int samples);

// GRD v5 stores ramps independently of the shape, angle, interpolation
// method and other settings of the tool or fill using the preset.
struct GradientPreset {
	std::string name;
	std::vector<std::string> groups;
	LayerAdjustment gradient;
};

struct GradientLibrary {
	std::vector<GradientPreset> presets;
	size_t skipped_noise = 0;
};

inline constexpr size_t MaxGradientPresets = 2048;
inline constexpr size_t MaxGradientFileBytes = 32 * 1024 * 1024;
std::optional<GradientLibrary> ReadGrd(std::string_view data, RGBA foreground, RGBA background);
std::optional<std::string> WriteGrd(std::span<GradientPreset const> presets);

namespace ui {
void SetGradientPresetDirectory(wxString const& directory);
int ShowGradientPresets(wxWindow *button, LayerAdjustment const& original, LayerAdjustment& settings);
bool EditGradient(wxWindow *parent, LayerAdjustment& settings, std::function<void()> const& preview = {});
void DrawGradientStrip(wxDC& dc, wxRect const& rect, LayerAdjustment const& settings);
bool ShowGradientFillDialog(wxWindow *parent, Document& doc, bool creating,
	std::function<void()> const& refresh, wxWindow *canvas, double zoom);
} // namespace ui
} // namespace image_editor
