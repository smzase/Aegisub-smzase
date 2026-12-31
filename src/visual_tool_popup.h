// Copyright (c) 2026, Aegisub contributors
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.

#pragma once

#include <chrono>
#include <functional>
#include <wx/popupwin.h>
#include <wx/radiobut.h>
#include <wx/sizer.h>
#include <wx/toolbar.h>
#include <wx/weakref.h>

// A tool can be replaced while its toolbar stays alive, or the toolbar can
// be destroyed first when the video is detached. Don't own a raw window.
class VisualToolPopup final : public wxEvtHandler {
	wxWeakRef<wxPopupTransientWindow> window;
	int button_id = wxID_NONE;
	std::function<void()> open;
	void OnToolClick(wxCommandEvent& event);
#ifdef __WXMSW__
	void OnDoubleClick(wxMouseEvent& event);
#else
	std::chrono::steady_clock::time_point last_click{};
#endif

public:
	~VisualToolPopup() override { Close(); }

	static wxBitmapBundle WithMenuArrow(wxBitmapBundle const& icon);
	void BindToTool(wxToolBar *bar, int id, std::function<void()> on_open);
	wxPopupTransientWindow *Create(wxToolBar *bar);
	void Show(wxToolBar *bar, wxSizer *layout);
	void Close();

	template<class Callback>
	void AddModes(wxSizer *layout, wxString const& first, wxString const& second, bool use_first, Callback change) {
		auto modes = new wxBoxSizer(wxHORIZONTAL);
		auto a = new wxRadioButton(window, wxID_ANY, first, wxDefaultPosition, wxDefaultSize, wxRB_GROUP);
		auto b = new wxRadioButton(window, wxID_ANY, second);
		a->SetValue(use_first);
		b->SetValue(!use_first);
		a->Bind(wxEVT_RADIOBUTTON, [change](wxCommandEvent&) { change(true); });
		b->Bind(wxEVT_RADIOBUTTON, [change](wxCommandEvent&) { change(false); });
		modes->Add(a, 1, wxRIGHT, window->FromDIP(12));
		modes->Add(b, 1);
		layout->Add(modes, 0, wxEXPAND | wxALL, window->FromDIP(10));
	}
};
