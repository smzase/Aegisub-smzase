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

#include "image_editor_more_filters.h"

#include "image_editor_controls.h"
#include "image_editor_dialogs.h"

#include <wx/dialog.h>
#include <wx/display.h>
#include <wx/menu.h>
#include <wx/scrolwin.h>
#include <wx/stattext.h>
#include <wx/textctrl.h>
#include <wx/timer.h>
#include <wx/vlbox.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <future>
#include <optional>
#include <span>
#include <utility>

namespace image_editor::ui {
namespace {

constexpr float pi = 3.14159265f;

uint8_t Byte(float value) {
	return static_cast<uint8_t>(std::clamp(value + .5f, 0.f, 255.f));
}

float Luma(RGBA c) {
	return .299f * c.r + .587f * c.g + .114f * c.b;
}

RGBA Mix(RGBA a, RGBA b, float t) {
	t = std::clamp(t, 0.f, 1.f);
	return {Byte(a.r + (b.r - a.r) * t), Byte(a.g + (b.g - a.g) * t),
		Byte(a.b + (b.b - a.b) * t), a.a};
}

bool Editable(Document const *doc) {
	auto *layer = doc ? doc->ActiveLayer() : nullptr;
	if (!layer || layer->IsLockedForPaint(doc->editing_mask) || layer->width <= 0 || layer->height <= 0) return false;
	size_t n = static_cast<size_t>(layer->width) * layer->height;
	if (doc->editing_mask) return layer->has_mask && layer->mask.size() == n;
	return layer->rgba.size() == n * 4;
}

} // namespace

namespace filters {

Target::Target(Document& doc)
: layer(*doc.ActiveLayer()), selection(doc.selection), mask(doc.editing_mask) {
	if (!mask) source = layer.rgba;
	else {
		source.resize(layer.mask.size() * 4);
		for (size_t i = 0; i < layer.mask.size(); ++i) {
			source[i * 4] = source[i * 4 + 1] = source[i * 4 + 2] = layer.mask[i];
			source[i * 4 + 3] = 255;
		}
	}
}

Target::Target(Target const& base, std::vector<uint8_t> pixels)
: layer(base.layer), selection(base.selection), mask(base.mask), source(std::move(pixels)) {}

RGBA Target::Pixel(int x, int y) const {
	x = std::clamp(x, 0, layer.width - 1);
	y = std::clamp(y, 0, layer.height - 1);
	auto p = source.data() + (static_cast<size_t>(y) * layer.width + x) * 4;
	return {p[0], p[1], p[2], p[3]};
}

RGBA Target::Sample(float x, float y) const {
	x = std::clamp(x, 0.f, static_cast<float>(layer.width - 1));
	y = std::clamp(y, 0.f, static_cast<float>(layer.height - 1));
	int ix = static_cast<int>(x), iy = static_cast<int>(y);
	float u = x - ix, v = y - iy;
	if (u == 0.f && v == 0.f) return Pixel(ix, iy);
	auto a = Pixel(ix, iy), b = Pixel(ix + 1, iy), c = Pixel(ix, iy + 1), d = Pixel(ix + 1, iy + 1);
	float wa = (1 - u) * (1 - v) * a.a, wb = u * (1 - v) * b.a;
	float wc = (1 - u) * v * c.a, wd = u * v * d.a;
	float alpha = wa + wb + wc + wd;
	if (alpha < .5f) return {0, 0, 0, 0};
	return {Byte((wa * a.r + wb * b.r + wc * c.r + wd * d.r) / alpha),
		Byte((wa * a.g + wb * b.g + wc * c.g + wd * d.g) / alpha),
		Byte((wa * a.b + wb * b.b + wc * c.b + wd * d.b) / alpha), Byte(alpha)};
}

RGBA Target::Blend(int x, int y, RGBA result, bool apply_selection) const {
	if (mask) result.r = result.g = result.b = Byte(Luma(result));
	if ((!apply_selection || !selection.active) && (mask || !layer.lock_transparent)) return result;
	auto before = Pixel(x, y);
	if (!mask && layer.lock_transparent) {
		if (!before.a || !result.a) return before;
		result.a = before.a;
	}
	if (!apply_selection) return result;
	auto amount = selection.Sample(layer.x + x, layer.y + y);
	if (!amount) return before;
	if (amount == 255) return result;
	float a = before.a * (255 - amount), b = result.a * amount;
	if (a + b == 0.f) return before;
	auto mixed = Mix(before, result, b / (a + b));
	mixed.a = Byte((a + b) / 255.f);
	return mixed;
}

void Target::Store(int x, int y, RGBA result) {
	size_t pos = static_cast<size_t>(y) * layer.width + x;
	if (mask) layer.mask[pos] = result.r;
	else std::memcpy(layer.rgba.data() + 4 * pos, &result, 4);
}

void Target::Restore() {
	if (!mask) layer.rgba = source;
	else for (size_t i = 0; i < layer.mask.size(); ++i) layer.mask[i] = source[i * 4];
}

bool Target::Changed() const {
	if (!mask) return layer.rgba != source;
	for (size_t i = 0; i < layer.mask.size(); ++i)
		if (layer.mask[i] != source[i * 4]) return true;
	return false;
}

} // namespace filters
namespace {

using filters::Target;

// These IDs also identify filters in recorded actions. Append new IDs rather
// than renumbering existing recordings when the menu order changes.
enum Effect {
	Vibrance = 25402, Photo, Mixer, Gradient, Selective, Shadows, Replace, Equalize,
	Lens = LensCorrectionCommand, Pinch, Spherize, Twirl, Ripple, Wave, Zigzag, Polar, Glass,
	Clouds, DifferenceClouds, Fibers, Flare, Lighting,
	Crystallize, Pointillize, Halftone, Facet, Fragment,
	Solarize, Diffuse, Wind, GlowingEdges, TraceContour,
	PosterEdges, Cutout, ColoredPencil, FilmGrain, Stamp, HalftonePattern,
	Average, SurfaceBlur, SmartSharpen, Despeckle,
	Gaussian, Box, Motion, Radial, UnsharpMask, AddNoise, Median, Mosaic, Emboss,
	HighPass, OffsetPixels, Minimum, Maximum, SharpenMore, FindEdges,
	LensBlur, IrisBlur, TiltShift, PathBlur, SpinBlur, ReduceNoise, DustScratches,
	SharpenEdges, OilPaint, Shear, Mezzotint, OceanRipple, DiffuseGlow, Photocopy,
	Crosshatch, MosaicTiles, StainedGlass, FieldBlur
};
static_assert(FieldBlur < FilterGalleryCommand);

bool HasDocumentFilter(Effect effect) {
	return effect >= Gaussian && effect <= FindEdges;
}

bool InBlurGallery(Effect effect) {
	return (effect >= IrisBlur && effect <= SpinBlur) || effect == FieldBlur;
}

int ParameterSets(Effect effect) {
	if (effect == Selective) return 9;
	if (effect == Mixer || effect == FieldBlur) return 3;
	return 1;
}

struct Parameter {
	char const *name;
	int low, high, initial;
};

struct Spec {
	Effect effect;
	char const *name;
	char const *category;
	std::vector<Parameter> sliders;
	char const *option = nullptr;
};

constexpr auto distortion = wxTRANSLATE("Distort");
constexpr auto render = wxTRANSLATE("Render");
constexpr auto pixels_label = wxTRANSLATE("Pixelate");
constexpr auto stylize = wxTRANSLATE("Stylize");
constexpr auto artistic = wxTRANSLATE("Artistic");
constexpr auto sketch = wxTRANSLATE("Sketch");
constexpr auto blur = wxTRANSLATE("Blur");
constexpr auto blur_gallery = wxTRANSLATE("Blur Gallery");
constexpr auto texture = wxTRANSLATE("Texture");
constexpr auto amount = wxTRANSLATE("Amount");
constexpr auto radius_label = wxTRANSLATE("Radius");
constexpr auto size_label = wxTRANSLATE("Size");
constexpr auto scale_label = wxTRANSLATE("Scale");
constexpr auto angle = wxTRANSLATE("Angle");
constexpr auto contrast = wxTRANSLATE("Contrast");
constexpr auto intensity = wxTRANSLATE("Intensity");
constexpr auto threshold = wxTRANSLATE("Threshold");
constexpr Parameter seed{wxTRANSLATE("Random Seed"), 1, 9999, 317};
constexpr Parameter centerX{wxTRANSLATE("Center X (%)"), 0, 100, 50};
constexpr Parameter centerY{wxTRANSLATE("Center Y (%)"), 0, 100, 50};
constexpr Parameter cell{wxTRANSLATE("Cell Size"), 2, 300, 12};
constexpr Parameter blur_radius{radius_label, 1, 64, 10};
constexpr Parameter rotation{angle, -180, 180, 0};
constexpr Parameter transition{wxTRANSLATE("Transition (%)"), 1, 100, 35};

std::vector<Spec> const specs = {
	{Vibrance, wxTRANSLATE("Vibrance"), nullptr,
		{{wxTRANSLATE("Vibrance"), -100, 100, 0}, {wxTRANSLATE("Saturation"), -100, 100, 0}}},
	{Photo, wxTRANSLATE("Photo Filter"), nullptr, {{wxTRANSLATE("Density"), 1, 100, 25}},
		wxTRANSLATE("Preserve Luminosity")},
	{Mixer, wxTRANSLATE("Channel Mixer"), nullptr,
		{{wxTRANSLATE("Red"), -200, 200, 100}, {wxTRANSLATE("Green"), -200, 200, 0},
		{wxTRANSLATE("Blue"), -200, 200, 0}, {wxTRANSLATE("Constant"), -200, 200, 0}}, wxTRANSLATE("Monochrome")},
	{Gradient, wxTRANSLATE("Gradient Map"), nullptr, {}, wxTRANSLATE("Reverse")},
	{Selective, wxTRANSLATE("Selective Color"), nullptr,
		{{wxTRANSLATE("Cyan"), -100, 100, 0}, {wxTRANSLATE("Magenta"), -100, 100, 0},
		{wxTRANSLATE("Yellow"), -100, 100, 0}, {wxTRANSLATE("Black"), -100, 100, 0}}, wxTRANSLATE("Absolute")},
	{Shadows, wxTRANSLATE("Shadows/Highlights"), nullptr,
		{{wxTRANSLATE("Shadows"), 0, 100, 35}, {wxTRANSLATE("Highlights"), 0, 100, 0},
		{wxTRANSLATE("Tonal Width"), 1, 100, 50}, {wxTRANSLATE("Midtone Contrast"), -100, 100, 0}}},
	{Replace, wxTRANSLATE("Replace Color"), nullptr,
		{{wxTRANSLATE("Fuzziness"), 0, 200, 40}, {amount, 0, 100, 100}}, wxTRANSLATE("Preserve Luminosity")},
	{Equalize, wxTRANSLATE("Equalize"), nullptr, {{amount, 0, 100, 100}}},
	{Lens, wxTRANSLATE("Lens Correction"), "",
		{{wxTRANSLATE("Remove Distortion"), -100, 100, 0}, {wxTRANSLATE("Vignette"), -100, 100, 0},
		{wxTRANSLATE("Midpoint"), 0, 100, 50}, {angle, -180, 180, 0}, {scale_label, 10, 200, 100}}},
	{Pinch, wxTRANSLATE("Pinch"), distortion, {{amount, -100, 100, 50}}},
	{Spherize, wxTRANSLATE("Spherize"), distortion, {{amount, -100, 100, 100}}},
	{Twirl, wxTRANSLATE("Twirl"), distortion, {{angle, -999, 999, 90}}},
	{Ripple, wxTRANSLATE("Ripple"), distortion, {{amount, -999, 999, 100}, {size_label, 2, 250, 24}}},
	{Wave, wxTRANSLATE("Wave"), distortion,
		{{wxTRANSLATE("Wavelength"), 2, 999, 100}, {wxTRANSLATE("Horizontal Amplitude"), 0, 500, 12},
		{wxTRANSLATE("Vertical Amplitude"), 0, 500, 6}, {wxTRANSLATE("Phase"), 0, 360, 0}}},
	{Zigzag, wxTRANSLATE("ZigZag"), distortion, {{amount, -100, 100, 20}, {wxTRANSLATE("Ridges"), 1, 30, 5}}},
	{Polar, wxTRANSLATE("Polar Coordinates"), distortion, {}, wxTRANSLATE("Polar to Rectangular")},
	{Glass, wxTRANSLATE("Glass"), distortion, {{wxTRANSLATE("Distortion"), 1, 50, 5}, {scale_label, 1, 100, 4}, seed}},
	{Shear, wxTRANSLATE("Shear"), distortion, {{wxTRANSLATE("Top Offset (%)"), -100, 100, 0},
		{wxTRANSLATE("Middle Offset (%)"), -100, 100, 15}, {wxTRANSLATE("Bottom Offset (%)"), -100, 100, 0}},
		wxTRANSLATE("Wrap Around")},
	{OceanRipple, wxTRANSLATE("Ocean Ripple"), distortion,
		{{wxTRANSLATE("Ripple Size"), 1, 100, 9}, {wxTRANSLATE("Ripple Magnitude"), 0, 40, 5}, seed}},
	{DiffuseGlow, wxTRANSLATE("Diffuse Glow"), distortion, {{wxTRANSLATE("Graininess"), 0, 10, 3},
		{wxTRANSLATE("Glow Amount"), 0, 20, 8}, {wxTRANSLATE("Clear Amount"), 0, 20, 12}, {radius_label, 1, 50, 6}}},
	{Clouds, wxTRANSLATE("Clouds"), render, {{scale_label, 2, 1024, 128}, {contrast, 1, 300, 135}, seed}},
	{DifferenceClouds, wxTRANSLATE("Difference Clouds"), render, {{scale_label, 2, 1024, 128}, {contrast, 1, 300, 135}, seed}},
	{Fibers, wxTRANSLATE("Fibers"), render, {{wxTRANSLATE("Variance"), 1, 64, 16}, {wxTRANSLATE("Strength"), 1, 64, 4}, seed}},
	{Flare, wxTRANSLATE("Lens Flare"), render, {{wxTRANSLATE("Brightness"), 0, 300, 100}, centerX, centerY}},
	{Lighting, wxTRANSLATE("Lighting Effects"), render,
		{{intensity, -100, 100, 55}, centerX, centerY, {radius_label, 1, 200, 70}, {wxTRANSLATE("Ambience"), 0, 100, 35}}},
	{Crystallize, wxTRANSLATE("Crystallize"), pixels_label, {cell, seed}},
	{Pointillize, wxTRANSLATE("Pointillize"), pixels_label, {cell, seed}},
	{Halftone, wxTRANSLATE("Color Halftone"), pixels_label, {{radius_label, 2, 127, 8},
		{wxTRANSLATE("Red Angle"), 0, 360, 108}, {wxTRANSLATE("Green Angle"), 0, 360, 162}, {wxTRANSLATE("Blue Angle"), 0, 360, 90}}},
	{Facet, wxTRANSLATE("Facet"), pixels_label, {{radius_label, 1, 10, 2}}},
	{Fragment, wxTRANSLATE("Fragment"), pixels_label, {{wxTRANSLATE("Distance"), 1, 100, 4}}},
	{Mezzotint, wxTRANSLATE("Mezzotint"), pixels_label, {{wxTRANSLATE("Grain Size"), 1, 24, 2},
		{wxTRANSLATE("Stroke Length"), 1, 150, 6}, {contrast, 0, 100, 10}, seed}, wxTRANSLATE("Monochrome")},
	{Solarize, wxTRANSLATE("Solarize"), stylize, {{threshold, 0, 255, 128}}},
	{Diffuse, wxTRANSLATE("Diffuse"), stylize, {{radius_label, 1, 50, 1}, seed}},
	{Wind, wxTRANSLATE("Wind"), stylize, {{wxTRANSLATE("Distance"), 1, 120, 15}, seed}, wxTRANSLATE("From the Left")},
	{GlowingEdges, wxTRANSLATE("Glowing Edges"), stylize, {{wxTRANSLATE("Edge Width"), 1, 14, 2},
		{wxTRANSLATE("Edge Brightness"), 1, 20, 6}}},
	{TraceContour, wxTRANSLATE("Trace Contour"), stylize, {{wxTRANSLATE("Level"), 0, 255, 128}}, wxTRANSLATE("Upper")},
	{OilPaint, wxTRANSLATE("Oil Paint"), stylize, {{wxTRANSLATE("Stylization"), 1, 10, 4},
		{wxTRANSLATE("Cleanliness"), 1, 10, 5}, {wxTRANSLATE("Bristle Detail"), 0, 10, 4},
		{angle, -180, 180, 135}, {wxTRANSLATE("Shine"), 0, 10, 3}}},
	{PosterEdges, wxTRANSLATE("Poster Edges"), artistic,
		{{wxTRANSLATE("Edge Thickness"), 1, 10, 2}, {wxTRANSLATE("Edge Intensity"), 0, 10, 1}, {wxTRANSLATE("Posterization"), 1, 10, 3}}},
	{Cutout, wxTRANSLATE("Cutout"), artistic,
		{{wxTRANSLATE("Number of Levels"), 2, 12, 5}, {wxTRANSLATE("Edge Simplicity"), 1, 10, 4}}},
	{ColoredPencil, wxTRANSLATE("Colored Pencil"), artistic,
		{{wxTRANSLATE("Pencil Width"), 1, 24, 4}, {wxTRANSLATE("Stroke Pressure"), 0, 20, 10}, {wxTRANSLATE("Paper Brightness"), 0, 100, 50}}},
	{FilmGrain, wxTRANSLATE("Film Grain"), artistic, {{wxTRANSLATE("Grain"), 0, 20, 5}, {intensity, 0, 20, 10}, seed}},
	{Stamp, wxTRANSLATE("Stamp"), sketch, {{wxTRANSLATE("Light/Dark Balance"), 0, 100, 50}, {wxTRANSLATE("Smoothness"), 0, 20, 3}}},
	{HalftonePattern, wxTRANSLATE("Halftone Pattern"), sketch, {{size_label, 1, 50, 3}, {contrast, 0, 50, 10}}},
	{Photocopy, wxTRANSLATE("Photocopy"), sketch, {{wxTRANSLATE("Detail"), 1, 24, 7}, {wxTRANSLATE("Darkness"), 1, 50, 8}}},
	{Crosshatch, wxTRANSLATE("Crosshatch"), wxTRANSLATE("Brush Strokes"), {{wxTRANSLATE("Stroke Length"), 3, 50, 12},
		{wxTRANSLATE("Sharpness"), 1, 20, 8}, {wxTRANSLATE("Strength"), 1, 3, 2}, seed}},
	{MosaicTiles, wxTRANSLATE("Mosaic Tiles"), texture, {{wxTRANSLATE("Tile Size"), 2, 100, 16},
		{wxTRANSLATE("Grout Width"), 0, 20, 2}, {wxTRANSLATE("Relief"), 0, 100, 45}}},
	{StainedGlass, wxTRANSLATE("Stained Glass"), texture, {cell, {wxTRANSLATE("Border Thickness"), 0, 20, 2},
		{wxTRANSLATE("Light Intensity"), 0, 10, 4}, seed}},
	{Average, wxTRANSLATE("Average"), blur, {{amount, 0, 100, 100}}},
	{SurfaceBlur, wxTRANSLATE("Surface Blur"), blur, {{radius_label, 1, 100, 5}, {threshold, 1, 255, 15}}},
	{LensBlur, wxTRANSLATE("Lens Blur"), blur, {blur_radius, {wxTRANSLATE("Iris Blades"), 3, 9, 6}, rotation,
		{wxTRANSLATE("Specular Brightness"), 0, 100, 0}, {threshold, 0, 255, 220}}},
	{FieldBlur, wxTRANSLATE("Field Blur"), blur_gallery, {{radius_label, 0, 64, 0}, centerX, centerY}},
	{IrisBlur, wxTRANSLATE("Iris Blur"), blur_gallery, {blur_radius, centerX, centerY,
		{wxTRANSLATE("Focus Size (%)"), 0, 100, 35}, transition}, wxTRANSLATE("Invert Focus")},
	{TiltShift, wxTRANSLATE("Tilt-Shift"), blur_gallery, {blur_radius, rotation,
		{wxTRANSLATE("Focus Position (%)"), 0, 100, 50}, {wxTRANSLATE("Focus Width (%)"), 0, 100, 25}, transition},
		wxTRANSLATE("Invert Focus")},
	{PathBlur, wxTRANSLATE("Path Blur"), blur_gallery, {{wxTRANSLATE("Distance"), 1, 150, 24}, rotation,
		{wxTRANSLATE("Curvature"), -100, 100, 35}, {wxTRANSLATE("Taper"), 0, 100, 10}}, wxTRANSLATE("Centered Blur")},
	{SpinBlur, wxTRANSLATE("Spin Blur"), blur_gallery, {{wxTRANSLATE("Blur Angle"), 1, 360, 20}, centerX, centerY,
		{wxTRANSLATE("Radius (%)"), 1, 200, 80}, {wxTRANSLATE("Feather (%)"), 0, 100, 30}}},
	{SmartSharpen, wxTRANSLATE("Smart Sharpen"), wxTRANSLATE("Sharpen"),
		{{amount, 0, 500, 120}, {radius_label, 1, 50, 2}, {wxTRANSLATE("Reduce Noise"), 0, 100, 10}}},
	{SharpenEdges, wxTRANSLATE("Sharpen Edges"), wxTRANSLATE("Sharpen"),
		{{amount, 0, 500, 100}, {radius_label, 1, 8, 1}, {threshold, 0, 255, 16}}},
	{Despeckle, wxTRANSLATE("Despeckle"), wxTRANSLATE("Noise"), {{threshold, 0, 255, 35}}},
	{ReduceNoise, wxTRANSLATE("Reduce Noise"), wxTRANSLATE("Noise"), {{wxTRANSLATE("Strength"), 0, 10, 6},
		{wxTRANSLATE("Preserve Details"), 0, 100, 50}, {wxTRANSLATE("Reduce Color Noise"), 0, 100, 50},
		{wxTRANSLATE("Sharpen Details"), 0, 100, 10}}},
	{DustScratches, wxTRANSLATE("Dust and Scratches"), wxTRANSLATE("Noise"), {{radius_label, 1, 8, 2}, {threshold, 0, 255, 12}}},
	// These filters already have menu IDs. Keep their public dialog entry points.
	{Gaussian, wxTRANSLATE("Gaussian Blur"), blur, {{wxTRANSLATE("Radius (x0.5 px):"), 1, 100, 6}}},
	{Box, wxTRANSLATE("Box Blur"), blur, {{wxTRANSLATE("Radius (px):"), 1, 50, 3}}},
	{Motion, wxTRANSLATE("Motion Blur"), blur, {{angle, -180, 180, 0}, {wxTRANSLATE("Distance (px):"), 1, 150, 15}}},
	{Radial, wxTRANSLATE("Radial Blur"), blur, {{amount, 1, 100, 15}}, wxTRANSLATE("Spin (unchecked = Zoom)")},
	{UnsharpMask, wxTRANSLATE("Unsharp Mask"), wxTRANSLATE("Sharpen"), {{amount, 1, 500, 100},
		{wxTRANSLATE("Radius (x0.5 px):"), 1, 40, 2}, {threshold, 0, 255, 0}}},
	{AddNoise, wxTRANSLATE("Add Noise"), wxTRANSLATE("Noise"), {{amount, 1, 200, 15}}, wxTRANSLATE("Monochromatic")},
	{Median, wxTRANSLATE("Median"), wxTRANSLATE("Noise"), {{radius_label, 1, 8, 2}}},
	{Mosaic, wxTRANSLATE("Mosaic"), pixels_label, {{wxTRANSLATE("Cell Size"), 2, 100, 10}}},
	{Emboss, wxTRANSLATE("Emboss"), stylize, {{angle, -180, 180, 135}, {wxTRANSLATE("Height (px):"), 1, 10, 3}, {amount, 1, 500, 100}}},
	{HighPass, wxTRANSLATE("High Pass"), wxTRANSLATE("Other"), {{wxTRANSLATE("Radius (x0.5 px):"), 1, 80, 6}}},
	{OffsetPixels, wxTRANSLATE("Offset"), wxTRANSLATE("Other"), {{wxTRANSLATE("Horizontal (px):"), -8192, 8192, 0},
		{wxTRANSLATE("Vertical (px):"), -8192, 8192, 0}}, wxTRANSLATE("Wrap Around")},
	{Minimum, wxTRANSLATE("Minimum"), wxTRANSLATE("Other"), {{radius_label, 1, 16, 2}}},
	{Maximum, wxTRANSLATE("Maximum"), wxTRANSLATE("Other"), {{radius_label, 1, 16, 2}}},
	{SharpenMore, wxTRANSLATE("Sharpen More"), wxTRANSLATE("Sharpen"), {}},
	{FindEdges, wxTRANSLATE("Find Edges"), stylize, {}}
};

struct Settings {
	Spec const *spec;
	LayerAdjustment adjustment;
	std::array<std::array<int, 4>, 9> selective{};
	int channel = 0;
	bool option = false;
	bool visible = true;
	int opacity = 100;
	BlendMode mode = BlendMode::Normal;

	explicit Settings(Spec const& s) : spec(&s) {
		auto& v = adjustment.values;
		for (size_t i = 0; i < s.sliders.size(); ++i) v[i] = s.sliders[i].initial;
		switch (s.effect) {
		case Vibrance: adjustment.kind = AdjustmentKind::Vibrance; break;
		case Gradient: adjustment.kind = AdjustmentKind::GradientMap; break;
		case Photo:
			adjustment.kind = AdjustmentKind::PhotoFilter;
			adjustment.color = {236, 138, 0};
			option = true;
			break;
		case Mixer:
			adjustment.kind = AdjustmentKind::ChannelMixer;
			v[5] = v[10] = 100;
			break;
		case FieldBlur:
			// Each pin stores a radius and its position as a percentage of the layer.
			v = {0, 50, 50, 12, 20, 25, 9, 80, 75};
			break;
		case Selective: adjustment.kind = AdjustmentKind::SelectiveColor; break;
		case Replace: adjustment.color = {255, 0, 0}; adjustment.color2 = {0, 80, 255}; option = true; break;
		case Pointillize: case Lighting: case DiffuseGlow: adjustment.color = {255, 255, 255}; break;
		case MosaicTiles: adjustment.color = {204, 202, 196}; break;
		case Shear: case PathBlur: case Mezzotint: option = true; break;
		default: break;
		}
	}

	int *Values() {
		if (spec->effect == Selective) return selective[channel].data();
		return adjustment.values.data() + channel * spec->sliders.size();
	}
};

using FilterStack = std::vector<Settings>;
constexpr size_t max_effects = 32;
FilterStack last_filter;
FilterStack last_action;
FilterStack last_gallery;

bool SingleFilter(FilterStack const& stack) {
	return stack.size() == 1 && stack.front().visible && stack.front().opacity == 100 && stack.front().mode == BlendMode::Normal;
}

char const *HistoryName(FilterStack const& stack) {
	return SingleFilter(stack) ? stack.front().spec->name : wxTRANSLATE("Filter Gallery");
}

Spec const *FindSpec(int id) {
	auto it = std::find_if(specs.begin(), specs.end(), [=](Spec const& spec) { return spec.effect == id; });
	return it == specs.end() ? nullptr : &*it;
}

float Noise(int x, int y, int key) {
	uint32_t hash = static_cast<uint32_t>(x) * 73856093u ^ static_cast<uint32_t>(y) * 19349663u ^ static_cast<uint32_t>(key) * 83492791u;
	hash ^= hash >> 16;
	hash *= 0x7feb352du;
	hash ^= hash >> 15;
	hash *= 0x846ca68bu;
	hash ^= hash >> 16;
	return (hash >> 8) / 16777216.f;
}

float SmoothNoise(float x, float y, int key, PointF *gradient = nullptr) {
	int x0 = static_cast<int>(std::floor(x)), y0 = static_cast<int>(std::floor(y));
	float u = x - x0, v = y - y0;
	float tu = u * (u * (3 - 2 * u)), tv = v * (v * (3 - 2 * v));
	float a = Noise(x0, y0, key), b = Noise(x0 + 1, y0, key);
	float c = Noise(x0, y0 + 1, key), d = Noise(x0 + 1, y0 + 1, key);
	float top = std::lerp(a, b, tu), bottom = std::lerp(c, d, tu);
	if (gradient) {
		gradient->x = 6 * u * (1 - u) * std::lerp(b - a, d - c, tv);
		gradient->y = 6 * v * (1 - v) * (bottom - top);
	}
	return std::lerp(top, bottom, tv);
}

float Squared(float value) { return value * value; }

float SmoothStep(float value) {
	float t = std::clamp(value, 0.f, 1.f);
	return t * t * (3.f - 2.f * t);
}

PointF Direction(float degrees) {
	float radians = degrees * pi / 180.f;
	return {std::cos(radians), std::sin(radians)};
}

// Normalize the projection onto the focal band's normal, including the
// corners when the band is tilted. The gallery uses this same mapping.
float TiltPosition(float x, float y, int width, int height, PointF direction) {
	float span = std::max(1.f, (width - 1) * std::abs(direction.y) + (height - 1) * std::abs(direction.x));
	float dx = x - (width - 1) * .5f, dy = y - (height - 1) * .5f;
	return .5f + (dy * direction.x - dx * direction.y) / span;
}

RGBA Offset(RGBA pixel, float delta) {
	return {Byte(pixel.r + delta), Byte(pixel.g + delta), Byte(pixel.b + delta), pixel.a};
}

RGBA Quantize(RGBA pixel, int levels) {
	float step = 255.f / (levels - 1);
	auto quantize = [step](float v) { return Byte(std::round(v / step) * step); };
	return {quantize(pixel.r), quantize(pixel.g), quantize(pixel.b), pixel.a};
}

struct WeightedMean {
	double r = 0, g = 0, b = 0, weight = 0;
	void Add(RGBA pixel, float contribution, float gain = 1.f) {
		double w = pixel.a * contribution;
		r += pixel.r * w * gain;
		g += pixel.g * w * gain;
		b += pixel.b * w * gain;
		weight += w;
	}
	RGBA Get(RGBA fallback) const {
		if (!weight) return fallback;
		return {Byte(static_cast<float>(r / weight)), Byte(static_cast<float>(g / weight)),
			Byte(static_cast<float>(b / weight)), fallback.a};
	}
	RGBA Blurred(RGBA fallback, float total) const {
		auto result = Get(fallback);
		result.a = Byte(static_cast<float>(weight / total));
		return result;
	}
};

// Each render operates on the immutable source. The UI replaces the displayed
// layer only after the entire result is ready and still matches the controls.
class Render {
	Target const& target;
	Settings const& settings;
	Effect effect;
	std::array<int, 12> const& v;
	int width, height;
	RGBA first, second;
	float cx, cy;
	std::array<RGBA, 256> lookup{};
	RGBA average;
	PointF direction;
	struct Span { int y, left, right; };
	std::vector<Span> aperture;
	float aperture_area = 0.f;
	struct Tap { float x, y, weight; };
	std::vector<Tap> blur_taps;
	float tap_weight = 0.f;
	std::array<PointF, 3> pins{};

	// Store one span per scanline of the iris. Both the polygonal aperture
	// and the round oil brush can then slide by just two samples per span.
	void BuildAperture() {
		int radius = v[0];
		std::vector<PointF> normals;
		float apothem = 0.f;
		if (effect == LensBlur) {
			for (int i = 0; i < v[1]; ++i) normals.push_back(Direction(v[2] + i * 360.f / v[1]));
			apothem = (radius + .5f) * std::cos(pi / v[1]);
		}
		for (int y = -radius; y <= radius; ++y) {
			int left = radius + 1, right = -radius - 1;
			for (int x = -radius; x <= radius; ++x) {
				if (x * x + y * y > Squared(radius + .5f)) continue;
				if (std::any_of(normals.begin(), normals.end(), [=](PointF n) { return x * n.x + y * n.y > apothem; })) continue;
				left = std::min(left, x);
				right = x;
			}
			if (left > right) continue;
			aperture.push_back({y, left, right});
			aperture_area += right - left + 1;
		}
	}

	RGBA ShadePaint(int x, int y, RGBA p, RGBA paint) const {
		auto tone = [&](int dx, int dy) {
			auto q = target.Pixel(x + dx, y + dy);
			return q.a ? Luma(q) : Luma(p);
		};
		auto slope = [&](int r) {
			return (tone(-r, 0) - tone(r, 0)) * direction.x + (tone(0, r) - tone(0, -r)) * direction.y;
		};
		float bristles = v[2] * .1f;
		float relief = std::lerp(slope(v[0]), slope(1), bristles);
		float shine = relief / std::sqrt(1600.f + relief * relief) * v[4] * 5.f;
		return Offset(paint, shine + bristles * .35f * (Luma(p) - Luma(paint)));
	}

	void ApertureRow(uint8_t *row, int y) const {
		// Oil Paint takes the alpha-weighted dominant tone in the brush. Lens
		// Blur integrates the whole aperture, boosting highlight energy only.
		std::array<WeightedMean, 24> bins{};
		int levels = effect == OilPaint ? 26 - 2 * v[1] : 1;
		auto add = [&](int sx, int sy, float sign) {
			auto q = target.Pixel(sx, sy);
			if (effect == OilPaint) {
				int bin = static_cast<int>(Luma(q) * (levels / 256.f));
				bins[bin].Add(q, sign);
			}
			else {
				float gain = 1.f;
				if (v[3]) gain += .08f * v[3] * SmoothStep((Luma(q) - v[4]) / std::max(1, 255 - v[4]));
				bins[0].Add(q, sign, gain);
			}
		};
		for (auto span : aperture)
			for (int sx = span.left; sx <= span.right; ++sx) add(sx, y + span.y, 1.f);
		for (int x = 0; x < width; ++x) {
			auto p = target.Pixel(x, y);
			if (effect == LensBlur) p = bins[0].Blurred(p, aperture_area);
			else if (p.a) {
				auto mode = std::max_element(bins.begin(), bins.begin() + levels,
					[](WeightedMean const& a, WeightedMean const& b) { return a.weight < b.weight; });
				p = ShadePaint(x, y, p, mode->Get(p));
			}
			std::memcpy(row + 4 * x, &p, 4);
			for (auto span : aperture) {
				add(x + span.left, y + span.y, -1.f);
				add(x + span.right + 1, y + span.y, 1.f);
			}
		}
	}

	void BuildBlurTaps() {
		if (effect == IrisBlur || effect == SpinBlur) {
			cx = (width - 1) * v[1] * .01f;
			cy = (height - 1) * v[2] * .01f;
		}
		if (effect == SpinBlur) {
			float arc = std::max(width, height) * .005f * v[3] * (v[0] * pi / 180.f);
			int count = std::clamp(static_cast<int>(std::ceil(arc)), 7, 129);
			for (int i = 0; i < count; ++i) {
				auto axis = Direction(v[0] * ((i + .5f) / count - .5f));
				blur_taps.push_back({axis.x, axis.y, 1.f});
			}
		}
		else if (effect == PathBlur) {
			auto axis = Direction(v[1]);
			int steps = std::clamp(v[0] * (100 + std::abs(v[2])) / 100, 4, 120);
			for (int i = 0; i <= steps; ++i) {
				float t = 2.f * i / steps - 1.f;
				float along = .5f * v[0] * (settings.option ? t : t + 1.f);
				float across = .005f * v[0] * v[2] * (settings.option ? t * t : t * t - 1.f);
				float taper = settings.option ? std::abs(t) : (t + 1.f) * .5f;
				blur_taps.push_back({along * axis.x - across * axis.y, along * axis.y + across * axis.x,
					1.f - .01f * v[3] * taper});
			}
		}
		else {
			// Opposite pairs on a sunflower disk keep a linear ramp centered
			// as the focus radius changes continuously from pixel to pixel.
			int radius = v[0];
			if (effect == FieldBlur) {
				for (int i = 0; i < ParameterSets(FieldBlur); ++i) {
					pins[i] = {(width - 1) * v[3 * i + 1] * .01f, (height - 1) * v[3 * i + 2] * .01f};
					radius = std::max(radius, v[3 * i]);
				}
			}
			int pairs = std::clamp(radius * 3, 6, 36);
			blur_taps.push_back({0.f, 0.f, 1.f});
			for (int i = 0; i < pairs; ++i) {
				auto axis = Direction(i * 137.50776f);
				float r = std::sqrt((i + .5f) / pairs);
				blur_taps.push_back({axis.x * r, axis.y * r, 1.f});
				blur_taps.push_back({-axis.x * r, -axis.y * r, 1.f});
			}
		}
		for (auto tap : blur_taps) tap_weight += tap.weight;
	}

	RGBA VariableBlur(int x, int y, RGBA p) const {
		float dx = x - cx, dy = y - cy;
		float scale = 1.f;
		if (effect == FieldBlur) {
			// Inverse-distance interpolation reproduces each pin's radius and
			// gives overlapping pins equal influence even on a one-pixel layer.
			float sum = 0.f, weight = 0.f;
			for (int i = 0; i < ParameterSets(FieldBlur); ++i) {
				float distance = Squared(x - pins[i].x) + Squared(y - pins[i].y);
				float influence = 1.f / std::max(distance, .0001f);
				sum += v[3 * i] * influence;
				weight += influence;
			}
			scale = sum / weight;
			if (scale < .001f) return p;
		}
		else if (effect == SpinBlur || effect == IrisBlur || effect == TiltShift) {
			float distance;
			if (effect == TiltShift) {
				float position = TiltPosition(x, y, width, height, direction);
				distance = 200.f * std::abs(position - v[2] * .01f);
			}
			else distance = 200.f * std::sqrt(Squared(dx / width) + Squared(dy / height));
			if (effect == SpinBlur) {
				if (distance >= v[3]) return p;
				if (v[4]) scale = SmoothStep((v[3] - distance) / (.01f * v[3] * v[4]));
			}
			else {
				scale = SmoothStep((distance - v[3]) / v[4]);
				if (settings.option) scale = 1.f - scale;
				scale *= v[0];
				if (scale == 0.f) return p;
			}
		}
		WeightedMean mean;
		if (effect == SpinBlur) {
			mean.Add(p, tap_weight * (1.f - scale));
			for (auto tap : blur_taps)
				mean.Add(target.Sample(cx + dx * tap.x - dy * tap.y, cy + dx * tap.y + dy * tap.x), scale);
		}
		else {
			for (auto tap : blur_taps) mean.Add(target.Sample(x - tap.x * scale, y - tap.y * scale), tap.weight);
		}
		return mean.Blurred(p, tap_weight);
	}

	std::vector<uint8_t> FilterRows(int top, int bottom) const {
		size_t stride = static_cast<size_t>(width) * 4;
		if (effect == Gaussian && top == 0 && bottom == height)
			return GaussianBlurRGBA(target.source, width, height, v[0] * .5f);
		Document scratch;
		scratch.previewing_filter = true;
		scratch.width = width;
		scratch.height = bottom - top;
		auto& layer = scratch.layers.emplace_back();
		layer.width = width;
		layer.height = scratch.height;
		layer.rgba.assign(target.source.begin() + stride * top, target.source.begin() + stride * bottom);
		switch (effect) {
		case Gaussian: return GaussianBlurRGBA(layer.rgba, width, layer.height, v[0] * .5f);
		case Box: scratch.FilterBoxBlur(v[0]); break;
		case Motion: scratch.FilterMotionBlur(static_cast<float>(v[0]), v[1]); break;
		case Radial: scratch.FilterRadialBlur(v[0], settings.option); break;
		case UnsharpMask: scratch.FilterUnsharpMask(v[0], v[1] * .5f, v[2]); break;
		case AddNoise: scratch.FilterAddNoise(v[0], settings.option); break;
		case Median: case DustScratches: scratch.FilterMedian(v[0]); break;
		case Mosaic: case MosaicTiles: scratch.FilterMosaic(v[0]); break;
		case DiffuseGlow: return GaussianBlurRGBA(layer.rgba, width, layer.height, v[3] * .5f);
		case Photocopy: return GaussianBlurRGBA(layer.rgba, width, layer.height, (26 - v[0]) * .25f);
		case Emboss: scratch.FilterEmboss(static_cast<float>(v[0]), v[1], v[2]); break;
		case HighPass: scratch.FilterHighPass(v[0] * .5f); break;
		case OffsetPixels: scratch.FilterOffset(v[0], v[1], settings.option); break;
		case Minimum: case Maximum: scratch.FilterMinMax(v[0], effect == Maximum); break;
		case SharpenMore: scratch.FilterSharpenMore(); break;
		case FindEdges: scratch.FilterFindEdges(); break;
		default: break;
		}
		return std::move(layer.rgba);
	}

	std::vector<uint8_t> FilterBands(std::atomic<bool> const& stop) const {
		// Run neighbourhood filters on overlapping bands, so cancelling a large
		// stack waits at most for a band and scratch space stays proportional
		// to the kernel radius. Global-coordinate and seeded effects keep their
		// original whole-image sampling order.
		int padding = 0;
		switch (effect) {
		case Gaussian: case HighPass: padding = std::min(128, (3 * v[0] + 1) / 2); break;
		case UnsharpMask: padding = (3 * v[1] + 1) / 2; break;
		case SharpenMore: padding = 3; break;
		case Box: case Median: case Minimum: case Maximum: case DustScratches: padding = v[0]; break;
		case DiffuseGlow: padding = (3 * v[3] + 1) / 2; break;
		case Photocopy: padding = (3 * (26 - v[0]) + 3) / 4; break;
		case Emboss: padding = v[1]; break;
		case Motion: padding = v[1] / 2; break;
		case FindEdges: padding = 1; break;
		case Mosaic: case MosaicTiles: break;
		default: return FilterRows(0, height);
		}
		int rows = std::max({32, 2 * padding, 256 * 1024 / width});
		if (effect == Mosaic || effect == MosaicTiles) rows = std::max(1, rows / v[0]) * v[0];
		if (rows >= height) return FilterRows(0, height);
		size_t stride = static_cast<size_t>(width) * 4;
		std::vector<uint8_t> result(target.source.size());
		for (int y = 0; y < height; y += rows) {
			if (stop) return {};
			int top = std::max(0, y - padding);
			int end = std::min(height, y + rows);
			auto band = FilterRows(top, std::min(height, end + padding));
			std::memcpy(result.data() + y * stride, band.data() + (y - top) * stride, (end - y) * stride);
		}
		return result;
	}

	// Use the existing median, Gaussian and tile algorithms as the first
	// pass. Color-only effects retain the original coverage of the layer.
	RGBA FinishBand(int x, int y, RGBA filtered) const {
		auto p = target.Pixel(x, y);
		if (!p.a) return p;
		if (!filtered.a) filtered = p;
		filtered.a = p.a;
		if (effect == DustScratches) {
			int difference = std::max({std::abs(p.r - filtered.r), std::abs(p.g - filtered.g), std::abs(p.b - filtered.b)});
			return difference > v[1] ? filtered : p;
		}
		if (effect == DiffuseGlow) {
			float cutoff = .045f * v[2];
			float light = SmoothStep((Luma(filtered) / 255.f - cutoff) / (1.f - cutoff));
			float grain = (Noise(x, y, 821) - .5f) * v[0] * 4.f;
			return Offset(Mix(p, first, light * .05f * v[1]), grain);
		}
		if (effect == Photocopy) {
			float ink = Luma(filtered) - Luma(p) + .12f * (255.f - Luma(p));
			float paper = SmoothStep((36.f - .7f * v[1] - ink) / 8.f);
			auto copy = Mix(first, second, paper);
			copy.a = p.a;
			return copy;
		}
		float left = x % v[0] + .5f, top = y % v[0] + .5f;
		float right = std::min(v[0] - left, width - x - .5f);
		float bottom = std::min(v[0] - top, height - y - .5f);
		float grout = std::min(v[1] * .5f, (v[0] - 1) * .5f);
		auto bevel = [&](float distance) { return 1.f - SmoothStep((distance - grout) / 2.f); };
		float relief = bevel(std::min(left, top)) - bevel(std::min(right, bottom));
		float edge = std::min({left, top, right, bottom});
		return Mix(Offset(filtered, relief * v[2]), first, grout + .5f - edge);
	}

	void Statistics(std::atomic<bool> const& stop) {
		std::array<std::array<double, 256>, 3> hist{};
		WeightedMean mean;
		for (int y = 0; y < height && !stop; ++y) {
			for (int x = 0; x < width; ++x) {
				auto p = target.Pixel(x, y);
				float selected = target.selection.Sample(x + target.layer.x, y + target.layer.y) / 255.f;
				mean.Add(p, selected);
				hist[0][p.r] += selected * p.a;
				hist[1][p.g] += selected * p.a;
				hist[2][p.b] += selected * p.a;
			}
		}
		average = mean.Get({});
		if (effect == Average) return;
		for (auto& channel : hist) {
			double sum = 0, floor = 0;
			for (size_t i = 0; i < channel.size(); ++i) {
				sum += channel[i];
				if (!floor) floor = sum;
				channel[i] = mean.weight > floor ? 255 * (sum - floor) / (mean.weight - floor) : i;
			}
		}
		for (int i = 0; i < 256; ++i) lookup[i] = {Byte(static_cast<float>(hist[0][i])),
			Byte(static_cast<float>(hist[1][i])), Byte(static_cast<float>(hist[2][i]))};
	}

	RGBA Distort(int x, int y, RGBA p) const {
		float dx = x - cx, dy = y - cy;
		float r = std::sqrt(Squared(dx / std::max(cx, .5f)) + Squared(dy / std::max(cy, .5f)));
		float factor = 1.f;
		switch (effect) {
		case Shear: {
			float t = dy / std::max(cy, .5f);
			float shift = v[1] + .5f * t * (v[2] - v[0] + t * (v[0] + v[2] - 2 * v[1]));
			float u = x - width * (shift * .01f);
			if (!settings.option) return target.Sample(u, static_cast<float>(y));
			u -= width * std::floor(u / width);
			if (u <= width - 1) return target.Sample(u, static_cast<float>(y));
			// A fractional sample at the seam straddles the last and first columns.
			WeightedMean mean;
			mean.Add(target.Pixel(width - 1, y), width - u);
			mean.Add(target.Pixel(0, y), u - (width - 1));
			return mean.Blurred(p, 1.f);
		}
		case OceanRipple: {
			// Refract along the normals of two superimposed water surfaces.
			float u = (x + .5f) / v[0], t = (y + .5f) / v[0];
			PointF waves, ripples;
			SmoothNoise(u, t, v[2], &waves);
			SmoothNoise(u * 2.17f + .2f, t * 2.17f + .6f, v[2] + 1, &ripples);
			return target.Sample(x + v[1] * (waves.x + .42f * ripples.x), y + v[1] * (waves.y + .42f * ripples.y));
		}
		case Lens: {
			float theta = -v[3] * pi / 180.f;
			factor = (100.f + 0.35f * v[0] * r * r) / v[4];
			p = target.Sample(cx + factor * (dx * std::cos(theta) - dy * std::sin(theta)),
				cy + factor * (dx * std::sin(theta) + dy * std::cos(theta)));
			float fade = std::clamp((r - .01f * v[2]) / (1.4143f - .01f * v[2]), 0.f, 1.f);
			return Mix(p, v[1] < 0 ? RGBA{} : RGBA{255, 255, 255}, .01f * std::abs(v[1]) * fade * fade);
		}
		case Wave: {
			float phase = v[3] * pi / 180.f;
			return target.Sample(x + v[1] * std::sin(y * 2 * pi / v[0] + phase), y + v[2] * std::sin(x * 2 * pi / v[0] + phase));
		}
		case Ripple: {
			float amplitude = .001f * v[0] * v[1];
			return target.Sample(x + amplitude * std::sin(y * 2 * pi / v[1]), y + amplitude * std::cos(x * 2 * pi / v[1]));
		}
		case Polar:
			if (settings.option) {
				float theta = (x + .5f) * 2 * pi / width;
				float radial = (y + .5f) / height;
				return target.Sample(cx + radial * cx * std::sin(theta), cy - radial * cy * std::cos(theta));
			}
			else {
				float theta = std::atan2(dx / std::max(cx, .5f), -dy / std::max(cy, .5f));
				if (theta < 0.f) theta += 2 * pi;
				return target.Sample(width * theta / (2 * pi) - .5f, r * height - .5f);
			}
		case Glass: {
			float u = x / static_cast<float>(v[1]), t = y / static_cast<float>(v[1]);
			return target.Sample(x + v[0] * (SmoothNoise(u, t, v[2]) * 2 - 1),
				y + v[0] * (SmoothNoise(u, t, v[2] + 1) * 2 - 1));
		}
		default: break;
		}
		if (r >= 1.f || r == 0.f || v[0] == 0) return p;
		if (effect == Twirl) {
			float theta = -v[0] * pi / 180.f * Squared(1.f - r);
			return target.Sample(cx + dx * std::cos(theta) - dy * std::sin(theta), cy + dx * std::sin(theta) + dy * std::cos(theta));
		}
		if (effect == Spherize) {
			float mapped = v[0] > 0 ? std::asin(r) * 2 / pi : std::sin(r * pi / 2);
			factor = std::lerp(1.f, mapped / r, std::abs(v[0]) * .01f);
		}
		else if (effect == Pinch) factor = std::pow(std::sin(r * pi / 2), -.008f * v[0]);
		else factor += .005f * v[0] * std::sin(r * v[1] * 2 * pi) * (1 - r);
		return target.Sample(cx + dx * factor, cy + dy * factor);
	}

	RGBA RenderTexture(int x, int y, RGBA p) const {
		float t;
		if (effect == Fibers) {
			float u = x * .5f + SmoothNoise(x * .05f, y * .015f, v[2]);
			t = SmoothNoise(u, y / (v[0] * 4.f), v[2]);
			t = .5f + (t - .5f) * (1 + v[1] * .08f);
		}
		else {
			float step = 1.f / v[0], amplitude = .5f;
			t = 0;
			for (int i = 0; i < 6; ++i) {
				t += (SmoothNoise(x * step, y * step, i + v[2]) - .5f) * amplitude;
				step *= 2;
				amplitude *= .5f;
			}
			t = .5f + t * v[1] * .01f;
		}
		auto cloud = Mix(first, second, t);
		if (effect == DifferenceClouds) {
			cloud.r = static_cast<uint8_t>(std::abs(p.r - cloud.r));
			cloud.g = static_cast<uint8_t>(std::abs(p.g - cloud.g));
			cloud.b = static_cast<uint8_t>(std::abs(p.b - cloud.b));
			cloud.a = p.a;
		}
		return cloud;
	}

	RGBA Light(int x, int y, RGBA p) const {
		float lx = v[1] * .01f * (width - 1), ly = v[2] * .01f * (height - 1);
		float span = static_cast<float>(std::max(width, height));
		float dx = (x - lx) / span, dy = (y - ly) / span;
		float d2 = dx * dx + dy * dy;
		if (effect == Lighting) {
			float gain = v[0] * .02f * std::exp(-d2 * 4 / Squared(v[3] * .01f));
			auto light = [&](float color, float source) { return Byte(color * (.01f * v[4] + gain * source / 255.f)); };
			return {light(p.r, first.r), light(p.g, first.g), light(p.b, first.b), p.a};
		}
		float glow = 1.f / (1 + d2 * 500) + .7f / (1 + d2 * 5000);
		glow += .24f * std::exp(-Squared(dy * 180) - Squared(dx * 3));
		glow += .08f * std::exp(-Squared((std::sqrt(d2) - .16f) * 110));
		float ghosts = 0;
		for (int i = 0; i < 4; ++i) {
			float shift = .75f + i * .48f;
			float d = Squared(dx - (cx - lx) * shift / span) + Squared(dy - (cy - ly) * shift / span);
			ghosts += .12f * std::max(0.f, 1.f - d / Squared(.02f * (i + 1)));
		}
		float gain = .01f * v[0];
		return {Byte(p.r + (255 - p.r) * gain * (glow + .3f * ghosts)),
			Byte(p.g + (255 - p.g) * gain * (.9f * glow + ghosts)),
			Byte(p.b + (255 - p.b) * gain * (.76f * glow + .82f * ghosts)), p.a};
	}

	RGBA Cells(int x, int y, RGBA p) const {
		int cell_size = v[0];
		int key = effect == StainedGlass ? v[3] : v[1];
		float best = 1e12f, runner_up = best;
		int sx = x, sy = y;
		for (int j = y / cell_size - 1; j <= y / cell_size + 1; ++j) {
			for (int i = x / cell_size - 1; i <= x / cell_size + 1; ++i) {
				float jitter = effect == Pointillize ? .44f : .9f;
				int u = static_cast<int>(std::floor((i + .5f + jitter * (Noise(i, j, key) - .5f)) * cell_size));
				int t = static_cast<int>(std::floor((j + .5f + jitter * (Noise(i, j, key + 1) - .5f)) * cell_size));
				float distance = Squared(static_cast<float>(x - u)) + Squared(static_cast<float>(y - t));
				if (distance < best) {
					runner_up = best;
					best = distance;
					sx = u;
					sy = t;
				}
				else runner_up = std::min(runner_up, distance);
			}
		}
		auto sample = target.Pixel(sx, sy);
		if (!sample.a) sample = p;
		sample.a = p.a;
		if (effect == Pointillize) return Mix(sample, first, std::sqrt(best) - cell_size * .44f + .5f);
		if (effect == StainedGlass) {
			float border = v[1] ? .5f * (v[1] + 1.f - (std::sqrt(runner_up) - std::sqrt(best))) : 0.f;
			float light = 1.f - std::sqrt(Squared((sx - cx) / width) + Squared((sy - cy) / height)) * 1.6f;
			auto pane = Mix(sample, {255, 255, 255}, light * light * .06f * v[2]);
			return Mix(pane, first, border);
		}
		return sample;
	}

	RGBA MezzotintPixel(int x, int y, RGBA p) const {
		int row = y / v[0];
		float span = v[0] + v[1] - 1.f;
		int stroke = static_cast<int>(x / span + Noise(row, 0, v[3]));
		float cutoff = .5f + (Noise(stroke, row, v[3] + 1) - .5f) * (1.f - v[2] * .01f);
		auto ink = [cutoff](float value) -> uint8_t { return value > cutoff * 255.f ? 255 : 0; };
		if (settings.option) {
			auto gray = ink(Luma(p));
			return {gray, gray, gray, p.a};
		}
		return {ink(p.r), ink(p.g), ink(p.b), p.a};
	}

	RGBA Hatch(int x, int y, RGBA p) const {
		float dark = 1.f - Luma(p) / 255.f;
		float ink = 0.f;
		auto strokes = [&](float along, float across, float depth, int key) {
			float spacing = 3.f + v[0] * .18f;
			float lane = across / spacing;
			float jitter = SmoothNoise(along / v[0], lane, key) - .5f;
			float distance = std::abs(std::remainder(lane + jitter * .7f, 1.f));
			float thickness = .4f * SmoothStep((dark - depth) * 2.2f);
			float stroke = SmoothStep(.5f + (thickness - distance) * (2 + v[1]));
			ink = std::max(ink, stroke * std::clamp(thickness * 12.f, 0.f, 1.f));
		};
		strokes(.707f * (x - y), .707f * (x + y), 0.f, v[3]);
		strokes(.707f * (x + y), .707f * (x - y), .24f, v[3] + 1);
		if (v[2] >= 2) strokes(x, y, .48f, v[3] + 2);
		if (v[2] >= 3) strokes(y, x, .68f, v[3] + 3);
		auto paper = Mix(p, {255, 255, 255}, .24f);
		return Mix(paper, Mix(p, {}, .72f), ink);
	}

	RGBA Dots(int x, int y, RGBA p) const {
		auto channel = [&](float theta, int c) {
			float cs = std::cos(theta), sn = std::sin(theta);
			float interval = v[0] * 2.f;
			float u = std::remainder(x * cs + y * sn, interval);
			float t = std::remainder(y * cs - x * sn, interval);
			auto dot = target.Sample(x - u * cs + t * sn, y - t * cs - u * sn);
			float value = c == 0 ? dot.r : c == 1 ? dot.g : dot.b;
			float radius = interval * std::sqrt((255.f - value) / (pi * 255.f));
			return Byte((.5f + std::sqrt(u * u + t * t) - radius) * 255.f);
		};
		if (effect == Halftone) return {channel(v[1] * pi / 180, 0), channel(v[2] * pi / 180, 1), channel(v[3] * pi / 180, 2), p.a};
		float pattern = std::cos(pi * x / v[0]) + std::cos(pi * y / v[0]);
		auto color = Mix(first, second, .5f + (Luma(p) / 255.f - .5f + pattern * .23f) * (1 + .5f * v[1]));
		color.a = p.a;
		return color;
	}

	RGBA Neighborhood(int x, int y, RGBA p) const {
		int extent = v[0];
		if (effect == Despeckle) extent = 1;
		if (effect == Cutout || effect == SmartSharpen || effect == Stamp) extent = v[1];
		if (effect == Fragment) {
			WeightedMean echoes;
			for (int dx : {-extent, extent}) for (int dy : {-extent, extent}) echoes.Add(target.Pixel(x + dx, y + dy), 1);
			return echoes.Get(p);
		}
		int step = std::max(1, (extent + 3) / 4);
		int taps = extent / step;
		float limit = effect == SurfaceBlur ? static_cast<float>(v[1]) : effect == Despeckle ? static_cast<float>(v[0]) : 48.f;
		WeightedMean mean;
		for (int i = -taps; i <= taps; ++i) {
			for (int j = -taps; j <= taps; ++j) {
				auto q = target.Pixel(x + j * step, y + i * step);
				float weight = 1.f;
				if (effect == SurfaceBlur || effect == Despeckle || effect == Facet) {
					float diff = std::abs(Luma(q) - Luma(p));
					weight = std::max(0.f, 1.f - diff / std::max(1.f, limit));
				}
				if (effect == SmartSharpen || effect == Stamp) weight = static_cast<float>((taps + 1 - std::abs(i)) * (taps + 1 - std::abs(j)));
				mean.Add(q, weight);
			}
		}
		auto result = mean.Get(p);
		if (effect == Stamp) {
			result = Luma(result) < v[0] * 2.55f ? first : second;
			result.a = p.a;
		}
		if (effect == Cutout) return Quantize(result, v[0]);
		if (effect == SmartSharpen) {
			float detail = Luma(p) - Luma(result);
			float gain = std::abs(detail) / (std::abs(detail) + .2f * v[2] + .001f);
			return Offset(p, detail * gain * v[0] * .01f);
		}
		return result;
	}

	RGBA Denoise(int x, int y, RGBA p) const {
		// Bilateral weights use a tighter range for luminance than chroma,
		// allowing color speckles to be removed without softening fine lines.
		float luminance = Luma(p);
		float range = 3.f + v[0] * (10.f - v[1] * .09f);
		WeightedMean light, color, local;
		for (int i = -2; i <= 2; ++i) {
			for (int j = -2; j <= 2; ++j) {
				auto q = target.Pixel(x + j, y + i);
				float spatial = static_cast<float>((3 - std::abs(j)) * (3 - std::abs(i)));
				float diff = Luma(q) - luminance;
				float chroma = Squared(q.r - p.r - diff) + Squared(q.b - p.b - diff);
				light.Add(q, spatial / Squared(1.f + Squared(diff / range)));
				color.Add(q, spatial / (1.f + Squared(diff / (range + 20.f)) + chroma / 14400.f));
				local.Add(q, spatial);
			}
		}
		float smooth = std::lerp(luminance, Luma(light.Get(p)), v[0] * .1f);
		float detail = smooth - Luma(local.Get(p));
		smooth += detail * SmoothStep(std::abs(detail) / range) * v[3] * .01f;
		auto tint = color.Get(p);
		float lightness = Luma(tint);
		auto restore = [&](float original, float reduced) {
			return Byte(smooth + std::lerp(original - luminance, reduced - lightness, v[2] * .01f));
		};
		return {restore(p.r, tint.r), restore(p.g, tint.g), restore(p.b, tint.b), p.a};
	}

	RGBA EdgeSharpen(int x, int y, RGBA p) const {
		// A Sobel gate suppresses the Laplacian on flat areas and isolated
		// noise. Apply the result to luminance to avoid colored fringes.
		float tone = Luma(p), gx = 0.f, gy = 0.f, laplacian = 0.f;
		float variation = 0.f, peak = 0.f;
		for (int i = -1; i <= 1; ++i) {
			for (int j = -1; j <= 1; ++j) {
				if (!i && !j) continue;
				auto q = target.Pixel(x + j * v[1], y + i * v[1]);
				float delta = (tone - Luma(q)) * (q.a / 255.f);
				variation += std::abs(delta);
				peak = std::max(peak, std::abs(delta));
				gx += j * (2 - std::abs(i)) * delta;
				gy += i * (2 - std::abs(j)) * delta;
				laplacian += (2 - std::abs(i * j)) * delta;
			}
		}
		float gradient = .25f * std::sqrt(gx * gx + gy * gy);
		// Require support beyond the strongest neighbour, otherwise a single
		// bright speck can still create a dark halo in adjacent pixels.
		float gate = SmoothStep((std::min(gradient, variation - peak) - v[2]) / 24.f);
		return Offset(p, laplacian * gate * (v[0] / 1200.f));
	}

	RGBA Edges(int x, int y, RGBA p) const {
		int step = effect == TraceContour ? 1 : v[0];
		auto left = target.Pixel(x - step, y), right = target.Pixel(x + step, y);
		auto top = target.Pixel(x, y - step), bottom = target.Pixel(x, y + step);
		if (!left.a) left = p;
		if (!right.a) right = p;
		if (!top.a) top = p;
		if (!bottom.a) bottom = p;
		auto edge = [](float l, float r, float t, float b) { return std::sqrt(Squared(l - r) + Squared(t - b)); };
		if (effect == GlowingEdges) {
			float gain = v[1] * .5f;
			return {Byte(gain * edge(left.r, right.r, top.r, bottom.r)), Byte(gain * edge(left.g, right.g, top.g, bottom.g)),
				Byte(gain * edge(left.b, right.b, top.b, bottom.b)), p.a};
		}
		if (effect == TraceContour) {
			bool high = Luma(p) >= v[0];
			bool boundary = high == settings.option && ((Luma(left) >= v[0]) != high || (Luma(right) >= v[0]) != high
				|| (Luma(top) >= v[0]) != high || (Luma(bottom) >= v[0]) != high);
			uint8_t value = boundary ? 0 : 255;
			return {value, value, value, p.a};
		}
		float strength = edge(Luma(left), Luma(right), Luma(top), Luma(bottom));
		if (effect == PosterEdges) return Mix(Quantize(p, 2 + v[2]), {}, strength * .005f * v[1]);
		float grain = Noise(x - y, (x + y) / 8, 437) * .22f;
		float pressure = (strength / 255.f + grain + .4f) * v[1] * .05f;
		auto paper = Offset({255, 255, 255, p.a}, (v[2] - 100) * .75f);
		return Mix(paper, Offset(p, -strength * .6f), pressure);
	}

	RGBA Transform(int x, int y) const {
		auto p = target.Pixel(x, y);
		if ((effect >= Lens && effect <= Glass) || effect == Shear || effect == OceanRipple) return Distort(x, y, p);
		if (effect >= Clouds && effect <= Fibers) return RenderTexture(x, y, p);
		if (InBlurGallery(effect)) return VariableBlur(x, y, p);
		if (!p.a) return p;
		switch (effect) {
		case Flare: case Lighting: return Light(x, y, p);
		case Crystallize: case Pointillize: case StainedGlass: return Cells(x, y, p);
		case Mezzotint: return MezzotintPixel(x, y, p);
		case Crosshatch: return Hatch(x, y, p);
		case ReduceNoise: return Denoise(x, y, p);
		case SharpenEdges: return EdgeSharpen(x, y, p);
		case Halftone: case HalftonePattern: return Dots(x, y, p);
		case Facet: case Fragment: case SurfaceBlur: case Despeckle: case Stamp: case Cutout: case SmartSharpen:
			return Neighborhood(x, y, p);
		case GlowingEdges: case PosterEdges: case ColoredPencil: case TraceContour: return Edges(x, y, p);
		case Solarize: {
			auto solarize = [&](uint8_t ch) { return ch >= v[0] ? static_cast<uint8_t>(255 - ch) : ch; };
			return {solarize(p.r), solarize(p.g), solarize(p.b), p.a};
		}
		case Diffuse: {
			int u = static_cast<int>(Noise(x, y, v[1]) * (2 * v[0] + 1)) - v[0];
			int t = static_cast<int>(Noise(x, y, v[1] + 1) * (2 * v[0] + 1)) - v[0];
			auto sample = target.Pixel(x + u, y + t);
			return sample.a ? Mix(p, sample, 1.f) : p;
		}
		case Wind: {
			int len = static_cast<int>(Noise(0, y, v[1]) * v[0]);
			float best = Luma(p);
			auto brightest = p;
			for (int step = 1; step <= len; ++step) {
				auto q = target.Pixel(x + (settings.option ? -step : step), y);
				float strength = Luma(q) * (1 - step / (len + 1.f));
				if (q.a && strength > best) {
					best = strength;
					brightest = Mix(p, q, 1 - step / (len + 1.f));
				}
			}
			return brightest;
		}
		case FilmGrain: {
			float noise = (Noise(x, y, v[2]) + Noise(x, y, v[2] + 1) - 1) * v[0] * 4.f;
			return Offset(p, noise * std::max(0.f, 1 - (Luma(p) / 255.f) * v[1] * .05f));
		}
		case Shadows: {
			float light = Luma(p) / 255.f;
			float darks = std::max(0.f, 1 - light / (.01f * v[2]));
			float lights = std::max(0.f, 1 - (1 - light) / (.01f * v[2]));
			float change = (darks * v[0] - lights * v[1]) * .02f + (light - .5f) * .01f * v[3];
			return Offset(p, change * 255.f * light * (1 - light));
		}
		case Replace: {
			float distance = std::sqrt((Squared(p.r - first.r) + Squared(p.g - first.g) + Squared(p.b - first.b)) / 3);
			float strength = v[0] ? 1 - distance / v[0] : static_cast<float>(distance == 0.f);
			auto replacement = settings.option ? Offset(second, Luma(p) - Luma(second)) : second;
			return Mix(p, replacement, strength * .01f * v[1]);
		}
		case Average: return Mix(p, average, .01f * v[0]);
		case Equalize: return Mix(p, {lookup[p.r].r, lookup[p.g].g, lookup[p.b].b}, .01f * v[0]);
		default: return p;
		}
	}

	void Adjust(uint8_t *row) const {
		auto a = settings.adjustment;
		if (effect == Selective) {
			for (int i = 0; i < 9; ++i) {
				auto const& values = settings.selective[i];
				if (values == std::array<int, 4>{}) continue;
				a.values[0] = i;
				std::copy(values.begin(), values.end(), a.values.begin() + 1);
				a.values[5] = settings.option;
				ApplyColorAdjustment(row, width, 1, a);
			}
			return;
		}
		if (effect == Gradient) a.values[0] = settings.option;
		if (effect == Photo) a.values[1] = settings.option;
		if (effect == Mixer && settings.option) {
			for (int i = 0; i < 3; ++i) std::copy_n(v.begin() + settings.channel * 4, 4, a.values.begin() + 4 * i);
		}
		ApplyColorAdjustment(row, width, 1, a);
	}

public:
	Render(Target const& src, Settings const& s)
	: target(src), settings(s), effect(s.spec->effect), v(s.adjustment.values), width(src.layer.width), height(src.layer.height)
	, first(s.adjustment.color), second(s.adjustment.color2), cx((width - 1) * .5f), cy((height - 1) * .5f) {
		if (effect == LensBlur || effect == OilPaint) BuildAperture();
		if (effect == OilPaint) direction = Direction(v[3]);
		if (effect == TiltShift) direction = Direction(v[1]);
		if (InBlurGallery(effect)) BuildBlurTaps();
	}

	std::vector<uint8_t> Run(std::atomic<bool> const& stop, Target const *selection_base = nullptr, bool final = true) {
		if (effect == Average || effect == Equalize) Statistics(stop);
		if (stop) return {};
		bool finish_band = effect == DustScratches || effect == DiffuseGlow || effect == Photocopy || effect == MosaicTiles;
		bool band = HasDocumentFilter(effect) || finish_band;
		auto out = band ? FilterBands(stop) : std::vector<uint8_t>(target.source.size());
		if (stop) return {};
		bool mix = settings.opacity != 100 || settings.mode != BlendMode::Normal;
		bool direct = !mix && !target.mask && !target.selection.active && !target.layer.lock_transparent;
		if (band && !finish_band && direct) return out;
		bool adjust = settings.adjustment.kind != AdjustmentKind::None;
		auto rows = [&](int start, int end) {
			for (int y = start; y < end && !stop; ++y) {
				size_t base = static_cast<size_t>(y) * width * 4;
				auto row = out.data() + base;
				if (adjust) {
					std::memcpy(row, target.source.data() + base, width * 4);
					Adjust(row);
					if (!mix && !target.mask && !target.selection.active) continue;
				}
				if (!aperture.empty()) {
					ApertureRow(row, y);
					if (direct) continue;
				}
				for (int x = 0; x < width; ++x) {
					RGBA p;
					if (adjust || band || !aperture.empty()) {
						std::memcpy(&p, row + x * 4, 4);
						if (finish_band) p = FinishBand(x, y, p);
					}
					else if (final && target.selection.active && !target.selection.Sample(x + target.layer.x, y + target.layer.y)) p = target.Pixel(x, y);
					else p = Transform(x, y);
					if (mix) p = filters::MixEffect(target.Pixel(x, y), p, settings.opacity, settings.mode,
						target.layer.x + x, target.layer.y + y);
					// The selection applies to the complete gallery result. Repeating
					// feathering on each effect would over-attenuate soft boundaries.
					if (final && selection_base) p = selection_base->Blend(x, y, p);
					else p = target.Blend(x, y, p, final);
					std::memcpy(row + x * 4, &p, 4);
				}
			}
		};
		int threads = std::clamp(static_cast<int>(target.source.size() / (512 * 1024)), 1, 6);
		std::vector<std::future<void>> jobs;
		for (int i = 1; i < threads; ++i)
			jobs.push_back(std::async(rows, height * i / threads, height * (i + 1) / threads));
		rows(0, height / threads);
		for (auto& job : jobs) job.get();
		if (stop) return {};
		return out;
	}
};

std::vector<uint8_t> RenderStack(Target const& target, FilterStack const& stack, std::atomic<bool> const& stop) {
	if (SingleFilter(stack)) return Render(target, stack.front()).Run(stop);
	size_t last = 0;
	for (size_t i = 0; i < stack.size(); ++i)
		if (stack[i].visible && stack[i].opacity) last = i + 1;
	if (!last) return target.source;
	// Reuse a single intermediate layer irrespective of stack depth.
	Target intermediate(target, {});
	auto const *input = &target;
	for (size_t i = 0; i < last; ++i) {
		if (stop) return {};
		if (!stack[i].visible || !stack[i].opacity) continue;
		intermediate.source = Render(*input, stack[i]).Run(stop, &target, i + 1 == last);
		input = &intermediate;
	}
	return std::move(intermediate.source);
}

void ShowResult(Target& target, std::vector<uint8_t> pixels) {
	if (pixels.empty()) return;
	if (!target.mask) target.layer.rgba = std::move(pixels);
	else for (size_t i = 0; i < target.layer.mask.size(); ++i) target.layer.mask[i] = pixels[i * 4];
}

class FilterDialog final : public wxDialog {
	Target& target;
	FilterStack& stack;
	size_t active = 0;
	Settings settings;
	std::function<void()> refresh;
	EditorCheck *preview = nullptr, *option = nullptr;
	EditorChoice *channel = nullptr, *blur_type = nullptr;
	std::vector<EditorNumber *> fields;
	std::vector<EditorSlider *> sliders;
	std::vector<EditorButton *> swatches;
	wxPanel *gradient = nullptr;
	wxPanel *viewport = nullptr;
	wxBoxSizer *controls = nullptr;
	wxStaticText *effect_label = nullptr, *zoom_label = nullptr;
	struct Thumbnail {
		Spec const *spec;
		EditorButton *button;
		wxStaticText *heading, *label;
		wxString keywords;
	};
	std::vector<Thumbnail> thumbnails;
	wxBitmap display;
	wxPoint drag;
	PointF center;
	float zoom = 0;
	bool compare = false, panned = false, positioning = false, hovering = false;
	wxTimer timer{this};
	std::atomic<bool> stop{false};
	std::future<std::vector<uint8_t>> job;
	bool dirty = true;
	bool showing = false;
	bool committing = false;
	EditorButton *ok = nullptr;

	void Schedule() {
		if (committing) return;
		stack[active] = settings;
		if (effect_list) effect_list->Refresh(false);
		if (viewport && CanPosition()) viewport->Refresh(false);
		if (gradient) gradient->Refresh(false);
		stop = true;
		dirty = true;
		if (preview->GetValue()) timer.StartOnce(38);
		else {
			if (job.valid()) timer.StartOnce(16);
			else timer.Stop();
			if (showing) {
				target.Restore();
				showing = false;
				UpdatePreview();
			}
		}
	}

	void Accept() {
		if (committing) return;
		if (!dirty) {
			EndModal(wxID_OK);
			return;
		}
		// Keep the modal loop responsive while completing the final render.
		// A preview already in flight can supply the exact result on acceptance.
		committing = true;
		ok->SetLabel(_("Applying..."));
		for (auto child : GetChildren())
			if (child->GetId() != wxID_CANCEL) child->Disable();
		timer.StartOnce(1);
	}

	void Tick() {
		if (job.valid()) {
			if (job.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
				timer.StartOnce(16);
				return;
			}
			auto result = job.get();
			if (!stop) {
				ShowResult(target, std::move(result));
				showing = true;
				dirty = false;
				if (committing) EndModal(wxID_OK);
				else UpdatePreview();
				return;
			}
		}
		if (!committing && !preview->GetValue()) return;
		stop = false;
		job = std::async(std::launch::async, [this, snapshot = stack] {
			return RenderStack(target, snapshot, stop);
		});
		timer.StartOnce(16);
	}

	wxStaticText *Label(wxString const& title) {
		auto text = new wxStaticText(this, wxID_ANY, title);
		text->SetForegroundColour(kTextPrimary);
		return text;
	}

	void Sync(bool render_preview = true) {
		if (channel) channel->SetSelection(settings.channel);
		if (option) option->SetValue(settings.option);
		for (size_t i = 0; i < fields.size(); ++i) {
			fields[i]->SetValue(settings.Values()[i]);
			sliders[i]->SetValue(settings.Values()[i]);
		}
		for (size_t i = 0; i < swatches.size(); ++i) {
			swatches[i]->SetBackgroundColour(ToWx(i ? settings.adjustment.color2 : settings.adjustment.color));
			swatches[i]->Refresh(false);
		}
		if (render_preview) Schedule();
	}

	void AddChannel(wxSizer *rows, Effect effect) {
		wxArrayString names;
		wxString title;
		if (effect == Mixer) {
			title = _("Output Channel");
			names.Add(_("Red")); names.Add(_("Green")); names.Add(_("Blue"));
		}
		else if (effect == FieldBlur) {
			title = _("Blur Pin");
			for (int i = 0; i < ParameterSets(effect); ++i) names.Add(wxString::Format(_("Pin %d"), i + 1));
		}
		else {
			title = _("Colors");
			names.Add(_("Reds")); names.Add(_("Yellows")); names.Add(_("Greens"));
			names.Add(_("Cyans")); names.Add(_("Blues")); names.Add(_("Magentas"));
			names.Add(_("Whites")); names.Add(_("Neutrals")); names.Add(_("Blacks"));
		}
		auto row = new wxBoxSizer(wxHORIZONTAL);
		row->Add(Label(title), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(10));
		channel = new EditorChoice(this, names, FromDIP(wxSize(150, 22)));
		channel->SetName(title);
		channel->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) {
			settings.channel = std::max(0, channel->GetSelection());
			if (settings.spec->effect == FieldBlur) SelectPin(settings.channel);
			else Sync();
		});
		row->Add(channel, 1);
		rows->Add(row, 0, wxEXPAND | wxBOTTOM, FromDIP(12));
	}

	void AddColors(wxSizer *rows, Effect effect) {
		bool pair = effect == Gradient || effect == Clouds || effect == DifferenceClouds || effect == Fibers
			|| effect == Replace || effect == Stamp || effect == HalftonePattern || effect == Photocopy;
		if (!pair && effect != Photo && effect != Lighting && effect != Pointillize && effect != DiffuseGlow
			&& effect != MosaicTiles && effect != StainedGlass) return;
		auto row = new wxBoxSizer(wxHORIZONTAL);
		for (int i = 0; i < (pair ? 2 : 1); ++i) {
			wxString title = _("Color");
			if (pair) title = i ? _("End Color") : _("Start Color");
			if (effect == Replace) title = i ? _("Result") : _("Source Color");
			if (effect == Pointillize) title = _("Background Color");
			if (effect == Photocopy) title = i ? _("Paper Color") : _("Ink Color");
			if (effect == DiffuseGlow) title = _("Glow Color");
			if (effect == MosaicTiles) title = _("Grout Color");
			if (effect == StainedGlass) title = _("Border Color");
			row->Add(Label(title), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(6));
			auto swatch = new EditorButton(this, wxID_ANY, {}, ButtonStyle::Swatch, wxSize(42, 23));
			swatch->SetToolTip(title);
			swatch->Bind(wxEVT_BUTTON, [this, title, i](wxCommandEvent&) {
				auto& color = i ? settings.adjustment.color2 : settings.adjustment.color;
				if (auto chosen = ShowPsColorPicker(this, title, color)) {
					color = *chosen;
					color.a = 255;
					Sync();
				}
			});
			swatches.push_back(swatch);
			row->Add(swatch, 0, wxALIGN_CENTER_VERTICAL);
			if (!i && pair) row->AddStretchSpacer();
		}
		rows->Add(row, 0, wxEXPAND | wxBOTTOM, FromDIP(10));
		if (effect == Gradient) {
			gradient = new wxPanel(this, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(260, 25)));
			gradient->SetBackgroundStyle(wxBG_STYLE_PAINT);
			gradient->Bind(wxEVT_PAINT, [this](wxPaintEvent&) {
				wxAutoBufferedPaintDC dc(gradient);
				auto first = ToWx(settings.adjustment.color), second = ToWx(settings.adjustment.color2);
				if (settings.option) std::swap(first, second);
				dc.GradientFillLinear(wxRect(gradient->GetClientSize()), first, second);
			});
			rows->Add(gradient, 0, wxEXPAND | wxBOTTOM, FromDIP(10));
		}
	}

	void AddSlider(wxSizer *rows, size_t index, Parameter const& param) {
		auto row = new wxBoxSizer(wxHORIZONTAL);
		auto name = wxGetTranslation(param.name);
		row->Add(Label(name), 0, wxALIGN_CENTER_VERTICAL);
		row->AddStretchSpacer();
		auto field = new EditorNumber(this, param.low, param.high, param.initial, wxSize(60, 21));
		auto slider = new EditorSlider(this, param.initial, param.low, param.high);
		slider->SetName(name);
		field->SetName(name);
		field->Bind(wxEVT_SPINCTRL, [this, index, field, slider](wxSpinEvent&) {
			settings.Values()[index] = field->GetValue();
			slider->SetValue(field->GetValue());
			Schedule();
		});
		slider->Bind(wxEVT_SLIDER, [this, index, field, slider](wxCommandEvent&) {
			settings.Values()[index] = slider->GetValue();
			field->SetValue(slider->GetValue());
			Schedule();
		});
		row->Add(field, 0, wxALIGN_CENTER_VERTICAL);
		fields.push_back(field);
		sliders.push_back(slider);
		rows->Add(row, 0, wxEXPAND);
		rows->Add(slider, 0, wxEXPAND | wxBOTTOM, FromDIP(6));
	}


	void UpdatePreview() {
		if (viewport) {
			display = wxNullBitmap;
			viewport->Refresh(false);
		}
		else if (refresh) refresh();
	}

	float GalleryScale() const {
		if (zoom > 0) return zoom;
		auto area = viewport->GetClientSize();
		float fit = std::min(static_cast<float>(area.x - FromDIP(24)) / target.layer.width,
			static_cast<float>(area.y - FromDIP(24)) / target.layer.height);
		return std::clamp(fit, .001f, 1.f);
	}

	void SetScale(float next, wxPoint focus) {
		auto area = viewport->GetClientSize();
		float before = GalleryScale();
		zoom = next == 0.f ? 0.f : std::clamp(next, .005f, 32.f);
		if (zoom == 0.f) center = {target.layer.width * .5f, target.layer.height * .5f};
		else {
			center.x += (focus.x - area.x * .5f) * (1.f / before - 1.f / zoom);
			center.y += (focus.y - area.y * .5f) * (1.f / before - 1.f / zoom);
		}
		UpdatePreview();
	}

	bool CanPosition() const {
		auto effect = settings.spec->effect;
		return effect == FieldBlur || effect == IrisBlur || effect == SpinBlur || effect == TiltShift || effect == Lighting || effect == Flare;
	}

	wxPoint ScreenPoint(float x, float y) const {
		auto area = viewport->GetClientSize();
		float scale = GalleryScale();
		return {wxRound((x + .5f - center.x) * scale + area.x * .5f), wxRound((y + .5f - center.y) * scale + area.y * .5f)};
	}

	wxPoint PinPoint(int index) const {
		auto const& values = settings.adjustment.values;
		return ScreenPoint((target.layer.width - 1) * values[3 * index + 1] * .01f,
			(target.layer.height - 1) * values[3 * index + 2] * .01f);
	}

	void SelectPin(int index) {
		settings.channel = index;
		stack[active].channel = index;
		Sync(false);
		viewport->Refresh(false);
	}

	bool PickPin(wxPoint point) {
		float best = Squared(static_cast<float>(FromDIP(10)));
		int nearest = -1;
		for (int i = 0; i < ParameterSets(FieldBlur); ++i) {
			auto delta = point - PinPoint(i);
			float distance = Squared(static_cast<float>(delta.x)) + Squared(static_cast<float>(delta.y));
			if (distance >= best) continue;
			best = distance;
			nearest = i;
		}
		if (nearest < 0) return false;
		SelectPin(nearest);
		return true;
	}

	void PositionEffect(wxPoint point) {
		auto area = viewport->GetClientSize();
		int w = target.layer.width, h = target.layer.height;
		float scale = GalleryScale();
		float x = center.x + (point.x + .5f - area.x * .5f) / scale;
		float y = center.y + (point.y + .5f - area.y * .5f) / scale;
		if (!positioning && (x < 0 || y < 0 || x >= w || y >= h)) return;
		x = std::clamp(x - .5f, 0.f, w - 1.f);
		y = std::clamp(y - .5f, 0.f, h - 1.f);
		auto percent = [](float v) { return std::clamp(static_cast<int>(std::lround(v * 100)), 0, 100); };
		auto before = settings.adjustment.values;
		auto values = settings.Values();
		if (settings.spec->effect == TiltShift)
			values[2] = percent(TiltPosition(x, y, w, h, Direction(values[1])));
		else {
			if (w > 1) values[1] = percent(x / (w - 1));
			if (h > 1) values[2] = percent(y / (h - 1));
		}
		if (settings.adjustment.values != before) Sync();
	}

	void DrawPosition(wxDC& dc) const {
		if ((!hovering && !positioning) || compare || !CanPosition() || !settings.visible || !preview->GetValue()) return;
		auto const& v = settings.adjustment.values;
		float scale = GalleryScale();
		int w = target.layer.width, h = target.layer.height;
		dc.SetBrush(*wxTRANSPARENT_BRUSH);
		if (settings.spec->effect == TiltShift) {
			auto axis = Direction(v[1]);
			float span = (w - 1) * std::abs(axis.y) + (h - 1) * std::abs(axis.x);
			float offset = span * (v[2] * .01f - .5f);
			float x = (w - 1) * .5f - offset * axis.y, y = (h - 1) * .5f + offset * axis.x;
			dc.SetClippingRegion(wxRect(ScreenPoint(-.5f, -.5f), ScreenPoint(w - .5f, h - .5f)));
			auto line = [&](float distance, wxPenStyle style) {
				float u = x - distance * axis.y, t = y + distance * axis.x;
				dc.SetPen(wxPen(*wxWHITE, 1, style));
				dc.DrawLine(ScreenPoint(u - (w + h) * axis.x, t - (w + h) * axis.y),
					ScreenPoint(u + (w + h) * axis.x, t + (w + h) * axis.y));
			};
			line(0, wxPENSTYLE_DOT);
			if (positioning) {
				line(span * v[3] * .005f, wxPENSTYLE_SOLID);
				line(-span * v[3] * .005f, wxPENSTYLE_SOLID);
			}
			return;
		}
		for (int i = 0; i < ParameterSets(settings.spec->effect); ++i) {
			auto pin = PinPoint(i);
			dc.SetPen(wxPen(*wxBLACK, FromDIP(3)));
			dc.DrawCircle(pin, FromDIP(6));
			dc.SetPen(wxPen(*wxWHITE, FromDIP(1)));
			dc.DrawCircle(pin, FromDIP(6));
			if (settings.spec->effect == FieldBlur && i == settings.channel) {
				dc.SetBrush(wxBrush(kAccentBlue));
				dc.DrawCircle(pin, FromDIP(3));
				dc.SetBrush(*wxTRANSPARENT_BRUSH);
			}
		}
		if (positioning && (settings.spec->effect == IrisBlur || settings.spec->effect == SpinBlur)) {
			auto pin = PinPoint(0);
			int rx = wxRound(w * v[3] * .005f * scale), ry = wxRound(h * v[3] * .005f * scale);
			if (rx && ry) dc.DrawEllipse(pin.x - rx, pin.y - ry, 2 * rx, 2 * ry);
		}
	}

	void PaintViewport(wxPaintEvent&) {
		wxAutoBufferedPaintDC dc(viewport);
		auto area = viewport->GetClientSize();
		if (area.x < 1 || area.y < 1) return;
		if (!display.IsOk() || display.GetSize() != area) {
			float scale = GalleryScale();
			zoom_label->SetLabel(wxString::Format("%.1f%%", scale * 100));
			wxImage image(area.x, area.y, false);
			auto *out = image.GetData();
			int checker = std::max(1, FromDIP(8));
			auto const& layer = target.layer;
			for (int y = 0; y < area.y; ++y) {
				int sy = static_cast<int>(std::floor(center.y + (y + .5f - area.y * .5f) / scale));
				for (int x = 0; x < area.x; ++x) {
					int sx = static_cast<int>(std::floor(center.x + (x + .5f - area.x * .5f) / scale));
					if (sy < 0 || sx < 0 || sy >= layer.height || sx >= layer.width) {
						*out++ = kPasteboardBg.Red();
						*out++ = kPasteboardBg.Green();
						*out++ = kPasteboardBg.Blue();
						continue;
					}
					size_t pos = static_cast<size_t>(sy) * layer.width + sx;
					if (target.mask) {
						uint8_t value = compare ? target.source[pos * 4] : layer.mask[pos];
						for (int c = 0; c < 3; ++c) *out++ = value;
						continue;
					}
					auto *pixel = (compare ? target.source.data() : layer.rgba.data()) + pos * 4;
					int backdrop = ((x / checker + y / checker) & 1) ? 198 : 234;
					for (int c = 0; c < 3; ++c) *out++ = static_cast<uint8_t>((pixel[c] * pixel[3] + backdrop * (255 - pixel[3]) + 127) / 255);
				}
			}
			display = wxBitmap(image);
		}
		dc.DrawBitmap(display, 0, 0, false);
		DrawPosition(dc);
	}

	wxSizer *BuildViewport() {
		auto body = new wxBoxSizer(wxVERTICAL);
		viewport = new wxPanel(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE | wxWANTS_CHARS);
		viewport->SetBackgroundStyle(wxBG_STYLE_PAINT);
		viewport->SetCursor(wxCursor(wxCURSOR_HAND));
		viewport->Bind(wxEVT_PAINT, &FilterDialog::PaintViewport, this);
		viewport->Bind(wxEVT_ENTER_WINDOW, [this](wxMouseEvent& e) { hovering = true; viewport->Refresh(false); e.Skip(); });
		viewport->Bind(wxEVT_LEAVE_WINDOW, [this](wxMouseEvent& e) { hovering = false; viewport->Refresh(false); e.Skip(); });
		viewport->Bind(wxEVT_MOUSEWHEEL, [this](wxMouseEvent& e) {
			SetScale(GalleryScale() * (e.GetWheelRotation() > 0 ? 1.25f : .8f), e.GetPosition());
		});
		viewport->Bind(wxEVT_LEFT_DOWN, [this](wxMouseEvent& e) {
			if (viewport->HasCapture()) return;
			drag = e.GetPosition();
			panned = false;
			positioning = CanPosition() && e.ControlDown();
			bool picked = settings.spec->effect == FieldBlur && PickPin(drag);
			viewport->SetFocus();
			viewport->CaptureMouse();
			if (picked) {
				positioning = true;
				panned = true; // Merely selecting a pin must not nudge it to the mouse position.
			}
			else if (positioning) PositionEffect(drag);
		});
		viewport->Bind(wxEVT_MOTION, [this](wxMouseEvent& e) {
			if (!viewport->HasCapture() || compare) return;
			if (positioning) return PositionEffect(e.GetPosition());
			if (CanPosition() && !panned && std::abs(drag.x - e.GetX()) + std::abs(drag.y - e.GetY()) < FromDIP(3)) return;
			panned = true;
			center.x += (drag.x - e.GetX()) / GalleryScale();
			center.y += (drag.y - e.GetY()) / GalleryScale();
			drag = e.GetPosition();
			UpdatePreview();
		});
		viewport->Bind(wxEVT_LEFT_UP, [this](wxMouseEvent& e) {
			if (!viewport->HasCapture() || compare) return;
			viewport->ReleaseMouse();
			if (!panned && CanPosition()) PositionEffect(e.GetPosition());
			positioning = false;
			viewport->Refresh(false);
		});
		viewport->Bind(wxEVT_RIGHT_DOWN, [this](wxMouseEvent&) {
			if (viewport->HasCapture()) return;
			compare = true;
			viewport->CaptureMouse();
			UpdatePreview();
		});
		viewport->Bind(wxEVT_RIGHT_UP, [this](wxMouseEvent&) {
			if (viewport->HasCapture() && compare) viewport->ReleaseMouse();
			compare = false;
			UpdatePreview();
		});
		viewport->Bind(wxEVT_MOUSE_CAPTURE_LOST, [this](wxMouseCaptureLostEvent&) {
			compare = positioning = false;
			UpdatePreview();
		});
		viewport->Bind(wxEVT_SIZE, [this](wxSizeEvent& e) { UpdatePreview(); e.Skip(); });
		body->Add(viewport, 1, wxEXPAND);
		auto footer = new wxBoxSizer(wxHORIZONTAL);
		auto button = [&](wxString const& label, float factor) {
			auto item = new EditorButton(this, wxID_ANY, label, ButtonStyle::Flat);
			item->Bind(wxEVT_BUTTON, [this, factor](wxCommandEvent&) {
				auto size = viewport->GetClientSize();
				float next = factor < 0.f ? 1.f : GalleryScale() * factor;
				SetScale(next, wxPoint(size.x / 2, size.y / 2));
			});
			footer->Add(item, 0, wxALIGN_CENTER_VERTICAL);
		};
		button("-", .8f);
		zoom_label = Label("100.0%");
		zoom_label->SetMinSize(FromDIP(wxSize(61, -1)));
		footer->Add(zoom_label, 0, wxALIGN_CENTER_VERTICAL);
		button("+", 1.25f);
		button(_("Fit on Screen"), 0.f);
		button("100%", -1.f);
		body->Add(footer, 0, wxTOP, FromDIP(4));
		SetScale(0.f, {});
		return body;
	}

	void PopulateControls() {
		auto const& spec = *settings.spec;
		if (viewport) {
			auto tip = _("Drag to pan, scroll to zoom, hold the right button to see the original");
			if (spec.effect == FieldBlur)
				tip = _("Drag a pin to move it. Click elsewhere to place the selected pin. Scroll to zoom, hold the right button to see the original.");
			else if (CanPosition())
				tip = _("Click to set the center or Ctrl-drag to move it. Drag to pan, scroll to zoom, hold the right button to see the original.");
			viewport->SetToolTip(tip);
			viewport->Refresh(false);
		}
		if (ParameterSets(spec.effect) > 1) AddChannel(controls, spec.effect);
		AddColors(controls, spec.effect);
		for (size_t i = 0; i < spec.sliders.size(); ++i) {
			auto slider = spec.sliders[i];
			if (spec.effect == OffsetPixels) {
				slider.high = i ? std::max(target.layer.height, target.selection.height) : std::max(target.layer.width, target.selection.width);
				slider.low = -slider.high;
			}
			AddSlider(controls, i, slider);
		}
		if (spec.option) {
			option = new EditorCheck(this, wxID_ANY, wxGetTranslation(spec.option));
			option->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) {
				settings.option = option->GetValue();
				Schedule();
			});
			controls->Add(option, 0, wxTOP, FromDIP(5));
		}
	}


	class StackList final : public wxVListBox {
		FilterDialog& dialog;
		wxBitmap eye;
	public:
		explicit StackList(FilterDialog *owner)
		: wxVListBox(owner, wxID_ANY, wxDefaultPosition, owner->FromDIP(wxSize(255, 91)), wxBORDER_NONE)
		, dialog(*owner), eye(MakeEyeIcon(true, FromDIP(15))) {
			SetBackgroundColour(kPanelHeaderBg);
			SetSelectionBackground(kPanelRowSel);
			SetFont(owner->GetFont());
			SetName(_("Effects"));
			Bind(wxEVT_LISTBOX, [this](wxCommandEvent&) {
				if (GetSelection() < 0) return;
				dialog.SelectRow(dialog.stack.size() - 1 - GetSelection());
			});
			Bind(wxEVT_LEFT_DOWN, [this](wxMouseEvent& e) {
				int row = VirtualHitTest(e.GetY());
				if (row == wxNOT_FOUND || e.GetX() >= FromDIP(26)) { e.Skip(); return; }
				dialog.ToggleRow(dialog.stack.size() - 1 - row);
			});
			Bind(wxEVT_KEY_DOWN, [this](wxKeyEvent& e) {
				if (e.GetKeyCode() == WXK_SPACE) dialog.ToggleRow(dialog.active);
				else if (e.GetKeyCode() == WXK_DELETE) dialog.RemoveRow();
				else e.Skip();
			});
		}

		wxCoord OnMeasureItem(size_t) const override { return FromDIP(26); }
		void OnDrawItem(wxDC& dc, wxRect const& rect, size_t row) const override {
			if (row >= dialog.stack.size()) return;
			auto const& item = dialog.stack[dialog.stack.size() - 1 - row];
			dc.SetPen(wxPen(kPanelBorder));
			dc.DrawLine(0, rect.GetBottom(), rect.width, rect.GetBottom());
			dc.DrawLine(FromDIP(25), rect.y, FromDIP(25), rect.GetBottom());
			if (item.visible) dc.DrawBitmap(eye, FromDIP(5), rect.y + (rect.height - eye.GetHeight()) / 2, true);
			dc.SetTextForeground(item.visible ? kTextPrimary : kTextDim);
			dc.SetFont(GetFont());
			auto area = rect;
			area.x += FromDIP(32);
			area.width -= FromDIP(40);
			if (item.opacity != 100) {
				dc.DrawLabel(wxString::Format("%d%%", item.opacity), area, wxALIGN_RIGHT | wxALIGN_CENTER_VERTICAL);
				area.width -= FromDIP(42);
			}
			if (area.width <= 0) return;
			dc.DrawLabel(wxControl::Ellipsize(wxGetTranslation(item.spec->name), dc, wxELLIPSIZE_END, area.width), area, wxALIGN_CENTER_VERTICAL);
		}
	};

	StackList *effect_list = nullptr;
	EditorButton *add_effect = nullptr, *remove_effect = nullptr, *move_up = nullptr, *move_down = nullptr;
	EditorChoice *effect_mode = nullptr;
	EditorNumber *effect_opacity = nullptr;

	void RefreshStack() {
		if (!effect_list) return;
		effect_list->SetItemCount(stack.size());
		effect_list->SetSelection(static_cast<int>(stack.size() - 1 - active));
		effect_list->Refresh(false);
		add_effect->Enable(stack.size() < max_effects);
		remove_effect->Enable(stack.size() > 1);
		move_up->Enable(active + 1 < stack.size());
		move_down->Enable(active > 0);
		effect_mode->SetSelection(static_cast<int>(settings.mode));
		effect_opacity->SetValue(settings.opacity);
	}

	void RebuildControls() {
		Freeze();
		controls->Clear(true);
		fields.clear();
		sliders.clear();
		swatches.clear();
		gradient = nullptr;
		option = nullptr;
		channel = nullptr;
		if (blur_type) blur_type->SetStringSelection(wxGetTranslation(settings.spec->name));
		else effect_label->SetLabel(wxGetTranslation(settings.spec->name));
		for (auto const& item : thumbnails) item.button->SetSelected(item.spec == settings.spec);
		PopulateControls();
		RefreshStack();
		Layout();
		Thaw();
	}

	void SwitchEffect(Spec const& spec) {
		if (settings.spec == &spec) return;
		auto next = Settings(spec);
		next.mode = settings.mode;
		next.opacity = settings.opacity;
		settings = next;
		stack[active] = settings;
		RebuildControls();
		Sync();
	}

	void SelectRow(size_t index) {
		if (index >= stack.size() || index == active) return;
		active = index;
		settings = stack[active];
		RebuildControls();
		Sync(false);
	}

	void AddRow() {
		if (stack.size() >= max_effects) return;
		settings.visible = true;
		++active;
		stack.insert(stack.begin() + active, settings);
		RefreshStack();
		Schedule();
	}

	void RemoveRow() {
		if (stack.size() == 1) return;
		stack.erase(stack.begin() + active);
		active = std::min(active, stack.size() - 1);
		settings = stack[active];
		RebuildControls();
		Sync();
	}

	void ToggleRow(size_t index) {
		if (index >= stack.size()) return;
		stack[index].visible = !stack[index].visible;
		if (active == index) settings.visible = stack[index].visible;
		effect_list->Refresh(false);
		Schedule();
	}

	void MoveRow(int direction) {
		int next = static_cast<int>(active) + direction;
		if (next < 0 || next >= static_cast<int>(stack.size())) return;
		std::swap(stack[active], stack[next]);
		active = next;
		RefreshStack();
		Schedule();
	}

	void BuildStack(wxSizer *sidebar) {
		auto mix = new wxBoxSizer(wxHORIZONTAL);
		wxArrayString modes;
		for (int i = 0; i < int(BlendMode::Count); ++i) modes.Add(BlendModeName(static_cast<BlendMode>(i)));
		effect_mode = new EditorChoice(this, modes, FromDIP(wxSize(112, 22)));
		effect_mode->SetName(_("Mode"));
		effect_mode->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) {
			settings.mode = static_cast<BlendMode>(std::max(0, effect_mode->GetSelection()));
			Schedule();
		});
		effect_opacity = new EditorNumber(this, 0, 100, 100, wxSize(58, 22), "%");
		effect_opacity->SetName(_("Opacity"));
		effect_opacity->Bind(wxEVT_SPINCTRL, [this](wxSpinEvent&) {
			settings.opacity = effect_opacity->GetValue();
			Schedule();
		});
		mix->Add(effect_mode, 1, wxALIGN_CENTER_VERTICAL);
		mix->Add(Label(_("Opacity")), 0, wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, FromDIP(6));
		mix->Add(effect_opacity, 0, wxALIGN_CENTER_VERTICAL);
		sidebar->Add(mix, 0, wxEXPAND | wxBOTTOM | wxTOP, FromDIP(7));
		effect_list = new StackList(this);
		effect_list->SetMinSize(FromDIP(wxSize(-1, 54)));
		sidebar->Add(effect_list, 1, wxEXPAND);
		auto tools = new wxBoxSizer(wxHORIZONTAL);
		tools->AddStretchSpacer();
		int size = FromDIP(16);
		move_up = IconButton(this, MakeLayerUpIcon(size), _("Move Effect Up"));
		move_down = IconButton(this, MakeLayerDownIcon(size), _("Move Effect Down"));
		add_effect = IconButton(this, MakeLayerAddIcon(size), _("New Effect Layer"));
		remove_effect = IconButton(this, MakeLayerTrashIcon(size), _("Delete Effect Layer"));
		move_up->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { MoveRow(1); });
		move_down->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { MoveRow(-1); });
		add_effect->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { AddRow(); });
		remove_effect->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { RemoveRow(); });
		for (auto button : {move_up, move_down, add_effect, remove_effect}) tools->Add(button, 0, wxLEFT, FromDIP(4));
		sidebar->Add(tools, 0, wxEXPAND | wxTOP, FromDIP(4));
		RefreshStack();
	}

	void BuildBlurChooser(wxSizer *sidebar) {
		wxArrayString names;
		std::vector<Spec const *> choices;
		for (auto const& spec : specs) {
			if (!InBlurGallery(spec.effect)) continue;
			names.Add(wxGetTranslation(spec.name));
			choices.push_back(&spec);
		}
		blur_type = new EditorChoice(this, names, FromDIP(wxSize(250, 22)));
		blur_type->SetName(_("Blur Gallery"));
		blur_type->SetStringSelection(wxGetTranslation(settings.spec->name));
		blur_type->Bind(wxEVT_COMBOBOX, [this, choices](wxCommandEvent&) {
			int index = blur_type->GetSelection();
			if (index >= 0) SwitchEffect(*choices[index]);
		});
		sidebar->Add(blur_type, 0, wxEXPAND | wxBOTTOM, FromDIP(10));
	}

	wxSizer *BuildGallery() {
		auto column = new wxBoxSizer(wxVERTICAL);
		auto search = new wxTextCtrl(this, wxID_ANY, {}, wxDefaultPosition, FromDIP(wxSize(242, 26)),
			wxBORDER_NONE | wxTE_PROCESS_ENTER);
		search->SetBackgroundColour(kInputBg);
		search->SetForegroundColour(kTextPrimary);
		search->SetMargins(FromDIP(7), FromDIP(5));
		search->SetHint(_("Search filters or categories"));
		search->SetName(_("Search filters or categories"));
		column->Add(search, 0, wxEXPAND | wxALL, FromDIP(8));
		auto panel = new wxScrolledWindow(this, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(278, 260)), wxVSCROLL | wxBORDER_NONE);
		column->Add(panel, 1, wxEXPAND);
		panel->SetBackgroundColour(kPanelHeaderBg);
		panel->SetFont(GetFont());
		panel->SetScrollRate(0, FromDIP(20));
		auto layout = new wxBoxSizer(wxVERTICAL);
		panel->SetSizer(layout);
		// Render the actual layer with the same effects at thumbnail resolution.
		// Keep a single small source and only retain the finished button bitmaps.
		int length = FromDIP(67);
		float scale = static_cast<float>(length) / std::max(target.layer.width, target.layer.height);
		int w = std::max(1, static_cast<int>(target.layer.width * scale));
		int h = std::max(1, static_cast<int>(target.layer.height * scale));
		Document doc;
		auto& layer = doc.layers.emplace_back();
		layer.width = w;
		layer.height = h;
		layer.rgba = ResampleRGBA(target.source, target.layer.width, target.layer.height, w, h, ResampleMethod::Bilinear);
		Target thumbnail(doc);
		std::vector<wxString> categories;
		for (auto const& entry : specs) {
			if (!entry.category) continue;
			auto category = *entry.category ? wxGetTranslation(entry.category) : wxGetTranslation(distortion);
			if (std::find(categories.begin(), categories.end(), category) == categories.end()) categories.push_back(category);
		}
		for (auto const& category : categories) {
			auto heading = new wxStaticText(panel, wxID_ANY, category);
			heading->SetForegroundColour(kTextPrimary);
			heading->SetFont(panel->GetFont().Bold());
			for (auto const& entry : specs) {
				if (!entry.category || wxGetTranslation(*entry.category ? entry.category : distortion) != category) continue;
				Settings defaults(entry);
				auto data = Render(thumbnail, defaults).Run(std::atomic<bool>{false});
				auto title = wxGetTranslation(entry.name);
				auto button = IconButton(panel, wxBitmap(RGBAToWxImage(data, w, h)), title, wxSize(76, 74));
				button->SetSelected(settings.spec == &entry);
				button->Bind(wxEVT_BUTTON, [this, choice = &entry](wxCommandEvent&) { SwitchEffect(*choice); });
				auto label = new wxStaticText(panel, wxID_ANY, title, wxDefaultPosition, FromDIP(wxSize(82, 18)),
					wxALIGN_CENTER | wxST_ELLIPSIZE_END | wxST_NO_AUTORESIZE);
				label->SetForegroundColour(kTextPrimary);
				label->SetToolTip(title);
				label->Bind(wxEVT_LEFT_DOWN, [this, choice = &entry](wxMouseEvent&) { SwitchEffect(*choice); });
				auto keywords = title + " " + category + " " + entry.name + " " + (*entry.category ? entry.category : distortion);
				thumbnails.push_back({&entry, button, heading, label, keywords.Lower()});
			}
		}
		auto empty = new wxStaticText(panel, wxID_ANY, _("No results"));
		empty->SetForegroundColour(kTextMuted);
		// Reflow the matching tiles without recreating any thumbnail bitmaps.
		auto filter = [this, panel, layout, search, empty] {
			auto query = search->GetValue().Trim().Trim(false).Lower();
			panel->Freeze();
			panel->Scroll(0, 0);
			layout->Clear(false);
			wxStaticText *heading = nullptr;
			wxGridSizer *grid = nullptr;
			for (auto const& item : thumbnails) {
				bool match = query.empty() || item.keywords.Contains(query);
				item.button->Show(match);
				item.label->Show(match);
				if (item.heading != heading) item.heading->Show(match);
				if (!match) continue;
				if (item.heading != heading) {
					heading = item.heading;
					layout->Add(heading, 0, wxALL, FromDIP(9));
					grid = new wxGridSizer(3, FromDIP(6), FromDIP(1));
					layout->Add(grid, 0, wxALIGN_CENTER_HORIZONTAL | wxBOTTOM, FromDIP(8));
				}
				auto tile = new wxBoxSizer(wxVERTICAL);
				tile->Add(item.button, 0, wxALIGN_CENTER_HORIZONTAL);
				tile->Add(item.label, 0, wxALIGN_CENTER_HORIZONTAL | wxTOP, FromDIP(2));
				grid->Add(tile, 0, wxEXPAND);
			}
			empty->Show(!grid);
			if (!grid) layout->Add(empty, 0, wxALIGN_CENTER_HORIZONTAL | wxTOP, FromDIP(12));
			panel->FitInside();
			panel->Layout();
			panel->Thaw();
		};
		search->Bind(wxEVT_TEXT, [filter](wxCommandEvent&) { filter(); });
		search->Bind(wxEVT_TEXT_ENTER, [this](wxCommandEvent&) {
			for (auto const& item : thumbnails) {
				if (!item.button->IsShown()) continue;
				SwitchEffect(*item.spec);
				item.button->SetFocus();
				break;
			}
		});
		filter();
		return column;
	}

public:
	FilterDialog(wxWindow *parent, Target& src, FilterStack& effects, std::function<void()> fn, bool gallery)
	: wxDialog(parent, wxID_ANY, gallery ? _("Filter Gallery") : wxGetTranslation(effects.front().spec->name),
		wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE |
		((gallery || InBlurGallery(effects.front().spec->effect)) ? wxRESIZE_BORDER | wxMAXIMIZE_BOX : 0))
	, target(src), stack(effects), active(effects.size() - 1), settings(effects.back()), refresh(std::move(fn)) {
		bool workspace = gallery || InBlurGallery(settings.spec->effect);
		if (workspace && !gallery) SetTitle(_("Blur Gallery"));
		SetFont(EditorFont(parent, 12));
		SetBackgroundColour(kPanelBodyBg);
		SetForegroundColour(kTextPrimary);
		ApplyDarkTitleBar(this, kPanelHeaderBg);
		auto root = new wxBoxSizer(wxHORIZONTAL);
		if (workspace) {
			root->Add(BuildViewport(), 1, wxEXPAND | wxALL, FromDIP(4));
			if (gallery) root->Add(BuildGallery(), 0, wxEXPAND);
		}
		controls = new wxBoxSizer(wxVERTICAL);
		controls->SetMinSize(FromDIP(wxSize(262, -1)));
		PopulateControls();
		auto buttons = new wxBoxSizer(workspace ? wxHORIZONTAL : wxVERTICAL);
		ok = new EditorButton(this, wxID_OK, _("OK"), ButtonStyle::Primary, wxSize(86, 26));
		ok->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { Accept(); });
		ok->SetDefault();
		buttons->Add(ok, 0, wxEXPAND | (workspace ? wxRIGHT : wxBOTTOM), FromDIP(8));
		buttons->Add(new EditorButton(this, wxID_CANCEL, _("Cancel"), ButtonStyle::Outline, wxSize(86, 26)),
			0, wxEXPAND | (workspace ? wxRIGHT : wxBOTTOM), FromDIP(8));
		auto reset = new EditorButton(this, wxID_ANY, _("Reset"), ButtonStyle::Outline, wxSize(workspace ? 72 : 86, 26));
		reset->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
			settings = Settings(*settings.spec);
			if (effect_list) RefreshStack();
			Sync();
		});
		buttons->Add(reset, 0, wxEXPAND | wxBOTTOM, workspace ? 0 : FromDIP(10));
		preview = new EditorCheck(this, wxID_ANY, _("Preview"));
		preview->SetValue(true);
		preview->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) { Schedule(); });
		auto bounds = wxDisplay(parent).GetClientArea();
		if (workspace) {
			auto sidebar = new wxBoxSizer(wxVERTICAL);
			sidebar->Add(buttons, 0, wxEXPAND | wxBOTTOM, FromDIP(10));
			sidebar->Add(preview, 0, wxBOTTOM, FromDIP(10));
			if (gallery) {
				effect_label = Label(wxGetTranslation(settings.spec->name));
				effect_label->SetFont(GetFont().Bold());
				sidebar->Add(effect_label, 0, wxBOTTOM, FromDIP(10));
			}
			else BuildBlurChooser(sidebar);
			sidebar->Add(controls, 0, wxEXPAND);
			BuildStack(sidebar);
			root->Add(sidebar, 0, wxEXPAND | wxALL, FromDIP(12));
			SetSizer(root);
			SetMinClientSize(FromDIP(wxSize(gallery ? 790 : 600, 515)));
			SetClientSize(std::min(FromDIP(1280), bounds.width - FromDIP(42)), std::min(FromDIP(832), bounds.height - FromDIP(70)));
			Layout();
			CenterOnParent();
		}
		else {
			root->Add(controls, 1, wxEXPAND | wxALL, FromDIP(16));
			buttons->Add(preview, 0, wxALIGN_CENTER_HORIZONTAL);
			root->Add(buttons, 0, wxALL, FromDIP(12));
			SetSizerAndFit(root);
			auto area = parent->GetScreenRect().Intersect(bounds);
			Move(std::max(bounds.x, area.GetRight() - GetSize().x - FromDIP(20)),
				std::max(bounds.y, area.y + (area.height - GetSize().y) / 2));
		}
		Bind(wxEVT_TIMER, [this](wxTimerEvent&) { Tick(); });
		Sync();
	}

	bool Run() {
		bool accepted = ShowModal() == wxID_OK;
		if (viewport && viewport->HasCapture()) viewport->ReleaseMouse();
		timer.Stop();
		if (!accepted) stop = true;
		if (job.valid()) {
			auto result = job.get();
			if (accepted && !stop) {
				ShowResult(target, std::move(result));
				dirty = false;
			}
		}
		if (!accepted) {
			if (showing) target.Restore();
			return false;
		}
		if (dirty) {
			stop = false;
			ShowResult(target, RenderStack(target, stack, stop));
		}
		return true;
	}
};

wxMenu *Category(wxMenu& menu, wxString const& title, bool enabled) {
	if (title.empty()) return &menu;
	for (size_t i = 0; i < menu.GetMenuItemCount(); ++i) {
		auto *item = menu.FindItemByPosition(i);
		if (item->GetSubMenu() && item->GetItemLabelText() == title) {
			item->Enable(enabled);
			return item->GetSubMenu();
		}
	}
	auto *sub = new EditorMenu;
	menu.AppendSubMenu(sub, title)->Enable(enabled);
	return sub;
}

void Append(wxMenu& menu, int id, wxString const& title, bool enabled) {
	menu.Append(id, title)->Enable(enabled);
}

bool RunFilter(wxWindow *parent, Document& doc, FilterStack stack, bool show_dialog, PreviewRefreshFn const& refresh, bool gallery = false) {
	if (!Editable(&doc)) return false;
	Target target(doc);
	bool apply = true;
	if (show_dialog) apply = FilterDialog(parent, target, stack, refresh, gallery).Run();
	else ShowResult(target, RenderStack(target, stack, std::atomic<bool>{false}));
	if (apply) {
		if (target.Changed()) doc.PushHistory(HistoryName(stack));
		last_action = stack;
		if (gallery) last_gallery = stack;
		if (stack.front().spec->category && std::any_of(stack.begin(), stack.end(), [](Settings const& item) {
			return item.visible && item.opacity;
		})) last_filter = std::move(stack);
	}
	if (refresh) refresh();
	return apply;
}

bool ExistingDialog(Effect effect, wxWindow *parent, Document& doc, PreviewRefreshFn const& refresh) {
	auto spec = FindSpec(effect);
	return spec && RunFilter(parent, doc, {Settings(*spec)}, parent != nullptr, refresh);
}

} // namespace

bool filters::IsFilterHistory(std::string const& action) {
	return action == "Liquify" || action == "Filter Gallery" || std::any_of(specs.begin(), specs.end(), [&](Spec const& spec) {
		return action == spec.name;
	});
}

bool CanRepeatFilter(Document const& doc) {
	return !last_filter.empty() && !doc.stroke.active && !doc.previewing_filter && Editable(&doc);
}

void AppendFilterCommands(wxMenu& menu, Document const *doc) {
	bool enabled = Editable(doc);
	auto last = last_filter.empty() ? _("Last Filter") : wxGetTranslation(HistoryName(last_filter));
	Append(menu, RepeatFilterCommand, last + "\tCtrl+Alt+F", doc && CanRepeatFilter(*doc));
	Append(menu, FilterGalleryCommand, _("Filter Gallery") + "...", enabled);
	Append(menu, LiquifyCommand, _("Liquify") + "...\tCtrl+Shift+X", enabled);
	for (auto const& spec : specs) {
		if (!spec.category) continue;
		auto sub = Category(menu, *spec.category ? wxGetTranslation(spec.category) : wxString{}, enabled);
		if (HasDocumentFilter(spec.effect)) continue; // The window supplies these commands with their original IDs.
		auto title = wxGetTranslation(spec.name) + "...";
		if (spec.effect == Lens) title += "\tCtrl+Shift+R";
		Append(*sub, spec.effect, title, enabled);
	}
}

void AppendImageCommands(wxMenu& menu, Document const *doc) {
	for (auto const& spec : specs)
		if (!spec.category) Append(menu, spec.effect, wxGetTranslation(spec.name) + "...", Editable(doc));
}

bool HandleFilterCommand(int id, wxWindow *parent, Document& doc, std::function<void()> const& refresh) {
	if (id == FilterGalleryCommand) {
		auto effects = last_gallery;
		if (effects.empty()) effects.emplace_back(*FindSpec(Twirl));
		RunFilter(parent, doc, std::move(effects), true, refresh, true);
		return true;
	}
	auto spec = FindSpec(id);
	bool repeat = id == RepeatFilterCommand;
	if (!spec && !repeat && id != LiquifyCommand) return false;
	if (repeat ? !CanRepeatFilter(doc) : !Editable(&doc)) return true;
	if (id == LiquifyCommand) {
		Target target(doc);
		if (filters::ShowLiquify(parent, target) && target.Changed()) doc.PushHistory("Liquify");
		if (refresh) refresh();
	}
	else if (repeat) RunFilter(parent, doc, last_filter, false, refresh);
	else RunFilter(parent, doc, {Settings(*spec)}, true, refresh);
	return true;
}

char const *FilterActionName(int id) {
	if (id == FilterGalleryCommand) return "Filter Gallery";
	auto spec = FindSpec(id);
	return spec ? spec->name : nullptr;
}

namespace {

std::vector<int> EncodeEffect(Settings const& s) {
	auto a = s.adjustment.color, b = s.adjustment.color2;
	std::vector<int> result{s.spec->effect, s.option, s.channel, a.r, a.g, a.b, b.r, b.g, b.b};
	if (s.spec->effect == Selective) {
		for (auto const& row : s.selective) result.insert(result.end(), row.begin(), row.end());
	}
	else {
		auto const& values = s.adjustment.values;
		size_t count = ParameterSets(s.spec->effect) * s.spec->sliders.size();
		result.insert(result.end(), values.begin(), values.begin() + count);
	}
	return result;
}

std::optional<Settings> DecodeEffect(std::span<int const> parameters) {
	if (parameters.size() < 9) return {};
	auto spec = FindSpec(parameters[0]);
	if (!spec || parameters[1] < 0 || parameters[1] > (spec->option ? 1 : 0)) return {};
	int channels = ParameterSets(spec->effect);
	if (parameters[2] < 0 || parameters[2] >= channels) return {};
	if (parameters.size() != 9 + channels * spec->sliders.size()) return {};
	for (size_t i = 3; i < 9; ++i) if (parameters[i] < 0 || parameters[i] > 255) return {};
	Settings settings(*spec);
	settings.option = parameters[1] != 0;
	settings.adjustment.color = {Byte(parameters[3]), Byte(parameters[4]), Byte(parameters[5])};
	settings.adjustment.color2 = {Byte(parameters[6]), Byte(parameters[7]), Byte(parameters[8])};
	size_t offset = 9;
	for (int row = 0; row < channels; ++row) {
		settings.channel = row;
		for (size_t i = 0; i < spec->sliders.size(); ++i) {
			auto const& slider = spec->sliders[i];
			int value = parameters[offset++];
			if (value < slider.low || value > slider.high) return {};
			settings.Values()[i] = value;
		}
	}
	settings.channel = parameters[2];
	return settings;
}

} // namespace

std::vector<int> LastFilterParameters() {
	if (last_action.empty()) return {};
	// Single effects keep their original action format. The gallery stores
	// length-delimited entries in render order, with no bitmaps or caches.
	if (SingleFilter(last_action)) return EncodeEffect(last_action.front());
	std::vector<int> parameters{FilterGalleryCommand, 1, static_cast<int>(last_action.size())};
	for (auto const& effect : last_action) {
		auto data = EncodeEffect(effect);
		parameters.insert(parameters.end(), {static_cast<int>(data.size()), effect.visible, effect.opacity, static_cast<int>(effect.mode)});
		parameters.insert(parameters.end(), data.begin(), data.end());
	}
	return parameters;
}

bool ReplayFilter(Document& doc, std::vector<int> const& parameters) {
	if (parameters.empty()) return false;
	if (parameters[0] != FilterGalleryCommand) {
		auto effect = DecodeEffect(parameters);
		return effect && RunFilter(nullptr, doc, {*effect}, false, {});
	}
	if (parameters.size() < 3 || parameters[1] != 1 || parameters[2] < 1 || parameters[2] > int(max_effects)) return false;
	auto data = std::span<int const>(parameters).subspan(3);
	FilterStack stack;
	for (int i = 0; i < parameters[2]; ++i) {
		if (data.size() < 4 || data[0] < 9 || static_cast<size_t>(data[0]) > data.size() - 4 ||
			data[1] < 0 || data[1] > 1 || data[2] < 0 || data[2] > 100 || data[3] < 0 || data[3] >= int(BlendMode::Count)) return false;
		auto item = DecodeEffect(data.subspan(4, data[0]));
		if (!item || !item->spec->category) return false;
		item->visible = data[1] != 0;
		item->opacity = data[2];
		item->mode = static_cast<BlendMode>(data[3]);
		stack.push_back(std::move(*item));
		data = data.subspan(4 + data[0]);
	}
	return data.empty() && RunFilter(nullptr, doc, std::move(stack), false, {});
}

void ApplyQuickFilter(Document& doc, bool sharpen) {
	ExistingDialog(sharpen ? SharpenMore : FindEdges, nullptr, doc, {});
}

bool ShowGaussianBlurDialog(wxWindow *parent, Document& doc, PreviewRefreshFn const& on_preview) {
	return ExistingDialog(Gaussian, parent, doc, on_preview);
}

bool ShowBoxBlurDialog(wxWindow *parent, Document& doc, PreviewRefreshFn const& on_preview) {
	return ExistingDialog(Box, parent, doc, on_preview);
}

bool ShowMotionBlurDialog(wxWindow *parent, Document& doc, PreviewRefreshFn const& on_preview) {
	return ExistingDialog(Motion, parent, doc, on_preview);
}

bool ShowRadialBlurDialog(wxWindow *parent, Document& doc, PreviewRefreshFn const& on_preview) {
	return ExistingDialog(Radial, parent, doc, on_preview);
}

bool ShowUnsharpMaskDialog(wxWindow *parent, Document& doc, PreviewRefreshFn const& on_preview) {
	return ExistingDialog(UnsharpMask, parent, doc, on_preview);
}

bool ShowAddNoiseDialog(wxWindow *parent, Document& doc, PreviewRefreshFn const& on_preview) {
	return ExistingDialog(AddNoise, parent, doc, on_preview);
}

bool ShowMedianDialog(wxWindow *parent, Document& doc, PreviewRefreshFn const& on_preview) {
	return ExistingDialog(Median, parent, doc, on_preview);
}

bool ShowMosaicDialog(wxWindow *parent, Document& doc, PreviewRefreshFn const& on_preview) {
	return ExistingDialog(Mosaic, parent, doc, on_preview);
}

bool ShowEmbossDialog(wxWindow *parent, Document& doc, PreviewRefreshFn const& on_preview) {
	return ExistingDialog(Emboss, parent, doc, on_preview);
}

bool ShowHighPassDialog(wxWindow *parent, Document& doc, PreviewRefreshFn const& on_preview) {
	return ExistingDialog(HighPass, parent, doc, on_preview);
}

bool ShowOffsetDialog(wxWindow *parent, Document& doc, PreviewRefreshFn const& on_preview) {
	return ExistingDialog(OffsetPixels, parent, doc, on_preview);
}

bool ShowMinMaxDialog(wxWindow *parent, Document& doc, bool is_max, PreviewRefreshFn const& on_preview) {
	return ExistingDialog(is_max ? Maximum : Minimum, parent, doc, on_preview);
}

} // namespace image_editor::ui
