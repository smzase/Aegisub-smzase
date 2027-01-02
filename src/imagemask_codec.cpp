// Copyright (c) 2026, Muteki Aegisub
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

#include "imagemask_codec.h"

#include <libaegisub/format.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <limits>

namespace imagemask {
namespace {

constexpr size_t maximum_drawing_bytes = 48000;
constexpr int max_vertical_bleed = 2;

struct Colour {
	uint8_t red = 0;
	uint8_t green = 0;
	uint8_t blue = 0;
	uint8_t alpha = 0;

	uint32_t Key() const {
		return (static_cast<uint32_t>(red) << 24) |
			(static_cast<uint32_t>(green) << 16) |
			(static_cast<uint32_t>(blue) << 8) | alpha;
	}

	bool operator==(Colour const& other) const { return Key() == other.Key(); }
	bool operator!=(Colour const& other) const { return Key() != other.Key(); }
};

struct Run {
	int start = 0;
	int end = 0;
	Colour colour;

	bool operator==(Run const& other) const {
		return start == other.start && end == other.end && colour == other.colour;
	}
};

struct HeightRun {
	int start = 0;
	int end = 0;
	int bleed_y = 0;
	Colour colour;
};

double ColourDistance(double lr, double lg, double lb, double rr, double rg, double rb) {
	double dr = lr - rr;
	double dg = lg - rg;
	double db = lb - rb;
	return std::sqrt(dr * dr + dg * dg + db * db);
}

void CompressRows(Raster& raster, int tolerance, ProgressCallback const& progress,
	size_t progress_offset, size_t progress_total) {
	if (tolerance <= 1) {
		if (progress) progress(progress_offset + static_cast<size_t>(raster.height), progress_total);
		return;
	}
	for (int y = 0; y < raster.height; ++y) {
		int run_start = 0;
		int run_width = 1;
		size_t first = static_cast<size_t>(y) * static_cast<size_t>(raster.width) * 4;
		double avg_r = raster.rgba[first];
		double avg_g = raster.rgba[first + 1];
		double avg_b = raster.rgba[first + 2];
		double dev_r = 0, dev_g = 0, dev_b = 0;
		double last_r = avg_r, last_g = avg_g, last_b = avg_b;
		uint8_t run_alpha = raster.rgba[first + 3];

		auto flush = [&](int end) {
			uint8_t r = static_cast<uint8_t>(std::clamp(std::lround(avg_r), 0l, 255l));
			uint8_t g = static_cast<uint8_t>(std::clamp(std::lround(avg_g), 0l, 255l));
			uint8_t b = static_cast<uint8_t>(std::clamp(std::lround(avg_b), 0l, 255l));
			for (int x = run_start; x < end; ++x) {
				size_t off = (static_cast<size_t>(y) * static_cast<size_t>(raster.width) + x) * 4;
				raster.rgba[off] = r;
				raster.rgba[off + 1] = g;
				raster.rgba[off + 2] = b;
			}
		};

		for (int x = 1; x < raster.width; ++x) {
			size_t cur = (static_cast<size_t>(y) * static_cast<size_t>(raster.width) + x) * 4;
			double r = raster.rgba[cur];
			double g = raster.rgba[cur + 1];
			double b = raster.rgba[cur + 2];
			double next_r = avg_r + (r - avg_r) / (run_width + 1);
			double next_g = avg_g + (g - avg_g) / (run_width + 1);
			double next_b = avg_b + (b - avg_b) / (run_width + 1);
			double next_dev_r = dev_r + (r - avg_r) * (r - next_r);
			double next_dev_g = dev_g + (g - avg_g) * (g - next_g);
			double next_dev_b = dev_b + (b - avg_b) * (b - next_b);

			bool same_alpha = run_alpha == raster.rgba[cur + 3];
			bool merge = same_alpha && (!run_alpha ||
				(ColourDistance(last_r, last_g, last_b, r, g, b) < tolerance &&
				 ColourDistance(next_dev_r, next_dev_g, next_dev_b, 0, 0, 0) < tolerance));
			if (merge) {
				avg_r = next_r;
				avg_g = next_g;
				avg_b = next_b;
				dev_r = next_dev_r;
				dev_g = next_dev_g;
				dev_b = next_dev_b;
				++run_width;
			}
			else {
				flush(x);
				run_start = x;
				run_width = 1;
				avg_r = r;
				avg_g = g;
				avg_b = b;
				dev_r = dev_g = dev_b = 0;
				run_alpha = raster.rgba[cur + 3];
			}
			last_r = r;
			last_g = g;
			last_b = b;
		}
		flush(raster.width);
		if (progress) progress(progress_offset + static_cast<size_t>(y) + 1, progress_total);
	}
}

bool Take(std::string_view& input, std::string_view prefix) {
	if (input.substr(0, prefix.size()) != prefix) return false;
	input.remove_prefix(prefix.size());
	return true;
}

bool ReadInt(std::string_view& input, int& value, int base = 10) {
	auto result = std::from_chars(input.data(), input.data() + input.size(), value, base);
	if (result.ec != std::errc{}) return false;
	input.remove_prefix(result.ptr - input.data());
	return true;
}

bool ReadColour(std::string_view& tags, Colour& colour) {
	int bgr, alpha;
	if (Take(tags, "\\1c&H") || Take(tags, "\\c&H")) {
		if (!ReadInt(tags, bgr, 16) || bgr < 0 || bgr > 0xffffff || !Take(tags, "&")) return false;
		colour.red = static_cast<uint8_t>(bgr);
		colour.green = static_cast<uint8_t>(bgr >> 8);
		colour.blue = static_cast<uint8_t>(bgr >> 16);
	}
	if (!Take(tags, "\\1a&H") || !ReadInt(tags, alpha, 16) || alpha < 0 || alpha > 255 || !Take(tags, "&"))
		return false;
	colour.alpha = static_cast<uint8_t>(255 - alpha);
	return true;
}

std::string StyleTags(int x, int y, Colour colour, StyleHint const *style) {
	std::string tags = "{";
	if (!style || style->alignment != 7) tags += "\\an7";
	tags += agi::format("\\pos(%d,%d)\\q2", x, y);
	if (!style || style->outline_w != 0.0 || style->borderstyle == 3) tags += "\\bord0";
	if (style && style->borderstyle == 3) tags += "\\3a&HFF&";
	if (!style || style->shadow_w != 0.0) tags += "\\shad0";
	if (!style || style->scalex != 100.0) tags += "\\fscx100";
	if (!style || style->scaley != 100.0) tags += "\\fscy100";
	if (!style || style->angle != 0.0) tags += "\\frz0";
	if (!style || style->spacing != 0.0) tags += "\\fsp0";
	return tags + agi::format("\\1c&H%02X%02X%02X&\\1a&H%02X&\\p1}",
		colour.blue, colour.green, colour.red, 255 - colour.alpha);
}

std::string Rectangle(int width, int height) {
	return agi::format("m 0 0 l 0 %d %d %d %d 0", height, width, height, width);
}

Raster Crop(Raster const& source) {
	if (!source.IsOk()) return {};
	int left = source.width, top = source.height, right = 0, bottom = 0;
	for (int y = 0; y < source.height; ++y) {
		for (int x = 0; x < source.width; ++x) {
			size_t off = (static_cast<size_t>(y) * static_cast<size_t>(source.width) + x) * 4;
			if (!source.rgba[off + 3]) continue;
			left = std::min(left, x);
			top = std::min(top, y);
			right = std::max(right, x + 1);
			bottom = std::max(bottom, y + 1);
		}
	}
	if (left >= right || top >= bottom) return {};
	Raster out;
	out.x = source.x + left;
	out.y = source.y + top;
	out.width = right - left;
	out.height = bottom - top;
	out.rgba.resize(static_cast<size_t>(out.width) * static_cast<size_t>(out.height) * 4);
	for (int y = 0; y < out.height; ++y) {
		auto from = source.rgba.begin() +
			(static_cast<size_t>(y + top) * static_cast<size_t>(source.width) + left) * 4;
		auto to = out.rgba.begin() + static_cast<size_t>(y) * static_cast<size_t>(out.width) * 4;
		std::copy_n(from, static_cast<size_t>(out.width) * 4, to);
	}
	return out;
}

std::vector<std::vector<Run>> MakeRuns(Raster const& image,
	ProgressCallback const& progress, size_t progress_total) {
	std::vector<std::vector<Run>> rows(static_cast<size_t>(image.height));
	for (int y = 0; y < image.height; ++y) {
		auto& runs = rows[y];
		for (int x = 0; x < image.width; ++x) {
			size_t off = (static_cast<size_t>(y) * static_cast<size_t>(image.width) + x) * 4;
			Colour colour;
			colour.alpha = image.rgba[off + 3];
			if (colour.alpha) {
				colour.red = image.rgba[off];
				colour.green = image.rgba[off + 1];
				colour.blue = image.rgba[off + 2];
			}
			if (!runs.empty() && runs.back().colour == colour)
				runs.back().end = x + 1;
			else
				runs.push_back({x, x + 1, colour});
		}
		if (progress) progress(static_cast<size_t>(y) + 1, progress_total);
	}
	return rows;
}

inline int PixelOpaqueBleedDown(Raster const& image, int x, int band_end) {
	int bleed = 0;
	for (int dy = 0; dy < max_vertical_bleed && band_end + dy < image.height; ++dy) {
		size_t off = (static_cast<size_t>(band_end + dy) * static_cast<size_t>(image.width) + x) * 4;
		if (image.rgba[off + 3] != 255) break;
		++bleed;
	}
	return bleed;
}

void EmitUniformHeightSpans(std::vector<std::string>& lines,
	std::vector<Run> const& spans, int origin_x, int origin_y, int height,
	StyleHint const *style) {
	if (spans.empty() || height <= 0) return;

	size_t idx = 0;
	while (idx < spans.size()) {
		int cursor_x = spans[idx].start;
		Colour current = spans[idx].colour;
		std::string text = StyleTags(origin_x + cursor_x, origin_y, current, style);
		bool has_shape = false;

		for (; idx < spans.size(); ++idx) {
			auto const& span = spans[idx];
			std::string addition;
			int gap = span.start - cursor_x;
			if (gap > 0) {
				if (current.alpha != 0)
					addition += "{\\1a&HFF&}";
				addition += Rectangle(gap, height);
				current.alpha = 0;
			}
			if (span.colour != current) {
				addition += agi::format("{\\1c&H%02X%02X%02X&\\1a&H%02X&}",
					span.colour.blue, span.colour.green, span.colour.red,
					255 - span.colour.alpha);
			}
			else if (has_shape && gap == 0) {
				// Force a new drawing glyph so coordinates advance instead of overlapping at (0,0)
				addition += "{}";
			}
			addition += Rectangle(span.end - span.start, height);

			if (has_shape && text.size() + addition.size() > maximum_drawing_bytes)
				break;

			text += std::move(addition);
			has_shape = true;
			current = span.colour;
			cursor_x = span.end;
		}
		lines.push_back(std::move(text));
	}
}

// Even a one-pixel break between drawing glyphs can show the video through
// a solid area at fractional scales. Track the opaque silhouette independent
// of colour, so a translucent border doesn't split its interior into glyphs.
struct OpaqueBand {
	int top = 0, bottom = 0;
	std::vector<Run> spans;

	void Flush(std::vector<std::string>& output, Raster const& image, StyleHint const *style) const {
		EmitUniformHeightSpans(output, spans, image.x, image.y + top, bottom - top, style);
	}

	void Extend(std::vector<std::string>& output, Raster const& image, StyleHint const *style,
		std::vector<HeightRun> const& row, int y, int end, int bleed) {
		std::vector<Run> next;
		for (size_t i = 0; i < row.size();) {
			auto const& first = row[i++];
			if (first.colour.alpha != 255 || first.bleed_y < bleed) continue;
			int right = first.end;
			int depth = first.bleed_y;
			auto const *widest = &first;
			while (i < row.size() && row[i].start == right && row[i].colour.alpha == 255 && row[i].bleed_y >= bleed) {
				auto const& run = row[i++];
				if (run.end - run.start > widest->end - widest->start) widest = &run;
				right = run.end;
				depth = std::min(depth, run.bleed_y);
			}
			// A taller band already covers runs which all extend farther.
			// A single unsplit glyph has no internal seam to cover.
			if (depth == bleed && right > first.end) next.push_back({first.start, right, widest->colour});
		}
		if (bottom < y || !std::equal(spans.begin(), spans.end(), next.begin(), next.end(),
			[](Run const& a, Run const& b) { return a.start == b.start && a.end == b.end; })) {
			Flush(output, image, style);
			spans = std::move(next);
			top = y;
		}
		bottom = end + bleed;
	}
};

std::vector<std::string> EncodeBands(Raster const& image,
	std::vector<std::vector<Run>> const& rows, bool opaque, StyleHint const *style,
	ProgressCallback const& progress, size_t progress_offset, size_t progress_total) {
	std::vector<std::string> lines, underlay;
	std::array<OpaqueBand, max_vertical_bleed + 1> bands;

	for (int y = 0; y < image.height;) {
		int band_end = y + 1;
		while (band_end < image.height && rows[band_end] == rows[y])
			++band_end;
		int base_h = band_end - y;

		std::vector<HeightRun> hruns;
		for (auto const& run : rows[y]) {
			if (run.colour.alpha == 0) continue;
			if (opaque || run.colour.alpha < 255) {
				int bleed = opaque ? std::min(max_vertical_bleed, image.height - band_end) : 0;
				hruns.push_back({run.start, run.end, bleed, run.colour});
				continue;
			}
			int seg_start = run.start;
			int seg_bleed = PixelOpaqueBleedDown(image, seg_start, band_end);
			for (int x = run.start + 1; x < run.end; ++x) {
				int b = PixelOpaqueBleedDown(image, x, band_end);
				if (b != seg_bleed) {
					hruns.push_back({seg_start, x, seg_bleed, run.colour});
					seg_start = x;
					seg_bleed = b;
				}
			}
			hruns.push_back({seg_start, run.end, seg_bleed, run.colour});
		}

		if (hruns.empty()) {
			y = band_end;
			if (progress) progress(progress_offset + static_cast<size_t>(y), progress_total);
			continue;
		}

		for (int bleed = max_vertical_bleed; bleed >= 0; --bleed) {
			if (!opaque) bands[bleed].Extend(underlay, image, style, hruns, y, band_end, bleed);
			std::vector<Run> spans;
			for (auto const& hr : hruns) {
				if (hr.bleed_y == bleed)
					spans.push_back({hr.start, hr.end, hr.colour});
			}
			if (!spans.empty()) {
				EmitUniformHeightSpans(lines, spans, image.x, image.y + y, base_h + bleed, style);
			}
		}

		y = band_end;
		if (progress) progress(progress_offset + static_cast<size_t>(y), progress_total);
	}

	for (auto const& band : bands) band.Flush(underlay, image, style);
	if (underlay.empty()) return lines;
	underlay.insert(underlay.end(), std::make_move_iterator(lines.begin()), std::make_move_iterator(lines.end()));
	return underlay;
}

struct PaintedRect {
	int left;
	int top;
	int right;
	int bottom;
	Colour colour;
};

// Both embedded-image formats advance the cursor by the width of each drawing
// glyph. Reject partial parses so editing a damaged row cannot erase its tail.
bool ScanText(std::string_view text, std::vector<PaintedRect>& rectangles) {
	if (!Take(text, "{")) return false;
	Take(text, "\\an7");
	int x, y;
	if (!Take(text, "\\pos(") || !ReadInt(text, x) || !Take(text, ",") || !ReadInt(text, y) || !Take(text, ")"))
		return false;
	for (auto tag : {"\\q2", "\\bord0", "\\3a&HFF&", "\\shad0", "\\fscx100", "\\fscy100", "\\frz0", "\\fsp0"})
		Take(text, tag);
	Colour colour;
	if (!ReadColour(text, colour) || !Take(text, "\\p1}")) return false;
	size_t before = rectangles.size();
	while (!text.empty()) {
		int w, h, right, bottom;
		if (!Take(text, "m 0 0 l 0 ") || !ReadInt(text, h) || !Take(text, " ") || !ReadInt(text, w) ||
			!Take(text, " ") || !ReadInt(text, bottom) || !Take(text, " ") || !ReadInt(text, right) ||
			!Take(text, " 0") || right != w || bottom != h || w <= 0 || h <= 0 ||
			x > std::numeric_limits<int>::max() - w || y > std::numeric_limits<int>::max() - h)
			return false;
		if (colour.alpha) rectangles.push_back({x, y, x + w, y + h, colour});
		x += w;
		if (text.empty()) break;
		if (!Take(text, "{}") && (!Take(text, "{") || !ReadColour(text, colour) || !Take(text, "}"))) return false;
		if (text.empty()) return false;
	}
	return rectangles.size() > before;
}

} // namespace

Raster PrepareRGBA(int x, int y, int width, int height,
	std::vector<uint8_t> rgba, int compression, ProgressCallback progress) {
	Raster out;
	if (width <= 0 || height <= 0 ||
		rgba.size() != static_cast<size_t>(width) * static_cast<size_t>(height) * 4)
		return out;
	out.x = x;
	out.y = y;
	out.width = width;
	out.height = height;
	out.rgba = std::move(rgba);
	int tol = std::clamp(compression, 0, 3000);
	CompressRows(out, tol, progress, 0, static_cast<size_t>(height));
	return out;
}

std::optional<Raster> DecodeTexts(std::vector<std::string> const& texts) {
	std::vector<PaintedRect> rectangles;
	for (auto const& text : texts)
		if (!ScanText(text, rectangles)) return std::nullopt;
	if (rectangles.empty()) return std::nullopt;
	int left = std::numeric_limits<int>::max();
	int top = std::numeric_limits<int>::max();
	int right = std::numeric_limits<int>::min();
	int bottom = std::numeric_limits<int>::min();
	for (auto const& rect : rectangles) {
		left = std::min(left, rect.left);
		top = std::min(top, rect.top);
		right = std::max(right, rect.right);
		bottom = std::max(bottom, rect.bottom);
	}
	if (static_cast<int64_t>(right) - left > 8192 || static_cast<int64_t>(bottom) - top > 8192)
		return std::nullopt;
	Raster raster;
	raster.x = left;
	raster.y = top;
	raster.width = right - left;
	raster.height = bottom - top;
	raster.rgba.assign(static_cast<size_t>(raster.width) * static_cast<size_t>(raster.height) * 4, 0);
	for (auto const& rect : rectangles) {
		for (int y = std::max(top, rect.top); y < std::min(bottom, rect.bottom); ++y) {
			for (int x = std::max(left, rect.left); x < std::min(right, rect.right); ++x) {
				size_t off = (static_cast<size_t>(y - top) * static_cast<size_t>(raster.width) + (x - left)) * 4;
				raster.rgba[off] = rect.colour.red;
				raster.rgba[off + 1] = rect.colour.green;
				raster.rgba[off + 2] = rect.colour.blue;
				raster.rgba[off + 3] = rect.colour.alpha;
			}
		}
	}
	return raster;
}

std::vector<std::string> EncodeTexts(Raster const& source, StyleHint const *style,
	ProgressCallback progress) {
	Raster image = Crop(source);
	if (!image.IsOk()) return {};
	size_t progress_total = static_cast<size_t>(image.height) * 2;
	auto rows = MakeRuns(image, progress, progress_total);
	// Fractional scaling in mpv can leave coverage gaps between glyphs. A single
	// solid underlay replaces the individual bands for opaque rectangles, also
	// reducing the number of bitmaps mpv must pack into its subtitle texture.
	bool opaque = std::all_of(rows.begin(), rows.end(), [](auto const& row) {
		return std::all_of(row.begin(), row.end(), [](Run const& run) { return run.colour.alpha == 255; });
	});
	auto lines = EncodeBands(image, rows, opaque, style, progress,
		static_cast<size_t>(image.height), progress_total);
	if (opaque && (lines.size() > 1 || rows.front().size() > 1)) {
		lines.insert(lines.begin(), StyleTags(image.x, image.y, rows.front().front().colour, style) +
			Rectangle(image.width, image.height));
	}
	return lines;
}

} // namespace imagemask
