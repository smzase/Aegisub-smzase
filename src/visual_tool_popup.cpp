// Copyright (c) 2026, Aegisub contributors
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.

#include "visual_tool_popup.h"

#include <algorithm>
#include <utility>
#include <wx/dcmemory.h>
#include <wx/image.h>
#include <wx/region.h>
#include <wx/settings.h>

#ifdef __WXMSW__
#include <wx/msw/wrapwin.h>
#include <dwmapi.h>
#if wxCHECK_VERSION(3, 3, 4)
#include <wx/msw/uxtheme.h>
#endif
#endif

namespace {
	// Decorate only the subtoolbar bitmap, not the shared command icon. Let
	// the original bundle choose the physical size, including on DPI changes.
	class MenuIcon final : public wxBitmapBundleImpl {
		wxBitmapBundle icon;
	public:
		explicit MenuIcon(wxBitmapBundle const& source) : icon(source) { }
		wxSize GetDefaultSize() const override { return icon.GetDefaultSize(); }
		wxSize GetPreferredBitmapSizeAtScale(double scale) const override {
			return icon.GetPreferredBitmapSizeAtScale(scale);
		}
		wxBitmap GetBitmap(wxSize const& size) override {
			auto bitmap = icon.GetBitmap(size);
			int height = (std::min(size.x, size.y) + 3) / 6;
			if (!bitmap.IsOk() || height < 2) return bitmap;
			auto image = bitmap.ConvertToImage();
			if (!image.HasAlpha()) image.InitAlpha();
			auto ink = wxSystemSettings::GetColour(wxSYS_COLOUR_BTNTEXT);
			int gap = std::max(1, height / 3);
			// Leave a transparent gap so the arrow stays distinct even on
			// the checked button background and over a filled drawing.
			for (int row = -gap; row < height; ++row) {
				int y = size.y - height + row;
				int left = size.x - (2 * height - 1) + row;
				int right = size.x - 1 - row;
				for (int x = std::max(0, left - gap); x < size.x; ++x) {
					bool arrow = row >= 0 && x >= left && x <= right;
					if (arrow) image.SetRGB(x, y, ink.Red(), ink.Green(), ink.Blue());
					image.SetAlpha(x, y, arrow ? 255 : 0);
				}
			}
			return wxBitmap(image);
		}
	};

	wxColour menu_background() {
#if defined(__WXMSW__) && wxCHECK_VERSION(3, 3, 4)
		// Use the same light/dark menu theme as wxMenuBar on Windows.
		auto theme = wxUxThemeHandle::NewAtStdDPI(L"LightMode_ImmersiveStart::Menu;Menu",
			L"DarkMode_ImmersiveStart::Menu;Menu");
		if (theme) {
			auto colour = theme.GetColour(MENU_POPUPBACKGROUND, TMT_FILLCOLOR);
			if (colour.IsOk()) return colour;
		}
#endif
		return wxSystemSettings::GetColour(wxSYS_COLOUR_MENU);
	}

	void round_corners(wxPopupTransientWindow *panel) {
#if defined(__WXMSW__) && defined(DWMWA_COLOR_NONE)
		// Prefer native menu corners: a window region disables DWM shadows.
		auto hwnd = static_cast<HWND>(panel->GetHandle());
		auto corners = DWMWCP_ROUNDSMALL;
		if (SUCCEEDED(DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corners, sizeof corners))) {
			COLORREF border = DWMWA_COLOR_NONE;
			DwmSetWindowAttribute(hwnd, DWMWA_BORDER_COLOR, &border, sizeof border);
			return;
		}
#endif
		// SetShape(path) adds its own outline on some ports. A region only clips.
		auto size = panel->GetSize();
		wxBitmap mask(size);
		wxMemoryDC dc(mask);
		dc.SetBackground(*wxBLACK_BRUSH);
		dc.Clear();
		dc.SetPen(*wxTRANSPARENT_PEN);
		dc.SetBrush(*wxWHITE_BRUSH);
		dc.DrawRoundedRectangle(wxRect(size), panel->FromDIP(4));
		dc.SelectObject(wxNullBitmap);
		panel->SetShape(wxRegion(mask, *wxBLACK));
	}
}

wxBitmapBundle VisualToolPopup::WithMenuArrow(wxBitmapBundle const& icon) {
	if (!icon.IsOk()) return icon;
	return wxBitmapBundle::FromImpl(new MenuIcon(icon));
}

void VisualToolPopup::BindToTool(wxToolBar *bar, int id, std::function<void()> on_open) {
	button_id = id;
	open = std::move(on_open);
	bar->Bind(wxEVT_TOOL_RCLICKED, &VisualToolPopup::OnToolClick, this, id);
#ifdef __WXMSW__
	bar->Bind(wxEVT_LEFT_DCLICK, &VisualToolPopup::OnDoubleClick, this);
#else
	// Native toolbar buttons on GTK and Cocoa can consume mouse events and
	// send the toolbar only the individual tool commands.
	bar->Bind(wxEVT_TOOL, &VisualToolPopup::OnToolClick, this);
#endif
}

#ifdef __WXMSW__
void VisualToolPopup::OnDoubleClick(wxMouseEvent& event) {
	auto bar = static_cast<wxToolBar *>(event.GetEventObject());
	auto tool = bar->FindToolForPosition(event.GetX(), event.GetY());
	if (tool && tool->GetId() == button_id && tool->IsEnabled()) open();
	else event.Skip();
}
#endif

void VisualToolPopup::OnToolClick([[maybe_unused]] wxCommandEvent& event) {
#ifndef __WXMSW__
	auto previous = last_click;
	last_click = {};
	if (event.GetEventType() == wxEVT_TOOL) {
		if (event.GetId() != button_id) return event.Skip();
		auto now = std::chrono::steady_clock::now();
		auto interval = std::chrono::milliseconds(wxSystemSettings::GetMetric(wxSYS_DCLICK_MSEC));
		if (previous == std::chrono::steady_clock::time_point{} || now - previous > interval) {
			last_click = now;
			return event.Skip();
		}
	}
#endif
	open();
}

void VisualToolPopup::Close() {
	if (!window) return;
	if (window->IsShown()) window->Dismiss();
	window->Destroy();
	window.Release();
}

wxPopupTransientWindow *VisualToolPopup::Create(wxToolBar *bar) {
	Close();
	auto panel = new wxPopupTransientWindow(bar, wxBORDER_NONE | wxFRAME_SHAPED | wxPU_CONTAINS_CONTROLS);
	window = panel;
	panel->SetBackgroundColour(menu_background());
	panel->SetForegroundColour(wxSystemSettings::GetColour(wxSYS_COLOUR_MENUTEXT));
	panel->Bind(wxEVT_CHAR_HOOK, [panel](wxKeyEvent& event) {
		switch (event.GetKeyCode()) {
			case WXK_ESCAPE: case WXK_RETURN: case WXK_NUMPAD_ENTER:
				panel->Dismiss();
				break;
			default: event.Skip();
		}
	});
	return panel;
}

void VisualToolPopup::Show(wxToolBar *bar, wxSizer *layout) {
	window->SetSizerAndFit(layout);
	// wxToolBar has no portable GetToolRect. Hit-test the centre column
	// to account for native button padding, separators and DPI scaling.
	auto size = bar->GetClientSize();
	int y = 0;
	for (; y < size.y; ++y) {
		auto tool = bar->FindToolForPosition(size.x / 2, y);
		if (tool && tool->GetId() == button_id) break;
	}
	if (y == size.y) y = bar->ScreenToClient(wxGetMousePosition()).y;
	window->Position(bar->ClientToScreen(wxPoint(0, y)), wxSize(size.x, 0));
	round_corners(window);
	window->Popup();
}
