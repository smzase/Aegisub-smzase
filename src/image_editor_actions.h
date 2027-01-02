// Copyright (c) 2026, Aegisub-smzase contributors
//
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.

#pragma once

#include "image_editor_doc.h"

#include <wx/string.h>

class wxMenu;
class wxWindow;

namespace image_editor::ui {

class PsCanvasPanel;

inline constexpr int ActionsCommand = 25600;
// One thousandth of one percent. Even a 1-pixel input enlarged to 8192 fits in an int.
inline constexpr int ActionPercentScale = 1000;

// Dialogs submit their final values only after the user accepts the edit.
void CaptureActionParameters(std::vector<int> values);

class EditorActions {
	struct State;
	std::unique_ptr<State> state;

public:
	EditorActions();
	~EditorActions();
	void SetDirectory(wxString const& path);
	void SetCanvas(PsCanvasPanel *canvas);
	void AppendActionCommands(wxMenu& menu, Document const *doc);
	bool HandleCommand(int id, wxWindow *parent, Document *doc, std::function<void(int)> const& run,
		std::function<void()> const& refresh, std::function<void(Document *)> const& batch_document);

	class Recording {
		friend class EditorActions;
		State *owner;
		Document const *doc;
		int command;
		uintptr_t previous_state = 0;
		std::vector<int> parameters;
		Recording(State *owner, int command, Document const *doc);
	public:
		Recording(Recording const&) = delete;
		~Recording();
	};
	Recording Record(int id, Document const *doc);
	void RecordGradient(Document const& doc, bool create);
};

} // namespace image_editor::ui
