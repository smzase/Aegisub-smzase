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

class wxMenu;
class wxWindow;

namespace image_editor::ui {

inline constexpr int SelectAndMaskCommand = 25200;
inline constexpr int LoadCompositeCommand = 25220; // RGB, followed by Red, Green, Blue
inline constexpr int StrokeSelectionCommand = 25224;
inline constexpr int DeleteAndFillSelectionCommand = 25225;

std::vector<uint8_t> CompositeChannel(Document const& doc, int channel);
void LoadLayerSelection(Document& doc, Layer const& layer, bool mask, SelectionOp op);
void AppendSelectionCommands(wxMenu& menu, Document const *doc);
void AppendSelectionContextMenu(wxMenu& menu, Document const& doc, bool can_repeat, bool can_fade);
bool HandleSelectionCommand(int id, wxWindow *parent, Document& doc, std::function<void()> const& refresh,
	RGBA foreground = {});

} // namespace image_editor::ui
