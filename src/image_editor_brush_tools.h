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

#include <memory>
#include <wx/gdicmn.h>
#include <wx/timer.h>

namespace image_editor::ui {

struct BrushInteraction {
	bool resizing = false;
	wxPoint origin;
	int original_size = 0;
	int original_hardness = 0;

	int smoothing = 0;
	bool pulled_string = false;
	bool catch_up = true;
	bool catch_up_at_end = true;
	bool adjust_for_zoom = true;
	wxRect smoothing_overlay;
	bool pressure_size = false;
	bool pressure_opacity = false;
	bool airbrush = false;
	BrushSymmetry symmetry = BrushSymmetry::Off;
	std::unique_ptr<wxTimer> timer;

#ifdef __WXMSW__
	unsigned pointer_id = 0;
	float pressure = 1.f;
#endif
};

} // namespace image_editor::ui
