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

#include "image_editor_canvas.h"
#include "image_editor_brush.h"
#include "image_editor_controls.h"
#include "image_editor_selection.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <wx/region.h>
#include <wx/stattext.h>
#include <wx/utils.h>

namespace image_editor::ui {
namespace {

SelectionOp StrokeMode(SelectionOp mode, bool add, bool subtract) {
	if (subtract) return SelectionOp::Subtract;
	return add ? SelectionOp::Add : mode;
}

// Limit sampling to a neighbourhood of the stroke. Leave a margin so nearby
// dabs, including those over layer effects, share one composite.
void SampleArea(QuickSelectState& state, Document const& doc, wxRect area) {
	auto& cached = state.sample_area;
	if (wxRect(cached.x, cached.y, cached.w, cached.h).Contains(area)) return;
	area.Inflate(112).Intersect(wxRect(0, 0, doc.width, doc.height));
	cached = {area.x, area.y, area.width, area.height};
	state.composite = doc.CompositeRegion(cached);
}

RGBA SamplePixel(QuickSelectState const& state, Layer const *layer, bool mask, int x, int y) {
	auto const& area = state.sample_area;
	uint8_t const *px;
	if (!area.Empty()) {
		px = state.composite.data() + ((y - area.y) * area.w + x - area.x) * 4;
	}
	else {
		x -= layer->x;
		y -= layer->y;
		if (x < 0 || y < 0 || x >= layer->width || y >= layer->height) return {0, 0, 0, 0};
		size_t i = static_cast<size_t>(y) * layer->width + x;
		if (mask && layer->has_mask && i < layer->mask.size()) {
			auto gray = layer->mask[i];
			return {gray, gray, gray, 255};
		}
		px = layer->rgba.data() + i * 4;
	}
	// Invisible RGB values must not introduce a false boundary.
	auto premultiply = [px](int c) { return static_cast<uint8_t>((px[c] * px[3] + 127) / 255); };
	return {premultiply(0), premultiply(1), premultiply(2), px[3]};
}

int Difference(RGBA a, RGBA b) {
	return std::max({std::abs(a.r - b.r), std::abs(a.g - b.g), std::abs(a.b - b.b), std::abs(a.a - b.a)});
}

// Grow only through connected pixels. The local gradient stops the flood at
// object edges, while the seed bound prevents leakage along gradual ramps.
wxRect GrowSelection(QuickSelectState& state, Document const& doc, ToolOptionsState const& opts, PointF point) {
	int cx = static_cast<int>(std::floor(point.x)), cy = static_cast<int>(std::floor(point.y));
	if (cx < 0 || cy < 0 || cx >= doc.width || cy >= doc.height) return {};
	int radius = (opts.brush.size + 1) / 2;
	int reach = radius + std::min(3 * radius, 96);
	float angle = opts.brush.angle * std::numbers::pi_v<float> / 180.f;
	float sin_angle = std::sin(angle), cos_angle = std::cos(angle);
	float ratio = 100.f / std::clamp(opts.brush.roundness, 1, 100);
	wxRect box(cx - reach, cy - reach, reach * 2 + 1, reach * 2 + 1);
	box.Intersect(wxRect(0, 0, doc.width, doc.height));
	if (state.all_layers) SampleArea(state, doc, box);
	auto const *layer = doc.ActiveLayer();
	auto sample_at = [&](int x, int y) { return SamplePixel(state, layer, doc.editing_mask, x, y); };
	auto& visited = state.visited;
	auto& queue = state.frontier;
	visited.assign(static_cast<size_t>(box.width) * box.height, 0);
	queue.clear();
	int start = (cy - box.y) * box.width + cx - box.x;
	queue.push_back(start);
	visited[start] = 1;
	auto seed = sample_at(cx, cy);
	for (size_t head = 0; head < queue.size(); ++head) {
		int pos = queue[head];
		int x = box.x + pos % box.width, y = box.y + pos / box.width;
		auto current = sample_at(x, y);
		auto visit = [&](int nx, int ny, int next) {
			if (!box.Contains(nx, ny) || visited[next]) return;
			int dx = nx - cx, dy = ny - cy;
			float across = dx * sin_angle + dy * cos_angle;
			float distance = dx * dx + dy * dy + across * across * (ratio * ratio - 1.f);
			if (distance > reach * reach) return;
			auto sample = sample_at(nx, ny);
			bool under_tip = distance <= radius * radius;
			// Retry from another direction if this path hit a strong gradient.
			if (Difference(sample, current) > (under_tip ? 54 : 32)) return;
			if (Difference(seed, sample) > (under_tip ? 96 : 64)) return;
			visited[next] = 1;
			queue.push_back(next);
		};
		visit(x - 1, y, pos - 1);
		visit(x + 1, y, pos + 1);
		visit(x, y - 1, pos - box.width);
		visit(x, y + 1, pos + box.width);
	}

	auto& mask = state.preview->layers.front().mask;
	for (int pos : queue) {
		int x = box.x + pos % box.width, y = box.y + pos / box.width;
		int coverage = 255;
		if (state.enhance_edge && pos != start) {
			// Soften corners and isolated spurs without blurring across a hard
			// color edge. The document boundary is not an object edge.
			int missing = (x > box.x && !visited[pos - 1]) + (x < box.GetRight() && !visited[pos + 1]) +
				(y > box.y && !visited[pos - box.width]) + (y < box.GetBottom() && !visited[pos + box.width]);
			coverage -= missing * missing * 16;
		}
		size_t i = static_cast<size_t>(y) * doc.width + x;
		if (state.operation == SelectionOp::Subtract)
			mask[i] = static_cast<uint8_t>(std::min<int>(mask[i], std::max(0, doc.selection.alpha[i] - coverage)));
		else mask[i] = static_cast<uint8_t>(std::max<int>(mask[i], coverage));
	}
	return box;
}

PointF BrushPoint(PointF p, int diameter) {
	if (diameter <= 2) return {std::floor(p.x) + .5f, std::floor(p.y) + .5f};
	return p;
}

} // namespace

void PsCanvasPanel::StartQuickSelect(wxMouseEvent& ev) {
	auto& state = quick_select_;
	if (!doc_ || !opts_ || state.active || HasCapture()) return;
	if (mouse_doc_.x < 0 || mouse_doc_.x >= doc_->width || mouse_doc_.y < 0 || mouse_doc_.y >= doc_->height) return;
	state.smart = opts_->active_tool == ToolId::QuickSelection;
	state.all_layers = opts_->wand_all_layers;
	state.history_index = doc_->history_index;
	state.source_index = doc_->active_layer;
	state.operation = StrokeMode(state.mode, ev.ShiftDown(), ev.AltDown());
	if (state.operation == SelectionOp::Subtract && !doc_->selection.active) return;
	if (state.smart && !state.all_layers) {
		auto const *source = doc_->ActiveLayer();
		if (!source || source->is_group || source->IsEmpty() ||
			(source->IsAdjustment() && !(doc_->editing_mask && source->has_mask))) return;
	}

	auto& target = state.preview.emplace();
	target.editing_mask = true;
	auto& layer = target.layers.emplace_back();
	target.width = layer.width = doc_->width;
	target.height = layer.height = doc_->height;
	layer.has_mask = true;
	if (state.operation == SelectionOp::Replace) layer.mask.resize(doc_->selection.alpha.size());
	else layer.mask = doc_->selection.alpha;
	state.active = true;
	state.last = mouse_doc_;
	ants_timer_.Stop();
	ants_edges_.clear();
	CaptureMouse();
	if (state.smart) GrowSelection(state, *doc_, *opts_, mouse_doc_);
	else {
		auto brush = opts_->brush;
		brush.pencil = brush.size == 1;
		target.BeginBrushStroke(BrushPoint(mouse_doc_, brush.size), {255, 255, 255, 255}, brush,
			state.operation == SelectionOp::Subtract);
	}
	Refresh(false);
}

void PsCanvasPanel::DragQuickSelect(wxMouseEvent& ev) {
	auto& state = quick_select_;
	if (!state.active || !doc_ || !opts_) return;
	if (state.history_index != doc_->history_index || state.source_index != doc_->active_layer ||
		state.preview->width != doc_->width || state.preview->height != doc_->height) {
		EndQuickSelect(true);
		return;
	}
	wxRect dirty;
	auto point = ScreenToDoc(ev.GetPosition());
	if (state.smart) {
		float dx = point.x - state.last.x, dy = point.y - state.last.y;
		float distance = std::hypot(dx, dy);
		float step = std::max(1.f, opts_->brush.size * .25f);
		if (distance == 0 || (distance < step && !ev.LeftUp())) return;
		int steps = std::max(1, static_cast<int>(std::ceil(distance / step)));
		for (int i = 1; i <= steps; ++i) {
			float t = static_cast<float>(i) / steps;
			PointF p{state.last.x + dx * t, state.last.y + dy * t};
			dirty.Union(GrowSelection(state, *doc_, *opts_, p));
		}
		state.last = point;
	}
	else {
		auto& target = *state.preview;
		auto rect = target.ContinueStroke(BrushPoint(point, target.stroke.brush.size));
		dirty = wxRect(rect.x, rect.y, rect.w, rect.h);
	}
	if (dirty.IsEmpty()) return;
	auto a = DocToScreen({float(dirty.x), float(dirty.y)});
	auto b = DocToScreen({float(dirty.GetRight() + 1), float(dirty.GetBottom() + 1)});
	RefreshRect(wxRect(a, b).Inflate(2), false);
}

void PsCanvasPanel::EndQuickSelect(bool cancel) {
	auto& state = quick_select_;
	if (!state.active) return;
	state.active = false;
	if (HasCapture()) ReleaseMouse();
	auto& target = *state.preview;
	auto& mask = target.layers.front().mask;
	bool changed = !cancel && doc_ && target.width == doc_->width && target.height == doc_->height &&
		state.history_index == doc_->history_index && state.source_index == doc_->active_layer && mask != doc_->selection.alpha;
	if (changed) {
		doc_->selection.alpha = std::move(mask);
		doc_->selection.UpdateActiveFlag();
		doc_->PushHistory(state.smart ? "Quick Selection" : "Selection Brush");
	}
	state.preview.reset();
	state.sample_area = {};
	RebuildSelectionOutline();
	Refresh(false);
	if (!cancel && state.operation == SelectionOp::Replace) {
		state.mode = SelectionOp::Add;
		if (cb_.on_options_changed) cb_.on_options_changed();
	}
	if (changed && cb_.on_document_changed) cb_.on_document_changed();
}

void PsCanvasPanel::PaintQuickSelect(wxDC& dc) {
	if (!doc_ || !opts_ || IsQuickMask()) return;
	auto const& state = quick_select_;
	if (state.active || (opts_->active_tool == ToolId::SelectionBrush && doc_->selection.active)) {
		auto const& mask = state.active ? state.preview->layers.front().mask : doc_->selection.alpha;
		if (mask.size() != static_cast<size_t>(doc_->width) * doc_->height) return;
		auto origin = DocToScreen({0, 0});
		wxRect image(origin, scaled_size_);
		image.Intersect(ViewportRect());
		// The ruler indicators and cursor share a paint event. Sampling their
		// combined bounding box would redraw most of the page on every motion.
		for (wxRegionIterator damage(GetUpdateRegion()); damage; ++damage) {
			wxRect clip = damage.GetRect();
			clip.Intersect(image);
			if (clip.IsEmpty()) continue;
			wxImage overlay(clip.width, clip.height, false);
			overlay.InitAlpha();
			auto *rgb = overlay.GetData(), *alpha = overlay.GetAlpha();
			std::vector<int> columns(clip.width);
			for (int i = 0; i < clip.width; ++i)
				columns[i] = int((clip.x + i - origin.x + .5) * doc_->width / scaled_size_.x);
			for (int y = clip.y; y <= clip.GetBottom(); ++y) {
				int row = int((y - origin.y + .5) * doc_->height / scaled_size_.y);
				auto const *src = mask.data() + row * doc_->width;
				for (int x : columns) {
					*rgb++ = 255;
					*rgb++ = 28;
					*rgb++ = 64;
					*alpha++ = src[x] / 2;
				}
			}
			dc.DrawBitmap(wxBitmap(overlay), clip.GetPosition(), true);
		}
	}
	if (!mouse_inside_ || space_down_ || panning_ || view_drag_ != ViewDrag::None) return;
	auto op = state.active ? state.operation : StrokeMode(state.mode, wxGetKeyState(WXK_SHIFT), wxGetKeyState(WXK_ALT));
	if (op == SelectionOp::Replace) return;
	int x = mouse_screen_.x, y = mouse_screen_.y;
	for (int width : {3, 1}) {
		dc.SetPen(wxPen(width == 3 ? *wxBLACK : *wxWHITE, width));
		dc.DrawLine(x - 3, y, x + 4, y);
		if (op == SelectionOp::Add) dc.DrawLine(x, y - 3, x, y + 4);
	}
}

wxWindow *PsCanvasPanel::BuildQuickSelectOptions(wxWindow *parent) {
	auto *panel = new wxPanel(parent);
	panel->SetBackgroundColour(parent->GetBackgroundColour());
	panel->SetFont(parent->GetFont());
	auto *row = new wxBoxSizer(wxHORIZONTAL);
	auto add = [row, panel](wxWindow *control, int gap) {
		row->Add(control, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, panel->FromDIP(gap));
	};
	wxString labels[] = {_("New Selection"), _("Add to Selection"), _("Subtract from Selection")};
	char const *icons[] = {
		R"(<circle cx="12" cy="12" r="9" fill="none" stroke="#ededed" stroke-width="1.9" stroke-dasharray="3 2"/>)",
		R"(<circle cx="9" cy="14" r="7" fill="none" stroke="#ededed" stroke-width="1.9" stroke-dasharray="3 2"/><path d="M18 1v10M13 6h10" stroke="#ededed" stroke-width="2"/>)",
		R"(<circle cx="9" cy="14" r="7" fill="none" stroke="#ededed" stroke-width="1.9" stroke-dasharray="3 2"/><path d="M13 6h10" stroke="#ededed" stroke-width="2"/>)"
	};
	for (int i = 0; i < 3; ++i) {
		auto mode = static_cast<SelectionOp>(i);
		auto *button = IconButton(panel, MakeSvgIcon(icons[i], FromDIP(16)), labels[i], wxSize(24, 22));
		button->SetSelected(quick_select_.mode == mode);
		button->Bind(wxEVT_BUTTON, [this, mode](wxCommandEvent&) {
			quick_select_.mode = mode;
			CallAfter([this] { if (cb_.on_options_changed) cb_.on_options_changed(); });
		});
		add(button, 2);
	}
	row->AddSpacer(FromDIP(6));
	auto *tip = IconButton(panel, BrushTipIcon(opts_->brush, FromDIP(18)), _("Brush Settings"), wxSize(24, 22));
	auto *arrow = IconButton(panel, CaretIcon(FromDIP(10)), _("Brush Settings"), wxSize(13, 22));
	for (auto *button : {tip, arrow}) {
		button->Bind(wxEVT_BUTTON, [this, tip](wxCommandEvent&) {
			auto pos = tip->ClientToScreen(wxPoint(0, tip->GetSize().y));
			CallAfter([this, pos] { if (cb_.on_brush_picker) cb_.on_brush_picker(pos); });
		});
	}
	add(tip, 0);
	add(arrow, 3);
	auto number = [&](wxString const& name, int& value, int low, int high, wxString const& unit) {
		if (!name.empty()) {
			auto *label = new wxStaticText(panel, wxID_ANY, name);
			label->SetForegroundColour(kTextPrimary);
			add(label, 4);
		}
		auto *field = new EditorNumber(panel, low, high, value, wxSize(62, 22), unit);
		field->Bind(wxEVT_SPINCTRL, [this, field, &value, tip](wxSpinEvent&) {
			value = field->GetValue();
			tip->SetBitmap(BrushTipIcon(opts_->brush, FromDIP(18)));
			Refresh(false);
		});
		add(field, 8);
	};
	number({}, opts_->brush.size, 1, 500, _(" px"));
	if (opts_->active_tool == ToolId::QuickSelection) {
		auto check = [&](wxString const& label, bool& value) {
			auto *box = new EditorCheck(panel, wxID_ANY, label);
			box->SetValue(value);
			box->Bind(wxEVT_CHECKBOX, [box, &value](wxCommandEvent&) { value = box->GetValue(); });
			add(box, 8);
		};
		check(_("Sample All Layers"), opts_->wand_all_layers);
		check(_("Enhance Edge"), quick_select_.enhance_edge);
	}
	else {
		number(_("Hardness:"), opts_->brush.hardness, 0, 100, "%");
		number(_("Opacity:"), opts_->brush.opacity, 1, 100, "%");
	}
	auto *refine = new EditorButton(panel, wxID_ANY, _("Select and Mask..."), ButtonStyle::Tool, wxSize(-1, 20));
	refine->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
		CallAfter([this] { if (cb_.on_command) cb_.on_command(SelectAndMaskCommand); });
	});
	add(refine, 3);
	panel->SetSizerAndFit(row);
	return panel;
}

} // namespace image_editor::ui
