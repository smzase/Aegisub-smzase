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

#include "image_editor_dialogs.h"

class wxMenu;
class wxPanel;

namespace image_editor::ui {

struct ToolOptionsState;

inline constexpr int EditTypeCommand = 25100;
void AppendTypeCommands(wxMenu& menu, Document const *doc);
bool HandleTypeCommand(int id, wxWindow *parent, Document& doc, PreviewRefreshFn const& refresh);
wxPanel *TypeOptionsBar(wxWindow *parent, ToolOptionsState *opts, std::function<void(TypePanel)> open,
	PreviewRefreshFn color_changed = {}, std::function<Document *()> current = {}, PreviewRefreshFn refresh = {});

// A click edits existing text. Dragging a box sets the line length for paragraph text.
bool PlaceType(wxWindow *parent, Document& doc, ToolOptionsState& opts, PointF point, RectI box, bool force_new);

} // namespace image_editor::ui
