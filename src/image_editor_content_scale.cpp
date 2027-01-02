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


#include "image_editor_content_scale.h"

#include <algorithm>
#include <cmath>

namespace image_editor {
namespace {

bool ValidSize(int w, int h) {
	return w > 0 && h > 0 && w <= 16384 && h <= 16384 && w * h <= 8192 * 8192;
}

struct VisiblePixel {
	int r, g, b, a;
};

VisiblePixel Visible(Layer const& layer, size_t index) {
	auto const *p = layer.rgba.data() + 4 * index;
	int alpha = p[3];
	if (layer.has_mask && layer.mask_enabled) alpha = (alpha * layer.mask[index] + 127) / 255;
	return {(p[0] * alpha + 127) / 255, (p[1] * alpha + 127) / 255,
		(p[2] * alpha + 127) / 255, alpha};
}

int Difference(VisiblePixel a, VisiblePixel b) {
	return std::abs(a.r - b.r) + std::abs(a.g - b.g) + std::abs(a.b - b.b) + std::abs(a.a - b.a);
}

// A common corner colour is useful for flat artwork: the interior of a solid
// letter has no gradient but should retain the same weight as its outline.
std::optional<VisiblePixel> Background(Layer const& layer) {
	auto first = Visible(layer, 0);
	size_t last = layer.rgba.size() / 4 - 1;
	if (first.a == 255 && Difference(first, Visible(layer, layer.width - 1)) <= 16 &&
		Difference(first, Visible(layer, last - layer.width + 1)) <= 16 &&
		Difference(first, Visible(layer, last)) <= 16) return first;
	return std::nullopt;
}

// Project the energy onto both axes. Every row uses the same horizontal map,
// keeping straight strokes and subtitle baselines straight even on large changes.
void MeasureRow(Layer const& layer, int y, std::optional<VisiblePixel> const& background,
	std::vector<VisiblePixel>& previous, std::vector<double>& columns, std::vector<double>& rows) {
	VisiblePixel left{};
	for (int x = 0; x < layer.width; ++x) {
		auto pixel = Visible(layer, static_cast<size_t>(y) * layer.width + x);
		int energy = pixel.a;
		if (background) energy += Difference(pixel, *background) * pixel.a / 255;
		columns[x] += energy;
		rows[y] += energy;
		if (x > 0) {
			int edge = Difference(pixel, left);
			columns[x - 1] += edge;
			columns[x] += edge;
			rows[y] += 2 * edge;
		}
		if (y > 0) {
			int edge = Difference(pixel, previous[x]);
			rows[y - 1] += edge;
			rows[y] += edge;
			columns[x] += 2 * edge;
		}
		previous[x] = left = pixel;
	}
}

// Return the width of each source pixel in output coordinates. Apply the
// common scale to both axes and distribute the remaining stretch or squeeze
// primarily over low-energy intervals, maintaining a strictly increasing map.
std::vector<double> AllocateSpans(std::vector<double> energy, int target, double common_scale) {
	double base_length = energy.size() * common_scale;
	if (std::abs(target - base_length) < 1e-8)
		return std::vector<double>(energy.size(), common_scale);

	int count = static_cast<int>(energy.size());
	int radius = std::clamp(count / 400, 1, 16);
	std::vector<double> prefix(count + 1);
	for (int i = 0; i < count; ++i) prefix[i + 1] = prefix[i] + energy[i];
	for (int i = 0; i < count; ++i) {
		int a = std::max(i - radius, 0), b = std::min(i + radius + 1, count);
		energy[i] = (prefix[b] - prefix[a]) / (b - a);
	}
	auto extremes = std::minmax_element(energy.begin(), energy.end());
	double low = *extremes.first;
	double range = *extremes.second - low;
	if (range == 0) return std::vector<double>(count, static_cast<double>(target) / count);

	double total = 0;
	for (double& value : energy) {
		value = std::exp(-6 * std::sqrt((value - low) / range));
		total += value;
	}
	if (target > base_length) {
		for (double& value : energy) value = common_scale + (target - base_length) * value / total;
	}
	else {
		// Find the compression that fits exactly without ever collapsing a span.
		double min_pressure = 0;
		double max_pressure = (base_length / target - 1) / *std::min_element(energy.begin(), energy.end());
		for (int step = 0; step < 48; ++step) {
			double pressure = (min_pressure + max_pressure) * 0.5;
			double length = 0;
			for (double value : energy) length += common_scale / (1 + pressure * value);
			if (length > target) min_pressure = pressure;
			else max_pressure = pressure;
		}
		for (double& value : energy) value = common_scale / (1 + max_pressure * value);
	}
	return energy;
}

struct Tap {
	int source;
	float weight;
};

// Each tap is the fraction of an output pixel covered by a source interval.
// The total number of taps is bounded by the sum of source and output lengths.
using AxisMap = std::vector<std::vector<Tap>>;

AxisMap Coverage(std::vector<double> const& spans, int target) {
	AxisMap map(target);
	std::vector<double> centres(spans.size());
	double start = 0;
	for (int i = 0; i < static_cast<int>(spans.size()); ++i) {
		double end = std::min(start + spans[i], static_cast<double>(target));
		centres[i] = (start + end) * 0.5;
		for (int dest = static_cast<int>(start); dest < end; ++dest) {
			double overlap = std::min(end, dest + 1.0) - std::max(start, static_cast<double>(dest));
			map[dest].push_back({i, static_cast<float>(overlap)});
		}
		start = end;
	}
	// Use linear interpolation in stretched spans instead of replicating a
	// source pixel across an entire run. Keep area sampling for reductions.
	for (int i = 0; i < target; ++i) {
		auto& taps = map[i];
		if (taps.size() != 1) continue;
		int src = taps[0].source;
		if (spans[src] <= 1.0) continue;
		int neighbour = i + 0.5 < centres[src] ? src - 1 : src + 1;
		if (neighbour < 0 || neighbour >= static_cast<int>(spans.size())) continue;
		float portion = static_cast<float>((i + 0.5 - centres[src]) / (centres[neighbour] - centres[src]));
		taps[0].weight = 1 - portion;
		taps.push_back({neighbour, portion});
	}
	return map;
}

struct Sample {
	float r = 0, g = 0, b = 0, a = 0, mask = 0;
};

uint8_t Byte(float value) {
	return static_cast<uint8_t>(std::clamp(value + 0.5f, 0.f, 255.f));
}

// Filter along the smaller intermediate axis first. Only two source lines are
// needed at once: expanded pixels interpolate between adjacent lines, while
// reductions walk forward across source intervals with at most one shared line.
void FilterLine(Layer const& src, int line, bool vertical, AxisMap const& map, std::vector<Sample>& sums) {
	size_t offset = vertical ? line : line * src.width;
	int stride = vertical ? src.width : 1;
	for (size_t i = 0; i < map.size(); ++i) {
		Sample sum;
		for (auto [position, weight] : map[i]) {
			size_t index = offset + position * stride;
			auto const *pixel = src.rgba.data() + index * 4;
			float alpha = weight * pixel[3];
			sum.r += pixel[0] * alpha;
			sum.g += pixel[1] * alpha;
			sum.b += pixel[2] * alpha;
			sum.a += alpha;
			if (src.has_mask) sum.mask += weight * src.mask[index];
		}
		sums[i] = sum;
	}
}

void WriteLine(Layer& result, int line, bool vertical, std::vector<Sample> const& sums) {
	for (size_t i = 0; i < sums.size(); ++i) {
		auto const& sum = sums[i];
		size_t index = vertical ? i * result.width + line : line * result.width + i;
		auto *pixel = result.rgba.data() + index * 4;
		float inv_alpha = sum.a > 0 ? 1.f / sum.a : 0.f;
		pixel[0] = Byte(sum.r * inv_alpha);
		pixel[1] = Byte(sum.g * inv_alpha);
		pixel[2] = Byte(sum.b * inv_alpha);
		pixel[3] = Byte(sum.a);
		if (result.has_mask) result.mask[index] = Byte(sum.mask);
	}
}

} // namespace

std::optional<Layer> ContentAwareScale(Layer const& source, int width, int height,
	std::function<bool(int)> progress) {
	if (!ValidSize(source.width, source.height) || !ValidSize(width, height)) return std::nullopt;
	size_t count = static_cast<size_t>(source.width) * source.height;
	if (source.rgba.size() != count * 4 || (source.has_mask && source.mask.size() != count))
		return std::nullopt;
	int last_percent = -1;
	auto report = [&](int percent) {
		if (!progress || percent == last_percent) return true;
		last_percent = percent;
		return progress(percent);
	};
	if (!report(0)) return std::nullopt;
	if (width == source.width && height == source.height) {
		if (!report(100)) return std::nullopt;
		return source;
	}

	std::vector<double> columns(source.width), rows(source.height);
	if (width * source.height != height * source.width) {
		std::vector<VisiblePixel> previous(source.width);
		auto background = Background(source);
		for (int y = 0; y < source.height; ++y) {
			MeasureRow(source, y, background, previous, columns, rows);
			if (!report((y + 1) * 40 / source.height)) return std::nullopt;
		}
	}
	double sx = static_cast<double>(width) / source.width;
	double sy = static_cast<double>(height) / source.height;
	double common = std::clamp(1.0, std::min(sx, sy), std::max(sx, sy));
	auto x = Coverage(AllocateSpans(std::move(columns), width, common), width);
	auto y = Coverage(AllocateSpans(std::move(rows), height, common), height);
	if (!report(40)) return std::nullopt;

	Layer result = source;
	result.width = width;
	result.height = height;
	size_t output_pixels = static_cast<size_t>(width) * height;
	if (count < output_pixels || count > 2 * output_pixels) {
		std::vector<uint8_t>().swap(result.rgba);
		std::vector<uint8_t>().swap(result.mask);
	}
	result.rgba.resize(output_pixels * 4);
	if (source.has_mask) result.mask.resize(output_pixels);
	bool vertical = source.width * height < source.height * width;
	auto const& inner = vertical ? y : x;
	auto const& outer = vertical ? x : y;
	std::vector<Sample> sums(inner.size());
	std::vector<Sample> cache[2] = {sums, sums};
	int cached_lines[2] = {-1, -1};
	for (int line = 0; line < static_cast<int>(outer.size()); ++line) {
		std::fill(sums.begin(), sums.end(), Sample{});
		for (auto [position, weight] : outer[line]) {
			int slot = position % 2;
			if (cached_lines[slot] != position) {
				FilterLine(source, position, vertical, inner, cache[slot]);
				cached_lines[slot] = position;
			}
			for (size_t i = 0; i < sums.size(); ++i) {
				auto const& sample = cache[slot][i];
				sums[i].r += sample.r * weight;
				sums[i].g += sample.g * weight;
				sums[i].b += sample.b * weight;
				sums[i].a += sample.a * weight;
				sums[i].mask += sample.mask * weight;
			}
		}
		WriteLine(result, line, vertical, sums);
		if (!report(40 + (line + 1) * 60 / static_cast<int>(outer.size()))) return std::nullopt;
	}
	return result;
}

} // namespace image_editor
