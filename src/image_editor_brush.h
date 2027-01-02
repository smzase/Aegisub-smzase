// Copyright (c) 2026, Aegisub-smzase contributors
//
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.

#pragma once

#include "image_editor_doc.h"

#include <wx/bitmap.h>
#include <wx/gdicmn.h>
#include <wx/string.h>

class wxWindow;

namespace image_editor::ui {

bool ShowBrushSettings(wxWindow *parent, BrushSettings& brush, wxString const& directory);
bool ShowBrushPicker(wxWindow *parent, wxPoint screen_pos, BrushSettings& brush, wxString const& directory);
wxBitmap BrushTipIcon(BrushSettings const& brush, int pixels);

} // namespace image_editor::ui
