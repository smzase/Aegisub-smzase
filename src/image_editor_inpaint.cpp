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

#include "image_editor_inpaint.h"

#include "image_editor_controls.h"
#include "image_editor_patch.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <future>
#include <limits>
#include <optional>
#include <random>
#include <utility>
#include <wx/dialog.h>
#include <wx/display.h>
#include <wx/gauge.h>
#include <wx/image.h>
#include <wx/msgdlg.h>
#include <wx/scrolwin.h>
#include <wx/stattext.h>
#include <wx/timer.h>
#include <wx/utils.h>

namespace image_editor::ui {
namespace {

using Bytes = std::vector<uint8_t>;

bool Inside(RectI rect, int x, int y) {
	return x >= rect.x && y >= rect.y && x < rect.Right() && y < rect.Bottom();
}

size_t Index(RectI rect, int x, int y) {
	return static_cast<size_t>(y - rect.y) * rect.w + (x - rect.x);
}

RGBA Read(Bytes const& buffer, size_t pixel) {
	auto *p = buffer.data() + pixel * 4;
	return {p[0], p[1], p[2], p[3]};
}

void Write(Bytes& buffer, size_t pixel, RGBA c) {
	auto *p = buffer.data() + pixel * 4;
	p[0] = c.r; p[1] = c.g; p[2] = c.b; p[3] = c.a;
}

struct Source {
	Document const& doc;
	Layer const& layer;
	SelectionMask const& region;
	bool mask;
	RectI target, canvas, layer_rect, nearby;
	int selection_dx = 0, selection_dy = 0;
	std::shared_ptr<Bytes const> merged;
	PatchPixels *patch_pixels = nullptr;

	Source(Document const& d, RectI bounds, SelectionMask const& selection)
	: doc(d), layer(*doc.ActiveLayer()), region(selection), mask(doc.editing_mask && layer.has_mask)
	, target(bounds), canvas{0, 0, doc.width, doc.height}
	, layer_rect{layer.x, layer.y, layer.width, layer.height} {
		int margin = std::clamp(std::max(bounds.w, bounds.h), 72, 640);
		nearby = {bounds.x - margin, bounds.y - margin, bounds.w + 2 * margin, bounds.h + 2 * margin};
	}

	uint8_t Selection(int x, int y) const {
		if (patch_pixels && !Inside(target, x, y)) return 0;
		return region.Sample(x - selection_dx, y - selection_dy);
	}

	RGBA Active(int x, int y) const {
		if (!Inside(layer_rect, x, y)) return {0, 0, 0, 0};
		size_t i = Index(layer_rect, x, y);
		if (mask) {
			uint8_t value = layer.mask[i];
			return {value, value, value, 255};
		}
		return Read(layer.rgba, i);
	}

	RGBA Pixel(int x, int y) const {
		if (patch_pixels) return patch_pixels->Sample(x, y);
		return merged ? Read(*merged, Index(canvas, x, y)) : Active(x, y);
	}

	bool Writable() const {
		if (layer.IsLockedForPaint(mask)) return false;
		if (mask) return true;
		if (layer.text_meta.active) return false;
		if (layer.lock_transparent || (Inside(layer_rect, target.x, target.y) &&
			Inside(layer_rect, target.Right() - 1, target.Bottom() - 1))) return true;
		// Growing a distant off-canvas layer must respect the same size limits
		// as a transform. A separate output layer is still available.
		int w = std::max(canvas.w, layer_rect.Right()) - std::min(0, layer_rect.x);
		int h = std::max(canvas.h, layer_rect.Bottom()) - std::min(0, layer_rect.y);
		return w <= 16384 && h <= 16384 && static_cast<int64_t>(w) * h <= 8192 * 8192;
	}
};

enum Area { Auto, Entire, Custom };

struct Sampling {
	int mode = Auto;
	int adaptation = 2;
	bool mirror = false;
	bool all_layers = false;
	// 0 follows the selected preset, 1 removes a donor and 2 adds one.
	std::shared_ptr<Bytes> strokes;
	struct Patch {
		RectI donor;
		int structure, color;
	};
	std::optional<Patch> patch;

	bool Allows(Source const& src, int x, int y) const {
		// A dragged source can overlap its target. Both are read from the
		// original image until every tile has finished.
		if (patch) return Inside(patch->donor, x, y) &&
			src.Selection(src.target.x + x - patch->donor.x, src.target.y + y - patch->donor.y);
		if (src.Selection(x, y)) return false;
		if (!src.merged && !src.mask && src.layer.has_mask && src.layer.mask_enabled &&
			Inside(src.layer_rect, x, y) && !src.layer.mask[Index(src.layer_rect, x, y)]) return false;
		if (strokes) {
			uint8_t mark = (*strokes)[Index(src.canvas, x, y)];
			if (mark) return mark == 2;
		}
		return mode == Entire || (mode == Auto && Inside(src.nearby, x, y));
	}
};

struct Result {
	Bytes texture;
	std::shared_ptr<Bytes const> composite;
};

struct Match {
	int x = 0, y = 0;
	int direction = 1;
};

struct Tile {
	int x = 0, y = 0;
	int count = 0;
	bool queued = false, done = false;
	Match match;
};

// Fill from the selection boundary inwards. Each tile searches for a patch
// with a similar ring of known pixels. Propagating the offsets of completed
// neighbours preserves stripes and repeated texture across tile boundaries.
class Synthesis {
	Source src;
	Sampling sampling;
	std::atomic<bool> const& stop;
	std::atomic<int>& progress;
	RectI area;
	int side, cols, rows;
	std::vector<Tile> tiles;
	std::vector<int> order;
	std::vector<Match> donors;
	Bytes output;
	std::mt19937 random{10573};

	int Rand(int range) { return static_cast<int>(random() % range); }

	bool Donor(int x, int y) const {
		if (!Inside(src.canvas, x, y) || !sampling.Allows(src, x, y)) return false;
		return src.Pixel(x, y).a != 0;
	}

	void CollectSources() {
		// Reservoir sampling bounds memory even for a large unrestricted canvas.
		constexpr int limit = 16384;
		int available = 0;
		RectI region = sampling.mode == Auto && !sampling.strokes ? src.nearby : src.canvas;
		if (sampling.patch) region = sampling.patch->donor;
		int x0 = std::max(0, region.x), y0 = std::max(0, region.y);
		int x1 = std::min(src.canvas.w, region.Right()), y1 = std::min(src.canvas.h, region.Bottom());
		for (int y = y0; y < y1 && !stop; ++y) {
			for (int x = x0; x < x1; ++x) {
				if (!Donor(x, y)) continue;
				if (++available <= limit) donors.push_back({x, y});
				else if (int index = Rand(available); index < limit) donors[index] = {x, y};
			}
		}
	}

	template<class F> void Neighbors(int index, F visit) const {
		if (index % cols) visit(index - 1);
		if (index % cols + 1 < cols) visit(index + 1);
		if (index >= cols) visit(index - cols);
		if (index + cols < cols * rows) visit(index + cols);
	}

	void BuildOrder() {
		for (int y = 0; y < area.h && !stop; ++y) {
			for (int x = 0; x < area.w; ++x) {
				if (!src.Selection(x + area.x, y + area.y)) continue;
				auto& tile = tiles[(y / side) * cols + x / side];
				// Keep an actual selected coordinate as the anchor of narrow strokes.
				if (!tile.count || (x % side == side / 2 && y % side == side / 2)) {
					tile.x = x + area.x;
					tile.y = y + area.y;
				}
				++tile.count;
			}
		}
		auto enqueue = [&](int i) {
			if (!tiles[i].count || tiles[i].queued) return;
			tiles[i].queued = true;
			order.push_back(i);
		};
		for (int i = 0; i < cols * rows; ++i) {
			if (!tiles[i].count) continue;
			bool edge = i < cols || i + cols >= cols * rows || i % cols == 0 || i % cols == cols - 1;
			Neighbors(i, [&](int n) { if (!tiles[n].count) edge = true; });
			if (edge || tiles[i].count < side * side) enqueue(i);
		}
		for (size_t i = 0; i < order.size(); ++i) Neighbors(order[i], enqueue);
	}

	struct Context {
		int dx, dy;
		RGBA pixel;
	};

	void FillTile(int index) {
		auto& tile = tiles[index];
		int left = area.x + (index % cols) * side, top = area.y + (index / cols) * side;
		int right = std::min(left + side, area.Right()), bottom = std::min(top + side, area.Bottom());
		std::array<Context, 24> samples;
		int count = 0;
		auto sample = [&](int x, int y) {
			if (!Inside(src.canvas, x, y)) return;
			RGBA pixel;
			if (!src.Selection(x, y)) pixel = src.Pixel(x, y);
			else {
				int n = (y - area.y) / side * cols + (x - area.x) / side;
				if (!tiles[n].done) return;
				pixel = Read(output, Index(area, x, y));
			}
			if (pixel.a) samples[count++] = {x - tile.x, y - tile.y, pixel};
		};
		for (int distance : {1, side}) {
			for (int i : {0, side / 2, side - 1}) {
				sample(left + i, top - distance);
				sample(left + i, bottom - 1 + distance);
				sample(left - distance, top + i);
				sample(right - 1 + distance, top + i);
			}
		}

		int best_cost = std::numeric_limits<int>::max();
		int correction[3]{};
		auto const& patch = sampling.patch;
		Match guide{tile.x, tile.y};
		if (patch) {
			guide.x += patch->donor.x - area.x;
			guide.y += patch->donor.y - area.y;
		}
		auto evaluate = [&](Match candidate) {
			if (!Donor(candidate.x, candidate.y)) return;
			int distance = std::abs(guide.x - candidate.x) + std::abs(guide.y - candidate.y);
			int cost = std::min(distance, 1200);
			if (patch) {
				// Higher Structure values penalize displacements from the
				// user's translation more than a slight mismatch at the seam.
				constexpr int penalty[] = {0, 15, 60, 180, 600, 2400, 10000, 48000};
				cost = std::min(distance, 1024) * penalty[patch->structure] / side * std::max(1, count);
			}
			int error[3]{}, valid = 0;
			for (int k = 0; k < count; ++k) {
				if (cost >= best_cost) return;
				auto const& ref = samples[k];
				int x = candidate.x + ref.dx * candidate.direction, y = candidate.y + ref.dy;
				// A guided patch may inspect the surrounding ring to match
				// edges, but only copies pixels within the dragged footprint.
				if (patch ? !Inside(src.canvas, x, y) : !Donor(x, y)) { cost += 16000; continue; }
				auto actual = src.Pixel(x, y);
				if (!actual.a) { cost += 16000; continue; }
				int dr = ref.pixel.r - actual.r, dg = ref.pixel.g - actual.g;
				int db = ref.pixel.b - actual.b, da = ref.pixel.a - actual.a;
				cost += dr * dr + dg * dg + db * db + da * da;
				error[0] += dr; error[1] += dg; error[2] += db;
				++valid;
			}
			if (cost >= best_cost) return;
			best_cost = cost;
			tile.match = candidate;
			for (int c = 0; c < 3; ++c) {
				int shift = valid ? error[c] / valid : 0;
				correction[c] = patch ? std::clamp(shift, -80, 80) * patch->color / 10
					: std::clamp(shift, -36, 36) * sampling.adaptation / 3;
			}
		};
		if (patch) evaluate(guide);
		Neighbors(index, [&](int n) {
			auto const& other = tiles[n];
			if (!other.done) return;
			auto m = other.match;
			m.x += (tile.x - other.x) * m.direction;
			m.y += tile.y - other.y;
			evaluate(m);
		});
		for (int k = 0; k < 12; ++k) {
			int radius = side * (2 << (k % 5));
			int direction = sampling.mirror && Rand(2) ? -1 : 1;
			evaluate({guide.x + Rand(2 * radius + 1) - radius, guide.y + Rand(2 * radius + 1) - radius, direction});
			auto global = donors[Rand(static_cast<int>(donors.size()))];
			global.direction = direction;
			evaluate(global);
		}
		for (int radius = side * 2; radius; radius /= 2) {
			for (int k = 0; k < 3; ++k) {
				auto local = tile.match;
				local.x += Rand(2 * radius + 1) - radius;
				local.y += Rand(2 * radius + 1) - radius;
				evaluate(local);
			}
		}
		auto match = tile.match;
		for (int y = top; y < bottom; ++y) {
			for (int x = left; x < right; ++x) {
				if (!src.Selection(x, y)) continue;
				int sx = match.x + (x - tile.x) * match.direction, sy = match.y + y - tile.y;
				// A candidate can straddle an excluded region. Prefer the user's
				// exact offset as a fallback when the guide covers this pixel.
				if (patch && !Donor(sx, sy)) {
					sx = guide.x + x - tile.x;
					sy = guide.y + y - tile.y;
				}
				auto p = Donor(sx, sy) ? src.Pixel(sx, sy) : src.Pixel(match.x, match.y);
				p.r = static_cast<uint8_t>(std::clamp(p.r + correction[0], 0, 255));
				p.g = static_cast<uint8_t>(std::clamp(p.g + correction[1], 0, 255));
				p.b = static_cast<uint8_t>(std::clamp(p.b + correction[2], 0, 255));
				Write(output, Index(area, x, y), p);
			}
		}
		tile.done = true;
	}

public:
	Synthesis(Source source, Sampling settings, std::atomic<bool> const& cancel, std::atomic<int>& percent)
	: src(std::move(source)), sampling(std::move(settings)), stop(cancel), progress(percent), area(src.target) {
		// Limit the number of searches, never downsample the returned texture.
		side = std::max(3, int(std::ceil(std::sqrt(double(area.w) * area.h / 110000.))));
		cols = (area.w + side - 1) / side;
		rows = (area.h + side - 1) / side;
		tiles.resize(static_cast<size_t>(cols) * rows);
	}

	Result Run() {
		if (sampling.mode == Custom && !sampling.strokes) return {{}, src.merged};
		if (sampling.all_layers && !src.merged) {
			auto pixels = std::make_shared<Bytes>(static_cast<size_t>(src.canvas.w) * src.canvas.h * 4);
			for (int y = 0; y < src.canvas.h; y += 192) {
				if (stop) return {};
				auto strip = src.doc.CompositeRegion({0, y, src.canvas.w, 192}, false, false);
				std::memcpy(pixels->data() + static_cast<size_t>(y) * src.canvas.w * 4, strip.data(), strip.size());
			}
			src.merged = std::move(pixels);
		}
		CollectSources();
		if (stop || donors.empty()) return {{}, src.merged};
		BuildOrder();
		if (stop || order.empty()) return {};
		output.resize(static_cast<size_t>(area.w) * area.h * 4);
		for (size_t i = 0; i < order.size(); ++i) {
			if (stop) return {};
			FillTile(order[i]);
			if ((i & 127) == 0) progress = static_cast<int>(100 * i / order.size());
		}
		return {std::move(output), src.merged};
	}
};

RGBA SelectedColor(RGBA original, RGBA replacement, uint8_t weight, bool keep_alpha) {
	if (!weight || (keep_alpha && !original.a)) return original;
	if (keep_alpha) replacement.a = original.a;
	if (weight == 255) return replacement;
	int before = original.a * (255 - weight), after = replacement.a * weight;
	int total = before + after;
	if (!total) return original;
	auto mix = [&](int a, int b) { return static_cast<uint8_t>((a * before + b * after + total / 2) / total); };
	return {mix(original.r, replacement.r), mix(original.g, replacement.g), mix(original.b, replacement.b),
		static_cast<uint8_t>((total + 127) / 255)};
}

bool CommitInPlace(Document& doc, Source& src, Bytes const& texture, bool deselect) {
	auto box = src.target;
	if (!src.Writable()) return false;
	auto& layer = *doc.ActiveLayer();
	if (!src.mask && !layer.lock_transparent &&
		(!Inside(src.layer_rect, box.x, box.y) || !Inside(src.layer_rect, box.Right() - 1, box.Bottom() - 1))) {
		doc.EnsureLayerCoversCanvas(layer);
		src.layer_rect = {layer.x, layer.y, layer.width, layer.height};
	}
	bool changed = false;
	for (int y = box.y; y < box.Bottom(); ++y) {
		for (int x = box.x; x < box.Right(); ++x) {
			uint8_t weight = src.Selection(x, y);
			if (!weight || !Inside(src.layer_rect, x, y)) continue;
			auto old = src.Active(x, y);
			auto color = SelectedColor(old, Read(texture, Index(box, x, y)), weight, !src.mask && layer.lock_transparent);
			if (color == old) continue;
			size_t index = Index(src.layer_rect, x, y);
			if (src.mask) layer.mask[index] = color.r;
			else Write(layer.rgba, index, color);
			changed = true;
		}
	}
	if (deselect) doc.selection.Clear();
	if (changed || deselect) doc.PushHistory(deselect ? "Delete and Fill Selection" : "Content-Aware Fill");
	return changed || deselect;
}

class FillDialog final : public wxDialog {
	Document& doc;
	Source src;
	Sampling sampling;
	std::shared_ptr<Bytes const> merged_cache;
	Bytes texture;
	std::atomic<bool> cancel{false};
	std::atomic<int> progress{0};
	std::future<Result> job;
	wxTimer timer{this};
	bool pending = false;
	bool sample_only_merged;
	bool output_new;
	bool adding = false;
	int diameter = 40;
	wxPanel *original = nullptr, *result = nullptr;
	wxBitmap before, after;
	wxStaticText *status = nullptr, *scale = nullptr;
	EditorButton *ok = nullptr, *add = nullptr, *subtract = nullptr;
	EditorCheck *overlay = nullptr, *compare = nullptr;
	EditorChoice *area_choice = nullptr;
	EditorNumber *brush_size = nullptr;
	float zoom = 1.f;
	PointF center{}, last{};
	wxPoint previous, cursor{-1, -1};
	bool brushing = false, panning = false;

	void Invalidate(bool both = true) {
		if (both) {
			before = wxBitmap();
			original->Refresh(false);
		}
		after = wxBitmap();
		result->Refresh(false);
	}

	void Schedule() {
		cancel = true;
		pending = true;
		ok->Disable();
		status->SetLabel(_("Computing fill..."));
		timer.StartOnce(55);
	}

	void Tick() {
		if (job.valid()) {
			if (job.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
				if (!cancel) status->SetLabel(wxString::Format(_("Computing fill... %d%%"), progress.load()));
				timer.StartOnce(35);
				return;
			}
			auto completed = job.get();
			if (!cancel) {
				texture = std::move(completed.texture);
				if (completed.composite) merged_cache = completed.composite;
				src.merged = std::move(completed.composite);
				ok->Enable(!texture.empty());
				status->SetLabel(texture.empty() ? _("Add more unselected pixels to the sampling area.")
					: _("Drag to paint samples. Alt reverses the brush. Scroll to zoom."));
				Invalidate();
			}
		}
		if (!pending || brushing) return;
		pending = false;
		cancel = false;
		progress = 0;
		auto snapshot = src;
		snapshot.merged = sampling.all_layers ? merged_cache : nullptr;
		job = std::async(std::launch::async, [this, snapshot, settings = sampling] {
			return Synthesis(snapshot, settings, cancel, progress).Run();
		});
		timer.StartOnce(35);
	}

	PointF CanvasPoint(wxPanel *panel, wxPoint point) const {
		auto size = panel->GetClientSize();
		return {center.x + (point.x - size.x * .5f) / zoom, center.y + (point.y - size.y * .5f) / zoom};
	}

	void SetZoom(float value) {
		zoom = std::clamp(value, .005f, 64.f);
		scale->SetLabel(wxString::Format("%.1f%%", zoom * 100));
		Invalidate();
	}

	void FitImage(bool selected) {
		auto size = original->GetClientSize();
		auto box = selected ? src.target : src.canvas;
		center = {box.x + box.w * .5f, box.y + box.h * .5f};
		float factor = selected ? .62f : .94f;
		SetZoom(std::min(float(size.x) / box.w, float(size.y) / box.h) * factor);
	}

	RGBA Preview(int x, int y, RGBA pixel) const {
		// Sampling all layers controls the source, not the destination. In
		// current-layer mode the right pane previews exactly that layer.
		if (!output_new) pixel = src.Active(x, y);
		if (texture.empty() || compare->GetValue() || !Inside(src.target, x, y)) return pixel;
		auto fill = Read(texture, Index(src.target, x, y));
		uint8_t weight = src.Selection(x, y);
		if (output_new) {
			fill.a = static_cast<uint8_t>((fill.a * weight + 127) / 255);
			return BlendPixel(pixel, fill, BlendMode::Normal, 1.f);
		}
		if (src.mask && !Inside(src.layer_rect, x, y)) return pixel;
		return SelectedColor(pixel, fill, weight, !src.mask && src.layer.lock_transparent);
	}

	wxBitmap Render(wxPanel *panel) const {
		auto size = panel->GetClientSize();
		if (size.x <= 0 || size.y <= 0) return {};
		wxImage image(size.x, size.y, false);
		auto *out = image.GetData();
		bool source = panel == original;
		int checker = std::max(1, FromDIP(8));
		auto corner = CanvasPoint(panel, {0, 0});
		for (int y = 0; y < size.y; ++y) {
			int dy = static_cast<int>(std::floor(corner.y + (y + .5f) / zoom));
			for (int x = 0; x < size.x; ++x) {
				int dx = static_cast<int>(std::floor(corner.x + (x + .5f) / zoom));
				if (!Inside(src.canvas, dx, dy)) {
					*out++ = kPasteboardBg.Red(); *out++ = kPasteboardBg.Green(); *out++ = kPasteboardBg.Blue();
					continue;
				}
				auto pixel = src.Pixel(dx, dy);
				if (!source) pixel = Preview(dx, dy, pixel);
				int base = ((x / checker + y / checker) & 1) ? 202 : 242;
				int weight = 0;
				RGBA tint{24, 232, 115, 255};
				if (source) {
					if (src.Selection(dx, dy)) {
						tint = {255, 62, 54, 255};
						weight = src.Selection(dx, dy) * 90 / 255;
					}
					else if (overlay->GetValue() && pixel.a && sampling.Allows(src, dx, dy)) weight = 100;
				}
				auto channel = [&](int c, int color) {
					int flattened = (pixel.a * c + (255 - pixel.a) * base + 127) / 255;
					return static_cast<uint8_t>((flattened * (255 - weight) + color * weight + 127) / 255);
				};
				*out++ = channel(pixel.r, tint.r);
				*out++ = channel(pixel.g, tint.g);
				*out++ = channel(pixel.b, tint.b);
			}
		}
		return wxBitmap(image);
	}

	void Dab(PointF point, bool include) {
		if (!sampling.strokes) sampling.strokes = std::make_shared<Bytes>(static_cast<size_t>(doc.width) * doc.height);
		else if (sampling.strokes.use_count() > 1) sampling.strokes = std::make_shared<Bytes>(*sampling.strokes);
		float radius = diameter * .5f;
		int y0 = std::max(0, int(std::floor(point.y - radius)));
		int y1 = std::min(doc.height, int(std::ceil(point.y + radius)));
		for (int y = y0; y < y1; ++y) {
			float dy = y + .5f - point.y;
			if (std::abs(dy) > radius) continue;
			float half = std::sqrt(radius * radius - dy * dy);
			int x0 = std::max(0, int(std::ceil(point.x - half - .5f)));
			int x1 = std::min(doc.width, int(std::floor(point.x + half - .5f)) + 1);
			if (x0 < x1) std::fill_n(sampling.strokes->data() + static_cast<size_t>(y) * doc.width + x0, x1 - x0, include ? 2 : 1);
		}
	}

	void EndDrag(wxPanel *panel) {
		bool changed = brushing;
		brushing = panning = false;
		if (panel->HasCapture()) panel->ReleaseMouse();
		if (changed) Schedule();
	}

	void BindCanvas(wxPanel *panel) {
		panel->SetBackgroundStyle(wxBG_STYLE_PAINT);
		panel->SetBackgroundColour(kPasteboardBg);
		panel->Bind(wxEVT_PAINT, [this, panel](wxPaintEvent&) {
			wxAutoBufferedPaintDC dc(panel);
			auto& bitmap = panel == original ? before : after;
			if (!bitmap.IsOk() || bitmap.GetSize() != panel->GetClientSize()) bitmap = Render(panel);
			if (bitmap.IsOk()) dc.DrawBitmap(bitmap, 0, 0);
			if (panel == original && cursor.x >= 0 && !panning) {
				int radius = std::max(2, int(zoom * diameter * .5f));
				dc.SetBrush(*wxTRANSPARENT_BRUSH);
				dc.SetPen(*wxBLACK_PEN);
				dc.DrawCircle(cursor, radius + 1);
				dc.SetPen(*wxWHITE_PEN);
				dc.DrawCircle(cursor, radius);
			}
		});
		panel->Bind(wxEVT_SIZE, [panel](wxSizeEvent& e) { panel->Refresh(false); e.Skip(); });
		auto begin = [this, panel](wxMouseEvent& e) {
			if (panning || brushing) return;
			panel->SetFocus();
			panel->CaptureMouse();
			previous = e.GetPosition();
			panning = panel == result || e.MiddleDown() || wxGetKeyState(WXK_SPACE);
			if (panning) return;
			brushing = true;
			cancel = true;
			ok->Disable();
			cursor = previous;
			last = CanvasPoint(panel, previous);
			Dab(last, adding != e.AltDown());
			before = wxBitmap();
			panel->Refresh(false);
		};
		panel->Bind(wxEVT_LEFT_DOWN, begin);
		panel->Bind(wxEVT_MIDDLE_DOWN, begin);
		panel->Bind(wxEVT_MOTION, [this, panel](wxMouseEvent& e) {
			auto mouse = e.GetPosition();
			if (panning) {
				center.x -= (mouse.x - previous.x) / zoom;
				center.y -= (mouse.y - previous.y) / zoom;
				previous = mouse;
				Invalidate();
			}
			else if (panel == original) {
				cursor = mouse;
				if (brushing) {
					auto point = CanvasPoint(panel, mouse);
					float distance = std::hypot(point.x - last.x, point.y - last.y);
					int steps = std::clamp(int(std::ceil(distance / std::max(1.f, diameter * .2f))), 1, 1024);
					for (int i = 1; i <= steps; ++i) {
						float t = float(i) / steps;
						Dab({std::lerp(last.x, point.x, t), std::lerp(last.y, point.y, t)}, adding != e.AltDown());
					}
					last = point;
					before = wxBitmap();
				}
				panel->Refresh(false);
			}
		});
		panel->Bind(wxEVT_LEFT_UP, [this, panel](wxMouseEvent&) { EndDrag(panel); });
		panel->Bind(wxEVT_MIDDLE_UP, [this, panel](wxMouseEvent&) { EndDrag(panel); });
		panel->Bind(wxEVT_MOUSE_CAPTURE_LOST, [this, panel](wxMouseCaptureLostEvent&) { EndDrag(panel); });
		panel->Bind(wxEVT_LEAVE_WINDOW, [this, panel](wxMouseEvent&) {
			if (!panel->HasCapture()) { cursor = {-1, -1}; panel->Refresh(false); }
		});
		panel->Bind(wxEVT_MOUSEWHEEL, [this, panel](wxMouseEvent& e) {
			if (brushing || panning) return;
			auto old = CanvasPoint(panel, e.GetPosition());
			SetZoom(zoom * (e.GetWheelRotation() > 0 ? 1.25f : .8f));
			auto current = CanvasPoint(panel, e.GetPosition());
			center.x += old.x - current.x;
			center.y += old.y - current.y;
		});
	}

	void BrushMode(bool include) {
		adding = include;
		add->SetSelected(adding);
		subtract->SetSelected(!adding);
	}

	wxSizer *Sidebar() {
		auto *side = new wxBoxSizer(wxVERTICAL);
		auto *scroll = new wxScrolledWindow(this, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(244, 260)),
			wxVSCROLL | wxBORDER_NONE);
		scroll->SetScrollRate(0, FromDIP(16));
		scroll->SetBackgroundColour(kPanelBodyBg);
		scroll->SetFont(GetFont());
		auto *column = new wxBoxSizer(wxVERTICAL);
		auto label = [scroll](wxString const& name) {
			auto *text = new wxStaticText(scroll, wxID_ANY, name);
			text->SetForegroundColour(kTextPrimary);
			return text;
		};
		auto section = [&](wxString const& name) {
			auto *title = label(name);
			title->SetFont(GetFont().Bold());
			column->Add(title, 0, wxTOP | wxBOTTOM, FromDIP(11));
		};
		auto choice = [&](std::initializer_list<wxString> labels) {
			wxArrayString names;
			for (auto const& name : labels) names.Add(name);
			auto *ctrl = new EditorChoice(scroll, names, FromDIP(wxSize(150, 23)));
			column->Add(ctrl, 0, wxEXPAND | wxBOTTOM, FromDIP(8));
			return ctrl;
		};
		auto check = [&](wxString const& title, bool value) {
			auto *ctrl = new EditorCheck(scroll, wxID_ANY, title);
			ctrl->SetForegroundColour(kTextPrimary);
			ctrl->SetValue(value);
			column->Add(ctrl, 0, wxBOTTOM, FromDIP(7));
			return ctrl;
		};
		section(_("Sampling Brush Tool"));
		auto *brushes = new wxBoxSizer(wxHORIZONTAL);
		add = new EditorButton(scroll, wxID_ANY, _("Add"), ButtonStyle::Tool, wxSize(85, 25));
		subtract = new EditorButton(scroll, wxID_ANY, _("Subtract"), ButtonStyle::Tool, wxSize(85, 25));
		add->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { BrushMode(true); });
		subtract->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { BrushMode(false); });
		BrushMode(false);
		brushes->Add(add, 1);
		brushes->AddSpacer(FromDIP(6));
		brushes->Add(subtract, 1);
		column->Add(brushes, 0, wxEXPAND | wxBOTTOM, FromDIP(9));
		auto *brush_row = new wxBoxSizer(wxHORIZONTAL);
		brush_row->Add(label(_("Size")), 1, wxALIGN_CENTER_VERTICAL);
		brush_size = new EditorNumber(scroll, 2, 1200, diameter, wxSize(72, 22), " px");
		brush_row->Add(brush_size);
		column->Add(brush_row, 0, wxEXPAND);
		auto *slider = new EditorSlider(scroll, diameter, 2, 1200);
		brush_size->Bind(wxEVT_SPINCTRL, [this, slider](wxSpinEvent&) {
			diameter = brush_size->GetValue();
			slider->SetValue(diameter);
			original->Refresh(false);
		});
		slider->Bind(wxEVT_SLIDER, [this, slider](wxCommandEvent&) {
			diameter = slider->GetValue();
			brush_size->SetValue(diameter);
			original->Refresh(false);
		});
		column->Add(slider, 0, wxEXPAND);
		section(_("Sampling Area Options"));
		area_choice = choice({_("Auto"), _("Entire Image"), _("Custom")});
		auto reset_samples = [this](wxCommandEvent&) {
			sampling.mode = area_choice->GetSelection();
			sampling.strokes.reset();
			BrushMode(sampling.mode == Custom);
			Invalidate();
			Schedule();
		};
		area_choice->Bind(wxEVT_COMBOBOX, reset_samples);
		overlay = check(_("Show Sampling Area"), true);
		overlay->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) { Invalidate(); });
		if (!src.mask) {
			auto *all_layers = check(_("Sample All Layers"), sample_only_merged);
			all_layers->Enable(!sample_only_merged);
			all_layers->Bind(wxEVT_CHECKBOX, [this, all_layers](wxCommandEvent&) {
				sampling.all_layers = all_layers->GetValue();
				src.merged = sampling.all_layers ? merged_cache : nullptr;
				texture.clear();
				Invalidate();
				Schedule();
			});
		}
		auto *reset = new EditorButton(scroll, wxID_ANY, _("Reset Sampling Area"), ButtonStyle::Outline);
		reset->Bind(wxEVT_BUTTON, reset_samples);
		column->Add(reset, 0, wxEXPAND | wxBOTTOM, FromDIP(5));
		section(_("Fill Settings"));
		column->Add(label(_("Color Adaptation")), 0, wxBOTTOM, FromDIP(4));
		auto *adaptation = choice({_("None"), _("Low"), _("Default"), _("High")});
		adaptation->SetSelection(sampling.adaptation);
		adaptation->Bind(wxEVT_COMBOBOX, [this, adaptation](wxCommandEvent&) {
			sampling.adaptation = adaptation->GetSelection();
			Schedule();
		});
		auto *mirror = check(_("Mirror"), false);
		mirror->Bind(wxEVT_CHECKBOX, [this, mirror](wxCommandEvent&) {
			sampling.mirror = mirror->GetValue();
			Schedule();
		});
		section(_("Output To"));
		auto *output = choice({_("New Layer"), src.mask ? _("Layer Mask") : _("Current Layer")});
		output->SetSelection(output_new ? 0 : 1);
		output->Enable(src.Writable() && !src.mask);
		output->Bind(wxEVT_COMBOBOX, [this, output](wxCommandEvent&) {
			output_new = output->GetSelection() == 0;
			Invalidate(false);
		});
		auto *inset = new wxBoxSizer(wxVERTICAL);
		inset->Add(column, 0, wxEXPAND | wxLEFT | wxRIGHT, FromDIP(12));
		scroll->SetSizer(inset);
		side->Add(scroll, 1, wxEXPAND);
		compare = new EditorCheck(this, wxID_ANY, _("Show Original"));
		compare->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) { Invalidate(false); });
		side->Add(compare, 0, wxALL, FromDIP(11));
		auto *buttons = new wxBoxSizer(wxHORIZONTAL);
		ok = new EditorButton(this, wxID_OK, _("OK"), ButtonStyle::Primary, wxSize(84, 28));
		ok->SetDefault();
		buttons->Add(new EditorButton(this, wxID_CANCEL, _("Cancel"), ButtonStyle::Outline, wxSize(84, 28)), 1);
		buttons->AddSpacer(FromDIP(10));
		buttons->Add(ok, 1);
		side->Add(buttons, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(12));
		return side;
	}

	wxSizer *Viewports() {
		auto *view = new wxBoxSizer(wxVERTICAL);
		auto *panels = new wxBoxSizer(wxHORIZONTAL);
		auto viewport = [&](wxString const& title) {
			auto *column = new wxBoxSizer(wxVERTICAL);
			auto *header = new wxStaticText(this, wxID_ANY, title);
			header->SetForegroundColour(kTextPrimary);
			column->Add(header, 0, wxALL, FromDIP(8));
			auto *panel = new wxPanel(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE | wxWANTS_CHARS);
			column->Add(panel, 1, wxEXPAND);
			panels->Add(column, 1, wxEXPAND);
			BindCanvas(panel);
			return panel;
		};
		original = viewport(_("Sampling Area"));
		panels->AddSpacer(FromDIP(2));
		result = viewport(_("Preview"));
		view->Add(panels, 1, wxEXPAND);
		auto *footer = new wxBoxSizer(wxHORIZONTAL);
		scale = new wxStaticText(this, wxID_ANY, {}, wxDefaultPosition, FromDIP(wxSize(66, 20)), wxST_NO_AUTORESIZE | wxALIGN_CENTER);
		scale->SetForegroundColour(kTextPrimary);
		footer->Add(scale, 0, wxALIGN_CENTER_VERTICAL);
		for (bool selected : {false, true}) {
			auto *button = new EditorButton(this, wxID_ANY, selected ? _("Fit Selection") : _("Fit on Screen"), ButtonStyle::Flat);
			button->Bind(wxEVT_BUTTON, [this, selected](wxCommandEvent&) { FitImage(selected); });
			footer->Add(button, 0, wxALIGN_CENTER_VERTICAL);
		}
		status = new wxStaticText(this, wxID_ANY, {}, wxDefaultPosition, wxDefaultSize, wxST_ELLIPSIZE_END | wxST_NO_AUTORESIZE);
		status->SetForegroundColour(kTextPrimary);
		footer->Add(status, 1, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(8));
		view->Add(footer, 0, wxEXPAND | wxTOP | wxBOTTOM, FromDIP(5));
		return view;
	}

	bool Commit() {
		auto const box = src.target;
		if (output_new) {
			for (int y = box.y; y < box.Bottom(); ++y) {
				for (int x = box.x; x < box.Right(); ++x) {
					auto& alpha = texture[Index(box, x, y) * 4 + 3];
					alpha = static_cast<uint8_t>((alpha * src.Selection(x, y) + 127) / 255);
				}
			}
			doc.AddImageLayer(_("Content-Aware Fill").utf8_string(), box.w, box.h, std::move(texture), box.x, box.y);
			if (!doc.history.empty()) doc.history.back().action_name = "Content-Aware Fill";
			return true;
		}
		return CommitInPlace(doc, src, texture, false);
	}

public:
	FillDialog(wxWindow *parent, Document& document, RectI bounds, SelectionMask const& region)
	: wxDialog(parent, wxID_ANY, _("Content-Aware Fill"), wxDefaultPosition, wxDefaultSize,
		wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER | wxMAXIMIZE_BOX)
	, doc(document), src(doc, bounds, region)
	, sample_only_merged(!src.mask && (src.layer.is_reference || src.layer.is_group || src.layer.IsAdjustment()))
	, output_new(!src.mask) {
		sampling.all_layers = sample_only_merged;
		diameter = std::clamp(std::min(doc.width, doc.height) / 14, 8, 300);
		SetBackgroundColour(kPanelBodyBg);
		SetForegroundColour(kTextPrimary);
		SetFont(EditorFont(parent, 12));
		ApplyDarkTitleBar(this, kPanelHeaderBg);
		auto *root = new wxBoxSizer(wxHORIZONTAL);
		root->Add(Viewports(), 1, wxEXPAND | wxLEFT, FromDIP(4));
		root->Add(Sidebar(), 0, wxEXPAND);
		SetSizer(root);
		auto screen = wxDisplay(parent).GetClientArea();
		SetMinClientSize(FromDIP(wxSize(630, 370)));
		SetClientSize(std::min(screen.width - FromDIP(50), FromDIP(1320)), std::min(screen.height - FromDIP(95), FromDIP(780)));
		Layout();
		CenterOnParent();
		FitImage(false);
		Bind(wxEVT_TIMER, [this](wxTimerEvent&) {
			try { Tick(); }
			catch (std::exception const&) {
				pending = false;
				ok->Disable();
				status->SetLabel(_("Unable to compute the fill. Try a smaller selection."));
			}
		}, timer.GetId());
		Schedule();
	}

	bool Run() {
		bool accepted = ShowModal() == wxID_OK && ok->IsEnabled();
		timer.Stop();
		cancel = true;
		if (job.valid()) job.wait();
		return accepted && !texture.empty() && Commit();
	}
};

bool ValidTarget(wxWindow *parent, Document const& doc, SelectionMask const& region) {
	auto *layer = doc.ActiveLayer();
	if (!layer || doc.width <= 0 || doc.height <= 0) return false;
	if (!layer->is_group && (layer->IsEmpty() || layer->rgba.size() != static_cast<size_t>(layer->width) * layer->height * 4 ||
		(layer->has_mask && layer->mask.size() != layer->rgba.size() / 4))) return false;
	if (!region.active || region.width != doc.width || region.height != doc.height ||
		region.alpha.size() != static_cast<size_t>(doc.width) * doc.height) {
		wxMessageBox(_("Select the area you want to fill first."), _("Content-Aware Fill"), wxOK | wxICON_INFORMATION, parent);
		return false;
	}
	if (doc.editing_mask && layer->has_mask && layer->IsLockedForPaint(true)) {
		wxMessageBox(_("Unlock the layer mask before filling it."), _("Content-Aware Fill"), wxOK | wxICON_INFORMATION, parent);
		return false;
	}
	return true;
}

// Keep the document read-only during synthesis. Small repairs complete
// directly. For larger jobs the modal loop continues to receive paint and
// cancel events while the worker searches for source patches.
std::optional<Result> AutomaticFill(wxWindow *parent, Source const& source, Sampling settings = {}) {
	std::atomic<bool> cancel{false};
	std::atomic<int> progress{0};
	auto run = [&] {
		auto sampling = settings;
		auto result = Synthesis(source, sampling, cancel, progress).Run();
		if (!result.texture.empty() || cancel || sampling.patch) return result;
		sampling.mode = Entire;
		return Synthesis(source, sampling, cancel, progress).Run();
	};
	if (!parent && settings.patch) return run();
	auto job = std::async(std::launch::async, run);
	if (job.wait_for(std::chrono::milliseconds(90)) == std::future_status::ready) return job.get();
	wxDialog dlg(parent, wxID_ANY, settings.patch ? _("Patch Tool") : _("Delete and Fill Selection"));
	dlg.SetBackgroundColour(kPanelBodyBg);
	dlg.SetForegroundColour(kTextPrimary);
	dlg.SetFont(EditorFont(&dlg, 12));
	ApplyDarkTitleBar(&dlg, kPanelHeaderBg);
	auto *layout = new wxBoxSizer(wxVERTICAL);
	auto *meter = new wxGauge(&dlg, wxID_ANY, 100, wxDefaultPosition, dlg.FromDIP(wxSize(290, 14)));
	layout->Add(meter, 0, wxEXPAND | wxALL, dlg.FromDIP(14));
	layout->Add(new EditorButton(&dlg, wxID_CANCEL, _("Cancel"), ButtonStyle::Outline, wxSize(76, 25)),
		0, wxALIGN_RIGHT | wxRIGHT | wxBOTTOM, dlg.FromDIP(14));
	dlg.SetSizerAndFit(layout);
	dlg.CenterOnParent();
	wxTimer timer(&dlg);
	dlg.Bind(wxEVT_TIMER, [&](wxTimerEvent&) {
		if (job.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready) dlg.EndModal(wxID_OK);
		else meter->SetValue(progress.load());
	}, timer.GetId());
	timer.Start(35);
	bool accepted = dlg.ShowModal() == wxID_OK;
	timer.Stop();
	if (!accepted) {
		cancel = true;
		job.wait();
		return std::nullopt;
	}
	return job.get();
}

} // namespace

PatchPixels::PatchPixels(Document const& document, bool all_layers)
: doc(document), layer(*doc.ActiveLayer()), bounds{layer.x, layer.y, layer.width, layer.height},
  columns((doc.width + side - 1) / side) {
	if (all_layers && !doc.editing_mask) tiles.resize(columns * ((doc.height + side - 1) / side));
}

RGBA PatchPixels::Active(int x, int y) const {
	if (!Inside(bounds, x, y)) return {0, 0, 0, 0};
	auto index = Index(bounds, x, y);
	if (doc.editing_mask) {
		uint8_t value = layer.mask[index];
		return {value, value, value, 255};
	}
	return Read(layer.rgba, index);
}

RGBA PatchPixels::Sample(int x, int y) {
	if (x < 0 || y < 0 || x >= doc.width || y >= doc.height) return {0, 0, 0, 0};
	if (tiles.empty()) {
		auto color = Active(x, y);
		if (color.a && !doc.editing_mask && layer.has_mask && layer.mask_enabled)
			color.a = uint8_t((color.a * layer.mask[Index(bounds, x, y)] + 127) / 255);
		return color;
	}
	auto& pixels = tiles[y / side * columns + x / side];
	int left = x / side * side, top = y / side * side;
	RectI tile{left, top, std::min(side, doc.width - left), std::min(side, doc.height - top)};
	if (pixels.empty()) pixels = doc.CompositeRegion(tile, false, false);
	return Read(pixels, Index(tile, x, y));
}

std::vector<uint8_t> SynthesizePatch(Document const& doc, RectI target, RectI donor,
	PatchOptions const& options, wxWindow *parent) {
	auto const *layer = doc.ActiveLayer();
	if (!layer || layer->IsEmpty() || layer->rgba.size() != size_t(layer->width) * layer->height * 4 ||
		(doc.editing_mask && !layer->has_mask) || (layer->has_mask && layer->mask.size() != layer->rgba.size() / 4) ||
		!doc.selection.active || target.Empty() || donor.w != target.w || donor.h != target.h ||
		doc.selection.width != doc.width || doc.selection.height != doc.height ||
		doc.selection.alpha.size() != static_cast<size_t>(doc.width) * doc.height) return {};
	for (auto box : {target, donor}) {
		if (box.x < 0 || box.y < 0 || box.w > doc.width - box.x || box.h > doc.height - box.y) return {};
	}
	PatchPixels pixels(doc, options.all_layers);
	Source source(doc, target, doc.selection);
	source.patch_pixels = &pixels;
	if (options.destination) {
		source.selection_dx = target.x - donor.x;
		source.selection_dy = target.y - donor.y;
	}
	Sampling sampling;
	sampling.patch = Sampling::Patch{donor, std::clamp(options.structure, 1, 7), std::clamp(options.color, 0, 10)};
	auto result = AutomaticFill(parent, source, sampling);
	if (!result) return {};
	return std::move(result->texture);
}

bool ContentAwareFill(wxWindow *parent, Document& doc, SelectionMask const& region) {
	if (!ValidTarget(parent, doc, region)) return false;
	auto box = region.Bounds();
	return !box.Empty() && FillDialog(parent, doc, box, region).Run();
}

bool DeleteAndFillSelection(wxWindow *parent, Document& doc) {
	if (!ValidTarget(parent, doc, doc.selection)) return false;
	auto box = doc.selection.Bounds();
	if (box.Empty()) return false;
	Source source(doc, box, doc.selection);
	if (!source.Writable()) {
		wxMessageBox(_("Choose an unlocked pixel layer or mask."), _("Delete and Fill Selection"), wxOK | wxICON_INFORMATION, parent);
		return false;
	}
	std::optional<Result> result;
	try {
		result = AutomaticFill(parent, source);
	}
	catch (std::exception const&) {
		wxMessageBox(_("Unable to compute the fill. Try a smaller selection."), _("Delete and Fill Selection"), wxOK | wxICON_ERROR, parent);
		return false;
	}
	if (!result) return false;
	if (result->texture.empty()) {
		wxMessageBox(_("No unselected source pixels are available on the current layer."), _("Delete and Fill Selection"), wxOK | wxICON_INFORMATION, parent);
		return false;
	}
	return CommitInPlace(doc, source, result->texture, true);
}

} // namespace image_editor::ui
