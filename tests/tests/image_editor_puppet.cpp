// Copyright (c) 2026, Aegisub-smzase contributors
//
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.

#include <main.h>

#include "../../src/image_editor_puppet.h"

#include <algorithm>
#include <limits>

namespace {
using namespace image_editor;

TransformGeometry Rectangle() {
	TransformGeometry base;
	base.corners = {{{0, 0}, {200, 0}, {200, 100}, {0, 100}}};
	return base;
}

void CheckPins(TransformGeometry const& geometry, std::vector<TransformPin> const& pins) {
	ASSERT_TRUE(IsValidTransform(geometry));
	for (auto const& pin : pins) {
		auto p = MapTransformPoint(geometry, pin.uv.x, pin.uv.y);
		EXPECT_NEAR(p.x, pin.position.x, .001);
		EXPECT_NEAR(p.y, pin.position.y, .001);
	}
}

TEST(ImageEditorPuppet, single_pin_translates_and_removing_last_pin_restores_base) {
	auto base = Rectangle();
	auto moved = PinTransform(base, {{{.5f, .5f}, {80, 90}}});
	ASSERT_TRUE(moved);
	EXPECT_TRUE(moved->grid.empty());
	EXPECT_EQ(moved->corners[0].x, -20);
	EXPECT_EQ(moved->corners[0].y, 40);
	EXPECT_EQ(moved->corners[2].x, 180);
	EXPECT_EQ(moved->corners[2].y, 140);
	auto restored = PinTransform(base, {});
	ASSERT_TRUE(restored);
	EXPECT_EQ(restored->corners[0].x, 0);
	EXPECT_EQ(restored->corners[0].y, 0);
}

TEST(ImageEditorPuppet, two_pins_rotate_without_distorting_the_surface) {
	std::vector<TransformPin> pins{{{.25f, .5f}, {50, 50}}, {{.75f, .5f}, {50, 150}}};
	auto rotated = PinTransform(Rectangle(), pins);
	ASSERT_TRUE(rotated);
	CheckPins(*rotated, pins);
	EXPECT_TRUE(rotated->grid.empty());
	EXPECT_EQ(rotated->corners[0].x, 100);
	EXPECT_EQ(rotated->corners[0].y, 0);
	EXPECT_EQ(rotated->corners[2].x, 0);
	EXPECT_EQ(rotated->corners[2].y, 200);
}

TEST(ImageEditorPuppet, interior_pin_deforms_neighbors_and_preserves_fixed_pins) {
	std::vector<TransformPin> pins{
		{{0, 0}, {0, 0}}, {{1, 0}, {200, 0}}, {{0, 1}, {0, 100}}, {{1, 1}, {200, 100}},
		{{.41f, .53f}, {89, 64}}
	};
	auto warped = PinTransform(Rectangle(), pins);
	ASSERT_TRUE(warped);
	CheckPins(*warped, pins);
	auto neighbor = MapTransformPoint(*warped, .42f, .54f);
	EXPECT_GT(neighbor.y, 63);
	auto far = MapTransformPoint(*warped, .98f, .98f);
	EXPECT_NEAR(far.y, 98, .5);
	auto uv = UnmapTransformPoint(*warped, {89, 64});
	ASSERT_TRUE(uv);
	EXPECT_NEAR(uv->x, .41f, .001);
	EXPECT_NEAR(uv->y, .53f, .001);
}

TEST(ImageEditorPuppet, uses_canvas_positions_on_existing_perspective_warp) {
	auto base = Rectangle();
	base.corners[0].x = 15;
	base.corners[1].x = 160;
	InitTransformGrid(base, 2, 2);
	base.grid[4].x += 8;
	base.sharp[4] = 1;
	std::vector<TransformPin> pins{
		{{0, 0}, base.corners[0]}, {{1, 1}, base.corners[2]},
		{{.5f, .5f}, base.grid[4]}, {{.71f, .32f}, MapTransformPoint(base, .71f, .32f)}
	};
	pins.back().position.y += 6;
	auto warped = PinTransform(base, pins);
	ASSERT_TRUE(warped);
	CheckPins(*warped, pins);
	EXPECT_EQ(std::count(warped->sharp.begin(), warped->sharp.end(), 1), 1);
	EXPECT_EQ(base.grid.size(), 9u);
}

TEST(ImageEditorPuppet, neighboring_pin_columns_share_a_knot_without_snapping) {
	std::vector<TransformPin> pins{
		{{.5f, .21f}, {100, 21}}, {{.5008f, .67f}, {118, 71}}, {{.7f, .9f}, {140, 90}}
	};
	auto warped = PinTransform(Rectangle(), pins);
	ASSERT_TRUE(warped);
	CheckPins(*warped, pins);
	pins[1].position = {100, -90};
	EXPECT_FALSE(PinTransform(Rectangle(), pins));
}

TEST(ImageEditorPuppet, twelve_pins_fit_the_mesh_and_invalid_requests_are_rejected) {
	auto base = Rectangle();
	InitTransformGrid(base, 16, 16);
	std::vector<TransformPin> pins;
	for (int i = 0; i < 12; ++i) {
		float u = (i + 1) / 13.f, v = (i * 5 % 12 + 1) / 13.f;
		pins.push_back({{u, v}, MapTransformPoint(base, u, v)});
	}
	pins[4].position.x -= 3;
	auto warped = PinTransform(base, pins);
	ASSERT_TRUE(warped);
	CheckPins(*warped, pins);
	EXPECT_LE(warped->grid_x.size(), 17u);
	EXPECT_LE(warped->grid_y.size(), 17u);
	pins.push_back({{1, 1}, {200, 100}});
	EXPECT_FALSE(PinTransform(base, pins));
	EXPECT_FALSE(PinTransform(base, {{{.2f, .2f}, {10, 20}}, {{.2f, .2f}, {30, 40}}}));
	EXPECT_FALSE(PinTransform(base, {{{.2f, .2f}, {10, 20}}, {{.7f, .6f}, {10, 20}}}));
	EXPECT_FALSE(PinTransform(base, {{{-1, .1f}, {0, 0}}}));
	EXPECT_FALSE(PinTransform(base, {{{.2f, .3f}, {0, std::numeric_limits<float>::infinity()}}}));
	EXPECT_FALSE(PinTransform(TransformGeometry{}, {}));
}

} // namespace
