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

#include "image_editor_puppet.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>

namespace image_editor {
namespace {

constexpr size_t max_pins = 12;
constexpr size_t max_knots = 17;
constexpr float min_interval = .001f;

// Complex multiplication by a unit vector rotates without changing length.
using Point = std::complex<double>;

struct Constraint {
	Point source, target;
};

struct RigidFit {
	Point source_center, target_center;
	Point rotation = 1;

	Point Map(Point p) const { return target_center + rotation * (p - source_center); }
};

// Moving least squares: fit a rotation about the weighted centroids. Evaluate
// distances in canvas pixels so a non-square or rotated layer bends uniformly.
RigidFit Fit(std::vector<Constraint> const& constraints, std::optional<Point> at = {}) {
	RigidFit fit;
	std::array<double, max_pins> weights;
	double sum = 0;
	for (size_t i = 0; i < constraints.size(); ++i) {
		auto const& pin = constraints[i];
		double distance_squared = at ? std::norm(*at - pin.source) : 1;
		if (distance_squared == 0) return {pin.source, pin.target};
		double weight = 1 / distance_squared;
		weights[i] = weight;
		sum += weight;
		fit.source_center += pin.source * weight;
		fit.target_center += pin.target * weight;
	}
	fit.source_center /= sum;
	fit.target_center /= sum;
	Point covariance;
	for (size_t i = 0; i < constraints.size(); ++i) {
		auto const& pin = constraints[i];
		covariance += weights[i] * std::conj(pin.source - fit.source_center) * (pin.target - fit.target_center);
	}
	double magnitude = std::abs(covariance);
	if (magnitude > 0) fit.rotation = covariance / magnitude;
	return fit;
}

// Put each pin on a spline knot wherever spacing permits. Keep existing warp
// knots, prioritising the most widely separated ones if the mesh is full.
std::vector<float> PinAxis(std::vector<float> const& existing, std::vector<TransformPin> const& pins,
	float PointF::*coordinate) {
	std::vector<float> axis{0, 1};
	axis.reserve(max_knots);
	for (auto const& pin : pins) {
		float t = pin.uv.*coordinate;
		if (t == 0) continue;
		auto next = std::lower_bound(axis.begin(), axis.end(), t);
		if (t - next[-1] >= min_interval && *next - t >= min_interval) axis.insert(next, t);
	}
	while (axis.size() < max_knots) {
		float spacing = 0, knot = 0;
		for (float t : existing) {
			if (!(t > 0 && t < 1)) continue;
			auto next = std::lower_bound(axis.begin(), axis.end(), t);
			float gap = std::min(t - next[-1], *next - t);
			if (gap > spacing) {
				spacing = gap;
				knot = t;
			}
		}
		if (spacing < min_interval) {
			// Cover the rest of the surface even if all pins occupy one corner.
			float widest = .125f;
			knot = 0;
			for (size_t i = 1; i < axis.size(); ++i) {
				float span = axis[i] - axis[i - 1];
				if (span > widest) {
					widest = span;
					knot = (axis[i - 1] + axis[i]) * .5f;
				}
			}
			if (!knot) break;
		}
		axis.insert(std::lower_bound(axis.begin(), axis.end(), knot), knot);
	}
	return axis;
}

PointF ToPointF(Point p) {
	return {static_cast<float>(p.real()), static_cast<float>(p.imag())};
}

// Pins on nearly coincident rows or columns must share a spline knot. Feed
// back the residual at their actual UVs instead of snapping the material point.
bool RefinePins(TransformGeometry& geometry, std::vector<TransformPin> const& pins) {
	auto nearest = [](std::vector<float> const& axis, float t) {
		auto next = std::lower_bound(axis.begin(), axis.end(), t);
		if (next != axis.begin() && t - next[-1] < *next - t) --next;
		return static_cast<size_t>(next - axis.begin());
	};
	std::array<bool, max_knots * max_knots> used{};
	for (auto const& pin : pins) {
		auto uv = pin.uv;
		auto x = nearest(geometry.grid_x, uv.x);
		auto y = nearest(geometry.grid_y, uv.y);
		size_t index = y * geometry.grid_x.size() + x;
		if (used[index]) return false;
		used[index] = true;
		if (geometry.grid_x[x] == uv.x && geometry.grid_y[y] == uv.y) continue;
		auto& node = geometry.grid[index];
		for (int i = 0; i < 3; ++i) {
			auto p = MapTransformPoint(geometry, uv.x, uv.y);
			float dx = pin.position.x - p.x, dy = pin.position.y - p.y;
			if (std::abs(dx) < .0001f && std::abs(dy) < .0001f) break;
			node.x += dx;
			node.y += dy;
			if (!IsValidTransform(geometry)) return false;
		}
	}
	return true;
}

} // namespace

std::optional<TransformGeometry> PinTransform(TransformGeometry const& base, std::vector<TransformPin> const& pins) {
	if (pins.size() > max_pins || !IsValidTransform(base)) return std::nullopt;
	if (pins.empty()) return base;
	std::vector<Constraint> constraints;
	constraints.reserve(pins.size());
	for (auto const& pin : pins) {
		auto uv = pin.uv;
		if (!(uv.x >= 0 && uv.x <= 1 && uv.y >= 0 && uv.y <= 1)) return std::nullopt;
		if (!(std::abs(pin.position.x) <= 1e6f && std::abs(pin.position.y) <= 1e6f)) return std::nullopt;
		auto source = MapTransformPoint(base, uv.x, uv.y);
		Constraint current{{source.x, source.y}, {pin.position.x, pin.position.y}};
		for (auto const& prior : constraints)
			if (current.source == prior.source || current.target == prior.target) return std::nullopt;
		constraints.push_back(current);
	}
	if (std::all_of(constraints.begin(), constraints.end(), [](Constraint const& pin) {
		return pin.source == pin.target;
	})) return base;

	// Carry the common rotation and translation in the base projection. This
	// keeps a single-pin move exact and skips the curved rasterizer entirely
	// when all pins agree on the same rigid motion.
	auto global = Fit(constraints);
	bool rigid = std::all_of(constraints.begin(), constraints.end(), [&](Constraint const& pin) {
		return std::norm(global.Map(pin.source) - pin.target) < 1e-8;
	});
	TransformGeometry result = base;
	if (!rigid) {
		auto x = PinAxis(base.grid_x, pins, &PointF::x);
		auto y = PinAxis(base.grid_y, pins, &PointF::y);
		if (!SetTransformGrid(result, std::move(x), std::move(y))) return std::nullopt;
	}
	for (auto& p : result.corners) p = ToPointF(global.Map({p.x, p.y}));
	for (auto& p : result.grid) {
		Point source{p.x, p.y};
		auto local = rigid ? global : Fit(constraints, source);
		p = ToPointF(local.Map(source));
	}
	if (!IsValidTransform(result)) return std::nullopt;
	if (!rigid && !RefinePins(result, pins)) return std::nullopt;
	return result;
}

} // namespace image_editor
