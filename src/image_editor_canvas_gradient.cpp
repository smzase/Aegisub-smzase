// Copyright (c) 2026, Aegisub-smzase contributors
//
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.

#include "image_editor_canvas.h"
#include "image_editor_adjustments.h"
#include "image_editor_controls.h"
#include "image_editor_dialogs.h"
#include "image_editor_gradient.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <wx/stattext.h>

namespace image_editor::ui {
namespace {

constexpr int gradient_new = ID_NEW_ADJUSTMENT_LAYER + int(AdjustmentKind::Gradient);

PointF ConstrainAngle(PointF anchor, PointF point) {
	constexpr float step = std::numbers::pi_v<float> / 4;
	float dx = point.x - anchor.x, dy = point.y - anchor.y;
	float length = std::hypot(dx, dy);
	float angle = std::round(std::atan2(dy, dx) / step) * step;
	return {anchor.x + length * std::cos(angle), anchor.y + length * std::sin(angle)};
}

// Parameters along the screen-space line also work at fractional zoom.
struct GradientLine {
	wxPoint start, end;
	double Project(wxPoint point) const {
		double dx = end.x - start.x, dy = end.y - start.y;
		return ((point.x - start.x) * dx + (point.y - start.y) * dy) / std::max(1., dx * dx + dy * dy);
	}
	wxPoint At(double t) const {
		return start + wxPoint(wxRound((end.x - start.x) * t), wxRound((end.y - start.y) * t));
	}
	wxPoint Stop(int position, bool reverse) const {
		return At((reverse ? 4096 - position : position) / 4096.);
	}
	wxPoint Midpoint(GradientStop const& a, GradientStop const& b, bool reverse) const {
		return Stop(a.position + (b.position - a.position) * a.midpoint / 100, reverse);
	}
};

wxBitmap StyleIcon(int style, int size) {
	Layer preview;
	preview.width = preview.height = size;
	preview.adjustment.kind = AdjustmentKind::Gradient;
	preview.adjustment.color = {235, 235, 235, 255};
	preview.adjustment.color2 = {53, 53, 53, 255};
	preview.adjustment.values = {style, 0, 100, 0, 0, 0, 0, 0, 0, 0, 0, 1};
	RenderGradient(preview, size, size);
	return wxBitmap(RGBAToWxImage(preview.rgba, size, size));
}

void SetEndpoints(LayerAdjustment& settings, RGBA fg, RGBA bg, GradientType type) {
	settings.gradient_colors.clear();
	settings.gradient_opacity.clear();
	if (type == GradientType::BlackToWhite) { fg = {0, 0, 0, 255}; bg = {255, 255, 255, 255}; }
	if (type == GradientType::FgToTransparent) bg = {fg.r, fg.g, fg.b, 0};
	settings.color = fg;
	settings.color2 = bg;
}

} // namespace

Layer const *PsCanvasPanel::EditableGradient() const {
	if (!doc_ || !opts_->gradient_layer || doc_->editing_mask || EditingChannel() || IsQuickMask()) return nullptr;
	auto *layer = doc_->ActiveLayer();
	if (!layer || layer->adjustment.kind != AdjustmentKind::Gradient || layer->lock_all || layer->lock_pixels) return nullptr;
	return layer;
}

LayerAdjustment PsCanvasPanel::GradientSettings() const {
	if (auto *layer = EditableGradient()) return layer->adjustment;
	auto settings = opts_->gradient;
	if (!opts_->gradient_custom) SetEndpoints(settings, opts_->fg, opts_->bg, opts_->grad_type);
	return settings;
}

int PsCanvasPanel::GradientOpacity() const {
	if (auto *layer = EditableGradient()) return layer->opacity;
	return opts_->grad_opacity;
}

std::pair<PointF, PointF> PsCanvasPanel::ActiveGradientLine(Layer const& layer) {
	if (!gradient_bounds_ || gradient_layer_id_ != layer.id) {
		gradient_bounds_ = GradientBounds(layer, doc_->width, doc_->height);
		gradient_layer_id_ = layer.id;
	}
	return GradientEndpoints(layer.adjustment, *gradient_bounds_);
}

void PsCanvasPanel::CommitGradientSettings(LayerAdjustment const& settings) {
	auto *layer = doc_->ActiveLayer();
	if (!EditableGradient() || !ValidGradient(settings) || layer->adjustment == settings) return;
	layer->adjustment = settings;
	doc_->UpdateFillLayer(*layer);
	doc_->PushHistory("Edit Fill Layer");
	RebuildComposite();
	if (cb_.on_gradient_committed) cb_.on_gradient_committed(false);
	if (cb_.on_document_changed) cb_.on_document_changed();
}

void PsCanvasPanel::ApplyGradientSettings(LayerAdjustment settings, int preset) {
	if (preset >= 0) {
		opts_->gradient_custom = preset >= 3;
		if (!opts_->gradient_custom) {
			opts_->grad_type = static_cast<GradientType>(preset);
			SetEndpoints(settings, opts_->fg, opts_->bg, opts_->grad_type);
		}
	}
	else if (EditableGradient()) opts_->gradient_custom = true;
	opts_->gradient = settings;
	if (EditableGradient()) CommitGradientSettings(settings);
	if (cb_.on_options_changed) cb_.on_options_changed();
	SetFocus();
}

void PsCanvasPanel::EditGradientStops() {
	auto settings = GradientSettings();
	if (EditGradient(this, settings)) ApplyGradientSettings(std::move(settings), 3);
	SetFocus();
}

void PsCanvasPanel::StartGradient(wxMouseEvent& ev) {
	auto *layer = doc_->ActiveLayer();
	bool raster = !opts_->gradient_layer || doc_->editing_mask || IsQuickMask() || EditingChannel();
	if (raster && !IsQuickMask() && !EditingChannel() && (!layer || layer->IsLockedForPaint(doc_->editing_mask))) return;
	auto& drag = gradient_drag_.emplace();
	drag.down = drag.start = drag.end = mouse_doc_;
	drag.settings = GradientSettings();
	drag.raster = raster;
	using Handle = GradientDrag::Handle;
	if (EditableGradient() && view_.extras && !ev.AltDown() && !layer->lock_position) {
		auto [start, end] = ActiveGradientLine(*layer);
		GradientLine line{DocToScreen(start), DocToScreen(end)};
		auto hit = [&](wxPoint pt, int distance) {
			return std::hypot(pt.x - mouse_screen_.x, pt.y - mouse_screen_.y) <= FromDIP(distance);
		};
		if (hit(line.start, 8)) drag.handle = Handle::Start;
		else if (hit(line.end, 8)) drag.handle = Handle::End;
		else {
			auto const& stops = drag.settings.gradient_colors;
			bool reverse = drag.settings.values[3] != 0;
			for (size_t i = 0; i < stops.size(); ++i) {
				if (hit(line.Stop(stops[i].position, reverse), 6)) drag.handle = Handle::Stop;
				else if (i + 1 < stops.size() && hit(line.Midpoint(stops[i], stops[i+1], reverse), 5))
					drag.handle = Handle::Midpoint;
				else continue;
				drag.stop = i;
				break;
			}
			double t = line.Project(mouse_screen_);
			if (drag.handle == Handle::New && t >= 0 && t <= 1 && hit(line.At(t), 6)) drag.handle = Handle::Move;
		}
		if (drag.handle != Handle::New) { drag.start = start; drag.end = end; }
	}
	CaptureMouse();
}

void PsCanvasPanel::DragGradient(wxMouseEvent& ev) {
	auto& drag = *gradient_drag_;
	if (!drag.moved && std::hypot(ev.GetX() - DocToScreen(drag.down).x, ev.GetY() - DocToScreen(drag.down).y) < FromDIP(2)) return;
	using Handle = GradientDrag::Handle;
	auto point = ScreenToDoc(ev.GetPosition());
	if (!drag.moved && drag.handle != Handle::New && EditableGradient()) {
		// Cache the unobstructed background once for transparent stop previews.
		auto *layer = doc_->ActiveLayer();
		if (layer->visible) {
			layer->visible = false;
			RebuildComposite();
			layer->visible = true;
			drag.background_cached = true;
		}
	}
	drag.moved = true;
	if (drag.handle == Handle::Stop || drag.handle == Handle::Midpoint) {
		GradientLine line{DocToScreen(drag.start), DocToScreen(drag.end)};
		double t = std::clamp(line.Project(ev.GetPosition()), 0., 1.);
		int location = wxRound((drag.settings.values[3] ? 1-t : t) * 4096);
		auto& stops = drag.settings.gradient_colors;
		auto& stop = stops[drag.stop];
		if (drag.handle == Handle::Stop) {
			int low = drag.stop ? stops[drag.stop-1].position : 0;
			int high = drag.stop + 1 < stops.size() ? stops[drag.stop+1].position : 4096;
			stop.position = std::clamp(location, low, high);
		}
		else {
			int interval = std::max(1, stops[drag.stop+1].position - stop.position);
			stop.midpoint = std::clamp(wxRound(100. * (location - stop.position) / interval), 1, 99);
		}
	}
	else {
		auto from = drag.start, to = drag.end;
		if (drag.handle == Handle::Start) from = ev.ShiftDown() ? ConstrainAngle(to, point) : point;
		else if (drag.handle == Handle::Move) {
			if (ev.ShiftDown()) point = ConstrainAngle(drag.down, point);
			from.x += point.x - drag.down.x;
			from.y += point.y - drag.down.y;
			to.x += point.x - drag.down.x;
			to.y += point.y - drag.down.y;
		}
		else to = ev.ShiftDown() ? ConstrainAngle(from, point) : point;
		drag.settings = GradientFromDrag(from, to, doc_->width, doc_->height, std::move(drag.settings));
	}
	RefreshRect(ViewportRect(), false);
}

void PsCanvasPanel::EndGradient(bool cancel) {
	if (!gradient_drag_) return;
	auto drag = std::move(*gradient_drag_);
	gradient_drag_.reset();
	if (HasCapture()) ReleaseMouse();
	if (!doc_ || !drag.moved) return;
	if (cancel || !ValidGradient(drag.settings)) {
		if (drag.background_cached) RebuildComposite();
		else Refresh(false);
		return;
	}
	if (drag.raster) {
		if (IsQuickMask() || EditingChannel()) { ApplyMaskFill(&drag.settings); return; }
		doc_->ApplyGradient(drag.settings, opts_->grad_opacity, opts_->gradient_mode);
	}
	else if (drag.handle == GradientDrag::Handle::New) {
		int count = 1;
		for (auto const& layer : doc_->layers) if (layer.adjustment.kind == AdjustmentKind::Gradient) ++count;
		auto name = _("Gradient Fill") + wxString::Format(" %d", count);
		doc_->AddAdjustmentLayer(name.utf8_string(), drag.settings, opts_->grad_opacity);
		RebuildSelectionOutline();
		if (cb_.on_gradient_committed) cb_.on_gradient_committed(true);
	}
	else if (EditableGradient() && drag.settings != EditableGradient()->adjustment) {
		CommitGradientSettings(drag.settings);
		return;
	}
	RebuildComposite();
	if (cb_.on_document_changed) cb_.on_document_changed();
}

void PsCanvasPanel::PaintGradient(wxDC& dc) {
	if (opts_->editing_gradient_fill) return;
	auto *layer = EditableGradient();
	if (!gradient_drag_ && (!layer || !view_.extras)) return;
	if (gradient_drag_ && !gradient_drag_->moved && !layer) return;
	bool dragging = gradient_drag_ && gradient_drag_->moved;
	auto const& settings = dragging ? gradient_drag_->settings : layer->adjustment;
	RectI bounds{0, 0, doc_->width, doc_->height};
	if (dragging) {
		bool editing = gradient_drag_->handle != GradientDrag::Handle::New && layer;
		if (editing && !settings.values[9]) bounds = GradientBounds(*layer, doc_->width, doc_->height);
		// Keep previews proportional to the visible area. Releasing the mouse
		// renders the document at full resolution and runs the layer compositor.
		if (!IsQuickMask() && !EditingChannel() && !doc_->editing_mask) {
			auto vp = ViewportRect();
			auto a = ScreenToDoc(vp.GetTopLeft()), b = ScreenToDoc(vp.GetBottomRight());
			int x0 = std::max(0, int(std::floor(a.x))), y0 = std::max(0, int(std::floor(a.y)));
			int x1 = std::min(doc_->width, int(std::ceil(b.x)) + 1), y1 = std::min(doc_->height, int(std::ceil(b.y)) + 1);
			RectI region{x0, y0, x1-x0, y1-y0};
			if (!region.Empty()) {
				double scale = std::min({1., zoom_, std::sqrt(384000. / region.w / region.h)});
				Layer preview;
				preview.width = std::max(1, wxRound(region.w * scale));
				preview.height = std::max(1, wxRound(region.h * scale));
				preview.adjustment = settings;
				RenderGradientPreview(preview, bounds, region);
				int opacity = editing ? (layer->opacity * layer->fill_opacity + 50) / 100 : opts_->grad_opacity;
				bool masked = editing && layer->has_mask && layer->mask_enabled;
				if (opacity < 100 || masked || (!editing && doc_->selection.active)) {
					auto *alpha = preview.rgba.data() + 3;
					for (int y = 0; y < preview.height; ++y) {
						int py = y0 + y * region.h / preview.height;
						for (int x = 0; x < preview.width; ++x, alpha += 4) {
							int px = x0 + x * region.w / preview.width;
							int coverage = editing ? 255 : doc_->selection.Sample(px, py);
							if (masked) {
								int lx = px - layer->x, ly = py - layer->y;
								coverage = lx >= 0 && ly >= 0 && lx < layer->width && ly < layer->height
									? layer->mask[size_t(ly) * layer->width + lx] : 0;
							}
							*alpha = uint8_t((*alpha * coverage * opacity + 12750) / 25500);
						}
					}
				}
				auto start = DocToScreen({float(x0), float(y0)});
				auto end = DocToScreen({float(x1), float(y1)});
				if (auto gc = std::unique_ptr<wxGraphicsContext>(wxGraphicsContext::CreateFromUnknownDC(dc))) {
					gc->SetInterpolationQuality(wxINTERPOLATION_FAST);
					auto image = RGBAToWxImage(preview.rgba, preview.width, preview.height);
					gc->DrawBitmap(wxBitmap(image), start.x, start.y, end.x - start.x, end.y - start.y);
				}
			}
		}
	}
	auto [start, end] = dragging ? GradientEndpoints(settings, bounds) : ActiveGradientLine(*layer);
	GradientLine line{DocToScreen(start), DocToScreen(end)};
	dc.SetPen(wxPen(*wxBLACK, FromDIP(3)));
	dc.DrawLine(line.start, line.end);
	dc.SetPen(wxPen(*wxWHITE, FromDIP(1)));
	dc.DrawLine(line.start, line.end);
	bool reverse = settings.values[3] != 0;
	auto dot = [&](wxPoint point, RGBA color, int radius) {
		dc.SetPen(*wxBLACK_PEN);
		dc.SetBrush(*wxWHITE_BRUSH);
		dc.DrawCircle(point, FromDIP(radius));
		dc.SetBrush(wxBrush(wxColour(color.r, color.g, color.b)));
		dc.DrawCircle(point, FromDIP(radius - 2));
	};
	auto const& stops = settings.gradient_colors;
	for (size_t i = 0; i < stops.size(); ++i) {
		auto const& stop = stops[i];
		if (stop.position > 0 && stop.position < 4096) dot(line.Stop(stop.position, reverse), stop.color, 5);
		if (i + 1 == stops.size()) break;
		auto p = line.Midpoint(stop, stops[i+1], reverse);
		int r = FromDIP(4);
		wxPoint corners[] = {{p.x-r,p.y}, {p.x,p.y-r}, {p.x+r,p.y}, {p.x,p.y+r}};
		dc.SetBrush(*wxWHITE_BRUSH);
		dc.SetPen(*wxBLACK_PEN);
		dc.DrawPolygon(4, corners);
	}
	auto first = stops.empty() ? settings.color : stops.front().color;
	auto last = stops.empty() ? settings.color2 : stops.back().color;
	dot(line.start, reverse ? last : first, 7);
	dot(line.end, reverse ? first : last, 7);
}

void PsCanvasPanel::ShowGradientMenu(wxPoint position) {
	EditorMenu menu;
	enum { Stops = 1, LayerMode, RasterMode, Reverse, Dither, Style = 10 };
	menu.Append(Stops, _("Gradient Editor..."));
	menu.Append(gradient_new, _("New Gradient Fill Layer..."));
	menu.Append(ID_EDIT_ADJUSTMENT_LAYER, _("Edit Gradient Fill..."))->Enable(EditableGradient() != nullptr);
	menu.AppendSeparator();
	menu.AppendRadioItem(LayerMode, _("Gradient"));
	menu.AppendRadioItem(RasterMode, _("Classic Gradient"));
	menu.Check(opts_->gradient_layer ? LayerMode : RasterMode, true);
	menu.AppendSeparator();
	auto settings = GradientSettings();
	int id = Style;
	for (auto const& label : {_("Linear"), _("Radial"), _("Angle"), _("Reflected"), _("Diamond")})
		menu.AppendRadioItem(id++, label);
	menu.Check(Style + settings.values[0], true);
	menu.AppendSeparator();
	menu.AppendCheckItem(Reverse, _("Reverse"))->Check(settings.values[3] != 0);
	menu.AppendCheckItem(Dither, _("Dither"))->Check(settings.values[8] != 0);
	id = GetPopupMenuSelectionFromUser(menu, position);
	if (id == gradient_new || id == ID_EDIT_ADJUSTMENT_LAYER) {
		if (cb_.on_command) cb_.on_command(id);
	}
	else if (id == Stops) EditGradientStops();
	else if (id == LayerMode || id == RasterMode) {
		opts_->gradient_layer = id == LayerMode;
		if (cb_.on_options_changed) cb_.on_options_changed();
	}
	else {
		if (id == Reverse) settings.values[3] ^= 1;
		else if (id == Dither) settings.values[8] ^= 1;
		else if (id >= Style && id < Style + 5) settings.values[0] = id - Style;
		else return;
		ApplyGradientSettings(std::move(settings));
	}
}

wxWindow *PsCanvasPanel::BuildGradientOptions(wxWindow *parent) {
	auto *panel = new wxPanel(parent);
	panel->SetBackgroundColour(kOptionsBarBg);
	panel->SetForegroundColour(kTextPrimary);
	panel->SetFont(parent->GetFont());
	auto *row = new wxBoxSizer(wxHORIZONTAL);
	auto add = [&](wxWindow *item, int gap = 5) {
		row->Add(item, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(gap));
	};
	auto choice = [&](std::initializer_list<wxString> items, int index, int width) {
		wxArrayString labels;
		for (auto const& label : items) labels.Add(label);
		auto *item = new EditorChoice(panel, labels, FromDIP(wxSize(width, 22)));
		item->SetSelection(index);
		add(item, 8);
		return item;
	};
	auto *mode = choice({_("Gradient"), _("Classic Gradient")}, opts_->gradient_layer ? 0 : 1, 116);
	mode->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent& ev) {
		opts_->gradient_layer = ev.GetSelection() == 0;
		if (cb_.on_options_changed) cb_.on_options_changed();
		SetFocus();
	});
	auto settings = GradientSettings();
	wxBitmap bitmap(FromDIP(102), FromDIP(19));
	wxMemoryDC dc(bitmap);
	DrawGradientStrip(dc, wxRect(bitmap.GetSize()), settings);
	dc.SelectObject(wxNullBitmap);
	auto *strip = IconButton(panel, bitmap, _("Gradient Editor"), wxSize(106, 23), ButtonStyle::Swatch);
	strip->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { EditGradientStops(); });
	add(strip, 0);
	auto *presets = IconButton(panel, CaretIcon(FromDIP(13)), _("Presets"), wxSize(16, 23), ButtonStyle::Tool);
	presets->Bind(wxEVT_BUTTON, [this, presets](wxCommandEvent&) {
		auto current = GradientSettings();
		auto original = current;
		SetEndpoints(original, opts_->fg, opts_->bg, GradientType::FgToBg);
		int preset = ShowGradientPresets(presets, original, current);
		if (preset >= 0) ApplyGradientSettings(std::move(current), preset);
	});
	add(presets, 10);
	auto change = [this](int slot, int value) {
		auto next = GradientSettings();
		next.values[slot] = value;
		ApplyGradientSettings(std::move(next));
	};
	int style = 0;
	for (auto const& label : {_("Linear"), _("Radial"), _("Angle"), _("Reflected"), _("Diamond")}) {
		auto *button = IconButton(panel, StyleIcon(style, FromDIP(15)), label, wxSize(23, 23));
		button->SetSelected(settings.values[0] == style);
		button->Bind(wxEVT_BUTTON, [change, style](wxCommandEvent&) { change(0, style); });
		add(button, 1);
		++style;
	}
	row->AddSpacer(FromDIP(8));
	if (!opts_->gradient_layer) {
		wxArrayString modes;
		for (int i = 0; i < int(BlendMode::Count); ++i) modes.Add(BlendModeName(static_cast<BlendMode>(i)));
		auto *blend = new EditorChoice(panel, modes, FromDIP(wxSize(116, 22)));
		blend->SetSelection(int(opts_->gradient_mode));
		blend->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent& ev) {
			opts_->gradient_mode = static_cast<BlendMode>(ev.GetSelection());
			SetFocus();
		});
		add(blend);
	}
	add(new wxStaticText(panel, wxID_ANY, _("Opacity:")));
	auto *opacity = new EditorNumber(panel, 0, 100, GradientOpacity(), wxSize(61, 22), "%");
	opacity->Bind(wxEVT_SPINCTRL, [this](wxSpinEvent& ev) {
		opts_->grad_opacity = ev.GetPosition();
		if (!EditableGradient() || doc_->ActiveLayer()->opacity == opts_->grad_opacity) return;
		doc_->ActiveLayer()->opacity = opts_->grad_opacity;
		doc_->PushHistory("Opacity");
		RebuildComposite();
		if (cb_.on_gradient_committed) cb_.on_gradient_committed(false);
		if (cb_.on_document_changed) cb_.on_document_changed();
	});
	add(opacity, 10);
	auto check = [&](int index, wxString const& title) {
		auto *control = new EditorCheck(panel, wxID_ANY, title);
		control->SetValue(settings.values[index] != 0);
		control->Bind(wxEVT_CHECKBOX, [control, index, change](wxCommandEvent&) { change(index, control->GetValue()); });
		add(control);
	};
	check(3, _("Reverse"));
	check(8, _("Dither"));
	add(new wxStaticText(panel, wxID_ANY, _("Method:")));
	auto *method = choice({_("Classic"), _("Perceptual"), _("Linear"), _("Smooth")}, settings.values[7], 92);
	method->Bind(wxEVT_COMBOBOX, [change](wxCommandEvent& ev) { change(7, ev.GetSelection()); });
	auto *fill = new EditorButton(panel, wxID_ANY, _("Gradient Fill..."), ButtonStyle::Tool, wxSize(-1, 23));
	fill->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
		CallAfter([this] {
			if (cb_.on_command && doc_) cb_.on_command(EditableGradient() ? ID_EDIT_ADJUSTMENT_LAYER : gradient_new);
		});
	});
	add(fill);
	panel->SetSizer(row);
	panel->SetMinSize(FromDIP(wxSize(320, 26)));
	return panel;
}

} // namespace image_editor::ui
