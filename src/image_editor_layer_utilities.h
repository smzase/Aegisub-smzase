// Copyright (c) 2026, Aegisub-smzase contributors
//
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.

#pragma once

#include <vector>

class wxMenu;
class wxWindow;

namespace image_editor {
class Document;

namespace ui {
void AppendLayerUtilities(wxMenu& menu, Document const *doc, std::vector<int> const& selected);
bool HandleLayerUtility(int id, wxWindow *parent, Document& doc, std::vector<int>& selected);
} // namespace ui
} // namespace image_editor
