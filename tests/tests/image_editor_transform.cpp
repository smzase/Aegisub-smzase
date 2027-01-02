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

#include <main.h>

#include "../../src/image_editor_transform.h"

#include <limits>

namespace {
using namespace image_editor;

TransformGeometry Rectangle(float width, float height) {
	TransformGeometry g;
	g.corners = {{{0, 0}, {width, 0}, {width, height}, {0, height}}};
	return g;
}

Layer TestImage() {
	Layer src;
	src.width = 3;
	src.height = 2;
	src.rgba = {11, 0, 0, 255, 12, 0, 0, 128, 13, 0, 0, 255,
		21, 0, 0, 0, 22, 0, 0, 255, 23, 0, 0, 255};
	src.has_mask = true;
	src.mask_enabled = false;
	src.mask = {1, 2, 3, 4, 5, 6};
	return src;
}

TEST(ImageEditorTransform, exact_translation_mirror_and_quarter_turn) {
	auto src = TestImage();
	auto g = Rectangle(3, 2);
	for (auto& p : g.corners) {
		p.x -= 4;
		p.y += 7;
	}
	auto moved = RenderTransformed(src, g, ResampleMethod::Bicubic);
	ASSERT_TRUE(moved);
	EXPECT_EQ(moved->bounds.x, -4);
	EXPECT_EQ(moved->bounds.y, 7);
	EXPECT_EQ(moved->rgba, src.rgba);
	EXPECT_EQ(moved->mask, src.mask);
	std::swap(g.corners[0], g.corners[1]);
	std::swap(g.corners[2], g.corners[3]);
	auto mirrored = RenderTransformed(src, g, ResampleMethod::Bilinear);
	ASSERT_TRUE(mirrored);
	EXPECT_EQ(mirrored->mask, (std::vector<uint8_t>{3, 2, 1, 6, 5, 4}));
	EXPECT_EQ(mirrored->rgba[0], 13);
	EXPECT_EQ(mirrored->rgba[23], 0);
	g.corners = {{{2.5f, -.5f}, {2.5f, 2.5f}, {.5f, 2.5f}, {.5f, -.5f}}};
	auto turned = RenderTransformed(src, g, ResampleMethod::Bicubic);
	ASSERT_TRUE(turned);
	EXPECT_EQ(turned->width, 2);
	EXPECT_EQ(turned->height, 3);
	EXPECT_EQ(turned->mask, (std::vector<uint8_t>{4, 1, 5, 2, 6, 3}));
	EXPECT_EQ(turned->rgba[0], 21);
	EXPECT_EQ(turned->rgba[3], 0);
}

TEST(ImageEditorTransform, interpolation_uses_premultiplied_alpha_and_independent_mask) {
	auto src = TestImage();
	src.width = 2;
	src.height = 1;
	src.rgba = {255, 0, 0, 255, 0, 255, 0, 0};
	src.mask = {0, 255};
	for (auto method : {ResampleMethod::Bilinear, ResampleMethod::Bicubic}) {
		auto result = RenderTransformed(src, Rectangle(3, 1), method);
		ASSERT_TRUE(result);
		EXPECT_EQ(result->rgba[4], 255);
		EXPECT_EQ(result->rgba[5], 0);
		EXPECT_EQ(result->rgba[7], 128);
		EXPECT_EQ(result->mask[1], 128);
		EXPECT_EQ(result->mask[2], 255);
	}
}

TEST(ImageEditorTransform, perspective_preview_keeps_original_bounds_and_mapped_centre) {
	auto src = TestImage();
	TransformGeometry g;
	g.corners = {{{20, 0}, {100, 0}, {120, 80}, {0, 80}}};
	auto centre = MapTransformPoint(g, .5f, .5f);
	EXPECT_NEAR(centre.x, 60, .001);
	EXPECT_NEAR(centre.y, 32, .001);
	auto uv = UnmapTransformPoint(g, centre);
	ASSERT_TRUE(uv);
	EXPECT_NEAR(uv->x, .5, .001);
	EXPECT_NEAR(uv->y, .5, .001);
	EXPECT_FALSE(UnmapTransformPoint(g, {0, 0}));
	auto preview = RenderTransformed(src, g, ResampleMethod::Nearest, 60);
	ASSERT_TRUE(preview);
	EXPECT_EQ(preview->bounds.w, 120);
	EXPECT_EQ(preview->bounds.h, 80);
	EXPECT_EQ(preview->width, 60);
	EXPECT_EQ(preview->height, 40);
	EXPECT_EQ(preview->rgba[3], 0);
	EXPECT_EQ(preview->mask[15 * 60 + 30], 2);
	EXPECT_EQ(preview->mask[16 * 60 + 30], 5);
	InitTransformGrid(g);
	auto with_mesh = RenderTransformed(src, g, ResampleMethod::Nearest, 60);
	ASSERT_TRUE(with_mesh);
	EXPECT_EQ(with_mesh->rgba, preview->rgba);
}

TEST(ImageEditorTransform, warp_interpolates_nodes_and_splitting_keeps_the_surface) {
	auto g = Rectangle(240, 180);
	EXPECT_EQ(TransformGridLines(g).size(), 4u);
	InitTransformGrid(g, 2, 2);
	g.grid[4] = {140, 115};
	g.grid[1] = {117, -15};
	auto lines = TransformGridLines(g);
	ASSERT_EQ(lines.size(), 6u);
	EXPECT_NEAR(lines[1].front().y, -15, .001);
	EXPECT_NEAR(lines[4].front().x, 0, .001);
	auto centre = MapTransformPoint(g, .5f, .5f);
	EXPECT_NEAR(centre.x, 140, .001);
	EXPECT_NEAR(centre.y, 115, .001);
	auto edge = MapTransformPoint(g, .5f, 0);
	EXPECT_NEAR(edge.x, 117, .001);
	EXPECT_NEAR(edge.y, -15, .001);
	auto before = MapTransformPoint(g, .41f, .73f);
	auto uv = UnmapTransformPoint(g, before);
	ASSERT_TRUE(uv);
	EXPECT_NEAR(uv->x, .41, .002);
	EXPECT_NEAR(uv->y, .73, .002);
	ASSERT_TRUE(SplitTransformGrid(g, .6f, .4f));
	auto after = MapTransformPoint(g, .41f, .73f);
	EXPECT_NEAR(after.x, before.x, .001);
	EXPECT_NEAR(after.y, before.y, .001);
	EXPECT_FALSE(SplitTransformGrid(g, .6f, .4f));
	g.sharp[9] = 1;
	auto corner = MapTransformPoint(g, .41f, .73f);
	EXPECT_GT(std::abs(corner.y - after.y), .02);
	ASSERT_TRUE(SplitTransformGrid(g, .2f, -1));
	EXPECT_EQ(g.sharp[12], 1);
	auto result = RenderTransformed(TestImage(), g, ResampleMethod::Bilinear);
	ASSERT_TRUE(result);
	EXPECT_LE(result->bounds.y, -15);
}

TEST(ImageEditorTransform, adjacent_warp_triangles_do_not_drop_pixels) {
	auto g = Rectangle(513, 395);
	InitTransformGrid(g);
	g.grid[5].x += 47;
	g.grid[9].y += 12;
	Layer solid;
	solid.width = solid.height = 1;
	solid.rgba = {180, 30, 90, 255};
	auto result = RenderTransformed(solid, g, ResampleMethod::Bilinear);
	ASSERT_TRUE(result);
	ASSERT_EQ(result->width, 513);
	ASSERT_EQ(result->height, 395);
	for (size_t i = 3; i < result->rgba.size(); i += 4)
		ASSERT_EQ(result->rgba[i], 255) << "Gap at pixel " << i / 4;
}

TEST(ImageEditorTransform, oblique_edges_are_antialiased_without_dark_fringes) {
	Layer solid;
	solid.width = solid.height = 1;
	solid.rgba = {240, 30, 90, 255};
	TransformGeometry g;
	g.corners = {{{8, 0}, {16, 8}, {8, 16}, {0, 8}}};
	for (auto method : {ResampleMethod::Bilinear, ResampleMethod::Bicubic}) {
		auto result = RenderTransformed(solid, g, method);
		ASSERT_TRUE(result);
		for (int x : {5, 10}) {
			size_t index = (2 * 16 + x) * 4;
			EXPECT_EQ(result->rgba[index], 240);
			EXPECT_NEAR(result->rgba[index + 3], 128, 1);
		}
		EXPECT_EQ(result->rgba[3], 0);
		EXPECT_EQ(result->rgba[(8 * 16 + 8) * 4 + 3], 255);
		std::swap(g.corners[0], g.corners[1]);
		std::swap(g.corners[2], g.corners[3]);
	}
}

TEST(ImageEditorTransform, rejects_invalid_geometry_and_incomplete_pixel_data) {
	auto src = TestImage();
	auto g = Rectangle(100, 100);
	std::swap(g.corners[0], g.corners[1]);
	EXPECT_FALSE(IsValidTransform(g));
	EXPECT_FALSE(IsValidTransform(Rectangle(0, 50)));
	EXPECT_FALSE(IsValidTransform(Rectangle(8200, 8200)));
	EXPECT_FALSE(IsValidTransform(Rectangle(std::numeric_limits<float>::infinity(), 50)));
	g = Rectangle(10, 20);
	InitTransformGrid(g);
	g.grid[5] = g.grid[4];
	EXPECT_FALSE(IsValidTransform(g));
	g.grid_x.clear();
	EXPECT_FALSE(RenderTransformed(src, g, ResampleMethod::Nearest));
	src.mask.pop_back();
	EXPECT_FALSE(RenderTransformed(src, Rectangle(5, 5), ResampleMethod::Nearest));
	src.has_mask = false;
	src.rgba.pop_back();
	EXPECT_FALSE(RenderTransformed(src, Rectangle(5, 5), ResampleMethod::Nearest));
}

} // namespace
