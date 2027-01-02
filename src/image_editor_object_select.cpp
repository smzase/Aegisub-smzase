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
#include "image_editor_commands.h"
#include "image_editor_controls.h"
#include "image_editor_selection.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <deque>
#include <future>
#include <wx/dialog.h>
#include <wx/gauge.h>
#include <wx/msgdlg.h>
#include <wx/stattext.h>

namespace image_editor::ui {
namespace {

using Bytes = std::vector<uint8_t>;

struct Search {
	RectI box;
	std::vector<PointF> polygon;
	int click = -1;
	bool all_layers = false;
	bool enhance = true;
};

// The outside ring supplies background samples even for a box drawn exactly
// against a logo. The final matte is always clipped to the user's gesture.
struct Source {
	RectI area;
	Layer const *layer;
	bool edit_mask;
	Bytes merged, clip;

	Source(Document const& doc, Search const& search)
	: area(search.box), layer(doc.ActiveLayer()), edit_mask(doc.editing_mask) {
		int right = std::min(doc.width, area.Right() + 1);
		int bottom = std::min(doc.height, area.Bottom() + 1);
		area.x = std::max(0, area.x - 1);
		area.y = std::max(0, area.y - 1);
		area.w = right - area.x;
		area.h = bottom - area.y;
		if (search.all_layers) merged = doc.CompositeRegion(area);
		if (search.polygon.empty()) return;
		auto points = search.polygon;
		for (auto& p : points) {
			p.x -= area.x;
			p.y -= area.y;
		}
		SelectionMask selection;
		selection.Reset(area.w, area.h);
		selection.SetPolygon(points, SelectionOp::Replace);
		clip = std::move(selection.alpha);
	}

	RGBA At(int x, int y) const {
		if (!merged.empty()) {
			auto const *p = merged.data() + (y * area.w + x) * 4;
			return {p[0], p[1], p[2], p[3]};
		}
		x += area.x - layer->x;
		y += area.y - layer->y;
		if (x < 0 || y < 0 || x >= layer->width || y >= layer->height) return {0, 0, 0, 0};
		size_t i = size_t(y) * layer->width + x;
		bool masked = layer->has_mask && i < layer->mask.size();
		if (masked && edit_mask) {
			auto gray = layer->mask[i];
			return {gray, gray, gray, 255};
		}
		auto const *p = layer->rgba.data() + i * 4;
		auto alpha = p[3];
		if (masked && layer->mask_enabled) alpha = uint8_t((alpha * layer->mask[i] + 127) / 255);
		return {p[0], p[1], p[2], alpha};
	}

	bool Boundary(int x, int y) const {
		int i = y * area.w + x;
		if (clip.empty() || clip[i]) return !x || !y || x + 1 == area.w || y + 1 == area.h;
		return (x && clip[i-1]) || (x + 1 < area.w && clip[i+1]) ||
			(y && clip[i-area.w]) || (y + 1 < area.h && clip[i+area.w]);
	}
};

int Difference(RGBA a, RGBA b) {
	return std::max({std::abs(a.r - b.r), std::abs(a.g - b.g), std::abs(a.b - b.b)});
}

using Histogram = std::array<int, 256>;

int Percentile(Histogram const& counts, int rank) {
	for (int i = 0; i < 256; ++i) {
		if (rank < counts[i]) return i;
		rank -= counts[i];
	}
	return 0;
}

struct Background {
	bool transparent = false;
	RGBA color;
	int spread = 0;
};

Background SampleBorder(Source const& src, std::atomic<bool> const& cancel) {
	std::vector<RGBA> samples;
	Histogram red{}, green{}, blue{};
	int clear = 0;
	for (int y = 0; y < src.area.h && !cancel; ++y) {
		for (int x = 0; x < src.area.w; ++x) {
			if (!src.Boundary(x, y)) continue;
			auto pixel = src.At(x, y);
			if (pixel.a < 12) {
				++clear;
				continue;
			}
			samples.push_back(pixel);
			++red[pixel.r];
			++green[pixel.g];
			++blue[pixel.b];
		}
	}
	int count = int(samples.size());
	if (clear >= count) return {true};
	RGBA median{uint8_t(Percentile(red, count / 2)), uint8_t(Percentile(green, count / 2)),
		uint8_t(Percentile(blue, count / 2)), 255};
	Histogram distances{};
	for (auto p : samples) ++distances[Difference(p, median)];
	return {false, median, Percentile(distances, count * 9 / 10)};
}

// Recover the coverage of a blended edge by projecting its color onto the
// segment between nearby foreground and background samples. A third color
// (e.g. a second ink in a logo) should keep its own classification.
int EdgeCoverage(RGBA p, RGBA foreground, RGBA background, int fallback) {
	int r = foreground.r - background.r, g = foreground.g - background.g, b = foreground.b - background.b;
	int pr = p.r - background.r, pg = p.g - background.g, pb = p.b - background.b;
	int length = r * r + g * g + b * b;
	if (length < 64) return fallback;
	float t = float(r * pr + g * pg + b * pb) / length;
	float residual = pr * pr + pg * pg + pb * pb - t * t * length;
	if (residual > length * .025f) return fallback;
	return std::clamp(int(t * 255 + .5f), 0, 255);
}

int FlatCoverage(Source const& src, Background const& bg, int x, int y, RGBA p, bool enhance) {
	int distance = Difference(p, bg.color);
	int threshold = bg.spread * 2 + 1;
	if (distance <= threshold) return 0;
	if (!enhance || distance == 255) return 255;
	bool edge = false;
	RGBA foreground = p;
	for (int ny = std::max(0, y-1); ny <= std::min(src.area.h-1, y+1); ++ny) {
		for (int nx = std::max(0, x-1); nx <= std::min(src.area.w-1, x+1); ++nx) {
			auto other = src.At(nx, ny);
			if (!other.a) continue;
			int d = Difference(other, bg.color);
			if (d <= threshold) edge = true;
			if (d > distance) {
				distance = d;
				foreground = other;
			}
		}
	}
	return edge ? EdgeCoverage(p, foreground, bg.color, 255) : 255;
}

// For photographic backgrounds grow the exterior through weak gradients on
// an area-averaged grid. Bound the grid independently of the canvas size,
// then snap mixed cells back to color edges at the original resolution.
class Segmentation {
	struct Cell {
		RGBA color{0, 0, 0, 0};
		bool foreground = true;
		bool boundary = false;
		bool mixed = false;
	};
	int width, height, step;
	std::vector<Cell> cells;

	// Reconcile connectivity with the color distribution. A hole in a letter
	// can have the same colors as the exterior. In a photo a subject touching
	// the frame can have far more of its colors inside than along the border.
	void RefineColors(int noise, bool has_edges) {
		auto bin = [](RGBA p) { return (p.r / 16) * 256 + (p.g / 16) * 16 + p.b / 16; };
		std::array<int, 4096> inside{}, outside{}, border{};
		int total = 0, contour = 0, subject = 0;
		for (auto const& cell : cells) {
			if (!cell.color.a) continue;
			int index = bin(cell.color);
			++(cell.foreground ? inside : outside)[index];
			if (cell.boundary) ++border[index];
			++total;
			contour += cell.boundary;
			subject += cell.foreground;
		}
		bool recover = has_edges && subject * 20 < total;
		std::array<bool, 4096> hole{}, distinct{};
		for (int i = 0; i < 4096; ++i) {
			if (!inside[i] && !(recover && outside[i])) continue;
			int red = i / 256, green = i / 16 % 16, blue = i % 16;
			int exterior = 0, interior = 0, rim = 0, peak = 0;
			for (int r = std::max(0, red-1); r <= std::min(15, red+1); ++r) {
				for (int g = std::max(0, green-1); g <= std::min(15, green+1); ++g) {
					for (int b = std::max(0, blue-1); b <= std::min(15, blue+1); ++b) {
						int index = r * 256 + g * 16 + b;
						exterior += outside[index];
						interior += inside[index];
						rim += border[index];
						peak = std::max(peak, outside[index] + inside[index]);
					}
				}
			}
			hole[i] = exterior > std::max(2, interior / 2);
			int area = interior + exterior;
			// Smooth ramps have intermediate colors absent from the perimeter.
			// Require a local peak before treating them as a separate object.
			distinct[i] = recover && (noise > 3 || peak * 4 > area) &&
				area * 20 > total && rim * double(total) < area * .62 * contour;
		}
		for (auto& cell : cells) {
			if (!cell.color.a) continue;
			int i = bin(cell.color);
			cell.foreground = distinct[i] || (cell.foreground && !hole[i]);
		}
		for (int i = 0; i < int(cells.size()); ++i) {
			auto mark = [&](int j) {
				if (cells[i].foreground != cells[j].foreground) cells[i].mixed = cells[j].mixed = true;
			};
			if (i % width) mark(i-1);
			if (i >= width) mark(i-width);
		}
	}

public:
	Segmentation(Source const& src, std::atomic<bool> const& cancel) {
		step = std::max(1, int(std::ceil(std::sqrt(src.area.w * src.area.h / 640000.0))));
		width = (src.area.w + step - 1) / step;
		height = (src.area.h + step - 1) / step;
		cells.resize(size_t(width) * height);
		std::deque<int> queue;
		Histogram gradient{};
		int edges = 0;
		for (int cy = 0; cy < height && !cancel; ++cy) {
			for (int cx = 0; cx < width; ++cx) {
				int i = cy * width + cx;
				auto& cell = cells[i];
				int r = 0, g = 0, b = 0, weight = 0;
				for (int y = cy * step; y < std::min(src.area.h, (cy + 1) * step); ++y) {
					for (int x = cx * step; x < std::min(src.area.w, (cx + 1) * step); ++x) {
						if (src.Boundary(x, y)) cell.boundary = true;
						else if (!src.clip.empty() && !src.clip[y * src.area.w + x]) continue;
						auto p = src.At(x, y);
						r += p.r * p.a;
						g += p.g * p.a;
						b += p.b * p.a;
						weight += p.a;
					}
				}
				if (!weight) {
					cell.foreground = false;
					continue;
				}
				cell.color = {uint8_t(r / weight), uint8_t(g / weight), uint8_t(b / weight), 255};
				auto measure = [&](Cell const& neighbor) {
					if (!neighbor.color.a) return;
					++gradient[Difference(neighbor.color, cell.color)];
					++edges;
				};
				if (cx) measure(cells[i-1]);
				if (cy) measure(cells[i-width]);
				if (cell.boundary) {
					cell.foreground = false;
					queue.push_back(i);
				}
			}
		}
		int noise = Percentile(gradient, edges * 3 / 4);
		int threshold = std::min(noise * 2 + 3, 72);
		while (!queue.empty() && !cancel) {
			int i = queue.front();
			queue.pop_front();
			auto visit = [&](int j) {
				auto& cell = cells[j];
				if (!cell.foreground || Difference(cell.color, cells[i].color) > threshold) return;
				cell.foreground = false;
				queue.push_back(j);
			};
			if (i % width) visit(i-1);
			if (i % width + 1 < width) visit(i+1);
			if (i >= width) visit(i-width);
			if (i + width < int(cells.size())) visit(i+width);
		}
		int strong_edges = 0;
		for (int d = threshold + 1; d <= 255; ++d) strong_edges += gradient[d];
		if (!cancel) RefineColors(noise, strong_edges > (width + height) / 8);
	}

	int Coverage(int x, int y, RGBA p, bool enhance) const {
		int cx = x / step, cy = y / step;
		auto const& center = cells[cy * width + cx];
		if (!center.mixed) return center.foreground ? 255 : 0;
		int nearest[2] = {256, 256};
		RGBA samples[2];
		for (int ny = std::max(0, cy-1); ny <= std::min(height-1, cy+1); ++ny) {
			for (int nx = std::max(0, cx-1); nx <= std::min(width-1, cx+1); ++nx) {
				auto const& cell = cells[ny * width + nx];
				if (!cell.color.a || (step == 1 && ny == cy && nx == cx)) continue;
				int distance = Difference(cell.color, p);
				if (distance < nearest[cell.foreground]) {
					nearest[cell.foreground] = distance;
					samples[cell.foreground] = cell.color;
				}
			}
		}
		if (nearest[0] == 256 || nearest[1] == 256) return center.foreground ? 255 : 0;
		int label = nearest[1] < nearest[0] ? 255 : 0;
		return enhance ? EdgeCoverage(p, samples[1], samples[0], label) : label;
	}
};

// A click chooses just the connected object under the pointer. Consume the
// candidate pixels as they are queued so a large solid layer needs only the
// current frontier in addition to the result channel.
Bytes ClickedObject(Bytes& mask, int width, int start, std::atomic<bool> const& cancel) {
	if (!mask[start]) return {};
	Bytes result(mask.size());
	std::deque<int> queue;
	auto visit = [&](int i) {
		if (!mask[i]) return;
		result[i] = mask[i];
		mask[i] = 0;
		queue.push_back(i);
	};
	visit(start);
	while (!queue.empty() && !cancel) {
		int i = queue.front();
		queue.pop_front();
		for (int row = i - width; row <= i + width; row += width) {
			if (row < 0 || row >= int(mask.size())) continue;
			if (i % width) visit(row-1);
			visit(row);
			if (i % width + 1 < width) visit(row+1);
		}
	}
	return result;
}

Bytes DetectObjects(Document const& doc, Search const& search, std::atomic<bool> const& cancel) {
	if (cancel) return {};
	Source src(doc, search);
	auto bg = SampleBorder(src, cancel);
	std::optional<Segmentation> regions;
	if (!bg.transparent && bg.spread > 8) regions.emplace(src, cancel);
	if (cancel) return {};
	Bytes mask(size_t(doc.width) * doc.height);
	for (int y = search.box.y; y < search.box.Bottom() && !cancel; ++y) {
		for (int x = search.box.x; x < search.box.Right(); ++x) {
			int sx = x - src.area.x, sy = y - src.area.y;
			int clip = src.clip.empty() ? 255 : src.clip[sy * src.area.w + sx];
			if (!clip) continue;
			auto p = src.At(sx, sy);
			if (!p.a) continue;
			int coverage = 255;
			if (regions) coverage = regions->Coverage(sx, sy, p, search.enhance);
			else if (!bg.transparent) coverage = FlatCoverage(src, bg, sx, sy, p, search.enhance);
			mask[y * doc.width + x] = uint8_t((coverage * clip * p.a + 32512) / 65025);
		}
	}
	if (cancel) return {};
	if (search.click >= 0) return ClickedObject(mask, doc.width, search.click, cancel);
	return mask;
}

// Keep edits on the UI thread and the source read-only until the worker has
// stopped. Most local selections finish before the progress window appears.
std::optional<Bytes> DetectWithProgress(wxWindow *parent, Document const& doc, Search const& search) {
	using namespace std::chrono_literals;
	std::atomic<bool> cancel{false};
	auto job = std::async(std::launch::async, [&] { return DetectObjects(doc, search, cancel); });
	if (job.wait_for(90ms) == std::future_status::ready) return job.get();
	wxDialog dialog(parent, wxID_ANY, _("Object Selection"));
	dialog.SetBackgroundColour(kPanelBodyBg);
	dialog.SetForegroundColour(kTextPrimary);
	dialog.SetFont(EditorFont(&dialog, 12));
	ApplyDarkTitleBar(&dialog, kPanelHeaderBg);
	auto *row = new wxBoxSizer(wxVERTICAL);
	int margin = dialog.FromDIP(12);
	row->Add(new wxStaticText(&dialog, wxID_ANY, _("Finding object edges...")), 0, wxALL, margin);
	auto *gauge = new wxGauge(&dialog, wxID_ANY, 100, wxDefaultPosition, dialog.FromDIP(wxSize(280, 12)));
	row->Add(gauge, 0, wxEXPAND | wxLEFT | wxRIGHT, margin);
	row->Add(new EditorButton(&dialog, wxID_CANCEL, _("Cancel"), ButtonStyle::Outline, wxSize(78, 24)),
		0, wxALIGN_RIGHT | wxALL, margin);
	dialog.SetSizerAndFit(row);
	dialog.CenterOnParent();
	wxTimer timer(&dialog);
	dialog.Bind(wxEVT_TIMER, [&](wxTimerEvent&) {
		if (job.wait_for(0ms) == std::future_status::ready) dialog.EndModal(wxID_OK);
		else gauge->Pulse();
	}, timer.GetId());
	timer.Start(35);
	bool accepted = dialog.ShowModal() == wxID_OK;
	timer.Stop();
	if (!accepted) {
		cancel = true;
		job.wait();
		return std::nullopt;
	}
	return job.get();
}

bool ApplySelection(PsCanvasPanel *canvas, Search const& search, SelectionOp op, char const *label) {
	auto *doc = canvas->GetDocument();
	if (!doc || search.box.Empty() || (op == SelectionOp::Subtract && !doc->selection.active)) return false;
	auto const *layer = doc->ActiveLayer();
	if (!search.all_layers && (!layer || layer->is_group || layer->IsEmpty() ||
		(layer->IsAdjustment() && !(doc->editing_mask && layer->has_mask)))) {
		wxMessageBox(_("Select a pixel layer or mask, or enable Sample All Layers."), _("Object Selection"),
			wxOK | wxICON_INFORMATION, canvas);
		return false;
	}
	int history = doc->history_index;
	int source = doc->active_layer;
	std::optional<Bytes> mask;
	try {
		mask = DetectWithProgress(canvas, *doc, search);
	}
	catch (std::exception const&) {
		wxMessageBox(_("Could not complete the object selection."), _("Object Selection"), wxOK | wxICON_ERROR, canvas);
		return false;
	}
	if (!mask || doc != canvas->GetDocument() || history != doc->history_index || source != doc->active_layer) return false;
	if (std::none_of(mask->begin(), mask->end(), [](uint8_t value) { return value != 0; })) {
		if (search.click < 0)
			wxMessageBox(_("No object was found. Try enclosing the object with some of its background."),
				_("Object Selection"), wxOK | wxICON_INFORMATION, canvas);
		return false;
	}
	if (op != SelectionOp::Replace && doc->selection.active) {
		SelectionMask combined;
		combined.width = doc->width;
		combined.height = doc->height;
		combined.active = true;
		combined.alpha = doc->selection.alpha;
		combined.CombineMask(*mask, op);
		*mask = std::move(combined.alpha);
	}
	if (*mask == doc->selection.alpha) return false;
	doc->selection.alpha = std::move(*mask);
	doc->selection.UpdateActiveFlag();
	doc->PushHistory(label);
	canvas->RebuildSelectionOutline();
	canvas->Refresh(false);
	return true;
}

PointF ClampToCanvas(PointF p, Document const& doc) {
	return {std::clamp(p.x, 0.f, float(doc.width)), std::clamp(p.y, 0.f, float(doc.height))};
}

} // namespace

void PsCanvasPanel::StartObjectSelect(wxMouseEvent& ev) {
	auto& state = object_select_;
	if (!doc_ || !opts_ || state.active || HasCapture()) return;
	state.operation = opts_->sel_op;
	if (ev.ShiftDown()) state.operation = ev.AltDown() ? SelectionOp::Intersect : SelectionOp::Add;
	else if (ev.AltDown()) state.operation = SelectionOp::Subtract;
	if (state.operation == SelectionOp::Subtract && !doc_->selection.active) return;
	state.history_index = doc_->history_index;
	state.source_index = doc_->active_layer;
	state.path = {mouse_doc_};
	state.active = true;
	CaptureMouse();
}

void PsCanvasPanel::DragObjectSelect(wxMouseEvent& ev) {
	auto& state = object_select_;
	if (!state.active) return;
	if (!doc_ || state.history_index != doc_->history_index || state.source_index != doc_->active_layer) {
		EndObjectSelect(true);
		return;
	}
	auto p = ClampToCanvas(ScreenToDoc(ev.GetPosition()), *doc_);
	auto start = DocToScreen(ClampToCanvas(state.path.front(), *doc_));
	auto prev = DocToScreen(state.path.back());
	auto next = DocToScreen(p);
	if (state.path.size() == 1) {
		if (std::max(std::abs(next.x - start.x), std::abs(next.y - start.y)) < FromDIP(2)) return;
		state.path.front() = ClampToCanvas(state.path.front(), *doc_);
		prev = start;
	}
	else if (next == prev) return;
	if (state.lasso || state.path.size() == 1) state.path.push_back(p);
	else state.path.back() = p;
	wxRect dirty(start, prev);
	dirty.Union(wxRect(start, next));
	RefreshRect(dirty.Inflate(3), false);
}

void PsCanvasPanel::EndObjectSelect(bool cancel) {
	auto& state = object_select_;
	if (!state.active) return;
	state.active = false;
	auto path = std::move(state.path);
	if (HasCapture()) ReleaseMouse();
	Refresh(false);
	if (cancel || !doc_ || !opts_ || state.history_index != doc_->history_index || state.source_index != doc_->active_layer) return;
	Search search;
	search.all_layers = opts_->wand_all_layers;
	search.enhance = state.enhance_edge;
	auto start = path.front();
	if (path.size() == 1) {
		if (start.x < 0 || start.y < 0 || start.x >= doc_->width || start.y >= doc_->height) return;
		search.click = int(start.y) * doc_->width + int(start.x);
		search.box = {0, 0, doc_->width, doc_->height};
	}
	else {
		PointF low = start, high = start;
		for (auto p : path) {
			low.x = std::min(low.x, p.x);
			low.y = std::min(low.y, p.y);
			high.x = std::max(high.x, p.x);
			high.y = std::max(high.y, p.y);
		}
		if (high.x <= low.x || high.y <= low.y) return;
		search.box = {int(low.x), int(low.y), int(std::ceil(high.x)) - int(low.x), int(std::ceil(high.y)) - int(low.y)};
		if (state.lasso) {
			if (path.size() < 3) return;
			search.polygon = std::move(path);
		}
	}
	if (ApplySelection(this, search, state.operation, wxTRANSLATE("Object Selection")) && cb_.on_document_changed)
		cb_.on_document_changed();
}

void PsCanvasPanel::SelectSubject() {
	if (!doc_ || !opts_ || HasCapture() || IsFreeTransformActive()) return;
	if (IsQuickMask()) SetQuickMask(false);
	Search search;
	search.box = {0, 0, doc_->width, doc_->height};
	search.all_layers = opts_->wand_all_layers;
	search.enhance = object_select_.enhance_edge;
	if (ApplySelection(this, search, SelectionOp::Replace, wxTRANSLATE("Select Subject")) && cb_.on_document_changed)
		cb_.on_document_changed();
	SetFocus();
}

void PsCanvasPanel::PaintObjectSelect(wxDC& dc) {
	auto const& path = object_select_.path;
	if (path.size() < 2) return;
	std::vector<wxPoint> points;
	points.reserve(path.size() + 1);
	for (auto p : path) points.push_back(DocToScreen(p));
	points.push_back(points.front());
	dc.SetBrush(*wxTRANSPARENT_BRUSH);
	for (auto pen : {*wxBLACK_PEN, wxPen(*wxWHITE, 1, wxPENSTYLE_SHORT_DASH)}) {
		dc.SetPen(pen);
		if (object_select_.lasso) dc.DrawLines(int(points.size()), points.data());
		else dc.DrawRectangle(wxRect(points[0], points[1]));
	}
}

wxWindow *PsCanvasPanel::BuildObjectSelectOptions(wxWindow *parent) {
	auto *panel = new wxPanel(parent);
	panel->SetBackgroundColour(parent->GetBackgroundColour());
	panel->SetFont(parent->GetFont());
	auto *row = new wxBoxSizer(wxHORIZONTAL);
	auto add = [&](wxWindow *control, int gap) {
		row->Add(control, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(gap));
	};
	auto *label = new wxStaticText(panel, wxID_ANY, _("Mode:"));
	label->SetForegroundColour(kTextPrimary);
	add(label, 4);
	wxArrayString modes;
	modes.Add(_("Rectangle"));
	modes.Add(_("Lasso"));
	auto *mode = new EditorChoice(panel, modes, FromDIP(wxSize(96, 22)));
	mode->SetSelection(object_select_.lasso ? 1 : 0);
	mode->Bind(wxEVT_COMBOBOX, [this, mode](wxCommandEvent&) {
		object_select_.lasso = mode->GetSelection() == 1;
		SetFocus();
	});
	add(mode, 10);
	auto check = [&](wxString const& title, bool& value) {
		auto *box = new EditorCheck(panel, wxID_ANY, title);
		box->SetValue(value);
		box->Bind(wxEVT_CHECKBOX, [this, box, &value](wxCommandEvent&) {
			value = box->GetValue();
			SetFocus();
		});
		add(box, 10);
	};
	check(_("Sample All Layers"), opts_->wand_all_layers);
	check(_("Enhance Edge"), object_select_.enhance_edge);
	auto *subject = new EditorButton(panel, wxID_ANY, _("Select Subject"), ButtonStyle::Tool, wxSize(-1, 21));
	subject->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
		CallAfter([this] { if (cb_.on_command) cb_.on_command(ID_SEL_SUBJECT); });
	});
	add(subject, 6);
	auto *refine = new EditorButton(panel, wxID_ANY, _("Select and Mask..."), ButtonStyle::Tool, wxSize(-1, 21));
	refine->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
		CallAfter([this] { if (cb_.on_command) cb_.on_command(SelectAndMaskCommand); });
	});
	add(refine, 3);
	panel->SetSizerAndFit(row);
	return panel;
}

} // namespace image_editor::ui
