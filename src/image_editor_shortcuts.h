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

#include "image_editor_ui_theme.h"

#include <functional>
#include <map>
#include <vector>

class wxMenu;

namespace image_editor::ui {

class EditorShortcuts {
	struct Entry {
		int id, original;
		wxString label, section, path;
	};
	struct Binding {
		int original, assigned;
		bool operator==(Binding const&) const = default;
	};
	using Overrides = std::map<int, Binding>;
	class Dialog;

	wxString profile;
	std::vector<Entry> entries;
	Overrides overrides;
	void Add(Entry entry);
	bool Save(Overrides const& changes) const;

public:
	void Load(wxString const& directory);
	void AddMenu(wxMenu& menu, wxString const& title);
	void AddTool(ToolId tool, int key);
	bool Edit(wxWindow *parent);
	void Apply(wxMenu& menu) const;
	wxString ToolLabel(ToolId tool) const;
	bool Modified(int id) const;
	static bool IsEnabled(wxMenu& menu, int id);
	bool Handle(wxKeyEvent& event, std::function<void(int)> const& command,
		std::function<void(ToolId)> const& select_tool) const;
};

} // namespace image_editor::ui
