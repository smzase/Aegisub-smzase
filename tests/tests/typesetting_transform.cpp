// Copyright (c) 2026, Aegisub contributors
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.

#include <main.h>

#include "../../src/typesetting_perspective.h"
#include "../../src/typesetting_transform.h"

namespace {
using namespace typesetting;

Transform rectangle() {
	Transform t;
	t.corners = {Vector2D(100, 100), {220, 100}, {220, 180}, {100, 180}};
	return t;
}

void near(Vector2D a, Vector2D b) {
	EXPECT_NEAR(a.X(), b.X(), .002);
	EXPECT_NEAR(a.Y(), b.Y(), .002);
}

TEST(FreeTransform, reference_point_and_clockwise_rotation) {
	auto t = rectangle();
	auto pivot = t.At({.5f, .5f});
	t.Rotate(pivot, 90);
	near(t.corners[0], {200, 80});
	t.Resize(pivot, {2, 1});
	near(t.corners[0], {200, 20});
	near(t.At({.5f, .5f}), pivot);
	t.Rotate(pivot, -90);
	near(t.corners[0], {40, 100});
}

TEST(FreeTransform, movable_pivot_outside_the_box) {
	auto t = rectangle();
	t.custom_pivot = {240, 200};
	EXPECT_EQ(t.corners, rectangle().corners);
	t.Rotate(t.Pivot(), 90);
	near(t.corners[0], {340, 60});
	t.Skew(t.Pivot(), {15, 10});
	near(t.Pivot(), {240, 200});
	t.Translate({10, -20});
	near(t.Pivot(), {250, 180});
	t.Resize({150, 100}, {2, 2});
	near(t.Pivot(), {350, 260});
	t.custom_pivot = {};
	t.anchor = {1, 0};
	near(t.Pivot(), t.corners[1]);
}

TEST(FreeTransform, side_skew_follows_rotated_axes_and_existing_shears) {
	for (auto uv : {Vector2D(.5f, 0), Vector2D(1, .5f), Vector2D(.5f, 1), Vector2D(0, .5f)}) {
		auto t = rectangle();
		auto pivot = t.custom_pivot = {125, 160};
		t.Skew(pivot, {12, -20});
		t.Rotate(pivot, 32);
		auto edge = t.At(uv);
		bool horizontal = uv.X() == .5f;
		t.DragSkew(pivot, edge, RotatePoint({6, 8}, 32), horizontal);
		EXPECT_TRUE(t.Valid());
		near(t.Pivot(), pivot);
		near(t.At(uv) - edge, RotatePoint(horizontal ? Vector2D(6, 0) : Vector2D(0, 8), 32));
	}
}

TEST(FreeTransform, replace_skew_and_reject_collapse) {
	auto t = rectangle();
	Vector2D pivot(100, 100);
	t.Skew(pivot, {45, 0});
	near(t.corners[3], {180, 180});
	auto previous = t;
	t.Skew(pivot, {45, 45});
	EXPECT_TRUE(t == previous);
	t.Skew(pivot, {0, 0});
	near(t.corners[3], rectangle().corners[3]);
	t.Resize(pivot, {-1, 1});
	EXPECT_TRUE(t.Valid());
	t.Resize(pivot, {0, 1});
	EXPECT_FALSE(t.Valid());
}

TEST(FreeTransform, perspective_and_crossed_edges) {
	auto t = rectangle();
	t.corners[0] = {120, 100};
	t.corners[1] = {200, 100};
	EXPECT_TRUE(t.Valid());
	near(t.At({.5f, .5f}), {160, 132});
	near(t.At({1, 1}), t.corners[2]);
	std::swap(t.corners[0], t.corners[1]);
	EXPECT_FALSE(t.Valid());
}

TEST(FreeTransform, ass_tags_reproduce_target_quad) {
	// Nonzero drawing origin, perspective, mirrored orientation, text alignment.
	Vector2D first(-20, 12), second(100, 92), screen(2, 2);
	for (int alignment : {1, 5, 7, 9}) for (float mirror : {-1.f, 1.f}) {
		auto t = rectangle();
		t.corners[0] = {109, 98};
		t.Rotate({160, 140}, 25);
		t.Resize({160, 140}, {mirror, 1});
		auto tags = SolvePerspective(t.corners.data(), alignment, first, second, screen, {131, 145});
		ASSERT_TRUE(tags.ok);
		Quad result;
		PerspectiveQuad(tags, alignment, first, second, screen, result.data());
		for (int i = 0; i < 4; ++i) near(result[i], t.corners[i]);
	}
}

TEST(FreeTransform, bicubic_drag_pins_boundaries_and_follows_resize) {
	auto t = rectangle();
	Vector2D uv(.37f, .61f), delta(7, -12);
	auto start = t.At(uv);
	t.Warp(uv, delta);
	near(t.At(uv), start + delta);
	near(t.At({.5f, 0}), {160, 100});
	near(t.At({1, .5f}), {220, 140});
	t.Resize(start, {2, .5f});
	near(t.At(uv), start + delta * Vector2D(2, .5f));
}
}
