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

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <random>
#include <vector>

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

template<typename Fn>
void ApplyWithSelection(Document& doc, char const *history_name, Fn&& fn) {
	auto *l = doc.ActiveLayer();
	if (!l || l->IsLockedForPaint() || l->IsEmpty()) return;
	if (doc.previewing_filter && !doc.selection.active) {
		fn(l->rgba.data(), l->width, l->height);
		return;
	}
	std::vector<uint8_t> orig = l->rgba;
	doc.ApplyPixelTransformPreview(*l, orig, std::forward<Fn>(fn));
	doc.PushHistory(history_name);
}

// Chroma differences give smoothly overlapping hue sectors. The neutral
// range fades toward black and white instead of creating hard thresholds.
float SelectiveWeight(int range, float r, float g, float b) {
	float low = std::min({r, g, b}), high = std::max({r, g, b});
	switch (range) {
	case 0: return std::max(0.f, r - std::max(g, b));
	case 1: return std::max(0.f, std::min(r, g) - b);
	case 2: return std::max(0.f, g - std::max(r, b));
	case 3: return std::max(0.f, std::min(g, b) - r);
	case 4: return std::max(0.f, b - std::max(r, g));
	case 5: return std::max(0.f, std::min(b, r) - g);
	case 6: return std::max(0.f, 2.f * low - 255.f);
	case 7: return 255.f - (std::abs(high - 127.5f) + std::abs(low - 127.5f));
	case 8: return std::max(0.f, 255.f - 2.f * high);
	default: return 0.f;
	}
}

} // namespace

// Shared by the destructive Adjustments menu and non-destructive layers.
void ApplyColorAdjustment(uint8_t *rgba, int w, int h, LayerAdjustment const& adjustment) {
	if (!rgba || w <= 0 || h <= 0) return;
	auto const& v = adjustment.values;
	auto const& from = adjustment.color;
	auto const& to = adjustment.color2;
	for (size_t i = 0; i < static_cast<size_t>(w) * h; ++i) {
		auto *p = rgba + 4 * i;
		if (!p[3]) continue;
		float r = p[0], g = p[1], b = p[2];
		float luma = r * .299f + g * .587f + b * .114f;
		switch (adjustment.kind) {
		case AdjustmentKind::Vibrance: {
			float chroma = (std::max({r, g, b}) - std::min({r, g, b})) / 255.f;
			float gain = (1.f + .01f * v[1]) * (1.f + .01f * v[0] * (1.f - chroma));
			for (int c = 0; c < 3; ++c) p[c] = ClampByte(luma + gain * (p[c] - luma));
			break;
		}
		case AdjustmentKind::GradientMap: {
			float t = luma / 255.f;
			if (v[0]) t = 1.f - t;
			p[0] = ClampByte(from.r + (to.r - from.r) * t);
			p[1] = ClampByte(from.g + (to.g - from.g) * t);
			p[2] = ClampByte(from.b + (to.b - from.b) * t);
			break;
		}
		case AdjustmentKind::PhotoFilter: {
			float density = Clamp01(.01f * v[0]);
			r += (from.r - r) * density;
			g += (from.g - g) * density;
			b += (from.b - b) * density;
			if (v[1]) {
				// Restore luminance while compressing out-of-gamut colours along
				// the same hue direction so clipping doesn't shift their hue.
				float mixed = r * .299f + g * .587f + b * .114f;
				float low = mixed - std::min({r, g, b});
				float high = std::max({r, g, b}) - mixed;
				float scale = 1.f;
				if (low > luma) scale = luma / low;
				if (high > 255.f - luma && high > 0.f) scale = std::min(scale, (255.f - luma) / high);
				r = luma + (r - mixed) * scale;
				g = luma + (g - mixed) * scale;
				b = luma + (b - mixed) * scale;
			}
			p[0] = ClampByte(r);
			p[1] = ClampByte(g);
			p[2] = ClampByte(b);
			break;
		}
		case AdjustmentKind::ChannelMixer:
			for (int c = 0; c < 3; ++c) {
				auto *row = v.data() + c * 4;
				p[c] = ClampByte(.01f * (row[0] * r + row[1] * g + row[2] * b + row[3] * 255.f));
			}
			break;
		case AdjustmentKind::SelectiveColor: {
			float weight = SelectiveWeight(v[0], r, g, b);
			float black = .01f * v[4];
			for (int c = 0; c < 3; ++c) {
				float change = -.01f * v[1 + c] * (1.f + black) - black;
				float value = p[c] / 255.f;
				if (!v[5]) change *= 1.f - value;
				p[c] = ClampByte(p[c] + weight * std::clamp(change, -value, 1.f - value));
			}
			break;
		}
		default: return;
		}
	}
}

// ============================================================================
// Adjustments (图像 → 调整)
// ============================================================================
void Document::AdjustBrightnessContrast(int brightness, int contrast) {
	float b = std::clamp(brightness, -100, 100) * 1.275f;
	float c = std::clamp(contrast, -100, 100) / 100.f;
	float factor = c >= 0.f ? (1.f + c * 1.5f) : (1.f + c * 0.75f);
	ApplyWithSelection(*this, "Brightness/Contrast", [=](uint8_t *rgba, int w, int h) {
		size_t n = static_cast<size_t>(w) * h;
		for (size_t i = 0; i < n; ++i) {
			if (!rgba[i * 4 + 3]) continue;
			for (int ch = 0; ch < 3; ++ch) {
				float v = (rgba[i * 4 + ch] + b - 127.5f) * factor + 127.5f;
				rgba[i * 4 + ch] = ClampByte(v);
			}
		}
	});
}

void Document::AdjustLevels(int in_black, float gamma, int in_white,
	int out_black, int out_white, int channel) {
	int ib = std::clamp(in_black, 0, 253);
	int iw = std::clamp(in_white, ib + 1, 255);
	float inv_gamma = 1.f / std::clamp(gamma, 0.1f, 9.99f);
	int ob = std::clamp(out_black, 0, 255);
	int ow = std::clamp(out_white, 0, 255);

	std::array<uint8_t, 256> lut{};
	for (int i = 0; i < 256; ++i) {
		float t = Clamp01(static_cast<float>(i - ib) / static_cast<float>(iw - ib));
		t = std::pow(t, inv_gamma);
		lut[static_cast<size_t>(i)] = ClampByte(ob + t * (ow - ob));
	}

	ApplyWithSelection(*this, "Levels", [=](uint8_t *rgba, int w, int h) {
		size_t n = static_cast<size_t>(w) * h;
		for (size_t i = 0; i < n; ++i) {
			if (!rgba[i * 4 + 3]) continue;
			if (channel == 0 || channel == 1) rgba[i * 4] = lut[rgba[i * 4]];
			if (channel == 0 || channel == 2) rgba[i * 4 + 1] = lut[rgba[i * 4 + 1]];
			if (channel == 0 || channel == 3) rgba[i * 4 + 2] = lut[rgba[i * 4 + 2]];
		}
	});
}

void Document::AdjustCurves(CurvesParams const& params) {
	ApplyWithSelection(*this, "Curves", [=](uint8_t *rgba, int w, int h) {
		size_t n = static_cast<size_t>(w) * h;
		for (size_t i = 0; i < n; ++i) {
			if (!rgba[i * 4 + 3]) continue;
			rgba[i * 4]     = params.rgb[params.r[rgba[i * 4]]];
			rgba[i * 4 + 1] = params.rgb[params.g[rgba[i * 4 + 1]]];
			rgba[i * 4 + 2] = params.rgb[params.b[rgba[i * 4 + 2]]];
		}
	});
}

void Document::AdjustExposure(float exposure, float offset, float gamma) {
	float mult = std::pow(2.f, std::clamp(exposure, -20.f, 20.f));
	float off = std::clamp(offset, -0.5f, 0.5f);
	float inv_g = 1.f / std::clamp(gamma, 0.01f, 9.99f);
	ApplyWithSelection(*this, "Exposure", [=](uint8_t *rgba, int w, int h) {
		size_t n = static_cast<size_t>(w) * h;
		for (size_t i = 0; i < n; ++i) {
			if (!rgba[i * 4 + 3]) continue;
			for (int c = 0; c < 3; ++c) {
				float v = rgba[i * 4 + c] / 255.f;
				v = Clamp01(v * mult + off);
				v = std::pow(v, inv_g);
				rgba[i * 4 + c] = ClampByte(v * 255.f);
			}
		}
	});
}

void Document::AdjustHueSaturation(int hue, int saturation, int lightness, bool colorize) {
	float dh = std::clamp(hue, -180, 180) / 360.f;
	float ds = std::clamp(saturation, -100, 100) / 100.f;
	float dl = std::clamp(lightness, -100, 100) / 100.f;

	ApplyWithSelection(*this, "Hue/Saturation", [=](uint8_t *rgba, int w, int h) {
		size_t n = static_cast<size_t>(w) * h;
		for (size_t i = 0; i < n; ++i) {
			if (!rgba[i * 4 + 3]) continue;
			float r = rgba[i * 4] / 255.f;
			float g = rgba[i * 4 + 1] / 255.f;
			float b = rgba[i * 4 + 2] / 255.f;
			float hh, ss, ll;
			RgbToHsl(r, g, b, hh, ss, ll);
			if (colorize) {
				hh = std::fmod(std::fmod(dh, 1.f) + 1.f, 1.f);
				ss = Clamp01((saturation + 100) / 200.f);
			}
			else {
				hh = std::fmod(std::fmod(hh + dh, 1.f) + 1.f, 1.f);
				ss = ds >= 0.f ? Clamp01(ss + (1.f - ss) * ds) : Clamp01(ss * (1.f + ds));
			}
			if (dl >= 0.f) ll = ll + (1.f - ll) * dl;
			else ll = ll * (1.f + dl);
			HslToRgb(hh, ss, Clamp01(ll), r, g, b);
			rgba[i * 4] = ClampByte(r * 255.f);
			rgba[i * 4 + 1] = ClampByte(g * 255.f);
			rgba[i * 4 + 2] = ClampByte(b * 255.f);
		}
	});
}

void Document::AdjustColorBalance(ColorBalanceParams const& params) {
	ApplyWithSelection(*this, "Color Balance", [=](uint8_t *rgba, int w, int h) {
		size_t n = static_cast<size_t>(w) * h;
		for (size_t i = 0; i < n; ++i) {
			if (!rgba[i * 4 + 3]) continue;
			float r = rgba[i * 4] / 255.f;
			float g = rgba[i * 4 + 1] / 255.f;
			float b = rgba[i * 4 + 2] / 255.f;
			float lum = 0.299f * r + 0.587f * g + 0.114f * b;

			float sw = Clamp01(1.f - lum * 2.f);
			float hw = Clamp01(lum * 2.f - 1.f);
			float mw = 1.f - sw - hw;

			float dr = (params.shadows[0] * sw + params.midtones[0] * mw + params.highlights[0] * hw) / 250.f;
			float dg = (params.shadows[1] * sw + params.midtones[1] * mw + params.highlights[1] * hw) / 250.f;
			float db = (params.shadows[2] * sw + params.midtones[2] * mw + params.highlights[2] * hw) / 250.f;

			float nr = Clamp01(r + dr);
			float ng = Clamp01(g + dg);
			float nb = Clamp01(b + db);
			if (params.preserve_luminosity) {
				float new_lum = 0.299f * nr + 0.587f * ng + 0.114f * nb;
				float diff = lum - new_lum;
				nr = Clamp01(nr + diff);
				ng = Clamp01(ng + diff);
				nb = Clamp01(nb + diff);
			}
			rgba[i * 4] = ClampByte(nr * 255.f);
			rgba[i * 4 + 1] = ClampByte(ng * 255.f);
			rgba[i * 4 + 2] = ClampByte(nb * 255.f);
		}
	});
}

void Document::AdjustBlackAndWhite(BlackWhiteParams const& p) {
	ApplyWithSelection(*this, "Black & White", [=](uint8_t *rgba, int w, int h) {
		size_t n = static_cast<size_t>(w) * h;
		for (size_t i = 0; i < n; ++i) {
			if (!rgba[i * 4 + 3]) continue;
			float r = rgba[i * 4] / 255.f;
			float g = rgba[i * 4 + 1] / 255.f;
			float b = rgba[i * 4 + 2] / 255.f;
			float mn = std::min({r, g, b});
			float mx = std::max({r, g, b});
			float mid = r + g + b - mn - mx;
			float w_max = 0.4f, w_mid = 0.4f;
			if (mx == r) {
				w_max = p.reds / 100.f;
				w_mid = (g >= b ? p.yellows : p.magentas) / 100.f;
			}
			else if (mx == g) {
				w_max = p.greens / 100.f;
				w_mid = (r >= b ? p.yellows : p.cyans) / 100.f;
			}
			else {
				w_max = p.blues / 100.f;
				w_mid = (r >= g ? p.magentas : p.cyans) / 100.f;
			}
			float gray = mn + (mx - mid) * w_max + (mid - mn) * w_mid;
			uint8_t v = ClampByte(gray * 255.f);
			rgba[i * 4] = rgba[i * 4 + 1] = rgba[i * 4 + 2] = v;
		}
	});
}

void Document::AdjustInvert() {
	ApplyWithSelection(*this, "Invert", [](uint8_t *rgba, int w, int h) {
		size_t n = static_cast<size_t>(w) * h;
		for (size_t i = 0; i < n; ++i) {
			if (!rgba[i * 4 + 3]) continue;
			rgba[i * 4] = static_cast<uint8_t>(255 - rgba[i * 4]);
			rgba[i * 4 + 1] = static_cast<uint8_t>(255 - rgba[i * 4 + 1]);
			rgba[i * 4 + 2] = static_cast<uint8_t>(255 - rgba[i * 4 + 2]);
		}
	});
}

void Document::AdjustThreshold(int level) {
	int thr = std::clamp(level, 1, 255);
	ApplyWithSelection(*this, "Threshold", [=](uint8_t *rgba, int w, int h) {
		size_t n = static_cast<size_t>(w) * h;
		for (size_t i = 0; i < n; ++i) {
			if (!rgba[i * 4 + 3]) continue;
			int lum = static_cast<int>(0.299f * rgba[i * 4] + 0.587f * rgba[i * 4 + 1] + 0.114f * rgba[i * 4 + 2] + 0.5f);
			uint8_t v = lum >= thr ? 255 : 0;
			rgba[i * 4] = rgba[i * 4 + 1] = rgba[i * 4 + 2] = v;
		}
	});
}

void Document::AdjustPosterize(int levels) {
	int lv = std::clamp(levels, 2, 255);
	ApplyWithSelection(*this, "Posterize", [=](uint8_t *rgba, int w, int h) {
		size_t n = static_cast<size_t>(w) * h;
		for (size_t i = 0; i < n; ++i) {
			if (!rgba[i * 4 + 3]) continue;
			for (int c = 0; c < 3; ++c) {
				int bucket = (rgba[i * 4 + c] * lv) / 256;
				rgba[i * 4 + c] = static_cast<uint8_t>((bucket * 255) / (lv - 1));
			}
		}
	});
}

void Document::AdjustDesaturate() {
	ApplyWithSelection(*this, "Desaturate", [](uint8_t *rgba, int w, int h) {
		size_t n = static_cast<size_t>(w) * h;
		for (size_t i = 0; i < n; ++i) {
			if (!rgba[i * 4 + 3]) continue;
			uint8_t mn = std::min({rgba[i * 4], rgba[i * 4 + 1], rgba[i * 4 + 2]});
			uint8_t mx = std::max({rgba[i * 4], rgba[i * 4 + 1], rgba[i * 4 + 2]});
			uint8_t v = static_cast<uint8_t>((static_cast<int>(mn) + mx) / 2);
			rgba[i * 4] = rgba[i * 4 + 1] = rgba[i * 4 + 2] = v;
		}
	});
}

void Document::AutoTone() {
	ApplyWithSelection(*this, "Auto Tone", [](uint8_t *rgba, int w, int h) {
		size_t n = static_cast<size_t>(w) * h;
		int lo[3] = {255, 255, 255}, hi[3] = {0, 0, 0};
		for (size_t i = 0; i < n; ++i) {
			if (!rgba[i * 4 + 3]) continue;
			for (int c = 0; c < 3; ++c) {
				lo[c] = std::min(lo[c], static_cast<int>(rgba[i * 4 + c]));
				hi[c] = std::max(hi[c], static_cast<int>(rgba[i * 4 + c]));
			}
		}
		for (size_t i = 0; i < n; ++i) {
			if (!rgba[i * 4 + 3]) continue;
			for (int c = 0; c < 3; ++c) {
				if (hi[c] > lo[c])
					rgba[i * 4 + c] = ClampByte(static_cast<float>(rgba[i * 4 + c] - lo[c]) * 255.f / (hi[c] - lo[c]));
			}
		}
	});
}

void Document::AutoContrast() {
	ApplyWithSelection(*this, "Auto Contrast", [](uint8_t *rgba, int w, int h) {
		size_t n = static_cast<size_t>(w) * h;
		int lo = 255, hi = 0;
		for (size_t i = 0; i < n; ++i) {
			if (!rgba[i * 4 + 3]) continue;
			for (int c = 0; c < 3; ++c) {
				lo = std::min(lo, static_cast<int>(rgba[i * 4 + c]));
				hi = std::max(hi, static_cast<int>(rgba[i * 4 + c]));
			}
		}
		if (hi <= lo) return;
		float scale = 255.f / (hi - lo);
		for (size_t i = 0; i < n; ++i) {
			if (!rgba[i * 4 + 3]) continue;
			for (int c = 0; c < 3; ++c)
				rgba[i * 4 + c] = ClampByte((rgba[i * 4 + c] - lo) * scale);
		}
	});
}

void Document::AutoColor() {
	ApplyWithSelection(*this, "Auto Color", [](uint8_t *rgba, int w, int h) {
		size_t n = static_cast<size_t>(w) * h;
		double sum[3] = {0, 0, 0};
		size_t cnt = 0;
		for (size_t i = 0; i < n; ++i) {
			if (!rgba[i * 4 + 3]) continue;
			for (int c = 0; c < 3; ++c) sum[c] += rgba[i * 4 + c];
			++cnt;
		}
		if (cnt == 0) return;
		double avg = (sum[0] + sum[1] + sum[2]) / (3.0 * cnt);
		float gain[3];
		for (int c = 0; c < 3; ++c) {
			double mean = sum[c] / cnt;
			gain[c] = mean > 1.0 ? static_cast<float>(avg / mean) : 1.f;
		}
		for (size_t i = 0; i < n; ++i) {
			if (!rgba[i * 4 + 3]) continue;
			for (int c = 0; c < 3; ++c)
				rgba[i * 4 + c] = ClampByte(rgba[i * 4 + c] * gain[c]);
		}
	});
}

// ============================================================================
// Filters (滤镜)
// ============================================================================
void Document::FilterGaussianBlur(float radius) {
	float r = std::clamp(radius, 0.1f, 100.f);
	ApplyWithSelection(*this, "Gaussian Blur", [=](uint8_t *rgba, int w, int h) {
		std::vector<uint8_t> in(rgba, rgba + static_cast<size_t>(w) * h * 4);
		auto out = GaussianBlurRGBA(in, w, h, r);
		std::memcpy(rgba, out.data(), out.size());
	});
}

void Document::FilterBoxBlur(int radius) {
	int r = std::clamp(radius, 1, 64);
	ApplyWithSelection(*this, "Box Blur", [=](uint8_t *rgba, int w, int h) {
		// Two running sums keep the work per pixel independent of radius.
		// At r <= 64 a premultiplied channel sums to at most 129² * 255².
		int side = 2 * r + 1, count = side * side;
		int stride = w * 4;
		int rows = std::min(side, h);
		std::vector<int> horizontal(static_cast<size_t>(rows) * stride);
		std::vector<int> sums(stride);
		auto row = [&](int y) { return horizontal.data() + static_cast<size_t>(y % rows) * stride; };
		auto blur_row = [&](int y) {
			auto *source = rgba + static_cast<size_t>(y) * stride;
			auto *dest = row(y);
			int acc[4]{};
			auto accumulate = [&](int x, int sign) {
				auto *p = source + std::clamp(x, 0, w - 1) * 4;
				int alpha = sign * p[3];
				for (int c = 0; c < 3; ++c) acc[c] += p[c] * alpha;
				acc[3] += alpha;
			};
			for (int i = -r; i <= r; ++i) accumulate(i, 1);
			for (int x = 0; x < w; ++x) {
				std::copy_n(acc, 4, dest + x * 4);
				accumulate(x - r, -1);
				accumulate(x + r + 1, 1);
			}
		};
		for (int i = -r; i <= r; ++i) {
			if (i >= 0 && i < h) blur_row(i);
			auto *line = row(std::clamp(i, 0, h - 1));
			for (int x = 0; x < stride; ++x) sums[x] += line[x];
		}
		for (int y = 0; y < h; ++y) {
			auto *out = rgba + static_cast<size_t>(y) * stride;
			for (int i = 0; i < stride; i += 4) {
				int alpha = sums[i + 3];
				out[i + 3] = static_cast<uint8_t>((alpha + count / 2) / count);
				for (int c = 0; c < 3; ++c)
					out[i + c] = out[i + 3] ? static_cast<uint8_t>((sums[i + c] + alpha / 2) / alpha) : 0;
			}
			if (y + 1 == h) break;
			auto *leaving = row(std::max(0, y - r));
			for (int x = 0; x < stride; ++x) sums[x] -= leaving[x];
			if (y + r + 1 < h) blur_row(y + r + 1);
			auto *entering = row(std::min(h - 1, y + r + 1));
			for (int x = 0; x < stride; ++x) sums[x] += entering[x];
		}
	});
}

void Document::FilterMotionBlur(float angle_deg, int distance) {
	int dist = std::clamp(distance, 1, 200);
	float rad = angle_deg * kPi / 180.f;
	float dx = std::cos(rad), dy = std::sin(rad);
	int half = dist / 2;
	ApplyWithSelection(*this, "Motion Blur", [=](uint8_t *rgba, int w, int h) {
		std::vector<uint8_t> src(rgba, rgba + static_cast<size_t>(w) * h * 4);
		int count = 2 * half + 1;
		for (int y = 0; y < h; ++y) {
			for (int x = 0; x < w; ++x) {
				float acc[4] = {0, 0, 0, 0};
				for (int k = -half; k <= half; ++k) {
					int sx = std::clamp(static_cast<int>(std::lround(x + dx * k)), 0, w - 1);
					int sy = std::clamp(static_cast<int>(std::lround(y + dy * k)), 0, h - 1);
					size_t o = (static_cast<size_t>(sy) * w + sx) * 4;
					float a = src[o + 3] / 255.f;
					acc[0] += src[o] * a; acc[1] += src[o + 1] * a;
					acc[2] += src[o + 2] * a; acc[3] += src[o + 3];
				}
				for (int c = 0; c < 4; ++c) acc[c] /= count;
				size_t doff = (static_cast<size_t>(y) * w + x) * 4;
				uint8_t oa = ClampByte(acc[3]);
				rgba[doff + 3] = oa;
				if (oa > 0 && acc[3] > 1e-3f) {
					float ia = 255.f / acc[3];
					rgba[doff] = ClampByte(acc[0] * ia);
					rgba[doff + 1] = ClampByte(acc[1] * ia);
					rgba[doff + 2] = ClampByte(acc[2] * ia);
				}
			}
		}
	});
}

void Document::FilterRadialBlur(int amount, bool spin) {
	int amt = std::clamp(amount, 1, 100);
	ApplyWithSelection(*this, "Radial Blur", [=](uint8_t *rgba, int w, int h) {
		std::vector<uint8_t> src(rgba, rgba + static_cast<size_t>(w) * h * 4);
		float cx = w * 0.5f, cy = h * 0.5f;
		int samples = 15;
		float strength = amt / 100.f;
		for (int y = 0; y < h; ++y) {
			for (int x = 0; x < w; ++x) {
				float vx = x - cx, vy = y - cy;
				float acc[4] = {0, 0, 0, 0};
				for (int s = 0; s < samples; ++s) {
					float t = (static_cast<float>(s) / (samples - 1) - 0.5f) * strength;
					float sx_f, sy_f;
					if (spin) {
						float ang = t * 0.5f;
						float cs = std::cos(ang), sn = std::sin(ang);
						sx_f = cx + vx * cs - vy * sn;
						sy_f = cy + vx * sn + vy * cs;
					}
					else {
						float sc = 1.f - t * 0.35f;
						sx_f = cx + vx * sc;
						sy_f = cy + vy * sc;
					}
					int sx = std::clamp(static_cast<int>(std::lround(sx_f)), 0, w - 1);
					int sy = std::clamp(static_cast<int>(std::lround(sy_f)), 0, h - 1);
					size_t o = (static_cast<size_t>(sy) * w + sx) * 4;
					float a = src[o + 3] / 255.f;
					acc[0] += src[o] * a; acc[1] += src[o + 1] * a;
					acc[2] += src[o + 2] * a; acc[3] += src[o + 3];
				}
				for (int c = 0; c < 4; ++c) acc[c] /= samples;
				size_t doff = (static_cast<size_t>(y) * w + x) * 4;
				uint8_t oa = ClampByte(acc[3]);
				rgba[doff + 3] = oa;
				if (oa > 0 && acc[3] > 1e-3f) {
					float ia = 255.f / acc[3];
					rgba[doff] = ClampByte(acc[0] * ia);
					rgba[doff + 1] = ClampByte(acc[1] * ia);
					rgba[doff + 2] = ClampByte(acc[2] * ia);
				}
			}
		}
	});
}

void Document::FilterUnsharpMask(int amount_pct, float radius, int threshold) {
	float amt = std::clamp(amount_pct, 1, 500) / 100.f;
	float r = std::clamp(radius, 0.1f, 50.f);
	int thr = std::clamp(threshold, 0, 255);
	ApplyWithSelection(*this, "Unsharp Mask", [=](uint8_t *rgba, int w, int h) {
		size_t n = static_cast<size_t>(w) * h;
		std::vector<uint8_t> src(rgba, rgba + n * 4);
		auto blurred = GaussianBlurRGBA(src, w, h, r);
		for (size_t i = 0; i < n; ++i) {
			if (!src[i * 4 + 3]) continue;
			for (int c = 0; c < 3; ++c) {
				int diff = static_cast<int>(src[i * 4 + c]) - static_cast<int>(blurred[i * 4 + c]);
				if (std::abs(diff) >= thr)
					rgba[i * 4 + c] = ClampByte(src[i * 4 + c] + diff * amt);
			}
		}
	});
}

void Document::FilterSharpenMore() {
	auto layer = ActiveLayer();
	if (!layer || layer->IsLockedForPaint() || layer->IsEmpty()) return;
	FilterUnsharpMask(150, 1.0f, 0);
	if (!previewing_filter && !history.empty()) history.back().action_name = "Sharpen More";
}

void Document::FilterAddNoise(int amount_pct, bool monochrome) {
	float sigma = std::clamp(amount_pct, 1, 400) * 1.28f;
	ApplyWithSelection(*this, "Add Noise", [=](uint8_t *rgba, int w, int h) {
		std::mt19937 rng(0x5EED1234u);
		std::normal_distribution<float> dist(0.f, sigma);
		size_t n = static_cast<size_t>(w) * h;
		for (size_t i = 0; i < n; ++i) {
			if (!rgba[i * 4 + 3]) continue;
			if (monochrome) {
				float d = dist(rng);
				for (int c = 0; c < 3; ++c) rgba[i * 4 + c] = ClampByte(rgba[i * 4 + c] + d);
			}
			else {
				for (int c = 0; c < 3; ++c) rgba[i * 4 + c] = ClampByte(rgba[i * 4 + c] + dist(rng));
			}
		}
	});
}

void Document::FilterMedian(int radius) {
	int r = std::clamp(radius, 1, 8);
	ApplyWithSelection(*this, "Median", [=](uint8_t *rgba, int w, int h) {
		// A two-level histogram needs at most 16 coarse and 16 fine bins
		// per median, while sliding the window only changes two columns.
		std::vector<uint8_t> src(rgba, rgba + static_cast<size_t>(w) * h * 4);
		for (int y = 0; y < h; ++y) {
			int coarse[3][16]{}, fine[3][256]{};
			int count = 0;
			auto column = [&](int x, int delta) {
				x = std::clamp(x, 0, w - 1);
				for (int j = -r; j <= r; ++j) {
					int sy = std::clamp(y + j, 0, h - 1);
					auto *p = src.data() + (static_cast<size_t>(sy) * w + x) * 4;
					if (!p[3]) continue;
					count += delta;
					for (int c = 0; c < 3; ++c) {
						coarse[c][p[c] >> 4] += delta;
						fine[c][p[c]] += delta;
					}
				}
			};
			for (int i = -r; i <= r; ++i) column(i, 1);
			for (int x = 0; x < w; ++x) {
				auto *p = rgba + (static_cast<size_t>(y) * w + x) * 4;
				if (p[3]) {
					for (int c = 0; c < 3; ++c) {
						int mid = count / 2, bucket = 0;
						while (mid >= coarse[c][bucket]) mid -= coarse[c][bucket++];
						int value = bucket * 16;
						while (mid >= fine[c][value]) mid -= fine[c][value++];
						p[c] = static_cast<uint8_t>(value);
					}
				}
				column(x - r, -1);
				column(x + r + 1, 1);
			}
		}
	});
}

void Document::FilterMosaic(int cell_size) {
	int cs = std::clamp(cell_size, 2, 200);
	ApplyWithSelection(*this, "Mosaic", [=](uint8_t *rgba, int w, int h) {
		for (int cy = 0; cy < h; cy += cs) {
			int y1 = std::min(h, cy + cs);
			for (int cx = 0; cx < w; cx += cs) {
				int x1 = std::min(w, cx + cs);
				int64_t sr = 0, sg = 0, sb = 0, sa = 0, cnt = 0;
				for (int y = cy; y < y1; ++y) {
					for (int x = cx; x < x1; ++x) {
						size_t o = (static_cast<size_t>(y) * w + x) * 4;
						int alpha = rgba[o + 3];
						sr += rgba[o] * alpha;
						sg += rgba[o + 1] * alpha;
						sb += rgba[o + 2] * alpha;
						sa += alpha;
						++cnt;
					}
				}
				uint8_t r = sa ? static_cast<uint8_t>(sr / sa) : 0;
				uint8_t g = sa ? static_cast<uint8_t>(sg / sa) : 0;
				uint8_t b = sa ? static_cast<uint8_t>(sb / sa) : 0;
				uint8_t a = static_cast<uint8_t>(sa / cnt);
				for (int y = cy; y < y1; ++y) {
					for (int x = cx; x < x1; ++x) {
						size_t o = (static_cast<size_t>(y) * w + x) * 4;
						rgba[o] = r; rgba[o + 1] = g; rgba[o + 2] = b; rgba[o + 3] = a;
					}
				}
			}
		}
	});
}

void Document::FilterFindEdges() {
	ApplyWithSelection(*this, "Find Edges", [](uint8_t *rgba, int w, int h) {
		std::vector<uint8_t> src(rgba, rgba + static_cast<size_t>(w) * h * 4);
		auto at = [&](int x, int y, int c) -> int {
			x = std::clamp(x, 0, w - 1);
			y = std::clamp(y, 0, h - 1);
			return src[(static_cast<size_t>(y) * w + x) * 4 + c];
		};
		for (int y = 0; y < h; ++y) {
			for (int x = 0; x < w; ++x) {
				size_t o = (static_cast<size_t>(y) * w + x) * 4;
				if (!src[o + 3]) continue;
				for (int c = 0; c < 3; ++c) {
					int gx = -at(x - 1, y - 1, c) + at(x + 1, y - 1, c)
					         - 2 * at(x - 1, y, c) + 2 * at(x + 1, y, c)
					         - at(x - 1, y + 1, c) + at(x + 1, y + 1, c);
					int gy = -at(x - 1, y - 1, c) - 2 * at(x, y - 1, c) - at(x + 1, y - 1, c)
					         + at(x - 1, y + 1, c) + 2 * at(x, y + 1, c) + at(x + 1, y + 1, c);
					float mag = std::hypot(static_cast<float>(gx), static_cast<float>(gy));
					// Photoshop Find Edges is inverted (white background, dark edges)
					rgba[o + c] = ClampByte(255.f - mag);
				}
			}
		}
	});
}

void Document::FilterEmboss(float angle_deg, int height_px, int amount_pct) {
	float rad = angle_deg * kPi / 180.f;
	int dx = static_cast<int>(std::lround(std::cos(rad) * std::clamp(height_px, 1, 10)));
	int dy = static_cast<int>(std::lround(std::sin(rad) * std::clamp(height_px, 1, 10)));
	float scale = std::clamp(amount_pct, 1, 500) / 100.f;
	ApplyWithSelection(*this, "Emboss", [=](uint8_t *rgba, int w, int h) {
		std::vector<uint8_t> src(rgba, rgba + static_cast<size_t>(w) * h * 4);
		for (int y = 0; y < h; ++y) {
			for (int x = 0; x < w; ++x) {
				size_t o = (static_cast<size_t>(y) * w + x) * 4;
				if (!src[o + 3]) continue;
				int x1 = std::clamp(x + dx, 0, w - 1), y1 = std::clamp(y + dy, 0, h - 1);
				int x2 = std::clamp(x - dx, 0, w - 1), y2 = std::clamp(y - dy, 0, h - 1);
				size_t o1 = (static_cast<size_t>(y1) * w + x1) * 4;
				size_t o2 = (static_cast<size_t>(y2) * w + x2) * 4;
				for (int c = 0; c < 3; ++c) {
					float d = (static_cast<float>(src[o1 + c]) - static_cast<float>(src[o2 + c])) * scale;
					rgba[o + c] = ClampByte(128.f + d);
				}
			}
		}
	});
}

void Document::FilterHighPass(float radius) {
	float r = std::clamp(radius, 0.5f, 100.f);
	ApplyWithSelection(*this, "High Pass", [=](uint8_t *rgba, int w, int h) {
		size_t n = static_cast<size_t>(w) * h;
		std::vector<uint8_t> src(rgba, rgba + n * 4);
		auto blurred = GaussianBlurRGBA(src, w, h, r);
		for (size_t i = 0; i < n; ++i) {
			if (!src[i * 4 + 3]) continue;
			for (int c = 0; c < 3; ++c)
				rgba[i * 4 + c] = ClampByte(128.f + 0.5f * (static_cast<float>(src[i * 4 + c]) - blurred[i * 4 + c]));
		}
	});
}

void Document::FilterOffset(int dx, int dy, bool wrap) {
	ApplyWithSelection(*this, "Offset", [=](uint8_t *rgba, int w, int h) {
		std::vector<uint8_t> src(rgba, rgba + static_cast<size_t>(w) * h * 4);
		for (int y = 0; y < h; ++y) {
			for (int x = 0; x < w; ++x) {
				int sx = x - dx;
				int sy = y - dy;
				if (wrap) {
					sx = ((sx % w) + w) % w;
					sy = ((sy % h) + h) % h;
				}
				else {
					sx = std::clamp(sx, 0, w - 1);
					sy = std::clamp(sy, 0, h - 1);
				}
				std::memcpy(&rgba[(static_cast<size_t>(y) * w + x) * 4],
					&src[(static_cast<size_t>(sy) * w + sx) * 4], 4);
			}
		}
	});
}

void Document::FilterMinMax(int radius, bool is_max) {
	int r = std::clamp(radius, 1, 16);
	ApplyWithSelection(*this, is_max ? "Maximum" : "Minimum", [=](uint8_t *rgba, int w, int h) {
		// A square maximum/minimum is separable. A monotonic queue
		// tracks each channel’s local extremum in one pass over a scanline.
		std::vector<uint8_t> tmp(static_cast<size_t>(w) * h * 4);
		auto pass = [&](uint8_t const *src, uint8_t *out, int length, int lines, int step, int stride) {
			std::vector<int> queue(length);
			for (int line = 0; line < lines; ++line) {
				for (int c = 0; c < 4; ++c) {
					auto const *p = src + static_cast<size_t>(line) * stride + c;
					auto *q = out + static_cast<size_t>(line) * stride + c;
					int start = 0, end = 0, next = 0;
					for (int i = 0; i < length; ++i) {
						while (start < end && queue[start] < i - r) ++start;
						while (next < length && next <= i + r) {
							auto value = p[next * step];
							while (start < end) {
								auto tail = p[queue[end - 1] * step];
								if (is_max ? tail > value : tail < value) break;
								--end;
							}
							queue[end++] = next++;
						}
						q[i * step] = p[queue[start] * step];
					}
				}
			}
		};
		pass(rgba, tmp.data(), w, h, 4, w * 4);
		pass(tmp.data(), rgba, h, w, w * 4, 4);
	});
}

} // namespace image_editor
