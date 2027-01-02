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

#include <wx/bitmap.h>

namespace image_editor::ui {

struct FrameState {
	FrameShape shape = FrameShape::Rectangle;
	bool use_layer = true;
	bool fill = true;

	// The document keeps the committed frame. A drag only changes these
	// preview bounds until button up, so Esc and lost capture are reversible.
	bool active = false;
	int handle = -1;
	int layer_id = -1;
	int history = -1;
	PointF start;
	RectI box, image;
	wxBitmap preview;
	bool background_cached = false;
};

} // namespace image_editor::ui
