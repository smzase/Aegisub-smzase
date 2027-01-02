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

namespace image_editor::ui {

struct MagneticState {
	int width = 10;
	int contrast = 10;
	int frequency = 57;
	bool active = false;
	bool closing = false;
	bool resuming = false;
	SelectionOp operation = SelectionOp::Replace;
	uintptr_t snapshot = 0;
	PointF pointer;
	float distance = 0;
	std::vector<PointF> path;
	std::vector<size_t> anchors;

	// A moving neighbourhood of composited, premultiplied pixels. Screen
	// decoration (especially the transparency grid) must not attract the path.
	RectI area;
	std::vector<uint8_t> pixels;
};

} // namespace image_editor::ui
