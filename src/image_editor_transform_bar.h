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

#include "image_editor_canvas.h"
#include "image_editor_controls.h"

#include <array>
#include <vector>

namespace image_editor::ui {

class TransformBar final : public wxPanel {
public:
	TransformBar(wxWindow *parent, PsCanvasPanel *target);
	void Sync();

private:
	PsCanvasPanel *canvas;
	EditorCheck *show_pivot;
	wxPanel *anchor_grid;
	EditorButton *relative;
	EditorButton *link;
	EditorButton *warp;
	EditorButton *puppet;
	EditorButton *content_aware;
	EditorChoice *method;
	wxWindow *interpolation_label;
	std::vector<wxPanel *> dividers;
	std::array<wxTextCtrl *, 7> inputs{};
	std::array<float, 7> values{};
	std::array<wxString, 7> displayed{};
	TransformMode previous_mode = TransformMode::Free;
	PointF origin;
	bool relative_position = false;
	bool compact = false;
	int full_width = 0;
	int layout_width = -1;
	int anchor = -1;
	int drag_x = 0;
	float drag_value = 0.f;

	void AddField(wxBoxSizer *row, TransformField field, wxString const& label, wxString const& tip);
	void ResizeFields();
	float DisplayValue(TransformField field) const;
	void ChangeValue(TransformField field, float value, bool record = true);
	void CommitInput(TransformField field);
};

} // namespace image_editor::ui
