// Copyright (c) 2026, Aegisub-smzase contributors
// Distributed under the same ISC license as image_editor_canvas.h.

#pragma once

#include "image_editor_doc.h"

#include <memory>

class wxWindow;

namespace image_editor::ui {

struct PatchOptions {
	bool destination = false;
	bool content_aware = false;
	bool transparent = false;
	bool all_layers = false;
	int diffusion = 5;
	int structure = 4;
	int color = 0;
};

struct PatchDrag;
struct PatchState {
	std::shared_ptr<PatchDrag> active;
	PatchOptions options;
	int pupil_size = 50;
	int darken_amount = 50;
};

// Offsets are measured from the current selection. In Source mode the
// dragged outline supplies pixels. In Destination mode it receives them.
bool ApplyPatch(Document& doc, int dx, int dy, PatchOptions const& options, wxWindow *parent = nullptr);
// A single pixel is a click. Larger rectangles bound the pupil search.
bool ApplyRedEye(Document& doc, RectI area, int pupil_size, int darken_amount);

} // namespace image_editor::ui
