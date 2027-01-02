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

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace imagemask {

constexpr char kEmbedEffectName[] = "image-embed";

using ProgressCallback = std::function<void(size_t complete, size_t total)>;

/// A pixel-exact image in ASS script (PlayRes) coordinates.
/// Pixels are straight RGBA bytes (4 bytes per pixel) and (x, y) is the top-left corner.
struct Raster {
	int x = 0;
	int y = 0;
	int width = 0;
	int height = 0;
	std::vector<uint8_t> rgba;

	bool IsOk() const {
		return width > 0 && height > 0 &&
			rgba.size() == static_cast<size_t>(width) * static_cast<size_t>(height) * 4;
	}
};

/// Minimal subset of AssStyle properties needed to override style defaults cleanly.
struct StyleHint {
	int alignment = 2;
	double outline_w = 2.0;
	double shadow_w = 2.0;
	double scalex = 100.0;
	double scaley = 100.0;
	double angle = 0.0;
	double spacing = 0.0;
	int borderstyle = 1;
	bool operator==(StyleHint const&) const = default;
};

/// Prepare raw straight RGBA bytes for ASS encoding (applies optional row color quantization).
/// compression <= 1 preserves every pixel bit-exact; larger values merge nearby RGB runs.
Raster PrepareRGBA(int x, int y, int width, int height,
	std::vector<uint8_t> rgba, int compression = 1, ProgressCallback progress = {});

/// Recognize whether an ASS dialogue (effect + text) is an embedded image drawing line.
inline bool IsEncodedLine(std::string_view effect, std::string_view text) {
	return (effect == kEmbedEffectName || effect == "imagemask-fx" || effect == "imagemask-el") &&
		text.find("\\pos(") != std::string_view::npos && text.find("\\p1}m 0 0 l 0 ") != std::string_view::npos;
}

/// Encode straight RGBA as ASS drawings. Solid underlays and overlapping spans
/// reduce seams when libass scales drawings to the output resolution.
std::vector<std::string> EncodeTexts(Raster const& raster, StyleHint const *style = nullptr,
	ProgressCallback progress = {});

/// Decode ASS dialogue texts back into a straight RGBA Raster in script coordinates.
std::optional<Raster> DecodeTexts(std::vector<std::string> const& texts);

} // namespace imagemask
