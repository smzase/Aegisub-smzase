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

#include "image_editor_doc.h"
#include "image_editor_gradient.h"
#include "image_editor_transform_target.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstring>
#include <iterator>
#include <limits>
#include <numbers>
#include <queue>
#include <system_error>
#include <unordered_map>
#include <unordered_set>

namespace image_editor {
namespace {

constexpr float kPi = 3.14159265358979323846f;

inline uint8_t ClampByte(float v) {
	if (v <= 0.f) return 0;
	if (v >= 255.f) return 255;
	return static_cast<uint8_t>(v + 0.5f);
}

inline float Clamp01(float v) {
	return v < 0.f ? 0.f : (v > 1.f ? 1.f : v);
}

inline float Lum(float r, float g, float b) {
	return 0.3f * r + 0.59f * g + 0.11f * b;
}

inline float Sat(float r, float g, float b) {
	return std::max({r, g, b}) - std::min({r, g, b});
}

void ClipColor(float& r, float& g, float& b) {
	float l = Lum(r, g, b);
	float n = std::min({r, g, b});
	float x = std::max({r, g, b});
	if (n < 0.f && (l - n) > 1e-6f) {
		r = l + ((r - l) * l) / (l - n);
		g = l + ((g - l) * l) / (l - n);
		b = l + ((b - l) * l) / (l - n);
	}
	if (x > 1.f && (x - l) > 1e-6f) {
		r = l + ((r - l) * (1.f - l)) / (x - l);
		g = l + ((g - l) * (1.f - l)) / (x - l);
		b = l + ((b - l) * (1.f - l)) / (x - l);
	}
}

void SetLum(float& r, float& g, float& b, float l) {
	float d = l - Lum(r, g, b);
	r += d;
	g += d;
	b += d;
	ClipColor(r, g, b);
}

void SetSat(float& r, float& g, float& b, float s) {
	float *c[3] = {&r, &g, &b};
	if (*c[0] > *c[1]) std::swap(c[0], c[1]);
	if (*c[1] > *c[2]) std::swap(c[1], c[2]);
	if (*c[0] > *c[1]) std::swap(c[0], c[1]);
	if (*c[2] > *c[0]) {
		*c[1] = ((*c[1] - *c[0]) * s) / (*c[2] - *c[0]);
		*c[2] = s;
	}
	else {
		*c[1] = *c[2] = 0.f;
	}
	*c[0] = 0.f;
}

float BlendChannel(float cb, float cs, BlendMode mode) {
	switch (mode) {
	case BlendMode::Darken: return std::min(cb, cs);
	case BlendMode::Multiply: return cb * cs;
	case BlendMode::ColorBurn:
		if (cb >= 1.f) return 1.f;
		if (cs <= 0.f) return 0.f;
		return 1.f - std::min(1.f, (1.f - cb) / cs);
	case BlendMode::LinearBurn:
		return Clamp01(cb + cs - 1.f);
	case BlendMode::Lighten: return std::max(cb, cs);
	case BlendMode::Screen: return cb + cs - cb * cs;
	case BlendMode::ColorDodge:
		if (cb <= 0.f) return 0.f;
		if (cs >= 1.f) return 1.f;
		return std::min(1.f, cb / (1.f - cs));
	case BlendMode::LinearDodge:
		return Clamp01(cb + cs);
	case BlendMode::Overlay:
		return cb <= 0.5f ? (2.f * cb * cs) : (1.f - 2.f * (1.f - cb) * (1.f - cs));
	case BlendMode::SoftLight:
		if (cs <= 0.5f) {
			return cb - (1.f - 2.f * cs) * cb * (1.f - cb);
		}
		else {
			float d = cb <= 0.25f ? (((16.f * cb - 12.f) * cb + 4.f) * cb) : std::sqrt(cb);
			return cb + (2.f * cs - 1.f) * (d - cb);
		}
	case BlendMode::HardLight:
		return cs <= 0.5f ? (2.f * cb * cs) : (1.f - 2.f * (1.f - cb) * (1.f - cs));
	case BlendMode::VividLight:
		if (cs <= 0.5f) {
			float t = 2.f * cs;
			return t <= 0.f ? 0.f : Clamp01(1.f - (1.f - cb) / t);
		}
		else {
			float t = 2.f * (1.f - cs);
			return t <= 0.f ? 1.f : Clamp01(cb / t);
		}
	case BlendMode::LinearLight:
		return Clamp01(cb + 2.f * cs - 1.f);
	case BlendMode::PinLight:
		return cs <= 0.5f ? std::min(cb, 2.f * cs) : std::max(cb, 2.f * cs - 1.f);
	case BlendMode::HardMix:
		return cb + cs >= 1.f ? 1.f : 0.f;
	case BlendMode::Difference:
		return std::fabs(cb - cs);
	case BlendMode::Exclusion:
		return cb + cs - 2.f * cb * cs;
	case BlendMode::Subtract:
		return Clamp01(cb - cs);
	case BlendMode::Divide:
		return cs <= 1e-5f ? 1.f : Clamp01(cb / cs);
	default:
		return cs;
	}
}

uint32_t HashXY(int x, int y) {
	uint32_t h = static_cast<uint32_t>(x) * 374761393u + static_cast<uint32_t>(y) * 668265263u;
	h = (h ^ (h >> 13)) * 1274126177u;
	return h ^ (h >> 16);
}

int GaussianKernelRadius(float sigma) {
	return std::clamp(static_cast<int>(std::ceil(sigma * 3.f)), 1, 128);
}

std::vector<float> MakeGaussianKernel(float radius) {
	if (radius <= 0.1f) return {1.f};
	float sigma = std::max(0.25f, radius);
	int half = GaussianKernelRadius(sigma);
	std::vector<float> k(static_cast<size_t>(half) * 2 + 1);
	float sum = 0.f;
	float inv2s2 = 1.f / (2.f * sigma * sigma);
	for (int i = -half; i <= half; ++i) {
		float w = std::exp(-static_cast<float>(i * i) * inv2s2);
		k[static_cast<size_t>(i + half)] = w;
		sum += w;
	}
	for (auto& w : k) w /= sum;
	return k;
}

float CubicWeight(float x) {
	x = std::fabs(x);
	if (x <= 1.f) return (1.5f * x - 2.5f) * x * x + 1.f;
	if (x < 2.f) return ((-0.5f * x + 2.5f) * x - 4.f) * x + 2.f;
	return 0.f;
}

// Compute signed distance to rounded rectangle centered at (cx,cy) with half-extents (hx,hy) and radius r
float SdRoundedBox(float px, float py, float cx, float cy, float hx, float hy, float r) {
	float qx = std::fabs(px - cx) - (hx - r);
	float qy = std::fabs(py - cy) - (hy - r);
	float out = std::hypot(std::max(qx, 0.f), std::max(qy, 0.f));
	float in = std::min(std::max(qx, qy), 0.f);
	return out + in - r;
}

float DistPointToSegment(float px, float py, float x0, float y0, float x1, float y1) {
	float dx = x1 - x0;
	float dy = y1 - y0;
	float len2 = dx * dx + dy * dy;
	if (len2 <= 1e-6f) return std::hypot(px - x0, py - y0);
	float t = Clamp01(((px - x0) * dx + (py - y0) * dy) / len2);
	return std::hypot(px - (x0 + t * dx), py - (y0 + t * dy));
}

bool PointInPolygon(float px, float py, std::vector<PointF> const& poly) {
	bool inside = false;
	size_t n = poly.size();
	if (n < 3) return false;
	for (size_t i = 0, j = n - 1; i < n; j = i++) {
		float xi = poly[i].x, yi = poly[i].y;
		float xj = poly[j].x, yj = poly[j].y;
		bool intersect = ((yi > py) != (yj > py)) &&
			(px < (xj - xi) * (py - yi) / ((yj - yi) + 1e-12f) + xi);
		if (intersect) inside = !inside;
	}
	return inside;
}

// Exact circular morphology. For each source row, build horizontal maxima for
// windows of length 1, 2, 4, ... . Two overlapping windows cover every chord
// of the disk, reducing the work per pixel from O(radius²) to O(radius).
static std::vector<uint8_t> DiskExtrema(std::vector<uint8_t> const& src, int w, int h, int radius, bool erode) {
	if (radius <= 0 || w <= 0 || h <= 0) return src;
	std::vector<uint8_t> dst(src.size(), 0);
	if (erode && radius >= (std::min(w, h) + 1) / 2) return dst;
	radius = std::min(radius, w + h);
	int stride = w + 2 * radius;
	std::vector<uint8_t> row(stride);
	std::vector<int> extent(std::min(h - 1, radius) + 1);
	for (int dy = 0; dy < static_cast<int>(extent.size()); ++dy)
		extent[dy] = static_cast<int>(std::sqrt(static_cast<double>(radius) * radius - dy * dy));
	for (int y = 0; y < h; ++y) {
		auto const *in = src.data() + static_cast<size_t>(y) * w;
		int left = 0, right = w;
		uint8_t neutral = erode ? 255 : 0;
		while (left < right && in[left] == neutral) ++left;
		if (left == right) continue;
		while (in[right - 1] == neutral) --right;
		std::fill(row.begin(), row.end(), uint8_t{0});
		for (int x = left; x < right; ++x) row[x + radius] = in[x] ^ neutral;
		int span = 1;
		for (int dy = static_cast<int>(extent.size()) - 1; dy >= 0; --dy) {
			int half = extent[dy];
			while (2 * span <= 2 * half + 1) {
				for (int x = 0; x <= stride - 2 * span; ++x)
					row[x] = std::max(row[x], row[x + span]);
				span *= 2;
			}
			auto accumulate = [&](int target) {
				if (target < 0 || target >= h) return;
				auto *out = dst.data() + static_cast<size_t>(target) * w;
				auto const *first = row.data() + radius - half;
				auto const *second = first + (2 * half + 1 - span);
				int end = std::min(w, right + half);
				for (int x = std::max(0, left - half); x < end; ++x)
					out[x] = std::max(out[x], std::max(first[x], second[x]));
			};
			accumulate(y - dy);
			if (dy) accumulate(y + dy);
		}
	}
	if (erode) {
		// Outside the canvas is transparent. Every disk crossing an edge
		// therefore has zero minimum, including on an otherwise solid mask.
		for (int y = 0; y < h; ++y) {
			auto *out = dst.data() + static_cast<size_t>(y) * w;
			for (int x = 0; x < w; ++x)
				out[x] = x < radius || x >= w - radius || y < radius || y >= h - radius ? 0 : 255 - out[x];
		}
	}
	return dst;
}

std::vector<uint8_t> DilateAlpha(std::vector<uint8_t> const& src, int w, int h, int radius) {
	return DiskExtrema(src, w, h, radius, false);
}

std::vector<uint8_t> ErodeAlpha(std::vector<uint8_t> const& src, int w, int h, int radius) {
	return DiskExtrema(src, w, h, radius, true);
}

void CompositeOverPremul(uint8_t *dst_px, RGBA src, BlendMode mode, float opacity, int cx, int cy) {
	float sa = (src.a / 255.f) * opacity;
	if (sa <= 0.f) return;
	if (mode == BlendMode::Dissolve) {
		float rnd = static_cast<float>(HashXY(cx, cy) & 0xFFFFu) / 65535.f;
		if (rnd > sa) return;
		dst_px[0] = src.r;
		dst_px[1] = src.g;
		dst_px[2] = src.b;
		dst_px[3] = 255;
		return;
	}
	if (sa > 1e-6f && (!dst_px[3] || (mode == BlendMode::Normal && sa >= 1.f))) {
		dst_px[0] = src.r;
		dst_px[1] = src.g;
		dst_px[2] = src.b;
		dst_px[3] = ClampByte(sa * 255.f);
		return;
	}
	RGBA dst{dst_px[0], dst_px[1], dst_px[2], dst_px[3]};
	RGBA out = BlendPixel(dst, src, mode, opacity);
	dst_px[0] = out.r;
	dst_px[1] = out.g;
	dst_px[2] = out.b;
	dst_px[3] = out.a;
}

// Normal-over is the common path when panning or dragging a layer. Drawing
// into transparent pixels requires no unpremultiplication. On an opaque base
// the result is opaque and we can interpolate the three channels directly.
void CompositeNormalRow(uint8_t *dst, uint8_t const *src, uint8_t const *mask, int count, float opacity) {
	for (int x = 0; x < count; ++x, src += 4, dst += 4) {
		int a = mask ? (src[3] * mask[x] + 127) / 255 : src[3];
		if (!a) continue;
		if (opacity == 1.f && (a == 255 || (!dst[3] && !mask))) {
			std::memcpy(dst, src, 4);
			continue;
		}
		float alpha = (a / 255.f) * opacity;
		if (!dst[3]) {
			if (alpha <= 1e-6f) std::memset(dst, 0, 4);
			else {
				std::memcpy(dst, src, 3);
				dst[3] = ClampByte(alpha * 255.f);
			}
			continue;
		}
		if (dst[3] == 255) {
			if (opacity == 1.f) {
				for (int channel = 0; channel < 3; ++channel)
					dst[channel] = static_cast<uint8_t>((src[channel] * a + dst[channel] * (255 - a) + 127) / 255);
			}
			else {
				for (int channel = 0; channel < 3; ++channel) {
					float value = (1.f - alpha) * (dst[channel] / 255.f) + alpha * (src[channel] / 255.f);
					dst[channel] = ClampByte(value * 255.f);
				}
			}
			continue;
		}
		// Preserve the operation order of BlendPixel for half-byte round-off.
		float da = dst[3] / 255.f;
		float remaining = (1.f - alpha) * da;
		float out_alpha = alpha + remaining;
		for (int channel = 0; channel < 3; ++channel) {
			float s = src[channel] / 255.f;
			float d = dst[channel] / 255.f;
			float value = remaining * d + alpha * ((1.f - da) * s + da * s);
			dst[channel] = ClampByte(value / out_alpha * 255.f);
		}
		dst[3] = ClampByte(out_alpha * 255.f);
	}
}

} // namespace

CurvesParams::CurvesParams() {
	for (int i = 0; i < 256; ++i)
		rgb[i] = r[i] = g[i] = b[i] = static_cast<uint8_t>(i);
}

void RgbToHsl(float r, float g, float b, float& h, float& s, float& l) {
	float mx = std::max({r, g, b});
	float mn = std::min({r, g, b});
	l = 0.5f * (mx + mn);
	float d = mx - mn;
	if (d <= 1e-6f) {
		h = 0.f;
		s = 0.f;
		return;
	}
	s = l > 0.5f ? d / (2.f - mx - mn) : d / (mx + mn);
	if (mx == r) h = (g - b) / d + (g < b ? 6.f : 0.f);
	else if (mx == g) h = (b - r) / d + 2.f;
	else h = (r - g) / d + 4.f;
	h /= 6.f;
}

void HslToRgb(float h, float s, float l, float& r, float& g, float& b) {
	auto hue2rgb = [](float p, float q, float t) {
		if (t < 0.f) t += 1.f;
		if (t > 1.f) t -= 1.f;
		if (t < 1.f / 6.f) return p + (q - p) * 6.f * t;
		if (t < 0.5f) return q;
		if (t < 2.f / 3.f) return p + (q - p) * (2.f / 3.f - t) * 6.f;
		return p;
	};
	if (s <= 1e-6f) {
		r = g = b = l;
		return;
	}
	float q = l < 0.5f ? l * (1.f + s) : l + s - l * s;
	float p = 2.f * l - q;
	r = hue2rgb(p, q, h + 1.f / 3.f);
	g = hue2rgb(p, q, h);
	b = hue2rgb(p, q, h - 1.f / 3.f);
}

void RgbToHsv(float r, float g, float b, float& h, float& s, float& v) {
	float mx = std::max({r, g, b});
	float mn = std::min({r, g, b});
	v = mx;
	float d = mx - mn;
	s = mx <= 1e-6f ? 0.f : d / mx;
	if (d <= 1e-6f) {
		h = 0.f;
		return;
	}
	if (mx == r) h = (g - b) / d + (g < b ? 6.f : 0.f);
	else if (mx == g) h = (b - r) / d + 2.f;
	else h = (r - g) / d + 4.f;
	h /= 6.f;
}

void HsvToRgb(float h, float s, float v, float& r, float& g, float& b) {
	h = std::fmod(std::fmod(h, 1.f) + 1.f, 1.f);
	float i_f = std::floor(h * 6.f);
	int i = static_cast<int>(i_f) % 6;
	float f = h * 6.f - i_f;
	float p = v * (1.f - s);
	float q = v * (1.f - f * s);
	float t = v * (1.f - (1.f - f) * s);
	switch (i) {
	case 0: r = v; g = t; b = p; break;
	case 1: r = q; g = v; b = p; break;
	case 2: r = p; g = v; b = t; break;
	case 3: r = p; g = q; b = v; break;
	case 4: r = t; g = p; b = v; break;
	default: r = v; g = p; b = q; break;
	}
}

RGBA BlendPixel(RGBA dst, RGBA src, BlendMode mode, float opacity) {
	float sa = (src.a / 255.f) * Clamp01(opacity);
	if (sa <= 0.f) return dst;
	float da = dst.a / 255.f;
	float out_a = sa + da * (1.f - sa);
	if (out_a <= 1e-6f) return {0, 0, 0, 0};

	float sr = src.r / 255.f, sg = src.g / 255.f, sb = src.b / 255.f;
	float dr = dst.r / 255.f, dg = dst.g / 255.f, db = dst.b / 255.f;

	float br = sr, bg = sg, bb = sb;
	if (da > 0.f && mode != BlendMode::Normal && mode != BlendMode::Dissolve) {
		switch (mode) {
		case BlendMode::DarkerColor:
		case BlendMode::LighterColor: {
			int src_value = src.r + src.g + src.b;
			int dst_value = dst.r + dst.g + dst.b;
			if (mode == BlendMode::DarkerColor ? dst_value <= src_value : dst_value >= src_value) {
				br = dr; bg = dg; bb = db;
			}
			break;
		}
		case BlendMode::Hue:
			br = sr; bg = sg; bb = sb;
			SetSat(br, bg, bb, Sat(dr, dg, db));
			SetLum(br, bg, bb, Lum(dr, dg, db));
			break;
		case BlendMode::Saturation:
			br = dr; bg = dg; bb = db;
			SetSat(br, bg, bb, Sat(sr, sg, sb));
			SetLum(br, bg, bb, Lum(dr, dg, db));
			break;
		case BlendMode::Color:
			br = sr; bg = sg; bb = sb;
			SetLum(br, bg, bb, Lum(dr, dg, db));
			break;
		case BlendMode::Luminosity:
			br = dr; bg = dg; bb = db;
			SetLum(br, bg, bb, Lum(sr, sg, sb));
			break;
		default:
			br = BlendChannel(dr, sr, mode);
			bg = BlendChannel(dg, sg, mode);
			bb = BlendChannel(db, sb, mode);
			break;
		}
	}

	// Standard PDF/Photoshop alpha compositing formula:
	// C_out * a_out = (1 - a_s) * a_d * C_d + a_s * ((1 - a_d) * C_s + a_d * B(C_d, C_s))
	float rr = ((1.f - sa) * da * dr + sa * ((1.f - da) * sr + da * br)) / out_a;
	float gg = ((1.f - sa) * da * dg + sa * ((1.f - da) * sg + da * bg)) / out_a;
	float bb_out = ((1.f - sa) * da * db + sa * ((1.f - da) * sb + da * bb)) / out_a;

	return {
		ClampByte(rr * 255.f),
		ClampByte(gg * 255.f),
		ClampByte(bb_out * 255.f),
		ClampByte(out_a * 255.f)
	};
}

// Separable convolution. Keep the horizontally blurred rows only until the
// vertical pass consumes them, so an 8K RGBA image needs at most 33 MiB of
// float scratch space even for the largest supported kernel.
template<int channels>
static std::vector<uint8_t> GaussianBlur(std::vector<uint8_t> const& src, int w, int h, float radius) {
	if (radius <= 0.2f || w <= 0 || h <= 0) return src;
	auto kernel = MakeGaussianKernel(radius);
	int taps = static_cast<int>(kernel.size());
	int half = taps / 2;
	int stride = w * channels;
	int rows = std::min(h, taps);
	std::vector<float> tmp(static_cast<size_t>(stride) * rows);
	std::vector<float> row(stride + 2 * half * channels);
	std::vector<uint8_t> dst(static_cast<size_t>(stride) * h, 0);

	auto blur_row = [&](int y) {
		auto const *in = src.data() + static_cast<size_t>(y) * stride;
		auto *center = row.data() + half * channels;
		if constexpr (channels == 1) {
			std::copy_n(in, w, center);
		}
		else {
			// Premultiply once before blurring to avoid dark edges around transparency.
			for (int i = 0; i < stride; i += 4) {
				float alpha = in[i + 3] / 255.f;
				center[i] = in[i] * alpha;
				center[i + 1] = in[i + 1] * alpha;
				center[i + 2] = in[i + 2] * alpha;
				center[i + 3] = in[i + 3];
			}
		}
		// Extend the edge pixels once, then accumulate contiguous spans in
		// kernel order to keep the same rounding as the per-pixel calculation.
		for (int i = 0; i < half * channels; i += channels) {
			std::copy_n(center, channels, row.data() + i);
			std::copy_n(center + stride - channels, channels, center + stride + i);
		}
		auto *out = tmp.data() + static_cast<size_t>(y % rows) * stride;
		std::fill_n(out, stride, 0.f);
		for (int k = 0; k < taps; ++k) {
			float weight = kernel[k];
			auto const *sample = row.data() + k * channels;
			for (int i = 0; i < stride; ++i) out[i] += sample[i] * weight;
		}
	};

	int next_row = 0;
	for (int y = 0; y < h; ++y) {
		while (next_row <= y + half && next_row < h) blur_row(next_row++);
		std::fill_n(row.begin(), stride, 0.f);
		for (int k = -half; k <= half; ++k) {
			int sy = std::clamp(y + k, 0, h - 1);
			auto const *in = tmp.data() + static_cast<size_t>(sy % rows) * stride;
			float weight = kernel[k + half];
			for (int i = 0; i < stride; ++i) row[i] += in[i] * weight;
		}
		auto *out = dst.data() + static_cast<size_t>(y) * stride;
		if constexpr (channels == 1) {
			for (int i = 0; i < stride; ++i) out[i] = ClampByte(row[i]);
		}
		else {
			for (int i = 0; i < stride; i += 4) {
				out[i + 3] = ClampByte(row[i + 3]);
				if (!out[i + 3]) continue;
				float inv_alpha = 255.f / row[i + 3];
				out[i] = ClampByte(row[i] * inv_alpha);
				out[i + 1] = ClampByte(row[i + 1] * inv_alpha);
				out[i + 2] = ClampByte(row[i + 2] * inv_alpha);
			}
		}
	}
	return dst;
}

std::vector<uint8_t> GaussianBlurAlpha(std::vector<uint8_t> const& src, int w, int h, float radius) {
	return GaussianBlur<1>(src, w, h, radius);
}

std::vector<uint8_t> GaussianBlurRGBA(std::vector<uint8_t> const& src, int w, int h, float radius) {
	return GaussianBlur<4>(src, w, h, radius);
}

std::vector<uint8_t> ResampleRGBA(std::vector<uint8_t> const& src, int sw, int sh,
	int dw, int dh, ResampleMethod method, RectI region) {
	if (dw <= 0 || dh <= 0 || sw <= 0 || sh <= 0 || src.size() / 4 < size_t(sw) * sh) return {};
	if (region.Empty()) region = {0, 0, dw, dh};
	if (region.x < 0 || region.y < 0 || region.x > dw - region.w || region.y > dh - region.h) return {};
	if (dw == sw && dh == sh && region.w == sw && region.h == sh) return src;
	std::vector<uint8_t> dst(static_cast<size_t>(region.w) * region.h * 4);
	if (dw == sw && dh == sh) {
		for (int y = 0; y < region.h; ++y) {
			auto *line = src.data() + (size_t(y + region.y) * sw + region.x) * 4;
			std::memcpy(dst.data() + size_t(y) * region.w * 4, line, size_t(region.w) * 4);
		}
		return dst;
	}

	auto sample_premul = [&](int x, int y, float out[4]) {
		x = std::clamp(x, 0, sw - 1);
		y = std::clamp(y, 0, sh - 1);
		size_t o = (static_cast<size_t>(y) * sw + x) * 4;
		float a = src[o + 3] / 255.f;
		out[0] = src[o] * a;
		out[1] = src[o + 1] * a;
		out[2] = src[o + 2] * a;
		out[3] = src[o + 3];
	};

	for (int y = 0; y < region.h; ++y) {
		float fy = (static_cast<float>(region.y + y) + 0.5f) * static_cast<float>(sh) / dh - 0.5f;
		for (int x = 0; x < region.w; ++x) {
			float fx = (static_cast<float>(region.x + x) + 0.5f) * static_cast<float>(sw) / dw - 0.5f;
			size_t doff = (static_cast<size_t>(y) * region.w + x) * 4;

			if (method == ResampleMethod::Nearest) {
				int sx = std::clamp(static_cast<int>(std::lround(fx)), 0, sw - 1);
				int sy = std::clamp(static_cast<int>(std::lround(fy)), 0, sh - 1);
				std::memcpy(&dst[doff], &src[(static_cast<size_t>(sy) * sw + sx) * 4], 4);
				continue;
			}

			float acc[4] = {0, 0, 0, 0};
			if (method == ResampleMethod::Bilinear) {
				int x0 = static_cast<int>(std::floor(fx));
				int y0 = static_cast<int>(std::floor(fy));
				float tx = fx - x0, ty = fy - y0;
				float p00[4], p10[4], p01[4], p11[4];
				sample_premul(x0, y0, p00);
				sample_premul(x0 + 1, y0, p10);
				sample_premul(x0, y0 + 1, p01);
				sample_premul(x0 + 1, y0 + 1, p11);
				for (int c = 0; c < 4; ++c) {
					float top = p00[c] * (1.f - tx) + p10[c] * tx;
					float bot = p01[c] * (1.f - tx) + p11[c] * tx;
					acc[c] = top * (1.f - ty) + bot * ty;
				}
			}
			else {
				int ix = static_cast<int>(std::floor(fx));
				int iy = static_cast<int>(std::floor(fy));
				float wsum = 0.f;
				for (int j = -1; j <= 2; ++j) {
					float wy = CubicWeight(fy - (iy + j));
					for (int i = -1; i <= 2; ++i) {
						float wx = CubicWeight(fx - (ix + i));
						float w = wx * wy;
						float p[4];
						sample_premul(ix + i, iy + j, p);
						for (int c = 0; c < 4; ++c) acc[c] += p[c] * w;
						wsum += w;
					}
				}
				if (wsum > 1e-6f) {
					for (int c = 0; c < 4; ++c) acc[c] /= wsum;
				}
			}

			uint8_t oa = ClampByte(acc[3]);
			dst[doff + 3] = oa;
			if (oa > 0 && acc[3] > 1e-3f) {
				float inv_a = 255.f / acc[3];
				dst[doff] = ClampByte(acc[0] * inv_a);
				dst[doff + 1] = ClampByte(acc[1] * inv_a);
				dst[doff + 2] = ClampByte(acc[2] * inv_a);
			}
		}
	}
	return dst;
}

// Compare against the pixels produced on the original machine. Re-rendering
// with a different font installation would otherwise make a saved layer stale.
uint32_t RasterChecksum(int width, int height, std::vector<uint8_t> const& pixels) {
	uint32_t checksum = uint32_t(width) * 65537u + uint32_t(height);
	for (auto pixel : pixels) checksum = (checksum ^ pixel) * 16777619u;
	return checksum ? checksum : 1;
}

// Sample the overlap in the original image's coordinate system. Even a
// panorama filling a tall, thin frame only allocates the visible rectangle.
std::vector<uint8_t> RenderFrame(FrameContent const& frame, RectI image, int width, int height,
	ResampleMethod method) {
	if (frame.source && (frame.rotation || frame.offset_x || frame.offset_y))
		return RenderOrientedFrame(frame, image, width, height, method);
	int x0 = std::max(0, image.x), y0 = std::max(0, image.y);
	int x1 = std::min(width, image.Right()), y1 = std::min(height, image.Bottom());
	if (!frame.source || x1 <= x0 || y1 <= y0) return std::vector<uint8_t>(size_t(width) * height * 4);
	RectI region{frame.flip_horizontal ? image.Right() - x1 : x0 - image.x,
		frame.flip_vertical ? image.Bottom() - y1 : y0 - image.y, x1 - x0, y1 - y0};
	auto sampled = ResampleRGBA(*frame.source, frame.source_width, frame.source_height,
		image.w, image.h, method, region);
	if (sampled.empty()) return {};
	if (frame.flip_horizontal) {
		for (int y = 0; y < region.h; ++y) {
			auto *row = sampled.data() + size_t(y) * region.w * 4;
			for (int x = 0; x < region.w / 2; ++x)
				std::swap_ranges(row + x * 4, row + x * 4 + 4, row + (region.w - 1 - x) * 4);
		}
	}
	if (frame.flip_vertical) {
		for (int y = 0; y < region.h / 2; ++y) {
			auto *row = sampled.data() + size_t(y) * region.w * 4;
			std::swap_ranges(row, row + region.w * 4, sampled.data() + size_t(region.h - 1 - y) * region.w * 4);
		}
	}
	if (region.w == width && region.h == height) return sampled;
	std::vector<uint8_t> result(size_t(width) * height * 4);
	for (int y = 0; y < region.h; ++y)
		std::memcpy(result.data() + (size_t(y0 + y) * width + x0) * 4,
			sampled.data() + size_t(y) * region.w * 4, size_t(region.w) * 4);
	return result;
}

// ============================================================================
// VectorPath
// ============================================================================
std::vector<PointF> VectorPath::Flatten(int subdivisions) const {
	std::vector<PointF> pts;
	if (anchors.empty()) return pts;
	if (anchors.size() == 1) {
		pts.push_back(anchors[0].pt);
		return pts;
	}
	size_t count = closed ? anchors.size() : anchors.size() - 1;
	for (size_t i = 0; i < count; ++i) {
		auto const& a = anchors[i];
		auto const& b = anchors[(i + 1) % anchors.size()];
		PointF p0 = a.pt;
		PointF p1 = a.has_out ? a.out_ctrl : a.pt;
		PointF p2 = b.has_in ? b.in_ctrl : b.pt;
		PointF p3 = b.pt;
		int steps = (a.has_out || b.has_in) ? std::max(4, subdivisions) : 1;
		for (int s = 0; s < steps; ++s) {
			float t = static_cast<float>(s) / steps;
			float u = 1.f - t;
			float x = u * u * u * p0.x + 3 * u * u * t * p1.x + 3 * u * t * t * p2.x + t * t * t * p3.x;
			float y = u * u * u * p0.y + 3 * u * u * t * p1.y + 3 * u * t * t * p2.y + t * t * t * p3.y;
			pts.push_back({x, y});
		}
	}
	if (!closed) pts.push_back(anchors.back().pt);
	return pts;
}

// ============================================================================
// SelectionMask
// ============================================================================
void SelectionMask::Reset(int w, int h) {
	width = std::max(0, w);
	height = std::max(0, h);
	active = false;
	alpha.assign(static_cast<size_t>(width) * height, 0);
	last_alpha.clear();
}

void SelectionMask::Clear() {
	if (active) last_alpha = alpha;
	active = false;
	std::fill(alpha.begin(), alpha.end(), static_cast<uint8_t>(0));
}

void SelectionMask::SelectAll() {
	if (width <= 0 || height <= 0) return;
	alpha.assign(static_cast<size_t>(width) * height, 255);
	active = true;
}

void SelectionMask::Reselect() {
	if (last_alpha.size() == static_cast<size_t>(width) * height) {
		alpha = last_alpha;
		UpdateActiveFlag();
	}
}

void SelectionMask::Invert() {
	if (width <= 0 || height <= 0) return;
	if (!active) {
		SelectAll();
		return;
	}
	for (auto& v : alpha) v = static_cast<uint8_t>(255 - v);
	UpdateActiveFlag();
}

void SelectionMask::UpdateActiveFlag() {
	active = std::any_of(alpha.begin(), alpha.end(), [](uint8_t v) { return v > 0; });
}

void SelectionMask::CombineMask(std::vector<uint8_t> const& incoming, SelectionOp op) {
	if (incoming.size() != static_cast<size_t>(width) * height) return;
	if (op == SelectionOp::Replace || !active) {
		if (op == SelectionOp::Subtract) {
			Clear();
			return;
		}
		alpha = incoming;
	}
	else if (op == SelectionOp::Add) {
		for (size_t i = 0; i < alpha.size(); ++i)
			alpha[i] = std::max(alpha[i], incoming[i]);
	}
	else if (op == SelectionOp::Subtract) {
		for (size_t i = 0; i < alpha.size(); ++i)
			alpha[i] = static_cast<uint8_t>(std::max(0, static_cast<int>(alpha[i]) - incoming[i]));
	}
	else if (op == SelectionOp::Intersect) {
		for (size_t i = 0; i < alpha.size(); ++i)
			alpha[i] = static_cast<uint8_t>((static_cast<int>(alpha[i]) * incoming[i] + 127) / 255);
	}
	UpdateActiveFlag();
}

void SelectionMask::SetRect(RectI rect, SelectionOp op, int feather) {
	if (width <= 0 || height <= 0) return;
	std::vector<uint8_t> inc(static_cast<size_t>(width) * height, 0);
	int x0 = std::clamp(rect.x, 0, width);
	int y0 = std::clamp(rect.y, 0, height);
	int x1 = std::clamp(rect.Right(), 0, width);
	int y1 = std::clamp(rect.Bottom(), 0, height);
	for (int y = y0; y < y1; ++y)
		std::fill_n(inc.data() + static_cast<size_t>(y) * width + x0, x1 - x0, static_cast<uint8_t>(255));
	if (feather > 0) inc = GaussianBlurAlpha(inc, width, height, static_cast<float>(feather));
	CombineMask(inc, op);
}

void SelectionMask::SetEllipse(RectI rect, SelectionOp op, int feather, bool antialias) {
	if (width <= 0 || height <= 0 || rect.Empty()) return;
	std::vector<uint8_t> inc(static_cast<size_t>(width) * height, 0);
	float cx = rect.x + rect.w * 0.5f;
	float cy = rect.y + rect.h * 0.5f;
	float rx = std::max(0.5f, rect.w * 0.5f);
	float ry = std::max(0.5f, rect.h * 0.5f);
	int x0 = std::clamp(rect.x - 1, 0, width);
	int y0 = std::clamp(rect.y - 1, 0, height);
	int x1 = std::clamp(rect.Right() + 1, 0, width);
	int y1 = std::clamp(rect.Bottom() + 1, 0, height);
	for (int y = y0; y < y1; ++y) {
		for (int x = x0; x < x1; ++x) {
			float dx = (x + 0.5f - cx) / rx;
			float dy = (y + 0.5f - cy) / ry;
			float d = std::hypot(dx, dy);
			if (!antialias) {
				if (d <= 1.f) inc[static_cast<size_t>(y) * width + x] = 255;
			}
			else {
				float grad = std::hypot(dx / rx, dy / ry);
				float px_dist = grad > 1e-6f ? (d - 1.f) / grad : (d - 1.f) * std::min(rx, ry);
				float cov = Clamp01(0.5f - px_dist);
				inc[static_cast<size_t>(y) * width + x] = ClampByte(cov * 255.f);
			}
		}
	}
	if (feather > 0) inc = GaussianBlurAlpha(inc, width, height, static_cast<float>(feather));
	CombineMask(inc, op);
}

void SelectionMask::SetPolygon(std::vector<PointF> const& pts, SelectionOp op, int feather, bool antialias) {
	if (width <= 0 || height <= 0 || pts.size() < 3) return;
	std::vector<uint8_t> inc(static_cast<size_t>(width) * height, 0);
	float min_x = pts[0].x, max_x = pts[0].x, min_y = pts[0].y, max_y = pts[0].y;
	for (auto const& p : pts) {
		min_x = std::min(min_x, p.x); max_x = std::max(max_x, p.x);
		min_y = std::min(min_y, p.y); max_y = std::max(max_y, p.y);
	}
	int x0 = std::clamp(static_cast<int>(std::floor(min_x)) - 1, 0, width);
	int y0 = std::clamp(static_cast<int>(std::floor(min_y)) - 1, 0, height);
	int x1 = std::clamp(static_cast<int>(std::ceil(max_x)) + 1, 0, width);
	int y1 = std::clamp(static_cast<int>(std::ceil(max_y)) + 1, 0, height);

	// 2x2 supersampled scanline fill when antialias is enabled
	int samples = antialias ? 2 : 1;
	std::vector<float> xs;
	for (int y = y0; y < y1; ++y) {
		for (int sy = 0; sy < samples; ++sy) {
			float py = y + (sy + 0.5f) / samples;
			xs.clear();
			for (size_t i = 0, j = pts.size() - 1; i < pts.size(); j = i++) {
				float yi = pts[i].y, yj = pts[j].y;
				if ((yi <= py && yj > py) || (yj <= py && yi > py)) {
					float t = (py - yi) / (yj - yi);
					xs.push_back(pts[i].x + t * (pts[j].x - pts[i].x));
				}
			}
			std::sort(xs.begin(), xs.end());
			for (size_t k = 0; k + 1 < xs.size(); k += 2) {
				int sx0 = std::clamp(static_cast<int>(std::floor(xs[k])), x0, x1);
				int sx1 = std::clamp(static_cast<int>(std::ceil(xs[k + 1])), x0, x1);
				for (int x = sx0; x < sx1; ++x) {
					float left = std::max(static_cast<float>(x), xs[k]);
					float right = std::min(static_cast<float>(x + 1), xs[k + 1]);
					float cov = std::max(0.f, right - left) / samples;
					int val = inc[static_cast<size_t>(y) * width + x] + static_cast<int>(std::lround(cov * 255.f));
					inc[static_cast<size_t>(y) * width + x] = static_cast<uint8_t>(std::min(255, val));
				}
			}
		}
	}
	if (feather > 0) inc = GaussianBlurAlpha(inc, width, height, static_cast<float>(feather));
	CombineMask(inc, op);
}

void SelectionMask::Feather(int radius) {
	if (!active || radius <= 0) return;
	alpha = GaussianBlurAlpha(alpha, width, height, static_cast<float>(radius));
	UpdateActiveFlag();
}

void SelectionMask::Expand(int px) {
	if (!active || px <= 0) return;
	alpha = DilateAlpha(alpha, width, height, px);
	UpdateActiveFlag();
}

void SelectionMask::Contract(int px) {
	if (!active || px <= 0) return;
	alpha = ErodeAlpha(alpha, width, height, px);
	UpdateActiveFlag();
}

// Only the first and last non-transparent pixel of each row affect its bounds.
static RectI AlphaBounds(int x0, int y0, int x1, int y1, auto has_alpha) {
	int left = x1, top = y1, right = x0, bottom = y0;
	for (int y = y0; y < y1; ++y) {
		int begin = x0, end = x1;
		while (begin < end && !has_alpha(begin, y)) ++begin;
		if (begin >= end) continue;
		while (!has_alpha(end - 1, y)) --end;
		left = std::min(left, begin);
		top = std::min(top, y);
		right = std::max(right, end);
		bottom = y + 1;
	}
	if (left >= right || top >= bottom) return {};
	return {left, top, right - left, bottom - top};
}

RectI SelectionMask::Bounds() const {
	if (!active) return {};
	return AlphaBounds(0, 0, width, height, [&](int x, int y) {
		return alpha[static_cast<size_t>(y) * width + x] != 0;
	});
}

uint8_t SelectionMask::Sample(int x, int y) const {
	if (!active) return 255;
	if (x < 0 || y < 0 || x >= width || y >= height) return 0;
	return alpha[static_cast<size_t>(y) * width + x];
}

// ============================================================================
// Document creation & history
// ============================================================================
Document Document::CreateBlank(std::string title, int w, int h, int dpi_val,
	std::optional<RGBA> bg_fill, std::string layer_name) {
	Document doc;
	doc.name = std::move(title);
	doc.width = std::clamp(w, 1, 8192);
	doc.height = std::clamp(h, 1, 8192);
	doc.dpi = std::clamp(dpi_val, 1, 1200);
	doc.selection.Reset(doc.width, doc.height);

	Layer layer;
	layer.id = doc.next_layer_id++;
	layer.name = std::move(layer_name);
	layer.width = doc.width;
	layer.height = doc.height;
	layer.rgba.assign(static_cast<size_t>(doc.width) * doc.height * 4, 0);
	if (bg_fill) {
		for (size_t i = 0; i < static_cast<size_t>(doc.width) * doc.height; ++i) {
			layer.rgba[i * 4] = bg_fill->r;
			layer.rgba[i * 4 + 1] = bg_fill->g;
			layer.rgba[i * 4 + 2] = bg_fill->b;
			layer.rgba[i * 4 + 3] = bg_fill->a;
		}
	}
	doc.layers.push_back(std::move(layer));
	doc.active_layer = 0;
	doc.PushHistory("New");
	return doc;
}

Document Document::CreateFromImage(std::string title, int w, int h,
	std::vector<uint8_t> rgba, std::string layer_name, int dpi_val) {
	Document doc;
	doc.name = std::move(title);
	doc.dpi = std::clamp(dpi_val, 1, 1200);
	if (w < 1 || h < 1 || rgba.size() != static_cast<size_t>(w) * h * 4)
		return CreateBlank(doc.name, 1, 1, doc.dpi, std::nullopt, std::move(layer_name));
	double scale = std::min(1.0, 8192.0 / std::max(w, h));
	doc.width = std::max(1, static_cast<int>(std::lround(w * scale)));
	doc.height = std::max(1, static_cast<int>(std::lround(h * scale)));
	doc.selection.Reset(doc.width, doc.height);

	Layer layer;
	layer.id = doc.next_layer_id++;
	layer.name = std::move(layer_name);
	layer.width = doc.width;
	layer.height = doc.height;
	layer.rgba = scale == 1.0 ? std::move(rgba)
		: ResampleRGBA(rgba, w, h, doc.width, doc.height, ResampleMethod::Bilinear);
	doc.layers.push_back(std::move(layer));
	doc.active_layer = 0;
	doc.PushHistory("Open");
	return doc;
}

// Count shared pixel buffers only once. Keep the current state and one undo
// even if two large canvases by themselves exceed the soft memory budget.
static size_t HistoryToDrop(std::vector<DocumentSnapshot> const& history) {
	constexpr size_t budget = 512 * 1024 * 1024;
	size_t bytes = 0;
	std::unordered_set<void const *> counted;
	for (size_t i = history.size(); i > 0; --i) {
		if (history.size() - i == Document::kMaxHistory) return i;
		auto const& snap = history[i - 1];
		if (snap.photoshop_source && counted.insert(snap.photoshop_source.get()).second)
			bytes += snap.photoshop_source->size();
		if (counted.insert(snap.selection.get()).second)
			bytes += snap.selection->alpha.size() + snap.selection->last_alpha.size();
		for (auto const& [name, channel] : snap.saved_selections) {
			if (counted.insert(channel.get()).second) bytes += channel->alpha.size() + channel->last_alpha.size();
		}
		for (auto const& layer : snap.layers) {
			if (counted.insert(layer.get()).second)
				bytes += layer->rgba.size() + layer->mask.size();
			if (layer->frame && layer->frame->source && counted.insert(layer->frame->source.get()).second)
				bytes += layer->frame->source->size();
		}
		if (bytes > budget && history.size() - i >= 2) return i;
	}
	return 0;
}

bool CanClipTo(Layer const& layer, Layer const& below) {
	return !layer.is_reference && !layer.is_group && !below.is_group && !below.is_reference &&
		layer.parent_group_id == below.parent_group_id && (below.clipped || !below.IsAdjustment());
}

static bool EditableGradient(Layer const& layer) {
	return layer.adjustment.kind == AdjustmentKind::Gradient && layer.adjustment.values[11] != 0;
}

static bool GradientMaskChanged(Layer const& before, Layer const& after, int width, int height) {
	if (!EditableGradient(after) || before.adjustment != after.adjustment) return false;
	// A mask transform can expand the layer's backing store. Those new pixels
	// also need the fill for a document-aligned gradient.
	if (before.x != after.x || before.y != after.y || before.width != after.width || before.height != after.height)
		return true;
	if (after.adjustment.values[9]) return false;
	if (before.has_mask == after.has_mask && before.mask_enabled == after.mask_enabled && before.mask == after.mask)
		return false;
	auto a = GradientBounds(before, width, height);
	auto b = GradientBounds(after, width, height);
	return a.x != b.x || a.y != b.y || a.w != b.w || a.h != b.h;
}

void Document::PushHistory(std::string const& action) {
	if (previewing_filter) return;
	// A reorder or deletion may separate a clipping chain from its base.
	for (size_t i = 0; i < layers.size(); ++i) {
		if (layers[i].clipped && (!i || !CanClipTo(layers[i], layers[i - 1]))) layers[i].clipped = false;
	}
	if (history_index + 1 < static_cast<int>(history.size()))
		history.erase(history.begin() + history_index + 1, history.end());
	if (history_brush_index > history_index) history_brush_index = 0;
	DocumentSnapshot snap;
	snap.action_name = action;
	snap.photoshop_source = photoshop_source;
	snap.width = width;
	snap.height = height;
	snap.dpi = dpi;
	// Snapshots own immutable copies. A new brush stroke should only allocate
	// storage for the painted layer, not every visible and hidden layer.
	auto const *prev = history.empty() ? nullptr : &history.back();
	snap.layers.reserve(layers.size());
	for (auto& layer : layers) {
		if (layer.frame && (!layer.has_mask || layer.is_group || layer.is_reference || layer.IsParametric() || layer.text_meta.active))
			layer.frame.reset();
		if (prev) {
			auto match = std::find_if(prev->layers.begin(), prev->layers.end(),
				[&](auto const& old) { return old->id == layer.id; });
			if (match != prev->layers.end() && **match == layer) {
				snap.layers.push_back(*match);
				continue;
			}
			// A direct pixel or mask edit supersedes the frame source. A frame
			// operation supplies a new immutable placement instead.
			if (layer.frame && match != prev->layers.end() && (*match)->frame == layer.frame) {
				auto const& old = **match;
				if (old.width != layer.width || old.height != layer.height || old.rgba != layer.rgba || old.mask != layer.mask)
					layer.frame.reset();
			}
			// Mask painting and transforms update only their dirty regions while
			// dragging. Resolve a changed alignment box once on commit, before
			// saving either the gradient cache or the undo state.
			if (match != prev->layers.end() && prev->width == width && prev->height == height &&
				GradientMaskChanged(**match, layer, width, height)) UpdateFillLayer(layer);
		}
		snap.layers.push_back(std::make_shared<Layer const>(layer));
	}
	snap.active_layer = active_layer;
	snap.editing_mask = editing_mask;
	snap.selection = prev && *prev->selection == selection ? prev->selection : std::make_shared<SelectionMask const>(selection);
	snap.saved_selections = saved_selections;
	snap.guides_x = guides_x;
	snap.guides_y = guides_y;
	snap.paths = paths;
	snap.active_path = active_path;
	history.push_back(std::move(snap));
	if (auto count = HistoryToDrop(history)) {
		history.erase(history.begin(), history.begin() + count);
		history_brush_index = std::max(0, history_brush_index - static_cast<int>(count));
	}
	history_index = static_cast<int>(history.size()) - 1;
}

bool Document::JumpToHistory(int index) {
	if (index < 0 || index >= static_cast<int>(history.size())) return false;
	auto const& snap = history[static_cast<size_t>(index)];
	photoshop_source = snap.photoshop_source;
	width = snap.width;
	height = snap.height;
	dpi = snap.dpi;
	layers.resize(snap.layers.size());
	for (size_t i = 0; i < layers.size(); ++i) layers[i] = *snap.layers[i];
	active_layer = std::clamp(snap.active_layer, 0, std::max(0, static_cast<int>(layers.size()) - 1));
	editing_mask = snap.editing_mask;
	selection = *snap.selection;
	saved_selections = snap.saved_selections;
	guides_x = snap.guides_x;
	guides_y = snap.guides_y;
	paths = snap.paths;
	active_path = snap.active_path;
	history_index = index;
	return true;
}

bool Document::Undo() {
	if (!CanUndo()) return false;
	return JumpToHistory(history_index - 1);
}

bool Document::Redo() {
	if (!CanRedo()) return false;
	return JumpToHistory(history_index + 1);
}

// ============================================================================
// Layer management
// ============================================================================
Layer *Document::ActiveLayer() {
	if (active_layer < 0 || active_layer >= static_cast<int>(layers.size())) return nullptr;
	return &layers[static_cast<size_t>(active_layer)];
}

Layer const *Document::ActiveLayer() const {
	if (active_layer < 0 || active_layer >= static_cast<int>(layers.size())) return nullptr;
	return &layers[static_cast<size_t>(active_layer)];
}

static bool VisibleInStack(std::span<Layer const> stack, size_t index) {
	auto const& l = stack[index];
	if (!l.visible) return false;
	int parent = l.parent_group_id;
	for (size_t i = index + 1; parent && i < stack.size(); ++i) {
		if (stack[i].id != parent) continue;
		if (!stack[i].visible) return false;
		parent = stack[i].parent_group_id;
	}
	return true;
}

bool Document::IsLayerVisibleInHierarchy(int index) const {
	return index >= 0 && index < static_cast<int>(layers.size()) && VisibleInStack(layers, index);
}

// A folder follows its contiguous subtree in bottom-to-top stacking order.
// The same span is moved or copied whether the folder is expanded or collapsed.
int Document::LayerRangeStart(int index) const {
	if (index < 0 || index >= static_cast<int>(layers.size())) return -1;
	if (!layers[index].is_group) return index;
	std::unordered_set<int> groups{layers[index].id};
	while (index > 0 && groups.count(layers[index - 1].parent_group_id)) {
		--index;
		if (layers[index].is_group) groups.insert(layers[index].id);
	}
	return index;
}

// Expand selected sibling rows in stacking order. A folder owns its whole
// subtree, including collapsed and invisible children. Reject stale selections
// rather than applying an operation to a surviving subset.
std::vector<int> Document::LayerSelectionIndices(std::span<int const> selected_ids) const {
	auto const *active = ActiveLayer();
	if (!active || active->is_reference) return {};
	if (selected_ids.empty()) selected_ids = {&active->id, 1};
	std::unordered_set<int> remaining(selected_ids.begin(), selected_ids.end());
	if (!remaining.contains(active->id)) return {};
	std::vector<int> result;
	for (int i = int(layers.size()) - 1; i >= 0 && !remaining.empty(); --i) {
		auto const& root = layers[i];
		if (!remaining.erase(root.id)) continue;
		if (root.is_reference || root.parent_group_id != active->parent_group_id) return {};
		int first = LayerRangeStart(i);
		for (int j = i; j >= first; --j) result.push_back(j);
		i = first;
	}
	if (!remaining.empty()) return {};
	std::reverse(result.begin(), result.end());
	return result;
}

static int NewLayerPosition(std::vector<Layer>& layers, int after, Layer& layer, bool enter_group) {
	if (after < 0 || layers.empty()) return 0;
	after = std::min(after, static_cast<int>(layers.size()) - 1);
	auto& target = layers[after];
	if (enter_group && target.is_group) {
		target.group_expanded = true;
		layer.parent_group_id = target.id;
		return after;
	}
	layer.parent_group_id = target.parent_group_id;
	return after + 1;
}

int Document::AddEmptyLayer(std::string const& layer_name, int insert_after) {
	Layer l;
	l.id = next_layer_id++;
	l.name = layer_name.empty() ? ("Layer " + std::to_string(l.id)) : layer_name;
	l.width = width;
	l.height = height;
	l.rgba.assign(static_cast<size_t>(width) * height * 4, 0);
	int pos = NewLayerPosition(layers, insert_after < 0 ? active_layer : insert_after, l, insert_after < 0);
	layers.insert(layers.begin() + pos, std::move(l));
	active_layer = pos;
	editing_mask = false;
	PushHistory("New Layer");
	return pos;
}

void Document::UpdateFillLayer(Layer& layer) const {
	if (!layer.IsFill()) return;
	auto const& settings = layer.adjustment;
	if (settings.kind == AdjustmentKind::Gradient) {
		RenderGradient(layer, width, height);
		return;
	}
	auto const& v = settings.values;
	LayerEffects fx;
	fx.pattern_fg = settings.color;
	fx.pattern_bg = settings.color2;
	fx.pattern = static_cast<LayerEffects::Pattern>(std::clamp(v[0], 0, 5));
	fx.pattern_angle = v[1];
	fx.pattern_scale = std::clamp(v[2], 1, 1000);
	LayerEffects::Paint paint(fx, {0, 0, layer.width, layer.height}, layer.width, layer.height);
	layer.rgba.resize(static_cast<size_t>(layer.width) * layer.height * 4);
	for (int y = 0; y < layer.height; ++y) {
		auto *row = layer.rgba.data() + static_cast<size_t>(y) * layer.width * 4;
		for (int x = 0; x < layer.width; ++x) {
			RGBA c = settings.color;
			if (settings.kind == AdjustmentKind::Pattern) c = paint.Texture(x, y);
			row[x * 4] = c.r;
			row[x * 4 + 1] = c.g;
			row[x * 4 + 2] = c.b;
			row[x * 4 + 3] = c.a;
		}
	}
}

int Document::AddAdjustmentLayer(std::string const& layer_name, LayerAdjustment const& adjustment, int opacity) {
	if (adjustment.kind <= AdjustmentKind::None || adjustment.kind >= AdjustmentKind::Count) return -1;
	Layer layer;
	layer.id = next_layer_id++;
	layer.name = layer_name;
	layer.width = width;
	layer.height = height;
	layer.adjustment = adjustment;
	layer.opacity = std::clamp(opacity, 0, 100);
	layer.has_mask = true;
	if (selection.active) layer.mask = selection.alpha;
	else layer.mask.assign(static_cast<size_t>(width) * height, 255);
	if (layer.IsFill()) UpdateFillLayer(layer);
	else layer.rgba.assign(static_cast<size_t>(width) * height * 4, 0);
	int pos = NewLayerPosition(layers, active_layer, layer, true);
	// Inserting inside an existing clipping group keeps its original base.
	if (pos < static_cast<int>(layers.size()) && layers[pos].clipped) layer.clipped = true;
	layers.insert(layers.begin() + pos, std::move(layer));
	active_layer = pos;
	editing_mask = false;
	if (selection.active) selection.Clear();
	PushHistory(layers[pos].IsFill() ? "New Fill Layer" : "New Adjustment Layer");
	return pos;
}

bool Document::CanToggleClippingMask(int index) const {
	if (index < 0 || index >= static_cast<int>(layers.size()) || layers[index].lock_all) return false;
	return layers[index].clipped || (index > 0 && CanClipTo(layers[index], layers[index - 1]));
}

bool Document::ToggleClippingMask(int index) {
	if (!CanToggleClippingMask(index)) return false;
	bool clip = !layers[index].clipped;
	layers[index].clipped = clip;
	PushHistory(clip ? "Create Clipping Mask" : "Release Clipping Mask");
	return true;
}

int Document::AddImageLayer(std::string const& layer_name, int w, int h,
	std::vector<uint8_t> rgba, int x, int y, bool is_reference, TextMetadata text) {
	Layer l;
	l.id = next_layer_id++;
	l.name = layer_name.empty() ? ("Layer " + std::to_string(l.id)) : layer_name;
	l.x = x;
	l.y = y;
	l.width = std::max(1, w);
	l.height = std::max(1, h);
	l.rgba = std::move(rgba);
	l.rgba.resize(static_cast<size_t>(l.width) * l.height * 4, 0);
	l.is_reference = is_reference;
	l.lock_all = is_reference;
	l.text_meta = std::move(text);

	int pos = is_reference ? 0 : NewLayerPosition(layers, active_layer, l, true);
	layers.insert(layers.begin() + pos, std::move(l));
	if (!is_reference) {
		active_layer = pos;
		editing_mask = false;
		PushHistory(layers[pos].text_meta.active ? "Type" : "Place Image");
	}
	else if (active_layer >= pos) {
		++active_layer;
	}
	return pos;
}

// Crop and Photoshop exchange already own a staged document. Interactive
// commands and recorded actions publish only a complete edit and undo state.
static bool ApplyGeometry(Document& doc, char const *action, auto edit) {
	if (doc.previewing_filter) return edit(doc);
	try {
		Document next = doc;
		next.previewing_filter = true;
		if (!edit(next)) return false;
		next.previewing_filter = false;
		next.PushHistory(action);
		doc = std::move(next);
		return true;
	}
	catch (std::bad_alloc const&) { return false; }
	catch (std::system_error const&) { return false; }
}

bool Document::UpdateFromComposite(std::string title, int w, int h, std::vector<uint8_t> pixels,
	std::string previous_layers, PhotoshopSource source) {
	if (w < 1 || h < 1 || w > 8192 || h > 8192 || pixels.size() != size_t(w) * h * 4) return false;
	auto count = std::count_if(layers.begin(), layers.end(), [](Layer const& l) { return !l.is_reference; });
	if (count + 2 > 4096 || next_layer_id > (1 << 30) - 2) return false;
	return ApplyGeometry(*this, "Update from Photoshop", [&](Document& next) {
		if (!next.ResizeCanvas(w, h, 0, 0)) return false;
		// A newly erased area of the composite should reveal the video.
		next.layers.reserve(next.layers.size() + 2);
		Layer folder;
		folder.id = next.next_layer_id++;
		folder.is_group = true;
		folder.group_expanded = false;
		folder.visible = false;
		folder.name = std::move(previous_layers);
		for (auto& layer : next.layers) {
			if (!layer.is_reference && !layer.parent_group_id) layer.parent_group_id = folder.id;
		}
		next.layers.push_back(std::move(folder));
		auto& result = next.layers.emplace_back();
		result.id = next.next_layer_id++;
		result.name = std::move(title);
		result.width = w;
		result.height = h;
		result.rgba = std::move(pixels);
		next.active_layer = static_cast<int>(next.layers.size()) - 1;
		next.editing_mask = false;
		next.channel_r = next.channel_g = next.channel_b = true;
		next.visible_alpha_channel.clear();
		next.selection.Clear();
		if (source) next.photoshop_source = std::move(source);
		return true;
	});
}

int Document::AddGroup(std::string const& group_name, std::vector<int> const& member_ids) {
	std::unordered_set<int> roots(member_ids.begin(), member_ids.end());
	std::unordered_set<int> members;
	int pos = 0, parent = 0;
	size_t found = 0;
	for (int i = 0; !roots.empty() && i < static_cast<int>(layers.size()); ++i) {
		if (!roots.count(layers[i].id)) continue;
		if (layers[i].is_reference || (found && layers[i].parent_group_id != parent)) return -1;
		parent = layers[i].parent_group_id;
		pos = i + 1;
		++found;
		for (int child = LayerRangeStart(i); child <= i; ++child) members.insert(layers[child].id);
	}
	if (found != roots.size()) return -1;
	Layer g;
	g.id = next_layer_id++;
	g.name = group_name.empty() ? ("Group " + std::to_string(g.id)) : group_name;
	g.is_group = true;
	if (roots.empty()) pos = NewLayerPosition(layers, active_layer, g, true);
	else {
		// Collect nonadjacent siblings at the topmost selected row. Subtrees
		// retain their internal order and only their roots need a new parent.
		g.parent_group_id = parent;
		auto first = std::stable_partition(layers.begin(), layers.begin() + pos,
			[&](Layer const& l) { return !members.count(l.id); });
		for (auto it = first; it != layers.begin() + pos; ++it)
			if (roots.count(it->id)) it->parent_group_id = g.id;
	}
	layers.insert(layers.begin() + pos, std::move(g));
	active_layer = pos;
	editing_mask = false;
	PushHistory(roots.empty() ? "New Group" : "Group Layers");
	return pos;
}

bool Document::UngroupLayer(int index) {
	return index >= 0 && index < static_cast<int>(layers.size()) && layers[index].is_group && DeleteLayer(index);
}

int Document::DuplicateActiveLayer(std::string const& copy_name) {
	auto ids = DuplicateLayers({}, [&](std::string const& name) { return copy_name.empty() ? name + " copy" : copy_name; });
	return ids.empty() ? -1 : active_layer;
}

std::vector<int> Document::DuplicateLayers(std::span<int const> selected_ids,
	std::function<std::string(std::string const&)> const& copy_name) {
	// Duplicating the video reference explicitly makes an editable copy.
	auto indices = selected_ids.empty() && ActiveLayer() && ActiveLayer()->is_reference
		? std::vector<int>{active_layer} : LayerSelectionIndices(selected_ids);
	if (indices.empty()) return {};
	int parent = ActiveLayer()->parent_group_id;
	int insert = indices.back() + 1;
	// Insert one block above the top selected sibling. Map the complete
	// subtree before editing the document so nested folders stay intact.
	std::vector<Layer> copies;
	copies.reserve(indices.size());
	for (int i : indices) copies.push_back(layers[i]);
	std::vector<int> roots;
	std::unordered_map<int, int> new_groups;
	int next = next_layer_id, active = 0;
	for (int j = int(copies.size()) - 1; j >= 0; --j) {
		auto& copy = copies[j];
		if (indices[j] == active_layer) active = j;
		if (copy.is_group) new_groups[copy.id] = next;
		copy.id = next++;
		if (copy.parent_group_id != parent) {
			copy.parent_group_id = new_groups.at(copy.parent_group_id);
			continue;
		}
		copy.name = copy_name ? copy_name(copy.name) : copy.name + " copy";
		copy.is_reference = false;
		copy.lock_all = false;
		if (selected_ids.size() > 1 && (!j || indices[j - 1] != indices[j] - 1)) copy.clipped = false;
		roots.push_back(copy.id);
	}
	std::reverse(roots.begin(), roots.end());
	if (roots.size() > 1)
		while (insert < int(layers.size()) && layers[insert].clipped) ++insert;
	layers.insert(layers.begin() + insert, std::make_move_iterator(copies.begin()), std::make_move_iterator(copies.end()));
	next_layer_id = next;
	active_layer = insert + active;
	editing_mask = false;
	PushHistory(roots.size() > 1 ? "Duplicate Layers" : "Duplicate Layer");
	return roots;
}

bool Document::DeleteLayer(int index) {
	if (index < 0 || index >= static_cast<int>(layers.size())) return false;
	if (layers.size() <= 1) return false;
	auto const& removed = layers[index];
	bool folder = removed.is_group;
	if (!removed.clipped) {
		for (size_t i = index + 1; i < layers.size() && layers[i].clipped; ++i) layers[i].clipped = false;
	}
	if (folder) {
		for (auto& child : layers) {
			if (child.parent_group_id != removed.id) continue;
			child.parent_group_id = removed.parent_group_id;
			child.visible = child.visible && removed.visible;
		}
	}
	layers.erase(layers.begin() + index);
	if (active_layer > index || (active_layer == index && folder)) --active_layer;
	active_layer = std::clamp(active_layer, 0, static_cast<int>(layers.size()) - 1);
	editing_mask = false;
	PushHistory(folder ? "Ungroup Layers" : "Delete Layer");
	return true;
}

bool Document::MoveLayer(int from_index, int to_index) {
	if (from_index < 0 || from_index >= static_cast<int>(layers.size()) || from_index == to_index) return false;
	int parent = layers[from_index].parent_group_id;
	// A one-step move skips an adjacent folder's children. Crossing the first
	// or last sibling moves the item outside its current folder.
	if (to_index == from_index - 1) {
		to_index = LayerRangeStart(from_index) - 1;
		if (parent && (to_index < 0 || layers[to_index].parent_group_id != parent)) {
			to_index = from_index + 1;
			while (to_index < static_cast<int>(layers.size()) && layers[to_index].id != parent) ++to_index;
		}
		return MoveLayer(from_index, to_index, LayerDrop::Below);
	}
	if (to_index == from_index + 1) {
		while (to_index < static_cast<int>(layers.size()) && layers[to_index].id != parent &&
			layers[to_index].parent_group_id != parent) ++to_index;
	}
	return MoveLayer(from_index, to_index, to_index > from_index ? LayerDrop::Above : LayerDrop::Below);
}

bool Document::MoveLayer(int from_index, int target, LayerDrop placement) {
	int start = LayerRangeStart(from_index);
	if (start < 0 || target < 0 || target >= static_cast<int>(layers.size()) || layers[from_index].is_reference)
		return false;
	if (target >= start && target <= from_index) return false; // A folder cannot contain itself.
	auto& dest = layers[target];
	if (dest.is_reference || (placement == LayerDrop::Inside && !dest.is_group)) return false;
	int parent = dest.parent_group_id;
	int gap = target + 1;
	if (placement == LayerDrop::Below) gap = LayerRangeStart(target);
	if (placement == LayerDrop::Inside) {
		parent = dest.id;
		gap = target;
	}
	int count = from_index - start + 1;
	int pos = gap > from_index ? gap - count : gap;
	if (pos == start && parent == layers[from_index].parent_group_id) return false;
	if (placement == LayerDrop::Inside) dest.group_expanded = true;
	layers[from_index].parent_group_id = parent;
	if (pos < start)
		std::rotate(layers.begin() + pos, layers.begin() + start, layers.begin() + from_index + 1);
	else if (pos > start)
		std::rotate(layers.begin() + start, layers.begin() + from_index + 1, layers.begin() + gap);
	active_layer = pos + count - 1;
	PushHistory("Reorder Layer");
	return true;
}

bool Document::MoveLayers(std::span<int const> selected_ids, int target, LayerDrop placement) {
	if (selected_ids.size() < 2) return MoveLayer(active_layer, target, placement);
	auto indices = LayerSelectionIndices(selected_ids);
	if (indices.empty() || target < 0 || target >= int(layers.size()) ||
		std::binary_search(indices.begin(), indices.end(), target)) return false;
	auto& dest = layers[target];
	if (dest.is_reference || (placement == LayerDrop::Inside && !dest.is_group)) return false;
	int parent = placement == LayerDrop::Inside ? dest.id : dest.parent_group_id;
	int gap = placement == LayerDrop::Below ? LayerRangeStart(target) : target + int(placement == LayerDrop::Above);
	int first = gap - int(std::lower_bound(indices.begin(), indices.end(), gap) - indices.begin());
	int old_parent = ActiveLayer()->parent_group_id;
	if (first == indices.front() && parent == old_parent && indices.back() - first + 1 == int(indices.size())) return false;
	for (int i : indices) if (layers[i].lock_all) return false;
	int active = first + int(std::lower_bound(indices.begin(), indices.end(), active_layer) - indices.begin());
	std::vector<Layer> ordered;
	ordered.reserve(layers.size());
	if (placement == LayerDrop::Inside) dest.group_expanded = true;
	size_t skip = 0;
	for (int i = 0; i <= int(layers.size()); ++i) {
		if (i == gap) {
			for (int member : indices) {
				auto& layer = ordered.emplace_back(std::move(layers[member]));
				if (layer.parent_group_id == old_parent) layer.parent_group_id = parent;
			}
		}
		if (i == int(layers.size())) break;
		if (skip < indices.size() && indices[skip] == i) ++skip;
		else ordered.push_back(std::move(layers[i]));
	}
	layers = std::move(ordered);
	active_layer = active;
	editing_mask = false;
	PushHistory("Reorder Layer");
	return true;
}

void Document::EnsureLayerCoversCanvas(Layer& layer) {
	if (layer.is_group) return;
	if (layer.x <= 0 && layer.y <= 0 && layer.x + layer.width >= width && layer.y + layer.height >= height)
		return;
	int nx = std::min(0, layer.x);
	int ny = std::min(0, layer.y);
	int nr = std::max(width, layer.x + layer.width);
	int nb = std::max(height, layer.y + layer.height);
	int nw = nr - nx;
	int nh = nb - ny;
	std::vector<uint8_t> nrgba(static_cast<size_t>(nw) * nh * 4, 0);
	for (int y = 0; y < layer.height; ++y) {
		int ty = y + (layer.y - ny);
		int tx = layer.x - nx;
		std::memcpy(&nrgba[(static_cast<size_t>(ty) * nw + tx) * 4],
			&layer.rgba[static_cast<size_t>(y) * layer.width * 4],
			static_cast<size_t>(layer.width) * 4);
	}
	if (layer.has_mask) {
		std::vector<uint8_t> nmask(static_cast<size_t>(nw) * nh, 255);
		for (int y = 0; y < layer.height; ++y) {
			int ty = y + (layer.y - ny);
			int tx = layer.x - nx;
			std::memcpy(&nmask[static_cast<size_t>(ty) * nw + tx],
				&layer.mask[static_cast<size_t>(y) * layer.width],
				static_cast<size_t>(layer.width));
		}
		layer.mask = std::move(nmask);
	}
	layer.x = nx;
	layer.y = ny;
	layer.width = nw;
	layer.height = nh;
	layer.rgba = std::move(nrgba);
	if (layer.IsFill()) UpdateFillLayer(layer);
}

bool Document::CanMergeLayers(std::span<int const> selected_ids) const {
	if (selected_ids.size() < 2) return false;
	auto indices = LayerSelectionIndices(selected_ids);
	if (indices.empty()) return false;
	bool has_base = false;
	for (size_t j = 0; j < indices.size(); ++j) {
		int i = indices[j];
		auto const& layer = layers[i];
		if (layer.lock_all || (layer.parent_group_id == ActiveLayer()->parent_group_id && !layer.visible)) return false;
		// A partially selected clipping stack must not silently acquire a
		// different base when the other layers are removed.
		if (layer.clipped && (!j || indices[j - 1] != i - 1)) return false;
		if (i + 1 < int(layers.size()) && layers[i + 1].clipped &&
			(j + 1 == indices.size() || indices[j + 1] != i + 1)) return false;
		if (!layer.is_group && !has_base) {
			if (layer.IsAdjustment()) return false;
			has_base = true;
		}
	}
	return has_base;
}

bool Document::MergeLayers(std::span<int const> selected_ids) {
	if (!CanMergeLayers(selected_ids)) return false;
	auto indices = LayerSelectionIndices(selected_ids);
	auto const& top = layers[indices.back()];
	Layer merged;
	merged.name = top.name;
	merged.id = top.id;
	merged.parent_group_id = top.parent_group_id;
	merged.width = width;
	merged.height = height;
	// Render only the requested layers. Temporarily move their storage to
	// avoid a second full copy of the pixel data for nonadjacent siblings.
	std::vector<Layer> stack;
	stack.reserve(indices.size());
	for (int i : indices) stack.push_back(std::move(layers[i]));
	try {
		merged.rgba = CompositeLayers(stack, {0, 0, width, height}, false, false);
	}
	catch (...) {
		for (size_t i = 0; i < stack.size(); ++i) layers[indices[i]] = std::move(stack[i]);
		throw;
	}
	int dest = indices.front();
	size_t next = 0;
	for (int i = dest; i < indices.back(); ++i) {
		if (i == indices[next]) ++next;
		else layers[dest++] = std::move(layers[i]);
	}
	layers[dest] = std::move(merged);
	layers.erase(layers.begin() + dest + 1, layers.begin() + indices.back() + 1);
	active_layer = dest;
	editing_mask = false;
	PushHistory("Merge Layers");
	return true;
}

bool Document::MergeDown(int index) {
	if (index <= 0 || index >= static_cast<int>(layers.size())) return false;
	bool group = layers[index].is_group;
	int start = group ? LayerRangeStart(index) : index - 1;
	if (start == index || layers[index].is_reference || layers[start].is_reference) return false;
	if (!group && (layers[start].is_group || layers[index].parent_group_id != layers[start].parent_group_id))
		return false;
	// A clipped adjustment must see the base pixels when it is baked down.
	if (!group) {
		while (start > 0 && layers[start].clipped && CanClipTo(layers[start], layers[start - 1])) --start;
		if (layers[start].IsAdjustment()) return false;
	}

	// Render only the children. The folder's visibility and parent continue
	// to apply to the resulting layer without being baked into its pixels.
	auto stack = std::span(layers).subspan(start, index - start + (group ? 0 : 1));
	auto merged_rgba = CompositeLayers(stack, {0, 0, width, height}, false, false, !group);
	if (group) layers[start] = std::move(layers[index]);
	auto& dst = layers[start];
	dst.is_group = false;
	dst.x = 0; dst.y = 0;
	dst.width = width; dst.height = height;
	dst.rgba = std::move(merged_rgba);
	dst.opacity = 100; dst.fill_opacity = 100;
	dst.blend_mode = BlendMode::Normal;
	dst.has_mask = false; dst.mask.clear();
	dst.effects.enabled = false;
	dst.text_meta.active = false;
	dst.adjustment = {};
	dst.clipped = false;

	layers.erase(layers.begin() + start + 1, layers.begin() + index + 1);
	active_layer = start;
	editing_mask = false;
	PushHistory(group ? "Merge Group" : "Merge Down");
	return true;
}

void Document::MergeVisible() {
	auto comp = Composite(false, false);
	std::vector<Layer> kept;
	std::unordered_set<int> parents;
	for (size_t i = 0; i < layers.size(); ++i) {
		auto& layer = layers[i];
		if (!layer.is_reference && IsLayerVisibleInHierarchy(static_cast<int>(i)) && !parents.count(layer.id)) continue;
		if (layer.parent_group_id) parents.insert(layer.parent_group_id);
		kept.push_back(std::move(layer));
	}
	Layer merged;
	merged.id = next_layer_id++;
	merged.name = "Merged";
	merged.width = width;
	merged.height = height;
	merged.rgba = std::move(comp);
	kept.push_back(std::move(merged));
	layers = std::move(kept);
	active_layer = static_cast<int>(layers.size()) - 1;
	editing_mask = false;
	PushHistory("Merge Visible");
}

void Document::FlattenImage() {
	auto comp = Composite(false, false);
	std::vector<Layer> kept;
	for (auto& l : layers) {
		if (l.is_reference) kept.push_back(std::move(l));
	}
	Layer flat;
	flat.id = next_layer_id++;
	flat.name = "Background";
	flat.width = width;
	flat.height = height;
	flat.rgba = std::move(comp);
	kept.push_back(std::move(flat));
	layers = std::move(kept);
	active_layer = static_cast<int>(layers.size()) - 1;
	editing_mask = false;
	PushHistory("Flatten Image");
}

void Document::AddLayerMask(int index, bool reveal_all) {
	if (index < 0 || index >= static_cast<int>(layers.size())) return;
	auto& l = layers[static_cast<size_t>(index)];
	if (l.is_group || l.is_reference) return;
	EnsureLayerCoversCanvas(l);
	l.has_mask = true;
	l.mask_enabled = true;
	l.mask.assign(static_cast<size_t>(l.width) * l.height, reveal_all ? 255 : 0);
	if (selection.active) {
		for (int y = 0; y < l.height; ++y) {
			for (int x = 0; x < l.width; ++x) {
				uint8_t s = selection.Sample(l.x + x, l.y + y);
				l.mask[static_cast<size_t>(y) * l.width + x] = reveal_all ? s : static_cast<uint8_t>(255 - s);
			}
		}
	}
	editing_mask = true;
	PushHistory("Add Layer Mask");
}

void Document::DeleteLayerMask(int index, bool apply_first) {
	if (index < 0 || index >= static_cast<int>(layers.size())) return;
	auto& l = layers[static_cast<size_t>(index)];
	if (!l.has_mask || (apply_first && l.IsAdjustment())) return;
	if (apply_first) {
		if (l.IsFill()) l.adjustment = {};
		for (size_t i = 0; i < static_cast<size_t>(l.width) * l.height; ++i) {
			l.rgba[i * 4 + 3] = static_cast<uint8_t>(
				(static_cast<int>(l.rgba[i * 4 + 3]) * l.mask[i] + 127) / 255);
		}
	}
	l.has_mask = false;
	l.mask.clear();
	editing_mask = false;
	PushHistory(apply_first ? "Apply Layer Mask" : "Delete Layer Mask");
}

void Document::InvertLayerMask(int index) {
	if (index < 0 || index >= static_cast<int>(layers.size())) return;
	auto& l = layers[static_cast<size_t>(index)];
	if (!l.has_mask) return;
	for (auto& v : l.mask) v = static_cast<uint8_t>(255 - v);
	PushHistory("Invert Layer Mask");
}

int Document::FindReferenceLayer() const {
	for (size_t i = 0; i < layers.size(); ++i) {
		if (layers[i].is_reference) return static_cast<int>(i);
	}
	return -1;
}

void Document::SetReferenceLayer(int w, int h, std::vector<uint8_t> rgba,
	std::string const& label, bool visible) {
	std::vector<uint8_t> fitted = (w == width && h == height)
		? std::move(rgba)
		: ResampleRGBA(rgba, w, h, width, height, ResampleMethod::Bilinear);
	int idx = FindReferenceLayer();
	if (idx >= 0) {
		auto& l = layers[static_cast<size_t>(idx)];
		l.width = width;
		l.height = height;
		l.x = 0; l.y = 0;
		l.rgba = std::move(fitted);
		l.visible = visible;
		l.name = label;
	}
	else {
		int pos = AddImageLayer(label, width, height, std::move(fitted), 0, 0, true);
		layers[static_cast<size_t>(pos)].visible = visible;
	}
}

// ============================================================================
// Layer styles and compositing
// ============================================================================
LayerEffects::Paint::Paint(LayerEffects const& effects, RectI bounds, int canvas_width, int canvas_height)
: fx(effects) {
	RectI area = fx.gradient_align ? bounds : RectI{0, 0, canvas_width, canvas_height};
	gradient_center = {area.x + area.w * .5f, area.y + area.h * .5f};
	float angle = fx.gradient_angle * kPi / 180.f;
	gradient_direction = {std::cos(angle), -std::sin(angle)};
	float extent = std::abs(gradient_direction.x) * area.w + std::abs(gradient_direction.y) * area.h;
	if (fx.gradient_style == GradientStyle::Radial) extent = static_cast<float>(std::min(area.w, area.h));
	gradient_length = std::max(1.f, extent) * std::max(1, fx.gradient_scale) * .005f;
	if (fx.pattern_link) pattern_origin = {static_cast<float>(bounds.x), static_cast<float>(bounds.y)};
	angle = fx.pattern_angle * kPi / 180.f;
	float frequency = 100.f / (16 * std::max(1, fx.pattern_scale));
	pattern_direction = {std::cos(angle) * frequency, -std::sin(angle) * frequency};
}

static RGBA InterpolateColor(RGBA a, RGBA b, float t) {
	return {ClampByte(a.r + (b.r - a.r) * t), ClampByte(a.g + (b.g - a.g) * t),
		ClampByte(a.b + (b.b - a.b) * t), ClampByte(a.a + (b.a - a.a) * t)};
}

RGBA LayerEffects::Paint::Gradient(int x, int y) const {
	float dx = x + .5f - gradient_center.x, dy = y + .5f - gradient_center.y;
	float u = (dx * gradient_direction.x + dy * gradient_direction.y) / gradient_length;
	float v = (dy * gradient_direction.x - dx * gradient_direction.y) / gradient_length;
	float t = 0;
	switch (fx.gradient_style) {
	case GradientStyle::Linear: t = (1 + u) * .5f; break;
	case GradientStyle::Radial: t = std::sqrt(u * u + v * v); break;
	case GradientStyle::Reflected: t = std::abs(u); break;
	case GradientStyle::Diamond: t = std::abs(u) + std::abs(v); break;
	case GradientStyle::Angle:
		t = std::atan2(-v, u) / (2 * kPi);
		if (t < 0) ++t;
		break;
	}
	return InterpolateColor(fx.gradient_start, fx.gradient_end, Clamp01(fx.gradient_reverse ? 1 - t : t));
}

RGBA LayerEffects::Paint::Texture(int x, int y) const {
	float dx = x + .5f - pattern_origin.x, dy = y + .5f - pattern_origin.y;
	float u = dx * pattern_direction.x + dy * pattern_direction.y;
	float v = dy * pattern_direction.x - dx * pattern_direction.y;
	if (fx.pattern == Pattern::Noise) {
		auto hash = HashXY(static_cast<int>(std::floor(u * 16)), static_cast<int>(std::floor(v * 16)));
		return InterpolateColor(fx.pattern_bg, fx.pattern_fg, (hash & 255u) / 255.f);
	}
	u -= std::floor(u);
	v -= std::floor(v);
	float a = std::abs(u - .5f), b = std::abs(v - .5f);
	float distance = 0;
	switch (fx.pattern) {
	case Pattern::Checkerboard: distance = ((u < .5f) == (v < .5f) ? 1.f : -1.f) * std::min({a, b, .5f - a, .5f - b}); break;
	case Pattern::Stripes: distance = .25f - a; break;
	case Pattern::Dots: distance = .28f - std::sqrt(a * a + b * b); break;
	case Pattern::Grid: distance = std::max(a, b) - .44f; break;
	case Pattern::Weave:
		distance = ((u < .5f) == (v < .5f) ? std::abs(a - .25f) : std::abs(b - .25f)) - .09f;
		break;
	case Pattern::Noise: break;
	}
	float amount = Clamp01(.5f + distance * (.16f * fx.pattern_scale));
	return InterpolateColor(fx.pattern_bg, fx.pattern_fg, amount);
}

namespace {

// Small effects use the regular Gaussian. Three sliding box passes approximate
// wider kernels in linear time and have a known support for partial redraws.
int StyleRadius(float sigma) {
	if (sigma <= .2f) return 0;
	if (sigma <= 8.f) return GaussianKernelRadius(sigma);
	return 3 * static_cast<int>(sigma);
}

void BlurStyle(std::vector<uint8_t>& pixels, int width, int height, float sigma) {
	if (sigma <= .2f) return;
	if (sigma <= 8.f) {
		pixels = GaussianBlurAlpha(pixels, width, height, sigma);
		return;
	}
	int radius = static_cast<int>(sigma);
	int diameter = radius * 2 + 1;
	std::vector<uint8_t> tmp(pixels.size());
	std::vector<int> columns(width);
	for (int pass = 0; pass < 3; ++pass) {
		for (int y = 0; y < height; ++y) {
			size_t row = static_cast<size_t>(y) * width;
			int sum = 0;
			for (int x = -radius; x < width; ++x) {
				if (x + radius < width) sum += pixels[row + (x + radius)];
				if (x > radius) sum -= pixels[row + (x - radius - 1)];
				if (x >= 0) tmp[row + x] = static_cast<uint8_t>((sum + radius) / diameter);
			}
		}
		std::fill(columns.begin(), columns.end(), 0);
		for (int y = -radius; y < height; ++y) {
			if (y + radius < height) {
				auto *row = tmp.data() + static_cast<size_t>(y + radius) * width;
				for (int x = 0; x < width; ++x) columns[x] += row[x];
			}
			if (y > radius) {
				auto *row = tmp.data() + static_cast<size_t>(y - radius - 1) * width;
				for (int x = 0; x < width; ++x) columns[x] -= row[x];
			}
			if (y >= 0) {
				auto *row = pixels.data() + static_cast<size_t>(y) * width;
				for (int x = 0; x < width; ++x) row[x] = static_cast<uint8_t>((columns[x] + radius) / diameter);
			}
		}
	}
}

struct FeatheredEdge {
	int spread;
	float sigma;
	FeatheredEdge(int size, int hardness, float softness)
	: spread((size * hardness + 50) / 100), sigma((size - spread) * softness) {}
	int Radius() const { return spread + StyleRadius(sigma); }
};

struct Offset {
	int x, y;
	Offset(float angle, int distance)
	: x(static_cast<int>(std::lround(-std::cos(angle * kPi / 180.f) * distance)))
	, y(static_cast<int>(std::lround(std::sin(angle * kPi / 180.f) * distance))) {}
};

} // namespace

int LayerEffects::Padding() const {
	if (!enabled) return 0;
	int pad = 0;
	if (drop_shadow && shadow_opacity > 0)
		pad = std::abs(shadow_distance) + FeatheredEdge(shadow_size, shadow_spread, .6f).Radius();
	if (stroke && stroke_opacity > 0) pad = std::max(pad, stroke_size);
	if (outer_glow && glow_opacity > 0)
		pad = std::max(pad, FeatheredEdge(glow_size, glow_spread, .7f).Radius());
	if (inner_shadow && inner_shadow_opacity > 0)
		pad = std::max(pad, std::abs(inner_shadow_distance) + FeatheredEdge(inner_shadow_size, inner_shadow_choke, .6f).Radius());
	if (inner_glow && inner_glow_opacity > 0)
		pad = std::max(pad, FeatheredEdge(inner_glow_size, inner_glow_choke, .7f).Radius());
	if (satin && satin_opacity > 0) pad = std::max(pad, std::abs(satin_distance) + StyleRadius(satin_size * .5f));
	if (bevel) {
		int edge = bevel_style == BevelStyle::Stroke && stroke ? stroke_size : 0;
		pad = std::max(pad, edge + StyleRadius(bevel_size * .5f + bevel_soften) + 1);
	}
	return pad;
}

std::vector<uint8_t> Document::Composite(bool include_reference, bool apply_channels) const {
	return CompositeRegion({0, 0, width, height}, include_reference, apply_channels);
}

std::vector<uint8_t> Document::CompositeRegion(RectI region, bool include_reference, bool apply_channels) const {
	return CompositeLayers(layers, region, include_reference, apply_channels);
}

// Interpolate two composited results in premultiplied space. Shape coverage
// and layer opacity each apply once, even where several effects overlap.
static RGBA MixCoverage(RGBA a, RGBA b, float t) {
	if (t <= 0) return a;
	if (t >= 1) return b;
	float left = a.a * (1 - t), right = b.a * t;
	float alpha = left + right;
	if (alpha < .5f) return {0, 0, 0, 0};
	return {ClampByte((a.r * left + b.r * right) / alpha), ClampByte((a.g * left + b.g * right) / alpha),
		ClampByte((a.b * left + b.b * right) / alpha), ClampByte(alpha)};
}

static void DrawStyledLayer(Layer const& layer, RectI region, int width, int height, std::vector<uint8_t>& out,
	std::span<uint8_t const> clipped_colors = {}) {
	auto const& fx = layer.effects;
	int pad = fx.Padding();
	bool masked = layer.has_mask && layer.mask_enabled;
	auto alpha_at = [&](int x, int y) {
		size_t i = static_cast<size_t>(y - layer.y) * layer.width + (x - layer.x);
		uint8_t a = layer.rgba[i * 4 + 3];
		return masked ? static_cast<uint8_t>((a * layer.mask[i] + 127) / 255) : a;
	};
	// Keep transparent padding beyond the canvas for edge lighting. A clipped
	// redraw must sample the same mask neighbourhood as a full-frame export.
	int x0 = std::max(region.x - pad, layer.x), y0 = std::max(region.y - pad, layer.y);
	int x1 = std::min(region.Right() + pad, layer.x + layer.width);
	int y1 = std::min(region.Bottom() + pad, layer.y + layer.height);
	RectI content = AlphaBounds(x0, y0, x1, y1, alpha_at);
	if (content.Empty()) return;
	x0 = std::max(region.x, content.x - pad);
	y0 = std::max(region.y, content.y - pad);
	x1 = std::min(region.Right(), content.Right() + pad);
	y1 = std::min(region.Bottom(), content.Bottom() + pad);
	if (x0 >= x1 || y0 >= y1) return;
	int left = std::max(region.x, content.x) - pad, top = std::max(region.y, content.y) - pad;
	int w = std::min(region.Right(), content.Right()) + pad - left;
	int h = std::min(region.Bottom(), content.Bottom()) + pad - top;
	std::vector<uint8_t> alpha(static_cast<size_t>(w) * h);
	for (int y = content.y; y < content.Bottom(); ++y) {
		auto *row = alpha.data() + static_cast<size_t>(y - top) * w;
		for (int x = content.x; x < content.Right(); ++x) row[x - left] = alpha_at(x, y);
	}

	RectI bounds{layer.x, layer.y, layer.width, layer.height};
	if (fx.gradient_overlay && fx.gradient_align)
		bounds = AlphaBounds(layer.x, layer.y, layer.x + layer.width, layer.y + layer.height, alpha_at);
	LayerEffects::Paint paint(fx, bounds, width, height);
	if (fx.pattern_link) paint.pattern_origin = {static_cast<float>(layer.x), static_cast<float>(layer.y)};
	using Mask = std::vector<uint8_t>;
	auto feather = [&](FeatheredEdge edge, bool inner = false) {
		Mask mask = inner ? ErodeAlpha(alpha, w, h, edge.spread) : DilateAlpha(alpha, w, h, edge.spread);
		BlurStyle(mask, w, h, edge.sigma);
		return mask;
	};
	Mask shadow, glow, inner_shadow, inner_glow, satin, stroke, relief;
	if (fx.drop_shadow && fx.shadow_opacity > 0)
		shadow = feather({fx.shadow_size, fx.shadow_spread, .6f});
	if (fx.outer_glow && fx.glow_opacity > 0 && fx.glow_size > 0)
		glow = feather({fx.glow_size, fx.glow_spread, .7f});
	if (fx.inner_shadow && fx.inner_shadow_opacity > 0)
		inner_shadow = feather({fx.inner_shadow_size, fx.inner_shadow_choke, .6f}, true);
	if (fx.inner_glow && fx.inner_glow_opacity > 0)
		inner_glow = feather({fx.inner_glow_size, fx.inner_glow_choke, .7f}, true);
	if (fx.satin && fx.satin_opacity > 0) satin = feather({fx.satin_size, 0, .5f});
	if (fx.stroke && fx.stroke_opacity > 0 && fx.stroke_size > 0) {
		int outside = fx.stroke_pos == StrokePosition::Outside ? fx.stroke_size : 0;
		if (fx.stroke_pos == StrokePosition::Center) outside = (fx.stroke_size + 1) / 2;
		stroke = DilateAlpha(alpha, w, h, outside);
		auto inside = ErodeAlpha(alpha, w, h, fx.stroke_size - outside);
		for (size_t i = 0; i < stroke.size(); ++i) stroke[i] -= inside[i];
	}
	using Bevel = LayerEffects::BevelStyle;
	if (fx.bevel && (fx.bevel_style != Bevel::Stroke || !stroke.empty())) {
		relief = fx.bevel_style == Bevel::Stroke ? stroke : alpha;
		BlurStyle(relief, w, h, fx.bevel_size * .5f + fx.bevel_soften);
	}
	Offset drop(fx.shadow_angle, fx.shadow_distance);
	Offset inset(static_cast<float>(fx.inner_shadow_angle), fx.inner_shadow_distance);
	Offset silk(static_cast<float>(fx.satin_angle), fx.satin_distance);
	float angle = fx.bevel_angle * kPi / 180.f, altitude = fx.bevel_altitude * kPi / 180.f;
	float light_x = std::cos(angle) * std::cos(altitude), light_y = -std::sin(angle) * std::cos(altitude);
	float light_z = std::sin(altitude);
	float depth = (fx.bevel_down ? -1.f : 1.f) * fx.bevel_depth * fx.bevel_size / 51000.f;
	auto sample = [&](Mask const& mask, int x, int y) {
		if (x < 0 || x >= w || y < 0 || y >= h) return 0.f;
		return mask[static_cast<size_t>(y) * w + x] / 255.f;
	};
	for (int y = y0; y < y1; ++y) {
		auto *dst = out.data() + (static_cast<size_t>(y - region.y) * region.w + (x0 - region.x)) * 4;
		int v = y - top;
		for (int x = x0; x < x1; ++x, dst += 4) {
			int u = x - left;
			size_t i = static_cast<size_t>(v) * w + u;
			float coverage = alpha[i] / 255.f;
			RGBA original{dst[0], dst[1], dst[2], dst[3]};
			RGBA outside = original, inside = original;
			auto apply = [&](RGBA& pixel, RGBA color, BlendMode mode, int opacity, float strength = 1.f) {
				float amount = strength * (opacity / 100.f);
				if (amount <= 0) return;
				if (mode == BlendMode::Dissolve) {
					if ((HashXY(x, y) & 65535u) > amount * color.a * 257.f) return;
					amount = 1;
					color.a = 255;
				}
				if (amount == 1 && color.a == 255 && mode == BlendMode::Normal) pixel = color;
				else pixel = BlendPixel(pixel, color, mode, amount);
			};
			if (coverage < 1) {
				if (!shadow.empty()) apply(outside, fx.shadow_color, fx.shadow_mode, fx.shadow_opacity,
					sample(shadow, u - drop.x, v - drop.y));
				if (!glow.empty()) apply(outside, fx.glow_color, fx.glow_mode, fx.glow_opacity, glow[i] / 255.f);
			}
			if (coverage > 0) {
				auto *src = clipped_colors.empty()
					? layer.rgba.data() + (static_cast<size_t>(y - layer.y) * layer.width + (x - layer.x)) * 4
					: clipped_colors.data() + (dst - out.data());
				apply(inside, {src[0], src[1], src[2], 255}, layer.blend_mode, layer.fill_opacity);
				if (fx.pattern_overlay) apply(inside, paint.Texture(x, y), fx.pattern_mode, fx.pattern_opacity);
				if (fx.gradient_overlay) apply(inside, paint.Gradient(x, y), fx.gradient_mode, fx.gradient_opacity);
				if (fx.color_overlay) apply(inside, fx.overlay_color, fx.overlay_mode, fx.overlay_opacity);
				if (!satin.empty()) {
					float difference = std::abs(sample(satin, u - silk.x, v - silk.y) - sample(satin, u + silk.x, v + silk.y));
					apply(inside, fx.satin_color, fx.satin_mode, fx.satin_opacity, fx.satin_invert ? 1 - difference : difference);
				}
				if (!inner_glow.empty()) {
					float center = inner_glow[i] / 255.f;
					apply(inside, fx.inner_glow_color, fx.inner_glow_mode, fx.inner_glow_opacity, fx.inner_glow_center ? center : 1 - center);
				}
				if (!inner_shadow.empty()) apply(inside, fx.inner_shadow_color, fx.inner_shadow_mode, fx.inner_shadow_opacity,
					1 - sample(inner_shadow, u - inset.x, v - inset.y));
			}
			RGBA result = MixCoverage(outside, inside, coverage);
			if (!stroke.empty() && stroke[i]) apply(result, fx.stroke_color, fx.stroke_mode, fx.stroke_opacity, stroke[i] / 255.f);
			if (!relief.empty() && u > 0 && u + 1 < w && v > 0 && v + 1 < h) {
				float dx = (relief[i - 1] - relief[i + 1]) * depth;
				float dy = (relief[i - w] - relief[i + w]) * depth;
				float intensity = (dx * light_x + dy * light_y + light_z) / std::sqrt(1 + dx * dx + dy * dy) - light_z;
				switch (fx.bevel_style) {
				case Bevel::Inner: intensity *= coverage; break;
				case Bevel::Outer: intensity *= 1 - coverage; break;
				case Bevel::Pillow: intensity *= 2 * coverage - 1; break;
				case Bevel::Stroke: intensity *= stroke[i] / 255.f; break;
				case Bevel::Emboss: break;
				}
				if (intensity > 0) apply(result, fx.highlight_color, fx.highlight_mode, fx.highlight_opacity, Clamp01(intensity * 2));
				else apply(result, fx.shade_color, fx.shade_mode, fx.shade_opacity, Clamp01(-intensity * 2));
			}
			result = MixCoverage(original, result, layer.opacity / 100.f);
			dst[0] = result.r;
			dst[1] = result.g;
			dst[2] = result.b;
			dst[3] = result.a;
		}
	}
}

static void DrawLayer(Layer const& l, RectI region, int width, int height, std::vector<uint8_t>& out,
	bool clipping_base = false) {
	int rx0 = region.x, ry0 = region.y, rx1 = region.Right(), ry1 = region.Bottom();
	int rw = region.w;
	float layer_op = l.opacity / 100.f;
	float fill_op = (l.fill_opacity / 100.f) * layer_op;
	if (clipping_base && l.effects.HasAnyActive()) fill_op = 1.f;
	else if (l.effects.HasAnyActive()) {
		DrawStyledLayer(l, region, width, height, out);
		return;
	}
	int x0 = std::max(rx0, l.x), y0 = std::max(ry0, l.y);
	int x1 = std::min(rx1, l.x + l.width), y1 = std::min(ry1, l.y + l.height);
	bool has_mask = l.has_mask && l.mask_enabled;
	if (x0 >= x1 || y0 >= y1 || fill_op <= 0.f) return;
	for (int y = y0; y < y1; ++y) {
		size_t start = static_cast<size_t>(y - l.y) * l.width + (x0 - l.x);
		auto *dst = out.data() + (static_cast<size_t>(y - ry0) * rw + (x0 - rx0)) * 4;
		auto const *src = l.rgba.data() + start * 4;
		auto const *mask = has_mask ? l.mask.data() + start : nullptr;
		if (clipping_base || l.blend_mode == BlendMode::Normal) {
			CompositeNormalRow(dst, src, mask, x1 - x0, fill_op);
			continue;
		}
		for (int x = x0; x < x1; ++x, src += 4, dst += 4) {
			uint8_t a = mask ? static_cast<uint8_t>((src[3] * mask[x - x0] + 127) / 255) : src[3];
			if (a) CompositeOverPremul(dst, {src[0], src[1], src[2], a}, l.blend_mode, fill_op, x, y);
		}
	}
}

std::array<uint8_t, 256> LayerAdjustment::CurveTable() const {
	// Monotone cubic interpolation through the handles. When consecutive
	// slopes change sign, a horizontal tangent prevents unwanted overshoot.
	std::array<uint8_t, 256> table{};
	std::array<float, 4> slope{};
	std::array<float, 5> tangent{};
	for (size_t i = 0; i < slope.size(); ++i)
		slope[i] = float(values[i + 1] - values[i]) / (curve_inputs[i + 1] - curve_inputs[i]);
	tangent.front() = slope.front();
	tangent.back() = slope.back();
	for (size_t i = 1; i < slope.size(); ++i) {
		float a = slope[i - 1], b = slope[i];
		if (a * b > 0.f) tangent[i] = 2.f * a * b / (a + b);
	}
	for (size_t i = 0; i < slope.size(); ++i) {
		int left = curve_inputs[i], right = curve_inputs[i + 1];
		for (int x = left; x <= right; ++x) {
			float t = float(x - left) / (right - left);
			float s = 1.f - t;
			float y = values[i] * s * s * (1 + 2 * t) + values[i + 1] * t * t * (1 + 2 * s);
			table[x] = ClampByte(y + (right - left) * s * t * (s * tangent[i] - t * tangent[i + 1]));
		}
	}
	return table;
}

// Run the same pixel operations as Image > Adjustments on a temporary view of
// the requested region. The document's selection and source layers stay intact.
static void AdjustPixels(LayerAdjustment const& settings, int w, int h, std::vector<uint8_t>& pixels) {
	Document preview;
	preview.previewing_filter = true;
	preview.width = w;
	preview.height = h;
	auto& temp = preview.layers.emplace_back();
	temp.width = w;
	temp.height = h;
	temp.rgba.swap(pixels);
	auto const& v = settings.values;
	switch (settings.kind) {
	case AdjustmentKind::BrightnessContrast:
		preview.AdjustBrightnessContrast(v[0], v[1]);
		break;
	case AdjustmentKind::Levels:
		preview.AdjustLevels(v[0], v[1] / 100.f, v[2], v[3], v[4], v[5]);
		break;
	case AdjustmentKind::Curves: {
		CurvesParams curves;
		auto *table = &curves.rgb;
		if (v[5] == 1) table = &curves.r;
		if (v[5] == 2) table = &curves.g;
		if (v[5] == 3) table = &curves.b;
		*table = settings.CurveTable();
		preview.AdjustCurves(curves);
		break;
	}
	case AdjustmentKind::Exposure:
		preview.AdjustExposure(v[0] / 100.f, v[1] / 1000.f, v[2] / 100.f);
		break;
	case AdjustmentKind::HueSaturation:
		preview.AdjustHueSaturation(v[0], v[1], v[2], v[3] != 0);
		break;
	case AdjustmentKind::ColorBalance:
		preview.AdjustColorBalance({{v[0], v[1], v[2]}, {v[3], v[4], v[5]}, {v[6], v[7], v[8]}, v[9] != 0});
		break;
	case AdjustmentKind::BlackWhite:
		preview.AdjustBlackAndWhite({v[0], v[1], v[2], v[3], v[4], v[5]});
		break;
	case AdjustmentKind::Invert: preview.AdjustInvert(); break;
	case AdjustmentKind::Threshold: preview.AdjustThreshold(v[0]); break;
	case AdjustmentKind::Posterize: preview.AdjustPosterize(v[0]); break;
	default: ApplyColorAdjustment(temp.rgba.data(), w, h, settings); break;
	}
	temp.rgba.swap(pixels);
}

static void DrawAdjustment(Layer const& layer, RectI region, std::vector<uint8_t>& out) {
	int x0 = std::max(region.x, layer.x), y0 = std::max(region.y, layer.y);
	int x1 = std::min(region.Right(), layer.x + layer.width);
	int y1 = std::min(region.Bottom(), layer.y + layer.height);
	if (x0 >= x1 || y0 >= y1 || layer.fill_opacity <= 0) return;
	bool masked = layer.has_mask && layer.mask_enabled;
	float opacity = layer.opacity / 100.f * (layer.fill_opacity / 100.f);
	bool normal = layer.blend_mode == BlendMode::Normal;
	if (normal && opacity == 1.f && x1 - x0 == region.w && y1 - y0 == region.h) {
		// Default white masks are editable but don't require a blend pass.
		bool full = true;
		for (int y = y0; masked && full && y < y1; ++y) {
			auto *row = layer.mask.data() + static_cast<size_t>(y - layer.y) * layer.width + (x0 - layer.x);
			full = std::all_of(row, row + region.w, [](uint8_t v) { return v == 255; });
		}
		if (full) {
			AdjustPixels(layer.adjustment, region.w, region.h, out);
			return;
		}
	}
	auto adjusted = out;
	AdjustPixels(layer.adjustment, region.w, region.h, adjusted);
	for (int y = y0; y < y1; ++y) {
		size_t i = (static_cast<size_t>(y - region.y) * region.w + (x0 - region.x)) * 4;
		size_t m = static_cast<size_t>(y - layer.y) * layer.width + (x0 - layer.x);
		for (int x = x0; x < x1; ++x, i += 4, ++m) {
			if (!out[i + 3]) continue;
			uint8_t weight = masked ? layer.mask[m] : 255;
			if (!weight) continue;
			if (normal && opacity == 1.f && weight == 255) {
				std::memcpy(out.data() + i, adjusted.data() + i, 3);
				continue;
			}
			// Adjust color independently from coverage, including at feathered edges.
			uint8_t alpha = out[i + 3];
			out[i + 3] = 255;
			CompositeOverPremul(out.data() + i, {adjusted[i], adjusted[i + 1], adjusted[i + 2], weight},
				layer.blend_mode, opacity, x, y);
			out[i + 3] = alpha;
		}
	}
}

std::vector<uint8_t> Document::CompositeLayers(std::span<Layer const> stack, RectI region,
	bool include_reference, bool apply_channels, bool force_visible) const {
	int rx0 = std::clamp(region.x, 0, width);
	int ry0 = std::clamp(region.y, 0, height);
	int rx1 = std::clamp(region.Right(), 0, width);
	int ry1 = std::clamp(region.Bottom(), 0, height);
	int rw = rx1 - rx0;
	int rh = ry1 - ry0;
	if (rw <= 0 || rh <= 0) return {};

	std::vector<uint8_t> out(static_cast<size_t>(rw) * rh * 4, 0);
	RectI rect{rx0, ry0, rw, rh};
	Layer const *reference = nullptr;
	SelectionMask const *channel = nullptr;
	if (apply_channels && !visible_alpha_channel.empty()) {
		auto it = saved_selections.find(visible_alpha_channel);
		if (it != saved_selections.end() && it->second->alpha.size() == size_t(width) * height)
			channel = it->second.get();
	}
	if (channel && !alpha_overlay) {
		for (int y = 0; y < rh; ++y) {
			auto src = channel->alpha.data() + (ry0 + y) * width + rx0;
			auto dst = out.data() + y * rw * 4;
			for (int x = 0; x < rw; ++x, dst += 4) {
				dst[0] = dst[1] = dst[2] = src[x];
				dst[3] = 255;
			}
		}
		return out;
	}

	for (size_t li = 0; li < stack.size(); ++li) {
		auto const& l = stack[li];
		size_t top = li;
		while (top + 1 < stack.size() && stack[top + 1].clipped && CanClipTo(stack[top + 1], stack[top])) ++top;
		bool visible = force_visible || VisibleInStack(stack, li);
		size_t base = li;
		li = top;
		if (l.is_group || l.IsEmpty()) continue;
		if (!visible || l.opacity <= 0) continue;
		if (l.is_reference) {
			if (include_reference) reference = &l;
			continue;
		}
		if (l.IsAdjustment()) {
			DrawAdjustment(l, rect, out);
			continue;
		}
		if (base == top) {
			DrawLayer(l, rect, width, height, out);
			continue;
		}

		// Composite clipped siblings against the base color, then apply the
		// base's alpha exactly once. This keeps blurred and masked edges soft.
		std::vector<uint8_t> group(out.size(), 0);
		DrawLayer(l, rect, width, height, group, true);
		std::vector<uint8_t> alpha(group.size() / 4);
		for (size_t i = 0; i < alpha.size(); ++i) {
			alpha[i] = group[i * 4 + 3];
			if (alpha[i]) group[i * 4 + 3] = 255;
		}
		for (size_t i = base + 1; i <= top; ++i) {
			auto const& child = stack[i];
			if ((!force_visible && !child.visible) || child.IsEmpty() || child.opacity <= 0) continue;
			if (child.IsAdjustment()) DrawAdjustment(child, rect, group);
			else DrawLayer(child, rect, width, height, group);
		}
		if (l.effects.HasAnyActive()) {
			// Render outer effects after clipping so a clipped fill changes
			// the object's color without recoloring its shadow or stroke.
			DrawStyledLayer(l, rect, width, height, out, group);
			continue;
		}
		for (int y = 0; y < rh; ++y) {
			size_t row = static_cast<size_t>(y) * rw;
			auto *dst = out.data() + row * 4;
			auto *src = group.data() + row * 4;
			if (l.blend_mode == BlendMode::Normal) {
				for (int x = 0; x < rw; ++x) src[4 * x + 3] = alpha[row + x];
				CompositeNormalRow(dst, src, nullptr, rw, 1.f);
				continue;
			}
			for (int x = 0; x < rw; ++x, src += 4, dst += 4) {
				if (alpha[row + x]) CompositeOverPremul(dst, {src[0], src[1], src[2], alpha[row + x]},
					l.blend_mode, 1.f, x + rx0, y + ry0);
			}
		}
	}

	// The player composites the exported image over the video. Keep preview
	// adjustments, clipping masks and blend modes confined to that same image.
	if (reference) {
		std::vector<uint8_t> backdrop(out.size(), 0);
		DrawLayer(*reference, rect, width, height, backdrop);
		for (int y = 0; y < rh; ++y) {
			size_t offset = static_cast<size_t>(y) * rw * 4;
			CompositeNormalRow(backdrop.data() + offset, out.data() + offset, nullptr, rw, 1.f);
		}
		out.swap(backdrop);
	}

	if (apply_channels && (!channel_r || !channel_g || !channel_b)) {
		int enabled_count = (channel_r ? 1 : 0) + (channel_g ? 1 : 0) + (channel_b ? 1 : 0);
		for (size_t i = 0; i < static_cast<size_t>(rw) * rh; ++i) {
			if (enabled_count == 1) {
				// Photoshop displays a single solo channel in grayscale!
				uint8_t v = channel_r ? out[i * 4] : (channel_g ? out[i * 4 + 1] : out[i * 4 + 2]);
				out[i * 4] = out[i * 4 + 1] = out[i * 4 + 2] = v;
			}
			else {
				if (!channel_r) out[i * 4] = 0;
				if (!channel_g) out[i * 4 + 1] = 0;
				if (!channel_b) out[i * 4 + 2] = 0;
			}
		}
	}

	if (channel) {
		for (int y = 0; y < rh; ++y) {
			auto src = channel->alpha.data() + (ry0 + y) * width + rx0;
			auto dst = out.data() + y * rw * 4;
			for (int x = 0; x < rw; ++x, dst += 4) {
				uint8_t mask = static_cast<uint8_t>((256 - src[x]) / 2);
				if (mask) CompositeOverPremul(dst, {255, 0, 0, mask}, BlendMode::Normal, 1.f, rx0 + x, ry0 + y);
			}
		}
	}
	return out;
}

RGBA Document::SampleColor(int cx, int cy, int sample_radius, bool all_layers) const {
	int r = std::clamp(sample_radius, 0, 5);
	RectI box{std::max(0, cx - r), std::max(0, cy - r), 0, 0};
	int x1 = std::min(width, cx + r + 1);
	int y1 = std::min(height, cy + r + 1);
	box.w = x1 - box.x;
	box.h = y1 - box.y;
	if (box.Empty()) return {0, 0, 0, 255};

	std::vector<uint8_t> buf;
	if (all_layers) {
		buf = CompositeRegion(box, true, false);
	}
	else {
		buf.assign(static_cast<size_t>(box.w) * box.h * 4, 0);
		if (auto const *l = ActiveLayer(); l && !l->is_group) {
			for (int y = box.y; y < y1; ++y) {
				int ly = y - l->y;
				if (ly < 0 || ly >= l->height) continue;
				for (int x = box.x; x < x1; ++x) {
					int lx = x - l->x;
					if (lx < 0 || lx >= l->width) continue;
					std::memcpy(&buf[(static_cast<size_t>(y - box.y) * box.w + (x - box.x)) * 4],
						&l->rgba[(static_cast<size_t>(ly) * l->width + lx) * 4], 4);
				}
			}
		}
	}
	long sr = 0, sg = 0, sb = 0, sa = 0, count = 0;
	for (size_t i = 0; i < static_cast<size_t>(box.w) * box.h; ++i) {
		sr += buf[i * 4];
		sg += buf[i * 4 + 1];
		sb += buf[i * 4 + 2];
		sa += buf[i * 4 + 3];
		++count;
	}
	if (count == 0) return {0, 0, 0, 255};
	return {
		static_cast<uint8_t>(sr / count),
		static_cast<uint8_t>(sg / count),
		static_cast<uint8_t>(sb / count),
		static_cast<uint8_t>(sa / count)
	};
}

std::array<int, 256> Document::ComputeHistogram(int channel) const {
	std::array<int, 256> hist{};
	auto const *l = ActiveLayer();
	if (!l || l->is_group || l->IsEmpty()) return hist;
	size_t n = static_cast<size_t>(l->width) * l->height;
	for (size_t i = 0; i < n; ++i) {
		if (l->rgba[i * 4 + 3] == 0) continue;
		uint8_t v = 0;
		if (channel == 1) v = l->rgba[i * 4];
		else if (channel == 2) v = l->rgba[i * 4 + 1];
		else if (channel == 3) v = l->rgba[i * 4 + 2];
		else v = ClampByte(0.299f * l->rgba[i * 4] + 0.587f * l->rgba[i * 4 + 1] + 0.114f * l->rgba[i * 4 + 2]);
		++hist[v];
	}
	return hist;
}

// ============================================================================
// Selection operations
// ============================================================================
void Document::MagicWandSelect(int cx, int cy, int tolerance, bool contiguous, bool antialias,
	bool sample_all_layers, SelectionOp op) {
	if (cx < 0 || cy < 0 || cx >= width || cy >= height) return;
	std::vector<uint8_t> src;
	if (sample_all_layers) {
		src = Composite(true, false);
	}
	else {
		src.assign(static_cast<size_t>(width) * height * 4, 0);
		if (auto const *l = ActiveLayer(); l && !l->is_group) {
			for (int y = 0; y < l->height; ++y) {
				int dy = y + l->y;
				if (dy < 0 || dy >= height) continue;
				for (int x = 0; x < l->width; ++x) {
					int dx = x + l->x;
					if (dx < 0 || dx >= width) continue;
					std::memcpy(&src[(static_cast<size_t>(dy) * width + dx) * 4],
						&l->rgba[(static_cast<size_t>(y) * l->width + x) * 4], 4);
				}
			}
		}
	}

	size_t seed_off = (static_cast<size_t>(cy) * width + cx) * 4;
	int sr = src[seed_off], sg = src[seed_off + 1], sb = src[seed_off + 2], sa = src[seed_off + 3];
	int tol = std::clamp(tolerance, 0, 255);

	auto match_dist = [&](size_t off) -> int {
		if (sa == 0) return src[off + 3];
		if (src[off + 3] == 0) return 256;
		int dr = std::abs(static_cast<int>(src[off]) - sr);
		int dg = std::abs(static_cast<int>(src[off + 1]) - sg);
		int db = std::abs(static_cast<int>(src[off + 2]) - sb);
		int da = std::abs(static_cast<int>(src[off + 3]) - sa);
		return std::max({dr, dg, db, da});
	};

	std::vector<uint8_t> mask(static_cast<size_t>(width) * height, 0);
	if (contiguous) {
		std::vector<uint8_t> visited(static_cast<size_t>(width) * height, 0);
		std::queue<int> q;
		int start = cy * width + cx;
		visited[static_cast<size_t>(start)] = 1;
		q.push(start);
		while (!q.empty()) {
			int cur = q.front();
			q.pop();
			int x = cur % width;
			int y = cur / width;
			mask[static_cast<size_t>(cur)] = 255;
			static constexpr int dx4[4] = {-1, 1, 0, 0};
			static constexpr int dy4[4] = {0, 0, -1, 1};
			for (int d = 0; d < 4; ++d) {
				int nx = x + dx4[d], ny = y + dy4[d];
				if (nx < 0 || ny < 0 || nx >= width || ny >= height) continue;
				int nidx = ny * width + nx;
				if (visited[static_cast<size_t>(nidx)]) continue;
				visited[static_cast<size_t>(nidx)] = 1;
				if (match_dist(static_cast<size_t>(nidx) * 4) <= tol)
					q.push(nidx);
			}
		}
	}
	else {
		for (size_t i = 0; i < static_cast<size_t>(width) * height; ++i) {
			if (match_dist(i * 4) <= tol) mask[i] = 255;
		}
	}

	if (antialias)
		mask = GaussianBlurAlpha(mask, width, height, 0.5f);

	selection.CombineMask(mask, op);
	PushHistory("Magic Wand");
}

void Document::SelectAll() { selection.SelectAll(); PushHistory("Select All"); }
void Document::Deselect() { if (!selection.active) return; selection.Clear(); PushHistory("Deselect"); }
void Document::Reselect() { selection.Reselect(); PushHistory("Reselect"); }
void Document::InverseSelection() { selection.Invert(); PushHistory("Inverse Selection"); }
void Document::FeatherSelection(int radius) { selection.Feather(radius); PushHistory("Feather Selection"); }
void Document::ExpandSelection(int px) { selection.Expand(px); PushHistory("Expand Selection"); }
void Document::ContractSelection(int px) { selection.Contract(px); PushHistory("Contract Selection"); }

// ============================================================================
// Clipboard / Edit
// ============================================================================
Document::CutCopyBuffer Document::CopySelection(bool merged) const {
	auto const *l = ActiveLayer();
	if (!merged && (!l || l->is_group || l->IsEmpty())) return {};
	RectI b = selection.active ? selection.Bounds() : RectI{0, 0, width, height};
	if (b.Empty()) return {};
	CutCopyBuffer out;
	out.x = b.x; out.y = b.y; out.width = b.w; out.height = b.h;

	if (merged) {
		out.rgba = CompositeRegion(b, false, false);
		if (!selection.active) return out;
	}
	else out.rgba.resize(static_cast<size_t>(b.w) * b.h * 4);

	bool has_pixels = false;
	for (int y = 0; y < b.h; ++y) {
		for (int x = 0; x < b.w; ++x) {
			size_t off = (static_cast<size_t>(y) * b.w + x) * 4;
			if (!merged) {
				int lx = b.x + x - l->x, ly = b.y + y - l->y;
				if (lx < 0 || ly < 0 || lx >= l->width || ly >= l->height) continue;
				size_t idx = static_cast<size_t>(ly) * l->width + lx;
				if (editing_mask && l->has_mask) {
					out.rgba[off] = out.rgba[off + 1] = out.rgba[off + 2] = l->mask[idx];
					out.rgba[off + 3] = 255;
				}
				else std::memcpy(&out.rgba[off], &l->rgba[idx * 4], 4);
			}
			uint8_t s = selection.Sample(b.x + x, b.y + y);
			auto& alpha = out.rgba[off + 3];
			alpha = static_cast<uint8_t>((alpha * s + 127) / 255);
			has_pixels |= alpha != 0;
		}
	}
	if (!has_pixels) return {};
	return out;
}

static void ClearSelectedPixels(Layer& layer, SelectionMask const& selection, bool editing_mask, RectI bounds) {
	int x0 = std::max(0, bounds.x - layer.x), y0 = std::max(0, bounds.y - layer.y);
	int x1 = std::min(layer.width, bounds.Right() - layer.x), y1 = std::min(layer.height, bounds.Bottom() - layer.y);
	bool on_mask = editing_mask && layer.has_mask;
	for (int y = y0; y < y1; ++y) {
		for (int x = x0; x < x1; ++x) {
			uint8_t s = selection.Sample(layer.x + x, layer.y + y);
			if (!s) continue;
			size_t idx = static_cast<size_t>(y) * layer.width + x;
			auto& alpha = on_mask ? layer.mask[idx] : layer.rgba[idx * 4 + 3];
			alpha = static_cast<uint8_t>((alpha * (255 - s) + 127) / 255);
			if (!on_mask && !alpha)
				layer.rgba[idx * 4] = layer.rgba[idx * 4 + 1] = layer.rgba[idx * 4 + 2] = 0;
		}
	}
}

Document::CutCopyBuffer Document::CutSelection() {
	auto *l = ActiveLayer();
	if (!l || l->IsLockedForErase(editing_mask)) return {};
	auto buf = CopySelection(false);
	if (!buf.IsOk()) return {};
	ClearSelectedPixels(*l, selection, editing_mask, {buf.x, buf.y, buf.width, buf.height});
	PushHistory("Clear");
	return buf;
}

int Document::PasteBuffer(CutCopyBuffer buf, std::string const& layer_name, bool in_place) {
	if (!buf.IsOk()) return -1;
	int px = in_place ? buf.x : (width - buf.width) / 2;
	int py = in_place ? buf.y : (height - buf.height) / 2;
	if (selection.active) selection.Clear();
	return AddImageLayer(layer_name, buf.width, buf.height, std::move(buf.rgba), px, py);
}

void Document::ClearSelection() {
	auto *l = ActiveLayer();
	if (!l || l->IsLockedForErase(editing_mask)) return;
	ClearSelectedPixels(*l, selection, editing_mask, {l->x, l->y, l->width, l->height});
	PushHistory("Clear");
}

void Document::FillSelection(RGBA color, int opacity) {
	auto *l = ActiveLayer();
	if (!l || l->IsLockedForPaint(editing_mask)) return;
	EnsureLayerCoversCanvas(*l);
	float op = Clamp01(opacity / 100.f);
	if (editing_mask && l->has_mask) {
		uint8_t gv = ClampByte(0.299f * color.r + 0.587f * color.g + 0.114f * color.b);
		for (int y = 0; y < l->height; ++y) {
			for (int x = 0; x < l->width; ++x) {
				uint8_t s = selection.Sample(l->x + x, l->y + y);
				if (!s) continue;
				float w = (s / 255.f) * op;
				size_t idx = static_cast<size_t>(y) * l->width + x;
				l->mask[idx] = ClampByte(l->mask[idx] * (1.f - w) + gv * w);
			}
		}
	}
	else {
		for (int y = 0; y < l->height; ++y) {
			for (int x = 0; x < l->width; ++x) {
				uint8_t s = selection.Sample(l->x + x, l->y + y);
				if (!s) continue;
				size_t off = (static_cast<size_t>(y) * l->width + x) * 4;
				if (l->lock_transparent && l->rgba[off + 3] == 0) continue;
				uint8_t orig_a = l->rgba[off + 3];
				RGBA dst{l->rgba[off], l->rgba[off + 1], l->rgba[off + 2], orig_a};
				RGBA out = BlendPixel(dst, color, BlendMode::Normal, op * (s / 255.f));
				l->rgba[off] = out.r;
				l->rgba[off + 1] = out.g;
				l->rgba[off + 2] = out.b;
				l->rgba[off + 3] = l->lock_transparent ? orig_a : out.a;
			}
		}
	}
	PushHistory("Fill");
}

int Document::LayerViaCopy(bool cut, std::string const& layer_name) {
	auto *l = ActiveLayer();
	if (!l || l->is_reference) return -1;
	if (!selection.active || l->is_group) return cut ? -1 : DuplicateActiveLayer(layer_name);
	if (cut && l->IsLockedForErase(editing_mask)) return -1;
	auto buf = CopySelection(false);
	if (!buf.IsOk()) return -1;
	// Keep the source edit, deselection and insertion in one undo step.
	if (cut) ClearSelectedPixels(*l, selection, editing_mask, {buf.x, buf.y, buf.width, buf.height});
	return PasteBuffer(std::move(buf), layer_name, true);
}

// ============================================================================
// Brush / Eraser / Clone / Heal / History / Retouch strokes
// ============================================================================
namespace {

void MergeDirty(RectI& acc, RectI add) {
	if (add.Empty()) return;
	if (acc.Empty()) { acc = add; return; }
	int x0 = std::min(acc.x, add.x);
	int y0 = std::min(acc.y, add.y);
	int x1 = std::max(acc.Right(), add.Right());
	int y1 = std::max(acc.Bottom(), add.Bottom());
	acc = {x0, y0, x1 - x0, y1 - y0};
}

float BrushDabWeight(float dx, float dy, float radius, float hardness, bool pencil) {
	float squared = dx * dx + dy * dy;
	if (pencil) return squared < radius * radius ? 1.f : 0.f;
	if (hardness >= 0.99f) {
		// Center the antialiased transition on the outline. A one-pixel
		// hard tip covers its center completely.
		float inner = radius - .5f, outer = radius + .5f;
		if (squared <= inner * inner) return 1.f;
		if (squared >= outer * outer) return 0.f;
		return outer - std::sqrt(squared);
	}
	if (squared >= radius * radius) return 0.f;
	float dist = std::sqrt(squared);
	float inner = radius * hardness;
	if (dist <= inner) return 1.f;
	float t = (dist - inner) / std::max(0.001f, radius - inner);
	// Smooth cubic falloff matching Photoshop soft brush
	return 1.f - t * t * (3.f - 2.f * t);
}

} // namespace

static void InitStrokeCommon(Document& doc, PointF pos, BrushSettings const& settings) {
	auto *l = doc.ActiveLayer();
	if (!l || l->IsLockedForPaint(doc.editing_mask)) return;
	doc.EnsureLayerCoversCanvas(*l);
	auto& st = doc.stroke;
	st = StrokeState{};
	st.active = true;
	st.layer_index = doc.active_layer;
	st.on_mask = doc.editing_mask && l->has_mask;
	st.brush = settings;
	st.last_pos = pos;
	st.carry_dist = 0.f;
}

struct StrokePixel {
	uint8_t const *original;
	float& coverage;
};

// Every destination write and clone source read takes its original value from
// this snapshot. A tile can be copied lazily because tiles never overlap.
static StrokePixel BeforeStroke(StrokeState& stroke, Layer const& layer, int x, int y) {
	constexpr int side = 64;
	int cols = (layer.width + side - 1) / side;
	if (stroke.tiles.empty()) {
		int rows = (layer.height + side - 1) / side;
		stroke.tiles.resize(static_cast<size_t>(rows) * cols);
	}
	auto& tile = stroke.tiles[static_cast<size_t>(y / side) * cols + x / side];
	int channels = stroke.on_mask ? 1 : 4;
	if (tile.original.empty()) {
		auto const& src = stroke.on_mask ? layer.mask : layer.rgba;
		int start_x = x - x % side;
		int start_y = y - y % side;
		int w = std::min(side, layer.width - start_x);
		int h = std::min(side, layer.height - start_y);
		tile.original.resize(side * h * channels);
		tile.coverage.resize(side * h, 0);
		for (int row = 0; row < h; ++row) {
			size_t offset = static_cast<size_t>(row + start_y) * layer.width + start_x;
			std::memcpy(tile.original.data() + row * side * channels, src.data() + offset * channels, w * channels);
		}
	}
	int local = (y % side) * side + x % side;
	return {tile.original.data() + local * channels, tile.coverage[local]};
}

static RectI StampSingleDab(Document& doc, PointF pos, float cosine, float sine) {
	auto& st = doc.stroke;
	auto& l = doc.layers[static_cast<size_t>(st.layer_index)];
	float radius = std::max(0.5f, st.brush.size * 0.5f);
	float hardness = Clamp01(st.brush.hardness / 100.f);
	float flow = Clamp01(st.brush.flow / 100.f);
	float opacity = Clamp01(st.brush.opacity / 100.f);
	// Leave one pixel of radius on very narrow nibs at low pressure.
	float ratio = std::min(std::max(1.f, radius), 100.f / std::clamp(st.brush.roundness, 1, 100));
	auto weight = [&](int cx, int cy, float edge, bool pencil) {
		float dx = cx + 0.5f - pos.x, dy = cy + 0.5f - pos.y;
		if (ratio == 1) return BrushDabWeight(dx, dy, radius, edge, pencil);
		float along = cosine * dx - sine * dy;
		float across = sine * dx + cosine * dy;
		return BrushDabWeight(along, across * ratio, radius, edge, pencil);
	};

	float extent = st.brush.size <= 1 ? .5f : radius + .5f;
	int bx0 = std::max(0, static_cast<int>(std::floor(pos.x - extent)) - l.x);
	int by0 = std::max(0, static_cast<int>(std::floor(pos.y - extent)) - l.y);
	int bx1 = std::min(l.width, static_cast<int>(std::ceil(pos.x + extent)) - l.x);
	int by1 = std::min(l.height, static_cast<int>(std::ceil(pos.y + extent)) - l.y);
	if (bx0 >= bx1 || by0 >= by1) return {};

	// Spot Healing Brush: interpolate smoothly from the ring around the brush
	if (st.is_heal && !st.on_mask) {
		double sr = 0, sg = 0, sb = 0, sa = 0, wsum = 0;
		int r_out = static_cast<int>(std::ceil(radius + 3.f));
		for (int dy = -r_out; dy <= r_out; ++dy) {
			for (int dx = -r_out; dx <= r_out; ++dx) {
				float d = std::hypot(static_cast<float>(dx), static_cast<float>(dy));
				if (d < radius || d > radius + 3.f) continue;
				int lx = static_cast<int>(std::lround(pos.x)) + dx - l.x;
				int ly = static_cast<int>(std::lround(pos.y)) + dy - l.y;
				if (lx < 0 || ly < 0 || lx >= l.width || ly >= l.height) continue;
				size_t off = (static_cast<size_t>(ly) * l.width + lx) * 4;
				sr += l.rgba[off]; sg += l.rgba[off + 1]; sb += l.rgba[off + 2]; sa += l.rgba[off + 3];
				wsum += 1.0;
			}
		}
		if (wsum > 0.0) {
			for (int ly = by0; ly < by1; ++ly) {
				int cy = ly + l.y;
				for (int lx = bx0; lx < bx1; ++lx) {
					int cx = lx + l.x;
					uint8_t sel = doc.selection.Sample(cx, cy);
					if (!sel) continue;
					float w = weight(cx, cy, hardness * 0.5f, false);
					if (w <= 0.f) continue;
					// Directional inverse-distance ring sample for textured seamless healing
					float rr = static_cast<float>(sr / wsum);
					float gg = static_cast<float>(sg / wsum);
					float bb = static_cast<float>(sb / wsum);
					float aa = static_cast<float>(sa / wsum);
					float d_r = 0, d_g = 0, d_b = 0, d_a = 0, d_w = 0;
					for (int a_i = 0; a_i < 8; ++a_i) {
						float ang = a_i * (kPi * 0.25f);
						int sx = static_cast<int>(std::lround(pos.x + std::cos(ang) * (radius + 2.f))) - l.x;
						int sy = static_cast<int>(std::lround(pos.y + std::sin(ang) * (radius + 2.f))) - l.y;
						if (sx < 0 || sy < 0 || sx >= l.width || sy >= l.height) continue;
						float inv = 1.f / (1.f + std::hypot(static_cast<float>(lx - sx), static_cast<float>(ly - sy)));
						size_t so = (static_cast<size_t>(sy) * l.width + sx) * 4;
						d_r += l.rgba[so] * inv; d_g += l.rgba[so + 1] * inv;
						d_b += l.rgba[so + 2] * inv; d_a += l.rgba[so + 3] * inv;
						d_w += inv;
					}
					if (d_w > 0.f) {
						rr = 0.35f * rr + 0.65f * (d_r / d_w);
						gg = 0.35f * gg + 0.65f * (d_g / d_w);
						bb = 0.35f * bb + 0.65f * (d_b / d_w);
						aa = 0.35f * aa + 0.65f * (d_a / d_w);
					}
					float blend = w * (sel / 255.f) * opacity;
					size_t off = (static_cast<size_t>(ly) * l.width + lx) * 4;
					l.rgba[off] = ClampByte(l.rgba[off] * (1.f - blend) + rr * blend);
					l.rgba[off + 1] = ClampByte(l.rgba[off + 1] * (1.f - blend) + gg * blend);
					l.rgba[off + 2] = ClampByte(l.rgba[off + 2] * (1.f - blend) + bb * blend);
					if (!l.lock_transparent)
						l.rgba[off + 3] = ClampByte(l.rgba[off + 3] * (1.f - blend) + aa * blend);
				}
			}
		}
		return {bx0 + l.x, by0 + l.y, bx1 - bx0, by1 - by0};
	}

	if (st.is_retouch) {
		float strength = Clamp01(st.retouch_strength / 100.f);
		bool neighborhood = st.retouch_kind == RetouchKind::Blur || st.retouch_kind == RetouchKind::Sharpen;
		// Each dab sees previous dabs, but not its own in-progress writes. Copy
		// only the brush footprint plus the 3x3 kernel's one-pixel border.
		auto& patch = st.kernel_patch;
		int patch_width = bx1 - bx0 + 2;
		if (neighborhood) {
			int patch_height = by1 - by0 + 2;
			patch.resize(static_cast<size_t>(patch_width) * patch_height * 4);
			for (int py = 0; py < patch_height; ++py) {
				int sy = std::clamp(by0 + py - 1, 0, l.height - 1);
				auto const *row = l.rgba.data() + static_cast<size_t>(sy) * l.width * 4;
				auto *dst = patch.data() + static_cast<size_t>(py) * patch_width * 4;
				std::memcpy(dst, row + std::max(0, bx0 - 1) * 4, 4);
				std::memcpy(dst + 4, row + bx0 * 4, static_cast<size_t>(bx1 - bx0) * 4);
				std::memcpy(dst + (patch_width - 1) * 4, row + std::min(bx1, l.width - 1) * 4, 4);
			}
		}
		for (int ly = by0; ly < by1; ++ly) {
			int cy = ly + l.y;
			for (int lx = bx0; lx < bx1; ++lx) {
				int cx = lx + l.x;
				uint8_t sel = doc.selection.Sample(cx, cy);
				if (!sel) continue;
				float w = weight(cx, cy, hardness, false) * (sel / 255.f);
				if (w <= 0.f) continue;
				size_t off = (static_cast<size_t>(ly) * l.width + lx) * 4;
				if (l.rgba[off + 3] == 0 && st.retouch_kind != RetouchKind::Smudge) continue;

				if (neighborhood) {
					auto const *top_left = patch.data() + (static_cast<size_t>(ly - by0) * patch_width + (lx - bx0)) * 4;
					float t = w * strength * 0.5f;
					for (int c = 0; c < 3; ++c) {
						int sum = 0;
						for (int row = 0; row < 3; ++row) {
							auto const *p = top_left + row * patch_width * 4 + c;
							sum += p[0] + p[4] + p[8];
						}
						float avg = sum / 9.f;
						float base = l.rgba[off + c];
						l.rgba[off + c] = st.retouch_kind == RetouchKind::Blur
							? ClampByte(base * (1.f - t) + avg * t)
							: ClampByte(base + (base - avg) * t * 1.5f);
					}
				}
				else if (st.retouch_kind == RetouchKind::Smudge) {
					int sz = st.smudge_size;
					int ox = lx - static_cast<int>(std::floor(pos.x - sz * 0.5f - l.x));
					int oy = ly - static_cast<int>(std::floor(pos.y - sz * 0.5f - l.y));
					if (ox >= 0 && oy >= 0 && ox < sz && oy < sz) {
						size_t po = (static_cast<size_t>(oy) * sz + ox) * 4;
						float t = w * strength;
						for (int c = 0; c < 4; ++c) {
							if (c == 3 && l.lock_transparent) continue;
							float cur_v = l.rgba[off + c];
							float pick_v = st.smudge_pickup[po + c];
							float nv = cur_v * (1.f - t) + pick_v * t;
							l.rgba[off + c] = ClampByte(nv);
							st.smudge_pickup[po + c] = ClampByte(pick_v * 0.7f + cur_v * 0.3f);
						}
					}
				}
				else if (st.retouch_kind == RetouchKind::Dodge || st.retouch_kind == RetouchKind::Burn) {
					float r = l.rgba[off] / 255.f;
					float g = l.rgba[off + 1] / 255.f;
					float b = l.rgba[off + 2] / 255.f;
					float lum = Lum(r, g, b);
					float tone_w = 1.f;
					if (st.tone_range == ToneRange::Shadows) tone_w = 1.f - lum;
					else if (st.tone_range == ToneRange::Highlights) tone_w = lum;
					else tone_w = 1.f - std::fabs(lum * 2.f - 1.f) * 0.5f;
					float delta = w * strength * 0.12f * tone_w;
					if (st.retouch_kind == RetouchKind::Dodge) {
						r = Clamp01(r + delta * (0.25f + r));
						g = Clamp01(g + delta * (0.25f + g));
						b = Clamp01(b + delta * (0.25f + b));
					}
					else {
						r = Clamp01(r - delta * (0.25f + (1.f - r)));
						g = Clamp01(g - delta * (0.25f + (1.f - g)));
						b = Clamp01(b - delta * (0.25f + (1.f - b)));
					}
					l.rgba[off] = ClampByte(r * 255.f);
					l.rgba[off + 1] = ClampByte(g * 255.f);
					l.rgba[off + 2] = ClampByte(b * 255.f);
				}
				else if (st.retouch_kind == RetouchKind::SpongeSaturate || st.retouch_kind == RetouchKind::SpongeDesaturate) {
					float h, s, lv;
					RgbToHsl(l.rgba[off] / 255.f, l.rgba[off + 1] / 255.f, l.rgba[off + 2] / 255.f, h, s, lv);
					float delta = w * strength * 0.15f;
					s = Clamp01(st.retouch_kind == RetouchKind::SpongeSaturate ? s + delta : s - delta);
					float nr, ng, nb;
					HslToRgb(h, s, lv, nr, ng, nb);
					l.rgba[off] = ClampByte(nr * 255.f);
					l.rgba[off + 1] = ClampByte(ng * 255.f);
					l.rgba[off + 2] = ClampByte(nb * 255.f);
				}
				else {
					// Overlapping dabs use the strongest coverage, so a single stroke has uniform strength.
					auto [base, coverage] = BeforeStroke(st, l, lx, ly);
					if (w <= coverage) continue;
					coverage = w;
					float gray = Lum(base[0], base[1], base[2]);
					for (int channel = 0; channel < 3; ++channel) {
						float value = base[channel];
						float target = gray;
						if (st.retouch_kind == RetouchKind::Lighten) target = 255.f;
						else if (st.retouch_kind == RetouchKind::Darken) target = 0.f;
						else if (st.retouch_kind == RetouchKind::Contrast) target = (value - 128.f) * 2.f + 128.f;
						l.rgba[off + channel] = ClampByte(value + (target - value) * w * strength);
					}
				}
			}
		}
		return {bx0 + l.x, by0 + l.y, bx1 - bx0, by1 - by0};
	}

	// History brush source snapshot lookup
	Layer const *hist_layer = nullptr;
	if (st.is_history && doc.history_brush_index >= 0 &&
		doc.history_brush_index < static_cast<int>(doc.history.size())) {
		auto const& hsnap = doc.history[static_cast<size_t>(doc.history_brush_index)];
		for (auto const& hl : hsnap.layers) {
			if (hl->id == l.id) { hist_layer = hl.get(); break; }
		}
		if (!hist_layer && !hsnap.layers.empty()) hist_layer = hsnap.layers.back().get();
		if (hist_layer && hist_layer->IsEmpty()) hist_layer = nullptr;
	}

	bool changed = false;
	for (int ly = by0; ly < by1; ++ly) {
		int cy = ly + l.y;
		for (int lx = bx0; lx < bx1; ++lx) {
			int cx = lx + l.x;
			uint8_t sel = doc.selection.Sample(cx, cy);
			if (!sel) continue;
			float dab = weight(cx, cy, hardness, st.brush.pencil);
			if (dab <= 0.f) continue;

			size_t idx = static_cast<size_t>(ly) * l.width + lx;
			// Approach this dab's pressure-dependent opacity ceiling. Decreasing
			// pressure must never lighten paint already laid down by the stroke.
			auto [base, coverage] = BeforeStroke(st, l, lx, ly);
			if (opacity <= coverage) continue;
			float next = coverage + dab * flow * (opacity - coverage);
			if (next <= coverage) continue;
			coverage = next;
			float eff_op = coverage * (sel / 255.f);

			uint8_t const *sample = nullptr;
			if (st.is_clone) {
				int sx = static_cast<int>(std::lround(cx + st.clone_offset.x));
				int sy = static_cast<int>(std::lround(cy + st.clone_offset.y));
				if (!st.clone_composite.empty()) {
					if (sx < 0 || sy < 0 || sx >= doc.width || sy >= doc.height) continue;
					sample = st.clone_composite.data() + (static_cast<size_t>(sy) * doc.width + sx) * 4;
				}
				else {
					sx -= l.x;
					sy -= l.y;
					if (sx < 0 || sy < 0 || sx >= l.width || sy >= l.height) continue;
					sample = BeforeStroke(st, l, sx, sy).original;
				}
			}
			if (st.on_mask) {
				uint8_t base_v = base[0];
				uint8_t target_v = st.is_eraser ? 0
					: ClampByte(0.299f * st.color.r + 0.587f * st.color.g + 0.114f * st.color.b);
				if (sample) target_v = sample[0];
				auto value = ClampByte(base_v * (1.f - eff_op) + target_v * eff_op);
				if (value == l.mask[idx]) continue;
				changed = true;
				l.mask[idx] = value;
				continue;
			}

			size_t off = idx * 4;
			RGBA base_px{base[0], base[1], base[2], base[3]};

			if (st.is_eraser) {
				uint8_t na = ClampByte(base_px.a * (1.f - eff_op));
				if (na == l.rgba[off + 3]) continue;
				changed = true;
				l.rgba[off] = na ? base_px.r : 0;
				l.rgba[off + 1] = na ? base_px.g : 0;
				l.rgba[off + 2] = na ? base_px.b : 0;
				l.rgba[off + 3] = na;
				continue;
			}

			RGBA paint_px = st.color;
			if (sample) paint_px = {sample[0], sample[1], sample[2], sample[3]};
			else if (st.is_history) {
				if (!hist_layer) continue;
				int sx = cx - hist_layer->x;
				int sy = cy - hist_layer->y;
				if (sx < 0 || sy < 0 || sx >= hist_layer->width || sy >= hist_layer->height)
					paint_px = {0, 0, 0, 0};
				else {
					size_t soff = (static_cast<size_t>(sy) * hist_layer->width + sx) * 4;
					paint_px = {
						hist_layer->rgba[soff],
						hist_layer->rgba[soff + 1],
						hist_layer->rgba[soff + 2],
						hist_layer->rgba[soff + 3]
					};
				}
				// Interpolate directly back toward history pixel (including alpha)
				changed = true;
				l.rgba[off] = ClampByte(base_px.r * (1.f - eff_op) + paint_px.r * eff_op);
				l.rgba[off + 1] = ClampByte(base_px.g * (1.f - eff_op) + paint_px.g * eff_op);
				l.rgba[off + 2] = ClampByte(base_px.b * (1.f - eff_op) + paint_px.b * eff_op);
				l.rgba[off + 3] = l.lock_transparent ? base_px.a : ClampByte(base_px.a * (1.f - eff_op) + paint_px.a * eff_op);
				continue;
			}

			if (l.lock_transparent && base_px.a == 0) continue;
			RGBA out = BlendPixel(base_px, paint_px, st.brush.mode, eff_op);
			if (l.lock_transparent) out.a = base_px.a;
			if (out.a == l.rgba[off + 3] && (!out.a || (out.r == l.rgba[off] &&
				out.g == l.rgba[off + 1] && out.b == l.rgba[off + 2]))) continue;
			changed = true;
			l.rgba[off] = out.r;
			l.rgba[off + 1] = out.g;
			l.rgba[off + 2] = out.b;
			l.rgba[off + 3] = out.a;
		}
	}

	if (!changed) return {};
	return {bx0 + l.x, by0 + l.y, bx1 - bx0, by1 - by0};
}

static void StampDab(Document& doc, PointF pos) {
	auto& st = doc.stroke;
	if (!st.active || st.layer_index < 0 || st.layer_index >= int(doc.layers.size())) return;
	float angle = st.brush.roundness == 100 ? 0.f : st.brush.angle * kPi / 180.f;
	float cosine = std::cos(angle), sine = std::sin(angle);
	// Align hard pencil tips to pixel centers for odd diameters and pixel
	// edges for even ones. Snap before reflection to preserve opposite pixels.
	bool aligned = st.brush.size <= 1 || st.brush.pencil;
	if (aligned) {
		if (st.brush.size % 2) pos = {std::floor(pos.x) + .5f, std::floor(pos.y) + .5f};
		else pos = {std::round(pos.x), std::round(pos.y)};
	}
	auto& dirty = st.frame_dirty;
	MergeDirty(dirty[0], StampSingleDab(doc, pos, cosine, sine));
	auto symmetry = st.brush.symmetry;
	if (symmetry == BrushSymmetry::Off || st.is_clone || st.is_heal || st.is_history || st.is_retouch)
		return;
	// Allow for subpixel interpolation rounding when a stroke follows an axis.
	constexpr float epsilon = 0.001f;
	if (symmetry == BrushSymmetry::Diagonal) {
		// Reflect about the 45-degree line through the center, including
		// on non-square documents. Swap the tip's axes along with the point.
		float offset = (doc.width - doc.height) * .5f;
		if (aligned) offset = std::round(offset);
		PointF mirror{pos.y + offset, pos.x - offset};
		if (std::abs(mirror.x - pos.x) > epsilon)
			MergeDirty(dirty[1], StampSingleDab(doc, mirror, sine, cosine));
		return;
	}
	float x = doc.width - pos.x, y = doc.height - pos.y;
	bool reflect_x = std::abs(x - pos.x) > epsilon && symmetry != BrushSymmetry::Horizontal;
	bool reflect_y = std::abs(y - pos.y) > epsilon && symmetry != BrushSymmetry::Vertical;
	if (reflect_x) MergeDirty(dirty[1], StampSingleDab(doc, {x, pos.y}, cosine, -sine));
	if (reflect_y) MergeDirty(dirty[2], StampSingleDab(doc, {pos.x, y}, cosine, -sine));
	if (reflect_x && reflect_y) MergeDirty(dirty[3], StampSingleDab(doc, {x, y}, cosine, sine));
}

static RectI FinishDabs(StrokeState& stroke) {
	// Fold the individual footprints into the public combined bounds once
	// per input event, even when the pointer crossed hundreds of pixels.
	auto dirty = stroke.frame_dirty[0];
	if (stroke.brush.symmetry != BrushSymmetry::Off) {
		for (size_t i = 1; i < stroke.frame_dirty.size(); ++i) MergeDirty(dirty, stroke.frame_dirty[i]);
	}
	MergeDirty(stroke.dirty_rect, dirty);
	return dirty;
}

void Document::BeginBrushStroke(PointF pos, RGBA color, BrushSettings const& settings, bool eraser) {
	if (eraser) {
		auto const *l = ActiveLayer();
		if (!l || l->IsLockedForErase(editing_mask)) return;
	}
	InitStrokeCommon(*this, pos, settings);
	if (!stroke.active) return;
	stroke.color = color;
	stroke.is_eraser = eraser;
	RepeatDab();
}

void Document::BeginCloneStroke(PointF pos, PointF src_pos, BrushSettings const& settings, bool sample_all_layers) {
	InitStrokeCommon(*this, pos, settings);
	if (!stroke.active) return;
	stroke.is_clone = true;
	if (sample_all_layers && !stroke.on_mask) stroke.clone_composite = Composite(true, false);
	stroke.clone_offset = {src_pos.x - pos.x, src_pos.y - pos.y};
	RepeatDab();
}

void Document::BeginHealStroke(PointF pos, BrushSettings const& settings) {
	InitStrokeCommon(*this, pos, settings);
	if (!stroke.active) return;
	stroke.is_heal = true;
	RepeatDab();
}

void Document::BeginHistoryStroke(PointF pos, BrushSettings const& settings) {
	InitStrokeCommon(*this, pos, settings);
	if (!stroke.active) return;
	stroke.is_history = true;
	RepeatDab();
}

void Document::BeginRetouchStroke(PointF pos, RetouchKind kind, ToneRange range,
	int strength, BrushSettings const& settings) {
	if (editing_mask && ActiveLayer() && ActiveLayer()->has_mask) return;
	InitStrokeCommon(*this, pos, settings);
	if (!stroke.active) return;
	stroke.is_retouch = true;
	stroke.retouch_kind = kind;
	stroke.tone_range = range;
	stroke.retouch_strength = std::clamp(strength, 1, 100);
	if (kind == RetouchKind::Smudge) {
		auto& l = layers[static_cast<size_t>(stroke.layer_index)];
		int sz = std::clamp(settings.size, 2, 256);
		stroke.smudge_size = sz;
		stroke.smudge_pickup.assign(static_cast<size_t>(sz) * sz * 4, 0);
		int x0 = static_cast<int>(std::floor(pos.x - sz * 0.5f)) - l.x;
		int y0 = static_cast<int>(std::floor(pos.y - sz * 0.5f)) - l.y;
		for (int oy = 0; oy < sz; ++oy) {
			int ly = std::clamp(y0 + oy, 0, l.height - 1);
			for (int ox = 0; ox < sz; ++ox) {
				int lx = std::clamp(x0 + ox, 0, l.width - 1);
				std::memcpy(&stroke.smudge_pickup[(static_cast<size_t>(oy) * sz + ox) * 4],
					&l.rgba[(static_cast<size_t>(ly) * l.width + lx) * 4], 4);
			}
		}
	}
	RepeatDab();
}

RectI Document::ContinueStroke(PointF pos) {
	stroke.frame_dirty = {};
	if (!stroke.active) return {};
	// A unit interval along the Euclidean path can miss the final pixel or
	// hit one twice on diagonals. Rasterize consecutive one-pixel samples
	// once per crossed cell, including short moves across a pixel boundary.
	if (stroke.brush.size == 1 && stroke.brush.spacing <= 1.f) {
		int x = int(std::floor(stroke.last_pos.x)), y = int(std::floor(stroke.last_pos.y));
		int end_x = int(std::floor(pos.x)), end_y = int(std::floor(pos.y));
		int dx = std::abs(end_x - x), dy = std::abs(end_y - y);
		int step_x = x < end_x ? 1 : -1, step_y = y < end_y ? 1 : -1;
		int error = dx - dy;
		while (x != end_x || y != end_y) {
			int twice = 2 * error;
			if (twice > -dy) { x += step_x; error -= dy; }
			if (twice < dx) { y += step_y; error += dx; }
			StampDab(*this, {x + .5f, y + .5f});
		}
		stroke.carry_dist = 0.f;
		stroke.last_pos = pos;
		return FinishDabs(stroke);
	}
	float dx = pos.x - stroke.last_pos.x;
	float dy = pos.y - stroke.last_pos.y;
	float dist = std::hypot(dx, dy);
	float step = std::max(1.f, stroke.brush.size * std::max(0.05f, stroke.brush.spacing));
	if (dist + stroke.carry_dist < step) {
		stroke.carry_dist += dist;
		stroke.last_pos = pos;
		return {};
	}
	float ux = dx / std::max(1e-5f, dist);
	float uy = dy / std::max(1e-5f, dist);
	float d = step - stroke.carry_dist;
	while (d <= dist) {
		PointF p{stroke.last_pos.x + ux * d, stroke.last_pos.y + uy * d};
		StampDab(*this, p);
		d += step;
	}
	stroke.carry_dist = dist - (d - step);
	stroke.last_pos = pos;
	return FinishDabs(stroke);
}

RectI Document::RepeatDab() {
	stroke.frame_dirty = {};
	if (!stroke.active) return {};
	StampDab(*this, stroke.last_pos);
	return FinishDabs(stroke);
}

void Document::EndStroke(std::string const& history_label) {
	if (!stroke.active) return;
	stroke.active = false;
	stroke.tiles.clear();
	stroke.clone_composite = std::vector<uint8_t>();
	stroke.kernel_patch.clear();
	stroke.smudge_pickup.clear();
	PushHistory(history_label);
}

// ============================================================================
// Paint Bucket / Magic Eraser / Gradient / Shape / Path
// ============================================================================
void Document::PaintBucket(int cx, int cy, RGBA color, int tolerance, bool contiguous,
	bool antialias, bool sample_all_layers, int opacity) {
	auto *l = ActiveLayer();
	if (!l || l->IsLockedForPaint(editing_mask) || cx < 0 || cy < 0 || cx >= width || cy >= height) return;
	EnsureLayerCoversCanvas(*l);

	bool on_mask = editing_mask && l->has_mask;
	bool sample_mask = on_mask && !sample_all_layers;
	std::vector<uint8_t> composite;
	if (sample_all_layers) composite = Composite(true, false);
	auto const& src = sample_all_layers ? composite : l->rgba;
	int sx = sample_all_layers ? cx : (cx - l->x);
	int sy = sample_all_layers ? cy : (cy - l->y);
	int sw = sample_all_layers ? width : l->width;
	int sh = sample_all_layers ? height : l->height;
	if (sx < 0 || sy < 0 || sx >= sw || sy >= sh) return;

	size_t seed = static_cast<size_t>(sy) * sw + sx;
	int tol = std::clamp(tolerance, 0, 255);

	// Find the entire fill region before writing. A mask-only document does
	// not require an RGBA copy or even a backing pixel buffer for this pass.
	auto match = [&](size_t index) {
		if (sample_mask) return std::abs(l->mask[index] - l->mask[seed]) <= tol;
		size_t off = index * 4;
		auto *origin = src.data() + seed * 4;
		if (origin[3] == 0) return src[off + 3] <= tol;
		if (src[off + 3] == 0) return false;
		return std::max({
			std::abs(src[off] - origin[0]), std::abs(src[off + 1] - origin[1]),
			std::abs(src[off + 2] - origin[2]), std::abs(src[off + 3] - origin[3])
		}) <= tol;
	};

	std::vector<uint8_t> mask(static_cast<size_t>(width) * height, 0);
	if (contiguous) {
		std::vector<uint8_t> vis(static_cast<size_t>(width) * height, 0);
		std::queue<int> q;
		int start = cy * width + cx;
		vis[static_cast<size_t>(start)] = 1;
		q.push(start);
		while (!q.empty()) {
			int cur = q.front(); q.pop();
			int x = cur % width, y = cur / width;
			mask[static_cast<size_t>(cur)] = 255;
			static constexpr int dx4[4] = {-1, 1, 0, 0};
			static constexpr int dy4[4] = {0, 0, -1, 1};
			for (int d = 0; d < 4; ++d) {
				int nx = x + dx4[d], ny = y + dy4[d];
				if (nx < 0 || ny < 0 || nx >= width || ny >= height) continue;
				int ni = ny * width + nx;
				if (vis[static_cast<size_t>(ni)]) continue;
				vis[static_cast<size_t>(ni)] = 1;
				int qx = sample_all_layers ? nx : (nx - l->x);
				int qy = sample_all_layers ? ny : (ny - l->y);
				if (qx < 0 || qy < 0 || qx >= sw || qy >= sh) continue;
				if (match(static_cast<size_t>(qy) * sw + qx)) q.push(ni);
			}
		}
	}
	else {
		for (int y = 0; y < height; ++y) {
			int qy = sample_all_layers ? y : (y - l->y);
			if (qy < 0 || qy >= sh) continue;
			for (int x = 0; x < width; ++x) {
				int qx = sample_all_layers ? x : (x - l->x);
				if (qx < 0 || qx >= sw) continue;
				if (match(static_cast<size_t>(qy) * sw + qx))
					mask[static_cast<size_t>(y) * width + x] = 255;
			}
		}
	}
	if (antialias) mask = GaussianBlurAlpha(mask, width, height, 0.5f);

	float op = Clamp01(opacity / 100.f);
	for (int y = 0; y < height; ++y) {
		int ly = y - l->y;
		for (int x = 0; x < width; ++x) {
			int lx = x - l->x;
			uint8_t m = mask[static_cast<size_t>(y) * width + x];
			if (!m) continue;
			uint8_t sel = selection.Sample(x, y);
			if (!sel) continue;
			size_t off = (static_cast<size_t>(ly) * l->width + lx) * 4;
			if (on_mask) {
				uint8_t& value = l->mask[off / 4];
				float weight = op * (m / 255.f) * (sel / 255.f) * (color.a / 255.f);
				float gray = 0.299f * color.r + 0.587f * color.g + 0.114f * color.b;
				value = ClampByte(value * (1.f - weight) + gray * weight);
				continue;
			}
			if (l->lock_transparent && l->rgba[off + 3] == 0) continue;
			uint8_t orig_a = l->rgba[off + 3];
			RGBA dst{l->rgba[off], l->rgba[off + 1], l->rgba[off + 2], orig_a};
			RGBA out = BlendPixel(dst, color, BlendMode::Normal, op * (m / 255.f) * (sel / 255.f));
			l->rgba[off] = out.r;
			l->rgba[off + 1] = out.g;
			l->rgba[off + 2] = out.b;
			l->rgba[off + 3] = l->lock_transparent ? orig_a : out.a;
		}
	}
	PushHistory("Paint Bucket");
}

void Document::MagicEraser(int cx, int cy, int tolerance, bool contiguous, bool antialias, int opacity) {
	auto *l = ActiveLayer();
	if (!l || l->IsLockedForErase(editing_mask) || cx < 0 || cy < 0 || cx >= width || cy >= height) return;
	int lx0 = cx - l->x;
	int ly0 = cy - l->y;
	if (lx0 < 0 || ly0 < 0 || lx0 >= l->width || ly0 >= l->height) return;
	bool on_mask = editing_mask && l->has_mask;
	size_t seed = static_cast<size_t>(ly0) * l->width + lx0;
	if (on_mask ? l->mask[seed] == 0 : l->rgba[seed * 4 + 3] == 0) return;

	int tol = std::clamp(tolerance, 0, 255);
	auto match = [&](size_t index) {
		if (on_mask) return std::abs(l->mask[index] - l->mask[seed]) <= tol;
		if (!l->rgba[index * 4 + 3]) return false;
		for (int channel = 0; channel < 4; ++channel) {
			if (std::abs(l->rgba[index * 4 + channel] - l->rgba[seed * 4 + channel]) > tol) return false;
		}
		return true;
	};

	std::vector<uint8_t> mask(static_cast<size_t>(l->width) * l->height, 0);
	if (contiguous) {
		std::vector<uint8_t> vis(static_cast<size_t>(l->width) * l->height, 0);
		std::queue<int> q;
		int start = ly0 * l->width + lx0;
		vis[static_cast<size_t>(start)] = 1;
		q.push(start);
		while (!q.empty()) {
			int cur = q.front(); q.pop();
			int x = cur % l->width, y = cur / l->width;
			mask[static_cast<size_t>(cur)] = 255;
			static constexpr int dx4[4] = {-1, 1, 0, 0};
			static constexpr int dy4[4] = {0, 0, -1, 1};
			for (int d = 0; d < 4; ++d) {
				int nx = x + dx4[d], ny = y + dy4[d];
				if (nx < 0 || ny < 0 || nx >= l->width || ny >= l->height) continue;
				int ni = ny * l->width + nx;
				if (vis[static_cast<size_t>(ni)]) continue;
				vis[static_cast<size_t>(ni)] = 1;
				if (match(static_cast<size_t>(ni))) q.push(ni);
			}
		}
	}
	else {
		for (size_t i = 0; i < static_cast<size_t>(l->width) * l->height; ++i) {
			if (match(i)) mask[i] = 255;
		}
	}
	if (antialias) mask = GaussianBlurAlpha(mask, l->width, l->height, 0.5f);

	float op = Clamp01(opacity / 100.f);
	for (int y = 0; y < l->height; ++y) {
		for (int x = 0; x < l->width; ++x) {
			size_t idx = static_cast<size_t>(y) * l->width + x;
			if (!mask[idx]) continue;
			uint8_t sel = selection.Sample(l->x + x, l->y + y);
			if (!sel) continue;
			float e = op * (mask[idx] / 255.f) * (sel / 255.f);
			auto& alpha = on_mask ? l->mask[idx] : l->rgba[idx * 4 + 3];
			alpha = ClampByte(alpha * (1.f - e));
			if (!on_mask && !alpha)
				l->rgba[idx * 4] = l->rgba[idx * 4 + 1] = l->rgba[idx * 4 + 2] = 0;
		}
	}
	PushHistory("Magic Eraser");
}

void Document::ApplyGradient(LayerAdjustment const& gradient, int opacity, BlendMode mode) {
	auto *layer = ActiveLayer();
	if (!layer || layer->IsLockedForPaint(editing_mask) || !ValidGradient(gradient) || opacity <= 0) return;
	EnsureLayerCoversCanvas(*layer);
	RectI bounds{0, 0, width, height};
	RectI area = selection.active ? selection.Bounds() : bounds;
	if (area.Empty()) return;
	Layer colors;
	colors.adjustment = gradient;
	colors.width = area.w;
	float alpha = Clamp01(opacity / 100.f) / 255.f;
	// Keep a bounded working set even when painting an 8192 x 8192 mask.
	constexpr int rows = 128;
	for (int top = area.y; top < area.Bottom(); top += rows) {
		colors.height = std::min(rows, area.Bottom() - top);
		RenderGradientPreview(colors, bounds, {area.x, top, area.w, colors.height});
		auto const *color = colors.rgba.data();
		for (int y = top; y < top + colors.height; ++y) {
			size_t index = static_cast<size_t>(y - layer->y) * layer->width + area.x - layer->x;
			for (int x = area.x; x < area.Right(); ++x, ++index, color += 4) {
				float opacity_at = alpha * selection.Sample(x, y);
				if (!opacity_at || !color[3]) continue;
				RGBA src{color[0], color[1], color[2], color[3]};
				if (editing_mask && layer->has_mask) {
					auto& value = layer->mask[index];
					auto result = BlendPixel({value, value, value, 255}, src, mode, opacity_at);
					value = ClampByte(.299f * result.r + .587f * result.g + .114f * result.b);
					continue;
				}
				auto *pixel = layer->rgba.data() + index * 4;
				if (layer->lock_transparent && !pixel[3]) continue;
				RGBA dst{pixel[0], pixel[1], pixel[2], pixel[3]};
				RGBA out = BlendPixel(dst, src, mode, opacity_at);
				if (layer->lock_transparent) out.a = dst.a;
				std::memcpy(pixel, &out, 4);
			}
		}
	}
	if (editing_mask && previewing_filter && EditableGradient(*layer)) UpdateFillLayer(*layer);
	PushHistory("Gradient");
}

void Document::DrawShape(ShapeKind kind, RectI bounds, PointF line_p0, PointF line_p1,
	bool fill_enabled, RGBA fill_color,
	bool stroke_enabled, RGBA stroke_color, int stroke_width,
	int corner_radius, int polygon_sides, bool antialias) {
	auto *l = ActiveLayer();
	if (!l || l->IsLockedForPaint()) return;
	EnsureLayerCoversCanvas(*l);

	float half_sw = std::max(0.5f, stroke_width * 0.5f);
	int pad = static_cast<int>(std::ceil(half_sw)) + 3;
	int x0, y0, x1, y1;
	if (kind == ShapeKind::Line) {
		x0 = std::clamp(static_cast<int>(std::floor(std::min(line_p0.x, line_p1.x))) - pad, 0, width);
		y0 = std::clamp(static_cast<int>(std::floor(std::min(line_p0.y, line_p1.y))) - pad, 0, height);
		x1 = std::clamp(static_cast<int>(std::ceil(std::max(line_p0.x, line_p1.x))) + pad, 0, width);
		y1 = std::clamp(static_cast<int>(std::ceil(std::max(line_p0.y, line_p1.y))) + pad, 0, height);
	}
	else {
		if (bounds.Empty()) return;
		x0 = std::clamp(bounds.x - pad, 0, width);
		y0 = std::clamp(bounds.y - pad, 0, height);
		x1 = std::clamp(bounds.Right() + pad, 0, width);
		y1 = std::clamp(bounds.Bottom() + pad, 0, height);
	}

	float cx = bounds.x + bounds.w * 0.5f;
	float cy = bounds.y + bounds.h * 0.5f;
	float hx = bounds.w * 0.5f;
	float hy = bounds.h * 0.5f;
	float r = kind == ShapeKind::RoundedRect ? std::min({static_cast<float>(corner_radius), hx, hy}) : 0.f;

	std::vector<PointF> poly;
	if (kind == ShapeKind::Polygon) {
		int sides = std::clamp(polygon_sides, 3, 24);
		for (int i = 0; i < sides; ++i) {
			float a = -kPi * 0.5f + 2.f * kPi * i / sides;
			poly.push_back({cx + hx * std::cos(a), cy + hy * std::sin(a)});
		}
	}

	for (int y = y0; y < y1; ++y) {
		int ly = y - l->y;
		for (int x = x0; x < x1; ++x) {
			int lx = x - l->x;
			uint8_t sel = selection.Sample(x, y);
			if (!sel) continue;
			float px = x + 0.5f, py = y + 0.5f;
			float sd = 1e6f;
			if (kind == ShapeKind::Line) {
				float d = DistPointToSegment(px, py, line_p0.x, line_p0.y, line_p1.x, line_p1.y);
				float cov = antialias ? Clamp01(half_sw + 0.5f - d) : (d <= half_sw ? 1.f : 0.f);
				if (cov > 0.f) {
					size_t off = (static_cast<size_t>(ly) * l->width + lx) * 4;
					RGBA dst{l->rgba[off], l->rgba[off + 1], l->rgba[off + 2], l->rgba[off + 3]};
					RGBA c = stroke_enabled ? stroke_color : fill_color;
					RGBA out = BlendPixel(dst, c, BlendMode::Normal, cov * (sel / 255.f));
					l->rgba[off] = out.r; l->rgba[off + 1] = out.g; l->rgba[off + 2] = out.b;
					l->rgba[off + 3] = l->lock_transparent ? dst.a : out.a;
				}
				continue;
			}
			else if (kind == ShapeKind::Rectangle || kind == ShapeKind::RoundedRect) {
				sd = SdRoundedBox(px, py, cx, cy, hx, hy, r);
			}
			else if (kind == ShapeKind::Ellipse) {
				float dx = (px - cx) / std::max(0.5f, hx);
				float dy = (py - cy) / std::max(0.5f, hy);
				float d = std::hypot(dx, dy);
				float grad = std::hypot(dx / std::max(0.5f, hx), dy / std::max(0.5f, hy));
				sd = grad > 1e-6f ? (d - 1.f) / grad : (d - 1.f) * std::min(hx, hy);
			}
			else if (kind == ShapeKind::Polygon) {
				float min_edge = 1e6f;
				for (size_t i = 0; i < poly.size(); ++i) {
					auto const& a = poly[i];
					auto const& b = poly[(i + 1) % poly.size()];
					min_edge = std::min(min_edge, DistPointToSegment(px, py, a.x, a.y, b.x, b.y));
				}
				sd = PointInPolygon(px, py, poly) ? -min_edge : min_edge;
			}

			size_t off = (static_cast<size_t>(ly) * l->width + lx) * 4;
			if (l->lock_transparent && l->rgba[off + 3] == 0) continue;
			uint8_t orig_a = l->rgba[off + 3];
			RGBA dst{l->rgba[off], l->rgba[off + 1], l->rgba[off + 2], orig_a};

			if (fill_enabled) {
				float fcov = antialias ? Clamp01(0.5f - sd) : (sd <= 0.f ? 1.f : 0.f);
				if (fcov > 0.f)
					dst = BlendPixel(dst, fill_color, BlendMode::Normal, fcov * (sel / 255.f));
			}
			if (stroke_enabled && stroke_width > 0) {
				float edge_d = std::fabs(sd) - half_sw;
				float scov = antialias ? Clamp01(0.5f - edge_d) : (edge_d <= 0.f ? 1.f : 0.f);
				if (scov > 0.f)
					dst = BlendPixel(dst, stroke_color, BlendMode::Normal, scov * (sel / 255.f));
			}
			l->rgba[off] = dst.r;
			l->rgba[off + 1] = dst.g;
			l->rgba[off + 2] = dst.b;
			l->rgba[off + 3] = l->lock_transparent ? orig_a : dst.a;
		}
	}
	PushHistory("Shape");
}

void Document::LoadPathAsSelection(int path_idx, SelectionOp op, int feather) {
	if (path_idx < 0 || path_idx >= static_cast<int>(paths.size())) return;
	auto pts = paths[static_cast<size_t>(path_idx)].Flatten(16);
	if (pts.size() < 3) return;
	selection.SetPolygon(pts, op, feather, true);
	PushHistory("Load Path as Selection");
}

void Document::FillPath(int path_idx, RGBA color, int opacity) {
	if (path_idx < 0 || path_idx >= static_cast<int>(paths.size())) return;
	if (!ActiveLayer() || ActiveLayer()->IsLockedForPaint(editing_mask)) return;
	auto pts = paths[static_cast<size_t>(path_idx)].Flatten(16);
	if (pts.size() < 3) return;
	SelectionMask area;
	area.Reset(width, height);
	area.SetPolygon(pts, SelectionOp::Replace, 0, true);
	if (area.active && selection.active) area.CombineMask(selection.alpha, SelectionOp::Intersect);
	if (!area.active) return;
	std::swap(selection, area);
	bool preview = std::exchange(previewing_filter, true);
	FillSelection(color, opacity);
	previewing_filter = preview;
	std::swap(selection, area);
	PushHistory("Fill Path");
}

void Document::StrokePath(int path_idx, RGBA color, BrushSettings const& settings) {
	if (path_idx < 0 || path_idx >= static_cast<int>(paths.size())) return;
	auto pts = paths[static_cast<size_t>(path_idx)].Flatten(16);
	if (pts.size() < 2) return;
	BeginBrushStroke(pts[0], color, settings, false);
	for (size_t i = 1; i < pts.size(); ++i)
		ContinueStroke(pts[i]);
	if (paths[static_cast<size_t>(path_idx)].closed)
		ContinueStroke(pts[0]);
	EndStroke("Stroke Path");
}

// ============================================================================
// Geometry & Transforms
// ============================================================================
std::vector<uint8_t> ResizeMask(std::vector<uint8_t> const& mask, int w, int h, int nw, int nh,
	ResampleMethod method) {
	if (w < 1 || h < 1 || nw < 1 || nh < 1 || mask.size() != size_t(w) * h) return {};
	if (w == nw && h == nh) return mask;
	if (std::all_of(mask.begin(), mask.end(), [&](uint8_t value) { return value == mask.front(); }))
		return std::vector<uint8_t>(size_t(nw) * nh, mask.front());
	std::vector<uint8_t> rgba(mask.size() * 4, 255);
	for (size_t i = 0; i < mask.size(); ++i) rgba[i * 4 + 3] = mask[i];
	auto scaled = ResampleRGBA(rgba, w, h, nw, nh, method);
	std::vector<uint8_t> alpha(static_cast<size_t>(nw) * nh);
	for (size_t i = 0; i < alpha.size(); ++i) alpha[i] = scaled[i * 4 + 3];
	return alpha;
}

// All mask coordinates are in canvas pixels. Treat the live selection, the
// previous selection and named channels identically, without editing history.
static void TransformChannels(Document& doc, auto convert) {
	auto transform = [&](SelectionMask const& source) {
		SelectionMask result;
		result.width = doc.width;
		result.height = doc.height;
		if (source.active) {
			result.alpha = convert(source.alpha, source.width, source.height);
			result.UpdateActiveFlag();
		}
		else result.alpha.resize(size_t(doc.width) * doc.height);
		if (!source.last_alpha.empty())
			result.last_alpha = convert(source.last_alpha, source.width, source.height);
		return result;
	};
	doc.selection = transform(doc.selection);
	for (auto& [name, channel] : doc.saved_selections)
		channel = std::make_shared<SelectionMask const>(transform(*channel));
}

static void RemapChannels(Document& doc, auto source_position) {
	TransformChannels(doc, [&](std::vector<uint8_t> const& source, int w, int h) {
		std::vector<uint8_t> result(size_t(doc.width) * doc.height);
		for (int y = 0; y < doc.height; ++y) {
			for (int x = 0; x < doc.width; ++x) {
				auto [sx, sy] = source_position(x, y);
				if (sx >= 0 && sy >= 0 && sx < w && sy < h)
					result[size_t(y) * doc.width + x] = source[size_t(sy) * w + sx];
			}
		}
		return result;
	});
}

static bool TransformPaths(Document& doc, auto transform) {
	auto apply = [&](PointF& point) {
		point = transform(point);
		return std::abs(point.x) <= 1e6f && std::abs(point.y) <= 1e6f;
	};
	for (auto& path : doc.paths) {
		for (auto& a : path.anchors)
			if (!apply(a.pt) || (a.has_in && !apply(a.in_ctrl)) || (a.has_out && !apply(a.out_ctrl))) return false;
	}
	return true;
}

static bool OffsetChannelsAndGuides(Document& doc, int dx, int dy) {
	if (!TransformPaths(doc, [=](PointF p) { return PointF{p.x + dx, p.y + dy}; })) return false;
	RemapChannels(doc, [=](int x, int y) { return std::pair{x - dx, y - dy}; });
	for (int& x : doc.guides_x) x += dx;
	for (int& y : doc.guides_y) y += dy;
	std::erase_if(doc.guides_x, [&](int x) { return x < 0 || x > doc.width; });
	std::erase_if(doc.guides_y, [&](int y) { return y < 0 || y > doc.height; });
	return true;
}

static void RemapGradientLayer(Layer& layer, RectI before, int width, int height, GradientTransform transform) {
	auto after = GradientBounds(layer, width, height);
	TransformGradient(layer.adjustment, before, after, transform);
	RenderGradientPreview(layer, after, {layer.x, layer.y, layer.width, layer.height});
}

// Translate an editable fill without resampling its color field. For a
// non-destructive crop, retain the mask outside the visible canvas too.
static void ResizeGradientCanvas(Layer& layer, int width, int height, int new_w, int new_h,
	int dx, int dy, bool trim) {
	auto before = GradientBounds(layer, width, height);
	int x = layer.x + dx, y = layer.y + dy;
	int left = trim ? 0 : std::min(0, x), top = trim ? 0 : std::min(0, y);
	int right = trim ? new_w : std::max(new_w, x + layer.width);
	int bottom = trim ? new_h : std::max(new_h, y + layer.height);
	if (layer.has_mask && (x != left || y != top || layer.width != right - left || layer.height != bottom - top)) {
		// A reveal-all mask extends the fill. A selection mask keeps its
		// original coverage instead of revealing a rim on expansion.
		bool reveal = std::all_of(layer.mask.begin(), layer.mask.end(), [](uint8_t a) { return a == 255; });
		std::vector<uint8_t> mask(static_cast<size_t>(right - left) * (bottom - top), reveal ? 255 : 0);
		int start = std::max(x, left), end = std::min(x + layer.width, right);
		for (int row = std::max(y, top); !reveal && start < end && row < std::min(y + layer.height, bottom); ++row) {
			auto src = static_cast<size_t>(row - y) * layer.width + (start - x);
			auto dst = static_cast<size_t>(row - top) * (right - left) + (start - left);
			std::copy_n(layer.mask.data() + src, end - start, mask.data() + dst);
		}
		layer.mask = std::move(mask);
	}
	layer.x = left;
	layer.y = top;
	layer.width = right - left;
	layer.height = bottom - top;
	RemapGradientLayer(layer, before, new_w, new_h, {1, 0, double(dx), 0, 1, double(dy)});
}

// An off-canvas layer retained by a small crop can be much larger than the canvas.
// Compute the two scaled edges together so adjacent layers still meet after rounding.
static RectI ScaledBounds(Layer const& layer, RectI rect, int w, int h) {
	auto axis = [](int offset, int length, int source, int target) {
		double scale = double(target) / source;
		double start = std::round(offset * scale);
		double size = std::max(1., std::round((offset + length) * scale) - start);
		if (std::abs(start) > 1e6 || size > 16384) return std::pair{0, 0};
		return std::pair{int(start), int(size)};
	};
	auto [x, width] = axis(layer.x - rect.x, layer.width, rect.w, w);
	auto [y, height] = axis(layer.y - rect.y, layer.height, rect.h, h);
	return {x, y, width, height};
}

bool CanResizeImage(Document const& doc, RectI rect, int w, int h, bool trim) {
	if (rect.Empty() || w < 1 || h < 1 || w > 8192 || h > 8192) return false;
	size_t pixels = 0;
	for (auto const& layer : doc.layers) {
		if (layer.is_group) continue;
		auto box = trim ? RectI{0, 0, w, h} : ScaledBounds(layer, rect, w, h);
		if (box.Empty() || box.w * box.h > 8192 * 8192) return false;
		pixels += box.w * box.h;
	}
	if (pixels > 16384U * 16384U) return false;
	for (auto const& path : doc.paths) {
		auto fits = [&](PointF p) {
			return std::abs((double(p.x) - rect.x) * w / rect.w) <= 1e6 &&
				std::abs((double(p.y) - rect.y) * h / rect.h) <= 1e6;
		};
		for (auto const& a : path.anchors)
			if (!fits(a.pt) || (a.has_in && !fits(a.in_ctrl)) || (a.has_out && !fits(a.out_ctrl))) return false;
	}
	return true;
}

void LayerEffects::Scale(double factor) {
	auto scale = [&](int& value, int maximum, int minimum = 0) {
		value = std::clamp(int(std::lround(value * factor)), minimum, maximum);
	};
	if (drop_shadow) { scale(shadow_distance, 300); scale(shadow_size, 250); }
	if (stroke) scale(stroke_size, 250, 1);
	if (outer_glow) scale(glow_size, 250);
	if (bevel) { scale(bevel_size, 250, 1); scale(bevel_soften, 16); }
	if (inner_shadow) { scale(inner_shadow_distance, 300); scale(inner_shadow_size, 250); }
	if (inner_glow) scale(inner_glow_size, 250);
	if (satin) { scale(satin_distance, 300); scale(satin_size, 250); }
	if (pattern_overlay) scale(pattern_scale, 1000, 1);
}

static void ResizeType(TextMetadata& text, double sx, double sy) {
	auto scaled = [](int value, double scale, int minimum, int maximum) {
		return int(std::lround(std::clamp(value * scale, double(minimum), double(maximum))));
	};
	text.origin_x = scaled(text.origin_x, sx, -65536, 65536);
	text.origin_y = scaled(text.origin_y, sy, -65536, 65536);
	int original_size = text.font_size;
	text.font_size = scaled(original_size, sy, 1, 2048);
	double font_scale = double(text.font_size) / original_size;
	text.width_scale = scaled(text.width_scale, sx / font_scale, 1, 1000);
	text.height_scale = scaled(text.height_scale, sy / font_scale, 1, 1000);
	for (auto *value : {&text.line_gap, &text.leading, &text.indent_left, &text.indent_right, &text.space_before, &text.space_after})
		*value = scaled(*value, font_scale, 0, 4096);
	text.indent_first = scaled(text.indent_first, font_scale, -4096, 4096);
	text.baseline_shift = scaled(text.baseline_shift, text.vertical ? sx : sy, -4096, 4096);
	if (text.box_width) text.box_width = scaled(text.box_width, font_scale, 1, 16384);
}

bool FrameContent::SetCenter(double x, double y) {
	double left = x - image.w * .5, top = y - image.h * .5;
	constexpr int limit = 1 << 30;
	if (std::abs(left) > limit || std::abs(top) > limit || left + image.w > INT_MAX || top + image.h > INT_MAX) return false;
	image.x = int(std::lround(left));
	image.y = int(std::lround(top));
	offset_x = float(left - image.x);
	offset_y = float(top - image.y);
	return true;
}

static bool ResizeFrameContent(Layer& layer, RectI rect, ResampleMethod method) {
	auto frame = std::make_shared<FrameContent>(*layer.frame);
	if (frame->source) {
		double sx = double(rect.w) / layer.width, sy = double(rect.h) / layer.height;
		auto& image = frame->image;
		double x = (image.x + image.w * .5 + frame->offset_x) * sx;
		double y = (image.y + image.h * .5 + frame->offset_y) * sy;
		double a = frame->rotation * std::numbers::pi / 18000;
		double w = image.w * std::hypot(std::cos(a) * sx, std::sin(a) * sy);
		double h = image.h * std::hypot(std::sin(a) * sx, std::cos(a) * sy);
		if (w > (1 << 30) || h > (1 << 30)) return false;
		image.w = std::max(1, int(std::lround(w)));
		image.h = std::max(1, int(std::lround(h)));
		if (!frame->SetCenter(x, y)) return false;
	}
	layer.rgba = RenderFrame(*frame, frame->image, rect.w, rect.h, method);
	layer.frame = std::move(frame);
	return !layer.rgba.empty();
}

bool Document::ResizeImage(int new_w, int new_h, ResampleMethod method, int resolution, bool scale_styles) {
	if (!resolution) resolution = dpi;
	if (resolution < 1 || resolution > 1200) return false;
	if (new_w == width && new_h == height) {
		if (dpi == resolution) return true;
		dpi = resolution;
		PushHistory("Image Size");
		return true;
	}
	RectI canvas{0, 0, width, height};
	if (!CanResizeImage(*this, canvas, new_w, new_h, false)) return false;
	double sx = double(new_w) / width, sy = double(new_h) / height;
	double factor = std::sqrt(sx * sy);
	return ApplyGeometry(*this, "Image Size", [&](Document& next) {
		for (auto& layer : next.layers) {
			if (layer.is_group || layer.IsEmpty()) continue;
			auto box = ScaledBounds(layer, canvas, new_w, new_h);
			bool gradient = EditableGradient(layer);
			RectI before = gradient ? GradientBounds(layer, canvas.w, canvas.h) : RectI{};
			auto& text = layer.text_meta;
			bool typeset = text.active && text.raster_checksum &&
				text.raster_checksum == RasterChecksum(layer.width, layer.height, layer.rgba);
			if (layer.frame) {
				if (!ResizeFrameContent(layer, box, method)) return false;
			}
			else if (layer.IsAdjustment()) layer.rgba.assign(size_t(box.w) * box.h * 4, 0);
			else if (!gradient) layer.rgba = ResampleRGBA(layer.rgba, layer.width, layer.height, box.w, box.h, method);
			if (layer.has_mask) layer.mask = ResizeMask(layer.mask, layer.width, layer.height, box.w, box.h, method);
			layer.x = box.x;
			layer.y = box.y;
			layer.width = box.w;
			layer.height = box.h;
			if (gradient) RemapGradientLayer(layer, before, new_w, new_h, {sx, 0, 0, 0, sy, 0});
			if (text.active) ResizeType(text, sx, sy);
			if (typeset) text.raster_checksum = RasterChecksum(box.w, box.h, layer.rgba);
			if (scale_styles) layer.effects.Scale(factor);
			if (layer.adjustment.kind == AdjustmentKind::Pattern) {
				auto& scale = layer.adjustment.values[2];
				scale = std::clamp(int(std::lround(scale * factor)), 1, 1000);
				next.UpdateFillLayer(layer);
			}
		}
		next.width = new_w;
		next.height = new_h;
		next.dpi = resolution;
		TransformChannels(next, [=](auto const& bytes, int w, int h) {
			return ResizeMask(bytes, w, h, new_w, new_h, method);
		});
		if (!TransformPaths(next, [=](PointF p) { return PointF{float(p.x * sx), float(p.y * sy)}; })) return false;
		for (int& x : next.guides_x) x = int(std::lround(x * sx));
		for (int& y : next.guides_y) y = int(std::lround(y * sy));
		return true;
	});
}

static bool ChangeCanvas(Document& doc, int w, int h, int dx, int dy,
	std::optional<RGBA> fill, std::string extension_name, char const *action) {
	if (w < 1 || h < 1 || w > 8192 || h > 8192) return false;
	if (w == doc.width && h == doc.height && !dx && !dy) return true;
	bool extend = fill && fill->a && (w > doc.width || h > doc.height);
	size_t count = 0, pixels = 0;
	for (auto const& layer : doc.layers) {
		if (!layer.is_reference) ++count;
		if (layer.is_group) continue;
		int x = layer.x + dx, y = layer.y + dy;
		if (std::abs(x) > 1000000 || std::abs(y) > 1000000) return false;
		if (!layer.IsParametric()) continue;
		int width = std::max(w, x + layer.width) - std::min(0, x);
		int height = std::max(h, y + layer.height) - std::min(0, y);
		if (width > 16384 || height > 16384 || width * height > 8192 * 8192) return false;
		pixels += width * height;
	}
	if (pixels > 16384U * 16384U || (extend && (count >= 4096 || doc.next_layer_id >= (1 << 30)))) return false;
	int old_w = doc.width, old_h = doc.height;
	return ApplyGeometry(doc, action, [&](Document& next) {
		next.width = w;
		next.height = h;
		for (auto& layer : next.layers) {
			if (layer.is_group) continue;
			if (EditableGradient(layer)) {
				ResizeGradientCanvas(layer, old_w, old_h, w, h, dx, dy, false);
				continue;
			}
			layer.x += dx;
			layer.y += dy;
			if (layer.IsParametric()) next.EnsureLayerCoversCanvas(layer);
		}
		if (extend) {
			// Keep the extension behind the art, above the video reference. Never
			// paint over the old canvas, even when the bottom layer is smaller.
			Layer border;
			border.id = next.next_layer_id++;
			border.name = std::move(extension_name);
			border.width = w;
			border.height = h;
			border.rgba.resize(size_t(w) * h * 4);
			for (int y = 0; y < h; ++y) {
				for (int x = 0; x < w; ++x) {
					if (y >= dy && y < dy + old_h && x >= dx && x < dx + old_w) continue;
					auto *p = border.rgba.data() + (size_t(y) * w + x) * 4;
					p[0] = fill->r; p[1] = fill->g; p[2] = fill->b; p[3] = fill->a;
				}
			}
			auto pos = std::find_if(next.layers.begin(), next.layers.end(), [](Layer const& l) { return !l.is_reference; });
			if (next.active_layer >= pos - next.layers.begin()) ++next.active_layer;
			next.layers.insert(pos, std::move(border));
		}
		return OffsetChannelsAndGuides(next, dx, dy);
	});
}

bool Document::ResizeCanvas(int new_w, int new_h, int anchor_x, int anchor_y,
	std::optional<RGBA> fill, std::string extension_name) {
	if (new_w < 1 || new_h < 1 || new_w > 8192 || new_h > 8192) return false;
	return ChangeCanvas(*this, new_w, new_h, CanvasOffset(new_w - width, anchor_x), CanvasOffset(new_h - height, anchor_y),
		fill, std::move(extension_name), "Canvas Size");
}

bool Document::RevealAll() {
	int left = 0, top = 0, right = width, bottom = height;
	for (auto const& layer : layers) {
		if (layer.is_group || layer.is_reference || layer.IsAdjustment()) continue;
		if (layer.x >= 0 && layer.y >= 0 && layer.x + layer.width <= width && layer.y + layer.height <= height) continue;
		auto box = TransformContentBounds(layer);
		if (box.Empty()) continue;
		left = std::min(left, box.x);
		top = std::min(top, box.y);
		right = std::max(right, box.Right());
		bottom = std::max(bottom, box.Bottom());
	}
	return ChangeCanvas(*this, right - left, bottom - top, -left, -top, {}, {}, "Reveal All");
}

bool Document::Crop(RectI rect, bool delete_cropped) {
	int x0 = std::clamp(rect.x, 0, width);
	int y0 = std::clamp(rect.y, 0, height);
	int x1 = std::clamp(rect.Right(), 0, width);
	int y1 = std::clamp(rect.Bottom(), 0, height);
	int nw = x1 - x0, nh = y1 - y0;
	if (nw <= 0 || nh <= 0 || !CanResizeImage(*this, {x0, y0, nw, nh}, nw, nh, delete_cropped)) return false;

	return ApplyGeometry(*this, "Crop", [&](Document& next) {
		for (auto& layer : next.layers) {
			if (layer.is_group) continue;
			if (EditableGradient(layer)) {
				ResizeGradientCanvas(layer, next.width, next.height, nw, nh, -x0, -y0, delete_cropped);
				continue;
			}
			layer.x -= x0;
			layer.y -= y0;
			if (delete_cropped) {
				bool typeset = layer.text_meta.active && layer.text_meta.raster_checksum &&
					layer.text_meta.raster_checksum == RasterChecksum(layer.width, layer.height, layer.rgba);
				if (layer.text_meta.active) {
					auto& text = layer.text_meta;
					text.origin_x = std::clamp(text.origin_x + layer.x, -65536, 65536);
					text.origin_y = std::clamp(text.origin_y + layer.y, -65536, 65536);
				}
				if (layer.frame) {
					auto frame = std::make_shared<FrameContent>(*layer.frame);
					frame->shape = FrameShape::Selection;
					if (frame->source) {
						auto const& image = frame->image;
						if (!frame->SetCenter(image.x + image.w * .5 + frame->offset_x + layer.x,
							image.y + image.h * .5 + frame->offset_y + layer.y)) return false;
					}
					layer.frame = std::move(frame);
				}
				std::vector<uint8_t> nrgba(static_cast<size_t>(nw) * nh * 4, 0);
				std::vector<uint8_t> nmask;
				if (layer.has_mask) nmask.assign(static_cast<size_t>(nw) * nh, layer.frame ? 0 : 255);
				for (int y = 0; y < nh; ++y) {
					int ly = y - layer.y;
					if (ly < 0 || ly >= layer.height) continue;
					for (int x = 0; x < nw; ++x) {
						int lx = x - layer.x;
						if (lx < 0 || lx >= layer.width) continue;
						std::memcpy(&nrgba[(static_cast<size_t>(y) * nw + x) * 4],
							&layer.rgba[(static_cast<size_t>(ly) * layer.width + lx) * 4], 4);
						if (layer.has_mask) nmask[static_cast<size_t>(y) * nw + x] = layer.mask[static_cast<size_t>(ly) * layer.width + lx];
					}
				}
				layer.x = 0; layer.y = 0; layer.width = nw; layer.height = nh;
				layer.rgba = std::move(nrgba);
				if (layer.has_mask) layer.mask = std::move(nmask);
				if (typeset) layer.text_meta.raster_checksum = RasterChecksum(nw, nh, layer.rgba);
			}
		}
		next.width = nw;
		next.height = nh;
		if (!OffsetChannelsAndGuides(next, -x0, -y0)) return false;
		next.selection.Clear();
		return true;
	});
}

bool Document::Trim(TrimSource source, bool top, bool bottom, bool left, bool right) {
	auto comp = Composite(false, false);
	if (comp.empty()) return false;
	auto *corner = comp.data() + (source == TrimSource::BottomRight ? comp.size() - 4 : 0);
	int x0 = width, y0 = height, x1 = 0, y1 = 0;
	for (int y = 0; y < height; ++y) {
		for (int x = 0; x < width; ++x) {
			auto *px = comp.data() + (size_t(y) * width + x) * 4;
			if (source == TrimSource::Transparent ? !px[3] : std::equal(px, px + 4, corner)) continue;
			x0 = std::min(x0, x);
			y0 = std::min(y0, y);
			x1 = std::max(x1, x + 1);
			y1 = std::max(y1, y + 1);
		}
	}
	if (x0 >= x1 || y0 >= y1) return true;
	if (!left) x0 = 0;
	if (!top) y0 = 0;
	if (!right) x1 = width;
	if (!bottom) y1 = height;
	if (!x0 && !y0 && x1 == width && y1 == height) return true;
	return ApplyGeometry(*this, "Trim", [&](Document& next) {
		return next.Crop({x0, y0, x1 - x0, y1 - y0});
	});
}

// Coordinates of path anchors, type origins and frame centres are pixel edges.
// Sampled colours and mask values are measured at the centres of those pixels.
static bool OrientLayer(Layer& layer, RectI output, GradientTransform const& m, double radians, bool mirror) {
	double degrees = radians * 180 / std::numbers::pi;
	auto angle = [&](int original) {
		return int(std::lround(std::remainder(degrees * 100 + (mirror ? -original : original), 36000.)));
	};
	auto position = [&](double x, double y) {
		x += layer.x;
		y += layer.y;
		return std::pair{m.xx * x + m.xy * y + m.dx - output.x, m.yx * x + m.yy * y + m.dy - output.y};
	};
	auto& text = layer.text_meta;
	if (text.active) {
		auto [x, y] = position(text.origin_x, text.origin_y);
		text.origin_x = std::clamp(int(std::lround(x)), -65536, 65536);
		text.origin_y = std::clamp(int(std::lround(y)), -65536, 65536);
		text.mirrored ^= mirror;
		text.rotation = angle(text.rotation);
	}
	if (layer.frame) {
		auto frame = std::make_shared<FrameContent>(*layer.frame);
		if (angle(0) % 9000) frame->shape = FrameShape::Selection;
		if (frame->source) {
			auto& image = frame->image;
			auto [x, y] = position(image.x + image.w * .5 + frame->offset_x, image.y + image.h * .5 + frame->offset_y);
			if (!frame->SetCenter(x, y)) return false;
			frame->rotation = angle(frame->rotation);
			frame->flip_horizontal ^= mirror;
		}
		layer.frame = std::move(frame);
	}
	// Lighting angles use an upward y axis, unlike the canvas.
	auto turn = [&](int& value) {
		value = int(std::lround(std::remainder((mirror ? 180 - value : value) - degrees, 360.)));
	};
	if (layer.adjustment.kind == AdjustmentKind::Pattern || LegacyGradient(layer.adjustment))
		turn(layer.adjustment.values[1]);
	auto& fx = layer.effects;
	if (fx.drop_shadow) fx.shadow_angle = float(std::remainder((mirror ? 180 - fx.shadow_angle : fx.shadow_angle) - degrees, 360.));
	if (fx.bevel) turn(fx.bevel_angle);
	if (fx.inner_shadow) turn(fx.inner_shadow_angle);
	if (fx.satin) turn(fx.satin_angle);
	if (fx.gradient_overlay) turn(fx.gradient_angle);
	if (fx.pattern_overlay) turn(fx.pattern_angle);
	return true;
}

static std::vector<uint8_t> RotateChannel(std::vector<uint8_t> const& source, int w, int h,
	CanvasRotation const& rotation) {
	std::vector<uint8_t> result(size_t(rotation.width) * rotation.height);
	for (int y = 0; y < rotation.height; ++y) {
		auto *row = result.data() + size_t(y) * rotation.width;
		for (int x = 0; x < rotation.width; ++x) {
			auto p = rotation.Inverse(x + .5, y + .5);
			if (p.x < 0 || p.y < 0 || p.x >= w || p.y >= h) continue;
			double u = std::clamp(p.x - .5, 0., w - 1.);
			double v = std::clamp(p.y - .5, 0., h - 1.);
			int x0 = int(u), x1 = std::min(x0 + 1, w - 1);
			int y0 = int(v), y1 = std::min(y0 + 1, h - 1);
			auto sample = [&](int sy) {
				auto *src = source.data() + size_t(sy) * w;
				return std::lerp(double(src[x0]), double(src[x1]), u - x0);
			};
			row[x] = uint8_t(std::lround(std::lerp(sample(y0), sample(y1), v - y0)));
		}
	}
	return result;
}

static bool OrientCanvas(Document& doc, double radians, bool expand, bool mirror, char const *action) {
	CanvasRotation rotation(doc.width, doc.height, radians, expand);
	int w = rotation.width, h = rotation.height;
	if (w > 8192 || h > 8192) return false;
	bool exact = (rotation.c == 0 && expand) || rotation.s == 0;
	GradientTransform m{rotation.c, -rotation.s, 0, rotation.s, rotation.c, 0};
	if (mirror) { m.xx = -m.xx; m.yx = -m.yx; }
	m.dx = w * .5 - m.xx * rotation.cx - m.xy * rotation.cy;
	m.dy = h * .5 - m.yx * rotation.cx - m.yy * rotation.cy;
	auto samples = m;
	samples.dx += .5 * (m.xx + m.xy - 1);
	samples.dy += .5 * (m.yx + m.yy - 1);
	auto map = [&](PointF p) {
		return PointF{float(m.xx * p.x + m.xy * p.y + m.dx), float(m.yx * p.x + m.yy * p.y + m.dy)};
	};
	return ApplyGeometry(doc, action, [&](Document& next) {
		size_t count = 0;
		for (auto& layer : next.layers) {
			if (layer.is_group || layer.IsEmpty()) continue;
			bool gradient = EditableGradient(layer);
			auto before = gradient ? GradientBounds(layer, next.width, next.height) : RectI{};
			bool typeset = layer.text_meta.active && layer.text_meta.raster_checksum == RasterChecksum(layer.width, layer.height, layer.rgba);
			RectI box{layer.x, layer.y, layer.width, layer.height};
			auto geometry = rotation.Geometry(box);
			if (mirror) {
				for (auto& p : geometry.corners) p.x = w - p.x;
			}
			// Generators paint the full output extent. Rotate their coverage
			// separately so regeneration leaves the corners transparent.
			bool enabled = layer.mask_enabled;
			if (!exact && (layer.IsParametric() || layer.frame)) {
				if (!layer.has_mask) layer.mask.assign(size_t(layer.width) * layer.height, 255);
				layer.has_mask = true;
				layer.mask_enabled = false;
			}
			auto pixels = RenderTransformed(layer, geometry, exact ? ResampleMethod::Nearest : ResampleMethod::Bicubic);
			if (!pixels) return false;
			count += size_t(pixels->width) * pixels->height;
			if (count > 16384U * 16384U) return false;
			if (!OrientLayer(layer, pixels->bounds, m, radians, mirror)) return false;
			layer.mask_enabled = enabled;
			layer.x = pixels->bounds.x;
			layer.y = pixels->bounds.y;
			layer.width = pixels->width;
			layer.height = pixels->height;
			layer.rgba = std::move(pixels->rgba);
			layer.mask = std::move(pixels->mask);
			if (gradient) RemapGradientLayer(layer, before, w, h, samples);
			else if (layer.frame && !exact) layer.rgba = RenderFrame(*layer.frame, layer.frame->image, layer.width, layer.height);
			else if (layer.IsFill() && !exact) next.UpdateFillLayer(layer);
			if (typeset) layer.text_meta.raster_checksum = RasterChecksum(layer.width, layer.height, layer.rgba);
		}
		int dx = (w - next.width) / 2, dy = (h - next.height) / 2;
		next.width = w;
		next.height = h;
		if (!TransformPaths(next, map)) return false;
		if (exact) {
			RemapChannels(next, [&](int x, int y) {
				auto p = rotation.Inverse(mirror ? w - x - .5 : x + .5, y + .5);
				return std::pair{int(p.x), int(p.y)};
			});
			if (!rotation.c) std::swap(next.guides_x, next.guides_y);
			if (m.xx + m.xy < 0) for (int& x : next.guides_x) x = w - x;
			if (m.yx + m.yy < 0) for (int& y : next.guides_y) y = h - y;
		}
		else {
			TransformChannels(next, [&](auto const& source, int sw, int sh) { return RotateChannel(source, sw, sh, rotation); });
			// Arbitrarily angled guides are not representable. Keep their
			// horizontal or vertical distance from the centre of the canvas.
			for (int& x : next.guides_x) x += dx;
			for (int& y : next.guides_y) y += dy;
			std::erase_if(next.guides_x, [w](int x) { return x < 0 || x > w; });
			std::erase_if(next.guides_y, [h](int y) { return y < 0 || y > h; });
		}
		return true;
	});
}

bool Document::RotateCanvas(double radians, bool expand) {
	if (!std::isfinite(radians)) return false;
	radians = std::remainder(radians, 2 * std::numbers::pi);
	if (!radians) return true;
	return OrientCanvas(*this, radians, expand, false, "Rotate Canvas");
}

bool Document::RotateCanvas90CW() {
	return OrientCanvas(*this, std::numbers::pi * .5, true, false, "Rotate 90 CW");
}

bool Document::RotateCanvas90CCW() {
	return OrientCanvas(*this, -std::numbers::pi * .5, true, false, "Rotate 90 CCW");
}

bool Document::RotateCanvas180() {
	return OrientCanvas(*this, std::numbers::pi, true, false, "Rotate 180");
}

bool Document::FlipCanvasHorizontal() {
	return OrientCanvas(*this, 0, true, true, "Flip Canvas Horizontal");
}

bool Document::FlipCanvasVertical() {
	return OrientCanvas(*this, std::numbers::pi, true, true, "Flip Canvas Vertical");
}

void Document::AlignLayerToCanvas(int index, int align_h, int align_v) {
	if (index < 0 || index >= static_cast<int>(layers.size())) return;
	auto& l = layers[static_cast<size_t>(index)];
	if (l.IsLockedForMove() || l.IsEmpty()) return;
	// Find non-transparent content bounding box of layer
	int left = l.width, top = l.height, right = 0, bottom = 0;
	for (int y = 0; y < l.height; ++y) {
		for (int x = 0; x < l.width; ++x) {
			if (l.rgba[(static_cast<size_t>(y) * l.width + x) * 4 + 3] > 0) {
				left = std::min(left, x); top = std::min(top, y);
				right = std::max(right, x + 1); bottom = std::max(bottom, y + 1);
			}
		}
	}
	if (left >= right || top >= bottom) return;
	int cw = right - left, ch = bottom - top;
	if (align_h == -1) l.x = -left;
	else if (align_h == 0) l.x = (width - cw) / 2 - left;
	else if (align_h == 1) l.x = width - cw - left;
	if (align_v == -1) l.y = -top;
	else if (align_v == 0) l.y = (height - ch) / 2 - top;
	else if (align_v == 1) l.y = height - ch - top;
	PushHistory("Align Layer");
}

void Document::ApplyPixelTransformPreview(Layer& target,
	std::vector<uint8_t> const& original_rgba,
	std::function<void(uint8_t *rgba, int w, int h)> const& fn) const {
	if (original_rgba.size() != static_cast<size_t>(target.width) * target.height * 4) return;
	std::vector<uint8_t> buf = original_rgba;
	fn(buf.data(), target.width, target.height);
	if (!selection.active) {
		target.rgba = std::move(buf);
		return;
	}
	target.rgba = original_rgba;
	for (int y = 0; y < target.height; ++y) {
		for (int x = 0; x < target.width; ++x) {
			uint8_t s = selection.Sample(target.x + x, target.y + y);
			if (!s) continue;
			size_t off = (static_cast<size_t>(y) * target.width + x) * 4;
			if (s == 255) {
				std::memcpy(&target.rgba[off], &buf[off], 4);
			}
			else {
				float w = s / 255.f;
				for (int c = 0; c < 4; ++c)
					target.rgba[off + c] = ClampByte(original_rgba[off + c] * (1.f - w) + buf[off + c] * w);
			}
		}
	}
}

} // namespace image_editor
