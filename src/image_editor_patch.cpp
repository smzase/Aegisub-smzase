// Copyright (c) 2026, Aegisub-smzase contributors
// Distributed under the same ISC license as image_editor_canvas.h.

#include "image_editor_patch.h"

#include "image_editor_canvas.h"
#include "image_editor_controls.h"
#include "image_editor_inpaint.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <exception>
#include <optional>
#include <utility>
#include <wx/graphics.h>
#include <wx/image.h>
#include <wx/msgdlg.h>
#include <wx/stattext.h>

namespace image_editor::ui {
namespace {

using Bytes = std::vector<uint8_t>;

uint8_t Byte(float v) {
	return static_cast<uint8_t>(std::clamp(v + .5f, 0.f, 255.f));
}

RectI LayerBounds(Layer const& layer) {
	return {layer.x, layer.y, layer.width, layer.height};
}

RectI Intersect(RectI a, RectI b) {
	int left = std::max(a.x, b.x), top = std::max(a.y, b.y);
	return {left, top, std::min(a.Right(), b.Right()) - left, std::min(a.Bottom(), b.Bottom()) - top};
}

bool Inside(RectI box, int x, int y) {
	return x >= box.x && y >= box.y && x < box.Right() && y < box.Bottom();
}

size_t Index(RectI box, int x, int y) {
	return size_t(y - box.y) * box.w + (x - box.x);
}

RGBA Read(uint8_t const *p) {
	return {p[0], p[1], p[2], p[3]};
}

void Write(uint8_t *p, RGBA color) {
	p[0] = color.r;
	p[1] = color.g;
	p[2] = color.b;
	p[3] = color.a;
}

bool Editable(Document const& doc, bool red_eye) {
	auto const *layer = doc.ActiveLayer();
	if (!layer || layer->IsEmpty() || layer->IsLockedForPaint(doc.editing_mask) ||
		!doc.IsLayerVisibleInHierarchy(doc.active_layer) || doc.previewing_filter || doc.stroke.active) return false;
	if (doc.editing_mask ? (red_eye || !layer->has_mask) : layer->text_meta.active) return false;
	if (!doc.visible_alpha_channel.empty() && doc.saved_selections.contains(doc.visible_alpha_channel)) return false;
	size_t pixels = size_t(layer->width) * layer->height;
	if (layer->rgba.size() != pixels * 4 || (layer->has_mask && layer->mask.size() != pixels)) return false;
	auto const& selection = doc.selection;
	if (!selection.active) return red_eye;
	return selection.width == doc.width && selection.height == doc.height &&
		selection.alpha.size() == size_t(doc.width) * doc.height;
}

struct PatchArea {
	RectI selection, donor, target;

	PatchArea(RectI bounds, wxPoint offset, bool destination)
	: selection(bounds), donor(bounds), target(bounds) {
		auto& moved = destination ? target : donor;
		moved.x += offset.x;
		moved.y += offset.y;
	}
};

wxPoint ClampOffset(Document const& doc, RectI bounds, int dx, int dy) {
	return {std::clamp(dx, -bounds.x, doc.width - bounds.Right()),
		std::clamp(dy, -bounds.y, doc.height - bounds.Bottom())};
}

struct Difference {
	float r = 0, g = 0, b = 0, weight = 0;

	void Add(Difference const& other, float amount) {
		r += other.r * amount;
		g += other.g * amount;
		b += other.b * amount;
		weight += other.weight * amount;
	}
};

// Estimate a slowly varying RGB correction from the *exterior* of the
// selection. Normalizing by propagated alpha keeps holes and canvas edges
// from darkening the texture. The donor itself stays at native resolution.
class NormalPatch {
	static constexpr int grid_limit = 128;
	PatchArea const& area;
	PatchPixels& pixels;
	SelectionMask const& selection;
	int diffusion;
	bool transparent;
	int step = 1, columns = 0, rows = 0;
	std::vector<Difference> field;

	void Propagate(int start, int stride, int count, float decay) {
		std::array<Difference, grid_limit + 2> forward;
		Difference sum;
		for (int i = 0; i < count; ++i) {
			forward[i] = field[start + i * stride];
			forward[i].Add(sum, decay);
			sum = forward[i];
		}
		sum = {};
		for (int i = count - 1; i >= 0; --i) {
			auto& cell = field[start + i * stride];
			forward[i].Add(sum, decay);
			cell.Add(sum, decay);
			sum = cell;
			cell = forward[i];
		}
	}

	Difference Correction(int x, int y) const {
		float px = .5f + (x + .5f) / step, py = .5f + (y + .5f) / step;
		int left = int(px), top = int(py);
		float fx = px - left, fy = py - top;
		auto *p = field.data() + top * columns + left;
		Difference result;
		result.Add(p[0], (1.f - fx) * (1.f - fy));
		result.Add(p[1], fx * (1.f - fy));
		result.Add(p[columns], (1.f - fx) * fy);
		result.Add(p[columns + 1], fx * fy);
		return result;
	}

	// Transparent patching retains the underlying image while transferring
	// local contrast from the donor. Ignore missing or transparent neighbours.
	RGBA TransferTexture(int x, int y, RGBA sample, RGBA corrected) {
		auto base = pixels.Sample(area.target.x + x, area.target.y + y);
		if (!base.a) return {0, 0, 0, 0};
		Difference average;
		int radius = 1 + diffusion / 2;
		for (auto delta : {wxPoint(radius, 0), wxPoint(-radius, 0), wxPoint(0, radius), wxPoint(0, -radius)}) {
			auto mask = selection.Sample(area.selection.x + x + delta.x, area.selection.y + y + delta.y);
			if (!mask) continue;
			auto p = pixels.Sample(area.donor.x + x + delta.x, area.donor.y + y + delta.y);
			average.Add({float(p.r), float(p.g), float(p.b), 1.f}, float(p.a * mask));
		}
		auto texture = [&](float original, float value, float sum, float adjusted) {
			float detail = average.weight ? value - sum / average.weight : 0.f;
			return Byte(.75f * original + .25f * adjusted + .55f * detail);
		};
		return {texture(base.r, sample.r, average.r, corrected.r), texture(base.g, sample.g, average.g, corrected.g),
			texture(base.b, sample.b, average.b, corrected.b), sample.a};
	}

public:
	NormalPatch(PatchArea const& area, PatchPixels& pixels, SelectionMask const& selection, PatchOptions const& options)
	: area(area), pixels(pixels), selection(selection), diffusion(std::clamp(options.diffusion, 1, 7)),
	  transparent(options.transparent) {
		// Show the aligned source while dragging a content-aware patch. The
		// guided search runs once, after the user releases the mouse.
		if (options.content_aware) return;
		int width = area.target.w, height = area.target.h;
		step = (std::max(width, height) + grid_limit - 1) / grid_limit;
		columns = (width + step - 1) / step + 2;
		rows = (height + step - 1) / step + 2;
		field.resize(columns * rows);
		for (int row = 0; row < rows; ++row) {
			int y = std::clamp((row - 1) * step + step / 2, -1, height);
			for (int col = 0; col < columns; ++col) {
				int x = std::clamp((col - 1) * step + step / 2, -1, width);
				if (selection.Sample(area.selection.x + x, area.selection.y + y) >= 128) continue;
				auto src = pixels.Sample(area.donor.x + x, area.donor.y + y);
				auto dst = pixels.Sample(area.target.x + x, area.target.y + y);
				float weight = std::min(src.a, dst.a) / 255.f;
				field[row * columns + col] = {(dst.r - src.r) * weight, (dst.g - src.g) * weight,
					(dst.b - src.b) * weight, weight};
			}
		}
		float radius = std::max(1.f, std::min(columns, rows) * diffusion * .06f);
		float decay = std::exp(-1.f / radius);
		for (int i = 0; i < rows; ++i) Propagate(i * columns, 1, columns, decay);
		for (int i = 0; i < columns; ++i) Propagate(i, columns, rows, decay);
	}

	RGBA Sample(int x, int y) {
		auto src = pixels.Sample(area.donor.x + x, area.donor.y + y);
		if (!src.a || field.empty()) return src;
		auto correction = Correction(x, y);
		float strength = diffusion / (7.f * (correction.weight + .15f));
		auto adapt = [&](float channel, float difference) {
			return Byte(channel + std::clamp(difference * strength, -96.f, 96.f));
		};
		RGBA corrected{adapt(src.r, correction.r), adapt(src.g, correction.g), adapt(src.b, correction.b), src.a};
		return transparent ? TransferTexture(x, y, src, corrected) : corrected;
	}
};

RGBA PaintOver(RGBA original, RGBA sample, uint8_t selection, bool preserve_alpha) {
	if (!sample.a || !selection || original == sample || (preserve_alpha && !original.a)) return original;
	uint8_t alpha = original.a;
	if (preserve_alpha) original.a = 255;
	auto result = BlendPixel(original, sample, BlendMode::Normal, selection / 255.f);
	if (preserve_alpha) result.a = alpha;
	return result;
}

bool CanExpand(Document const& doc, RectI layer) {
	int64_t width = std::max(doc.width, layer.Right()) - int64_t(std::min(0, layer.x));
	int64_t height = std::max(doc.height, layer.Bottom()) - int64_t(std::min(0, layer.y));
	return width <= 16384 && height <= 16384 && width * height <= 8192 * 8192;
}

// Build a changed-pixel buffer before touching either the layer or the
// selection. A zero alpha marks a skipped pixel, including transparent donors.
bool RenderPatch(Document const& doc, PatchArea const& area, PatchOptions const& options,
	Bytes& output, bool& expand) {
	auto const& layer = *doc.ActiveLayer();
	auto bounds = LayerBounds(layer);
	auto target = area.target;
	PatchPixels pixels(doc, options.all_layers);
	std::optional<NormalPatch> patch;
	if (!options.content_aware) {
		patch.emplace(area, pixels, doc.selection, options);
		output.resize(size_t(target.w) * target.h * 4);
	}
	bool preserve_alpha = !doc.editing_mask && (layer.lock_transparent ||
		(!options.content_aware && options.transparent && !options.all_layers));
	bool changed = false;
	for (int y = 0; y < target.h; ++y) {
		auto *out = output.data() + size_t(y) * target.w * 4;
		for (int x = 0; x < target.w; ++x, out += 4) {
			int tx = target.x + x, ty = target.y + y;
			auto weight = doc.selection.Sample(area.selection.x + x, area.selection.y + y);
			bool inside = Inside(bounds, tx, ty);
			if (!weight || (!inside && (doc.editing_mask || preserve_alpha))) {
				out[3] = 0;
				continue;
			}
			auto sample = patch ? patch->Sample(x, y) : Read(out);
			auto before = pixels.Active(tx, ty);
			auto after = PaintOver(before, sample, weight, preserve_alpha);
			if (!after.a || before == after) {
				out[3] = 0;
				continue;
			}
			Write(out, after);
			changed = true;
			if (!inside) expand = true;
		}
	}
	return changed && (!expand || CanExpand(doc, bounds));
}

void CommitPatch(Document& doc, PatchArea const& area, Bytes const& output, bool expand, bool destination) {
	auto& layer = *doc.ActiveLayer();
	auto target = area.target;
	Bytes moved;
	if (destination) {
		moved.resize(doc.selection.alpha.size());
		for (int row = 0; row < target.h; ++row) {
			auto *src = doc.selection.alpha.data() + size_t(area.selection.y + row) * doc.width + area.selection.x;
			auto *dst = moved.data() + size_t(target.y + row) * doc.width + target.x;
			std::copy_n(src, target.w, dst);
		}
	}
	if (expand) doc.EnsureLayerCoversCanvas(layer);
	auto bounds = LayerBounds(layer);
	for (int y = target.y; y < target.Bottom(); ++y) {
		auto *p = output.data() + size_t(y - target.y) * target.w * 4;
		for (int x = target.x; x < target.Right(); ++x, p += 4) {
			if (!p[3]) continue;
			auto i = Index(bounds, x, y);
			if (doc.editing_mask) layer.mask[i] = *p;
			else std::copy_n(p, 4, layer.rgba.data() + i * 4);
		}
	}
	if (destination) doc.selection.alpha = std::move(moved);
}

RectI EyeBounds(Document const& doc, RectI area, int pupil_size) {
	if (area.Empty()) return {};
	if (area.w == 1 && area.h == 1) {
		if (!Inside({0, 0, doc.width, doc.height}, area.x, area.y)) return {};
		int base = std::clamp(std::min(doc.width, doc.height) / 16, 12, 256);
		int r = base * (pupil_size + 15) / 65;
		area = {area.x - r, area.y - r, 2 * r + 1, 2 * r + 1};
	}
	return Intersect(Intersect(area, {0, 0, doc.width, doc.height}), LayerBounds(*doc.ActiveLayer()));
}

// Red reflections have a strong excess over *both* other channels. Requiring
// extra evidence for warm tones helps reject the skin around the pupil.
float Redness(RGBA c, int pupil_size) {
	if (!c.a) return 0.f;
	float excess = c.r - std::max(c.g, c.b);
	float threshold = std::max(10.f, c.r * (.44f - pupil_size * .0025f));
	threshold += .25f * std::max(0, c.g - c.b);
	return std::clamp((excess - threshold) / std::max(12.f, threshold * .75f), 0.f, 1.f);
}

// Find a red seed near the pointer or box center, then grow only its
// 8-connected component. Bright catchlights and other nearby eyes stay out.
bool CorrectPupil(Document& doc, RectI area, int pupil_size, int darken_amount) {
	auto box = EyeBounds(doc, area, pupil_size);
	if (box.Empty()) return false;
	auto& layer = *doc.ActiveLayer();
	auto bounds = LayerBounds(layer);
	auto pixel = [&](int x, int y) { return layer.rgba.data() + Index(bounds, x, y) * 4; };
	bool click = area.w == 1 && area.h == 1;
	float cx = area.x + .5f * (area.w - 1), cy = area.y + .5f * (area.h - 1);
	int radius = std::clamp(std::min(box.w, box.h) / 6, 2, 18);
	RectI search = click ? Intersect(box, {area.x - radius, area.y - radius, radius * 2 + 1, radius * 2 + 1}) : box;
	wxPoint seed;
	float best = 0;
	for (int y = search.y; y < search.Bottom(); ++y) {
		for (int x = search.x; x < search.Right(); ++x) {
			auto c = Read(pixel(x, y));
			float redness = Redness(c, pupil_size);
			if (redness < .12f) continue;
			float dx = (x - cx) / search.w, dy = (y - cy) / search.h;
			float score = redness * c.a * doc.selection.Sample(x, y) / (1.f + 16.f * (dx * dx + dy * dy));
			if (score > best) {
				best = score;
				seed = {x, y};
			}
		}
	}
	if (!best) return false;
	if (click) {
		cx = float(seed.x);
		cy = float(seed.y);
	}
	float ratio = .25f + pupil_size * .005f;
	float rx = std::max(1.f, click ? box.w * .5f : area.w * ratio);
	float ry = std::max(1.f, click ? box.h * .5f : area.h * ratio);
	Bytes weights(size_t(box.w) * box.h);
	std::deque<wxPoint> frontier;
	auto visit = [&](int x, int y) {
		if (!Inside(box, x, y)) return;
		auto& mark = weights[Index(box, x, y)];
		if (mark) return;
		mark = 1;
		float dx = (x - cx) / rx, dy = (y - cy) / ry;
		float falloff = std::clamp(5.f * (1.f - dx * dx - dy * dy), 0.f, 1.f);
		float weight = falloff * Redness(Read(pixel(x, y)), pupil_size) * doc.selection.Sample(x, y);
		if (weight < .5f) return;
		mark = uint8_t(1 + Byte(weight * (254.f / 255.f)));
		frontier.emplace_back(x, y);
	};
	visit(seed.x, seed.y);
	while (!frontier.empty()) {
		auto point = frontier.front();
		frontier.pop_front();
		for (int y = point.y - 1; y <= point.y + 1; ++y)
			for (int x = point.x - 1; x <= point.x + 1; ++x) visit(x, y);
	}
	bool changed = false;
	float light = 1.f - darken_amount / 100.f;
	for (int y = box.y; y < box.Bottom(); ++y) {
		for (int x = box.x; x < box.Right(); ++x) {
			auto mark = weights[Index(box, x, y)];
			if (mark < 2) continue;
			auto *p = pixel(x, y);
			float strength = (mark - 1) / 254.f;
			float neutral = (p[0] + 2 * (p[1] + p[2])) * .2f * light;
			for (int channel = 0; channel < 3; ++channel) {
				auto value = Byte(p[channel] + (neutral - p[channel]) * strength);
				if (value != p[channel]) changed = true;
				p[channel] = value;
			}
		}
	}
	return changed;
}

} // namespace

bool ApplyPatch(Document& doc, int dx, int dy, PatchOptions const& options, wxWindow *parent) {
	if (!Editable(doc, false)) return false;
	auto bounds = doc.selection.Bounds();
	if (bounds.Empty()) return false;
	auto offset = ClampOffset(doc, bounds, dx, dy);
	if (!offset.x && !offset.y) return false;
	PatchArea area(bounds, offset, options.destination);
	{
		Bytes output;
		if (options.content_aware) {
			auto *layer = doc.ActiveLayer();
			int history = doc.history_index;
			output = SynthesizePatch(doc, area.target, area.donor, options, parent);
			if (output.empty() || layer != doc.ActiveLayer() || doc.history_index != history) return false;
		}
		bool expand = false;
		if (!RenderPatch(doc, area, options, output, expand)) return false;
		CommitPatch(doc, area, output, expand, options.destination);
	}
	doc.PushHistory(wxTRANSLATE("Patch Tool"));
	return true;
}

bool ApplyRedEye(Document& doc, RectI area, int pupil_size, int darken_amount) {
	if (!Editable(doc, true)) return false;
	if (!CorrectPupil(doc, area, std::clamp(pupil_size, 1, 100), std::clamp(darken_amount, 1, 100))) return false;
	doc.PushHistory(wxTRANSLATE("Red Eye Tool"));
	return true;
}

struct PatchDrag {
	enum class Mode { Outline, Transfer, Pupil };
	Mode mode = Mode::Outline;
	Document const *document = nullptr;
	int layer_id = 0, history = -1;
	bool mask = false;
	PointF start;
	wxPoint offset;
	RectI bounds;
	std::vector<PointF> outline;
	std::optional<PatchPixels> pixels;
	wxBitmap preview;
	wxRect preview_region;
	double preview_zoom = 0;

	bool Current(Document const *doc) const {
		return doc && doc == document && history == doc->history_index && doc->editing_mask == mask &&
			doc->ActiveLayer() && doc->ActiveLayer()->id == layer_id;
	}
};

namespace {

bool SelectOutline(Document& doc, std::vector<PointF> const& points, SelectionOp op, ToolOptionsState const& options) {
	auto& selection = doc.selection;
	if (points.size() < 3) {
		if (op != SelectionOp::Replace || !selection.active) return false;
		doc.Deselect();
		return true;
	}
	SelectionMask result;
	result.width = doc.width;
	result.height = doc.height;
	if (op != SelectionOp::Replace) {
		result.active = selection.active;
		result.alpha = selection.alpha;
	}
	result.SetPolygon(points, op, options.sel_feather, options.sel_antialias);
	if (result.alpha == selection.alpha) return false;
	if (result.active) {
		selection.alpha = std::move(result.alpha);
		selection.active = true;
	}
	else selection.Clear();
	doc.PushHistory("Lasso");
	return true;
}

wxBitmap PatchPreview(Document const& doc, PatchPixels& pixels, PatchArea const& area,
	PatchOptions const& options, wxRect region, double zoom) {
	double scale = std::min({1., zoom, std::sqrt(256000. / region.width / region.height)});
	int width = std::max(1, wxRound(region.width * scale));
	int height = std::max(1, wxRound(region.height * scale));
	wxImage image(width, height, false);
	if (!image.IsOk()) return {};
	image.InitAlpha();
	auto *rgb = image.GetData();
	auto *alpha = image.GetAlpha();
	auto const& layer = *doc.ActiveLayer();
	auto bounds = LayerBounds(layer);
	float opacity = doc.editing_mask ? 1.f : layer.opacity * layer.fill_opacity / 10000.f;
	NormalPatch patch(area, pixels, doc.selection, options);
	for (int row = 0; row < height; ++row) {
		int ty = region.y + int((row + .5) * region.height / height);
		int y = ty - area.target.y;
		for (int col = 0; col < width; ++col, rgb += 3, ++alpha) {
			int tx = region.x + int((col + .5) * region.width / width);
			int x = tx - area.target.x;
			float weight = doc.selection.Sample(area.selection.x + x, area.selection.y + y) / 255.f;
			if (doc.editing_mask && !Inside(bounds, tx, ty)) weight = 0;
			if (!doc.editing_mask && layer.has_mask && layer.mask_enabled && Inside(bounds, tx, ty))
				weight *= layer.mask[Index(bounds, tx, ty)] / 255.f;
			if (!doc.editing_mask && layer.lock_transparent) weight *= pixels.Active(tx, ty).a / 255.f;
			auto color = weight ? patch.Sample(x, y) : RGBA{0, 0, 0, 0};
			rgb[0] = color.r;
			rgb[1] = color.g;
			rgb[2] = color.b;
			*alpha = Byte(color.a * weight * opacity);
		}
	}
	return wxBitmap(image);
}

} // namespace

void PsCanvasPanel::StartPatch(wxMouseEvent& ev) {
	if (patch_.active || HasCapture() || !doc_ || !opts_ || IsQuickMask() || EditingChannel()) return;
	auto const *layer = doc_->ActiveLayer();
	if (!layer || mouse_doc_.x < 0 || mouse_doc_.x >= doc_->width || mouse_doc_.y < 0 || mouse_doc_.y >= doc_->height) return;
	bool red_eye = opts_->active_tool == ToolId::RedEye;
	int x = int(mouse_doc_.x), y = int(mouse_doc_.y);
	bool transfer = !red_eye && drag_selection_op_ == SelectionOp::Replace && doc_->selection.active &&
		doc_->selection.Sample(x, y);
	if ((red_eye || transfer) && !Editable(*doc_, red_eye)) return;
	auto drag = std::make_shared<PatchDrag>();
	drag->document = doc_;
	drag->layer_id = layer->id;
	drag->history = doc_->history_index;
	drag->mask = doc_->editing_mask;
	drag->start = ScreenToDoc(ev.GetPosition());
	if (red_eye) {
		drag->mode = PatchDrag::Mode::Pupil;
		drag->bounds = {x, y, 1, 1};
	}
	else if (transfer) {
		drag->mode = PatchDrag::Mode::Transfer;
		drag->bounds = doc_->selection.Bounds();
		drag->pixels.emplace(*doc_, patch_.options.all_layers);
	}
	else drag->outline.push_back(drag->start);
	patch_.active = std::move(drag);
	CaptureMouse();
}

void PsCanvasPanel::DragPatch(wxMouseEvent& ev) {
	if (!patch_.active) return;
	auto& drag = *patch_.active;
	if (!drag.Current(doc_) || IsQuickMask() || EditingChannel()) {
		EndPatch(true);
		return;
	}
	auto pt = ScreenToDoc(ev.GetPosition());
	pt.x = std::clamp(pt.x, 0.f, float(doc_->width));
	pt.y = std::clamp(pt.y, 0.f, float(doc_->height));
	if (drag.mode == PatchDrag::Mode::Transfer) {
		int dx = wxRound(pt.x - drag.start.x), dy = wxRound(pt.y - drag.start.y);
		if (ev.ShiftDown()) {
			if (std::abs(dx) > std::abs(dy)) dy = 0;
			else dx = 0;
		}
		auto next = ClampOffset(*doc_, drag.bounds, dx, dy);
		if (drag.offset == next) return;
		drag.offset = next;
		drag.preview = wxBitmap();
	}
	else if (drag.mode == PatchDrag::Mode::Pupil) {
		auto start = drag.start;
		if (std::hypot(pt.x - start.x, pt.y - start.y) * zoom_ < FromDIP(3))
			drag.bounds = {int(start.x), int(start.y), 1, 1};
		else {
			int x = int(std::min(start.x, pt.x)), y = int(std::min(start.y, pt.y));
			int right = int(std::ceil(std::max(start.x, pt.x))), bottom = int(std::ceil(std::max(start.y, pt.y)));
			drag.bounds = {x, y, std::max(1, right - x), std::max(1, bottom - y)};
		}
	}
	else {
		auto last = drag.outline.back();
		if (std::hypot(last.x - pt.x, last.y - pt.y) * zoom_ < .75) return;
		drag.outline.push_back(pt);
	}
	Refresh(false);
}

void PsCanvasPanel::EndPatch(bool cancel) {
	if (!patch_.active) return;
	auto drag = std::move(patch_.active);
	if (HasCapture()) ReleaseMouse();
	Refresh(false);
	if (cancel || !opts_ || !drag->Current(doc_) || IsQuickMask() || EditingChannel()) return;
	drag->pixels.reset();
	drag->preview = wxBitmap();
	auto const *layer = doc_->ActiveLayer();
	auto before = LayerBounds(*layer);
	bool outline = drag->mode == PatchDrag::Mode::Outline;
	bool pupil = drag->mode == PatchDrag::Mode::Pupil;
	RectI dirty;
	try {
		if (outline) {
			if (!SelectOutline(*doc_, drag->outline, drag_selection_op_, *opts_)) return;
		}
		else if (pupil) {
			dirty = EyeBounds(*doc_, drag->bounds, patch_.pupil_size);
			if (!ApplyRedEye(*doc_, drag->bounds, patch_.pupil_size, patch_.darken_amount)) return;
		}
		else {
			dirty = PatchArea(drag->bounds, drag->offset, patch_.options.destination).target;
			if (!ApplyPatch(*doc_, drag->offset.x, drag->offset.y, patch_.options, this)) return;
		}
	}
	catch (std::exception const&) {
		wxMessageBox(_("Unable to process this area. Try a smaller selection."),
			pupil ? _("Red Eye Tool") : _("Patch Tool"), wxOK | wxICON_ERROR, this);
		return;
	}
	if (outline || (!pupil && patch_.options.destination)) RebuildSelectionOutline();
	if (!outline) {
		move_bounds_layer_ = -1;
		if (before.w != layer->width || before.h != layer->height ||
			(doc_->editing_mask && layer->adjustment.kind == AdjustmentKind::Gradient)) RebuildComposite();
		else UpdateDirtyComposite(dirty);
	}
	if (cb_.on_document_changed) cb_.on_document_changed();
}

void PsCanvasPanel::PaintPatch(wxDC& dc) {
	if (!patch_.active || !patch_.active->Current(doc_)) return;
	auto& drag = *patch_.active;
	if (drag.mode == PatchDrag::Mode::Transfer) {
		if (!drag.offset.x && !drag.offset.y) return;
		PatchArea area(drag.bounds, drag.offset, patch_.options.destination);
		auto vp = ViewportRect();
		auto a = ScreenToDoc(vp.GetTopLeft()), b = ScreenToDoc(vp.GetBottomRight());
		int x = std::max(area.target.x, int(std::floor(a.x))), y = std::max(area.target.y, int(std::floor(a.y)));
		int right = std::min(area.target.Right(), int(std::ceil(b.x)) + 1);
		int bottom = std::min(area.target.Bottom(), int(std::ceil(b.y)) + 1);
		if (right > x && bottom > y) {
			wxRect region{x, y, right - x, bottom - y};
			if (!drag.preview.IsOk() || region != drag.preview_region || zoom_ != drag.preview_zoom) {
				drag.preview = PatchPreview(*doc_, *drag.pixels, area, patch_.options, region, zoom_);
				drag.preview_region = region;
				drag.preview_zoom = zoom_;
			}
			if (drag.preview.IsOk()) {
				auto start = DocToScreen({float(x), float(y)});
				auto end = DocToScreen({float(right), float(bottom)});
				if (auto gc = std::unique_ptr<wxGraphicsContext>(wxGraphicsContext::CreateFromUnknownDC(dc))) {
					gc->SetInterpolationQuality(wxINTERPOLATION_FAST);
					gc->DrawBitmap(drag.preview, start.x, start.y, end.x - start.x, end.y - start.y);
				}
			}
		}
		PaintMarchingAnts(dc, drag.offset);
		return;
	}
	std::vector<wxPoint> line;
	if (drag.mode == PatchDrag::Mode::Outline) {
		for (auto pt : drag.outline) line.push_back(DocToScreen(pt));
		if (line.size() < 2) return;
	}
	else {
		auto box = drag.bounds;
		if (box.w == 1 && box.h == 1) return;
		auto a = DocToScreen({float(box.x), float(box.y)});
		auto b = DocToScreen({float(box.Right()), float(box.Bottom())});
		line = {a, {b.x, a.y}, b, {a.x, b.y}, a};
	}
	dc.SetPen(*wxBLACK_PEN);
	dc.DrawLines(int(line.size()), line.data());
	dc.SetPen(wxPen(*wxWHITE, 1, wxPENSTYLE_SHORT_DASH));
	dc.DrawLines(int(line.size()), line.data());
}

wxWindow *PsCanvasPanel::BuildPatchOptions(wxWindow *parent) {
	auto *panel = new wxPanel(parent);
	panel->SetBackgroundColour(kOptionsBarBg);
	panel->SetForegroundColour(kTextPrimary);
	panel->SetFont(EditorFont(parent, 11));
	auto *row = new wxBoxSizer(wxHORIZONTAL);
	auto add = [&](wxWindow *control, int gap = 8) {
		row->Add(control, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(gap));
	};
	auto label = [&](wxString const& title) {
		auto *text = new wxStaticText(panel, wxID_ANY, title);
		text->SetForegroundColour(kTextPrimary);
		add(text, 3);
	};
	auto number = [&](wxString const& title, int& value, int low, int high) {
		label(title);
		auto *field = new EditorNumber(panel, low, high, value, wxSize(high == 100 ? 60 : 36, 21), high == 100 ? "%" : "");
		field->SetName(title);
		field->Bind(wxEVT_SPINCTRL, [&value](wxSpinEvent& ev) { value = ev.GetPosition(); });
		add(field, 10);
	};
	if (opts_->active_tool == ToolId::RedEye) {
		number(_("Pupil Size:"), patch_.pupil_size, 1, 100);
		number(_("Darken Amount:"), patch_.darken_amount, 1, 100);
		panel->SetSizerAndFit(row);
		return panel;
	}
	auto check = [&](wxString const& title, bool& value) {
		auto *box = new EditorCheck(panel, wxID_ANY, title);
		box->SetValue(value);
		box->Bind(wxEVT_CHECKBOX, [this, box, &value](wxCommandEvent&) {
			value = box->GetValue();
			SetFocus();
		});
		add(box);
		return box;
	};
	auto& options = patch_.options;
	label(_("Patch:"));
	auto *mode = new EditorChoice(panel, {wxGETTEXT_IN_CONTEXT("image_editor", "Normal"), _("Content-Aware")}, FromDIP(wxSize(118, 21)));
	mode->SetSelection(options.content_aware ? 1 : 0);
	mode->SetName(_("Patch:"));
	mode->Bind(wxEVT_COMBOBOX, [this, mode](wxCommandEvent&) {
		patch_.options.content_aware = mode->GetSelection() == 1;
		SetFocus();
		CallAfter([this] { if (cb_.on_options_changed) cb_.on_options_changed(); });
	});
	add(mode);
	auto *source = new EditorButton(panel, wxID_ANY, _("Source"), ButtonStyle::Tool, wxSize(-1, 21));
	auto *destination = new EditorButton(panel, wxID_ANY, _("Destination"), ButtonStyle::Tool, wxSize(-1, 21));
	auto set_direction = [this, source, destination](bool move_target) {
		patch_.options.destination = move_target;
		source->SetSelected(!move_target);
		destination->SetSelected(move_target);
	};
	set_direction(options.destination);
	source->Bind(wxEVT_BUTTON, [this, set_direction](wxCommandEvent&) { set_direction(false); SetFocus(); });
	destination->Bind(wxEVT_BUTTON, [this, set_direction](wxCommandEvent&) { set_direction(true); SetFocus(); });
	add(source, 1);
	add(destination, 10);
	if (options.content_aware) {
		number(_("Structure:"), options.structure, 1, 7);
		number(_("Color:"), options.color, 0, 10);
	}
	else {
		check(_("Transparent"), options.transparent);
		number(_("Diffusion:"), options.diffusion, 1, 7);
	}
	auto *all_layers = check(_("Sample All Layers"), options.all_layers);
	all_layers->Bind(wxEVT_UPDATE_UI, [this](wxUpdateUIEvent& ev) { ev.Enable(doc_ && !doc_->editing_mask); });
	panel->SetSizerAndFit(row);
	return panel;
}

} // namespace image_editor::ui
