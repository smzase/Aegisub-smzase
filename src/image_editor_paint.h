// Copyright (c) 2026, Aegisub-smzase contributors
// Distributed under the same ISC license as image_editor_canvas.h.

#pragma once

#include "image_editor_doc.h"

#include <memory>
#include <optional>

namespace image_editor::ui {

enum class ToolId;
struct PaintStroke;

bool IsPaintTool(ToolId tool);

struct PaintState {
	std::shared_ptr<PaintStroke> active;
	struct Sampling {
		int source = 0; // Continuous, once, background swatch
		int tolerance = 30;
		bool contiguous = true;
	};
	Sampling erase, replace;
	bool protect_foreground = false;
	int replace_mode = 0;
	bool antialias = true;

	int wet = 50, load = 50, mix = 50;
	bool auto_load = true, auto_clean = true;
	bool mixer_all = false;
	std::optional<RGBA> reservoir;

	std::optional<PointF> source, offset;
	bool aligned = true, heal_all = false;
	int diffusion = 5;
};

} // namespace image_editor::ui
