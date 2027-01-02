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

#include "image_editor_transform_bar.h"

#include <algorithm>
#include <cmath>

#include <wx/accel.h>
#include <wx/stattext.h>

namespace image_editor::ui {
namespace {

constexpr int FieldIndex(TransformField field) { return static_cast<int>(field); }

int FieldWidth(TransformField field, bool compact) {
	switch (field) {
	case TransformField::X:
	case TransformField::Y: return compact ? 49 : 74;
	case TransformField::Width:
	case TransformField::Height: return compact ? 49 : 59;
	default: return compact ? 39 : 54;
	}
}

wxString Unit(TransformField field, bool compact) {
	switch (field) {
	case TransformField::X:
	case TransformField::Y: {
		if (compact) return {};
		wxString pixels = _("Pixels");
		return pixels == "Pixels" ? wxString(" px") : " " + pixels;
	}
	case TransformField::Width:
	case TransformField::Height: return "%";
	default: return compact ? wxString::FromUTF8("°") : " " + _("deg");
	}
}

float Step(wxKeyboardState const& event) {
	if (event.AltDown()) return 0.1f;
	return event.ShiftDown() ? 10.f : 1.f;
}

} // namespace

TransformBar::TransformBar(wxWindow *parent, PsCanvasPanel *target)
: wxPanel(parent), canvas(target) {
	SetBackgroundColour(kOptionsBarBg);
	wxAcceleratorEntry commit(wxACCEL_CMD, WXK_RETURN, wxID_APPLY);
	SetAcceleratorTable(wxAcceleratorTable(1, &commit));
	Bind(wxEVT_MENU, [this](wxCommandEvent&) {
		canvas->SetFocus();
		canvas->CommitFreeTransform();
	}, wxID_APPLY);
	SetForegroundColour(kTextPrimary);
	SetFont(EditorFont(parent, 10));
	auto *row = new wxBoxSizer(wxHORIZONTAL);
	auto add = [&](wxWindow *window, int space = 2) {
		row->Add(window, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(space));
	};
	auto divider = [&] {
		auto *line = new wxPanel(this, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(1, 18)));
		line->SetBackgroundColour(kDocTabBarBg);
		dividers.push_back(line);
		row->Add(line, 0, wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, FromDIP(5));
	};
	auto icon = [&](char const *svg, wxString const& name, int width = 21) {
		auto *button = IconButton(this, MakeSvgIcon(svg, FromDIP(16)), name, wxSize(width, 21));
		add(button);
		return button;
	};

	auto *mode = icon(R"(<rect x="2" y="6" width="14" height="12" fill="none" stroke="#ddd" stroke-width="1.6" stroke-dasharray="2 2"/><path d="M18 11h6l-3 3z" fill="#ddd"/>)",
		_("More transform options"), 26);
	mode->Bind(wxEVT_BUTTON, [this, mode](wxCommandEvent&) {
		canvas->SetFocus();
		wxPoint below = mode->ClientToScreen(wxPoint(0, mode->GetClientSize().y));
		canvas->ShowTransformMenu(canvas->ScreenToClient(below));
	});
	divider();

	show_pivot = new EditorCheck(this, wxID_ANY, {});
	show_pivot->SetName(_("Show reference point"));
	show_pivot->SetToolTip(_("Show reference point"));
	show_pivot->SetMinSize(FromDIP(wxSize(14, 19)));
	show_pivot->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) {
		canvas->ShowTransformPivot(show_pivot->GetValue());
		canvas->SetFocus();
	});
	add(show_pivot, 0);
	anchor_grid = new wxPanel(this, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(21, 21)));
	anchor_grid->SetToolTip(_("Reference point"));
	anchor_grid->SetBackgroundStyle(wxBG_STYLE_PAINT);
	anchor_grid->Bind(wxEVT_PAINT, [this](wxPaintEvent&) {
		wxAutoBufferedPaintDC dc(anchor_grid);
		ClearPanel(dc, kOptionsBarBg);
		int size = anchor_grid->GetClientSize().x;
		int side = FromDIP(4);
		for (int i = 0; i < 9; ++i) {
			int x = (2 * (i % 3) + 1) * size / 6 - side / 2;
			int y = (2 * (i / 3) + 1) * size / 6 - side / 2;
			dc.SetPen(wxPen(i == anchor ? kTextPrimary : kTextDim));
			dc.SetBrush(wxBrush(i == anchor ? kTextPrimary : kOptionsBarBg));
			dc.DrawRectangle(x, y, side, side);
		}
	});
	anchor_grid->Bind(wxEVT_LEFT_DOWN, [this](wxMouseEvent& event) {
		canvas->SetFocus();
		int size = anchor_grid->GetClientSize().x;
		int col = std::clamp(event.GetX() * 3 / size, 0, 2);
		int line = std::clamp(event.GetY() * 3 / size, 0, 2);
		canvas->SetTransformAnchor(line * 3 + col);
	});
	add(anchor_grid, 4);

	AddField(row, TransformField::X, "X:", _("X position (pixels)"));
	relative = icon(R"(<path d="M6 18L12 6l6 12H6Z" stroke="#ddd" stroke-width="1.6" fill="none"/>)", _("Relative position"), 17);
	relative->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
		canvas->SetFocus();
		relative_position = !relative_position;
		origin = relative_position ? canvas->GetFreeTransform().pivot : PointF{};
		relative->SetSelected(relative_position);
		Sync();
	});
	AddField(row, TransformField::Y, "Y:", _("Y position (pixels)"));
	divider();
	AddField(row, TransformField::Width, "W:", _("Width (%)"));
	link = icon(R"(<path d="M10 7H7a5 5 0 0 0 0 10h3M14 7h3a5 5 0 0 1 0 10h-3M7 12h10" stroke="#ddd" fill="none" stroke-width="2" stroke-linecap="round"/>)",
		_("Maintain aspect ratio"), 20);
	link->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
		canvas->LinkTransformAxes(!canvas->GetFreeTransform().linked);
		canvas->SetFocus();
	});
	AddField(row, TransformField::Height, "H:", _("Height (%)"));
	AddField(row, TransformField::Angle, wxString::FromUTF8("∠"), _("Rotation (degrees)"));
	divider();
	AddField(row, TransformField::SkewX, "H:", _("Horizontal skew (degrees)"));
	AddField(row, TransformField::SkewY, "V:", _("Vertical skew (degrees)"));
	divider();

	interpolation_label = new wxStaticText(this, wxID_ANY, _("Interpolation:"));
	interpolation_label->SetForegroundColour(kTextMuted);
	add(interpolation_label, 4);
	wxArrayString choices;
	choices.Add(_("Nearest Neighbor"));
	choices.Add(_("Bilinear"));
	choices.Add(_("Bicubic"));
	method = new EditorChoice(this, choices, FromDIP(wxSize(67, 19)));
	method->SetPopupMinWidth(FromDIP(135));
	method->SetToolTip(_("Interpolation:"));
	method->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent& e) {
		canvas->SetTransformMethod(static_cast<ResampleMethod>(e.GetSelection()));
		canvas->SetFocus();
	});
	add(method, 4);
	auto status = [&](wxString const& label) {
		auto *button = new EditorButton(this, wxID_ANY, label, ButtonStyle::Tool, wxSize(-1, 20));
		button->SetToolTip(label);
		button->SetSelected(true);
		button->Hide();
		add(button, 4);
		return button;
	};
	puppet = status(_("Puppet Warp"));
	puppet->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
		canvas->SetFocus();
		canvas->TogglePuppet();
	});
	content_aware = status(_("Content-Aware Scale"));
	content_aware->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
		canvas->SetFocus();
		canvas->ToggleContentAware();
	});
	warp = icon(R"(<path d="M4 20q8-7 16 0M4 7q8-6 16 0l-3 7q-5-3-10 0ZM12 4v8M6 11q6-4 12 0" stroke="#ddd" fill="none" stroke-width="1.5"/><circle cx="4" cy="20" r="2" fill="#ddd"/><circle cx="20" cy="20" r="2" fill="#ddd"/>)", _("Warp"));
	warp->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
		auto current_mode = canvas->GetFreeTransform().mode;
		canvas->SetTransformMode(current_mode == TransformMode::Warp ? previous_mode : TransformMode::Warp);
		canvas->SetFocus();
	});
	divider();
	auto *cancel = icon(R"(<circle cx="12" cy="12" r="8" fill="none" stroke="#ddd" stroke-width="2.2"/><path d="M6 6l12 12" stroke="#ddd" stroke-width="2.2"/>)", _("Cancel transform (Esc)"));
	auto *apply = icon(R"(<path d="M4 12l6 6L21 5" stroke="#ddd" stroke-width="2.6" fill="none" stroke-linejoin="round"/>)", _("Apply transform (Enter)"));
	// Ending a transform replaces the options bar, including the button firing the event.
	cancel->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
		canvas->CallAfter(&PsCanvasPanel::CancelFreeTransform);
	});
	apply->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
		canvas->SetFocus();
		canvas->CallAfter([target = canvas] { target->CommitFreeTransform(); });
	});
	SetSizer(row);
	full_width = ToDIP(row->GetMinSize().x);
	SetMinSize(wxSize(1, FromDIP(24)));
	Bind(wxEVT_SIZE, [this](wxSizeEvent& event) { Sync(); event.Skip(); });
	Sync();
}

void TransformBar::AddField(wxBoxSizer *row, TransformField field, wxString const& label, wxString const& tip) {
	int index = FieldIndex(field);
	auto *title = new wxStaticText(this, wxID_ANY, label);
	title->SetForegroundColour(kTextMuted);
	title->SetToolTip(tip);
	title->SetCursor(wxCursor(wxCURSOR_SIZEWE));
	row->Add(title, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(2));

	auto *box = new wxPanel(this, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(FieldWidth(field, false), 19)));
	box->SetBackgroundStyle(wxBG_STYLE_PAINT);
	auto *input = new wxTextCtrl(box, wxID_ANY, {}, wxDefaultPosition, wxDefaultSize,
		wxTE_PROCESS_ENTER | wxTE_PROCESS_TAB | wxBORDER_NONE);
	inputs[index] = input;
	input->SetBackgroundColour(kInputBg);
	input->SetForegroundColour(kTextPrimary);
	input->SetFont(GetFont());
	input->SetName(tip);
	input->SetToolTip(tip);
	input->SetMinSize(FromDIP(wxSize(8, -1)));
	auto *content = new wxBoxSizer(wxHORIZONTAL);
	content->Add(input, 1, wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, FromDIP(3));
	box->SetSizer(content);
	row->Add(box, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(3));
	box->Bind(wxEVT_PAINT, [box, input](wxPaintEvent&) {
		wxAutoBufferedPaintDC dc(box);
		ClearPanel(dc, kOptionsBarBg);
		dc.SetPen(wxPen(input->HasFocus() ? kAccentBlue : kInputBorder));
		dc.SetBrush(wxBrush(kInputBg));
		dc.DrawRoundedRectangle(wxRect(box->GetClientSize()), box->FromDIP(2));
	});
	input->Bind(wxEVT_SET_FOCUS, [box](wxFocusEvent& e) { box->Refresh(false); e.Skip(); });
	input->Bind(wxEVT_KILL_FOCUS, [this, field, box](wxFocusEvent& e) {
		if (!IsBeingDeleted() && !wxGetTopLevelParent(this)->IsBeingDeleted()) CommitInput(field);
		box->Refresh(false);
		e.Skip();
	});
	input->Bind(wxEVT_TEXT_ENTER, [this, field](wxCommandEvent&) {
		CommitInput(field);
		canvas->SetFocus();
	});
	input->Bind(wxEVT_KEY_DOWN, [this, input, index, field](wxKeyEvent& e) {
		int key = e.GetKeyCode();
		if (key == WXK_RETURN || key == WXK_NUMPAD_ENTER) {
			CommitInput(field);
			canvas->SetFocus();
			if (e.CmdDown()) canvas->CommitFreeTransform();
		}
		else if (key == WXK_TAB) {
			int count = static_cast<int>(inputs.size());
			auto *next = inputs[(index + (e.ShiftDown() ? -1 : 1) + count) % count];
			next->SetFocus();
			next->SelectAll();
		}
		else if (key == WXK_UP || key == WXK_DOWN) {
			CommitInput(field);
			ChangeValue(field, DisplayValue(field) + (key == WXK_UP ? 1 : -1) * Step(e));
			input->SelectAll();
		}
		else e.Skip();
	});
	input->Bind(wxEVT_MOUSEWHEEL, [this, field](wxMouseEvent& e) {
		if (!e.GetWheelRotation()) return;
		CommitInput(field);
		ChangeValue(field, DisplayValue(field) + (e.GetWheelRotation() > 0 ? 1 : -1) * Step(e));
	});

	// Scrubbing updates the preview on every move, but records a single undo step.
	title->Bind(wxEVT_LEFT_DOWN, [this, title, field](wxMouseEvent& e) {
		canvas->SetFocus();
		drag_x = e.GetX();
		drag_value = DisplayValue(field);
		title->CaptureMouse();
	});
	auto drag = [this, title, field](wxMouseEvent& e) {
		if (!title->HasCapture()) return;
		ChangeValue(field, drag_value + ToDIP(e.GetX() - drag_x) * Step(e), false);
		if (e.LeftUp()) {
			title->ReleaseMouse();
			canvas->RecordTransformStep();
		}
	};
	title->Bind(wxEVT_MOTION, drag);
	title->Bind(wxEVT_LEFT_UP, drag);
	title->Bind(wxEVT_MOUSE_CAPTURE_LOST, [this, field](wxMouseCaptureLostEvent&) {
		if (canvas->IsFreeTransformActive()) ChangeValue(field, drag_value, false);
	});
}

float TransformBar::DisplayValue(TransformField field) const {
	auto const& state = canvas->GetFreeTransform();
	switch (field) {
	case TransformField::X: return state.pivot.x - origin.x;
	case TransformField::Y: return state.pivot.y - origin.y;
	case TransformField::Width: return state.scale_x * 100.f;
	case TransformField::Height: return state.scale_y * 100.f;
	case TransformField::Angle: return state.angle_deg;
	case TransformField::SkewX: return state.skew_x;
	case TransformField::SkewY: return state.skew_y;
	}
	return 0.f;
}

void TransformBar::ChangeValue(TransformField field, float value, bool record) {
	if (field == TransformField::X) value += origin.x;
	if (field == TransformField::Y) value += origin.y;
	if (field == TransformField::Width || field == TransformField::Height) value /= 100.f;
	canvas->SetTransformField(field, value, record);
}

void TransformBar::CommitInput(TransformField field) {
	if (!canvas->IsFreeTransformActive()) return;
	int i = FieldIndex(field);
	wxString text = inputs[i]->GetValue();
	if (text == displayed[i]) return;
	text.Trim().Trim(false);
	wxString suffix = Unit(field, false).Trim(false);
	if (text.EndsWith(suffix)) text.RemoveLast(suffix.size());
	else if ((field == TransformField::X || field == TransformField::Y) && text.EndsWith("px")) text.RemoveLast(2);
	else if (field >= TransformField::Angle && text.EndsWith(wxString::FromUTF8("°"))) text.RemoveLast();
	double value;
	text.Trim().Replace(",", ".");
	if (text.ToCDouble(&value) && std::isfinite(value) && std::abs(value) < 1e6)
		ChangeValue(field, static_cast<float>(value));
	inputs[i]->ChangeValue(displayed[i]);
}

void TransformBar::ResizeFields() {
	auto const& state = canvas->GetFreeTransform();
	bool same_mode = puppet->IsShown() == state.puppet && content_aware->IsShown() == state.content_aware;
	int available = ToDIP(GetClientSize().x);
	if (same_mode && layout_width == available) return;
	layout_width = available;
	int width = FromDIP(full_width);
	if (state.puppet) width += puppet->GetTextExtent(puppet->GetLabel()).x + FromDIP(24);
	if (state.content_aware) width += content_aware->GetTextExtent(content_aware->GetLabel()).x + FromDIP(24);
	bool narrow = GetClientSize().x < width;
	if (same_mode && narrow == compact) return;
	compact = narrow;
	interpolation_label->Show(!compact);
	for (auto *line : dividers) line->Show(!compact);
	puppet->Show(state.puppet);
	content_aware->Show(state.content_aware);
	method->Show(!compact || (!state.puppet && !state.content_aware));
	for (auto *button : {puppet, content_aware}) {
		int button_width = button->GetTextExtent(button->GetLabel()).x + FromDIP(20);
		if (compact) button_width = std::min(button_width, FromDIP(72));
		button->SetMinSize(wxSize(button_width, FromDIP(20)));
	}
	method->SetMinSize(FromDIP(wxSize(compact ? 58 : 67, 19)));
	for (int i = 0; i < static_cast<int>(inputs.size()); ++i) {
		auto *box = inputs[i]->GetParent();
		box->SetMinSize(FromDIP(wxSize(FieldWidth(static_cast<TransformField>(i), compact), 19)));
	}
	Layout();
}

void TransformBar::Sync() {
	auto const& state = canvas->GetFreeTransform();
	if (!state.active) return;
	bool was_compact = compact;
	ResizeFields();
	if (anchor != state.anchor) {
		anchor = state.anchor;
		anchor_grid->Refresh(false);
	}
	if (state.mode != TransformMode::Warp) previous_mode = state.mode;
	if (show_pivot->GetValue() != state.show_pivot) show_pivot->SetValue(state.show_pivot);
	link->SetSelected(state.linked);
	warp->SetSelected(state.mode == TransformMode::Warp);
	if (method->GetSelection() != static_cast<int>(state.method)) method->SetSelection(static_cast<int>(state.method));
	for (int i = 0; i < static_cast<int>(inputs.size()); ++i) {
		auto field = static_cast<TransformField>(i);
		float value = DisplayValue(field);
		if (values[i] == value && !displayed[i].empty() && was_compact == compact) continue;
		values[i] = value;
		wxString number = wxString::FromCDouble(std::abs(value) < 0.005f ? 0.f : value, 2);
		if (compact) {
			while (number.EndsWith("0")) number.RemoveLast();
			if (number.EndsWith(".")) number.RemoveLast();
		}
		wxString label = number + Unit(field, compact);
		if (displayed[i] == label) continue;
		displayed[i] = label;
		if (!inputs[i]->HasFocus() || !inputs[i]->IsModified()) inputs[i]->ChangeValue(label);
	}
}

} // namespace image_editor::ui
