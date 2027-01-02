// Copyright (c) 2026, Aegisub-smzase contributors
//
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.

#pragma once

#include <functional>
#include <vector>
#include <wx/gdicmn.h>

class wxWindow;

namespace image_editor::ui {

class EditorButton;

// show opens a synchronous popup on owner at the given screen position.
void TrackEditorMenu(wxWindow *owner, std::vector<EditorButton*> const& buttons, int index,
	std::function<void(int, wxPoint)> const& show);

} // namespace image_editor::ui
