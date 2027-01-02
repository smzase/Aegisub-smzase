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

#include "image_editor_transform_target.h"

#include <algorithm>
#include <boost/scope_exit.hpp>
#include <cmath>
#include <cstring>

namespace image_editor {
namespace {

bool ValidBounds(RectI rect) {
	return !rect.Empty() && rect.w <= 16384 && rect.h <= 16384 && rect.w * rect.h <= 8192 * 8192 &&
		rect.x >= -1000000 && rect.y >= -1000000 && rect.x <= 1000000 && rect.y <= 1000000;
}

RectI Bounds(Layer const& layer) {
	return {layer.x, layer.y, layer.width, layer.height};
}

RectI Union(RectI a, RectI b) {
	int x = std::min(a.x, b.x), y = std::min(a.y, b.y);
	return {x, y, std::max(a.Right(), b.Right()) - x, std::max(a.Bottom(), b.Bottom()) - y};
}

bool ValidLayer(Layer const& layer) {
	if (!ValidBounds(Bounds(layer))) return false;
	size_t count = static_cast<size_t>(layer.width) * layer.height;
	return layer.rgba.size() == count * 4 && (!layer.has_mask || layer.mask.size() == count);
}

bool CanTransform(Layer const& layer, bool selected, bool mask_only) {
	if (layer.IsLockedForMove(mask_only) || (mask_only && !layer.has_mask)) return false;
	return selected ? !layer.IsLockedForErase(mask_only) : !layer.IsLockedForPaint(mask_only);
}

bool ValidSelection(Document const& doc) {
	return doc.selection.width == doc.width && doc.selection.height == doc.height &&
		doc.selection.alpha.size() == static_cast<size_t>(doc.width) * doc.height;
}

uint8_t Multiply(uint8_t a, uint8_t b) {
	return static_cast<uint8_t>((a * b + 127) / 255);
}

// Scan only the transparent margins on dense layers. Coordinates at the API
// boundary are absolute, even for layers extending beyond the canvas.
template<class HasContent>
RectI FindBounds(Layer const& layer, HasContent has_content) {
	int left = layer.width, top = layer.height, right = 0, bottom = 0;
	for (int y = 0; y < layer.height; ++y) {
		size_t row = static_cast<size_t>(y) * layer.width;
		int x = 0;
		while (x < layer.width && !has_content(row + x, layer.x + x, layer.y + y)) ++x;
		if (x == layer.width) continue;
		left = std::min(left, x);
		top = std::min(top, y);
		bottom = y + 1;
		int end = layer.width;
		while (end > right && !has_content(row + end - 1, layer.x + end - 1, layer.y + y)) --end;
		right = std::max(right, end);
	}
	if (top >= bottom) return {};
	return {layer.x + left, layer.y + top, right - left, bottom - top};
}

// Lift a floating selection without changing the live layer. The source alpha
// contains the selected fraction. Its independent mask retains the marquee,
// including fully selected transparent holes and feathered edges.
void LiftPixels(TransformTarget& target, Layer const& layer, SelectionMask const& selection) {
	auto& src = target.source;
	auto& back = target.background;
	if (target.selected || target.mask_only) back = layer;
	src.has_mask = target.selected || (!target.mask_only && layer.has_mask);
	src.mask_enabled = !target.selected && layer.mask_enabled;
	size_t count = static_cast<size_t>(src.width) * src.height;
	src.rgba.resize(count * 4);
	if (src.has_mask) src.mask.resize(count);
	for (int y = 0; y < src.height; ++y) {
		size_t in = static_cast<size_t>(src.y + y - layer.y) * layer.width + (src.x - layer.x);
		size_t out = static_cast<size_t>(y) * src.width;
		if (!target.mask_only)
			std::memcpy(src.rgba.data() + out * 4, layer.rgba.data() + in * 4, src.width * 4);
		if (!target.selected && !target.mask_only) {
			if (src.has_mask) std::memcpy(src.mask.data() + out, layer.mask.data() + in, src.width);
			continue;
		}
		for (int x = 0; x < src.width; ++x, ++in, ++out) {
			uint8_t coverage = selection.Sample(src.x + x, src.y + y);
			if (target.selected) src.mask[out] = coverage;
			if (target.mask_only) {
				std::fill_n(src.rgba.data() + out * 4, 3, layer.mask[in]);
				src.rgba[out * 4 + 3] = coverage;
				back.mask[in] -= Multiply(layer.mask[in], coverage);
			}
			else {
				auto& alpha = src.rgba[out * 4 + 3];
				alpha = Multiply(alpha, coverage);
				back.rgba[in * 4 + 3] -= alpha;
			}
		}
	}
}

// A moved selection can extend beyond the old layer. Preserve all unselected
// pixels, including those outside the canvas. An attached layer mask stays put.
void PastePixels(Layer const& back, bool mask_only, TransformedPixels& pixels, bool restore) {
	RectI dest = Union(Bounds(back), pixels.bounds);
	size_t count = static_cast<size_t>(dest.w) * dest.h;
	std::vector<uint8_t> rgba, mask;
	if (dest.w == back.width && dest.h == back.height) {
		rgba = back.rgba;
		if (back.has_mask) mask = back.mask;
	}
	else {
		rgba.resize(count * 4);
		if (back.has_mask) mask.resize(count, mask_only ? 0 : 255);
		for (int y = 0; y < back.height; ++y) {
			size_t in = static_cast<size_t>(y) * back.width;
			size_t out = static_cast<size_t>(back.y - dest.y + y) * dest.w + (back.x - dest.x);
			std::memcpy(rgba.data() + out * 4, back.rgba.data() + in * 4, back.width * 4);
			if (back.has_mask) std::memcpy(mask.data() + out, back.mask.data() + in, back.width);
		}
	}
	for (int y = 0; y < pixels.height; ++y) {
		size_t in = static_cast<size_t>(y) * pixels.width;
		size_t out = static_cast<size_t>(pixels.bounds.y - dest.y + y) * dest.w + (pixels.bounds.x - dest.x);
		for (int x = 0; x < pixels.width; ++x, ++in, ++out) {
			auto const *src = pixels.rgba.data() + in * 4;
			if (!src[3]) continue;
			if (mask_only) {
				if (restore) mask[out] += Multiply(src[0], src[3]);
				else mask[out] = static_cast<uint8_t>((mask[out] * (255 - src[3]) + src[0] * src[3] + 127) / 255);
				continue;
			}
			auto *dst = rgba.data() + out * 4;
			if (restore) {
				// Rejoining a feathered cut in place restores the original alpha.
				dst[3] += src[3];
				continue;
			}
			if (src[3] == 255 || !dst[3]) {
				std::memcpy(dst, src, 4);
				continue;
			}
			auto blended = BlendPixel({dst[0], dst[1], dst[2], dst[3]}, {src[0], src[1], src[2], src[3]},
				BlendMode::Normal, 1.f);
			dst[0] = blended.r;
			dst[1] = blended.g;
			dst[2] = blended.b;
			dst[3] = blended.a;
		}
	}
	pixels.bounds = dest;
	pixels.width = dest.w;
	pixels.height = dest.h;
	pixels.rgba = std::move(rgba);
	pixels.mask = std::move(mask);
}

void PlaceSelection(SelectionMask& selection, RectI bounds, std::vector<uint8_t> const& mask) {
	int left = std::max(0, bounds.x);
	int right = std::min(selection.width, bounds.Right());
	std::fill(selection.alpha.begin(), selection.alpha.end(), uint8_t{0});
	if (left < right) {
		for (int y = std::max(0, bounds.y); y < std::min(selection.height, bounds.Bottom()); ++y) {
			size_t src = static_cast<size_t>(y - bounds.y) * bounds.w + (left - bounds.x);
			size_t dst = static_cast<size_t>(y) * selection.width + left;
			std::memcpy(selection.alpha.data() + dst, mask.data() + src, right - left);
		}
	}
	selection.UpdateActiveFlag();
}

bool ValidOutput(TransformTarget const& target, TransformedPixels const& pixels) {
	if (!ValidLayer(target.source) || (target.selected && !target.source.has_mask)) return false;
	if (!ValidBounds(pixels.bounds) || pixels.width != pixels.bounds.w || pixels.height != pixels.bounds.h)
		return false;
	size_t count = static_cast<size_t>(pixels.width) * pixels.height;
	if (pixels.rgba.size() != count * 4 || pixels.mask.size() != (target.source.has_mask ? count : 0))
		return false;
	if (!target.selected && !target.mask_only) return true;
	return ValidLayer(target.background) && (!target.mask_only || target.background.has_mask) &&
		ValidBounds(Union(Bounds(target.background), pixels.bounds));
}

bool SamePixels(Layer const& source, TransformedPixels const& pixels) {
	return source.width == pixels.width && source.height == pixels.height &&
		source.rgba == pixels.rgba && source.mask == pixels.mask;
}

void SetLayerPixels(Layer& layer, TransformedPixels& pixels) {
	layer.x = pixels.bounds.x;
	layer.y = pixels.bounds.y;
	layer.width = pixels.width;
	layer.height = pixels.height;
	layer.rgba = std::move(pixels.rgba);
	layer.mask = std::move(pixels.mask);
	layer.has_mask = !layer.mask.empty();
}

void AssignPixels(Layer& layer, TransformTarget const& target, TransformedPixels& pixels, bool restore) {
	if (target.selected || target.mask_only) PastePixels(target.background, target.mask_only, pixels, restore);
	SetLayerPixels(layer, pixels);
}

} // namespace

RectI TransformContentBounds(Layer const& layer) {
	if (!ValidLayer(layer)) return {};
	return FindBounds(layer, [&](size_t i, int, int) { return layer.rgba[i * 4 + 3] != 0; });
}

namespace {

RectI WholeBounds(Layer const& layer) {
	auto box = TransformContentBounds(layer);
	if (!layer.has_mask) return box;
	// White is the default mask when expanding a layer. Keep masked transparent
	// padding so future strokes will still respect the painted mask.
	auto painted = FindBounds(layer, [&](size_t i, int, int) { return layer.mask[i] != 255; });
	if (painted.Empty()) return box;
	return box.Empty() ? painted : Union(box, painted);
}

RectI GroupContentBounds(Layer const& layer) {
	if (!layer.IsParametric()) return WholeBounds(layer);
	// A global adjustment acts on the entire stack. Only a painted mask has
	// local geometry to transform. A fill also has coverage of its own.
	if (!layer.has_mask || !layer.mask_enabled) return layer.IsFill() ? Bounds(layer) : RectI{};
	if (layer.IsAdjustment() && std::all_of(layer.mask.begin(), layer.mask.end(), [](uint8_t a) { return a == 255; }))
		return {};
	return FindBounds(layer, [&](size_t i, int, int) { return layer.mask[i] != 0; });
}

bool LockedParent(Document const& doc, bool transform) {
	int parent = doc.ActiveLayer()->parent_group_id;
	for (int i = doc.active_layer + 1; parent && i < int(doc.layers.size()); ++i) {
		auto const& layer = doc.layers[i];
		if (layer.id != parent) continue;
		if (layer.lock_all || layer.lock_position || (transform && layer.lock_pixels)) return true;
		parent = layer.parent_group_id;
	}
	return parent != 0;
}

bool GroupMembers(Document const& doc, std::span<int const> indices, std::vector<int>& ids, RectI& box) {
	if (doc.selection.active || indices.empty() || LockedParent(doc, true)) return false;
	for (int i : indices) {
		auto const& layer = doc.layers[i];
		if (layer.lock_position || layer.lock_pixels || layer.lock_all || layer.is_reference) return false;
		if (layer.is_group) continue;
		if (!ValidLayer(layer)) return false;
		auto content = GroupContentBounds(layer);
		if (content.Empty()) continue;
		ids.push_back(layer.id);
		box = box.Empty() ? content : Union(box, content);
	}
	return ValidBounds(box);
}

std::optional<TransformTarget> GroupTarget(Document const& doc, std::span<int const> selected_ids) {
	TransformTarget target;
	RectI box;
	auto indices = doc.LayerSelectionIndices(selected_ids);
	if (!GroupMembers(doc, indices, target.group_layers, box)) return std::nullopt;
	target.group_roots.assign(selected_ids.begin(), selected_ids.end());
	if (target.group_roots.empty()) target.group_roots.push_back(doc.ActiveLayer()->id);
	// A temporary document allows an off-canvas folder to be previewed without
	// baking unrelated layers or clipping at the document edges.
	Document stack;
	stack.width = box.w;
	stack.height = box.h;
	for (int i : indices) {
		if (!doc.IsLayerVisibleInHierarchy(i) || doc.layers[i].is_group) continue;
		auto& copy = stack.layers.emplace_back(doc.layers[i]);
		copy.parent_group_id = 0;
		copy.x -= box.x;
		copy.y -= box.y;
	}
	target.original_bounds = box;
	auto& src = target.source;
	src.id = doc.ActiveLayer()->id;
	src.x = box.x;
	src.y = box.y;
	src.width = box.w;
	src.height = box.h;
	src.rgba = stack.Composite();
	if (TransformContentBounds(src).Empty()) return std::nullopt;
	return target;
}

Layer PadToGroup(Layer const& layer, RectI box) {
	Layer source;
	source.width = box.w;
	source.height = box.h;
	source.rgba.resize(static_cast<size_t>(box.w) * box.h * 4);
	// For a parametric layer the mask alone represents its coverage. Request
	// edge antialiasing on the mask, even for a previously unmasked fill.
	source.has_mask = layer.has_mask || layer.IsParametric();
	source.mask_enabled = !layer.IsParametric();
	if (source.has_mask) source.mask.resize(static_cast<size_t>(box.w) * box.h, layer.IsParametric() ? 0 : 255);
	int x = std::max(layer.x, box.x);
	int width = std::min(layer.x + layer.width, box.Right()) - x;
	if (width <= 0) return source;
	for (int y = std::max(layer.y, box.y); y < std::min(layer.y + layer.height, box.Bottom()); ++y) {
		size_t in = static_cast<size_t>(y - layer.y) * layer.width + (x - layer.x);
		size_t out = static_cast<size_t>(y - box.y) * box.w + (x - box.x);
		if (!layer.IsParametric()) std::memcpy(source.rgba.data() + out * 4, layer.rgba.data() + in * 4, width * 4);
		if (layer.has_mask) std::memcpy(source.mask.data() + out, layer.mask.data() + in, width);
		else if (layer.IsParametric()) std::fill_n(source.mask.data() + out, width, uint8_t{255});
	}
	return source;
}

// Keep the generator and its cached colour field fixed in document space.
// An empty RGBA buffer signals that the existing cache already fits.
bool PlaceParametricMask(Layer const& layer, TransformedPixels& pixels, RectI canvas) {
	auto dest = Union(Bounds(layer), pixels.bounds);
	if (!ValidBounds(Union(dest, canvas))) return false;
	size_t count = static_cast<size_t>(dest.w) * dest.h;
	std::vector<uint8_t> mask(count);
	for (int y = 0; y < pixels.bounds.h; ++y) {
		size_t in = static_cast<size_t>(y) * pixels.bounds.w;
		size_t out = static_cast<size_t>(pixels.bounds.y - dest.y + y) * dest.w + (pixels.bounds.x - dest.x);
		if (pixels.mask.empty()) std::fill_n(mask.data() + out, pixels.bounds.w, uint8_t{255});
		else std::memcpy(mask.data() + out, pixels.mask.data() + in, pixels.bounds.w);
	}
	pixels.mask = std::move(mask);
	pixels.rgba.clear();
	if (dest.w != layer.width || dest.h != layer.height) {
		pixels.rgba.resize(count * 4);
		for (int y = 0; y < layer.height; ++y) {
			size_t in = static_cast<size_t>(y) * layer.width;
			size_t out = static_cast<size_t>(layer.y - dest.y + y) * dest.w + (layer.x - dest.x);
			std::memcpy(pixels.rgba.data() + out * 4, layer.rgba.data() + in * 4, layer.width * 4);
		}
	}
	pixels.bounds = dest;
	pixels.width = dest.w;
	pixels.height = dest.h;
	return true;
}

} // namespace

LayerMoveTarget MakeLayerMoveTarget(Document const& doc, std::span<int const> selected_ids) {
	LayerMoveTarget target;
	if (!doc.ActiveLayer() || LockedParent(doc, false)) return target;
	bool multiple = doc.ActiveLayer()->is_group || selected_ids.size() > 1;
	for (int i : doc.LayerSelectionIndices(selected_ids)) {
		auto const& layer = doc.layers[i];
		if (layer.lock_all || layer.lock_position || layer.is_reference) return {};
		if (layer.is_group || layer.IsEmpty()) continue;
		// A global adjustment has no position. A localized adjustment follows
		// the folder through its mask, even when the folder is collapsed.
		RectI content;
		if (!ValidLayer(layer)) content = Bounds(layer);
		else if (multiple || layer.IsParametric()) content = GroupContentBounds(layer);
		else content = TransformContentBounds(layer);
		if (layer.IsAdjustment() && content.Empty()) continue;
		target.indices.push_back(i);
		if (content.Empty()) continue;
		target.bounds = target.bounds.Empty() ? content : Union(target.bounds, content);
		target.padding = std::max(target.padding, layer.effects.Padding());
	}
	return target;
}

std::optional<TransformTarget> MakeTransformTarget(Document const& doc, std::span<int const> selected_ids) {
	auto const *layer = doc.ActiveLayer();
	if (!layer || (!selected_ids.empty() && std::find(selected_ids.begin(), selected_ids.end(), layer->id) == selected_ids.end()))
		return std::nullopt;
	if (layer->is_group || selected_ids.size() > 1) return GroupTarget(doc, selected_ids);
	if (LockedParent(doc, true)) return std::nullopt;
	bool selected = doc.selection.active;
	bool mask_only = doc.editing_mask && layer->has_mask;
	if (!ValidLayer(*layer) || !CanTransform(*layer, selected, mask_only) ||
		!doc.IsLayerVisibleInHierarchy(doc.active_layer)) return std::nullopt;
	if (selected && !ValidSelection(doc)) return std::nullopt;

	RectI box;
	if (mask_only) {
		box = FindBounds(*layer, [&](size_t i, int x, int y) {
			return selected ? doc.selection.Sample(x, y) > 0 : layer->mask[i] > 0;
		});
	}
	else if (selected) {
		box = FindBounds(*layer, [&](size_t i, int x, int y) {
			return Multiply(layer->rgba[i * 4 + 3], doc.selection.Sample(x, y)) > 0;
		});
	}
	else box = WholeBounds(*layer);
	if (box.Empty() || (!mask_only && layer->has_mask && TransformContentBounds(*layer).Empty()))
		return std::nullopt;
	TransformTarget target;
	target.original_bounds = Bounds(*layer);
	target.selected = selected;
	target.mask_only = mask_only;
	target.source.id = layer->id;
	target.source.x = box.x;
	target.source.y = box.y;
	target.source.width = box.w;
	target.source.height = box.h;
	target.source.opacity = layer->opacity;
	target.source.fill_opacity = layer->fill_opacity;
	target.source.clipped = layer->clipped;
	LiftPixels(target, *layer, doc.selection);
	return target;
}

void PrepareTransformPreview(TransformTarget const& target, TransformedPixels& pixels) {
	auto const& src = target.source;
	auto const& back = target.background;
	int opacity = src.opacity * src.fill_opacity;
	bool linked_mask = !target.selected && src.has_mask && src.mask_enabled;
	bool fixed_mask = back.has_mask && back.mask_enabled;
	if (opacity == 10000 && !linked_mask && !fixed_mask && !target.mask_only) return;
	if (!ValidBounds(pixels.bounds) || pixels.width < 1 || pixels.width > pixels.bounds.w ||
		pixels.height < 1 || pixels.height > pixels.bounds.h) return;
	size_t count = static_cast<size_t>(pixels.width) * pixels.height;
	if (pixels.rgba.size() != count * 4 || (linked_mask && pixels.mask.size() != count)) return;
	for (int y = 0; y < pixels.height; ++y) {
		int ly = pixels.bounds.y - back.y + (2 * y + 1) * pixels.bounds.h / (2 * pixels.height);
		for (int x = 0; x < pixels.width; ++x) {
			size_t i = static_cast<size_t>(y) * pixels.width + x;
			auto *p = pixels.rgba.data() + i * 4;
			if (!p[3]) continue;
			if (linked_mask) p[3] = Multiply(p[3], pixels.mask[i]);
			if (fixed_mask || target.mask_only) {
				int lx = pixels.bounds.x - back.x + (2 * x + 1) * pixels.bounds.w / (2 * pixels.width);
				bool inside = lx >= 0 && lx < back.width && ly >= 0 && ly < back.height;
				if (inside && target.mask_only && fixed_mask) {
					size_t index = static_cast<size_t>(ly) * back.width + lx;
					auto const *original = back.rgba.data() + index * 4;
					p[3] = Multiply(Multiply(p[0], p[3]), original[3]);
					std::memcpy(p, original, 3);
				}
				else if (target.mask_only) p[3] = 0;
				else if (inside) p[3] = Multiply(p[3], back.mask[static_cast<size_t>(ly) * back.width + lx]);
			}
			p[3] = static_cast<uint8_t>((p[3] * opacity + 5000) / 10000);
		}
	}
}

bool PrepareTransformLayer(Layer& layer, TransformTarget const& target, TransformedPixels pixels) {
	if (!ValidOutput(target, pixels)) return false;
	layer.clipped = target.source.clipped;
	if (target.mask_only) layer.adjustment = target.background.adjustment;
	bool restore = (target.selected || target.mask_only) && target.source.x == pixels.bounds.x &&
		target.source.y == pixels.bounds.y && SamePixels(target.source, pixels);
	AssignPixels(layer, target, pixels, restore);
	return true;
}

bool ApplyGroupTransform(Document& doc, TransformTarget const& target, TransformGeometry const& geometry,
	ResampleMethod method, std::function<void()> const& preview) {
	if (target.group_layers.empty() || !IsValidTransform(geometry)) return false;
	if (!doc.ActiveLayer() || doc.ActiveLayer()->id != target.source.id) return false;
	auto indices = doc.LayerSelectionIndices(target.group_roots);
	RectI box;
	std::vector<int> ids;
	if (!GroupMembers(doc, indices, ids, box) || ids != target.group_layers || box.x != target.source.x ||
		box.y != target.source.y || box.w != target.source.width || box.h != target.source.height) return false;
	std::vector<Layer *> children;
	for (int i : indices) {
		if (children.size() < ids.size() && doc.layers[i].id == ids[children.size()])
			children.push_back(&doc.layers[i]);
	}
	auto const& q = geometry.corners;
	int dx = static_cast<int>(std::round(q[0].x)) - box.x;
	int dy = static_cast<int>(std::round(q[0].y)) - box.y;
	bool move = geometry.grid.empty() && q[0].x == box.x + dx && q[0].y == box.y + dy &&
		q[1].x == box.Right() + dx && q[1].y == q[0].y && q[2].x == q[1].x &&
		q[2].y == box.Bottom() + dy && q[3].x == q[0].x && q[3].y == q[2].y;
	RectI canvas{0, 0, doc.width, doc.height};
	if (move && !dx && !dy) {
		if (preview) preview();
		return true;
	}
	// Publish only after every visible and hidden descendant has succeeded.
	std::vector<TransformedPixels> outputs(children.size());
	for (size_t i = 0; i < children.size(); ++i) {
		auto const& child = *children[i];
		auto& out = outputs[i];
		if (move && !child.IsParametric()) {
			out.bounds = {child.x + dx, child.y + dy, child.width, child.height};
		}
		else if (move) {
			// Move only the original mask's coverage. Including transparent
			// padding here would enlarge the layer on every arrow-key nudge.
			auto region = GroupContentBounds(child);
			out.bounds = {region.x + dx, region.y + dy, region.w, region.h};
			if (child.has_mask) {
				out.mask.resize(static_cast<size_t>(region.w) * region.h);
				for (int y = 0; y < region.h; ++y) {
					size_t offset = static_cast<size_t>(region.y - child.y + y) * child.width + (region.x - child.x);
					std::memcpy(out.mask.data() + y * region.w, child.mask.data() + offset, region.w);
				}
			}
		}
		else {
			auto pixels = RenderTransformed(PadToGroup(child, box), geometry, method);
			if (!pixels) return false;
			out = std::move(*pixels);
		}
		if (!ValidBounds(Union(canvas, out.bounds))) return false;
		if (child.IsParametric() && !PlaceParametricMask(child, out, canvas)) return false;
		if (child.IsFill() && (!out.rgba.empty() || (preview && child.adjustment.kind == AdjustmentKind::Gradient))) {
			Layer fill;
			fill.adjustment = child.adjustment;
			fill.mask_enabled = child.mask_enabled;
			SetLayerPixels(fill, out);
			doc.UpdateFillLayer(fill);
			out.rgba = std::move(fill.rgba);
			out.mask = std::move(fill.mask);
		}
	}
	// Swapping lets the idle preview use real stacking order, clipping, masks
	// and effects, then restore every original buffer without copying it.
	auto exchange = [&] {
		for (size_t i = 0; i < children.size(); ++i) {
			auto& layer = *children[i];
			auto& out = outputs[i];
			std::swap(layer.x, out.bounds.x);
			std::swap(layer.y, out.bounds.y);
			if (move && !layer.IsParametric()) continue;
			std::swap(layer.width, out.bounds.w);
			std::swap(layer.height, out.bounds.h);
			if (!out.rgba.empty()) layer.rgba.swap(out.rgba);
			layer.mask.swap(out.mask);
			layer.has_mask = !layer.mask.empty();
		}
	};
	exchange();
	if (preview) {
		BOOST_SCOPE_EXIT_ALL(&) { exchange(); };
		preview();
		return true;
	}
	doc.editing_mask = false;
	doc.PushHistory("Free Transform");
	return true;
}

bool ApplyTransformTarget(Document& doc, TransformTarget const& target, TransformedPixels pixels,
	std::string const& copy_name) {
	auto const& source = target.source;
	auto it = std::find_if(doc.layers.begin(), doc.layers.end(),
		[&](Layer const& layer) { return layer.id == source.id; });
	if (it == doc.layers.end() || !CanTransform(*it, target.selected, target.mask_only) || !ValidLayer(*it))
		return false;
	auto original = target.original_bounds;
	if (it->x != original.x || it->y != original.y || it->width != original.w || it->height != original.h)
		return false;
	if (target.selected != doc.selection.active || (target.selected && !ValidSelection(doc))) return false;
	if (!ValidOutput(target, pixels)) return false;
	bool partial = target.selected || target.mask_only;
	if (it->has_mask != (partial ? target.background.has_mask : source.has_mask)) return false;
	RectI result = partial ? Union(Bounds(target.background), pixels.bounds) : pixels.bounds;
	// Painting after the transform may expand the layer to cover the canvas.
	if (!ValidBounds(Union(result, {0, 0, doc.width, doc.height}))) return false;
	if (!copy_name.empty()) {
		if (target.mask_only) return false;
		Layer copy;
		if (target.selected) {
			PlaceSelection(doc.selection, pixels.bounds, pixels.mask);
			pixels.mask.clear();
		}
		else {
			copy.mask_enabled = it->mask_enabled;
			copy.effects = it->effects;
			copy.text_meta = it->text_meta;
			copy.blend_mode = it->blend_mode;
			copy.opacity = it->opacity;
			copy.fill_opacity = it->fill_opacity;
			copy.lock_transparent = it->lock_transparent;
			copy.clipped = it->clipped;
		}
		copy.id = doc.next_layer_id++;
		copy.parent_group_id = it->parent_group_id;
		copy.name = copy_name;
		SetLayerPixels(copy, pixels);
		int index = static_cast<int>(it - doc.layers.begin()) + 1;
		doc.layers.insert(it + 1, std::move(copy));
		doc.active_layer = index;
		doc.editing_mask = false;
		doc.PushHistory("Free Transform Copy");
		return true;
	}
	bool translated = SamePixels(source, pixels);
	int dx = pixels.bounds.x - source.x, dy = pixels.bounds.y - source.y;
	if (translated && dx == 0 && dy == 0) return true;
	// Keep the original padding for translations. Editable text in particular
	// relies on the entire rasterized layer retaining its exact dimensions.
	RectI moved{it->x + dx, it->y + dy, it->width, it->height};
	if (translated && !partial && ValidBounds(Union(moved, {0, 0, doc.width, doc.height}))) {
		it->x = moved.x;
		it->y = moved.y;
	}
	else {
		RectI selection_bounds = pixels.bounds;
		std::vector<uint8_t> selection;
		if (target.selected) selection = std::move(pixels.mask);
		AssignPixels(*it, target, pixels, false);
		if (target.selected) PlaceSelection(doc.selection, selection_bounds, selection);
	}
	doc.active_layer = static_cast<int>(it - doc.layers.begin());
	doc.editing_mask = target.mask_only;
	doc.PushHistory("Free Transform");
	return true;
}

} // namespace image_editor
