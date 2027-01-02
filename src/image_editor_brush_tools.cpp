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

#include "image_editor_brush_tools.h"

#include "image_editor_brush.h"
#include "image_editor_canvas.h"
#include "image_editor_commands.h"
#include "image_editor_controls.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>

#include <wx/dcmemory.h>
#include <wx/statbmp.h>
#include <wx/stattext.h>
#include <wx/weakref.h>

namespace image_editor::ui {
namespace {

bool HasSymmetry(ToolId tool) {
	return tool == ToolId::Brush || tool == ToolId::Pencil || tool == ToolId::Eraser;
}

bool HasDynamics(ToolId tool) {
	return HasSymmetry(tool) || tool == ToolId::CloneStamp || tool == ToolId::SpotHeal || tool == ToolId::HistoryBrush;
}

float SmoothingRadius(BrushInteraction const& input, double zoom) {
	float radius = .42f * input.smoothing;
	return input.adjust_for_zoom ? radius / static_cast<float>(zoom) : radius;
}

wxRect ResizeInfo(wxPoint origin, wxRect view, wxWindow *canvas) {
	wxSize size = canvas->FromDIP(wxSize(150, 60));
	wxPoint pos = origin + canvas->FromDIP(wxPoint(18, 15));
	if (pos.x + size.x > view.GetRight()) pos.x = origin.x - size.x - canvas->FromDIP(18);
	if (pos.y + size.y > view.GetBottom()) pos.y = origin.y - size.y - canvas->FromDIP(15);
	pos.x = std::max(pos.x, view.x);
	pos.y = std::max(pos.y, view.y);
	return wxRect(pos, size);
}

} // namespace

void PsCanvasPanel::BeginBrushResize(wxMouseEvent& ev) {
	if (!doc_ || !opts_ || HasCapture() || brush_input_.resizing) return;
	SetFocus();
	if (mouse_inside_) InvalidateCursor(mouse_screen_);
	brush_input_.origin = mouse_screen_ = ev.GetPosition();
	mouse_doc_ = ScreenToDoc(mouse_screen_);
	brush_input_.original_size = opts_->brush.size;
	brush_input_.original_hardness = opts_->brush.hardness;
	brush_input_.resizing = true;
	SetCursor(wxCursor(wxCURSOR_BLANK));
	CaptureMouse();
	InvalidateCursor(brush_input_.origin);
	RefreshRect(ResizeInfo(brush_input_.origin, ViewportRect(), this), false);
}

void PsCanvasPanel::DragBrushResize(wxMouseEvent& ev) {
	if (!brush_input_.resizing || !opts_) return;
	auto delta = ev.GetPosition() - brush_input_.origin;
	mouse_screen_ = ev.GetPosition();
	mouse_doc_ = ScreenToDoc(mouse_screen_);
	int limit = HasDynamics(opts_->active_tool) ? 500 : 300;
	int size = std::clamp(brush_input_.original_size + wxRound(2. * delta.x / zoom_), 1, limit);
	int hardness = std::clamp(brush_input_.original_hardness + ToDIP(delta.y), 0, 100);
	if (opts_->active_tool == ToolId::Pencil) hardness = brush_input_.original_hardness;
	if (opts_->brush.size == size && opts_->brush.hardness == hardness) return;
	InvalidateCursor(brush_input_.origin);
	opts_->brush.size = size;
	opts_->brush.hardness = hardness;
	InvalidateCursor(brush_input_.origin);
	RefreshRect(ResizeInfo(brush_input_.origin, ViewportRect(), this), false);
}

void PsCanvasPanel::EndBrushResize(bool cancel) {
	if (!brush_input_.resizing) return;
	InvalidateCursor(brush_input_.origin);
	RefreshRect(ResizeInfo(brush_input_.origin, ViewportRect(), this), false);
	brush_input_.resizing = false;
	if (cancel && opts_) {
		opts_->brush.size = brush_input_.original_size;
		opts_->brush.hardness = brush_input_.original_hardness;
	}
	if (HasCapture()) ReleaseMouse();
	SetCursor(wxNullCursor);
	mouse_inside_ = ViewportRect().Contains(mouse_screen_);
	if (mouse_inside_) InvalidateCursor(mouse_screen_);
	if (!cancel && cb_.on_options_changed) cb_.on_options_changed();
}

void PsCanvasPanel::PaintBrushResize(wxDC& dc) {
	if (!brush_input_.resizing || !opts_) return;
	auto const& brush = opts_->brush;
	auto center = brush_input_.origin;
	int hardness = opts_->active_tool == ToolId::Pencil ? 100 : brush.hardness;
	double radius = std::max(2., brush.size * zoom_ * .5);
	if (auto gc = std::unique_ptr<wxGraphicsContext>(wxGraphicsContext::CreateFromUnknownDC(dc))) {
		gc->Translate(center.x, center.y);
		gc->Rotate(-brush.angle * std::numbers::pi / 180.);
		gc->Scale(1., std::max(1. / radius, brush.roundness * .01));
		wxColour red(248, 30, 23, 175);
		if (hardness >= 99) gc->SetBrush(wxBrush(red));
		else {
			wxGraphicsGradientStops stops(red, wxColour(248, 30, 23, 0));
			if (hardness > 0) stops.Add(red, hardness * .01f);
			for (float t : {.25f, .75f}) {
				float weight = 1.f - t*t*(3.f - 2.f*t);
				stops.Add(wxColour(248, 30, 23, wxRound(175 * weight)), (hardness + t * (100 - hardness)) * .01f);
			}
			gc->SetBrush(gc->CreateRadialGradientBrush(0, 0, 0, 0, radius, stops));
		}
		gc->SetPen(wxPen(wxColour(42, 42, 42, 215)));
		gc->DrawEllipse(-radius, -radius, 2 * radius, 2 * radius);
		gc->SetPen(wxPen(wxColour(245, 245, 245)));
		gc->SetBrush(*wxTRANSPARENT_BRUSH);
		gc->DrawEllipse(1 - radius, 1 - radius, 2 * radius - 2, 2 * radius - 2);
	}
	wxRect info = ResizeInfo(center, ViewportRect(), this);
	dc.SetBrush(wxBrush(kInputBg));
	dc.SetPen(wxPen(kPanelBorder));
	dc.DrawRoundedRectangle(info, FromDIP(3));
	dc.SetFont(EditorFont(this, 11));
	dc.SetTextForeground(kTextPrimary);
	wxString details = wxString::Format(_("Diameter: %d px"), brush.size) + "\n" +
		wxString::Format(_("Hardness: %d%%"), hardness) + "\n" + wxString::Format(_("Opacity: %d%%"), brush.opacity);
	dc.DrawLabel(details, info.Deflate(FromDIP(7), FromDIP(3)), wxALIGN_CENTER_VERTICAL);
}

void PsCanvasPanel::PaintBrushSymmetry(wxDC& dc) {
	if (!doc_ || !opts_ || xform_.active || !view_.extras) return;
	if (!brush_input_.smoothing_overlay.IsEmpty()) {
		auto const& target = mask_paint_ ? *mask_paint_ : *doc_;
		if (target.stroke.active) {
			auto pos = DocToScreen(target.stroke.last_pos);
			dc.SetPen(wxPen(wxColour(222, 102, 231)));
			dc.SetBrush(*wxTRANSPARENT_BRUSH);
			dc.DrawLine(pos, mouse_screen_);
			dc.DrawCircle(pos, std::max(1, wxRound(SmoothingRadius(brush_input_, zoom_) * zoom_)));
		}
	}
	auto mode = brush_input_.symmetry;
	if (!HasSymmetry(opts_->active_tool) || mode == BrushSymmetry::Off) return;
	float cx = doc_->width * .5f, cy = doc_->height * .5f;
	dc.SetPen(wxPen(wxColour(66, 167, 244)));
	if (mode == BrushSymmetry::Vertical || mode == BrushSymmetry::Dual)
		dc.DrawLine(DocToScreen({cx, 0.f}), DocToScreen({cx, 2 * cy}));
	if (mode == BrushSymmetry::Horizontal || mode == BrushSymmetry::Dual)
		dc.DrawLine(DocToScreen({0.f, cy}), DocToScreen({2 * cx, cy}));
	if (mode == BrushSymmetry::Diagonal) {
		float d = std::min(cx, cy);
		dc.DrawLine(DocToScreen({cx - d, cy - d}), DocToScreen({cx + d, cy + d}));
	}
}

#ifdef __WXMSW__
WXLRESULT PsCanvasPanel::MSWWindowProc(WXUINT msg, WXWPARAM wParam, WXLPARAM lParam) {
	// Keep the normal wx mouse event path for pen-generated mouse messages.
	// Reading the pressure here lets the first dab use it on wx 3.2 as well.
	if (msg == WM_POINTERDOWN || msg == WM_POINTERUPDATE) {
		auto id = GET_POINTERID_WPARAM(wParam);
		POINTER_PEN_INFO info{};
		if (::GetPointerPenInfo(id, &info) && (info.pointerInfo.pointerFlags & POINTER_FLAG_PRIMARY) &&
			(info.pointerInfo.pointerFlags & POINTER_FLAG_INCONTACT) && (info.penMask & PEN_MASK_PRESSURE)) {
			brush_input_.pointer_id = id;
			brush_input_.pressure = std::clamp(info.pressure / 1024.f, 0.f, 1.f);
		}
		else if (id == brush_input_.pointer_id) {
			brush_input_.pointer_id = 0;
			brush_input_.pressure = 1.f;
		}
	}
	else if ((msg == WM_POINTERUP || msg == WM_POINTERCAPTURECHANGED) && GET_POINTERID_WPARAM(wParam) == brush_input_.pointer_id) {
		brush_input_.pointer_id = 0;
		brush_input_.pressure = 1.f;
	}
	return wxPanel::MSWWindowProc(msg, wParam, lParam);
}
#endif

BrushSettings PsCanvasPanel::BrushForPointer(wxMouseEvent& ev) {
	BrushSettings settings = opts_->brush;
	auto tool = opts_->active_tool;
	settings.pencil = tool == ToolId::Pencil;
	settings.symmetry = HasSymmetry(tool) ? brush_input_.symmetry : BrushSymmetry::Off;
#ifdef __WXMSW__
	if (HasDynamics(tool) && brush_input_.pointer_id && !ev.LeftUp()) {
		float pressure = brush_input_.pressure;
		if (brush_input_.pressure_size) settings.size = std::max(1, wxRound(settings.size * pressure));
		if (brush_input_.pressure_opacity) settings.opacity = std::max(1, wxRound(settings.opacity * pressure));
	}
#else
	(void)ev;
#endif
	return settings;
}

PointF PsCanvasPanel::SmoothBrushPoint(PointF value, bool finish) {
	if (!opts_ || !doc_ || !HasDynamics(opts_->active_tool) || !brush_input_.smoothing) return value;
	auto const& stroke = mask_paint_ ? mask_paint_->stroke : doc_->stroke;
	if (!stroke.active) return value;
	if (finish) return brush_input_.catch_up_at_end ? value : stroke.last_pos;
	auto last = stroke.last_pos;
	float dx = value.x - last.x, dy = value.y - last.y;
	float distance = std::hypot(dx, dy);
	if (distance < .001f) return value;
	float amount = brush_input_.smoothing * .01f;
	float radius = SmoothingRadius(brush_input_, zoom_);
	// Limit lag by distance so sparse input events don't cut whole corners.
	float weight = std::max(0.f, 1.f - radius / distance);
	if (!brush_input_.pulled_string) weight = std::max(weight, 1.f / (1.f + 9.f * amount));
	PointF point{last.x + weight * dx, last.y + weight * dy};
	if (brush_input_.pulled_string && view_.extras) {
		auto& previous = brush_input_.smoothing_overlay;
		if (!previous.IsEmpty()) RefreshRect(previous, false);
		previous = wxRect(DocToScreen(point), wxSize(1, 1)).Inflate(wxRound(radius * zoom_) + 3);
		RefreshRect(previous, false);
	}
	return point;
}

void PsCanvasPanel::UpdateBrushDynamics(wxMouseEvent& ev) {
	if (!doc_ || !opts_ || ev.LeftUp() || !HasDynamics(opts_->active_tool)) return;
	auto& stroke = mask_paint_ ? mask_paint_->stroke : doc_->stroke;
	if (!stroke.active) return;
	auto next = BrushForPointer(ev);
	if (stroke.brush.size != next.size) {
		// Carry the same fractional interval into the new dab spacing.
		auto interval = [](BrushSettings const& b) { return std::max(1.f, b.size * std::max(.05f, b.spacing)); };
		stroke.carry_dist *= interval(next) / interval(stroke.brush);
	}
	stroke.brush = next;
}

void PsCanvasPanel::UpdateStrokeDisplay(RectI dirty) {
	if (!doc_ || dirty.Empty()) return;
	auto const& stroke = mask_paint_ ? mask_paint_->stroke : doc_->stroke;
	if (stroke.brush.symmetry == BrushSymmetry::Off) {
		UpdateDirtyComposite(dirty);
		return;
	}

	// Estimate the work after clipping and expanding for layer effects. The
	// real canvas still owns the displayed pixels during quick-mask painting.
	int padding = 0;
	if (auto const *layer = doc_->ActiveLayer(); layer && !IsQuickMask()) {
		auto const& fx = layer->effects;
		if (fx.enabled && fx.gradient_overlay && fx.gradient_align) {
			UpdateDirtyComposite(dirty);
			return;
		}
		padding = fx.Padding();
	}
	auto area = [&](RectI patch) -> int64_t {
		int w = std::min(doc_->width, patch.Right() + padding) - std::max(0, patch.x - padding);
		int h = std::min(doc_->height, patch.Bottom() + padding) - std::max(0, patch.y - padding);
		return int64_t(std::max(0, w)) * std::max(0, h);
	};
	int64_t separate = 0;
	int count = 0;
	for (auto patch : stroke.frame_dirty) {
		if (patch.Empty()) continue;
		separate += area(patch);
		++count;
	}
	// Merge nearby footprints when each saved blit adds at most a 16x16
	// patch of work, accounting for magnification on the display.
	auto extra = static_cast<int64_t>(16 * 16 / std::max(1., zoom_ * zoom_));
	if (count < 2 || area(dirty) <= separate + extra * (count - 1)) {
		UpdateDirtyComposite(dirty);
		return;
	}
	for (auto patch : stroke.frame_dirty)
		if (!patch.Empty()) UpdateDirtyComposite(patch);
}

void PsCanvasPanel::BeginBrushDynamics(wxMouseEvent& ev) {
	if (!doc_ || !opts_ || !HasDynamics(opts_->active_tool)) return;
	if (brush_input_.timer) brush_input_.timer->Stop();
	UpdateBrushDynamics(ev);
	bool catch_up = brush_input_.smoothing && brush_input_.catch_up && !brush_input_.pulled_string;
	bool spray = brush_input_.airbrush && opts_->active_tool != ToolId::SpotHeal;
	if (!catch_up && !spray) return;
	if (!brush_input_.timer) {
		brush_input_.timer = std::make_unique<wxTimer>();
		brush_input_.timer->Bind(wxEVT_TIMER, [this](wxTimerEvent&) {
			if (!doc_ || !opts_ || !HasCapture() || !brush_input_.timer->IsRunning()) return;
			auto& stroke = mask_paint_ ? mask_paint_->stroke : doc_->stroke;
			if (!stroke.active) return;
			bool follow = brush_input_.smoothing && brush_input_.catch_up && !brush_input_.pulled_string;
			PointF point = follow ? SmoothBrushPoint(mouse_doc_, false) : stroke.last_pos;
			bool advance = std::hypot(point.x - stroke.last_pos.x, point.y - stroke.last_pos.y) > .01f;
			if (!advance && (!brush_input_.airbrush || opts_->active_tool == ToolId::SpotHeal)) return;
			if (mask_paint_) {
				MaskStroke(point, false, !advance);
				return;
			}
			UpdateStrokeDisplay(advance ? doc_->ContinueStroke(point) : doc_->RepeatDab());
		});
	}
	brush_input_.timer->Start(32);
}

void PsCanvasPanel::EndBrushDynamics() {
	if (brush_input_.timer) brush_input_.timer->Stop();
	if (!brush_input_.smoothing_overlay.IsEmpty()) {
		RefreshRect(brush_input_.smoothing_overlay, false);
		brush_input_.smoothing_overlay = {};
	}
#ifdef __WXMSW__
	brush_input_.pointer_id = 0;
	brush_input_.pressure = 1.f;
#endif
}

namespace {

wxBitmap TipButtonFace(wxWindow *parent, BrushSettings settings) {
	int width = parent->FromDIP(36), height = parent->FromDIP(25);
	wxBitmap image(width, height);
	wxMemoryDC dc(image);
	ClearPanel(dc, kOptionsBarBg);
	int side = parent->FromDIP(15), center = parent->FromDIP(12);
	dc.DrawBitmap(BrushTipIcon(settings, side), center - side / 2, 0, true);
	dc.DrawBitmap(CaretIcon(parent->FromDIP(11)), parent->FromDIP(24), parent->FromDIP(7), true);
	dc.SetFont(EditorFont(parent, 10));
	dc.SetTextForeground(kTextPrimary);
	wxString size = wxString::Format("%d", settings.size);
	auto extent = dc.GetTextExtent(size);
	dc.DrawText(size, center - extent.x / 2, height - extent.y);
	dc.SelectObject(wxNullBitmap);
	return image;
}

void SmoothingMenu(wxWindow *owner, BrushInteraction& settings) {
	enum { Pulled = 1, CatchUp, CatchUpEnd, Zoom };
	EditorMenu menu;
	menu.AppendCheckItem(Pulled, _("Pulled String Mode"))->Check(settings.pulled_string);
	menu.AppendCheckItem(CatchUp, _("Stroke Catch-up"))->Check(settings.catch_up);
	menu.Enable(CatchUp, !settings.pulled_string);
	menu.AppendCheckItem(CatchUpEnd, _("Catch-up on Stroke End"))->Check(settings.catch_up_at_end);
	menu.AppendCheckItem(Zoom, _("Adjust for Zoom"))->Check(settings.adjust_for_zoom);
	switch (owner->GetPopupMenuSelectionFromUser(menu, 0, owner->GetSize().y)) {
	case Pulled: settings.pulled_string = !settings.pulled_string; break;
	case CatchUp: settings.catch_up = !settings.catch_up; break;
	case CatchUpEnd: settings.catch_up_at_end = !settings.catch_up_at_end; break;
	case Zoom: settings.adjust_for_zoom = !settings.adjust_for_zoom; break;
	}
}

void SymmetryMenu(wxWindow *owner, BrushInteraction& settings) {
	EditorMenu menu;
	auto entry = [&](BrushSymmetry mode, wxString const& label) {
		auto *item = menu.AppendRadioItem(1 + static_cast<int>(mode), label);
		if (mode == settings.symmetry) item->Check();
	};
	entry(BrushSymmetry::Off, _("Symmetry Off"));
	entry(BrushSymmetry::Vertical, _("Vertical Symmetry"));
	entry(BrushSymmetry::Horizontal, _("Horizontal Symmetry"));
	entry(BrushSymmetry::Dual, _("Dual Axis Symmetry"));
	entry(BrushSymmetry::Diagonal, _("Diagonal Symmetry"));
	int id = owner->GetPopupMenuSelectionFromUser(menu, 0, owner->GetSize().y);
	if (id > 0) settings.symmetry = static_cast<BrushSymmetry>(id - 1);
}

} // namespace

wxWindow *PsCanvasPanel::BuildBrushOptions(wxWindow *parent) {
	auto *panel = new wxPanel(parent);
	panel->SetBackgroundColour(kOptionsBarBg);
	panel->SetForegroundColour(kTextPrimary);
	panel->SetFont(EditorFont(parent, 11));
	auto *row = new wxBoxSizer(wxHORIZONTAL);
	auto add = [&](wxWindow *control, int gap = 3) {
		row->Add(control, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(gap));
	};
	std::vector<wxWindow *> dividers;
	auto divider = [&] {
		auto *line = new wxPanel(panel, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(1, 19)));
		line->SetBackgroundColour(kDocTabBarBg);
		row->Add(line, 0, wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, FromDIP(6));
		dividers.push_back(line);
	};
	auto icon = [&](char const *svg, wxString const& title) {
		auto *button = IconButton(panel, MakeSvgIcon(svg, FromDIP(17)), title, wxSize(21, 22));
		add(button);
		return button;
	};
	auto toggle = [this, &icon](char const *svg, wxString const& title, bool& enabled) {
		auto *button = icon(svg, title);
		button->SetSelected(enabled);
		button->Bind(wxEVT_BUTTON, [this, button, &enabled](wxCommandEvent&) {
			enabled = !enabled;
			button->SetSelected(enabled);
			SetFocus();
		});
	};
	std::vector<wxStaticText *> labels;
	auto label = [&](wxString const& text) {
		auto *control = new wxStaticText(panel, wxID_ANY, text);
		control->SetFont(panel->GetFont());
		control->SetForegroundColour(kTextPrimary);
		add(control, 4);
		labels.push_back(control);
		return control;
	};
	auto percent = [&](wxString const& title, int& value, int low) {
		auto *caption = label(title);
		auto *field = new EditorNumber(panel, low, 100, value, wxSize(56, 20), "%");
		field->SetName(title);
		field->SetToolTip(title);
		field->Bind(wxEVT_SPINCTRL, [&value](wxSpinEvent& e) { value = e.GetPosition(); });
		add(field);
		caption->SetCursor(wxCursor(wxCURSOR_SIZEWE));
		struct ScrubStart { int x, value; };
		auto start = std::make_shared<ScrubStart>();
		caption->Bind(wxEVT_LEFT_DOWN, [this, caption, start, &value](wxMouseEvent& event) {
			SetFocus();
			*start = {event.GetX(), value};
			caption->CaptureMouse();
		});
		caption->Bind(wxEVT_MOTION, [caption, field, start, low, &value](wxMouseEvent& e) {
			if (!caption->HasCapture()) return;
			int delta = caption->ToDIP(e.GetX() - start->x);
			value = std::clamp(start->value + delta * (e.ShiftDown() ? 10 : 1), low, 100);
			field->SetValue(value);
		});
		caption->Bind(wxEVT_LEFT_UP, [this, caption](wxMouseEvent&) {
			if (caption->HasCapture()) caption->ReleaseMouse();
			SetFocus();
		});
		caption->Bind(wxEVT_MOUSE_CAPTURE_LOST, [](wxMouseCaptureLostEvent&) {});
	};

	auto tool = opts_->active_tool;
	auto& brush = opts_->brush;
	auto tip_brush = brush;
	tip_brush.pencil = tool == ToolId::Pencil;
	auto *tip = IconButton(panel, TipButtonFace(panel, tip_brush), _("Brush Presets"), wxSize(39, 26));
	add(tip, 5);
	tip->Bind(wxEVT_BUTTON, [this, tip](wxCommandEvent&) {
		wxPoint point = tip->ClientToScreen(wxPoint(0, tip->GetSize().y));
		CallAfter([this, point] {
			if (cb_.on_brush_picker && doc_) cb_.on_brush_picker(point);
		});
	});
	auto *details = icon(R"(<rect x="2" y="2" width="20" height="20" rx="1.4" fill="#dcdcdc"/><path d="M18 4l2 2-9 9-2-2zM9 13c-3 0-2 5-5 5 6 2 9-2 7-3z" fill="#535353"/>)", _("Brush Settings") + " (F5)");
	details->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
		CallAfter([this] { if (cb_.on_command && doc_) cb_.on_command(ID_BRUSH_SETTINGS); });
	});
	divider();
	EditorChoice *mode = nullptr;
	if (tool == ToolId::Brush || tool == ToolId::Pencil || tool == ToolId::CloneStamp) {
		label(_("Mode:"));
		wxArrayString modes;
		for (int i = 0; i < static_cast<int>(BlendMode::Count); ++i) modes.Add(BlendModeName(static_cast<BlendMode>(i)));
		mode = new EditorChoice(panel, modes, FromDIP(wxSize(131, 20)));
		mode->SetName(_("Mode"));
		mode->SetSelection(static_cast<int>(brush.mode));
		mode->Bind(wxEVT_COMBOBOX, [this, mode](wxCommandEvent&) {
			opts_->brush.mode = static_cast<BlendMode>(mode->GetSelection());
			SetFocus();
		});
		add(mode);
		divider();
	}
	percent(_("Opacity:"), brush.opacity, 1);
#ifdef __WXMSW__
	toggle(R"(<path d="M17 3l3 3-10 10-4 1 1-4z" fill="#ddd"/><path d="M20 11v4a6 6 0 1 1-12 0" fill="none" stroke="#ddd" stroke-width="1.8"/>)",
		_("Use Pen Pressure for Opacity"), brush_input_.pressure_opacity);
#endif
	if (tool != ToolId::SpotHeal) {
		divider();
		percent(_("Flow:"), brush.flow, 1);
		toggle(R"(<path d="M3 14l10-6 2 5-11 4zM16 7l4-3 2 5-4 3zM6 17l3-1-1 5H6z" fill="#ddd"/><path d="M3 12l-2-2M3 16H1m3 2l-2 2" stroke="#ddd" stroke-width="1.3"/>)",
			_("Enable Airbrush-Style Build-Up"), brush_input_.airbrush);
	}
	divider();
	percent(_("Smoothing:"), brush_input_.smoothing, 0);
	auto *gear = icon(R"(<path d="M9 3h5l1 3 3 1 2-1 2 4-2 2v2l2 2-2 4-3-1-2 1-1 2H9l-1-3-2-1-2 1-2-4 2-2v-2L2 9l2-4 3 1 1-1z" fill="#ddd"/><circle cx="12" cy="12" r="4" fill="#535353"/>)", _("Smoothing Options"));
	gear->Bind(wxEVT_BUTTON, [this, gear](wxCommandEvent&) {
		SmoothingMenu(gear, brush_input_);
		SetFocus();
	});
	divider();
	auto angle_icon = MakeSvgIcon(R"(<path d="M20 19H3L16 4M11 10a11 11 0 0 1 4 9" fill="none" stroke="#ddd" stroke-width="1.8"/>)", FromDIP(15));
	add(new wxStaticBitmap(panel, wxID_ANY, angle_icon));
	auto *angle = new EditorNumber(panel, -180, 180, brush.angle, wxSize(48, 20), wxString::FromUTF8("°"));
	angle->SetName(_("Angle"));
	angle->Bind(wxEVT_SPINCTRL, [this, tip = wxWeakRef<EditorButton>(tip), tool](wxSpinEvent& event) {
		if (!tip || tip->IsBeingDeleted()) return;
		opts_->brush.angle = event.GetPosition();
		auto preview = opts_->brush;
		preview.pencil = tool == ToolId::Pencil;
		tip->SetBitmap(TipButtonFace(tip.get(), preview));
		InvalidateCursor(mouse_screen_);
	});
	add(angle, 5);
#ifdef __WXMSW__
	toggle(R"(<path d="M17 3l3 3-9 9-4 1 1-4z" fill="#ddd"/><path d="M19 11a8 8 0 1 1-8-7m5 9a4 4 0 1 1-5-5" fill="none" stroke="#ddd" stroke-width="1.6"/>)",
		_("Use Pen Pressure for Size"), brush_input_.pressure_size);
#endif
	if (HasSymmetry(tool)) {
		auto *symmetry = icon(R"(<path d="M12 3v18m-1-10Q8 4 2 4q0 8 5 9-5 4-1 7 3 1 5-6m2-3q3-7 9-7 0 8-5 9 5 4 1 7-3 1-5-6" stroke="#ddd" fill="none" stroke-width="1.8"/>)", _("Paint Symmetry"));
		symmetry->SetSelected(brush_input_.symmetry != BrushSymmetry::Off);
		symmetry->Bind(wxEVT_BUTTON, [this, symmetry](wxCommandEvent&) {
			SymmetryMenu(symmetry, brush_input_);
			symmetry->SetSelected(brush_input_.symmetry != BrushSymmetry::Off);
			SetFocus();
			Refresh(false);
		});
	}
	if (tool == ToolId::CloneStamp) {
		divider();
		auto *aligned = new EditorCheck(panel, wxID_ANY, _("Aligned"));
		aligned->SetValue(opts_->clone_aligned);
		aligned->SetToolTip(_("Alt+Click to pick source"));
		aligned->Bind(wxEVT_CHECKBOX, [this, aligned](wxCommandEvent&) { SetCloneAligned(aligned->GetValue()); });
		add(aligned, 7);
		auto *sample = new EditorCheck(panel, wxID_ANY, _("Sample All Layers"));
		sample->SetValue(opts_->clone_all_layers);
		sample->Bind(wxEVT_CHECKBOX, [this, sample](wxCommandEvent&) { opts_->clone_all_layers = sample->GetValue(); });
		add(sample);
	}
	panel->SetSizer(row);
	panel->SetMinSize(wxSize(1, FromDIP(26)));
	int full = row->GetMinSize().x;
	panel->Bind(wxEVT_SIZE, [panel, dividers, labels, mode, full](wxSizeEvent& e) {
		int width = e.GetSize().x;
		bool compact = width < full;
		for (auto *line : dividers) line->Show(!compact);
		if (mode) mode->SetMinSize(panel->FromDIP(wxSize(compact ? 82 : 131, 20)));
		for (auto *text : labels) text->Show(width >= full - panel->FromDIP(86));
		e.Skip();
	});
	return panel;
}

} // namespace image_editor::ui
