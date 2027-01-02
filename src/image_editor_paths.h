// Copyright (c) 2026, Aegisub-smzase contributors
//
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.

#pragma once

#include <functional>
#include <wx/gdicmn.h>

class wxPanel;
class wxWindow;

namespace image_editor {
class Document;
struct PointF;
namespace ui {
struct ToolOptionsState;

void MakeWorkPathFromSelection(wxWindow *parent, Document& doc);
bool ShowPathCanvasMenu(wxWindow *parent, wxPoint position, Document& doc,
	ToolOptionsState& options, PointF at, double zoom, std::function<void()> const& refresh);

wxPanel *BuildPathsPanel(wxWindow *parent, std::function<Document *()> doc,
	ToolOptionsState& options, std::function<bool()> finish, std::function<void()> refresh);

} // namespace ui
} // namespace image_editor
