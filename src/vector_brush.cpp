// Copyright (c) 2026, Aegisub contributors
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.

#include "vector_brush.h"

#include <boost/polygon/polygon.hpp>
#include <algorithm>
#include <cmath>
#include <numbers>

namespace {
	namespace bp = boost::polygon;
	using Point = bp::point_data<int>;
	using Region = bp::polygon_set_data<int>;
	using Polygon = bp::polygon_data<int>;
	constexpr float units = 64.f;

	// A disconnected contour must keep its original Bézier controls. Include
	// overlapping contours together, since a hole and its surrounding outline
	// must participate in the same non-zero winding computation.
	struct Bounds {
		Vector2D lo, hi;
		void add(Vector2D p) {
			lo = lo.Min(p);
			hi = hi.Max(p);
		}
		bool overlaps(Bounds const& b) const {
			return lo.X() <= b.hi.X() && hi.X() >= b.lo.X() && lo.Y() <= b.hi.Y() && hi.Y() >= b.lo.Y();
		}
	};

	void partition(Spline& source, Bounds area, Spline& touched, Spline& untouched) {
		struct Contour {
			size_t start;
			Bounds bounds;
			bool included = false;
		};
		std::vector<Contour> contours;
		for (size_t i = 0; i < source.size(); ++i) {
			auto& curve = source[i];
			if (curve.type == SplineCurve::POINT || contours.empty())
				contours.push_back({i, {curve.p1, curve.p1}});
			auto& bounds = contours.back().bounds;
			bounds.add(curve.EndPoint());
			if (curve.type == SplineCurve::BICUBIC) {
				bounds.add(curve.p2);
				bounds.add(curve.p3);
			}
		}
		bool changed;
		do {
			changed = false;
			for (auto& contour : contours) {
				if (contour.included || !contour.bounds.overlaps(area)) continue;
				area.add(contour.bounds.lo);
				area.add(contour.bounds.hi);
				contour.included = changed = true;
			}
		} while (changed);
		for (size_t i = 0; i < contours.size(); ++i) {
			auto& dest = contours[i].included ? touched : untouched;
			auto end = i + 1 < contours.size() ? contours[i + 1].start : source.size();
			dest.insert(dest.end(), source.begin() + contours[i].start, source.begin() + end);
		}
	}

	Point quantize(Vector2D p) {
		return {int(std::round(p.X() * units)), int(std::round(p.Y() * units))};
	}

	// A disk at every sample and a strip joining each pair form a continuous
	// stroke even when pointer events are sparse. Boolean once per mouse-up.
	Region stroke_region(std::vector<Vector2D> const& points, float radius) {
		Region stroke;
		std::vector<Point> ring;
		int steps = std::clamp(int(std::ceil(6 * std::sqrt(radius))), 12, 80);
		auto previous = points.front();
		for (auto p : points) {
			ring.clear();
			for (int i = 0; i < steps; ++i)
				ring.push_back(quantize(p + Vector2D::FromAngle(2 * std::numbers::pi_v<float> * i / steps) * radius));
			stroke.insert(Polygon(ring.begin(), ring.end()));
			if (p != previous) {
				auto offset = (p - previous).Perpendicular().Unit() * radius;
				ring = {quantize(previous + offset), quantize(previous - offset), quantize(p - offset), quantize(p + offset)};
				stroke.insert(Polygon(ring.begin(), ring.end()));
			}
			previous = p;
		}
		return stroke;
	}
}

bool PaintVectorStroke(Spline& spline, std::vector<Vector2D> const& points, float radius, bool erase) {
	using namespace boost::polygon::operators;
	if (points.empty() || radius <= 0 || (erase && spline.empty())) return false;
	Bounds area{points.front(), points.front()};
	for (auto p : points) {
		if (!(std::abs(p.X()) < 1e7f && std::abs(p.Y()) < 1e7f)) return false;
		area.add(p);
	}
	Spline touched, untouched;
	partition(spline, {area.lo - radius, area.hi + radius}, touched, untouched);
	if (erase && touched.empty()) return false;
	std::vector<int> starts, counts;
	auto flat = touched.GetPointList(starts, counts);
	Region positive, negative;
	for (size_t i = 0; i < starts.size(); ++i) {
		std::vector<Point> ring;
		for (int j = starts[i]; j < starts[i] + counts[i]; ++j) {
			float x = flat[2*j], y = flat[2*j+1];
			if (!(std::abs(x) < 1e7f && std::abs(y) < 1e7f)) return false;
			ring.push_back(quantize({x, y}));
		}
		// ASS uses non-zero winding: union the positive and negative winding
		// regions, not an XOR (which would punch holes in overlapping solids).
		positive.insert_vertex_sequence(ring.begin(), ring.end(), bp::COUNTERCLOCKWISE, false);
		negative.insert_vertex_sequence(ring.begin(), ring.end(), bp::CLOCKWISE, false);
	}
	positive.clean();
	negative.clean();
	Region original = positive | negative;
	auto stroke = stroke_region(points, radius);
	Region result = original;
	if (erase) result -= stroke;
	else result |= stroke;
	if (result == original) return false;
	bp::simplify(result, units * .15f);
	std::vector<bp::polygon_with_holes_data<int>> polygons;
	result.get(polygons);
	spline.clear();
	spline.insert(spline.end(), untouched.begin(), untouched.end());
	auto append = [&](auto const& ring) {
		auto begin = ring.begin();
		for (auto it = begin; it != ring.end(); ++it) {
			Vector2D p(it->x() / units, it->y() / units);
			if (it == begin) spline.emplace_back(p);
			else if (*it != *begin) spline.emplace_back(spline.back().EndPoint(), p);
		}
	};
	for (auto const& polygon : polygons) {
		append(polygon);
		for (auto hole = polygon.begin_holes(); hole != polygon.end_holes(); ++hole) append(*hole);
	}
	return true;
}
