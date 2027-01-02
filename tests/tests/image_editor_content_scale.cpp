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

#include "../../src/image_editor_content_scale.h"

using namespace image_editor;

namespace {
Layer Rectangle(bool opaque, bool masked = false) {
	Layer layer;
	layer.width = 64;
	layer.height = 20;
	layer.x = 31;
	layer.y = -5;
	layer.id = 12;
	layer.name = "Title";
	layer.opacity = 63;
	layer.has_mask = masked;
	layer.rgba.resize(64 * 20 * 4, 255);
	if (masked) layer.mask.resize(64 * 20);
	for (int y = 0; y < 20; ++y) {
		for (int x = 0; x < 64; ++x) {
			int index = y * 64 + x;
			bool inside = x >= 24 && x < 40 && y >= 4 && y < 16;
			if (inside) layer.rgba[index * 4 + 1] = 0;
			if (!opaque && !inside) layer.rgba[index * 4 + 3] = 0;
			if (masked && inside) layer.mask[index] = 191;
		}
	}
	return layer;
}
} // namespace

TEST(lagi_content_scale, preserves_opaque_subject_on_flat_background) {
	auto source = Rectangle(true);
	for (int width : {32, 96}) {
		auto result = ContentAwareScale(source, width, 20);
		ASSERT_TRUE(result);
		EXPECT_EQ(result->width, width);
		EXPECT_EQ(result->height, 20);
		EXPECT_EQ(result->x, source.x);
		EXPECT_EQ(result->y, source.y);
		EXPECT_EQ(result->name, source.name);
		EXPECT_EQ(result->id, source.id);
		EXPECT_EQ(result->opacity, source.opacity);
		int coverage = 0;
		for (int x = 0; x < width; ++x) {
			size_t i = (10 * width + x) * 4;
			coverage += 255 - result->rgba[i + 1];
			EXPECT_EQ(result->rgba[i + 3], 255);
		}
		// The width of the 16px foreground should stay within a pixel, even
		// though uniform scaling would make it 8 or 24 pixels wide.
		EXPECT_NEAR(coverage / 255.0, 16.0, 1.0);
	}
}

TEST(lagi_content_scale, resamples_alpha_and_grayscale_mask_together) {
	auto source = Rectangle(false, true);
	auto result = ContentAwareScale(source, 32, 24);
	ASSERT_TRUE(result);
	ASSERT_EQ(result->rgba.size(), 32u * 24 * 4);
	ASSERT_EQ(result->mask.size(), 32u * 24);
	EXPECT_EQ(result->mask[12 * 32 + 16], 191);
	EXPECT_EQ(result->mask.front(), 0);
	for (size_t i = 0; i < result->mask.size(); ++i) {
		auto alpha = result->rgba[4 * i + 3];
		EXPECT_NEAR(result->mask[i], alpha * 191.0 / 255, 1.0);
		if (alpha) EXPECT_EQ(result->rgba[4 * i + 1], 0);
	}
}

TEST(lagi_content_scale, rejects_malformed_layers_and_allows_cancellation) {
	auto source = Rectangle(false, true);
	auto copy = source;
	int last = -1;
	auto result = ContentAwareScale(source, 91, 33, [&](int percent) {
		EXPECT_GT(percent, last);
		last = percent;
		return percent < 55;
	});
	EXPECT_FALSE(result);
	EXPECT_GE(last, 55);
	EXPECT_EQ(source, copy);
	EXPECT_FALSE(ContentAwareScale(source, 0, 5));
	EXPECT_FALSE(ContentAwareScale(source, 16384, 16384));
	source.mask.pop_back();
	EXPECT_FALSE(ContentAwareScale(source, 33, 5));
	source.has_mask = false;
	source.rgba.pop_back();
	EXPECT_FALSE(ContentAwareScale(source, 33, 5));
}
