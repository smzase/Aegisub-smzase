// Copyright (c) 2026, Aegisub-smzase contributors
//
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.

#pragma once

#include "image_editor_doc.h"

#include <functional>
#include <wx/string.h>

class wxWindow;

namespace image_editor::ui {

void SetPatternDirectory(wxString const& directory);
void DefinePattern(wxWindow *parent, Document const& doc);
bool CanFill(Document const& doc);
bool QuickFill(Document& doc, RGBA color, bool preserve = false, SelectionMask const *path = nullptr);
bool ShowFillDialog(wxWindow *parent, Document& doc, RGBA foreground, RGBA background,
	std::function<void()> const& refresh, SelectionMask const *path = nullptr);
bool ReplayFill(Document& doc, std::span<int const> values);

} // namespace image_editor::ui
