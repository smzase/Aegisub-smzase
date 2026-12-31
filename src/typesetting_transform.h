// Copyright (c) 2026, Aegisub contributors
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.

#pragma once

#include "vector2d.h"
#include <array>

namespace typesetting {
using Quad = std::array<Vector2D, 4>;
enum class Mode { Free, Distort, Perspective, Warp };

// A homography followed by a bicubic displacement field. Keeping the two
// separate makes switching to the warp grid a lossless operation.
struct Transform {
	Quad corners; // TL TR BR BL in script coordinates
	std::array<Vector2D, 16> offsets;
	Vector2D scale{100, 100}, skew{0, 0};
	// Presets follow the surface; a manually dragged pivot may be outside it.
	Vector2D anchor{.5f, .5f}, custom_pivot;
	float angle = 0;
	bool warped = false;
	int quality = 1;

	Transform();
	bool Valid() const;
	Vector2D At(Vector2D uv) const;
	Vector2D Pivot() const { return custom_pivot ? custom_pivot : At(anchor); }
	void Translate(Vector2D delta);
	void Rotate(Vector2D pivot, float degrees);
	void Resize(Vector2D pivot, Vector2D factors);
	void Skew(Vector2D pivot, Vector2D degrees);
	void DragSkew(Vector2D pivot, Vector2D edge, Vector2D delta, bool horizontal);
	void Warp(Vector2D uv, Vector2D delta);
	bool operator==(Transform const&) const = default;
};
Vector2D Project(Quad const& quad, Vector2D uv);
Vector2D RotatePoint(Vector2D point, float degrees);
}
