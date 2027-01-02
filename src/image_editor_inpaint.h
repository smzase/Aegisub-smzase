// Copyright (c) 2026, Aegisub-smzase contributors
//
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.

#pragma once

#include "image_editor_doc.h"

class wxWindow;

namespace image_editor::ui {

struct PatchOptions;

// Preview and synthesis share the same source semantics. In merged mode
// only tiles touched by the patch and its surrounding ring are rendered.
class PatchPixels {
	static constexpr int side = 128;
	Document const& doc;
	Layer const& layer;
	RectI bounds;
	int columns;
	std::vector<std::vector<uint8_t>> tiles;

public:
	PatchPixels(Document const& document, bool all_layers);
	RGBA Active(int x, int y) const;
	RGBA Sample(int x, int y);
};

bool ContentAwareFill(wxWindow *parent, Document& doc, SelectionMask const& region);
bool DeleteAndFillSelection(wxWindow *parent, Document& doc);
// The two rectangles have the same size and use the original selection
// as their footprint. An empty result means cancellation or no usable donor.
std::vector<uint8_t> SynthesizePatch(Document const& doc, RectI target, RectI donor,
	PatchOptions const& options, wxWindow *parent);

} // namespace image_editor::ui
