// Copyright (c) 2026, Aegisub-smzase contributors
//
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.

#include <main.h>

#include "../../src/imagemask_codec.h"

extern "C" {
#include <ass/ass.h>
}

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <sstream>
#include <string>
#include <vector>

namespace {

struct RenderedFrame {
	int width = 0;
	int height = 0;
	std::vector<uint8_t> rgb;
	std::vector<double> bg_remain; // 0.0 == 100% opaque (zero background bleed)
};

RenderedFrame RenderWithLibass(std::vector<std::string> const& texts,
	int play_w, int play_h, int frame_w, int frame_h,
	std::string const& style_def = "Style: Default,Arial,20,&H00FFFFFF,&H000000FF,&H00000000,&H00000000,0,0,0,0,100,100,4,0,1,2,2,2,10,10,10,1") {
	std::ostringstream ss;
	ss << "[Script Info]\n"
	   << "ScriptType: v4.00+\n"
	   << "PlayResX: " << play_w << "\n"
	   << "PlayResY: " << play_h << "\n"
	   << "WrapStyle: 0\n"
	   << "ScaledBorderAndShadow: yes\n\n"
	   << "[V4+ Styles]\n"
	   << "Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, BackColour, Bold, Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, BorderStyle, Outline, Shadow, Alignment, MarginL, MarginR, MarginV, Encoding\n"
	   << style_def << "\n\n"
	   << "[Events]\n"
	   << "Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text\n";
	for (auto const& text : texts) {
		ss << "Dialogue: 0,0:00:00.00,0:00:05.00,Default,,0,0,0,"
		   << imagemask::kEmbedEffectName << "," << text << "\n";
	}
	std::string script = ss.str();

	ASS_Library *lib = ass_library_init();
	EXPECT_NE(lib, nullptr);
	ASS_Renderer *ren = ass_renderer_init(lib);
	EXPECT_NE(ren, nullptr);
	ass_set_frame_size(ren, frame_w, frame_h);
	ass_set_storage_size(ren, play_w, play_h);
	ass_set_fonts(ren, nullptr, "Sans", 1, nullptr, 1);

	ASS_Track *track = ass_read_memory(lib, const_cast<char *>(script.data()), script.size(), nullptr);
	EXPECT_NE(track, nullptr);

	ASS_Image *img = ass_render_frame(ren, track, 1000, nullptr);

	RenderedFrame out;
	out.width = frame_w;
	out.height = frame_h;
	size_t n = static_cast<size_t>(frame_w) * static_cast<size_t>(frame_h);
	out.rgb.resize(n * 3);
	out.bg_remain.assign(n, 1.0);
	for (size_t i = 0; i < n; ++i) {
		out.rgb[i * 3] = 255;
		out.rgb[i * 3 + 1] = 0;
		out.rgb[i * 3 + 2] = 255;
	}

	for (; img; img = img->next) {
		unsigned opacity = 255u - (img->color & 0xFFu);
		unsigned r = (img->color >> 24) & 0xFFu;
		unsigned g = (img->color >> 16) & 0xFFu;
		unsigned b = (img->color >> 8) & 0xFFu;
		for (int y = 0; y < img->h; ++y) {
			int dy = img->dst_y + y;
			if (dy < 0 || dy >= frame_h) continue;
			for (int x = 0; x < img->w; ++x) {
				int dx = img->dst_x + x;
				if (dx < 0 || dx >= frame_w) continue;
				unsigned src = img->bitmap[y * img->stride + x];
				double k = (static_cast<double>(src) * opacity) / (255.0 * 255.0);
				size_t idx = static_cast<size_t>(dy) * static_cast<size_t>(frame_w) + dx;
				out.bg_remain[idx] *= (1.0 - k);
				out.rgb[idx * 3]     = static_cast<uint8_t>(std::lround(k * r + (1.0 - k) * out.rgb[idx * 3]));
				out.rgb[idx * 3 + 1] = static_cast<uint8_t>(std::lround(k * g + (1.0 - k) * out.rgb[idx * 3 + 1]));
				out.rgb[idx * 3 + 2] = static_cast<uint8_t>(std::lround(k * b + (1.0 - k) * out.rgb[idx * 3 + 2]));
			}
		}
	}

	ass_free_track(track);
	ass_renderer_done(ren);
	ass_library_done(lib);
	return out;
}

} // namespace

TEST(lagi_imagemask, lossless_roundtrip_encode_decode) {
	imagemask::Raster src;
	src.x = 17;
	src.y = 29;
	src.width = 40;
	src.height = 30;
	src.rgba.assign(static_cast<size_t>(src.width) * src.height * 4, 0);

	for (int y = 2; y < 28; ++y) {
		for (int x = 3; x < 37; ++x) {
			if (x >= 15 && x <= 18 && y >= 10 && y <= 14) continue; // transparent hole
			size_t off = (static_cast<size_t>(y) * src.width + x) * 4;
			src.rgba[off] = static_cast<uint8_t>((x * 7) & 0xFF);
			src.rgba[off + 1] = static_cast<uint8_t>((y * 9) & 0xFF);
			src.rgba[off + 2] = static_cast<uint8_t>(((x + y) * 11) & 0xFF);
			src.rgba[off + 3] = (y == 2 || y == 27) ? 128 : 255;
		}
	}

	imagemask::StyleHint style;
	auto texts = imagemask::EncodeTexts(src, &style);
	ASSERT_FALSE(texts.empty());
	for (auto const& t : texts)
		EXPECT_TRUE(imagemask::IsEncodedLine(imagemask::kEmbedEffectName, t));

	auto decoded = imagemask::DecodeTexts(texts);
	ASSERT_TRUE(decoded.has_value());
	EXPECT_EQ(decoded->x, src.x + 3);
	EXPECT_EQ(decoded->y, src.y + 2);
	EXPECT_EQ(decoded->width, 34);
	EXPECT_EQ(decoded->height, 26);

	for (int y = 0; y < decoded->height; ++y) {
		for (int x = 0; x < decoded->width; ++x) {
			size_t s_off = (static_cast<size_t>(y + 2) * src.width + (x + 3)) * 4;
			size_t d_off = (static_cast<size_t>(y) * decoded->width + x) * 4;
			EXPECT_EQ(decoded->rgba[d_off + 3], src.rgba[s_off + 3]) << "alpha at " << x << "," << y;
			if (src.rgba[s_off + 3] > 0) {
				EXPECT_EQ(decoded->rgba[d_off], src.rgba[s_off]) << "R at " << x << "," << y;
				EXPECT_EQ(decoded->rgba[d_off + 1], src.rgba[s_off + 1]) << "G at " << x << "," << y;
				EXPECT_EQ(decoded->rgba[d_off + 2], src.rgba[s_off + 2]) << "B at " << x << "," << y;
			}
		}
	}
}

TEST(lagi_imagemask, zero_mpv_transparency_bleed_across_scales) {
	const int play_w = 320;
	const int play_h = 180;
	imagemask::Raster src;
	src.x = 20;
	src.y = 30;
	src.width = 240;
	src.height = 120;
	src.rgba.resize(static_cast<size_t>(src.width) * src.height * 4);

	for (int y = 0; y < src.height; ++y) {
		for (int x = 0; x < src.width; ++x) {
			size_t off = (static_cast<size_t>(y) * src.width + x) * 4;
			if (y < 60) {
				bool stroke = ((x + y) % 19 < 4) || ((x - y + 240) % 23 < 3);
				if (stroke) {
					src.rgba[off] = (x % 2 == 0) ? 220 : 10;
					src.rgba[off + 1] = 10;
					src.rgba[off + 2] = 10;
				}
				else {
					src.rgba[off] = 246;
					src.rgba[off + 1] = 246;
					src.rgba[off + 2] = 246;
				}
			}
			else {
				src.rgba[off] = static_cast<uint8_t>(20 + (x * 200) / src.width);
				src.rgba[off + 1] = static_cast<uint8_t>(40 + ((y - 60) * 180) / 60);
				src.rgba[off + 2] = static_cast<uint8_t>(200 - (x * 150) / src.width);
			}
			src.rgba[off + 3] = 255;
		}
	}

	imagemask::StyleHint style;
	style.spacing = 4.0;
	auto texts = imagemask::EncodeTexts(src, &style);
	ASSERT_FALSE(texts.empty());

	struct ScaleCase { int fw; int fh; const char *name; };
	ScaleCase cases[] = {
		{320, 180, "1.0x (1080p native)"},
		{427, 240, "1.333x (2560x1440 MPV)"},
		{480, 270, "1.5x (worst-case half-pixel seam)"},
		{333, 188, "1.0417x (2000x1125)"},
		{213, 120, "0.667x (1280x720 downscale)"},
		{267, 150, "0.833x (1600x900 downscale)"},
	};

	for (auto const& c : cases) {
		auto frame = RenderWithLibass(texts, play_w, play_h, c.fw, c.fh);
		double sx = static_cast<double>(c.fw) / play_w;
		double sy = static_cast<double>(c.fh) / play_h;

		int x0 = static_cast<int>(std::ceil((src.x + 2) * sx));
		int y0 = static_cast<int>(std::ceil((src.y + 2) * sy));
		int x1 = static_cast<int>(std::floor((src.x + src.width - 2) * sx));
		int y1 = static_cast<int>(std::floor((src.y + src.height - 2) * sy));

		double max_bleed = 0.0;
		int bleed_x = -1, bleed_y = -1;
		for (int y = y0; y < y1; ++y) {
			for (int x = x0; x < x1; ++x) {
				double rem = frame.bg_remain[static_cast<size_t>(y) * c.fw + x];
				if (rem > max_bleed) {
					max_bleed = rem;
					bleed_x = x;
					bleed_y = y;
				}
			}
		}
		double limit = (sx >= 1.0 && sy >= 1.0) ? 1e-6 : 1e-3;
		EXPECT_LT(max_bleed, limit)
			<< "Background bled through opaque image at scale " << c.name
			<< " (pixel " << bleed_x << "," << bleed_y << ", bg_remain=" << max_bleed << ")";

		int out_y = static_cast<int>(std::floor((src.y - 2) * sy));
		int out_x = static_cast<int>(std::floor((src.x + src.width / 2) * sx));
		EXPECT_GT(frame.bg_remain[static_cast<size_t>(out_y) * c.fw + out_x], 0.99)
			<< "Image leaked outside top border at scale " << c.name;
	}
}

TEST(lagi_imagemask, translucent_border_does_not_break_opaque_underlay) {
	imagemask::Raster src{0, 24, 320, 156, {}};
	for (int y = 0; y < src.height; ++y) {
		for (int x = 0; x < src.width; ++x) {
			// Use a uniform translucent strip above an opaque gradient, so
			// the alpha probe is inside a glyph even at fractional scales.
			if (y < 6) src.rgba.insert(src.rgba.end(), {127, 221, 90, 127});
			else {
				uint8_t shade = x < 25 ? 60 : x > 255 ? 85 : static_cast<uint8_t>((x + y) / 2);
				src.rgba.insert(src.rgba.end(), {shade, 70, 180, 255});
			}
		}
	}
	auto lines = imagemask::EncodeTexts(src);
	auto decoded = imagemask::DecodeTexts(lines);
	ASSERT_TRUE(decoded);
	EXPECT_EQ(decoded->rgba, src.rgba);
	for (auto [w, h] : {std::pair{160, 90}, {213, 120}, {228, 128}, {320, 180}, {427, 240}}) {
		auto frame = RenderWithLibass(lines, 320, 180, w, h);
		EXPECT_DOUBLE_EQ(frame.bg_remain[10 * w + w / 2], 1.0);
		EXPECT_NEAR(frame.bg_remain[(27 * h / 180) * w + w / 2], 128. / 255, .005);
		double bleed = 0;
		for (int y = (30 * h + 179) / 180 + 1; y < h - 2; ++y) {
			for (int x = 2; x < w - 2; ++x)
				bleed = std::max(bleed, frame.bg_remain[y * w + x]);
		}
		EXPECT_LT(bleed, 1e-6) << w << "x" << h;
	}
}

TEST(lagi_imagemask, rejects_unmarked_and_incomplete_drawings) {
	std::string rect = R"({\an7\pos(3,5)\1c&H112233&\1a&H00&\p1}m 0 0 l 0 4 6 4 6 0)";
	EXPECT_FALSE(imagemask::IsEncodedLine("", rect));
	EXPECT_FALSE(imagemask::IsEncodedLine("image-embed", "plain text"));
	EXPECT_TRUE(imagemask::IsEncodedLine("imagemask-fx", rect));
	EXPECT_TRUE(imagemask::IsEncodedLine("imagemask-el", rect));
	EXPECT_TRUE(imagemask::DecodeTexts({rect}));
	EXPECT_FALSE(imagemask::DecodeTexts({rect, "plain text"}));
	EXPECT_FALSE(imagemask::DecodeTexts({rect + "{}m 0 0"}));
	EXPECT_FALSE(imagemask::DecodeTexts({rect + "{}m 0 0 l 0 1 2147483647 1 2147483647 0"}));
	EXPECT_FALSE(imagemask::DecodeTexts({rect + "{}m 0 0 l 0 1 8192 1 8192 0"}));
}

TEST(lagi_imagemask, preserves_transparent_holes_and_partial_alpha_in_libass) {
	imagemask::Raster src{2, 3, 4, 2, {
		255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 255,
		255, 0, 0, 255, 0, 0, 0, 0, 0, 255, 0, 128, 0, 0, 255, 255
	}};
	// Sample pixel centres away from libass antialiasing at the edges of the hole.
	auto frame = RenderWithLibass(imagemask::EncodeTexts(src), 32, 18, 96, 54);
	for (int y = 0; y < src.height; ++y) {
		for (int x = 0; x < src.width; ++x) {
			int pixel = (3 * (y + src.y) + 1) * frame.width + 3 * (x + src.x) + 1;
			int source = (y * src.width + x) * 4;
			double a = src.rgba[source + 3] / 255.0;
			EXPECT_NEAR(frame.bg_remain[pixel], 1.0 - a, 0.005);
			for (int c = 0; c < 3; ++c) {
				int bg = c == 1 ? 0 : 255;
				EXPECT_NEAR(frame.rgb[pixel * 3 + c], a * src.rgba[source + c] + (1.0 - a) * bg, 1.0);
			}
		}
	}
}

TEST(lagi_imagemask, merges_identical_solid_rows) {
	imagemask::Raster src;
	src.x = 0;
	src.y = 0;
	src.width = 100;
	src.height = 80;
	src.rgba.resize(static_cast<size_t>(src.width) * src.height * 4);
	for (size_t i = 0; i < static_cast<size_t>(src.width) * src.height; ++i) {
		src.rgba[i * 4] = 250;
		src.rgba[i * 4 + 1] = 250;
		src.rgba[i * 4 + 2] = 250;
		src.rgba[i * 4 + 3] = 255;
	}
	imagemask::StyleHint style;
	auto texts = imagemask::EncodeTexts(src, &style);
	EXPECT_EQ(texts.size(), 1u);
}
