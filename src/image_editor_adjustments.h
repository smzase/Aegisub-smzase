// Copyright (c) 2026, Aegisub-smzase contributors
//
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.

#pragma once

#include <functional>

class wxMenu;
class wxWindow;

namespace image_editor {
class Document;

namespace ui {
class PsCanvasPanel;

enum {
	ID_NEW_ADJUSTMENT_LAYER = 25000,
	ID_EDIT_ADJUSTMENT_LAYER = 25090,
	ID_TOGGLE_CLIPPING_MASK,
	ID_RASTERIZE_FILL_LAYER
};

void AppendNewAdjustmentCommands(wxMenu& menu, Document const *doc);
void AppendAdjustmentCommands(wxMenu& menu, Document const *doc);
bool HandleAdjustmentCommand(int id, wxWindow *parent, Document& doc, PsCanvasPanel& canvas,
	std::function<void()> const& refresh, std::function<void()> const& preview);

} // namespace ui
} // namespace image_editor
