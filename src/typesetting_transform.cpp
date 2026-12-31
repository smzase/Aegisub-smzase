// Copyright (c) 2026, Muteki Aegisub
// Copyright (c) 2026, Aegisub contributors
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
//
// Quad projection and patch weights adapted from croni1012/Aegisub (6663f3d).

#include "typesetting_transform.h"
#include <algorithm>
#include <numbers>

namespace typesetting {
namespace {
	constexpr float radians = std::numbers::pi_v<float> / 180;
	Vector2D slopes(Vector2D angles) {
		return {std::tan(angles.X() * radians), std::tan(angles.Y() * radians)};
	}
	Vector2D unskew(Vector2D p, Vector2D k) {
		return (p - Vector2D(p.Y(), p.X()) * k) / (1 - k.X() * k.Y());
	}
	std::array<float, 4> basis(float t) {
		auto u = 1 - t;
		return {u*u*u, 3*t*u*u, 3*t*t*u, t*t*t};
	}

	template<typename F> void linear(Transform& state, Vector2D pivot, F map) {
		for (auto& p : state.corners) p = pivot + map(p - pivot);
		for (auto& d : state.offsets) d = map(d);
		if (state.custom_pivot) state.custom_pivot = pivot + map(state.custom_pivot - pivot);
	}
}

Vector2D RotatePoint(Vector2D p, float degrees) {
	// Keep right-angle menu actions exact even for a large canvas.
	degrees = std::remainder(degrees, 360.f);
	if (degrees == 0) return p;
	if (degrees == 90) return p.Perpendicular();
	if (degrees == -90) return -p.Perpendicular();
	if (std::abs(degrees) == 180) return -p;
	float a = degrees * radians;
	return p * std::cos(a) + p.Perpendicular() * std::sin(a);
}

Vector2D Project(Quad const& q, Vector2D uv) {
	auto a = q[1] - q[2], b = q[3] - q[2];
	auto diff = (q[0] - q[1]) + (q[2] - q[3]);
	float det = a.Cross(b);
	if (std::abs(det) < 1e-7f) return {};
	float g = diff.Cross(b) / det, h = a.Cross(diff) / det;
	float w = 1 + g * uv.X() + h * uv.Y();
	if (w <= 1e-6f) return {};
	return q[0] + ((q[1] - q[0]) * ((1 + g) * uv.X()) +
	               (q[3] - q[0]) * ((1 + h) * uv.Y())) / w;
}

Transform::Transform() { offsets.fill({0, 0}); }

bool Transform::Valid() const {
	auto bounded = [](Vector2D p) { return p && std::abs(p.X()) < 1e7f && std::abs(p.Y()) < 1e7f; };
	if (!bounded(scale) || !bounded(skew) || !std::isfinite(angle) ||
	    (custom_pivot && !bounded(custom_pivot)) ||
	    !std::all_of(corners.begin(), corners.end(), bounded) ||
	    !std::all_of(offsets.begin(), offsets.end(), bounded)) return false;
	float previous = 0;
	for (int i = 0; i < 4; ++i) {
		auto a = corners[(i + 1) % 4] - corners[i];
		auto b = corners[(i + 2) % 4] - corners[(i + 1) % 4];
		float turn = a.Cross(b);
		if (!std::isfinite(turn) || std::abs(turn) < .01f || turn * previous < 0) return false;
		previous = turn;
	}
	return true;
}

Vector2D Transform::At(Vector2D uv) const {
	auto p = Project(corners, uv);
	if (!warped || !p) return p;
	auto x = basis(std::clamp(uv.X(), 0.f, 1.f)), y = basis(std::clamp(uv.Y(), 0.f, 1.f));
	for (int i = 0; i < 16; ++i) p = p + offsets[i] * (x[i % 4] * y[i / 4]);
	return p;
}

void Transform::Translate(Vector2D delta) {
	for (auto& p : corners) p = p + delta;
	if (custom_pivot) custom_pivot = custom_pivot + delta;
}

void Transform::Rotate(Vector2D pivot, float degrees) {
	linear(*this, pivot, [&](Vector2D p) { return RotatePoint(p, degrees); });
	angle = std::remainder(angle + degrees, 360.f);
}

void Transform::Resize(Vector2D pivot, Vector2D factors) {
	linear(*this, pivot, [&](Vector2D p) { return RotatePoint(RotatePoint(p, -angle) * factors, angle); });
	scale = scale * factors;
}

void Transform::Skew(Vector2D pivot, Vector2D degrees) {
	// Replace the previous pair of shears instead of compounding rounded angles.
	auto a = slopes(skew), b = slopes(degrees);
	if (std::abs(1 - a.X()*a.Y()) < 1e-5f || std::abs(1 - b.X()*b.Y()) < 1e-5f) return;
	linear(*this, pivot, [&](Vector2D p) {
		p = unskew(RotatePoint(p, -angle), a);
		return RotatePoint(p + Vector2D(p.Y(), p.X()) * b, angle);
	});
	skew = degrees;
}

void Transform::DragSkew(Vector2D pivot, Vector2D edge, Vector2D delta, bool horizontal) {
	// The displacement is measured along the rotated box axes, but the lever
	// arm is the distance to the pivot *before* either shear was applied.
	auto k = slopes(skew);
	auto arm = unskew(RotatePoint(edge - pivot, -angle), k);
	auto d = RotatePoint(delta, -angle);
	if (horizontal && std::abs(arm.Y()) > .01f && d.X() != 0)
		Skew(pivot, {std::atan(k.X() + d.X()/arm.Y()) / radians, skew});
	if (!horizontal && std::abs(arm.X()) > .01f && d.Y() != 0)
		Skew(pivot, {skew, std::atan(k.Y() + d.Y()/arm.X()) / radians});
}

void Transform::Warp(Vector2D uv, Vector2D delta) {
	// Least-norm control displacement that places the grabbed point under the
	// pointer, keeping untouched boundaries pinned for interior drags.
	auto x = basis(uv.X()), y = basis(uv.Y());
	float w[16], norm = 0;
	for (int i = 0; i < 16; ++i) {
		w[i] = x[i % 4] * y[i / 4];
		if (i == 0 || i == 3 || i == 12 || i == 15 ||
		    ((i % 4 == 0 || i % 4 == 3) && uv.X() > .1f && uv.X() < .9f) ||
		    ((i < 4 || i >= 12) && uv.Y() > .1f && uv.Y() < .9f)) w[i] = 0;
		norm += w[i] * w[i];
	}
	if (norm < 1e-5f) return;
	for (int i = 0; i < 16; ++i) offsets[i] = offsets[i] + delta * (w[i] / norm);
	warped = true;
}
}
