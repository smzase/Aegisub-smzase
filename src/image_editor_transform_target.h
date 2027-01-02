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

#pragma once

#include "image_editor_transform.h"

namespace image_editor {

struct TransformTarget {
	// Source bounds are absolute canvas coordinates. During a selection transform
	// source.mask carries the selection separately from the selected pixels' alpha.
	Layer source;
	Layer background;
	std::vector<int> group_roots;
	std::vector<int> group_layers;
	RectI original_bounds;
	bool selected = false;
	bool mask_only = false;
};

struct LayerMoveTarget {
	std::vector<int> indices;
	RectI bounds;
	int padding = 0;
};

RectI TransformContentBounds(Layer const& layer);
LayerMoveTarget MakeLayerMoveTarget(Document const& doc, std::span<int const> selected_ids);
std::optional<TransformTarget> MakeTransformTarget(Document const& doc, std::span<int const> selected_ids = {});

// Apply display opacity and mask to a disposable preview only. Pass the original
// full-resolution output of RenderTransformed to ApplyTransformTarget.
void PrepareTransformPreview(TransformTarget const& target, TransformedPixels& pixels);

// Populate a layer from full-resolution pixels for an exact composite preview.
// Existing pixel buffers are not required. The destination owns its metadata.
bool PrepareTransformLayer(Layer& layer, TransformTarget const& target, TransformedPixels pixels);
bool ApplyTransformTarget(Document& doc, TransformTarget const& target, TransformedPixels pixels,
	std::string const& copy_name = {});
bool ApplyGroupTransform(Document& doc, TransformTarget const& target, TransformGeometry const& geometry,
	ResampleMethod method, std::function<void()> const& preview = {});

} // namespace image_editor
