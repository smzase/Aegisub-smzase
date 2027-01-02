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

#include "image_editor_shape.h"

#include "image_editor_canvas.h"
#include "image_editor_controls.h"
#include "image_editor_dialogs.h"
#include "image_editor_pen.h"

#include <algorithm>
#include <boost/scope_exit.hpp>
#include <cmath>
#include <memory>
#include <numbers>
#include <utility>

#include <wx/dialog.h>
#include <wx/msgdlg.h>
#include <wx/stattext.h>
#include <wx/utils.h>
#include <wx/weakref.h>

namespace image_editor::ui {
namespace {

using Mode = ShapeOptions::Mode;
constexpr float pi = std::numbers::pi_v<float>;

ShapeKind Kind(ToolId tool) {
	switch (tool) {
	case ToolId::ShapeRoundedRect: return ShapeKind::RoundedRect;
	case ToolId::ShapeEllipse: return ShapeKind::Ellipse;
	case ToolId::ShapePolygon: return ShapeKind::Polygon;
	case ToolId::ShapeLine: return ShapeKind::Line;
	default: return ShapeKind::Rectangle;
	}
}

wxString ShapeName(ShapeKind kind) {
	switch (kind) {
	case ShapeKind::RoundedRect: return _("Rounded Rectangle");
	case ShapeKind::Ellipse: return _("Ellipse");
	case ShapeKind::Polygon: return _("Polygon");
	case ShapeKind::Line: return _("Line");
	default: return _("Rectangle");
	}
}

struct Geometry {
	ShapeKind kind;
	PointF start, end;
	RectI box;
};

Geometry MakeShape(ShapeKind kind, PointF anchor, PointF end, bool shift, bool center) {
	float dx = end.x - anchor.x, dy = end.y - anchor.y;
	if (shift && kind == ShapeKind::Line) {
		// A 45-degree snap retains both the length and the drag quadrant.
		float angle = std::round(std::atan2(dy, dx) * 4 / pi) * pi / 4;
		float length = std::hypot(dx, dy);
		dx = length * std::cos(angle);
		dy = length * std::sin(angle);
		if (std::abs(dx) < .001f) dx = 0;
		if (std::abs(dy) < .001f) dy = 0;
	}
	else if (shift) {
		float size = std::max(std::abs(dx), std::abs(dy));
		dx = std::copysign(size, dx);
		dy = std::copysign(size, dy);
	}
	PointF first = center ? PointF{anchor.x - dx, anchor.y - dy} : anchor;
	PointF last{anchor.x + dx, anchor.y + dy};
	int w = wxRound(std::abs(dx) * (center ? 2 : 1));
	int h = wxRound(std::abs(dy) * (center ? 2 : 1));
	return {kind, first, last, {wxRound(std::min(first.x, last.x)), wxRound(std::min(first.y, last.y)), w, h}};
}

// Cubic quarter arcs share their end points with straight sides. Collapsing a
// side at maximum radius keeps capsules free of duplicate anchors.
VectorPath Outline(Geometry const& shape, ToolOptionsState const& options) {
	VectorPath path;
	path.closed = shape.kind != ShapeKind::Line;
	auto& points = path.anchors;
	auto add = [&](PointF pt) {
		if (!points.empty() && points.back().pt.x == pt.x && points.back().pt.y == pt.y) return;
		points.push_back({pt, {}, {}, false, false});
	};
	if (!path.closed) {
		add(shape.start);
		add(shape.end);
		return path;
	}
	float left = float(shape.box.x), right = float(shape.box.Right());
	float top = float(shape.box.y), bottom = float(shape.box.Bottom());
	float rx = .5f * shape.box.w, ry = .5f * shape.box.h;
	if (shape.kind == ShapeKind::Polygon) {
		int sides = std::clamp(options.shape_polygon_sides, 3, 24);
		for (int i = 0; i < sides; ++i) {
			float angle = -pi * .5f + 2.f * pi * i / sides;
			add({left + rx + rx * std::cos(angle), top + ry + ry * std::sin(angle)});
		}
		return path;
	}
	if (shape.kind == ShapeKind::Rectangle || (shape.kind == ShapeKind::RoundedRect && !options.shape_corner_radius)) {
		add({left, top});
		add({right, top});
		add({right, bottom});
		add({left, bottom});
		return path;
	}
	if (shape.kind == ShapeKind::RoundedRect) rx = ry = std::min({rx, ry, float(options.shape_corner_radius)});
	constexpr float kappa = .55228475f;
	float x = kappa * rx, y = kappa * ry;
	auto arc = [&](PointF out, PointF in, PointF to) {
		points.back().has_out = true;
		points.back().out_ctrl = out;
		bool close = to.x == points.front().pt.x && to.y == points.front().pt.y;
		if (!close) add(to);
		auto& endpoint = close ? points.front() : points.back();
		endpoint.has_in = true;
		endpoint.in_ctrl = in;
	};
	add({left + rx, top});
	add({right - rx, top});
	arc({right - rx + x, top}, {right, top + ry - y}, {right, top + ry});
	add({right, bottom - ry});
	arc({right, bottom - ry + y}, {right - rx + x, bottom}, {right - rx, bottom});
	add({left + rx, bottom});
	arc({left + rx - x, bottom}, {left, bottom - ry + y}, {left, bottom - ry});
	add({left, top + ry});
	arc({left, top + ry - y}, {left + rx - x, top}, {left + rx, top});
	return path;
}

void PaintOutline(wxGraphicsContext& gc, VectorPath const& path, ToolOptionsState const& options,
	ShapeOptions const& style, double scale) {
	auto const& anchors = path.anchors;
	if (anchors.size() < 2) return;
	auto curve = gc.CreatePath();
	curve.MoveToPoint(anchors.front().pt.x, anchors.front().pt.y);
	for (size_t i = 1; i < anchors.size() + size_t(path.closed); ++i) {
		auto const& a = anchors[i - 1];
		auto const& b = anchors[i % anchors.size()];
		if (a.has_out || b.has_in) {
			auto c = a.has_out ? a.out_ctrl : a.pt;
			auto d = b.has_in ? b.in_ctrl : b.pt;
			curve.AddCurveToPoint(c.x, c.y, d.x, d.y, b.pt.x, b.pt.y);
		}
		else curve.AddLineToPoint(b.pt.x, b.pt.y);
	}
	if (path.closed) curve.CloseSubpath();
	gc.DisableOffset();
	if (style.mode == Mode::Path) {
		gc.SetPen(gc.CreatePen(wxGraphicsPenInfo(kAccentBlue, 1.5 / scale)));
		gc.StrokePath(curve);
		gc.SetBrush(wxBrush(kAccentBlue));
		gc.SetPen(*wxTRANSPARENT_PEN);
		for (auto const& point : anchors)
			gc.DrawRectangle(point.pt.x - 2 / scale, point.pt.y - 2 / scale, 4 / scale, 4 / scale);
		return;
	}
	if (!style.antialias) gc.SetAntialiasMode(wxANTIALIAS_NONE);
	if (path.closed && options.shape_fill) {
		gc.SetBrush(wxBrush(ToWx(options.fg)));
		gc.FillPath(curve);
	}
	if (options.shape_stroke || !path.closed) {
		auto color = options.shape_stroke ? options.bg : options.fg;
		gc.SetPen(gc.CreatePen(wxGraphicsPenInfo(ToWx(color), options.shape_stroke_width).Join(wxJOIN_ROUND).Cap(wxCAP_ROUND)));
		gc.StrokePath(curve);
	}
}

RectI PaintArea(Geometry const& shape, ToolOptionsState const& options, Document const& doc) {
	int pad = (options.shape_stroke || shape.kind == ShapeKind::Line) ? (options.shape_stroke_width + 1) / 2 + 1 : 0;
	int x = std::max(0, shape.box.x - pad);
	int y = std::max(0, shape.box.y - pad);
	int right = std::min(doc.width, shape.box.Right() + pad);
	int bottom = std::min(doc.height, shape.box.Bottom() + pad);
	return {x, y, right - x, bottom - y};
}

bool PreciseShape(wxWindow *parent, ShapeKind kind, ShapeOptions& style, ToolOptionsState& options,
	bool& center, PointF& end) {
	wxDialog dialog(parent, wxID_ANY, wxString::Format(_("Create %s"), ShapeName(kind)));
	dialog.SetBackgroundColour(kPanelBodyBg);
	dialog.SetForegroundColour(kTextPrimary);
	dialog.SetFont(EditorFont(parent, 12));
	ApplyDarkTitleBar(&dialog);
	auto *root = new wxBoxSizer(wxHORIZONTAL);
	auto *fields = new wxFlexGridSizer(2, parent->FromDIP(8), parent->FromDIP(6));
	auto number = [&](wxString const& title, int low, int high, int value, wxString const& units) {
		auto *label = new wxStaticText(&dialog, wxID_ANY, title);
		label->SetForegroundColour(kTextPrimary);
		fields->Add(label, 0, wxALIGN_CENTER_VERTICAL | wxALIGN_RIGHT);
		auto *field = new EditorNumber(&dialog, low, high, value, wxSize(90, 23), units);
		field->SetName(title);
		fields->Add(field);
		return field;
	};
	bool line = kind == ShapeKind::Line;
	auto *first = line ? number(_("Length:"), 1, 32768, style.length, " px")
		: number(_("Width:"), 1, 32768, style.width, " px");
	auto *second = line ? number(_("Angle:"), -360, 360, style.angle, wxString::FromUTF8("°"))
		: number(_("Height:"), 1, 32768, style.height, " px");
	EditorNumber *radius = nullptr, *sides = nullptr;
	if (kind == ShapeKind::RoundedRect) radius = number(_("Radius:"), 0, 200, options.shape_corner_radius, " px");
	if (kind == ShapeKind::Polygon) sides = number(_("Sides:"), 3, 24, options.shape_polygon_sides, {});
	auto *centered = new EditorCheck(&dialog, wxID_ANY, _("From Center"));
	centered->SetValue(center);
	fields->AddSpacer(0);
	fields->Add(centered);
	root->Add(fields, 1, wxALL, parent->FromDIP(16));
	auto *buttons = new wxBoxSizer(wxVERTICAL);
	auto *ok = new EditorButton(&dialog, wxID_OK, _("OK"), ButtonStyle::Primary, wxSize(82, 25));
	ok->SetDefault();
	buttons->Add(ok, 0, wxBOTTOM, parent->FromDIP(8));
	buttons->Add(new EditorButton(&dialog, wxID_CANCEL, _("Cancel"), ButtonStyle::Outline, wxSize(82, 25)));
	root->Add(buttons, 0, wxALL, parent->FromDIP(14));
	dialog.SetSizerAndFit(root);
	dialog.CenterOnParent();
	dialog.Bind(wxEVT_CHAR_HOOK, [&dialog](wxKeyEvent& event) {
		int key = event.GetKeyCode();
		if ((key == WXK_RETURN || key == WXK_NUMPAD_ENTER) && dynamic_cast<wxTextCtrl *>(wxWindow::FindFocus()))
			dialog.EndModal(wxID_OK);
		else event.Skip();
	});
	for (auto *child : first->GetChildren()) {
		if (auto *text = dynamic_cast<wxTextCtrl *>(child)) {
			text->SetFocus();
			text->SelectAll();
			break;
		}
	}
	if (dialog.ShowModal() != wxID_OK) return false;
	if (radius) options.shape_corner_radius = radius->GetValue();
	if (sides) options.shape_polygon_sides = sides->GetValue();
	if (centered->GetValue() != center) style.from_center = centered->GetValue();
	center = centered->GetValue();
	float factor = center ? .5f : 1.f;
	if (line) {
		style.length = first->GetValue();
		style.angle = second->GetValue();
		float angle = style.angle * pi / 180;
		end.x += style.length * factor * std::cos(angle);
		end.y -= style.length * factor * std::sin(angle);
	}
	else {
		style.width = first->GetValue();
		style.height = second->GetValue();
		end.x += style.width * factor;
		end.y += style.height * factor;
	}
	return true;
}

// Dragging only paints a vector overlay. On release, rasterize the affected
// rectangle once, independently of the layer, selection or mask below it.
std::vector<uint8_t> Rasterize(Geometry const& shape, ToolOptionsState const& options, ShapeOptions const& style,
	RectI area) {
	// The distance-field polygon renderer tests every edge for each pixel.
	// Scan-convert large outlines instead, using the same curves as the preview.
	if (size_t(area.w) * area.h > 256 * 256) {
		auto path = Outline(shape, options);
		std::vector<uint8_t> pixels;
		pixels.reserve(size_t(area.w) * area.h * 4);
		for (int y = 0; y < area.h; y += 512) {
			int rows = std::min(512, area.h - y);
			wxImage tile(area.w, rows);
			if (!tile.IsOk()) break;
			tile.InitAlpha();
			std::fill_n(tile.GetAlpha(), size_t(area.w) * rows, uint8_t(0));
			{
				auto gc = std::unique_ptr<wxGraphicsContext>(wxGraphicsContext::Create(tile));
				if (!gc) break;
				gc->Translate(-area.x, -area.y - y);
				PaintOutline(*gc, path, options, style, 1);
			}
			if (!tile.IsOk() || !tile.HasAlpha()) break;
			auto strip = WxImageToRGBA(tile);
			pixels.insert(pixels.end(), strip.begin(), strip.end());
		}
		if (pixels.size() == size_t(area.w) * area.h * 4) return pixels;
	}
	Document patch;
	patch.previewing_filter = true;
	patch.width = area.w;
	patch.height = area.h;
	patch.AddEmptyLayer();
	auto rect = shape.box;
	rect.x -= area.x;
	rect.y -= area.y;
	patch.DrawShape(shape.kind, rect, {shape.start.x - area.x, shape.start.y - area.y},
		{shape.end.x - area.x, shape.end.y - area.y}, options.shape_fill, options.fg,
		options.shape_stroke, options.bg, options.shape_stroke_width, options.shape_corner_radius,
		options.shape_polygon_sides, style.antialias);
	return std::move(patch.layers.front().rgba);
}

bool ClipToSelection(std::vector<uint8_t>& pixels, RectI area, SelectionMask const& selection) {
	bool visible = false;
	for (int y = 0; y < area.h; ++y) {
		for (int x = 0; x < area.w; ++x) {
			auto& alpha = pixels[(size_t(y) * area.w + x) * 4 + 3];
			if (!alpha) continue;
			if (!selection.active) return true;
			alpha = uint8_t((alpha * selection.Sample(area.x + x, area.y + y) + 127) / 255);
			visible |= alpha != 0;
		}
	}
	return visible;
}

void PaintMask(std::vector<uint8_t>& mask, int stride, RectI area, std::vector<uint8_t> const& pixels) {
	for (int y = 0; y < area.h; ++y) {
		auto *row = mask.data() + size_t(y + area.y) * stride + area.x;
		auto *src = pixels.data() + size_t(y) * area.w * 4;
		for (int x = 0; x < area.w; ++x, src += 4) {
			if (!src[3]) continue;
			int luminance = (299 * src[0] + 587 * src[1] + 114 * src[2] + 500) / 1000;
			row[x] = uint8_t((luminance * src[3] + row[x] * (255 - src[3]) + 127) / 255);
		}
	}
}

void PaintPixels(Layer& layer, RectI area, std::vector<uint8_t> const& pixels) {
	for (int y = 0; y < area.h; ++y) {
		auto *dst = layer.rgba.data() + (size_t(y + area.y) * layer.width + area.x) * 4;
		auto *src = pixels.data() + size_t(y) * area.w * 4;
		for (int x = 0; x < area.w; ++x, dst += 4, src += 4) {
			if (!src[3] || (!dst[3] && layer.lock_transparent)) continue;
			RGBA color{src[0], src[1], src[2], src[3]};
			if (color.a != 255) {
				RGBA background{dst[0], dst[1], dst[2], dst[3]};
				if (layer.lock_transparent) background.a = 255;
				color = BlendPixel(background, color, BlendMode::Normal, 1.f);
			}
			dst[0] = color.r;
			dst[1] = color.g;
			dst[2] = color.b;
			if (!layer.lock_transparent) dst[3] = color.a;
		}
	}
}

bool AddShapePath(Document& doc, VectorPath path) {
	if (doc.paths.size() >= path_tools::max_paths || path.anchors.size() < 2) return false;
	size_t count = path.anchors.size();
	for (auto const& other : doc.paths) count += other.anchors.size();
	if (count > path_tools::max_anchors) return false;
	for (auto const& a : path.anchors) {
		for (auto p : {a.pt, a.in_ctrl, a.out_ctrl}) {
			if (std::abs(p.x) > 1e6f || std::abs(p.y) > 1e6f) return false;
		}
	}
	path.name.clear();
	std::vector<int> rows;
	path_tools::AppendPaths(doc, rows, {path}, "New Path");
	return true;
}

} // namespace

wxWindow *PsCanvasPanel::BuildShapeOptions(wxWindow *parent) {
	auto *panel = new wxPanel(parent);
	panel->SetBackgroundColour(kOptionsBarBg);
	panel->SetForegroundColour(kTextPrimary);
	panel->SetFont(EditorFont(parent, 11));
	auto *row = new wxBoxSizer(wxHORIZONTAL);
	auto add = [&](wxWindow *child, int gap) {
		row->Add(child, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(gap));
	};
	auto label = [&](wxString const& title) {
		auto *text = new wxStaticText(panel, wxID_ANY, title);
		text->SetForegroundColour(kTextPrimary);
		add(text, 4);
	};
	auto number = [&](wxString const& title, int& value, int low, int high, wxString const& unit) {
		auto *field = new EditorNumber(panel, low, high, value, wxSize(unit.empty() ? 38 : 56, 20), unit);
		field->SetName(title);
		field->SetToolTip(title);
		field->Bind(wxEVT_SPINCTRL, [&value](wxSpinEvent& event) { value = event.GetPosition(); });
		add(field, 9);
		return field;
	};
	auto toggle = [&](wxString const& title, bool& value) {
		auto *button = new EditorCheck(panel, wxID_ANY, title);
		button->SetValue(value);
		button->Bind(wxEVT_CHECKBOX, [this, &value](wxCommandEvent& event) {
			value = event.IsChecked();
			SetFocus();
		});
		add(button, 3);
		return button;
	};
	auto swatch = [&](wxString const& title, RGBA& color) {
		auto *chip = new EditorButton(panel, wxID_ANY, {}, ButtonStyle::Swatch, wxSize(31, 19));
		chip->SetBackgroundColour(ToWx(color));
		chip->SetName(title);
		chip->SetToolTip(title);
		chip->Bind(wxEVT_BUTTON, [this, chip, title, &color](wxCommandEvent&) {
			if (auto chosen = ShowPsColorPicker(this, title, color)) {
				color = *chosen;
				chip->SetBackgroundColour(ToWx(color));
				chip->Refresh(false);
				if (cb_.on_color_changed) cb_.on_color_changed();
			}
			SetFocus();
		});
		// X, D and the color panel can all change the same swatches.
		chip->Bind(wxEVT_UPDATE_UI, [canvas = wxWeakRef<PsCanvasPanel>(this), chip, &color](wxUpdateUIEvent&) {
			if (!canvas || chip->GetBackgroundColour() == ToWx(color)) return;
			chip->SetBackgroundColour(ToWx(color));
			chip->Refresh(false);
		});
		add(chip, 6);
	};
	wxArrayString modes;
	modes.Add(_("New Layer"));
	modes.Add(_("Pixels"));
	modes.Add(_("Path"));
	auto *mode = new EditorChoice(panel, modes, FromDIP(wxSize(95, 20)));
	mode->SetSelection(static_cast<int>(shape_options_.mode));
	mode->SetToolTip(_("Shape Mode"));
	mode->Bind(wxEVT_COMBOBOX, [this, mode](wxCommandEvent&) {
		shape_options_.mode = static_cast<Mode>(mode->GetSelection());
		SetFocus();
		CallAfter([this] { if (cb_.on_options_changed) cb_.on_options_changed(); });
	});
	add(mode, 11);
	ShapeKind kind = Kind(opts_->active_tool);
	if (shape_options_.mode != Mode::Path) {
		if (kind == ShapeKind::Line) {
			label(_("Stroke:"));
			if (opts_->shape_stroke) swatch(_("Color Picker (Background Color)"), opts_->bg);
			else swatch(_("Color Picker (Foreground Color)"), opts_->fg);
			number(_("Stroke Width"), opts_->shape_stroke_width, 1, 60, " px");
		}
		else {
			auto *fill = toggle(_("Fill"), opts_->shape_fill);
			swatch(_("Color Picker (Foreground Color)"), opts_->fg);
			auto *stroke = toggle(_("Stroke"), opts_->shape_stroke);
			swatch(_("Color Picker (Background Color)"), opts_->bg);
			auto *width = number(_("Stroke Width"), opts_->shape_stroke_width, 1, 60, " px");
			width->Enable(opts_->shape_stroke);
			fill->Bind(wxEVT_CHECKBOX, [this, stroke, width](wxCommandEvent& event) {
				if (!event.IsChecked()) {
					opts_->shape_stroke = true;
					stroke->SetValue(true);
					width->Enable();
				}
				event.Skip();
			});
			stroke->Bind(wxEVT_CHECKBOX, [this, fill, width](wxCommandEvent& event) {
				width->Enable(event.IsChecked());
				if (!event.IsChecked()) {
					opts_->shape_fill = true;
					fill->SetValue(true);
				}
				event.Skip();
			});
		}
	}
	if (kind == ShapeKind::RoundedRect) {
		label(_("Radius:"));
		number(_("Radius:"), opts_->shape_corner_radius, 0, 200, " px");
	}
	if (kind == ShapeKind::Polygon) {
		label(_("Sides:"));
		number(_("Sides:"), opts_->shape_polygon_sides, 3, 24, {});
	}
	if (shape_options_.mode != Mode::Path) toggle(_("Anti-alias"), shape_options_.antialias);
	auto *center = toggle(_("From Center"), shape_options_.from_center);
	center->SetToolTip(_("Hold Alt to toggle drawing from the center."));
	panel->SetSizer(row);
	panel->SetMinSize(FromDIP(wxSize(1, 26)));
	return panel;
}

void PsCanvasPanel::PaintShapePreview(wxDC& dc) {
	if (!doc_ || !opts_) return;
	auto shape = MakeShape(Kind(opts_->active_tool), drag_start_doc_, drag_cur_doc_, wxGetKeyState(WXK_SHIFT),
		shape_options_.from_center != wxGetKeyState(WXK_ALT));
	bool line = shape.kind == ShapeKind::Line;
	if (!line && shape.box.Empty()) return;
	if (line && shape.start.x == shape.end.x && shape.start.y == shape.end.y) return;
	auto origin = DocToScreen({0, 0});
	if (auto gc = std::unique_ptr<wxGraphicsContext>(wxGraphicsContext::CreateFromUnknownDC(dc))) {
		if (shape_options_.mode != Mode::Path)
			gc->Clip(origin.x, origin.y, doc_->width * zoom_, doc_->height * zoom_);
		gc->Translate(origin.x, origin.y);
		gc->Scale(zoom_, zoom_);
		PaintOutline(*gc, Outline(shape, *opts_), *opts_, shape_options_, zoom_);
	}
	float dx = shape.end.x - shape.start.x, dy = shape.end.y - shape.start.y;
	auto text = line ? wxString::Format(wxString::FromUTF8("%.1f px  %+.1f°"), std::hypot(dx, dy), std::atan2(-dy, dx) * 180 / pi)
		: wxString::Format(wxString::FromUTF8("%d × %d px"), shape.box.w, shape.box.h);
	dc.SetFont(EditorFont(this, 11));
	auto size = dc.GetTextExtent(text);
	auto bounds = ViewportRect();
	int pad = FromDIP(6);
	int x = std::max(bounds.x, std::min(mouse_screen_.x + pad * 3, bounds.GetRight() - size.x - pad * 2));
	int y = std::max(bounds.y, std::min(mouse_screen_.y + pad * 3, bounds.GetBottom() - size.y - pad));
	dc.SetPen(*wxTRANSPARENT_PEN);
	dc.SetBrush(wxBrush(kInputBg));
	dc.DrawRoundedRectangle(x, y, size.x + pad * 2, size.y + pad, FromDIP(3));
	dc.SetTextForeground(kTextPrimary);
	dc.DrawText(text, x + pad, y + pad / 2);
}

void PsCanvasPanel::CommitShape(wxMouseEvent& ev) {
	if (!doc_ || !opts_) return;
	ShapeKind kind = Kind(opts_->active_tool);
	auto error = [&](wxString const& message) {
		wxMessageBox(message, ShapeName(kind), wxOK | wxICON_INFORMATION, this);
	};
	auto mode = shape_options_.mode;
	auto *layer = doc_->ActiveLayer();
	bool mask = layer && layer->has_mask && doc_->editing_mask;
	if (mode == Mode::Pixels && !EditingChannel()) {
		if (!layer || layer->IsLockedForPaint(mask) || (layer->text_meta.active && !mask)) {
			error(_("Select an unlocked pixel layer or a layer mask to paint a shape."));
			return;
		}
		int w = std::max(doc_->width, layer->x + layer->width) - std::min(0, layer->x);
		int h = std::max(doc_->height, layer->y + layer->height) - std::min(0, layer->y);
		if (w > 32768 || h > 32768 || size_t(w) * h > 192 * 1024 * 1024) {
			error(_("Expanding this layer to the canvas would exceed the layer size limit."));
			return;
		}
	}
	if (mode == Mode::NewLayer && std::count_if(doc_->layers.begin(), doc_->layers.end(),
		[](Layer const& l) { return !l.is_reference; }) >= 4096) {
		error(_("The layer limit has been reached."));
		return;
	}
	bool center = shape_options_.from_center != ev.AltDown();
	bool shift = ev.ShiftDown();
	auto end = ScreenToDoc(ev.GetPosition());
	auto delta = ev.GetPosition() - DocToScreen(drag_start_doc_);
	if (std::hypot(delta.x, delta.y) < FromDIP(3)) {
		Refresh(false);
		end = drag_start_doc_;
		if (!PreciseShape(this, kind, shape_options_, *opts_, center, end)) return;
		shift = false;
		if (cb_.on_options_changed) cb_.on_options_changed();
	}
	auto shape = MakeShape(kind, drag_start_doc_, end, shift, center);
	if (kind != ShapeKind::Line && shape.box.Empty()) return;
	if (mode == Mode::Path) {
		if (!AddShapePath(*doc_, Outline(shape, *opts_))) {
			error(_("This shape would exceed the path limit."));
			return;
		}
		view_.extras = view_.target_path = true;
		if (cb_.on_document_changed) cb_.on_document_changed();
		return;
	}
	auto area = PaintArea(shape, *opts_, *doc_);
	if (area.Empty()) return;
	auto pixels = Rasterize(shape, *opts_, shape_options_, area);
	if (!ClipToSelection(pixels, area, doc_->selection)) return;
	if (mode == Mode::NewLayer) {
		auto name = ShapeName(kind).utf8_string() + " " + std::to_string(doc_->next_layer_id);
		{
			bool prior = std::exchange(doc_->previewing_filter, true);
			BOOST_SCOPE_EXIT_ALL(&) { doc_->previewing_filter = prior; };
			int index = doc_->AddImageLayer(name, area.w, area.h, std::move(pixels), area.x, area.y);
			// Preserve the base of an existing clipping group on insertion.
			if (index + 1 < int(doc_->layers.size()) && doc_->layers[index + 1].clipped)
				doc_->layers[index].clipped = true;
			doc_->visible_alpha_channel.clear();
			doc_->alpha_overlay = false;
		}
		doc_->PushHistory("Shape");
		RebuildComposite();
	}
	else if (EditingChannel()) {
		auto channel = std::make_shared<SelectionMask>(*doc_->saved_selections.at(doc_->visible_alpha_channel));
		PaintMask(channel->alpha, channel->width, area, pixels);
		WriteChannel(std::move(channel));
		return;
	}
	else {
		doc_->EnsureLayerCoversCanvas(*layer);
		RectI local{area.x - layer->x, area.y - layer->y, area.w, area.h};
		if (mask) {
			PaintMask(layer->mask, layer->width, local, pixels);
		}
		else PaintPixels(*layer, local, pixels);
		doc_->PushHistory("Shape");
		move_bounds_layer_ = -1;
		// A mask aligned gradient may move across the entire layer.
		if (mask && layer->IsFill()) RebuildComposite();
		else UpdateDirtyComposite(area);
	}
	if (cb_.on_document_changed) cb_.on_document_changed();
}

} // namespace image_editor::ui
