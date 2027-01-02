// Copyright (c) 2026, Aegisub-smzase contributors
// Distributed under the same ISC license as image_editor_canvas.h.

#include "image_editor_paint.h"
#include "image_editor_brush.h"
#include "image_editor_canvas.h"
#include "image_editor_controls.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <utility>
#include <wx/msgdlg.h>
#include <wx/stattext.h>

namespace image_editor::ui {

bool IsPaintTool(ToolId tool) {
	return tool == ToolId::BackgroundEraser || tool == ToolId::ColorReplacement ||
		tool == ToolId::MixerBrush || tool == ToolId::HealingBrush;
}

namespace {

constexpr int tile_size = 64;
constexpr std::array modes{BlendMode::Color, BlendMode::Hue, BlendMode::Saturation, BlendMode::Luminosity};

int Distance(RGBA a, RGBA b) {
	return std::max({std::abs(a.r - b.r), std::abs(a.g - b.g), std::abs(a.b - b.b)});
}

uint8_t Byte(float value) {
	return static_cast<uint8_t>(std::clamp(value + .5f, 0.f, 255.f));
}

RGBA Mix(RGBA a, RGBA b, float t) {
	return {Byte(a.r + (b.r - a.r) * t), Byte(a.g + (b.g - a.g) * t), Byte(a.b + (b.b - a.b) * t),
		Byte(a.a + (b.a - a.a) * t)};
}

struct Average {
	int r = 0, g = 0, b = 0, weight = 0;
	void Add(RGBA color) {
		r += color.r * color.a;
		g += color.g * color.a;
		b += color.b * color.a;
		weight += color.a;
	}
	RGBA Color() const {
		if (!weight) return {0, 0, 0, 0};
		return {uint8_t(r / weight), uint8_t(g / weight), uint8_t(b / weight), 255};
	}
};

void UnionBounds(RectI& dest, RectI box) {
	if (box.Empty()) return;
	if (dest.Empty()) { dest = box; return; }
	int x = std::min(dest.x, box.x), y = std::min(dest.y, box.y);
	dest = {x, y, std::max(dest.Right(), box.Right()) - x, std::max(dest.Bottom(), box.Bottom()) - y};
}

RectI ClipToLayer(RectI box, Layer const& layer) {
	int x = std::max(box.x, layer.x), y = std::max(box.y, layer.y);
	return {x, y, std::min(box.Right(), layer.x + layer.width) - x, std::min(box.Bottom(), layer.y + layer.height) - y};
}

// Build a single grayscale footprint with the regular brush engine. Only
// the tip is rasterized here, including its hardness, angle and roundness.
std::vector<uint8_t> BrushFootprint(BrushSettings tip, int side) {
	Document stamp;
	stamp.width = stamp.height = side;
	stamp.editing_mask = true;
	auto& layer = stamp.layers.emplace_back();
	layer.width = layer.height = side;
	layer.has_mask = true;
	layer.mask.resize(side * side);
	tip.opacity = tip.flow = 100;
	tip.pencil = false;
	tip.symmetry = BrushSymmetry::Off;
	stamp.BeginBrushStroke({side * .5f, side * .5f}, {255, 255, 255, 255}, tip, false);
	return std::move(layer.mask);
}

} // namespace

struct PaintStroke {
	struct PaintTile {
		std::vector<uint8_t> original;
		std::vector<float> coverage;
		std::vector<uint8_t> merged;
		std::vector<std::array<uint8_t, 3>> pigment;
	};

	ToolId tool;
	BrushSettings brush;
	int layer_id;
	RectI before;
	PointF last;
	float until_next = 0;
	RectI dirty;
	int columns;
	std::vector<std::unique_ptr<PaintTile>> tiles;
	int side;
	std::vector<uint8_t> tip, matching, connected;
	std::vector<int> queue;
	RGBA sampled{0, 0, 0, 0};
	std::optional<RGBA> paint;
	float remaining = 0;
	int source_dx = 0, source_dy = 0;
	bool merged;

	PaintStroke(Document const& doc, Layer const& layer, ToolOptionsState const& options, PaintState const& state, PointF point)
	: tool(options.active_tool), brush(options.brush), layer_id(layer.id), before{layer.x, layer.y, layer.width, layer.height},
	  last(point), columns((doc.width + tile_size - 1) / tile_size),
	  tiles(columns * ((doc.height + tile_size - 1) / tile_size)),
	  side(std::clamp(brush.size, 1, 500) | 1), tip(BrushFootprint(brush, side)),
	  merged((tool == ToolId::HealingBrush && state.heal_all) || (tool == ToolId::MixerBrush && state.mixer_all)) {
		if (tool == ToolId::HealingBrush) {
			source_dx = int(std::floor(state.source->x) - std::floor(point.x));
			source_dy = int(std::floor(state.source->y) - std::floor(point.y));
			if (state.aligned && state.offset) {
				source_dx = int(state.offset->x);
				source_dy = int(state.offset->y);
			}
		}
		if (tool == ToolId::MixerBrush) {
			paint = state.reservoir;
			if (state.auto_load) paint = paint ? Mix(*paint, options.fg, state.load / 100.f) : options.fg;
			remaining = paint ? state.load / 100.f : 0.f;
		}
	}

	RectI TileBounds(Document const& doc, int index) const {
		int x = index % columns * tile_size, y = index / columns * tile_size;
		return {x, y, std::min(tile_size, doc.width - x), std::min(tile_size, doc.height - y)};
	}

	static uint8_t *Pixel(Layer& layer, int x, int y) {
		return layer.rgba.data() + (size_t(y - layer.y) * layer.width + (x - layer.x)) * 4;
	}
	static void CopyTile(RectI bounds, Layer& layer, PaintTile& tile, bool restore) {
		auto box = ClipToLayer(bounds, layer);
		if (box.Empty()) return;
		for (int y = box.y; y < box.Bottom(); ++y) {
			auto *row = Pixel(layer, box.x, y);
			auto *saved = tile.original.data() + ((y - bounds.y) * bounds.w + box.x - bounds.x) * 4;
			if (restore) std::memcpy(row, saved, box.w * 4);
			else std::memcpy(saved, row, box.w * 4);
		}
	}

	// Freeze only touched tiles. A source read on a tile that hasn't been
	// painted yet can still use the layer directly, even for overlapping heals.
	PaintTile& Tile(int index) {
		if (!tiles[index]) tiles[index] = std::make_unique<PaintTile>();
		return *tiles[index];
	}

	PaintTile& SaveTile(Document const& doc, Layer& layer, int index) {
		auto& tile = Tile(index);
		if (!tile.original.empty()) return tile;
		auto bounds = TileBounds(doc, index);
		if (merged && tile.merged.empty()) tile.merged = doc.CompositeRegion(bounds);
		tile.original.resize(bounds.w * bounds.h * 4);
		tile.coverage.resize(bounds.w * bounds.h);
		if (tool == ToolId::MixerBrush) tile.pigment.resize(bounds.w * bounds.h);
		CopyTile(bounds, layer, tile, false);
		return tile;
	}

	RGBA Read(Document const& doc, Layer& layer, int x, int y, bool composite = false) {
		if (x < 0 || y < 0 || x >= doc.width || y >= doc.height) return {0, 0, 0, 0};
		int index = y / tile_size * columns + x / tile_size;
		if (composite || (tiles[index] && !tiles[index]->original.empty())) {
			auto& tile = Tile(index);
			auto bounds = TileBounds(doc, index);
			if (composite && tile.merged.empty()) tile.merged = doc.CompositeRegion(bounds);
			auto const& image = composite ? tile.merged : tile.original;
			auto i = ((y - bounds.y) * bounds.w + x - bounds.x) * 4;
			return {image[i], image[i + 1], image[i + 2], image[i + 3]};
		}
		if (x < layer.x || y < layer.y || x >= layer.x + layer.width || y >= layer.y + layer.height)
			return {0, 0, 0, 0};
		auto *p = Pixel(layer, x, y);
		return {p[0], p[1], p[2], p[3]};
	}

	void Restore(Document const& doc, Layer& layer) {
		for (size_t i = 0; i < tiles.size(); ++i) {
			if (!tiles[i] || tiles[i]->original.empty()) continue;
			CopyTile(TileBounds(doc, int(i)), layer, *tiles[i], true);
		}
		// Undo EnsureLayerCoversCanvas in place, preserving off-canvas pixels.
		if (before.w == layer.width && before.h == layer.height) return;
		auto trim = [&](std::vector<uint8_t>& pixels, int channels) {
			size_t bytes = size_t(before.w) * channels;
			for (int y = 0; y < before.h; ++y) {
				size_t old = size_t(before.y + y - layer.y) * layer.width + (before.x - layer.x);
				std::memmove(pixels.data() + y * bytes, pixels.data() + old * channels, bytes);
			}
			pixels.resize(bytes * before.h);
		};
		trim(layer.rgba, 4);
		if (layer.has_mask) trim(layer.mask, 1);
		layer.x = before.x;
		layer.y = before.y;
		layer.width = before.w;
		layer.height = before.h;
	}

	// Restrict the stamp to the sampled colour. With Contiguous selected,
	// only matching pixels reachable from the crosshair may be changed.
	bool MatchColors(Document const& doc, Layer& layer, PaintState const& state, ToolOptionsState const& options,
		int cx, int cy, RectI box) {
		bool erase = tool == ToolId::BackgroundEraser;
		auto const& sampling = erase ? state.erase : state.replace;
		if (sampling.source == 2) sampled = options.bg;
		else if (!sampling.source || !sampled.a) sampled = Read(doc, layer, cx, cy);
		if (!sampled.a) return false;
		int threshold = (sampling.tolerance * 255 + 50) / 100;
		bool soft = !erase && state.antialias;
		int left = cx - side / 2, top = cy - side / 2;
		matching.assign(side * side, 0);
		for (int y = box.y; y < box.Bottom(); ++y) {
			int i = (y - top) * side + box.x - left;
			for (int x = box.x; x < box.Right(); ++x, ++i) {
				if (!tip[i]) continue;
				auto base = Read(doc, layer, x, y);
				if (!base.a) continue;
				int distance = Distance(base, sampled);
				if (distance > threshold) continue;
				if (erase && state.protect_foreground && Distance(base, options.fg) <= distance) continue;
				int strength = soft && distance && threshold < 255 ? std::min(255, 32 * (threshold - distance + 1)) : 255;
				matching[i] = uint8_t((tip[i] * strength + 127) / 255);
			}
		}
		if (!sampling.contiguous) return true;
		int seed = side * side / 2;
		if (!matching[seed]) return false;
		queue.clear();
		queue.push_back(seed);
		std::swap(matching, connected);
		matching.assign(side * side, 0);
		auto visit = [&](int adjacent) {
			if (!connected[adjacent] || matching[adjacent]) return;
			matching[adjacent] = connected[adjacent];
			queue.push_back(adjacent);
		};
		matching[seed] = connected[seed];
		for (size_t n = 0; n < queue.size(); ++n) {
			int i = queue[n];
			if (i % side) visit(i - 1);
			if (i % side != side - 1) visit(i + 1);
			if (i >= side) visit(i - side);
			if (i + side < side * side) visit(i + side);
		}
		return true;
	}

	void MixPickup(Document const& doc, Layer& layer, PaintState const& state, int cx, int cy) {
		// Sample the wet bristles before depositing the next dab. Cap the
		// pickup grid so work stays bounded for a 500 px tip.
		Average pickup;
		int stride = std::max(1, side / 10);
		int range = (side / 2 / stride) * stride;
		for (int dy = -range; dy <= range; dy += stride) {
			for (int dx = -range; dx <= range; dx += stride) {
				int x = cx + dx, y = cy + dy;
				if (x < 0 || y < 0 || x >= doc.width || y >= doc.height) continue;
				if (!tip[(side / 2 + dy) * side + side / 2 + dx]) continue;
				if (merged) pickup.Add(Read(doc, layer, x, y, true));
				else {
					if (x < layer.x || y < layer.y || x >= layer.x + layer.width || y >= layer.y + layer.height) continue;
					auto *p = Pixel(layer, x, y);
					pickup.Add({p[0], p[1], p[2], p[3]});
				}
			}
		}
		auto canvas = pickup.Color();
		float wet = state.wet * .01f;
		if (canvas.a && wet > 0.f) {
			if (!paint || remaining <= 0.f) paint = canvas;
			else paint = Mix(*paint, canvas, wet * (.06f + .4f * (1.f - remaining)));
			remaining = std::max(remaining, wet * .5f);
		}
		if (!paint || remaining <= 0.f) { sampled = {0, 0, 0, 0}; return; }
		sampled = canvas.a ? Mix(*paint, canvas, wet * state.mix * .01f) : *paint;
		sampled.a = Byte(sampled.a * std::min(1.f, remaining * 8.f));
		remaining = std::max(0.f, remaining - std::max(.05f, brush.spacing) * brush.flow * .0005f);
	}

	// Transfer texture from the frozen clone source. Correct the low-frequency
	// colour using paired samples just outside the destination blemish.
	std::array<float, 3> HealOffset(Document const& doc, Layer& layer, int cx, int cy, int diffusion) {
		Average src, dst;
		int radius = side / 2 + 1;
		for (int i = 0; i < 24; ++i) {
			float angle = i * .261799388f;
			int x = cx + int(std::lround(radius * std::cos(angle)));
			int y = cy + int(std::lround(radius * std::sin(angle)));
			auto a = Read(doc, layer, x + source_dx, y + source_dy, merged);
			auto b = Read(doc, layer, x, y, merged);
			if (!a.a || !b.a) continue;
			src.Add(a);
			dst.Add(b);
		}
		if (!src.weight) return {};
		auto a = src.Color(), b = dst.Color();
		float weight = diffusion / 7.f;
		return {(b.r - a.r) * weight, (b.g - a.g) * weight, (b.b - a.b) * weight};
	}

	RectI Dab(Document const& doc, Layer& layer, PaintState const& state, ToolOptionsState const& options, PointF point) {
		int cx = int(std::floor(point.x)), cy = int(std::floor(point.y));
		int left = cx - side / 2, top = cy - side / 2;
		RectI box{std::max(0, left), std::max(0, top)};
		box.w = std::min(doc.width, left + side) - box.x;
		box.h = std::min(doc.height, top + side) - box.y;
		box = ClipToLayer(box, layer);
		if (box.Empty()) return {};
		bool replace = tool == ToolId::ColorReplacement, erase = tool == ToolId::BackgroundEraser;
		if ((replace || erase) && !MatchColors(doc, layer, state, options, cx, cy, box)) return {};
		auto const& weights = (replace || erase) ? matching : tip;
		if (tool == ToolId::MixerBrush) {
			MixPickup(doc, layer, state, cx, cy);
			if (!sampled.a) return {};
		}
		std::array<float, 3> correction{};
		if (tool == ToolId::HealingBrush) correction = HealOffset(doc, layer, cx, cy, state.diffusion);
		bool changed = false;
		float opacity = brush.opacity * .01f, flow = brush.flow * .01f;
		for (int y = box.y; y < box.Bottom(); ++y) {
			int i = (y - top) * side + box.x - left;
			for (int x = box.x; x < box.Right(); ++x, ++i) {
				if (!weights[i]) continue;
				int selected = doc.selection.Sample(x, y);
				if (!selected) continue;
				auto *p = Pixel(layer, x, y);
				if (layer.lock_transparent && !p[3]) continue;
				int index = y / tile_size * columns + x / tile_size;
				auto& tile = SaveTile(doc, layer, index);
				auto bounds = TileBounds(doc, index);
				int local = (y - bounds.y) * bounds.w + x - bounds.x;
				auto *base = tile.original.data() + local * 4;
				RGBA original{base[0], base[1], base[2], base[3]};
				float amount = weights[i] * (flow / 255.f);
				auto& accumulated = tile.coverage[local];
				if (tool == ToolId::MixerBrush) amount *= sampled.a / 255.f;
				else if (accumulated >= 1.f) continue;
				if (amount <= 0.f) continue;
				accumulated += (1.f - accumulated) * amount;
				float alpha = accumulated * opacity * (selected / 255.f);
				RGBA out = original;
				if (erase) {
					out.a = Byte(original.a * (1.f - alpha));
					if (!out.a) out = {0, 0, 0, 0};
				}
				else if (replace) {
					out.a = 255;
					out = BlendPixel(out, options.fg, modes[state.replace_mode], alpha);
					out.a = original.a;
				}
				else if (tool == ToolId::HealingBrush) {
					auto src = Read(doc, layer, x + source_dx, y + source_dy, merged);
					if (!src.a) continue;
					src.r = Byte(src.r + correction[0]);
					src.g = Byte(src.g + correction[1]);
					src.b = Byte(src.b + correction[2]);
					out = BlendPixel(original, src, BlendMode::Normal, alpha);
				}
				else {
					// Keep the evolving pigment separate from the original so partial
					// selections and opacity cap the entire stroke, even on overlaps.
					auto& rgb = tile.pigment[local];
					auto color = Mix({rgb[0], rgb[1], rgb[2], 255}, sampled, amount / accumulated);
					rgb = {color.r, color.g, color.b};
					color.a = 255;
					out = BlendPixel(original, color, BlendMode::Normal, alpha);
				}
				if (layer.lock_transparent) out.a = original.a;
				if (p[0] == out.r && p[1] == out.g && p[2] == out.b && p[3] == out.a) continue;
				p[0] = out.r;
				p[1] = out.g;
				p[2] = out.b;
				p[3] = out.a;
				changed = true;
			}
		}
		if (!changed) return {};
		UnionBounds(dirty, box);
		return box;
	}

	float Spacing() const { return std::max(1.f, brush.size * std::max(.05f, brush.spacing)); }

	PointF SourcePoint() const { return {last.x + source_dx, last.y + source_dy}; }
};

void PsCanvasPanel::BeginPaint(wxMouseEvent& ev) {
	if (!doc_ || !opts_ || paint_.active || HasCapture() || !IsPaintTool(opts_->active_tool)) return;
	auto tool = opts_->active_tool;
	auto point = ScreenToDoc(ev.GetPosition());
	int x = int(std::floor(point.x)), y = int(std::floor(point.y));
	if (x < 0 || y < 0 || x >= doc_->width || y >= doc_->height) return;
	if (ev.AltDown()) {
		if (tool == ToolId::HealingBrush) {
			paint_.source = point;
			paint_.offset.reset();
			Refresh(false);
			return;
		}
		auto color = doc_->SampleColor(x, y, opts_->eyedropper_radius, opts_->eyedropper_all_layers);
		if (!color.a) return;
		color.a = 255;
		if (tool == ToolId::BackgroundEraser) opts_->bg = color;
		else {
			opts_->fg = color;
			if (tool == ToolId::MixerBrush) paint_.reservoir = color;
		}
		if (cb_.on_color_changed) cb_.on_color_changed();
		return;
	}
	auto *layer = doc_->ActiveLayer();
	if (!layer || doc_->editing_mask || EditingChannel() || layer->IsLockedForPaint() || layer->IsEmpty()) return;
	if (tool == ToolId::BackgroundEraser && layer->IsLockedForErase(false)) return;
	if (tool == ToolId::HealingBrush && !paint_.source) {
		wxMessageBox(_("Alt-click an area of the image to set the healing source."),
			_("Healing Brush"), wxOK | wxICON_INFORMATION, this);
		return;
	}
	bool straight = ev.ShiftDown() && brush_endpoint_ && brush_endpoint_->tool == tool &&
		brush_endpoint_->layer_id == layer->id && brush_endpoint_->history == doc_->history_index;
	auto start = straight ? brush_endpoint_->point : point;
	auto stroke = std::make_shared<PaintStroke>(*doc_, *layer, *opts_, paint_, start);
	if (!layer->lock_transparent && (tool == ToolId::MixerBrush || tool == ToolId::HealingBrush))
		doc_->EnsureLayerCoversCanvas(*layer);
	paint_.active = stroke;
	CaptureMouse();
	move_bounds_layer_ = -1;
	stroke->until_next = stroke->Spacing();
	UpdateDirtyComposite(stroke->Dab(*doc_, *layer, paint_, *opts_, start));
	if (tool == ToolId::HealingBrush) Refresh(false);
	if (straight) DragPaint(ev);
}

void PsCanvasPanel::DragPaint(wxMouseEvent& ev) {
	if (!paint_.active || !doc_ || !opts_ || (!ev.LeftIsDown() && !ev.LeftUp() && !ev.LeftDown())) return;
	auto& stroke = *paint_.active;
	auto *layer = doc_->ActiveLayer();
	if (!layer || stroke.layer_id != layer->id || opts_->active_tool != stroke.tool) { EndPaint(true); return; }
	auto point = ScreenToDoc(ev.GetPosition());
	float dx = point.x - stroke.last.x, dy = point.y - stroke.last.y;
	float distance = std::hypot(dx, dy);
	if (distance <= 0) return;
	auto invalidate_source = [&] {
		if (stroke.tool == ToolId::HealingBrush)
			RefreshRect(wxRect(DocToScreen(stroke.SourcePoint()), wxSize(1, 1)).Inflate(FromDIP(11)), false);
	};
	invalidate_source();
	RectI dirty;
	if (stroke.brush.size == 1 && stroke.brush.spacing <= 1.f) {
		int x = int(std::floor(stroke.last.x)), y = int(std::floor(stroke.last.y));
		int mx = int(std::floor(point.x)) - x, my = int(std::floor(point.y)) - y;
		int steps = std::max(std::abs(mx), std::abs(my));
		for (int i = 1; i <= steps; ++i) {
			float fraction = float(i) / steps;
			PointF p{x + std::round(mx * fraction) + .5f, y + std::round(my * fraction) + .5f};
			UnionBounds(dirty, stroke.Dab(*doc_, *layer, paint_, *opts_, p));
		}
	}
	else {
		while (stroke.until_next <= distance) {
			float fraction = stroke.until_next / distance;
			PointF p{stroke.last.x + dx * fraction, stroke.last.y + dy * fraction};
			UnionBounds(dirty, stroke.Dab(*doc_, *layer, paint_, *opts_, p));
			stroke.until_next += stroke.Spacing();
		}
		stroke.until_next -= distance;
	}
	stroke.last = point;
	invalidate_source();
	UpdateDirtyComposite(dirty);
}

void PsCanvasPanel::EndPaint(bool cancel) {
	if (!paint_.active) return;
	auto stroke = std::move(paint_.active);
	if (HasCapture()) ReleaseMouse();
	if (!doc_) return;
	auto found = std::find_if(doc_->layers.begin(), doc_->layers.end(), [&](auto const& l) { return l.id == stroke->layer_id; });
	if (found == doc_->layers.end()) return;
	if (stroke->tool == ToolId::HealingBrush) Refresh(false);
	if (cancel || stroke->dirty.Empty()) {
		stroke->Restore(*doc_, *found);
		UpdateDirtyComposite(stroke->dirty);
		return;
	}
	if (stroke->tool == ToolId::HealingBrush && paint_.aligned)
		paint_.offset = PointF{float(stroke->source_dx), float(stroke->source_dy)};
	if (stroke->tool == ToolId::MixerBrush) {
		if (paint_.auto_clean || stroke->remaining <= 0.f) paint_.reservoir.reset();
		else paint_.reservoir = stroke->paint;
	}
	// Release the per-tile snapshots before taking the history snapshot.
	auto last = stroke->last;
	auto tool = stroke->tool;
	stroke.reset();
	doc_->PushHistory(ToolDisplayName(tool).utf8_string());
	brush_endpoint_ = StrokeEndpoint{last, found->id, doc_->history_index, tool, false};
	if (cb_.on_document_changed) cb_.on_document_changed();
}

void PsCanvasPanel::PaintSource(wxDC& dc) {
	if (!opts_ || !doc_ || !IsPaintTool(opts_->active_tool) || view_drag_ != ViewDrag::None) return;
	auto tool = opts_->active_tool;
	wxPoint center = mouse_screen_;
	if (tool == ToolId::HealingBrush && paint_.source)
		center = DocToScreen(paint_.active ? paint_.active->SourcePoint() : *paint_.source);
	else if (!mouse_inside_ || space_down_ || panning_ ||
		(tool != ToolId::BackgroundEraser && tool != ToolId::ColorReplacement)) return;
	int r = tool == ToolId::HealingBrush ? FromDIP(8) : 4;
	dc.SetBrush(*wxTRANSPARENT_BRUSH);
	for (int width : {3, 1}) {
		dc.SetPen(wxPen(width == 3 ? *wxBLACK : *wxWHITE, width));
		dc.DrawLine(center.x - r, center.y, center.x + r + 1, center.y);
		dc.DrawLine(center.x, center.y - r, center.x, center.y + r + 1);
		if (tool == ToolId::HealingBrush) dc.DrawCircle(center, FromDIP(5));
	}
}

wxWindow *PsCanvasPanel::BuildPaintOptions(wxWindow *parent) {
	auto *panel = new wxPanel(parent);
	panel->SetBackgroundColour(kOptionsBarBg);
	panel->SetForegroundColour(kTextPrimary);
	panel->SetFont(EditorFont(parent, 11));
	auto *row = new wxBoxSizer(wxHORIZONTAL);
	auto add = [&](wxWindow *window, int gap = 6) {
		row->Add(window, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(gap));
	};
	std::vector<wxWindow *> labels;
	auto label = [&](wxString const& name) {
		auto *text = new wxStaticText(panel, wxID_ANY, name);
		text->SetForegroundColour(kTextPrimary);
		labels.push_back(text);
		add(text, 3);
	};
	auto number = [&](wxString const& name, int& value, int min = 0, int max = 100) {
		label(name);
		auto *input = new EditorNumber(panel, min, max, value, wxSize(max == 100 ? 56 : 36, 20), max == 100 ? "%" : "");
		input->SetName(name);
		input->SetToolTip(name);
		input->Bind(wxEVT_SPINCTRL, [&value](wxSpinEvent& ev) { value = ev.GetPosition(); });
		add(input, 8);
	};
	auto check = [&](wxString const& name, bool& value) {
		auto *button = new EditorCheck(panel, wxID_ANY, name);
		button->SetValue(value);
		button->Bind(wxEVT_CHECKBOX, [this, button, &value](wxCommandEvent&) {
			value = button->GetValue();
			SetFocus();
		});
		add(button, 9);
		return button;
	};
	auto choice = [&](wxString const& title, wxArrayString const& items, int& selected, int width) {
		label(title);
		auto *box = new EditorChoice(panel, items, FromDIP(wxSize(width, 21)));
		box->SetSelection(selected);
		box->SetName(title);
		box->SetToolTip(title);
		box->Bind(wxEVT_COMBOBOX, [this, box, &selected](wxCommandEvent&) {
			selected = box->GetSelection();
			SetFocus();
		});
		add(box, 8);
	};
	auto& brush = opts_->brush;
	auto tip = brush;
	tip.pencil = false;
	auto *preset = IconButton(panel, BrushTipIcon(tip, FromDIP(19)), _("Brush Presets"), wxSize(26, 23));
	preset->Bind(wxEVT_BUTTON, [this, preset](wxCommandEvent&) {
		auto at = preset->ClientToScreen(wxPoint(0, preset->GetSize().y));
		CallAfter([this, at] { if (cb_.on_brush_picker && doc_) cb_.on_brush_picker(at); });
	});
	add(preset, 4);
	auto *size = new EditorNumber(panel, 1, 500, brush.size, wxSize(55, 20), " px");
	size->SetToolTip(_("Size"));
	size->Bind(wxEVT_SPINCTRL, [this](wxSpinEvent& ev) {
		InvalidateCursor(mouse_screen_);
		opts_->brush.size = ev.GetPosition();
		InvalidateCursor(mouse_screen_);
	});
	add(size, 10);
	auto tool = opts_->active_tool;
	if (tool == ToolId::BackgroundEraser || tool == ToolId::ColorReplacement) {
		bool erase = tool == ToolId::BackgroundEraser;
		auto& sampling = erase ? paint_.erase : paint_.replace;
		if (!erase) {
			wxArrayString mode_names;
			for (auto mode : modes) mode_names.Add(BlendModeName(mode));
			choice(_("Mode:"), mode_names, paint_.replace_mode, 99);
		}
		choice(_("Sampling:"), {_("Continuous"), _("Once"), _("Background Swatch")}, sampling.source, 132);
		number(_("Tolerance:"), sampling.tolerance);
		check(_("Contiguous"), sampling.contiguous);
		if (erase) check(_("Protect Foreground Color"), paint_.protect_foreground);
		else check(_("Anti-alias"), paint_.antialias);
		number(_("Opacity:"), brush.opacity, 1);
	}
	else if (tool == ToolId::MixerBrush) {
		auto *load = IconButton(panel, MakeSvgIcon(R"(<path d="M12 2Q5 11 5 15a7 7 0 0 0 14 0Q19 11 12 2Z" fill="#ddd"/>)", FromDIP(16)),
			_("Load Brush After Each Stroke"), wxSize(22, 22));
		auto *clean = IconButton(panel, MakeSvgIcon(R"(<path d="M3 16 15 4l6 6-10 10H7zm8 4h10" fill="none" stroke="#ddd" stroke-width="2"/>)", FromDIP(16)),
			_("Clean Brush After Each Stroke"), wxSize(22, 22));
		load->SetSelected(paint_.auto_load);
		clean->SetSelected(paint_.auto_clean);
		load->Bind(wxEVT_BUTTON, [this, load](wxCommandEvent&) {
			paint_.auto_load = !paint_.auto_load;
			if (!paint_.auto_load) paint_.reservoir = opts_->fg;
			load->SetSelected(paint_.auto_load);
			SetFocus();
		});
		clean->Bind(wxEVT_BUTTON, [this, clean](wxCommandEvent&) {
			paint_.auto_clean = !paint_.auto_clean;
			clean->SetSelected(paint_.auto_clean);
			SetFocus();
		});
		add(load, 2);
		add(clean, 10);
		number(_("Wet:"), paint_.wet);
		number(_("Load:"), paint_.load);
		number(_("Mix:"), paint_.mix);
		number(_("Flow:"), brush.flow, 1);
		check(_("Sample All Layers"), paint_.mixer_all);
	}
	else {
		number(_("Opacity:"), brush.opacity, 1);
		number(_("Flow:"), brush.flow, 1);
		auto *aligned = check(_("Aligned"), paint_.aligned);
		aligned->SetToolTip(_("Alt+Click to pick source"));
		aligned->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent& e) { paint_.offset.reset(); e.Skip(); });
		check(_("Sample All Layers"), paint_.heal_all);
		number(_("Diffusion:"), paint_.diffusion, 1, 7);
	}
	panel->SetSizer(row);
	panel->SetMinSize(wxSize(1, FromDIP(26)));
	int full = row->GetMinSize().x;
	panel->Bind(wxEVT_SIZE, [panel, labels, full](wxSizeEvent& ev) {
		for (auto *text : labels) text->Show(ev.GetSize().x >= full);
		panel->Layout();
		ev.Skip();
	});
	return panel;
}

} // namespace image_editor::ui
