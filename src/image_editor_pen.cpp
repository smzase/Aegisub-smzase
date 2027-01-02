// Copyright (c) 2026, Aegisub-smzase contributors
//
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.

#include "image_editor_pen.h"

#include "image_editor_canvas.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <numeric>

#include <wx/dc.h>
#include <wx/msgdlg.h>

namespace image_editor::ui {
namespace {

using path_tools::HitKind;
using Mode = PenState::Mode;

PointF Delta(PointF a, PointF b) { return {a.x - b.x, a.y - b.y}; }
PointF Offset(PointF p, PointF amount) { return {p.x + amount.x, p.y + amount.y}; }
PointF Scale(PointF p, float factor) { return {p.x * factor, p.y * factor}; }
float Length(PointF p) { return std::hypot(p.x, p.y); }
float Dot(PointF a, PointF b) { return a.x * b.x + a.y * b.y; }

PointF Constrained(PointF delta) {
	constexpr float step = std::numbers::pi_v<float> / 4;
	float angle = std::round(std::atan2(delta.y, delta.x) / step) * step;
	PointF axis{std::cos(angle), std::sin(angle)};
	if (std::abs(axis.x) < 1e-6f) axis.x = 0;
	if (std::abs(axis.y) < 1e-6f) axis.y = 0;
	return Scale(axis, Dot(axis, delta));
}

VectorPath *Current(Document& doc) {
	if (doc.active_path < 0 || doc.active_path >= int(doc.paths.size())) return nullptr;
	return &doc.paths[doc.active_path];
}

// A snapshot can be replaced even when the history limit keeps its index
// unchanged. Invalidate point indices after edits from the panel or Undo.
uintptr_t Snapshot(Document const& doc) {
	if (doc.history_index < 0) return 0;
	return reinterpret_cast<uintptr_t>(doc.history[doc.history_index].layers.data());
}

void SyncSelection(PenState& pen, Document const& doc) {
	if (pen.path == doc.active_path && pen.snapshot == Snapshot(doc)) {
		if (pen.selected.empty()) return;
		if (pen.path >= 0 && pen.path < int(doc.paths.size()) && pen.selected.back() < doc.paths[pen.path].anchors.size()) return;
	}
	pen = {};
	pen.path = doc.active_path;
	pen.snapshot = Snapshot(doc);
}

bool HasRoom(Document const& doc, size_t count) {
	for (auto const& path : doc.paths) count += path.anchors.size();
	return count <= path_tools::max_anchors;
}

bool Valid(PathAnchor const& a) {
	auto bounded = [](PointF p) { return std::abs(p.x) <= 1e6f && std::abs(p.y) <= 1e6f; };
	return bounded(a.pt) && (!a.has_in || bounded(a.in_ctrl)) && (!a.has_out || bounded(a.out_ctrl));
}

void DeleteSelected(VectorPath& path, PenState& pen) {
	if (pen.selected.size() == 1) path_tools::DeleteAnchor(path, pen.selected.front());
	else {
		size_t written = 0;
		auto next = pen.selected.begin();
		for (size_t i = 0; i < path.anchors.size(); ++i) {
			if (next != pen.selected.end() && i == *next) ++next;
			else path.anchors[written++] = path.anchors[i];
		}
		path.anchors.resize(written);
	}
	if (path.anchors.size() < 2) path.closed = false;
	pen.selected.clear();
	pen.hit = {};
}

bool IsHandle(HitKind kind) {
	return kind == HitKind::Incoming || kind == HitKind::Outgoing;
}

// Smooth handles stay collinear without changing the opposite handle length.
// Independent handles remain independent after releasing Alt.
bool Linked(PathAnchor const& point) {
	if (!point.has_in || !point.has_out) return false;
	auto a = Delta(point.in_ctrl, point.pt), b = Delta(point.out_ctrl, point.pt);
	return Dot(a, b) < 0 && std::abs(a.x * b.y - a.y * b.x) <= .0005f * Length(a) * Length(b);
}

void MoveHandle(PathAnchor& a, HitKind kind, PointF delta, bool constrain, bool unlinked) {
	bool incoming = kind == HitKind::Incoming;
	auto& handle = incoming ? a.in_ctrl : a.out_ctrl;
	auto& opposite = incoming ? a.out_ctrl : a.in_ctrl;
	bool linked = !unlinked && Linked(a);
	auto direction = Offset(Delta(handle, a.pt), delta);
	if (constrain) direction = Constrained(direction);
	handle = Offset(a.pt, direction);
	if (linked && Length(direction) > 0) {
		float ratio = Length(Delta(opposite, a.pt)) / Length(direction);
		opposite = Delta(a.pt, Scale(direction, ratio));
	}
}

void DragAnchor(PenState const& pen, PathAnchor& point, PointF delta, bool constrain) {
	if (pen.mode == Mode::Handle) MoveHandle(point, pen.hit.kind, delta, constrain, pen.unlinked);
	else if (pen.mode == Mode::Convert) {
		if (constrain) delta = Constrained(delta);
		point.has_in = point.has_out = true;
		point.in_ctrl = Delta(point.pt, delta);
		point.out_ctrl = Offset(point.pt, delta);
	}
	else path_tools::Translate(point, constrain ? Constrained(delta) : delta);
}

// Apply the selection once, on release. A marquee can also activate a path
// while the document has no current path.
void SelectBox(PenState& pen, Document& doc) {
	auto in_box = [&](PathAnchor const& a) {
		return a.pt.x >= std::min(pen.start.x, pen.current.x) && a.pt.x <= std::max(pen.start.x, pen.current.x) &&
			a.pt.y >= std::min(pen.start.y, pen.current.y) && a.pt.y <= std::max(pen.start.y, pen.current.y);
	};
	if (!pen.additive) pen.selected.clear();
	if (!pen.moved) return;
	if (!Current(doc)) {
		for (int i = int(doc.paths.size()) - 1; i >= 0; --i) {
			auto const& points = doc.paths[i].anchors;
			if (std::any_of(points.begin(), points.end(), in_box)) {
				doc.active_path = pen.path = i;
				break;
			}
		}
	}
	auto *path = Current(doc);
	if (!path) return;
	for (size_t i = 0; i < path->anchors.size(); ++i)
		if (in_box(path->anchors[i])) pen.selected.push_back(i);
	std::sort(pen.selected.begin(), pen.selected.end());
	pen.selected.erase(std::unique(pen.selected.begin(), pen.selected.end()), pen.selected.end());
}

void SmoothFreehand(VectorPath& path) {
	auto& points = path.anchors;
	for (size_t i = 0; i < points.size(); ++i) {
		if (!path.closed && (i == 0 || i + 1 == points.size())) continue;
		auto& a = points[i];
		auto prev = points[(i + points.size() - 1) % points.size()].pt;
		auto next = points[(i + 1) % points.size()].pt;
		auto incoming = Delta(a.pt, prev), outgoing = Delta(next, a.pt);
		float before = Length(incoming), after = Length(outgoing);
		// Keep pronounced corners and cusps sharp. Weight the tangent by
		// segment lengths to avoid overshoot at irregularly spaced samples.
		if (Dot(incoming, outgoing) <= .35f * before * after) continue;
		auto tangent = Offset(Scale(incoming, 1 / before), Scale(outgoing, 1 / after));
		tangent = Scale(tangent, 1.f / (3 * Length(tangent)));
		a.has_in = a.has_out = true;
		a.in_ctrl = Delta(a.pt, Scale(tangent, before));
		a.out_ctrl = Offset(a.pt, Scale(tangent, after));
	}
}

bool Freeform(wxWindow *parent, PenState& pen, Document& doc, float unit) {
	if (pen.line.size() < 2) return false;
	VectorPath path;
	path.name.clear();
	path.anchors = path_tools::SimplifyStroke(pen.line, unit * 1.5f);
	if (path.anchors.size() >= 4 && Length(Delta(pen.current, pen.start)) <= unit * 7) {
		path.closed = true;
		path.anchors.pop_back();
	}
	SmoothFreehand(path);
	auto *current = Current(doc);
	bool reuse = current && current->anchors.empty();
	if ((!reuse && doc.paths.size() >= path_tools::max_paths) || !HasRoom(doc, path.anchors.size()) ||
		!std::all_of(path.anchors.begin(), path.anchors.end(), Valid)) {
		wxMessageBox(_("The path is too complex or extends beyond the supported coordinates."),
			_("Freeform Pen"), wxOK | wxICON_INFORMATION, parent);
		return false;
	}
	if (reuse) {
		current->anchors = std::move(path.anchors);
		current->closed = path.closed;
		doc.PushHistory("Freeform Pen");
	}
	else {
		std::vector<VectorPath> paths;
		paths.push_back(std::move(path));
		std::vector<int> rows;
		path_tools::AppendPaths(doc, rows, std::move(paths), "Freeform Pen");
	}
	pen.selected.clear();
	pen.path = doc.active_path;
	return true;
}

} // namespace

void PsCanvasPanel::PenDown(wxMouseEvent& ev) {
	if (!doc_ || !opts_ || HasCapture() || pen_.active) return;
	auto tool = ev.CmdDown() ? ToolId::DirectSelect : opts_->active_tool;
	PointF at = ScreenToDoc(ev.GetPosition());
	path_tools::PathHit hit;
	if (tool != ToolId::FreeformPen) hit = path_tools::PickPath(*doc_, at, float(FromDIP(7) / zoom_));
	if (tool == ToolId::AddAnchor && (hit.kind != HitKind::Edge || hit.t <= 0 || hit.t >= 1 || !HasRoom(*doc_, 1))) return;
	if (tool == ToolId::DeleteAnchor && hit.kind != HitKind::Anchor) return;
	if (tool == ToolId::ConvertAnchor && (hit.kind == HitKind::None || hit.kind == HitKind::Edge)) return;
	if (hit.path >= 0 && hit.path != doc_->active_path) {
		doc_->active_path = hit.path;
		if (cb_.on_document_changed) cb_.on_document_changed();
	}
	SyncSelection(pen_, *doc_);
	pen_.start = pen_.current = at;
	pen_.additive = ev.ShiftDown();
	pen_.unlinked = ev.AltDown() || tool == ToolId::ConvertAnchor;
	pen_.moved = pen_.inserted = false;
	pen_.hit = hit;
	pen_.before_selection = pen_.selected;
	auto begin = [&](Mode mode) {
		pen_.mode = mode;
		pen_.active = true;
		CaptureMouse();
		Refresh(false);
	};
	if (tool == ToolId::FreeformPen) {
		pen_.line = {at};
		begin(Mode::Freeform);
		return;
	}
	if (hit.kind == HitKind::None) {
		begin(Mode::Marquee);
		return;
	}
	auto& path = doc_->paths[hit.path];
	auto& points = path.anchors;
	if (tool == ToolId::DeleteAnchor) {
		pen_.selected = {hit.index};
		DeleteSelected(path, pen_);
		doc_->PushHistory("Delete Anchor Point");
		pen_.snapshot = Snapshot(*doc_);
		if (cb_.on_document_changed) cb_.on_document_changed();
		Refresh(false);
		return;
	}
	Mode mode = Mode::Points;
	if (tool == ToolId::AddAnchor) {
		pen_.preceding_handle = points[hit.index].out_ctrl;
		pen_.following_handle = points[(hit.index + 1) % points.size()].in_ctrl;
		path_tools::InsertAnchor(path, hit.index, hit.t);
		pen_.inserted = true;
		pen_.selected = {hit.index + 1};
		pen_.hit.kind = HitKind::Anchor;
		pen_.hit.index = hit.index + 1;
	}
	else if (IsHandle(hit.kind)) {
		pen_.selected = {hit.index};
		mode = Mode::Handle;
	}
	else if (tool == ToolId::ConvertAnchor || (hit.kind == HitKind::Anchor && ev.AltDown())) {
		pen_.selected = {hit.index};
		mode = Mode::Convert;
	}
	else {
		auto& selected = pen_.selected;
		auto pos = std::lower_bound(selected.begin(), selected.end(), hit.index);
		bool included = pos != selected.end() && *pos == hit.index;
		if (included && ev.ShiftDown() && hit.kind == HitKind::Anchor) {
			selected.erase(pos);
			pen_.hit = {};
			Refresh(false);
			return;
		}
		if (!ev.ShiftDown() && (!included || hit.kind == HitKind::Edge)) selected.clear();
		auto select = [&](size_t i) {
			auto where = std::lower_bound(selected.begin(), selected.end(), i);
			if (where == selected.end() || *where != i) selected.insert(where, i);
		};
		select(hit.index);
		if (hit.kind == HitKind::Edge) select((hit.index + 1) % points.size());
	}
	pen_.original.clear();
	pen_.original.reserve(pen_.selected.size());
	for (size_t i : pen_.selected) pen_.original.push_back(points[i]);
	begin(mode);
}

void PsCanvasPanel::PenMove(wxMouseEvent& ev) {
	if (!pen_.active || !doc_ || (!ev.LeftIsDown() && !ev.LeftUp())) return;
	if (pen_.snapshot != Snapshot(*doc_) || pen_.path != doc_->active_path) {
		EndPen(true);
		return;
	}
	auto at = ScreenToDoc(ev.GetPosition());
	auto delta = Delta(at, pen_.start);
	if (!pen_.moved && Length(delta) * zoom_ < FromDIP(2)) return;
	pen_.moved = true;
	pen_.current = at;
	if (pen_.mode == Mode::Freeform) {
		float distance = Length(Delta(at, pen_.line.back()));
		if (distance * zoom_ >= FromDIP(2) || (ev.LeftUp() && distance > 0)) pen_.line.push_back(at);
	}
	else if (pen_.mode != Mode::Marquee) {
		auto *path = Current(*doc_);
		if (!path || pen_.selected.empty() || pen_.selected.back() >= path->anchors.size()) {
			EndPen(true);
			return;
		}
		if (ev.AltDown()) pen_.unlinked = true;
		for (size_t i = 0; i < pen_.selected.size(); ++i) {
			auto& point = path->anchors[pen_.selected[i]];
			point = pen_.original[i];
			DragAnchor(pen_, point, delta, ev.ShiftDown());
		}
	}
	Refresh(false);
}

void PsCanvasPanel::EndPen(bool cancel) {
	if (!pen_.active) return;
	pen_.active = false;
	if (HasCapture()) ReleaseMouse();
	if (!doc_ || pen_.snapshot != Snapshot(*doc_) || pen_.path != doc_->active_path) {
		pen_ = {};
		Refresh(false);
		return;
	}
	bool notify = false;
	auto *path = Current(*doc_);
	if (pen_.mode == Mode::Freeform) {
		if (!cancel && pen_.moved) notify = Freeform(this, pen_, *doc_, float(FromDIP(1) / zoom_));
	}
	else if (pen_.mode == Mode::Marquee) {
		if (!cancel) {
			int previous = doc_->active_path;
			SelectBox(pen_, *doc_);
			notify = previous != doc_->active_path;
		}
	}
	else if (path && !pen_.selected.empty() && pen_.selected.back() < path->anchors.size()) {
		auto& points = path->anchors;
		if (pen_.mode == Mode::Convert && !pen_.moved && points.size() > 1 && !cancel)
			path_tools::ConvertAnchor(*path, pen_.hit.index);
		for (size_t i : pen_.selected) if (!Valid(points[i])) cancel = true;
		if (cancel) {
			for (size_t i = 0; i < pen_.selected.size(); ++i) points[pen_.selected[i]] = pen_.original[i];
			if (pen_.inserted) {
				points.erase(points.begin() + pen_.hit.index);
				points[pen_.hit.index - 1].out_ctrl = pen_.preceding_handle;
				points[pen_.hit.index % points.size()].in_ctrl = pen_.following_handle;
			}
		}
		else if (pen_.inserted || pen_.moved || (pen_.mode == Mode::Convert && points.size() > 1)) {
			if (pen_.inserted) doc_->PushHistory("Add Anchor Point");
			else if (pen_.mode == Mode::Handle) doc_->PushHistory("Move Direction Point");
			else if (pen_.mode == Mode::Convert) doc_->PushHistory("Convert Point");
			else doc_->PushHistory("Move Anchor Point");
			notify = true;
		}
	}
	if (cancel) {
		pen_.selected = std::move(pen_.before_selection);
		pen_.hit = {};
	}
	pen_.snapshot = Snapshot(*doc_);
	pen_.before_selection.clear();
	pen_.original.clear();
	pen_.line.clear();
	if (notify && cb_.on_document_changed) cb_.on_document_changed();
	Refresh(false);
}

bool PsCanvasPanel::PenKey(wxKeyEvent& ev) {
	if (!doc_ || !opts_ || xform_.active || crop_active_ || !IsPenSubtool(opts_->active_tool)) return false;
	int key = ev.GetKeyCode();
	if (pen_.active) {
		if (key == WXK_ESCAPE || (ev.CmdDown() && key == 'Z')) EndPen(true);
		else if (key == WXK_RETURN || key == WXK_NUMPAD_ENTER) EndPen(false);
		return true;
	}
	SyncSelection(pen_, *doc_);
	auto *path = Current(*doc_);
	if (!path) return !ev.CmdDown() && (key == WXK_DELETE || key == WXK_BACK);
	auto& points = path->anchors;
	if (ev.CmdDown() && key == 'A' && !ev.AltDown() && !ev.ShiftDown() && !points.empty()) {
		pen_.selected.resize(points.size());
		std::iota(pen_.selected.begin(), pen_.selected.end(), size_t(0));
		pen_.hit = {};
		Refresh(false);
		return true;
	}
	if (key == WXK_ESCAPE || (ev.CmdDown() && key == 'D' && !ev.ShiftDown() && !pen_.selected.empty())) {
		if (pen_.selected.empty()) {
			doc_->active_path = -1;
			if (cb_.on_document_changed) cb_.on_document_changed();
		}
		pen_ = {};
		Refresh(false);
		return true;
	}
	if (ev.CmdDown()) return false;
	bool remove = key == WXK_DELETE || key == WXK_BACK;
	bool nudge = key == WXK_LEFT || key == WXK_RIGHT || key == WXK_UP || key == WXK_DOWN;
	if (!remove && !nudge) return false;
	// A Delete intended for a path must never clear the active pixel layer.
	if (pen_.selected.empty() || pen_.selected.back() >= points.size()) return true;
	bool handle = IsHandle(pen_.hit.kind) && pen_.hit.index < points.size();
	if (remove) {
		if (handle) {
			auto& point = points[pen_.hit.index];
			if (pen_.hit.kind == HitKind::Incoming) point.has_in = false;
			else point.has_out = false;
			pen_.hit = {};
			doc_->PushHistory("Delete Direction Point");
		}
		else {
			DeleteSelected(*path, pen_);
			doc_->PushHistory("Delete Anchor Point");
		}
	}
	else {
		float step = ev.ShiftDown() ? 10.f : 1.f;
		if (key == WXK_LEFT || key == WXK_UP) step = -step;
		PointF delta{};
		if (key == WXK_UP || key == WXK_DOWN) delta.y = step;
		else delta.x = step;
		std::vector<PathAnchor> updated;
		updated.reserve(pen_.selected.size());
		for (size_t index : pen_.selected) {
			auto& a = updated.emplace_back(points[index]);
			if (handle) MoveHandle(a, pen_.hit.kind, delta, false, ev.AltDown());
			else path_tools::Translate(a, delta);
			if (!Valid(a)) return true;
		}
		for (size_t i = 0; i < updated.size(); ++i) points[pen_.selected[i]] = updated[i];
		doc_->PushHistory(handle ? "Move Direction Point" : "Move Anchor Point");
	}
	pen_.snapshot = Snapshot(*doc_);
	if (cb_.on_document_changed) cb_.on_document_changed();
	Refresh(false);
	return true;
}

void PsCanvasPanel::PaintPenSelection(wxDC& dc) {
	if (!doc_ || !opts_ || !IsPenSubtool(opts_->active_tool)) return;
	if (!pen_.active) SyncSelection(pen_, *doc_);
	if (pen_.active && pen_.mode == Mode::Freeform) {
		if (pen_.line.empty()) return;
		std::vector<wxPoint> samples;
		samples.reserve(pen_.line.size() + 1);
		for (auto p : pen_.line) samples.push_back(DocToScreen(p));
		samples.push_back(DocToScreen(pen_.current));
		dc.SetPen(wxPen(kAccentBlue, FromDIP(1)));
		dc.DrawLines(int(samples.size()), samples.data());
		if (pen_.line.size() > 3 && Length(Delta(pen_.current, pen_.start)) * zoom_ <= FromDIP(7)) {
			dc.SetBrush(*wxTRANSPARENT_BRUSH);
			dc.DrawCircle(samples.front(), FromDIP(5));
		}
		return;
	}
	if (pen_.active && pen_.mode == Mode::Marquee && pen_.moved) {
		dc.SetPen(wxPen(kAccentBlue, 1, wxPENSTYLE_SHORT_DASH));
		dc.SetBrush(*wxTRANSPARENT_BRUSH);
		dc.DrawRectangle(wxRect(DocToScreen(pen_.start), DocToScreen(pen_.current)));
	}
	auto *path = Current(*doc_);
	if (!path || pen_.path != doc_->active_path) return;
	int size = FromDIP(7);
	dc.SetPen(wxPen(*wxWHITE));
	dc.SetBrush(wxBrush(kAccentBlue));
	for (size_t index : pen_.selected) {
		if (index >= path->anchors.size()) continue;
		auto const& point = path->anchors[index];
		auto pos = DocToScreen(point.pt);
		dc.DrawRectangle(pos.x - size / 2, pos.y - size / 2, size, size);
		if (pen_.hit.index == index && IsHandle(pen_.hit.kind)) {
			auto control = pen_.hit.kind == HitKind::Incoming ? point.in_ctrl : point.out_ctrl;
			dc.DrawCircle(DocToScreen(control), FromDIP(4));
		}
	}
}

} // namespace image_editor::ui
