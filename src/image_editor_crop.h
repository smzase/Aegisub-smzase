// Copyright (c) 2026, Aegisub-smzase contributors
//
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.
//
// THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
// WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
// MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
// ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
// WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
// ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
// OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.

#pragma once

#include "image_editor_doc.h"

#include <vector>
#include <wx/graphics.h>
#include <wx/panel.h>
#include <wx/weakref.h>

namespace image_editor::ui {

struct CropOptions {
	struct Dimensions {
		int preset = 0;
		double width = 0, height = 0;
		double Ratio() const { return height > 0 ? width / height : 0; }
	};
	struct Step {
		RectI rect;
		Dimensions dimensions;
		double rotation;
	};
	enum class Overlay { Thirds, Grid, Diagonal, Triangle, Golden, Spiral, Count };
	enum class Visibility { Always, Dragging, Never };

	Dimensions dimensions;
	Overlay overlay = Overlay::Thirds;
	Visibility visibility = Visibility::Always;
	int orientation = 0;
	int shield = 75;
	int canvas_width = 0, canvas_height = 0;
	bool straighten = false;
	double rotation = 0; // Radians, clockwise about the canvas centre
	double line_rotation = 0;
	wxGraphicsBitmap preview;
	wxWeakRef<wxPanel> bar;
	std::vector<Step> history;
	int step = -1;
};

} // namespace image_editor::ui
