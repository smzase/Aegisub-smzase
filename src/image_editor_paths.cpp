// Copyright (c) 2026, Aegisub-smzase contributors
//
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.

#include "image_editor_paths.h"

#include "image_editor_canvas.h"
#include "image_editor_controls.h"
#include "image_editor_fill.h"
#include "image_editor_pen.h"

#include <algorithm>
#include <boost/scope_exit.hpp>
#include <cmath>
#include <numbers>
#include <unordered_set>
#include <vector>

#include <wx/dialog.h>
#include <wx/msgdlg.h>
#include <wx/stattext.h>
#include <wx/utils.h>
#include <wx/vlbox.h>

namespace image_editor::ui {
namespace path_tools {
namespace {

float Projection(PointF p, PointF a, PointF b) {
	float dx = b.x - a.x, dy = b.y - a.y;
	float length = dx * dx + dy * dy;
	return length ? std::clamp(((p.x - a.x) * dx + (p.y - a.y) * dy) / length, 0.f, 1.f) : 0;
}

PointF Mix(PointF a, PointF b, float t) {
	return {std::lerp(a.x, b.x, t), std::lerp(a.y, b.y, t)};
}

float DistanceSquared(PointF p, PointF q) {
	float x = p.x - q.x, y = p.y - q.y;
	return x * x + y * y;
}

// Iterative Douglas-Peucker simplification of an open segment of a polyline.
// The caller supplies the final endpoint so consecutive arcs share one point.
void SimplifyArc(std::vector<PointF> const& line, size_t begin, size_t end, float tolerance,
	std::vector<PathAnchor>& result) {
	if (!tolerance) {
		for (size_t i = begin; i < end; ++i) result.push_back({line[i], {}, {}});
		return;
	}
	std::vector<std::pair<size_t, size_t>> arcs{{begin, end}};
	while (!arcs.empty()) {
		auto [a, b] = arcs.back();
		arcs.pop_back();
		float largest = tolerance * tolerance;
		size_t split = a;
		for (size_t i = a + 1; i < b; ++i) {
			float t = Projection(line[i], line[a], line[b]);
			float distance = DistanceSquared(line[i], Mix(line[a], line[b], t));
			if (distance > largest) {
				largest = distance;
				split = i;
			}
		}
		if (split == a) result.push_back({line[a], {}, {}});
		else {
			// Long sawtooth contours otherwise repeatedly split at the first
			// point and turn simplification into a quadratic operation.
			if (b - a > 512 && std::min(split - a, b - split) < (b - a) / 16) split = (a + b) / 2;
			arcs.emplace_back(split, b);
			arcs.emplace_back(a, split);
		}
	}
}

struct Cubic {
	PointF a, b, c, d;

	std::pair<Cubic, Cubic> Split(float t) const {
		auto ab = Mix(a, b, t), bc = Mix(b, c, t), cd = Mix(c, d, t);
		auto abc = Mix(ab, bc, t), bcd = Mix(bc, cd, t);
		auto p = Mix(abc, bcd, t);
		return {{a, ab, abc, p}, {p, bcd, cd, d}};
	}
};

Cubic Segment(PathAnchor const& a, PathAnchor const& b) {
	return {a.pt, a.has_out ? a.out_ctrl : a.pt, b.has_in ? b.in_ctrl : b.pt, b.pt};
}

// Reject control hulls outside the click radius. Subdivide nearby curves
// to subpixel accuracy and preserve the parameter for exact insertion.
void HitCurve(Cubic const& curve, PointF at, float precision, float lo, float hi,
	int path, size_t index, PathHit& best) {
	float x = std::clamp(at.x, std::min({curve.a.x, curve.b.x, curve.c.x, curve.d.x}),
		std::max({curve.a.x, curve.b.x, curve.c.x, curve.d.x}));
	float y = std::clamp(at.y, std::min({curve.a.y, curve.b.y, curve.c.y, curve.d.y}),
		std::max({curve.a.y, curve.b.y, curve.c.y, curve.d.y}));
	if (DistanceSquared(at, {x, y}) >= best.distance) return;
	if (hi - lo > 1.f / 65536 && (DistanceSquared(curve.b, Mix(curve.a, curve.d, 1.f / 3)) > precision ||
		DistanceSquared(curve.c, Mix(curve.a, curve.d, 2.f / 3)) > precision)) {
		auto [left, right] = curve.Split(.5f);
		float mid = (lo + hi) * .5f;
		HitCurve(left, at, precision, lo, mid, path, index, best);
		HitCurve(right, at, precision, mid, hi, path, index, best);
		return;
	}
	float t = Projection(at, curve.a, curve.d);
	float distance = DistanceSquared(at, Mix(curve.a, curve.d, t));
	if (distance < best.distance) best = {HitKind::Edge, path, index, std::lerp(lo, hi, t), distance};
}

} // namespace

std::vector<PathAnchor> SimplifyStroke(std::vector<PointF> const& line, float tolerance) {
	std::vector<PathAnchor> result;
	if (!line.empty()) {
		SimplifyArc(line, 0, line.size() - 1, tolerance, result);
		result.push_back({line.back(), {}, {}});
	}
	return result;
}

PathHit PickPath(Document const& doc, PointF at, float radius) {
	PathHit hit;
	hit.distance = radius * radius;
	for (int p = 0; p < int(doc.paths.size()); ++p) {
		auto const& points = doc.paths[p].anchors;
		for (size_t i = 0; i < points.size(); ++i) {
			auto test = [&](HitKind kind, PointF point) {
				float distance = DistanceSquared(at, point);
				if (distance < hit.distance || (distance == hit.distance && p == doc.active_path))
					hit = {kind, p, i, 0, distance};
			};
			auto const& a = points[i];
			test(HitKind::Anchor, a.pt);
			if (p == doc.active_path) {
				if (a.has_in) test(HitKind::Incoming, a.in_ctrl);
				if (a.has_out) test(HitKind::Outgoing, a.out_ctrl);
			}
		}
	}
	if (hit.path >= 0) return hit;
	for (int offset = 0; offset < int(doc.paths.size()); ++offset) {
		// A duplicate may coincide exactly with its original.
		int p = (std::max(0, doc.active_path) + offset) % int(doc.paths.size());
		auto const& path = doc.paths[p];
		auto const& points = path.anchors;
		if (points.size() < 2) continue;
		for (size_t i = 0; i + 1 < points.size() + size_t(path.closed); ++i) {
			auto const& a = points[i];
			auto const& b = points[(i + 1) % points.size()];
			if (a.has_out || b.has_in)
				HitCurve(Segment(a, b), at, radius * radius / 1600, 0, 1, p, i, hit);
			else {
				float t = Projection(at, a.pt, b.pt);
				float distance = DistanceSquared(at, Mix(a.pt, b.pt, t));
				if (distance < hit.distance) hit = {HitKind::Edge, p, i, t, distance};
			}
		}
	}
	return hit;
}

void ConvertAnchor(VectorPath& path, size_t index) {
	auto& points = path.anchors;
	auto& point = points[index];
	if (point.has_in || point.has_out) {
		point.has_in = point.has_out = false;
		return;
	}
	point.has_in = index != 0 || path.closed;
	point.has_out = index + 1 != points.size() || path.closed;
	auto prev = point.has_in ? points[(index + points.size() - 1) % points.size()].pt : point.pt;
	auto next = point.has_out ? points[(index + 1) % points.size()].pt : point.pt;
	float length = std::sqrt(DistanceSquared(prev, next));
	if (length < .0001f) {
		// Two-point closed paths need a normal to their common chord.
		PointF n{(next.y - point.pt.y) / 3.f, (point.pt.x - next.x) / 3.f};
		point.in_ctrl = {point.pt.x - n.x, point.pt.y - n.y};
		point.out_ctrl = {point.pt.x + n.x, point.pt.y + n.y};
		return;
	}
	float dx = (next.x - prev.x) / (3 * length), dy = (next.y - prev.y) / (3 * length);
	float incoming = std::sqrt(DistanceSquared(prev, point.pt));
	float outgoing = std::sqrt(DistanceSquared(next, point.pt));
	point.in_ctrl = {point.pt.x - dx * incoming, point.pt.y - dy * incoming};
	point.out_ctrl = {point.pt.x + dx * outgoing, point.pt.y + dy * outgoing};
}

void InsertAnchor(VectorPath& path, size_t index, float t) {
	auto& points = path.anchors;
	auto& a = points[index];
	auto& b = points[(index + 1) % points.size()];
	PathAnchor inserted;
	if (a.has_out || b.has_in) {
		auto [first, second] = Segment(a, b).Split(t);
		inserted = {first.d, first.c, second.b, true, true};
		a.out_ctrl = first.b;
		b.in_ctrl = second.c;
	}
	else inserted.pt = Mix(a.pt, b.pt, t);
	points.insert(points.begin() + index + 1, inserted);
}

// Invert a previous de Casteljau split when the two neighbouring arcs still
// belong to one cubic. Verify both arms before altering either.
static void RestoreCurve(PathAnchor& prev, PathAnchor const& point, PathAnchor& next) {
	if (!point.has_in || !point.has_out) return;
	float before = std::sqrt(DistanceSquared(point.pt, point.in_ctrl));
	float after = std::sqrt(DistanceSquared(point.pt, point.out_ctrl));
	if (!before || !after) return;
	float t = before / (before + after);
	if (t <= .0001f || t >= .9999f) return;
	auto curve = Segment(prev, next);
	curve.b = Mix(curve.a, curve.b, 1.f / t);
	curve.c = Mix(curve.d, curve.c, 1.f / (1.f - t));
	auto bounded = [](PointF p) { return std::abs(p.x) <= 1e6f && std::abs(p.y) <= 1e6f; };
	if (!bounded(curve.b) || !bounded(curve.c)) return;
	auto [left, right] = curve.Split(t);
	auto close = [](PointF a, PointF b) { return DistanceSquared(a, b) < .0001f; };
	if (!close(left.d, point.pt) || !close(left.c, point.in_ctrl) || !close(right.b, point.out_ctrl)) return;
	if (prev.has_out) prev.out_ctrl = curve.b;
	if (next.has_in) next.in_ctrl = curve.c;
}

void DeleteAnchor(VectorPath& path, size_t index) {
	auto& points = path.anchors;
	if (points.size() > 2 && (path.closed || (index > 0 && index + 1 < points.size())))
		RestoreCurve(points[(index + points.size() - 1) % points.size()], points[index], points[(index + 1) % points.size()]);
	points.erase(points.begin() + index);
	if (points.size() < 2) path.closed = false;
}

void Translate(PathAnchor& a, PointF delta) {
	a.pt.x += delta.x;
	a.pt.y += delta.y;
	if (a.has_in) { a.in_ctrl.x += delta.x; a.in_ctrl.y += delta.y; }
	if (a.has_out) { a.out_ctrl.x += delta.x; a.out_ctrl.y += delta.y; }
}

void AppendPaths(Document& doc, std::vector<int>& rows, std::vector<VectorPath> paths, char const *label) {
	int first = int(doc.paths.size());
	std::unordered_set<std::string> names;
	for (auto const& path : doc.paths) names.insert(path.name);
	auto base = _("Work Path").utf8_string();
	int serial = first + 1;
	for (auto& path : paths) {
		if (path.name.empty()) {
			do {
				path.name = serial == 1 ? base : base + " " + std::to_string(serial);
				++serial;
			} while (!names.insert(path.name).second);
		}
		else if (!names.insert(path.name).second) {
			auto name = path.name;
			int suffix = 2;
			do path.name = name + " " + std::to_string(suffix++);
			while (!names.insert(path.name).second);
		}
	}
	doc.paths.reserve(first + paths.size());
	rows.reserve(paths.size());
	rows.clear();
	for (auto& path : paths) {
		rows.push_back(int(doc.paths.size()));
		doc.paths.push_back(std::move(path));
	}
	doc.active_path = first;
	doc.PushHistory(label);
}

} // namespace path_tools
namespace {

using namespace path_tools;

// Split the ring across distant vertices and preserve narrow features.
VectorPath Simplify(std::vector<PointF>& corners, float tolerance) {
	VectorPath path;
	path.name.clear();
	path.closed = true;
	PointF first = corners.front();
	size_t opposite = 1;
	for (size_t i = 2; i < corners.size(); ++i)
		if (DistanceSquared(corners[i], first) > DistanceSquared(corners[opposite], first)) opposite = i;
	corners.push_back(first);
	SimplifyArc(corners, 0, opposite, tolerance, path.anchors);
	SimplifyArc(corners, opposite, corners.size() - 1, tolerance, path.anchors);
	// A pixel, a thin strip or a small hole can be narrower than the requested
	// tolerance. Retain the original outline instead of collapsing it to a line.
	if (path.anchors.size() < 3) {
		path.anchors.clear();
		for (size_t i = 0; i + 1 < corners.size(); ++i) path.anchors.push_back({corners[i], {}, {}});
	}
	return path;
}

// Follow pixel edges with selected pixels on the right. At a diagonal contact
// turn right first, so the two components stay distinct. Every loop (including
// holes) has an eastbound edge, the only edge type the outer scan must mark.
std::vector<VectorPath> TraceSelection(Document const& doc, float tolerance) {
	auto const& mask = doc.selection;
	int w = mask.width, h = mask.height;
	if (!mask.active || w <= 0 || h <= 0 || mask.alpha.size() != size_t(w) * h) return {};
	int threshold = std::min(128, int(*std::max_element(mask.alpha.begin(), mask.alpha.end())));
	if (!threshold) return {};
	auto inside = [&](int x, int y) {
		return x >= 0 && y >= 0 && x < w && y < h && mask.alpha[size_t(y) * w + x] >= threshold;
	};
	constexpr int dx[] = {1, 0, -1, 0}, dy[] = {0, 1, 0, -1};
	constexpr int rx[] = {0, -1, -1, 0}, ry[] = {0, 0, -1, -1};
	std::vector<bool> visited(mask.alpha.size());
	std::vector<VectorPath> result;
	size_t count = 0;
	for (auto const& path : doc.paths) count += path.anchors.size();
	std::vector<PointF> corners;
	for (int y = 0; y < h; ++y) {
		for (int x = 0; x < w; ++x) {
			if (!inside(x, y) || inside(x, y - 1) || visited[size_t(y) * w + x]) continue;
			if (doc.paths.size() + result.size() >= max_paths) return {};
			corners.clear();
			int px = x, py = y, dir = 0;
			do {
				if (dir == 0) visited[size_t(py) * w + px] = true;
				px += dx[dir];
				py += dy[dir];
				int left = (dir + 3) % 4;
				int next = dir;
				if (!inside(px + rx[dir], py + ry[dir])) next = (dir + 1) % 4;
				else if (inside(px + rx[left], py + ry[left])) next = left;
				if (next != dir) corners.push_back({float(px), float(py)});
				if (corners.size() > max_anchors) return {};
				dir = next;
			} while (px != x || py != y || dir != 0);
			auto path = Simplify(corners, tolerance);
			count += path.anchors.size();
			if (count > max_anchors) return {};
			result.push_back(std::move(path));
		}
	}
	return result;
}

// SetPolygon's even-odd scan conversion accepts a doubled bridge between
// contours: the two traversals cancel, preserving islands and interior holes.
std::vector<PointF> Outline(Document const& doc, std::vector<int> const& rows) {
	std::vector<PointF> points;
	for (int row : rows) {
		auto part = doc.paths[row].Flatten();
		if (part.size() < 3) continue;
		bool bridge = !points.empty();
		points.insert(points.end(), part.begin(), part.end());
		points.push_back(part.front());
		if (bridge) points.push_back(points.front());
	}
	return points;
}

SelectionOp Combine(bool shift, bool alt) {
	if (alt) return shift ? SelectionOp::Intersect : SelectionOp::Subtract;
	return shift ? SelectionOp::Add : SelectionOp::Replace;
}

bool FillPaths(wxWindow *parent, Document& doc, std::vector<int> const& rows, ToolOptionsState const& options,
	bool interactive, std::function<void()> const& refresh) {
	// Keep the user's selection, including Reselect, intact during preview
	// and in the undo snapshot. The contours only restrict fill coverage.
	SelectionMask path;
	path.Reset(doc.width, doc.height);
	path.SetPolygon(Outline(doc, rows), SelectionOp::Replace);
	if (path.active && doc.selection.active) path.CombineMask(doc.selection.alpha, SelectionOp::Intersect);
	if (!path.active) return false;
	bool changed = interactive ? ShowFillDialog(parent, doc, options.fg, options.bg, refresh, &path)
		: QuickFill(doc, options.fg, false, &path);
	if (changed) doc.history.back().action_name = "Fill Path";
	return changed;
}

bool StrokePaths(Document& doc, std::vector<int> const& rows, RGBA color, BrushSettings const& brush) {
	// All contours form one undo step.
	{
		bool prior = std::exchange(doc.previewing_filter, true);
		BOOST_SCOPE_EXIT_ALL(&) { doc.previewing_filter = prior; };
		for (int row : rows) doc.StrokePath(row, color, brush);
	}
	doc.PushHistory("Stroke Path");
	return true;
}

void DrawThumbnail(wxDC& dc, wxRect box, Document const& doc, VectorPath const& path) {
	dc.SetPen(wxPen(kPanelBorder));
	dc.SetBrush(wxBrush(wxColour(235, 235, 235)));
	dc.DrawRectangle(box);
	if (path.anchors.empty()) return;
	std::unique_ptr<wxGraphicsContext> gc(wxGraphicsContext::CreateFromUnknownDC(dc));
	if (!gc) return;
	box.Deflate(2);
	gc->Clip(box.x, box.y, box.width, box.height);
	double scale = std::min(double(box.width) / doc.width, double(box.height) / doc.height);
	auto x = [&](PointF p) { return box.x + box.width * .5 + (p.x - doc.width * .5) * scale; };
	auto y = [&](PointF p) { return box.y + box.height * .5 + (p.y - doc.height * .5) * scale; };
	auto shape = gc->CreatePath();
	auto const& anchors = path.anchors;
	shape.MoveToPoint(x(anchors.front().pt), y(anchors.front().pt));
	for (size_t i = 1; i < anchors.size() + size_t(path.closed); ++i) {
		auto const& a = anchors[i - 1];
		auto const& b = anchors[i % anchors.size()];
		if (a.has_out || b.has_in) {
			auto c = a.has_out ? a.out_ctrl : a.pt;
			auto d = b.has_in ? b.in_ctrl : b.pt;
			shape.AddCurveToPoint(x(c), y(c), x(d), y(d), x(b.pt), y(b.pt));
		}
		else shape.AddLineToPoint(x(b.pt), y(b.pt));
	}
	gc->SetPen(wxPen(kInputBg));
	gc->SetBrush(wxBrush(kInputBg));
	if (anchors.size() == 1) gc->DrawEllipse(x(anchors[0].pt) - 1, y(anchors[0].pt) - 1, 2, 2);
	else if (path.closed) gc->DrawPath(shape);
	else gc->StrokePath(shape);
}

enum Command {
	New = 1, Rename, Duplicate, Remove, Fill, Stroke, Load, Make,
	Add, Subtract, Intersect, FillOptions, MakeOptions, ToggleClosed, Menu,
	SelectionOptions, StrokeOptions, ReversePath, MovePath, TransformPath, FlipX, FlipY,
	AddPoint, RemovePoint, ConvertPoint, MovePoint, RemoveHandle, SplitPath, StartPath
};

bool Enabled(Document const& doc, std::vector<int> const& rows, Command cmd) {
	if (cmd == Menu) return true;
	if (cmd == New) return doc.paths.size() < max_paths;
	if (cmd == Make || cmd == MakeOptions) return doc.selection.active && doc.paths.size() < max_paths;
	if (rows.empty() || rows.front() < 0 || rows.back() >= int(doc.paths.size())) return false;
	if (cmd == Rename) return rows.size() == 1;
	if (cmd == Duplicate) {
		size_t count = 0;
		for (auto const& path : doc.paths) count += path.anchors.size();
		for (int row : rows) count += doc.paths[row].anchors.size();
		return rows.size() + doc.paths.size() <= max_paths && count <= max_anchors;
	}
	if (cmd == Remove) return true;
	if (cmd == ToggleClosed) return rows.size() == 1 && doc.paths[rows.front()].anchors.size() >= 2;
	if (cmd == ReversePath || cmd == MovePath || cmd == TransformPath || cmd == FlipX || cmd == FlipY)
		return std::any_of(rows.begin(), rows.end(), [&](int row) { return !doc.paths[row].anchors.empty(); });
	if ((cmd == Fill || cmd == FillOptions) && !CanFill(doc)) return false;
	if (cmd == Stroke || cmd == StrokeOptions) {
		auto *layer = doc.ActiveLayer();
		if (!layer || layer->IsLockedForPaint(doc.editing_mask)) return false;
	}
	if ((cmd == Subtract || cmd == Intersect) && !doc.selection.active) return false;
	return std::any_of(rows.begin(), rows.end(), [&](int row) {
		auto const& points = doc.paths[row].anchors;
		return points.size() >= 3 || (points.size() == 2 && (cmd == Stroke || cmd == StrokeOptions || points[0].has_out || points[1].has_in ||
			(doc.paths[row].closed && (points[1].has_out || points[0].has_in))));
	});
}

class PathDialog final : public wxDialog {
	wxFlexGridSizer *fields;
	EditorButton *ok;
	struct Field { wxTextCtrl *input; double low, high; };
	std::vector<Field> numbers;

	void ValidateNumbers() {
		for (auto const& field : numbers) {
			double n = 0;
			auto value = field.input->GetValue();
			if ((!value.ToDouble(&n) && !value.ToCDouble(&n)) || !std::isfinite(n) || n < field.low || n > field.high) {
				ok->Disable();
				return;
			}
		}
		ok->Enable();
	}

public:
	PathDialog(wxWindow *parent, wxString const& title)
	: wxDialog(parent, wxID_ANY, title) {
		SetFont(EditorFont(this, 12));
		SetBackgroundColour(kPanelBodyBg);
		SetForegroundColour(kTextPrimary);
		ApplyDarkTitleBar(this);
		auto *layout = new wxBoxSizer(wxHORIZONTAL);
		fields = new wxFlexGridSizer(2, FromDIP(8), FromDIP(10));
		fields->AddGrowableCol(1);
		layout->Add(fields, 1, wxALL, FromDIP(16));
		auto *buttons = new wxBoxSizer(wxVERTICAL);
		ok = new EditorButton(this, wxID_OK, _("OK"), ButtonStyle::Primary, wxSize(76, 24));
		ok->SetDefault();
		buttons->Add(ok, 0, wxBOTTOM, FromDIP(7));
		buttons->Add(new EditorButton(this, wxID_CANCEL, _("Cancel"), ButtonStyle::Outline, wxSize(76, 24)));
		layout->Add(buttons, 0, wxALL, FromDIP(10));
		SetSizer(layout);
	}

	void Row(wxString const& caption, wxWindow *control) {
		auto *label = new wxStaticText(this, wxID_ANY, caption);
		label->SetForegroundColour(kTextPrimary);
		fields->Add(label, 0, wxALIGN_CENTER_VERTICAL | wxALIGN_RIGHT);
		fields->Add(control, 0, wxEXPAND);
	}

	wxTextCtrl *Text(wxString const& caption, wxString const& initial, int width) {
		auto *input = new wxTextCtrl(this, wxID_ANY, initial, wxDefaultPosition,
			FromDIP(wxSize(width, 23)), wxBORDER_SIMPLE);
		input->SetBackgroundColour(kInputBg);
		input->SetForegroundColour(kTextPrimary);
		input->SetName(caption);
		input->SelectAll();
		Row(caption, input);
		return input;
	}

	void Number(wxString const& caption, float initial, double low, double high) {
		auto *input = Text(caption, wxString::FromDouble(initial, 3), 95);
		input->SetToolTip(wxString::Format(wxString::FromUTF8("%g – %g"), low, high));
		numbers.push_back({input, low, high});
		input->Bind(wxEVT_TEXT, [this](wxCommandEvent&) { ValidateNumbers(); });
	}

	float Value(size_t index) const {
		double value = 0;
		auto text = numbers[index].input->GetValue();
		if (!text.ToDouble(&value)) text.ToCDouble(&value);
		return static_cast<float>(value);
	}

	bool Run() {
		ValidateNumbers();
		GetSizer()->SetSizeHints(this);
		Fit();
		CenterOnParent();
		if (!numbers.empty()) numbers.front().input->SetFocus();
		return ShowModal() == wxID_OK && ok->IsEnabled();
	}
};

bool RenamePath(wxWindow *parent, VectorPath& path) {
	PathDialog dialog(parent, _("Rename Path"));
	auto *name = dialog.Text(_("Name"), wxString::FromUTF8(path.name), 216);
	name->SetMaxLength(256);
	name->SetFocus();
	if (!dialog.Run()) return false;
	auto value = name->GetValue().Trim().Trim(false).utf8_string();
	if (value.empty() || value == path.name) return false;
	path.name = std::move(value);
	return true;
}

bool CreateWorkPath(wxWindow *parent, Document& doc, std::vector<int>& rows, bool prompt) {
	if (!doc.selection.active) return false;
	static float tolerance = 1.f;
	if (prompt) {
		PathDialog dialog(parent, _("Make Work Path"));
		dialog.Number(_("Tolerance (px)"), tolerance, 0, 10);
		if (!dialog.Run()) return false;
		tolerance = dialog.Value(0);
	}
	auto paths = TraceSelection(doc, tolerance);
	if (paths.empty()) {
		wxMessageBox(_("The selection is too complex. Smooth it or select a smaller region."),
			_("Make Work Path"), wxOK | wxICON_INFORMATION, parent);
		return false;
	}
	AppendPaths(doc, rows, std::move(paths), "Make Work Path");
	return true;
}

bool MakeSelection(wxWindow *parent, Document& doc, std::vector<int> const& rows,
	SelectionOp op, int feather, bool antialias, bool prompt) {
	if (prompt) {
		PathDialog dialog(parent, _("Make Selection"));
		auto *radius = new EditorNumber(&dialog, 0, 100, feather, wxSize(90, 22), " px");
		dialog.Row(_("Feather Radius"), radius);
		auto *smooth = new EditorCheck(&dialog, wxID_ANY, _("Anti-aliased"));
		smooth->SetValue(antialias);
		dialog.Row({}, smooth);
		wxArrayString choices;
		choices.Add(_("New Selection"));
		if (doc.selection.active) {
			choices.Add(_("Add to Selection"));
			choices.Add(_("Subtract from Selection"));
			choices.Add(_("Intersect with Selection"));
		}
		auto *mode = new EditorChoice(&dialog, choices, dialog.FromDIP(wxSize(174, 23)));
		dialog.Row(_("Operation"), mode);
		if (!dialog.Run()) return false;
		op = static_cast<SelectionOp>(mode->GetSelection());
		feather = radius->GetValue();
		antialias = smooth->GetValue();
	}
	if (!doc.selection.active && (op == SelectionOp::Intersect || op == SelectionOp::Subtract)) return false;
	if (rows.size() == 1 && antialias) doc.LoadPathAsSelection(rows.front(), op, feather);
	else {
		doc.selection.SetPolygon(Outline(doc, rows), op, feather, antialias);
		doc.PushHistory("Load Path as Selection");
	}
	return true;
}

bool StrokeWithTool(wxWindow *parent, Document& doc, std::vector<int> const& rows, ToolOptionsState const& options) {
	PathDialog dialog(parent, _("Stroke Path"));
	auto brush = options.brush;
	wxArrayString tools;
	tools.Add(_("Brush"));
	tools.Add(_("Pencil"));
	auto *tool = new EditorChoice(&dialog, tools, dialog.FromDIP(wxSize(122, 23)));
	tool->SetSelection(brush.pencil ? 1 : 0);
	dialog.Row(_("Tool"), tool);
	auto *size = new EditorNumber(&dialog, 1, 500, brush.size, wxSize(95, 22), " px");
	dialog.Row(_("Size"), size);
	auto *hardness = new EditorNumber(&dialog, 0, 100, brush.hardness, wxSize(95, 22), "%");
	dialog.Row(_("Hardness"), hardness);
	auto *opacity = new EditorNumber(&dialog, 1, 100, brush.opacity, wxSize(95, 22), "%");
	dialog.Row(_("Opacity"), opacity);
	if (!dialog.Run()) return false;
	brush.size = size->GetValue();
	brush.hardness = hardness->GetValue();
	brush.opacity = opacity->GetValue();
	brush.pencil = tool->GetSelection() == 1;
	return StrokePaths(doc, rows, options.fg, brush);
}

bool TransformPaths(wxWindow *parent, Document& doc, std::vector<int> const& rows, Command cmd) {
	float left = 1e6f, right = -1e6f, top = 1e6f, bottom = -1e6f;
	for (int row : rows) {
		for (auto point : doc.paths[row].Flatten()) {
			left = std::min(left, point.x);
			right = std::max(right, point.x);
			top = std::min(top, point.y);
			bottom = std::max(bottom, point.y);
		}
	}
	PointF center{(left + right) * .5f, (top + bottom) * .5f};
	PointF offset{};
	float sx = cmd == FlipX ? -1.f : 1.f, sy = cmd == FlipY ? -1.f : 1.f;
	float angle = 0.f;
	if (cmd == MovePath || cmd == TransformPath) {
		PathDialog dialog(parent, cmd == MovePath ? _("Move Path") : _("Transform Path"));
		dialog.Number(_("Horizontal (px)"), 0, -32768, 32768);
		dialog.Number(_("Vertical (px)"), 0, -32768, 32768);
		if (cmd == TransformPath) {
			dialog.Number(_("Width (%)"), 100, -10000, 10000);
			dialog.Number(_("Height (%)"), 100, -10000, 10000);
			dialog.Number(_("Angle (°)"), 0, -360, 360);
		}
		if (!dialog.Run()) return false;
		offset = {dialog.Value(0), dialog.Value(1)};
		if (cmd == TransformPath) {
			sx = dialog.Value(2) * .01f;
			sy = dialog.Value(3) * .01f;
			angle = dialog.Value(4) * (std::numbers::pi_v<float> / 180.f);
		}
		if (sx == 1 && sy == 1 && !angle && !offset.x && !offset.y) return false;
	}
	float c = std::cos(angle), s = std::sin(angle);
	if (std::abs(c) < 1e-6f) c = 0;
	if (std::abs(s) < 1e-6f) s = 0;
	auto transform = [&](PointF& p) {
		float dx = (p.x - center.x) * sx, dy = (p.y - center.y) * sy;
		p = {center.x + offset.x + dx * c - dy * s, center.y + offset.y + dx * s + dy * c};
		return std::abs(p.x) <= 1e6f && std::abs(p.y) <= 1e6f;
	};
	// Validate the entire multi-path change before committing any contour.
	std::vector<std::vector<PathAnchor>> transformed;
	for (int row : rows) {
		auto& points = transformed.emplace_back(doc.paths[row].anchors);
		for (auto& a : points) {
			if (!sx || !sy || !transform(a.pt) || (a.has_in && !transform(a.in_ctrl)) || (a.has_out && !transform(a.out_ctrl))) {
				wxMessageBox(_("Use a nonzero scale and keep the path within the supported coordinate range."),
					_("Transform Path"), wxOK | wxICON_INFORMATION, parent);
				return false;
			}
		}
	}
	for (size_t i = 0; i < rows.size(); ++i) doc.paths[rows[i]].anchors = std::move(transformed[i]);
	doc.PushHistory(cmd == MovePath ? "Move Path" : "Transform Path");
	return true;
}

bool RunPathCommand(wxWindow *parent, Document *doc, ToolOptionsState& options, std::vector<int>& rows,
	Command cmd, std::function<void()> const& refresh, SelectionOp op = SelectionOp::Replace) {
	if (!doc || !Enabled(*doc, rows, cmd)) return false;
	switch (cmd) {
	case New:
		AppendPaths(*doc, rows, {{"", {}, false}}, "New Path");
		break;
	case Rename:
		if (!RenamePath(parent, doc->paths[rows.front()])) return false;
		doc->PushHistory("Rename Path");
		break;
	case Duplicate: {
		std::vector<VectorPath> copies;
		for (int row : rows) {
			auto& copy = copies.emplace_back(doc->paths[row]);
			copy.name = wxString::Format(_("%s copy"), wxString::FromUTF8(copy.name)).utf8_string();
		}
		AppendPaths(*doc, rows, std::move(copies), "Duplicate Path");
		break;
	}
	case Remove:
		for (auto it = rows.rbegin(); it != rows.rend(); ++it) doc->paths.erase(doc->paths.begin() + *it);
		doc->active_path = std::min(rows.front(), int(doc->paths.size()) - 1);
		rows.clear();
		doc->PushHistory("Delete Path");
		break;
	case ToggleClosed: {
		auto& path = doc->paths[rows.front()];
		path.closed = !path.closed;
		doc->PushHistory(path.closed ? "Close Path" : "Open Path");
		break;
	}
	case FillOptions: case Fill: return FillPaths(parent, *doc, rows, options, cmd == FillOptions, refresh);
	case Stroke: return StrokePaths(*doc, rows, options.fg, options.brush);
	case StrokeOptions: return StrokeWithTool(parent, *doc, rows, options);
	case SelectionOptions: case Load: case Add: case Subtract: case Intersect:
		if (cmd == Add) op = SelectionOp::Add;
		if (cmd == Subtract) op = SelectionOp::Subtract;
		if (cmd == Intersect) op = SelectionOp::Intersect;
		return MakeSelection(parent, *doc, rows, op, options.sel_feather, options.sel_antialias, cmd == SelectionOptions);
	case MovePath: case TransformPath: case FlipX: case FlipY:
		return TransformPaths(parent, *doc, rows, cmd);
	case ReversePath:
		for (int row : rows) {
			auto& points = doc->paths[row].anchors;
			std::reverse(points.begin(), points.end());
			for (auto& point : points) {
				std::swap(point.has_in, point.has_out);
				std::swap(point.in_ctrl, point.out_ctrl);
			}
		}
		doc->PushHistory("Reverse Path Direction");
		break;
	case MakeOptions: case Make: return CreateWorkPath(parent, *doc, rows, cmd == MakeOptions);
	default: return false;
	}
	return true;
}

void AppendCommands(EditorMenu& menu, Document const& doc, std::vector<int> const& rows, bool canvas) {
	auto add = [&](Command cmd, wxString const& label) { menu.Append(cmd, label)->Enable(Enabled(doc, rows, cmd)); };
	add(New, _("New Path"));
	add(Rename, _("Rename Path..."));
	add(Duplicate, _("Duplicate Path"));
	add(Remove, _("Delete Path"));
	menu.AppendSeparator();
	add(ToggleClosed, Enabled(doc, rows, ToggleClosed) && doc.paths[rows.front()].closed ? _("Open Path") : _("Close Path"));
	add(MovePath, _("Move Path..."));
	add(TransformPath, _("Transform Path..."));
	add(FlipX, _("Flip Path Horizontal"));
	add(FlipY, _("Flip Path Vertical"));
	add(ReversePath, _("Reverse Path Direction"));
	menu.AppendSeparator();
	add(SelectionOptions, _("Make Selection..."));
	add(FillOptions, _("Fill Path..."));
	add(StrokeOptions, _("Stroke Path..."));
	if (!canvas) {
		menu.AppendSeparator();
		add(Load, _("Load Path as Selection"));
		add(Add, _("Add to Selection"));
		add(Subtract, _("Subtract from Selection"));
		add(Intersect, _("Intersect with Selection"));
	}
	add(MakeOptions, _("Make Work Path..."));
}

bool MovePointDialog(wxWindow *parent, PathAnchor& a, HitKind kind) {
	bool handle = kind == HitKind::Incoming || kind == HitKind::Outgoing;
	auto& point = handle ? (kind == HitKind::Incoming ? a.in_ctrl : a.out_ctrl) : a.pt;
	PathDialog dialog(parent, handle ? _("Move Direction Point") : _("Move Anchor Point"));
	dialog.Number(_("X (px)"), point.x, -1000000, 1000000);
	dialog.Number(_("Y (px)"), point.y, -1000000, 1000000);
	if (!dialog.Run()) return false;
	PointF next{dialog.Value(0), dialog.Value(1)};
	if (DistanceSquared(point, next) < 1e-6f) return false;
	if (handle) point = next;
	else Translate(a, {next.x - point.x, next.y - point.y});
	return true;
}

void AppendAnchorCommands(EditorMenu& menu, Document const& doc, PathHit const& hit) {
	if (hit.path < 0) return;
	auto const& path = doc.paths[hit.path];
	auto const& a = path.anchors[hit.index];
	if (hit.kind == HitKind::Edge) {
		size_t count = 0;
		for (auto const& item : doc.paths) count += item.anchors.size();
		menu.Append(AddPoint, _("Add Anchor Point"))->Enable(count < max_anchors && hit.t > 0 && hit.t < 1);
		menu.Append(SplitPath, _("Delete Segment"))->Enable(path.closed || doc.paths.size() < max_paths);
	}
	else if (hit.kind == HitKind::Anchor) {
		menu.Append(RemovePoint, _("Delete Anchor Point"));
		menu.Append(ConvertPoint, a.has_in || a.has_out ? _("Convert to Corner Point") : _("Convert to Smooth Point"))
			->Enable(path.anchors.size() > 1);
		menu.Append(MovePoint, _("Move Anchor Point..."));
		if (path.closed) menu.Append(StartPath, _("Set as First Anchor Point"))->Enable(hit.index > 0);
	}
	else {
		menu.Append(MovePoint, _("Move Direction Point..."));
		menu.Append(RemoveHandle, _("Delete Direction Point"));
	}
	menu.AppendSeparator();
}

bool EditPoint(wxWindow *parent, Document& doc, PathHit const& hit, Command cmd) {
	auto& path = doc.paths[hit.path];
	auto& points = path.anchors;
	auto& point = points[hit.index];
	auto valid = [](PathAnchor const& a) {
		auto inside = [](PointF p) { return std::abs(p.x) <= 1e6f && std::abs(p.y) <= 1e6f; };
		return inside(a.pt) && (!a.has_in || inside(a.in_ctrl)) && (!a.has_out || inside(a.out_ctrl));
	};
	switch (cmd) {
	case AddPoint:
		InsertAnchor(path, hit.index, hit.t);
		doc.PushHistory("Add Anchor Point");
		break;
	case RemovePoint:
		DeleteAnchor(path, hit.index);
		doc.PushHistory("Delete Anchor Point");
		break;
	case MovePoint: case ConvertPoint: {
		auto original = point;
		if (cmd == ConvertPoint) ConvertAnchor(path, hit.index);
		else if (!MovePointDialog(parent, point, hit.kind)) return false;
		if (!valid(point)) {
			point = original;
			wxMessageBox(_("This edit would move a direction point outside the supported coordinate range."),
				_("Move Anchor Point"), wxOK | wxICON_INFORMATION, parent);
			return false;
		}
		if (cmd == ConvertPoint) doc.PushHistory("Convert Point");
		else doc.PushHistory(hit.kind == HitKind::Anchor ? "Move Anchor Point" : "Move Direction Point");
		break;
	}
	case RemoveHandle:
		if (hit.kind == HitKind::Incoming) point.has_in = false;
		else point.has_out = false;
		doc.PushHistory("Delete Direction Point");
		break;
	case StartPath:
		std::rotate(points.begin(), points.begin() + hit.index, points.end());
		doc.PushHistory("Set as First Anchor Point");
		break;
	case SplitPath: {
		auto next = points.begin() + hit.index + 1;
		if (path.closed) {
			std::rotate(points.begin(), next, points.end());
			path.closed = false;
			points.front().has_in = false;
			points.back().has_out = false;
		}
		else {
			VectorPath tail;
			tail.name = path.name + " 2";
			tail.anchors.assign(next, points.end());
			tail.anchors.front().has_in = false;
			points.erase(next, points.end());
			points.back().has_out = false;
			doc.paths.insert(doc.paths.begin() + hit.path + 1, std::move(tail));
		}
		doc.PushHistory("Delete Segment");
		break;
	}
	default: return false;
	}
	return true;
}

class PathsPanel final : public wxPanel {
	std::function<Document *()> document;
	ToolOptionsState& options;
	std::function<bool()> finish;
	std::function<void()> refresh;
	Document const *shown = nullptr;
	std::vector<int> rows;
	int anchor = -1;
	std::vector<std::pair<Command, EditorButton *>> buttons;

	class List final : public wxVListBox {
		PathsPanel& panel;
	public:
		explicit List(PathsPanel *owner)
		: wxVListBox(owner, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE | wxWANTS_CHARS)
		, panel(*owner) {
			SetBackgroundColour(kPanelBodyBg);
			SetFont(EditorFont(this, 12));
			SetMinSize(FromDIP(wxSize(90, 40)));
			Bind(wxEVT_LEFT_DOWN, [this](wxMouseEvent& e) {
				SetFocus();
				int row = VirtualHitTest(e.GetY());
				if (row >= 0 && e.CmdDown() && e.GetX() < FromDIP(52)) {
					if (panel.Select(row)) panel.Execute(Load, Combine(e.ShiftDown(), e.AltDown()));
				}
				else panel.Select(row, e.CmdDown(), e.ShiftDown());
			});
			Bind(wxEVT_LEFT_DCLICK, [this](wxMouseEvent& e) {
				if (VirtualHitTest(e.GetY()) >= 0 && !e.CmdDown()) panel.Execute(Rename);
			});
			Bind(wxEVT_RIGHT_UP, [this](wxMouseEvent& e) {
				int row = VirtualHitTest(e.GetY());
				if (row >= 0 && !panel.Selected(row) && !panel.Select(row)) return;
				panel.Popup();
			});
			Bind(wxEVT_CHAR_HOOK, [this](wxKeyEvent& e) {
				switch (e.GetKeyCode()) {
				case WXK_DELETE: case WXK_BACK: panel.Execute(Remove); break;
				case WXK_F2: panel.Execute(Rename); break;
				case WXK_RETURN: case WXK_NUMPAD_ENTER:
					if (e.CmdDown()) panel.Execute(Load, Combine(e.ShiftDown(), e.AltDown()));
					else panel.Execute(Rename);
					break;
				case WXK_DOWN: case WXK_UP:
					if (GetItemCount()) panel.Select(std::clamp(GetSelection() + (e.GetKeyCode() == WXK_DOWN ? 1 : -1),
						0, int(GetItemCount()) - 1), false, e.ShiftDown());
					break;
				default: e.Skip();
				}
			});
			Bind(wxEVT_LISTBOX, [this](wxCommandEvent&) { panel.Select(GetSelection()); });
		}

		wxCoord OnMeasureItem(size_t) const override { return FromDIP(39); }
		void OnDrawBackground(wxDC& dc, wxRect const& rect, size_t row) const override {
			dc.SetPen(*wxTRANSPARENT_PEN);
			dc.SetBrush(wxBrush(panel.Selected(int(row)) ? kPanelRowSel : kPanelBodyBg));
			dc.DrawRectangle(rect);
			dc.SetPen(wxPen(kPanelBorder));
			dc.DrawLine(0, rect.GetBottom(), rect.GetRight(), rect.GetBottom());
		}
		void OnDrawItem(wxDC& dc, wxRect const& rect, size_t row) const override {
			auto *doc = panel.document();
			if (!doc || row >= doc->paths.size()) return;
			auto const& path = doc->paths[row];
			wxRect thumb(FromDIP(7), rect.y + FromDIP(4), FromDIP(41), rect.height - FromDIP(9));
			DrawThumbnail(dc, thumb, *doc, path);
			if (doc->active_path == int(row)) {
				dc.SetBrush(*wxTRANSPARENT_BRUSH);
				dc.SetPen(wxPen(kTextPrimary));
				dc.DrawRectangle(thumb.Inflate(1));
			}
			dc.SetTextForeground(kTextPrimary);
			dc.SetFont(GetFont());
			auto box = rect;
			box.x += FromDIP(56);
			box.width -= FromDIP(62);
			if (box.width > 0) dc.DrawLabel(wxControl::Ellipsize(wxString::FromUTF8(path.name), dc,
				wxELLIPSIZE_END, box.width), box, wxALIGN_CENTER_VERTICAL);
		}
	};
	List *list = nullptr;

	bool Selected(int index) const { return std::binary_search(rows.begin(), rows.end(), index); }

	bool Select(int index, bool toggle = false, bool range = false) {
		if (!finish()) return false;
		auto *doc = document();
		if (!doc || index >= int(doc->paths.size())) return false;
		if (index < 0) rows.clear();
		else if (range && anchor >= 0 && anchor < int(doc->paths.size())) {
			rows.clear();
			for (int i = std::min(anchor, index); i <= std::max(anchor, index); ++i) rows.push_back(i);
		}
		else if (toggle) {
			auto pos = std::lower_bound(rows.begin(), rows.end(), index);
			if (pos != rows.end() && *pos == index) {
				rows.erase(pos);
				index = rows.empty() ? -1 : rows.back();
			}
			else rows.insert(pos, index);
		}
		else rows = {index};
		if (!range || anchor < 0) anchor = index;
		doc->active_path = index;
		refresh();
		return true;
	}

	void Popup() {
		auto *doc = document();
		if (!doc) return;
		EditorMenu menu;
		AppendCommands(menu, *doc, rows, false);
		int choice = GetPopupMenuSelectionFromUser(menu);
		if (choice != wxID_NONE) Execute(static_cast<Command>(choice));
	}

	void Execute(Command cmd, SelectionOp op = SelectionOp::Replace) {
		if (cmd == Menu) { Popup(); return; }
		if (!finish()) return;
		auto *doc = document();
		if (!RunPathCommand(this, doc, options, rows, cmd, refresh, op)) return;
		anchor = doc->active_path;
		refresh();
	}

public:
	PathsPanel(wxWindow *parent, std::function<Document *()> get_doc, ToolOptionsState& opts,
		std::function<bool()> end_transform, std::function<void()> update)
	: wxPanel(parent), document(std::move(get_doc)), options(opts), finish(std::move(end_transform)), refresh(std::move(update)) {
		SetBackgroundColour(kPanelBodyBg);
		auto *layout = new wxBoxSizer(wxVERTICAL);
		list = new List(this);
		layout->Add(list, 1, wxEXPAND);
		auto *footer = new wxBoxSizer(wxHORIZONTAL);
		footer->AddStretchSpacer();
		auto add = [&](Command cmd, wxBitmap const& bitmap, wxString const& label) {
			auto *button = IconButton(this, bitmap, label, wxSize(27, 24));
			button->Bind(wxEVT_BUTTON, [this, cmd](wxCommandEvent&) {
				bool alt = wxGetKeyState(WXK_ALT);
				if (cmd == Make && alt) Execute(MakeOptions);
				else if (cmd == Fill && alt) Execute(FillOptions);
				else if (cmd == Stroke && alt) Execute(StrokeOptions);
				else Execute(cmd, Combine(wxGetKeyState(WXK_SHIFT), alt));
			});
			buttons.emplace_back(cmd, button);
			footer->Add(button, 0, wxALIGN_CENTER_VERTICAL);
		};
		int size = FromDIP(15);
		add(Fill, MakeSvgIcon(R"(<circle cx="12" cy="12" r="8" fill="#ddd"/>)", size), _("Fill Path with Foreground Color"));
		add(Stroke, MakeSvgIcon(R"(<circle cx="12" cy="12" r="8" stroke="#ddd" stroke-width="2.4" fill="none"/>)", size),
			_("Stroke Path with Brush"));
		add(Load, MakeToolIcon(ToolId::MarqueeEllipse, size), _("Load Path as Selection"));
		add(Make, MakeSvgIcon(R"(<path d="M5 5h14v14H5z" stroke="#ddd" stroke-width="1.6" fill="none"/><path d="M2 2h6v6H2zM16 2h6v6h-6zM2 16h6v6H2zM16 16h6v6h-6z" fill="#ddd"/>)", size),
			_("Make Work Path from Selection"));
		add(New, MakeLayerAddIcon(size), _("New Path"));
		add(Remove, MakeLayerTrashIcon(size), _("Delete Path"));
		add(Menu, MakeSvgIcon(R"(<path d="M4 6h16M4 12h16M4 18h16" stroke="#ddd" stroke-width="2"/>)", size), _("Paths Panel Menu"));
		layout->Add(footer, 0, wxEXPAND | wxRIGHT | wxTOP | wxBOTTOM, FromDIP(3));
		SetSizer(layout);
		Refresh(false);
	}

	void Refresh(bool erase = true, wxRect const *rect = nullptr) override {
		if (list) {
			auto *doc = document();
			size_t count = doc ? doc->paths.size() : 0;
			int active = doc && doc->active_path >= 0 && size_t(doc->active_path) < count ? doc->active_path : -1;
			// Selection and canvas menus may append several contours outside
			// this panel. Select the complete set, including its interior holes.
			if (shown == doc && active >= 0 && size_t(active) == list->GetItemCount() && count > size_t(active) + 1) {
				rows.clear();
				for (int row = active; row < int(count); ++row) rows.push_back(row);
				anchor = active;
			}
			else if (shown != doc || active < 0 || rows.empty() || size_t(rows.back()) >= count || !Selected(active)) {
				shown = doc;
				rows.clear();
				if (active >= 0) rows.push_back(active);
				anchor = active;
			}
			if (list->GetItemCount() != count) list->SetItemCount(count);
			if (list->GetSelection() != active) list->SetSelection(active);
			for (auto [cmd, button] : buttons) button->Enable(doc && Enabled(*doc, rows, cmd));
			list->Refresh(false);
		}
		wxPanel::Refresh(erase, rect);
	}
};

} // namespace

void MakeWorkPathFromSelection(wxWindow *parent, Document& doc) {
	std::vector<int> rows;
	CreateWorkPath(parent, doc, rows, true);
}

bool ShowPathCanvasMenu(wxWindow *parent, wxPoint position, Document& doc,
	ToolOptionsState& options, PointF at, double zoom, std::function<void()> const& refresh) {
	if (!parent || zoom <= 0 || !std::isfinite(zoom)) return false;
	auto hit = path_tools::PickPath(doc, at, float(parent->FromDIP(7) / zoom));
	int target = hit.path >= 0 ? hit.path : doc.active_path;
	std::vector<int> rows;
	if (target >= 0 && target < int(doc.paths.size())) rows.push_back(target);
	EditorMenu menu;
	AppendAnchorCommands(menu, doc, hit);
	AppendCommands(menu, doc, rows, true);
	int choice = parent->GetPopupMenuSelectionFromUser(menu, position);
	if (choice == wxID_NONE) return false;
	auto cmd = static_cast<Command>(choice);
	int prior = doc.active_path;
	if (hit.path >= 0) doc.active_path = hit.path;
	bool changed = cmd >= AddPoint && hit.path >= 0
		? EditPoint(parent, doc, hit, cmd) : RunPathCommand(parent, &doc, options, rows, cmd, refresh);
	if (!changed) doc.active_path = prior;
	return changed;
}

wxPanel *BuildPathsPanel(wxWindow *parent, std::function<Document *()> doc,
	ToolOptionsState& options, std::function<bool()> finish, std::function<void()> refresh) {
	return new PathsPanel(parent, std::move(doc), options, std::move(finish), std::move(refresh));
}

} // namespace image_editor::ui
