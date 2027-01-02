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
#include "image_editor_controls.h"
#include "image_editor_selection.h"

#include <algorithm>
#include <cmath>
#include <wx/stattext.h>

namespace image_editor::ui {
namespace {

uintptr_t MagneticSnapshot(Document const& doc) {
	if (doc.history_index < 0) return 0;
	return reinterpret_cast<uintptr_t>(doc.history[doc.history_index].layers.data());
}

float Distance(PointF a, PointF b) {
	return std::hypot(a.x - b.x, a.y - b.y);
}

void CachePixels(MagneticState& state, Document const& doc, int x, int y) {
	auto& area = state.area;
	int margin = state.width + 2;
	if ((area.x == 0 || x - margin >= area.x) && (area.Right() == doc.width || x + margin < area.Right()) &&
		(area.y == 0 || y - margin >= area.y) && (area.Bottom() == doc.height || y + margin < area.Bottom())) return;
	margin += 96;
	area.x = std::max(x - margin, 0);
	area.y = std::max(y - margin, 0);
	area.w = std::min(x + margin + 1, doc.width) - area.x;
	area.h = std::min(y + margin + 1, doc.height) - area.y;
	state.pixels = doc.CompositeRegion(area);
	for (size_t i = 0; i < state.pixels.size(); i += 4) {
		auto *p = state.pixels.data() + i;
		if (p[3] == 255) continue;
		for (int c = 0; c < 3; ++c) p[c] = static_cast<uint8_t>((p[c] * p[3] + 127) / 255);
	}
}

// Compare both sides of a pixel boundary. Averaging across each pair of
// neighbours rejects isolated noise. Alpha and chroma count even if two
// colours have identical luminance.
int EdgeStrength(MagneticState const& state, int x, int y, PointF normal) {
	auto const& box = state.area;
	int left = std::max(0, x - box.x - 1), right = std::min(box.w - 1, x - box.x);
	int top = std::max(0, y - box.y - 1), bottom = std::min(box.h - 1, y - box.y);
	auto const *p = state.pixels.data();
	auto const *a = p + (top * box.w + left) * 4, *b = p + (top * box.w + right) * 4;
	auto const *c = p + (bottom * box.w + left) * 4, *d = p + (bottom * box.w + right) * 4;
	int edge = 0;
	for (int channel = 0; channel < 4; ++channel) {
		int gx = b[channel] - a[channel] + d[channel] - c[channel];
		int gy = c[channel] - a[channel] + d[channel] - b[channel];
		int strength = normal.x == 0 && normal.y == 0 ? std::max(std::abs(gx), std::abs(gy))
			: static_cast<int>(std::abs(gx * normal.x + gy * normal.y));
		edge = std::max(edge, strength);
	}
	return edge / 2;
}

// Scan across the motion, favouring edges parallel to it. Predict the next
// offset from the previous snapped point to avoid jumping between close edges.
PointF SnapPoint(MagneticState& state, Document const& doc, PointF at, PointF normal) {
	int cx = wxRound(at.x), cy = wxRound(at.y);
	CachePixels(state, doc, cx, cy);
	float expected = 0;
	if (!state.path.empty()) {
		auto last = state.path.back();
		expected = (last.x - at.x) * normal.x + (last.y - at.y) * normal.y;
	}
	PointF best = at;
	float best_score = -1;
	int threshold = (state.contrast * 255 + 99) / 100;
	auto consider = [&](int x, int y, float offset) {
		if (x < 0 || x > doc.width || y < 0 || y > doc.height) return;
		int edge = EdgeStrength(state, x, y, normal);
		if (edge < threshold) return;
		float score = edge / (1.f + 1.5f * std::abs(offset) / state.width + .32f * std::abs(offset - expected));
		if (score > best_score) {
			best_score = score;
			best = {float(x), float(y)};
		}
	};
	if (state.path.empty()) {
		for (int dy = -state.width; dy <= state.width; ++dy) {
			for (int dx = -state.width; dx <= state.width; ++dx) {
				int d2 = dx * dx + dy * dy;
				if (d2 <= state.width * state.width) consider(cx + dx, cy + dy, std::sqrt(float(d2)));
			}
		}
	}
	else {
		for (int i = -state.width; i <= state.width; ++i)
			consider(wxRound(at.x + normal.x * i), wxRound(at.y + normal.y * i), float(i));
	}
	return best;
}

void FixPoint(MagneticState& state) {
	size_t index = state.path.size() - 1;
	if (state.anchors.empty() || state.anchors.back() != index) state.anchors.push_back(index);
	state.distance = 0;
}

void AppendPoint(MagneticState& state, PointF point) {
	PointF last = state.path.back();
	float length = Distance(last, point);
	if (length < .25f) return;
	// Keep the scanline fill and redraw costs low on long, straight edges.
	if (state.path.size() - 1 > state.anchors.back()) {
		auto prev = state.path[state.path.size() - 2];
		float dx = last.x - prev.x, dy = last.y - prev.y;
		float nx = point.x - last.x, ny = point.y - last.y;
		if (dx * nx + dy * ny > 0 && std::abs(dx * ny - dy * nx) <= .1f * length)
			state.path.pop_back();
	}
	state.path.push_back(point);
	state.distance += length;
	if (state.distance >= 4.f + (100 - state.frequency) * .5f) FixPoint(state);
}

} // namespace

void PsCanvasPanel::MagneticDown(wxMouseEvent& ev) {
	if (!doc_ || !opts_ || panning_ || space_down_ || HasCapture()) return;
	auto& state = magnetic_;
	if (!state.active) {
		// A double click can follow a first click that already closed the loop.
		if (ev.LeftDClick()) return;
		auto at = ScreenToDoc(ev.GetPosition());
		if (at.x < 0 || at.x > doc_->width || at.y < 0 || at.y > doc_->height) return;
		state.operation = opts_->sel_op;
		if (ev.ShiftDown() && ev.AltDown()) state.operation = SelectionOp::Intersect;
		else if (ev.ShiftDown()) state.operation = SelectionOp::Add;
		else if (ev.AltDown()) state.operation = SelectionOp::Subtract;
		state.snapshot = MagneticSnapshot(*doc_);
		state.pointer = at;
		state.path.push_back(SnapPoint(state, *doc_, at, {}));
		FixPoint(state);
		state.active = true;
		Refresh(false);
		return;
	}
	MagneticMove(ev);
	if (!state.active) return;
	if (state.closing || ev.LeftDClick()) { EndMagnetic(false); return; }
	FixPoint(state);
	RefreshRect(wxRect(DocToScreen(state.path.back()), wxSize(1, 1)).Inflate(FromDIP(6)), false);
}

void PsCanvasPanel::MagneticMove(wxMouseEvent& ev) {
	auto& state = magnetic_;
	if (!state.active || !doc_ || panning_ || space_down_ || HasCapture()) return;
	if (MagneticSnapshot(*doc_) != state.snapshot) { EndMagnetic(true); return; }
	auto point = ScreenToDoc(ev.GetPosition());
	point.x = std::clamp(point.x, 0.f, float(doc_->width));
	point.y = std::clamp(point.y, 0.f, float(doc_->height));
	// After removing a fixing point, the pointer is still over the discarded
	// segment. Let it return to the last anchor without re-creating that path.
	if (state.resuming) {
		if (!ev.LeftDown() && !ev.LeftDClick() &&
			Distance(point, state.pointer) > std::max(float(state.width), float(FromDIP(8) / zoom_))) return;
		state.resuming = false;
	}
	float length = Distance(state.pointer, point);
	if (length < .5f && !ev.LeftDown() && !ev.LeftDClick()) return;
	auto first = DocToScreen(state.path.front());
	auto delta = ev.GetPosition() - first;
	bool close = state.path.size() >= 3 && std::hypot(delta.x, delta.y) <= FromDIP(6);
	if (close != state.closing)
		RefreshRect(wxRect(first, DocToScreen(state.path.back())).Inflate(FromDIP(10)), false);
	state.closing = close;
	if (length < .01f) return;
	PointF motion{point.x - state.pointer.x, point.y - state.pointer.y};
	PointF normal{-motion.y / length, motion.x / length};
	// Mouse events can be sparse at low zoom. Follow the intervening pixels
	// too, so a fast pointer still tracks curves and automatic fixing points.
	float spacing = std::clamp(state.width * .15f, 1.f, 3.f);
	int steps = std::max(1, static_cast<int>(std::ceil(length / spacing)));
	wxRect dirty(DocToScreen(state.path.back()), wxSize(1, 1));
	if (state.path.size() > 1) dirty.Union(wxRect(DocToScreen(state.path[state.path.size() - 2]), wxSize(1, 1)));
	for (int i = 1; i <= steps; ++i) {
		float t = float(i) / steps;
		PointF at{state.pointer.x + t * motion.x, state.pointer.y + t * motion.y};
		PointF snapped = SnapPoint(state, *doc_, at, normal);
		AppendPoint(state, snapped);
		dirty.Union(wxRect(DocToScreen(snapped), wxSize(1, 1)));
	}
	state.pointer = point;
	if (close) dirty.Union(wxRect(first, wxSize(1, 1)));
	RefreshRect(dirty.Inflate(FromDIP(7)), false);
}

void PsCanvasPanel::EndMagnetic(bool cancel) {
	auto& state = magnetic_;
	if (!state.active) return;
	state.active = false;
	state.closing = false;
	state.resuming = false;
	state.anchors.clear();
	state.area = {};
	state.pixels.clear();
	auto path = std::move(state.path);
	state.path.clear();
	Refresh(false);
	if (cancel || !doc_ || !opts_ || path.size() < 3 || state.snapshot != MagneticSnapshot(*doc_)) return;
	auto line = path_tools::SimplifyStroke(path, .35f);
	if (line.size() < 3) return;
	path.clear();
	for (auto const& anchor : line) path.push_back(anchor.pt);
	doc_->selection.SetPolygon(path, state.operation, opts_->sel_feather, opts_->sel_antialias);
	doc_->PushHistory("Magnetic Lasso");
	RebuildSelectionOutline();
	if (cb_.on_document_changed) cb_.on_document_changed();
}

void PsCanvasPanel::MagneticBack() {
	auto& state = magnetic_;
	if (!state.active) return;
	if (state.anchors.size() == 1) { EndMagnetic(true); return; }
	state.anchors.pop_back();
	state.path.resize(state.anchors.back() + 1);
	state.pointer = state.path.back();
	state.distance = 0;
	state.closing = false;
	state.resuming = true;
	Refresh(false);
}

bool PsCanvasPanel::MagneticKey(wxKeyEvent& ev) {
	if (!opts_ || opts_->active_tool != ToolId::MagneticLasso || xform_.active) return false;
	int key = ev.GetKeyCode();
	if (!ev.CmdDown() && !ev.AltDown() && (key == '[' || key == ']')) {
		magnetic_.width = std::clamp(magnetic_.width + (key == '[' ? -1 : 1), 1, 256);
		if (cb_.on_options_changed) cb_.on_options_changed();
		return true;
	}
	if (!magnetic_.active) return false;
	switch (key) {
	case WXK_ESCAPE: EndMagnetic(true); return true;
	case WXK_RETURN: case WXK_NUMPAD_ENTER: EndMagnetic(false); return true;
	case WXK_BACK: case WXK_DELETE: MagneticBack(); return true;
	case WXK_UP: case WXK_DOWN: case WXK_LEFT: case WXK_RIGHT: return true;
	default: return false;
	}
}

void PsCanvasPanel::PaintMagnetic(wxDC& dc) {
	auto const& state = magnetic_;
	if (!state.active || !doc_) return;
	wxRect clip;
	dc.GetClippingBox(clip);
	clip.Inflate(FromDIP(8));
	wxPoint prev = DocToScreen(state.path.front());
	wxPoint first = prev;
	wxPen outline(*wxBLACK, 3);
	auto segment = [&](wxPoint to) {
		if (prev != to && clip.Intersects(wxRect(prev, to))) {
			dc.SetPen(outline);
			dc.DrawLine(prev, to);
			dc.SetPen(*wxWHITE_PEN);
			dc.DrawLine(prev, to);
		}
		prev = to;
	};
	for (size_t i = 1; i < state.path.size(); ++i) segment(DocToScreen(state.path[i]));
	if (state.closing) segment(first);
	dc.SetPen(*wxBLACK_PEN);
	for (size_t index : state.anchors) {
		auto at = DocToScreen(state.path[index]);
		if (!clip.Contains(at)) continue;
		bool current = state.resuming && index == state.anchors.back();
		dc.SetBrush(wxBrush(index == 0 || current ? kAccentBlue : *wxWHITE));
		dc.DrawRectangle(wxRect(at, wxSize(1, 1)).Inflate(FromDIP(index == 0 ? 3 : 2)));
	}
	if (state.closing) {
		dc.SetBrush(*wxTRANSPARENT_BRUSH);
		dc.SetPen(*wxWHITE_PEN);
		dc.DrawCircle(first, FromDIP(6));
	}
}

wxWindow *PsCanvasPanel::BuildMagneticOptions(wxWindow *parent) {
	auto *panel = new wxPanel(parent);
	panel->SetBackgroundColour(parent->GetBackgroundColour());
	panel->SetFont(parent->GetFont());
	auto *row = new wxBoxSizer(wxHORIZONTAL);
	auto add = [&](wxString const& title, int& value, int maximum, wxString const& unit) {
		auto *label = new wxStaticText(panel, wxID_ANY, title);
		label->SetForegroundColour(kTextPrimary);
		row->Add(label, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(4));
		auto *field = new EditorNumber(panel, 1, maximum, value, wxSize(unit.empty() ? 44 : 62, 20), unit);
		field->Bind(wxEVT_SPINCTRL, [&value](wxSpinEvent& event) { value = event.GetPosition(); });
		row->Add(field, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));
	};
	add(_("Width:"), magnetic_.width, 256, _(" px"));
	add(_("Contrast:"), magnetic_.contrast, 100, "%");
	add(_("Frequency:"), magnetic_.frequency, 100, {});
	auto *refine = new EditorButton(panel, wxID_ANY, _("Select and Mask..."), ButtonStyle::Tool, wxSize(-1, 20));
	refine->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
		CallAfter([this] {
			EndMagnetic(false);
			if (cb_.on_command) cb_.on_command(SelectAndMaskCommand);
		});
	});
	row->Add(refine, 0, wxALIGN_CENTER_VERTICAL);
	panel->SetSizerAndFit(row);
	return panel;
}

} // namespace image_editor::ui
