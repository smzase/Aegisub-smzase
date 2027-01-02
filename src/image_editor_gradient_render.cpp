// Copyright (c) 2026, Aegisub-smzase contributors
//
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.

#include "image_editor_gradient.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <future>
#include <numbers>

namespace image_editor {
namespace {

constexpr double rad = std::numbers::pi / 180;
constexpr int divisions = 4096;

double Extent(int width, int height, double x, double y) {
	// Distance across the box on the line passing through its center.
	return 1.0 / std::max(std::abs(x) / std::max(1, width), std::abs(y) / std::max(1, height));
}

struct Geometry {
	GradientStyle style;
	double cx, cy, dx, dy, length;

	Geometry(LayerAdjustment const& gradient, RectI box) {
		auto const& v = gradient.values;
		style = static_cast<GradientStyle>(std::clamp(v[0], 0, 4));
		double angle = (v[1] + v[4] / 100.) * rad;
		dx = std::cos(angle);
		dy = -std::sin(angle);
		if (std::abs(dx) < 1e-12) dx = 0;
		if (std::abs(dy) < 1e-12) dy = 0;
		cx = box.x + box.w * (.5 + v[5] / 10000.);
		cy = box.y + box.h * (.5 + v[6] / 10000.);
		double extent = Extent(box.w, box.h, dx, dy);
		double scale = std::clamp(v[2] + (v[11] - 1) / 10000., .0001, double(MaxGradientScale));
		if (!v[11]) {
			extent = style == GradientStyle::Radial ? std::min(box.w, box.h) : std::abs(dx) * box.w + std::abs(dy) * box.h;
			scale = std::clamp(v[2], 1, 1000);
		}
		length = std::max(1., extent) * scale * .005;
	}
};

// Encode the center and center-to-end vector once. Keeping double precision
// here avoids losing short handles on large or far off-canvas gradients.
void SetGeometry(LayerAdjustment& gradient, RectI box, double cx, double cy, double dx, double dy) {
	auto& v = gradient.values;
	int angle = static_cast<int>(std::lround(std::atan2(-dy, dx) * 100 / rad));
	v[1] = angle / 100;
	v[4] = angle % 100;
	double radians = angle * .01 * rad;
	double extent = Extent(box.w, box.h, std::cos(radians), std::sin(radians));
	double percent = std::hypot(dx, dy) * 200 / extent;
	int scale = static_cast<int>(std::lround(std::clamp(percent, .0001, double(MaxGradientScale)) * 10000));
	v[2] = scale / 10000;
	v[11] = 1 + scale % 10000;
	auto offset = [](double center, int dimension) {
		return static_cast<int>(std::lround(std::clamp((center / dimension - .5) * 10000, -1000000., 1000000.)));
	};
	v[5] = offset(cx - box.x, box.w);
	v[6] = offset(cy - box.y, box.h);
}

enum class Method { Classic, Perceptual, Linear, Smooth };
using Channels = std::array<float, 3>;

float Linear(float s) {
	return s <= .04045f ? s / 12.92f : std::pow((s + .055f) / 1.055f, 2.4f);
}

float SRGB(float s) {
	return s <= .0031308f ? s * 12.92f : 1.055f * std::pow(s, 1 / 2.4f) - .055f;
}

// OKLab for perceptual interpolation. All transfer functions are evaluated
// when building the ramp, never while iterating over the document pixels.
Channels Encode(RGBA color, Method method) {
	float r = color.r / 255.f, g = color.g / 255.f, b = color.b / 255.f;
	if (method == Method::Classic) return {r, g, b};
	r = Linear(r);
	g = Linear(g);
	b = Linear(b);
	if (method == Method::Linear) return {r, g, b};
	float l = std::cbrt(.412221471f * r + .536332536f * g + .051445993f * b);
	float m = std::cbrt(.211903498f * r + .680699545f * g + .107396957f * b);
	float s = std::cbrt(.088302462f * r + .281718838f * g + .629978701f * b);
	return {.210454255f * l + .793617785f * m - .004072047f * s,
		1.977998495f * l - 2.428592205f * m + .450593710f * s,
		.025904037f * l + .782771766f * m - .808675766f * s};
}

Channels Decode(Channels c, Method method) {
	if (method == Method::Classic) return c;
	if (method == Method::Linear) return {SRGB(c[0]), SRGB(c[1]), SRGB(c[2])};
	auto cube = [](float a) { return a * a * a; };
	float l = cube(c[0] + .396337777f * c[1] + .215803757f * c[2]);
	float m = cube(c[0] - .105561346f * c[1] - .063854173f * c[2]);
	float s = cube(c[0] - .089484178f * c[1] - 1.291485548f * c[2]);
	return {SRGB(4.076741662f * l - 3.307711591f * m + .230969929f * s),
		SRGB(-1.268438005f * l + 2.609757401f * m - .341319397f * s),
		SRGB(-.004196086f * l - .703418615f * m + 1.707614701f * s)};
}

struct Track {
	std::vector<GradientStop> stops;
	explicit Track(std::vector<GradientStop> const& values, LayerAdjustment const& gradient)
	: stops(values) {
		if (stops.size() < 2) stops = {{0, 50, gradient.color}, {divisions, 50, gradient.color2}};
	}

	struct Sample { size_t left; float t; };
	Sample At(float position, float smoothness, bool smooth_method) const {
		auto next = std::upper_bound(stops.begin(), stops.end(), position,
			[](float pos, GradientStop const& stop) { return pos < stop.position; });
		if (next == stops.begin()) return {0, 0};
		if (next == stops.end()) return {stops.size() - 2, 1};
		size_t index = static_cast<size_t>(next - stops.begin() - 1);
		auto const& left = stops[index];
		float t = (position - left.position) / (next->position - left.position);
		float mid = std::clamp(left.midpoint, 1, 99) * .01f;
		t = t < mid ? t * .5f / mid : .5f + (t - mid) * .5f / (1 - mid);
		// Hermite easing, with half slope at the outer ends. Smooth uses a
		// flatter progression through the middle of each interval.
		float start = index == 0 ? 1.f - t : 0.f;
		float end = index + 2 == stops.size() ? t : 0.f;
		float weight = .5f * smoothness * t * (1 - t);
		if (smooth_method) weight *= .16f + .84f * (2*t - 1) * (2*t - 1);
		return {index, t + (end - start) * weight};
	}
};

// Retain a fractional byte per channel for stable stochastic rounding.
struct SampleColor {
	uint16_t r, g, b, a;
	RGBA Round(unsigned int threshold) const {
		return {static_cast<uint8_t>((r + threshold) >> 8), static_cast<uint8_t>((g + threshold) >> 8),
			static_cast<uint8_t>((b + threshold) >> 8), static_cast<uint8_t>((a + threshold) >> 8)};
	}
};

std::vector<SampleColor> MakeRamp(LayerAdjustment const& gradient, int samples) {
	Method method = static_cast<Method>(std::clamp(gradient.values[7], 0, 3));
	float smoothness = LegacyGradient(gradient) ? 0.f : std::clamp(100 - gradient.values[10], 0, 100) * .01f;
	Track colors(gradient.gradient_colors, gradient);
	Track opacity(gradient.gradient_opacity, gradient);
	std::vector<Channels> encoded;
	for (auto const& stop : colors.stops) encoded.push_back(Encode(stop.color, method));
	std::vector<SampleColor> pixels(samples);
	for (int i = 0; i < samples; ++i) {
		float position = static_cast<float>(i) * divisions / std::max(1, samples - 1);
		auto [c, t] = colors.At(position, smoothness, method == Method::Smooth);
		Channels color;
		for (size_t j = 0; j < color.size(); ++j)
			color[j] = encoded[c][j] + t * (encoded[c+1][j] - encoded[c][j]);
		color = Decode(color, method);
		auto [a, fraction] = opacity.At(position, smoothness, false);
		float alpha = opacity.stops[a].color.a + fraction * (opacity.stops[a+1].color.a - opacity.stops[a].color.a);
		auto channel = [](float value) { return static_cast<uint16_t>(std::clamp(value, 0.f, 255.f) * 256 + .5f); };
		pixels[i] = {channel(color[0] * 255), channel(color[1] * 255), channel(color[2] * 255), channel(alpha)};
	}
	return pixels;
}

unsigned int Noise(int x, int y) {
	unsigned int hash = x * 0x1f123bb5u ^ y * 0x5f356495u;
	hash ^= hash >> 16;
	return (hash * 0x7feb352du) >> 24;
}

void RenderLegacy(Layer& layer) {
	auto const& gradient = layer.adjustment;
	LayerEffects fx;
	fx.gradient_start = gradient.color;
	fx.gradient_end = gradient.color2;
	fx.gradient_style = static_cast<GradientStyle>(std::clamp(gradient.values[0], 0, 4));
	fx.gradient_angle = gradient.values[1];
	fx.gradient_scale = std::clamp(gradient.values[2], 1, 1000);
	fx.gradient_reverse = gradient.values[3] != 0;
	LayerEffects::Paint paint(fx, {0, 0, layer.width, layer.height}, layer.width, layer.height);
	layer.rgba.resize(static_cast<size_t>(layer.width) * layer.height * 4);
	auto *pixel = layer.rgba.data();
	for (int y = 0; y < layer.height; ++y) {
		for (int x = 0; x < layer.width; ++x, pixel += 4) {
			RGBA c = paint.Gradient(x, y);
			std::memcpy(pixel, &c, 4);
		}
	}
}

} // namespace

LayerAdjustment GradientFromDrag(PointF from, PointF to, int width, int height, LayerAdjustment gradient) {
	gradient.kind = AdjustmentKind::Gradient;
	gradient.values[9] = 1;
	RectI box{0, 0, std::max(1, width), std::max(1, height)};
	bool linear = gradient.values[0] == static_cast<int>(GradientStyle::Linear);
	double dx = (double(to.x) - from.x) * (linear ? .5 : 1.);
	double dy = (double(to.y) - from.y) * (linear ? .5 : 1.);
	SetGeometry(gradient, box, linear ? from.x + dx : from.x, linear ? from.y + dy : from.y, dx, dy);
	return gradient;
}

void TransformGradient(LayerAdjustment& gradient, RectI before, RectI after, GradientTransform m) {
	if (before.Empty() || after.Empty()) return;
	Geometry g(gradient, before);
	double determinant = m.xx * m.yy - m.xy * m.yx;
	if (!determinant) return;
	double cx = m.xx * g.cx + m.xy * g.cy + m.dx;
	double cy = m.yx * g.cx + m.yy * g.cy + m.dy;
	double dx = m.xx * g.dx + m.xy * g.dy;
	double dy = m.yx * g.dx + m.yy * g.dy;
	if (g.style == GradientStyle::Linear || g.style == GradientStyle::Reflected) {
		// The ramp coordinate is a projection. Transform its normal by the
		// inverse transpose so a nonuniform resize preserves equal-color lines.
		dx = (m.yy * g.dx - m.yx * g.dy) / determinant;
		dy = (m.xx * g.dy - m.xy * g.dx) / determinant;
		double square = dx * dx + dy * dy;
		dx /= square;
		dy /= square;
	}
	if (g.style == GradientStyle::Angle && determinant < 0) gradient.values[3] = !gradient.values[3];
	SetGeometry(gradient, after, cx, cy, dx * g.length, dy * g.length);
}

RectI GradientBounds(Layer const& layer, int width, int height) {
	if (layer.adjustment.values[9]) return {0, 0, width, height};
	RectI box{layer.x, layer.y, layer.width, layer.height};
	if (!layer.adjustment.values[11] || !layer.has_mask || !layer.mask_enabled || box.Empty() ||
		layer.mask.size() != static_cast<size_t>(box.w) * box.h) return box;
	if (layer.mask.front() && layer.mask.back()) return box;
	int x0 = box.w, x1 = 0, y0 = box.h, y1 = 0;
	for (int y = 0; y < box.h; ++y) {
		auto *row = layer.mask.data() + static_cast<size_t>(y) * box.w;
		int start = 0, end = box.w;
		while (start < end && !row[start]) ++start;
		if (start == end) continue;
		while (end > start && !row[end-1]) --end;
		x0 = std::min(x0, start);
		x1 = std::max(x1, end);
		y0 = std::min(y0, y);
		y1 = y + 1;
	}
	if (x0 >= x1) return box;
	return {box.x + x0, box.y + y0, x1 - x0, y1 - y0};
}

std::pair<PointF, PointF> GradientEndpoints(LayerAdjustment const& gradient, RectI bounds) {
	Geometry g(gradient, bounds);
	auto point = [&](double length) {
		return PointF{float(g.cx + g.dx * length), float(g.cy + g.dy * length)};
	};
	return {point(g.style == GradientStyle::Linear ? -g.length : 0), point(g.length)};
}

std::vector<RGBA> GradientRamp(LayerAdjustment const& gradient, int samples) {
	if (samples < 1) return {};
	auto ramp = MakeRamp(gradient, samples);
	std::vector<RGBA> result(samples);
	for (int i = 0; i < samples; ++i) result[i] = ramp[i].Round(128);
	return result;
}

void RenderGradientPreview(Layer& target, RectI bounds, RectI region) {
	static_assert(sizeof(RGBA) == 4);
	if (target.width <= 0 || target.height <= 0 || bounds.Empty() || region.Empty()) {
		target.rgba.clear();
		return;
	}
	auto const& gradient = target.adjustment;
	if (LegacyGradient(gradient) && bounds.x == region.x && bounds.y == region.y &&
		bounds.w == region.w && bounds.h == region.h && region.w == target.width && region.h == target.height) {
		RenderLegacy(target);
		return;
	}
	auto const& v = gradient.values;
	Geometry geometry(gradient, bounds);
	auto ramp = MakeRamp(gradient, divisions + 1);
	if (v[3]) std::reverse(ramp.begin(), ramp.end());
	float step_x = static_cast<float>(region.w) / target.width;
	float step_y = static_cast<float>(region.h) / target.height;
	float cos = static_cast<float>(geometry.dx / geometry.length);
	float sin = static_cast<float>(geometry.dy / geometry.length);
	float center_x = static_cast<float>(geometry.cx);
	float center_y = static_cast<float>(geometry.cy);
	float shift = v[11] ? 0.f : .5f;
	bool dither = v[8] != 0;
	size_t count = static_cast<size_t>(target.width) * target.height;
	target.rgba.resize(count * 4);
	auto rows = [&](int first, int last) {
		for (int y = first; y < last; ++y) {
			auto *pixel = target.rgba.data() + static_cast<size_t>(y) * target.width * 4;
			float py = region.y + y * step_y;
			float dy = py - center_y + shift;
			for (int x = 0; x < target.width; ++x, pixel += 4) {
				float px = region.x + x * step_x;
				float dx = px - center_x + shift;
				float u = dx * cos + dy * sin;
				float perpendicular = dy * cos - dx * sin;
				float t = 0;
				switch (geometry.style) {
				case GradientStyle::Linear: t = (1 + u) * .5f; break;
				case GradientStyle::Reflected: t = std::abs(u); break;
				case GradientStyle::Radial: t = std::sqrt(u*u + perpendicular*perpendicular); break;
				case GradientStyle::Diamond: t = std::abs(u) + std::abs(perpendicular); break;
				case GradientStyle::Angle:
					t = std::atan2(-perpendicular, u) / (2 * std::numbers::pi_v<float>);
					if (t < 0) ++t;
					break;
				}
				int index = static_cast<int>(std::clamp(t, 0.f, 1.f) * divisions + .5f);
				unsigned int threshold = dither ? Noise(static_cast<int>(px), static_cast<int>(py)) : 128;
				auto c = ramp[index].Round(threshold);
				std::memcpy(pixel, &c, 4);
			}
		}
	};
	int bands = std::clamp(static_cast<int>(count / (384 * 1024)), 1, 6);
	std::vector<std::future<void>> jobs;
	for (int i = 1; i < bands; ++i)
		jobs.push_back(std::async(rows, target.height * i / bands, target.height * (i + 1) / bands));
	rows(0, target.height / bands);
	for (auto& job : jobs) job.get();
}

void RenderGradient(Layer& layer, int width, int height) {
	RenderGradientPreview(layer, GradientBounds(layer, width, height), {layer.x, layer.y, layer.width, layer.height});
}

} // namespace image_editor
