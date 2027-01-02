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

#include "image_editor_doc.h"

namespace image_editor {

struct TransformGeometry {
	// Corners describe the original rectangle's outer edges, not pixel centres.
	std::array<PointF, 4> corners{}; // TL, TR, BR, BL in canvas coordinates
	// Optional interpolating mesh. Split positions include 0 and 1. Points are
	// absolute canvas positions, stored by row. Displacements from the base
	// projection are interpolated by natural cubic splines on both axes.
	std::vector<float> grid_x, grid_y;
	std::vector<PointF> grid;
	// A sharp point breaks tangent continuity in its row and column.
	std::vector<uint8_t> sharp;
};

struct TransformedPixels {
	RectI bounds; // Full-resolution canvas bounds, also for a reduced preview
	int width = 0, height = 0; // Actual pixel dimensions
	std::vector<uint8_t> rgba, mask;
};

// Positive angles rotate clockwise about the centre of the source canvas.
struct CanvasRotation {
	int width, height;
	double cx, cy, c, s;
	CanvasRotation(int w, int h, double radians, bool expand);
	PointF Map(double x, double y) const;
	PointF Inverse(double x, double y) const;
	TransformGeometry Geometry(RectI rect) const;
};

bool IsValidTransform(TransformGeometry const& geometry);
std::vector<uint8_t> RenderOrientedFrame(FrameContent const& frame, RectI image, int width, int height, ResampleMethod method);
PointF MapTransformPoint(TransformGeometry const& geometry, float u, float v);
std::optional<PointF> UnmapTransformPoint(TransformGeometry const& geometry, PointF point);
// Vertical lines first, followed by horizontal lines, including outer edges.
std::vector<std::vector<PointF>> TransformGridLines(TransformGeometry const& geometry, int subdivisions = 32);
void InitTransformGrid(TransformGeometry& geometry, int cols = 3, int rows = 3);
bool SetTransformGrid(TransformGeometry& geometry, std::vector<float> x, std::vector<float> y);
// Pass -1 for an axis to leave its split positions alone.
bool SplitTransformGrid(TransformGeometry& geometry, float u, float v);

// The caller has already extracted the source pixels. Output is straight RGBA
// with an optional independent mask. Zero requests the full-size result.
std::optional<TransformedPixels> RenderTransformed(Layer const& source, TransformGeometry const& geometry,
	ResampleMethod method, int preview_max_side = 0);

} // namespace image_editor
