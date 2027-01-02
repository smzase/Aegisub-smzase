// Copyright (c) 2026, Aegisub-smzase contributors
//
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.

#pragma once

#include <span>
#include <vector>

class wxMenu;
class wxWindow;

namespace image_editor {
class Document;

namespace ui {
bool HandleLayerCommand(int id, wxWindow *parent, Document& doc, std::vector<int>& selected_layer_ids);
void AppendMergeCommand(wxMenu& menu, Document const *doc, std::vector<int> const& selected_layer_ids);
void AppendArrangeCommands(wxMenu& menu, Document const *doc, std::vector<int> const& selected_layer_ids);
bool ReplayLayerCommand(int id, Document& doc, std::span<int const> parameters);
} // namespace ui
} // namespace image_editor
