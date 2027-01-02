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

#include <algorithm>
#include <memory>
#include <wx/button.h>
#include <wx/checkbox.h>
#include <wx/control.h>
#include <wx/dcbuffer.h>
#include <wx/graphics.h>
#include <wx/menu.h>
#include <wx/odcombo.h>
#include <wx/panel.h>
#include <wx/sizer.h>
#include <wx/popupwin.h>
#include <cmath>
#include <wx/spinctrl.h>
#include <wx/textctrl.h>
#ifdef __WXMSW__
#include <wx/msw/dc.h>
#endif

namespace image_editor::ui {

class EditorMenu final : public wxMenu {
#if defined(__WXMSW__) && wxUSE_OWNER_DRAWN
	wxBrush background{kPanelBodyBg};
	class Separator final : public wxMenuItem {
	public:
		explicit Separator(wxMenu *menu) : wxMenuItem(menu, wxID_SEPARATOR, {}, {}, wxITEM_SEPARATOR) {}
		bool OnDrawItem(wxDC& dc, wxRect const& rect, wxODAction, wxODStatus) override {
			dc.SetPen(*wxTRANSPARENT_PEN);
			dc.SetBrush(wxBrush(kPanelBodyBg));
			dc.DrawRectangle(rect);
			dc.SetPen(wxPen(kPanelBorder));
			int y = rect.y + rect.height / 2;
			dc.DrawLine(rect.x + 5, y, rect.GetRight() - 5, y);
			return true;
		}
	};

	wxMenuItem *DoAppend(wxMenuItem *item) override {
		item->SetBackgroundColour(kPanelBodyBg);
		item->SetTextColour(kTextPrimary);
		return wxMenu::DoAppend(item);
	}
public:
	EditorMenu() {
		MENUINFO info{};
		info.cbSize = sizeof(info);
		info.fMask = MIM_BACKGROUND;
		info.hbrBack = static_cast<HBRUSH>(background.GetResourceHandle());
		::SetMenuInfo(static_cast<HMENU>(GetHMenu()), &info);
	}
	wxMenuItem *AppendSeparator() { return Append(new Separator(this)); }
#endif
};

inline wxFont EditorFont(wxWindow *win, int height) {
	wxFont font = win->GetFont();
	font.SetPixelSize(wxSize(0, win->FromDIP(height + 1)));
	return font;
}

inline void ClearPanel(wxDC& dc, wxColour const& background) {
	dc.SetBackground(wxBrush(background));
	dc.Clear();
	dc.SetPen(*wxTRANSPARENT_PEN);
}

inline void DrawBadge(wxDC& dc, wxRect rect) {
	dc.SetPen(*wxTRANSPARENT_PEN);
	dc.SetBrush(wxBrush(kPsBadgeBg));
	dc.DrawRoundedRectangle(rect, rect.width * 0.18);
	wxFont font = dc.GetFont().Bold();
	font.SetFaceName("Segoe UI");
	font.SetPixelSize(wxSize(0, rect.height * 4 / 5));
	dc.SetFont(font);
	dc.SetTextForeground(kPsBadgeFg);
	dc.DrawLabel("Ps", rect, wxALIGN_CENTER);
}

inline wxBitmap CaretIcon(int size) {
	return MakeSvgIcon(R"(<path d="M5 9l7 7 7-7" fill="none" stroke="#bcbcbc" stroke-width="2.5" stroke-linecap="round"/>)", size);
}

enum class ButtonStyle { Flat, Outline, Primary, Tool, Swatch, Check, Close };

// Keep native focus, accessibility, keyboard activation and dialog default handling.
class EditorButton : public wxButton {
	ButtonStyle kind;
	bool hover = false;
	bool selected = false;
public:
	EditorButton(wxWindow *parent, wxWindowID id, wxString const& label, ButtonStyle style,
		wxSize dip_size = wxDefaultSize)
	: wxButton(parent, id, label, wxDefaultPosition, parent->FromDIP(dip_size), wxBORDER_NONE | wxBU_EXACTFIT)
	, kind(style) {
		SetFont(parent->GetFont());
		SetBackgroundColour(style == ButtonStyle::Primary ? kAccentBlue : parent->GetBackgroundColour());
		SetForegroundColour(kTextPrimary);
		if (dip_size.x < 0) dip_size.x = ToDIP(GetTextExtent(label).x) + 20;
		if (dip_size.y < 0) dip_size.y = 23;
		SetMinSize(FromDIP(dip_size));
		Bind(wxEVT_ENTER_WINDOW, [this](wxMouseEvent& e) { hover = true; Refresh(); e.Skip(); });
		Bind(wxEVT_LEAVE_WINDOW, [this](wxMouseEvent& e) { hover = false; Refresh(); e.Skip(); });
#ifdef __WXMSW__
		MakeOwnerDrawn();
#endif
	}

	void SetSelected(bool value) {
		if (selected == value) return;
		selected = value;
		Refresh(false);
	}

#ifdef __WXMSW__
	bool MSWOnDraw(WXDRAWITEMSTRUCT *item) override {
		auto *draw = reinterpret_cast<DRAWITEMSTRUCT *>(item);
		auto size = GetClientSize();
		wxDCTemp dc(reinterpret_cast<WXHDC>(draw->hDC), size);
		wxColour bg = GetParent()->GetBackgroundColour();
		dc.SetBrush(wxBrush(bg));
		dc.SetPen(*wxTRANSPARENT_PEN);
		dc.DrawRectangle(wxRect(size));
		bool hot = hover && IsEnabled();
		bool down = draw->itemState & ODS_SELECTED;
		bool focus = (draw->itemState & (ODS_FOCUS | ODS_NOFOCUSRECT)) == ODS_FOCUS;
		wxColour fill = GetBackgroundColour();
		wxColour ink = IsEnabled() ? GetForegroundColour() : kTextDim;
		wxPen edge = *wxTRANSPARENT_PEN;
		int radius = FromDIP(3);
		switch (kind) {
		case ButtonStyle::Primary:
			fill = hot ? kAccentBlueHover : kAccentBlue;
			radius = size.y / 2;
			break;
		case ButtonStyle::Outline:
			edge = wxPen(ink, 2);
			if (hot) { fill = ink; ink = bg; }
			radius = size.y / 2;
			break;
		case ButtonStyle::Tool:
			edge = wxPen(hot ? kTextMuted : kInputBorder);
			if (hot) fill = kToolHoverBg;
			break;
		case ButtonStyle::Swatch:
			edge = wxPen(hot ? kTextPrimary : kInputBorder);
			break;
		case ButtonStyle::Close:
			if (hot) fill = wxColour(196, 43, 28);
			radius = 0;
			break;
		default:
			if (hot && kind != ButtonStyle::Check) fill = bg.ChangeLightness(125);
		}
		if (down) fill = fill.ChangeLightness(78);
		if (selected && kind != ButtonStyle::Check) fill = kToolActiveBg;
		if (focus) edge = wxPen(wxColour(76, 158, 248));
		if (auto gc = std::unique_ptr<wxGraphicsContext>(wxGraphicsContext::CreateFromNativeHDC(reinterpret_cast<WXHDC>(draw->hDC)))) {
			gc->SetBrush(wxBrush(fill));
			gc->SetPen(edge);
			double pad = edge.GetStyle() == wxPENSTYLE_TRANSPARENT ? 0.0 : edge.GetWidth() * 0.5;
			gc->DrawRoundedRectangle(pad, pad, size.x - 2 * pad, size.y - 2 * pad, radius);
		}
		else {
			dc.SetBrush(wxBrush(fill));
			dc.SetPen(edge);
			dc.DrawRoundedRectangle(wxRect(size), radius);
		}
		dc.SetFont(GetFont());
		dc.SetTextForeground(ink);
		wxRect label(size);
		if (kind == ButtonStyle::Check) {
			int side = FromDIP(11);
			wxRect box(FromDIP(1), (size.y - side) / 2, side, side);
			dc.SetPen(wxPen(hot ? kTextPrimary : kTextDim));
			dc.SetBrush(wxBrush(selected ? kTextPrimary : bg.ChangeLightness(85)));
			dc.DrawRoundedRectangle(box, 2);
			if (selected) {
				dc.SetPen(wxPen(kToolActiveBg, 2));
				dc.DrawLine(box.x + 2, box.y + side/2, box.x + side*2/5, box.y + side-3);
				dc.DrawLine(box.x + side*2/5, box.y + side-3, box.GetRight()-1, box.y+2);
			}
			label.x += FromDIP(16);
			label.width -= FromDIP(16);
		}
		auto bitmap = GetBitmap();
		if (bitmap.IsOk()) {
			if (!IsEnabled()) bitmap = bitmap.ConvertToDisabled();
			dc.DrawBitmap(bitmap, (size.x - bitmap.GetWidth()) / 2, (size.y - bitmap.GetHeight()) / 2, true);
		}
		else dc.DrawLabel(GetLabelText(), label, wxALIGN_CENTER);
		return true;
	}
#endif
};

inline EditorButton *IconButton(wxWindow *parent, wxBitmap const& bmp, wxString const& tip,
	wxSize size = wxSize(22, 22), ButtonStyle style = ButtonStyle::Flat) {
	auto *button = new EditorButton(parent, wxID_ANY, {}, style, size);
	button->SetBitmap(bmp);
	button->SetName(tip);
	button->SetToolTip(tip);
	button->SetMinSize(parent->FromDIP(size));
	return button;
}

#ifdef __WXMSW__
class EditorCheck final : public EditorButton {
	bool checked = false;
public:
	EditorCheck(wxWindow *parent, wxWindowID id, wxString const& label)
	: EditorButton(parent, id, label, ButtonStyle::Check, wxSize(-1, 19)) {
		Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
			SetValue(!checked);
			wxCommandEvent event(wxEVT_CHECKBOX, GetId());
			event.SetEventObject(this);
			event.SetInt(checked);
			ProcessWindowEvent(event);
		});
	}
	void SetValue(bool v) { checked = v; SetSelected(v); }
	bool GetValue() const { return checked; }
};

#else
using EditorCheck = wxCheckBox;
#endif

class EditorChoice final : public wxOwnerDrawnComboBox {
public:
	EditorChoice(wxWindow *parent, wxArrayString const& items, wxSize size = wxDefaultSize)
	: wxOwnerDrawnComboBox(parent, wxID_ANY, {}, wxDefaultPosition, size, items, wxCB_READONLY | wxBORDER_NONE) {
		SetFont(parent->GetFont());
		SetBackgroundColour(kInputBg);
		SetForegroundColour(kTextPrimary);
		SetBackgroundStyle(wxBG_STYLE_PAINT);
		auto caret = CaretIcon(FromDIP(14));
		SetButtonBitmaps(caret);
		Bind(wxEVT_PAINT, [this, caret](wxPaintEvent&) {
			wxAutoBufferedPaintDC dc(this);
			ClearPanel(dc, GetParent()->GetBackgroundColour());
			wxRect rect(GetClientSize());
			dc.SetBrush(wxBrush(GetBackgroundColour()));
			dc.SetPen(wxPen(HasFocus() ? kAccentBlue : kInputBorder));
			dc.DrawRoundedRectangle(rect, FromDIP(2));
			dc.DrawBitmap(caret, rect.width - FromDIP(17), (rect.height - caret.GetHeight())/2, true);
			rect.width -= FromDIP(15);
			rect.x += FromDIP(2);
			OnDrawItem(dc, rect, GetSelection(), wxODCB_PAINTING_CONTROL);
		});
		SetButtonPosition(FromDIP(19));
		SetPopupMaxHeight(FromDIP(380));
		if (!items.empty()) SetSelection(0);
		if (size.y <= 0) size.y = FromDIP(22);
		SetMinSize(size);
	}

	void OnDrawBackground(wxDC& dc, wxRect const& rect, int, int flags) const override {
		bool list_selection = !(flags & wxODCB_PAINTING_CONTROL) && (flags & wxODCB_PAINTING_SELECTED);
		dc.SetBrush(wxBrush(list_selection ? kAccentBlue : GetBackgroundColour()));
		dc.SetPen(*wxTRANSPARENT_PEN);
		dc.DrawRectangle(rect);
	}
	void OnDrawItem(wxDC& dc, wxRect const& rect, int item, int) const override {
		if (item < 0) return;
		dc.SetFont(GetFont());
		dc.SetTextForeground(IsEnabled() ? kTextPrimary : kTextMuted);
		wxRect area = rect;
		area.Deflate(FromDIP(4), 0);
		if (area.width <= 0) return;
		dc.DrawLabel(wxControl::Ellipsize(GetString(item), dc, wxELLIPSIZE_END, area.width), area, wxALIGN_CENTER_VERTICAL);
	}
	wxCoord OnMeasureItem(size_t) const override { return FromDIP(22); }
};

class EditorSlider final : public wxPanel {
	int value, low, high;
	int TrackWidth() const { return std::max(1, GetClientSize().x - 2 * FromDIP(7)); }
	void Change(int next, bool commit = false) {
		next = std::clamp(next, low, high);
		if (!commit && value == next) return;
		SetValue(next);
		wxCommandEvent event(wxEVT_SLIDER, GetId());
		event.SetEventObject(this);
		event.SetInt(value);
		ProcessWindowEvent(event);
	}
	void Drag(int x, bool commit = false) {
		double fraction = static_cast<double>(x - FromDIP(7)) / TrackWidth();
		Change(low + static_cast<int>(std::lround(fraction * (high - low))), commit);
	}
public:
	EditorSlider(wxWindow *parent, int initial, int min, int max)
	: wxPanel(parent, wxID_ANY, wxDefaultPosition, parent->FromDIP(wxSize(145, 22)), wxWANTS_CHARS)
	, value(initial), low(min), high(max) {
		SetBackgroundStyle(wxBG_STYLE_PAINT);
		SetMinSize(FromDIP(wxSize(55, 22)));
		Bind(wxEVT_PAINT, [this](wxPaintEvent&) {
			wxAutoBufferedPaintDC dc(this);
			ClearPanel(dc, GetParent()->GetBackgroundColour());
			int left = FromDIP(7), y = GetClientSize().y / 2 - FromDIP(3);
			int x = left + (value-low) * TrackWidth() / std::max(1, high-low);
			dc.SetBrush(wxBrush(kInputBg));
			dc.DrawRectangle(left, y, TrackWidth(), FromDIP(3));
			dc.SetPen(wxPen(kTextMuted));
			dc.DrawLine(left, y + FromDIP(3), left + TrackWidth(), y + FromDIP(3));
			int half = FromDIP(5);
			wxPoint thumb[] = {{x, y + 1}, {x - half, y + half + 2}, {x - half, y + half + 5},
				{x + half, y + half + 5}, {x + half, y + half + 2}};
			dc.SetPen(wxPen(kInputBg));
			dc.SetBrush(wxBrush(HasFocus() ? kTextPrimary : kTextMuted));
			dc.DrawPolygon(5, thumb);
		});
		Bind(wxEVT_LEFT_DOWN, [this](wxMouseEvent& e) { SetFocus(); CaptureMouse(); Drag(e.GetX()); });
		Bind(wxEVT_MOTION, [this](wxMouseEvent& e) { if (HasCapture()) Drag(e.GetX()); });
		Bind(wxEVT_LEFT_UP, [this](wxMouseEvent& e) {
			if (!HasCapture()) return;
			ReleaseMouse();
			Drag(e.GetX(), true);
		});
		Bind(wxEVT_MOUSE_CAPTURE_LOST, [this](wxMouseCaptureLostEvent&) { Change(value, true); });
		Bind(wxEVT_KEY_DOWN, [this](wxKeyEvent& e) {
			int step = e.ShiftDown() ? 10 : 1;
			switch (e.GetKeyCode()) {
			case WXK_LEFT: case WXK_DOWN: Change(value - step); break;
			case WXK_RIGHT: case WXK_UP: Change(value + step); break;
			case WXK_HOME: Change(low); break;
			case WXK_END: Change(high); break;
			default: e.Skip();
			}
		});
	}
	int GetValue() const { return value; }
	void SetValue(int next) {
		value = std::clamp(next, low, high);
		Refresh(false);
	}
};

// Numeric fields retain text selection and keyboard stepping. Only committed values
// emit a change, so typing a percentage creates a single history entry.
class EditorNumber final : public wxPanel {
	wxTextCtrl *field;
	int low, high, current;
	wxString suffix;

	class SliderPopup final : public wxPopupTransientWindow {
	public:
		explicit SliderPopup(wxWindow *owner) : wxPopupTransientWindow(owner, wxBORDER_SIMPLE) {}
		void OnDismiss() override { Destroy(); }
	};

	void Commit(int value) {
		int before = current;
		SetValue(value);
		if (current == before) return;
		wxSpinEvent event(wxEVT_SPINCTRL, GetId());
		event.SetEventObject(this);
		event.SetPosition(current);
		ProcessWindowEvent(event);
	}

public:
	EditorNumber(wxWindow *parent, int min, int max, int initial, wxSize dip_size = wxSize(66, 22),
		wxString const& unit = {})
	: wxPanel(parent, wxID_ANY, wxDefaultPosition, parent->FromDIP(dip_size))
	, low(min), high(max), current(initial), suffix(unit) {
		SetBackgroundStyle(wxBG_STYLE_PAINT);
		SetBackgroundColour(kInputBg);
		SetFont(parent->GetFont());
		field = new wxTextCtrl(this, wxID_ANY, {}, wxDefaultPosition, wxDefaultSize,
			wxBORDER_NONE | wxTE_PROCESS_ENTER);
		field->SetBackgroundColour(kInputBg);
		field->SetForegroundColour(kTextPrimary);
		field->SetFont(GetFont());
		field->SetMinSize(FromDIP(wxSize(12, -1)));
		SetValue(initial);
		auto *layout = new wxBoxSizer(wxHORIZONTAL);
		layout->Add(field, 1, wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, FromDIP(4));
		if (suffix == "%") {
			auto *arrow = IconButton(this, CaretIcon(FromDIP(11)), _("Percentage"), wxSize(13, dip_size.y - 2));
			arrow->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
				auto *popup = new SliderPopup(this);
				popup->SetBackgroundColour(kPanelBodyBg);
				auto *slider = new EditorSlider(popup, current, low, high);
				slider->SetBackgroundColour(kPanelBodyBg);
				slider->Bind(wxEVT_SLIDER, [this, slider](wxCommandEvent&) {
					if (slider->HasCapture()) field->ChangeValue(wxString::Format("%d%%", slider->GetValue()));
					else Commit(slider->GetValue());
				});
				popup->SetClientSize(slider->GetSize());
				popup->Position(ClientToScreen(wxPoint(GetClientSize().x - slider->GetSize().x, 0)), GetSize());
				popup->Popup(slider);
			});
			layout->Add(arrow, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 1);
		}
		SetSizer(layout);
		Bind(wxEVT_PAINT, [this](wxPaintEvent&) {
			wxAutoBufferedPaintDC dc(this);
			ClearPanel(dc, GetParent()->GetBackgroundColour());
			dc.SetPen(wxPen(field->HasFocus() ? kAccentBlue : kInputBorder));
			dc.SetBrush(wxBrush(IsEnabled() ? kInputBg : kToolHoverBg));
			dc.DrawRoundedRectangle(wxRect(GetClientSize()), FromDIP(3));
		});
		field->Bind(wxEVT_SET_FOCUS, [this](wxFocusEvent& e) { Refresh(false); e.Skip(); });
		field->Bind(wxEVT_KILL_FOCUS, [this](wxFocusEvent& e) {
			if (!IsBeingDeleted() && !wxGetTopLevelParent(this)->IsBeingDeleted()) Commit(GetValue());
			Refresh(false);
			e.Skip();
		});
		field->Bind(wxEVT_TEXT_ENTER, [this](wxCommandEvent&) { Commit(GetValue()); field->SelectAll(); });
		field->Bind(wxEVT_KEY_DOWN, [this](wxKeyEvent& e) {
			int key = e.GetKeyCode();
			if (key != WXK_UP && key != WXK_DOWN) { e.Skip(); return; }
			Commit(GetValue() + (key == WXK_UP ? 1 : -1) * (e.ShiftDown() ? 10 : 1));
			field->SelectAll();
		});
	}

	void SetInactive() {
		field->ChangeValue({});
		field->SetBackgroundColour(kToolHoverBg);
		Disable();
	}
	int GetValue() const {
		wxString text = field->GetValue().BeforeFirst('%').Trim();
		if (!suffix.empty() && text.EndsWith(suffix)) text.RemoveLast(suffix.size());
		long value;
		if (!text.Trim().ToLong(&value)) return current;
		return static_cast<int>(std::clamp<long>(value, low, high));
	}
	void SetValue(int value) {
		current = std::clamp(value, low, high);
		field->ChangeValue(wxString::Format("%d", current) + suffix);
	}
};

} // namespace image_editor::ui
