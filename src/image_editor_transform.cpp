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

#include "image_editor_transform.h"

#include "typesetting_transform.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <future>
#include <numbers>
#include <thread>

namespace image_editor {
namespace {

constexpr int max_cells = 16;
constexpr int max_side = 16384;
constexpr int max_area = 8192 * 8192;
constexpr float min_interval = .001f;

bool ValidSize(int width, int height) {
	return width > 0 && height > 0 && width <= max_side && height <= max_side && width * height <= max_area;
}

bool ValidAxis(std::vector<float> const& axis) {
	if (axis.size() < 2 || axis.size() > max_cells + 1 || axis.front() != 0 || axis.back() != 1)
		return false;
	for (size_t i = 1; i < axis.size(); ++i)
		if (!(axis[i] - axis[i - 1] >= min_interval)) return false;
	return true;
}

typesetting::Quad QuadOf(TransformGeometry const& geometry) {
	typesetting::Quad quad;
	for (size_t i = 0; i < quad.size(); ++i)
		quad[i] = {geometry.corners[i].x, geometry.corners[i].y};
	return quad;
}

Vector2D Project(typesetting::Quad const& quad, float u, float v) {
	// The projective divide can shift an exact integer corner by an ulp,
	// unnecessarily growing floor/ceil raster bounds by a whole pixel.
	if ((u == 0 || u == 1) && (v == 0 || v == 1)) {
		if (v == 0) return quad[u == 0 ? 0 : 1];
		return quad[u == 0 ? 3 : 2];
	}
	return typesetting::Project(quad, {u, v});
}

// Natural cubic splines interpolate control points even on nonuniform grids.
// Splitting a curve at a point on it leaves the old curve intact. Solve the
// tridiagonal system once for each row or column, including mixed derivatives.
void Curvature(std::vector<float> const& knots, Vector2D const *points, size_t stride,
	Vector2D *out, uint8_t const *sharp) {
	std::array<float, max_cells + 1> upper{};
	size_t last = knots.size() - 1;
	out[0] = out[last * stride] = {0, 0};
	for (size_t i = 1; i < last; ++i) {
		if (sharp && sharp[i * stride]) {
			// Treat this point as an independent endpoint of both adjacent splines.
			out[i * stride] = {0, 0};
			continue;
		}
		float left = knots[i] - knots[i - 1];
		float right = knots[i + 1] - knots[i];
		auto current = points[i * stride];
		auto slope_left = (current - points[(i - 1) * stride]) / left;
		auto slope_right = (points[(i + 1) * stride] - current) / right;
		float pivot = 2 * (left + right) - left * upper[i - 1];
		upper[i] = right / pivot;
		out[i * stride] = ((slope_right - slope_left) * 6 - out[(i - 1) * stride] * left) / pivot;
	}
	for (size_t i = last - 1; i > 0; --i)
		out[i * stride] = out[i * stride] - out[(i + 1) * stride] * upper[i];
}

struct SplineInterval {
	size_t index;
	float left, right, curve_left, curve_right;

	SplineInterval(std::vector<float> const& axis, float value) {
		auto next = std::upper_bound(axis.begin() + 1, axis.end() - 1, value);
		index = next - axis.begin() - 1;
		float span = axis[index + 1] - axis[index];
		right = (value - axis[index]) / span;
		left = 1 - right;
		curve_left = (left * left - 1) * left * span * span / 6;
		curve_right = (right * right - 1) * right * span * span / 6;
	}

	Vector2D Evaluate(Vector2D a, Vector2D b, Vector2D da, Vector2D db) const {
		return a * left + b * right + da * curve_left + db * curve_right;
	}
};

// Keep the perspective component separate from the displacement field so
// toggling Warp on a trapezoid doesn't change the interior texture mapping.
struct Surface {
	TransformGeometry const& geometry;
	typesetting::Quad quad;
	std::vector<Vector2D> offset, dxx, dyy, dxxyy;
	float max_offset = 0;

	explicit Surface(TransformGeometry const& g) : geometry(g), quad(QuadOf(g)) {
		if (g.grid.empty()) return;
		offset.reserve(g.grid.size());
		for (auto v : g.grid_y) {
			for (auto u : g.grid_x) {
				auto p = g.grid[offset.size()];
				auto delta = Vector2D(p.x, p.y) - Project(quad, u, v);
				offset.push_back(delta);
				max_offset = std::max(max_offset, delta.Len());
			}
		}
		if (max_offset == 0) return;
		dxx.resize(offset.size());
		dyy.resize(offset.size());
		dxxyy.resize(offset.size());
		size_t stride = g.grid_x.size();
		auto sharp = [&](size_t i) { return g.sharp.empty() ? nullptr : &g.sharp[i]; };
		for (size_t i = 0; i < offset.size(); i += stride)
			Curvature(g.grid_x, &offset[i], 1, &dxx[i], sharp(i));
		for (size_t i = 0; i < stride; ++i) {
			Curvature(g.grid_y, &offset[i], stride, &dyy[i], sharp(i));
			Curvature(g.grid_y, &dxx[i], stride, &dxxyy[i], sharp(i));
		}
	}

	Vector2D At(float u, float v) const {
		auto base = Project(quad, u, v);
		if (max_offset == 0) return base;
		SplineInterval x(geometry.grid_x, u), y(geometry.grid_y, v);
		size_t stride = geometry.grid_x.size();
		size_t a = y.index * stride + x.index;
		size_t b = a + stride;
		return base + y.Evaluate(
			x.Evaluate(offset[a], offset[a + 1], dxx[a], dxx[a + 1]),
			x.Evaluate(offset[b], offset[b + 1], dxx[b], dxx[b + 1]),
			x.Evaluate(dyy[a], dyy[a + 1], dxxyy[a], dxxyy[a + 1]),
			x.Evaluate(dyy[b], dyy[b + 1], dxxyy[b], dxxyy[b + 1]));
	}
};

} // namespace

bool SetTransformGrid(TransformGeometry& geometry, std::vector<float> x, std::vector<float> y) {
	if (!IsValidTransform(geometry) || !ValidAxis(x) || !ValidAxis(y)) return false;
	Surface original(geometry);
	auto const& g = geometry;
	std::vector<PointF> points;
	points.reserve(x.size() * y.size());
	std::vector<uint8_t> sharp(x.size() * y.size());
	for (float v : y) {
		for (float u : x) {
			if (!g.grid.empty() && !g.sharp.empty()) {
				auto xi = std::find(g.grid_x.begin(), g.grid_x.end(), u);
				auto yi = std::find(g.grid_y.begin(), g.grid_y.end(), v);
				if (xi != g.grid_x.end() && yi != g.grid_y.end())
					sharp[points.size()] = g.sharp[(yi - g.grid_y.begin()) * g.grid_x.size() + (xi - g.grid_x.begin())];
			}
			auto p = original.At(u, v);
			points.push_back({p.X(), p.Y()});
		}
	}
	TransformGeometry updated{g.corners, std::move(x), std::move(y), std::move(points), std::move(sharp)};
	if (!IsValidTransform(updated)) return false;
	geometry = std::move(updated);
	return true;
}

namespace {

struct Vertex {
	double x, y;
	// Interpolate homogeneous texture coordinates across screen-space spans.
	double u, v, w;
};

struct Mesh {
	std::vector<Vertex> vertices;
	size_t columns;

	explicit Mesh(Surface const& surface) {
		// One quad is exact for all perspective and affine transforms. A curved
		// mesh uses more subdivisions for larger displacements, sharing vertices
		// across all internal edges so adjacent regions never leave cracks.
		auto subdivide = [&](std::vector<float> const& knots) {
			if (surface.max_offset == 0) return std::vector<float>{0, 1};
			int divisions = std::clamp(static_cast<int>(std::ceil(std::sqrt(surface.max_offset * 8))),
				4, 192 / (static_cast<int>(knots.size()) - 1));
			std::vector<float> samples;
			for (size_t i = 1; i < knots.size(); ++i) {
				for (int j = 0; j < divisions; ++j)
					samples.push_back(std::lerp(knots[i - 1], knots[i], static_cast<float>(j) / divisions));
			}
			samples.push_back(1);
			return samples;
		};
		auto xs = subdivide(surface.geometry.grid_x);
		auto ys = subdivide(surface.geometry.grid_y);
		columns = xs.size();
		vertices.reserve(columns * ys.size());

		// Same projective denominator as typesetting::Project. Carry its inverse
		// at the vertices to undo foreshortening when sampling the source image.
		auto const& q = surface.quad;
		auto a = q[1] - q[2], b = q[3] - q[2];
		auto diff = (q[0] - q[1]) + (q[2] - q[3]);
		float g = diff.Cross(b) / a.Cross(b);
		float h = a.Cross(diff) / a.Cross(b);
		for (float v : ys) {
			for (float u : xs) {
				auto p = surface.At(u, v);
				double w = 1.0 / (1 + g * u + h * v);
				vertices.push_back({p.X(), p.Y(), u * w, v * w, w});
			}
		}
	}

	template<typename Visit>
	void Triangles(Visit visit) const {
		for (size_t row = columns; row < vertices.size(); row += columns) {
			for (size_t i = row + 1; i < row + columns; ++i) {
				visit(vertices[i - columns - 1], vertices[i - columns], vertices[i]);
				visit(vertices[i - columns - 1], vertices[i], vertices[i - 1]);
			}
		}
	}
};

double Area(Vertex const& a, Vertex const& b, double x, double y) {
	return (b.x - a.x) * (y - a.y) - (b.y - a.y) * (x - a.x);
}

std::optional<RectI> Bounds(Mesh const& mesh) {
	double left = 1e6, top = 1e6, right = -1e6, bottom = -1e6;
	for (auto const& p : mesh.vertices) {
		if (!(std::abs(p.x) <= 1e6 && std::abs(p.y) <= 1e6 && std::isfinite(p.w) && p.w > 0))
			return std::nullopt;
		left = std::min(left, p.x);
		top = std::min(top, p.y);
		right = std::max(right, p.x);
		bottom = std::max(bottom, p.y);
	}
	int x = static_cast<int>(std::floor(left));
	int y = static_cast<int>(std::floor(top));
	int w = static_cast<int>(std::ceil(right)) - x;
	int h = static_cast<int>(std::ceil(bottom)) - y;
	if (!ValidSize(w, h)) return std::nullopt;
	return RectI{x, y, w, h};
}

uint8_t ToByte(float value) {
	return static_cast<uint8_t>(std::clamp(value + .5f, 0.f, 255.f));
}

// Catmull-Rom reconstruction, using the same kernel as ResampleRGBA.
std::array<float, 4> Cubic(float t) {
	float u = 1 - t;
	return {-.5f * t * u * u, 1 - t * t * (2.5f - 1.5f * t),
		1 - u * u * (2.5f - 1.5f * u), -.5f * u * t * t};
}

struct RasterView {
	int width, height;
	std::span<uint8_t const> rgba, mask;
	bool has_mask, mask_enabled;
};

struct Sampler {
	RasterView src;
	TransformedPixels& dst;
	ResampleMethod method;

	void Copy(int x, int y, size_t index) const {
		size_t pos = static_cast<size_t>(y) * src.width + x;
		std::memcpy(&dst.rgba[index * 4], &src.rgba[pos * 4], 4);
		if (src.has_mask) dst.mask[index] = src.mask[pos];
	}

	template<size_t N>
	void Filter(int x, int y, std::array<float, N> const& wx, std::array<float, N> const& wy, size_t index) const {
		float r = 0, g = 0, b = 0, alpha = 0, mask = 0;
		for (size_t j = 0; j < N; ++j) {
			int sy = std::clamp(y + static_cast<int>(j), 0, src.height - 1);
			for (size_t i = 0; i < N; ++i) {
				int sx = std::clamp(x + static_cast<int>(i), 0, src.width - 1);
				size_t pos = static_cast<size_t>(sy) * src.width + sx;
				auto const *p = &src.rgba[pos * 4];
				float weight = wx[i] * wy[j];
				float contribution = weight * p[3];
				r += contribution * p[0];
				g += contribution * p[1];
				b += contribution * p[2];
				alpha += contribution;
				if (src.has_mask) mask += weight * src.mask[pos];
			}
		}
		auto *out = &dst.rgba[index * 4];
		out[3] = ToByte(alpha);
		if (out[3]) {
			float inv = 1 / alpha;
			out[0] = ToByte(r * inv);
			out[1] = ToByte(g * inv);
			out[2] = ToByte(b * inv);
		}
		if (src.has_mask) dst.mask[index] = ToByte(mask);
	}

	void Sample(double u, double v, size_t index) const {
		float x = std::clamp(static_cast<float>(u) - .5f, 0.f, static_cast<float>(src.width - 1));
		float y = std::clamp(static_cast<float>(v) - .5f, 0.f, static_cast<float>(src.height - 1));
		int ix = static_cast<int>(x), iy = static_cast<int>(y);
		float tx = x - ix, ty = y - iy;
		if (method == ResampleMethod::Nearest || (tx == 0 && ty == 0))
			Copy(ix + (tx >= .5f), iy + (ty >= .5f), index);
		else if (method == ResampleMethod::Bilinear)
			Filter<2>(ix, iy, {1 - tx, tx}, {1 - ty, ty}, index);
		else
			Filter<4>(ix - 1, iy - 1, Cubic(tx), Cubic(ty), index);
	}
};

// Half-open spans and a consistent edge ordering ensure that two neighbouring
// cells agree exactly on pixel ownership, even when the image has been flipped.
int SpanStart(double coordinate, int limit) {
	return std::clamp(static_cast<int>(std::ceil(coordinate - .5)), 0, limit);
}

Vertex Edge(Vertex const& a, Vertex const& b, double y) {
	double f = (y - a.y) / (b.y - a.y);
	return {a.x + f * (b.x - a.x), y, a.u + f * (b.u - a.u),
		a.v + f * (b.v - a.v), a.w + f * (b.w - a.w)};
}

void Rasterize(Sampler const& sampler, Vertex a, Vertex b, Vertex c, int first_row, int last_row) {
	if (a.y > b.y) std::swap(a, b);
	if (b.y > c.y) std::swap(b, c);
	if (a.y > b.y) std::swap(a, b);
	if (c.y <= first_row || a.y >= last_row) return;
	int start = std::max(first_row, SpanStart(a.y, last_row));
	int end = SpanStart(c.y, last_row);
	for (int y = start; y < end; ++y) {
		double centre = y + .5;
		auto left = Edge(a, c, centre);
		auto right = centre < b.y ? Edge(a, b, centre) : Edge(b, c, centre);
		if (right.x < left.x) std::swap(left, right);
		int first = SpanStart(left.x, sampler.dst.width);
		int last = SpanStart(right.x, sampler.dst.width);
		if (first >= last) continue;
		double length = right.x - left.x;
		double du = (right.u - left.u) / length;
		double dv = (right.v - left.v) / length;
		double dw = (right.w - left.w) / length;
		size_t index = static_cast<size_t>(y) * sampler.dst.width + first;
		for (int x = first; x < last; ++x, ++index) {
			double dx = x + .5 - left.x;
			double inv = 1 / (left.w + dx * dw);
			sampler.Sample((left.u + dx * du) * inv, (left.v + dx * dv) * inv, index);
		}
	}
}

// Filter only the outside contour. Antialiasing individual triangles would
// leave seams in an opaque image at every internal subdivision.
void SmoothEdge(Sampler const& sampler, Vertex a, Vertex b, bool clockwise) {
	if ((a.x == b.x && a.x == std::floor(a.x)) || (a.y == b.y && a.y == std::floor(a.y))) return;
	auto& dst = sampler.dst;
	double dx = b.x - a.x, dy = b.y - a.y;
	double length_squared = dx * dx + dy * dy;
	if (length_squared < 1e-10) return;
	double sign = (clockwise ? 1. : -1.) / std::sqrt(length_squared);
	int top = std::max(0, static_cast<int>(std::floor(std::min(a.y, b.y))));
	int bottom = std::min(dst.height, static_cast<int>(std::ceil(std::max(a.y, b.y))));
	for (int y = top; y < bottom; ++y) {
		double start = dy == 0 ? 0 : std::clamp((y - a.y) / dy, 0., 1.);
		double end = dy == 0 ? 1 : std::clamp((y + 1 - a.y) / dy, 0., 1.);
		double x0 = a.x + start * dx, x1 = a.x + end * dx;
		int left = std::max(0, static_cast<int>(std::floor(std::min(x0, x1))));
		int right = std::min(dst.width, static_cast<int>(std::ceil(std::max(x0, x1))));
		for (int x = left; x < right; ++x) {
			double distance = sign * Area(a, b, x + .5, y + .5);
			if (distance >= .5 || distance <= -.5) continue;
			size_t index = static_cast<size_t>(y) * dst.width + x;
			if (distance <= 0) {
				double t = std::clamp(((x + .5 - a.x) * dx + (y + .5 - a.y) * dy) / length_squared, 0., 1.);
				double w = std::lerp(a.w, b.w, t);
				sampler.Sample(std::lerp(a.u, b.u, t) / w, std::lerp(a.v, b.v, t) / w, index);
			}
			float coverage = static_cast<float>(distance + .5);
			auto& alpha = dst.rgba[index * 4 + 3];
			alpha = ToByte(alpha * coverage);
			if (sampler.src.has_mask && !sampler.src.mask_enabled)
				dst.mask[index] = ToByte(dst.mask[index] * coverage);
		}
	}
}

void RenderMesh(Sampler const& sampler, Mesh const& mesh) {
	// Disjoint scanline bands can be reconstructed independently. Group tiny
	// preview spans together to avoid task overhead during mouse movement.
	int width = sampler.dst.width, height = sampler.dst.height;
	int work_per_band = sampler.method == ResampleMethod::Nearest ? 512 * 512 : 256 * 256;
	int bands = std::clamp(width * height / work_per_band, 1, 8);
	if (bands > 1)
		bands = std::min(bands, std::max(1, static_cast<int>(std::thread::hardware_concurrency())));
	auto render = [&](int band) {
		int first = band * height / bands;
		int last = (band + 1) * height / bands;
		mesh.Triangles([&](Vertex const& a, Vertex const& b, Vertex const& c) {
			Rasterize(sampler, a, b, c, first, last);
		});
	};
	std::vector<std::future<void>> tasks;
	for (int i = 1; i < bands; ++i) tasks.push_back(std::async(render, i));
	render(0);
	for (auto& task : tasks) task.get();
	if (sampler.method == ResampleMethod::Nearest) return;
	auto const& vertices = mesh.vertices;
	size_t stride = mesh.columns, last = vertices.size() - stride;
	bool clockwise = Area(vertices[0], vertices[1], vertices[stride].x, vertices[stride].y) > 0;
	for (size_t i = 1; i < stride; ++i) {
		SmoothEdge(sampler, vertices[i - 1], vertices[i], clockwise);
		SmoothEdge(sampler, vertices[last + i], vertices[last + i - 1], clockwise);
	}
	for (size_t i = stride; i <= last; i += stride) {
		SmoothEdge(sampler, vertices[i], vertices[i - stride], clockwise);
		SmoothEdge(sampler, vertices[i - 1], vertices[i + stride - 1], clockwise);
	}
}

} // namespace

// Sample only the visible frame region. A panorama placed in a narrow frame
// can have an enormous scaled extent, even though its source is small.
std::vector<uint8_t> RenderOrientedFrame(FrameContent const& frame, RectI image, int width, int height, ResampleMethod method) {
	if (image.Empty() || !frame.source || frame.source->size() != size_t(frame.source_width) * frame.source_height * 4) return {};
	TransformedPixels out;
	out.width = width;
	out.height = height;
	out.rgba.resize(size_t(width) * height * 4);
	Sampler sampler{{frame.source_width, frame.source_height, *frame.source, {}, false, false}, out, method};
	double radians = frame.rotation * std::numbers::pi / 18000;
	double c = std::cos(radians), s = std::sin(radians);
	double cx = image.x + image.w * .5 + frame.offset_x, cy = image.y + image.h * .5 + frame.offset_y;
	double sx = double(frame.source_width) / image.w, sy = double(frame.source_height) / image.h;
	for (int y = 0; y < height; ++y) {
		for (int x = 0; x < width; ++x) {
			double dx = x + .5 - cx, dy = y + .5 - cy;
			double u = dx * c + dy * s, v = dy * c - dx * s;
			double edge = std::min(image.w * .5 - std::abs(u), image.h * .5 - std::abs(v));
			if (edge <= -.5 || (method == ResampleMethod::Nearest && edge < 0)) continue;
			size_t index = size_t(y) * width + x;
			sampler.Sample((image.w * .5 + (frame.flip_horizontal ? -u : u)) * sx,
				(image.h * .5 + (frame.flip_vertical ? -v : v)) * sy, index);
			if (edge < .5 && method != ResampleMethod::Nearest) {
				auto& alpha = out.rgba[index * 4 + 3];
				alpha = ToByte(float(alpha * (edge + .5)));
			}
		}
	}
	return std::move(out.rgba);
}

CanvasRotation::CanvasRotation(int w, int h, double radians, bool expand)
: width(w), height(h), cx(w * .5), cy(h * .5), c(std::cos(radians)), s(std::sin(radians)) {
	if (std::abs(c) < 1e-12) c = 0;
	if (std::abs(s) < 1e-12) s = 0;
	if (!expand) return;
	// Account for a last-bit error at exact quarter turns before rounding out.
	width = int(std::ceil(w * std::abs(c) + h * std::abs(s) - 1e-9));
	height = int(std::ceil(h * std::abs(c) + w * std::abs(s) - 1e-9));
}

PointF CanvasRotation::Map(double x, double y) const {
	return {float(width * .5 + (x - cx) * c - (y - cy) * s), float(height * .5 + (x - cx) * s + (y - cy) * c)};
}

PointF CanvasRotation::Inverse(double x, double y) const {
	x -= width * .5;
	y -= height * .5;
	return {float(cx + x * c + y * s), float(cy - x * s + y * c)};
}

TransformGeometry CanvasRotation::Geometry(RectI rect) const {
	TransformGeometry geometry;
	geometry.corners = {Map(rect.x, rect.y), Map(rect.Right(), rect.y),
		Map(rect.Right(), rect.Bottom()), Map(rect.x, rect.Bottom())};
	return geometry;
}

bool IsValidTransform(TransformGeometry const& geometry) {
	typesetting::Transform base;
	base.corners = QuadOf(geometry);
	if (!base.Valid()) return false;
	float left = 1e6f, right = -1e6f, top = 1e6f, bottom = -1e6f;
	auto extend = [&](PointF p) {
		left = std::min(left, p.x);
		top = std::min(top, p.y);
		right = std::max(right, p.x);
		bottom = std::max(bottom, p.y);
		return std::abs(p.x) <= 1e6f && std::abs(p.y) <= 1e6f;
	};
	for (auto p : geometry.corners)
		if (!extend(p)) return false;
	if (!geometry.grid.empty()) {
		if (!ValidAxis(geometry.grid_x) || !ValidAxis(geometry.grid_y) ||
			geometry.grid.size() != geometry.grid_x.size() * geometry.grid_y.size() ||
			(!geometry.sharp.empty() && geometry.sharp.size() != geometry.grid.size())) return false;
		for (auto p : geometry.grid)
			if (!extend(p)) return false;
		auto const& q = base.corners;
		bool clockwise = (q[1] - q[0]).Cross(q[3] - q[0]) > 0;
		size_t stride = geometry.grid_x.size();
		auto point = [&](size_t index) {
			auto p = geometry.grid[index];
			return Vector2D(p.x, p.y);
		};
		for (size_t row = stride; row < geometry.grid.size(); row += stride) {
			for (size_t i = row + 1; i < row + stride; ++i) {
				typesetting::Quad cell = {point(i - stride - 1), point(i - stride), point(i), point(i - 1)};
				for (int j = 0; j < 4; ++j) {
					float turn = (cell[(j + 1) % 4] - cell[j]).Cross(cell[(j + 3) % 4] - cell[j]);
					if (turn == 0 || (turn > 0) != clockwise) return false;
				}
			}
		}
	}
	return ValidSize(static_cast<int>(std::ceil(right - left)), static_cast<int>(std::ceil(bottom - top)));
}

PointF MapTransformPoint(TransformGeometry const& geometry, float u, float v) {
	if (!IsValidTransform(geometry)) return {};
	auto p = Surface(geometry).At(u, v);
	return {p.X(), p.Y()};
}

std::optional<PointF> UnmapTransformPoint(TransformGeometry const& geometry, PointF point) {
	if (!IsValidTransform(geometry) || !std::isfinite(point.x) || !std::isfinite(point.y)) return std::nullopt;
	Surface surface(geometry);
	Mesh mesh(surface);
	std::optional<PointF> result;
	mesh.Triangles([&](Vertex const& a, Vertex const& b, Vertex const& c) {
		if (result) return;
		double det = Area(a, b, c.x, c.y);
		if (std::abs(det) < 1e-12) return;
		double wa = Area(b, c, point.x, point.y) / det;
		double wb = Area(c, a, point.x, point.y) / det;
		double wc = 1 - wa - wb;
		if (std::min({wa, wb, wc}) < -1e-5) return;
		double w = a.w * wa + b.w * wb + c.w * wc;
		if (!(w > 0)) return;
		float u = static_cast<float>((a.u * wa + b.u * wb + c.u * wc) / w);
		float v = static_cast<float>((a.v * wa + b.v * wb + c.v * wc) / w);
		result = PointF{std::clamp(u, 0.f, 1.f), std::clamp(v, 0.f, 1.f)};
	});
	return result;
}

std::vector<std::vector<PointF>> TransformGridLines(TransformGeometry const& geometry, int subdivisions) {
	if (!IsValidTransform(geometry)) return {};
	Surface surface(geometry);
	std::vector<std::vector<PointF>> lines;
	std::vector<float> edges{0, 1};
	auto const& xs = geometry.grid.empty() ? edges : geometry.grid_x;
	auto const& ys = geometry.grid.empty() ? edges : geometry.grid_y;
	auto add_line = [&](bool vertical, float position, std::vector<float> const& knots) {
		auto& line = lines.emplace_back();
		for (size_t i = 1; i < knots.size(); ++i) {
			float span = knots[i] - knots[i - 1];
			int steps = surface.max_offset == 0 ? 1 : std::max(1, static_cast<int>(std::lround(span * subdivisions)));
			for (int j = i == 1 ? 0 : 1; j <= steps; ++j) {
				float t = std::lerp(knots[i - 1], knots[i], static_cast<float>(j) / steps);
				auto p = vertical ? surface.At(position, t) : surface.At(t, position);
				line.push_back({p.X(), p.Y()});
			}
		}
	};
	subdivisions = std::clamp(subdivisions, 1, 512);
	for (float u : xs) add_line(true, u, ys);
	for (float v : ys) add_line(false, v, xs);
	return lines;
}

void InitTransformGrid(TransformGeometry& geometry, int cols, int rows) {
	if (!IsValidTransform(geometry)) return;
	auto uniform = [](int count) {
		count = std::clamp(count, 1, max_cells);
		std::vector<float> axis;
		for (int i = 0; i <= count; ++i) axis.push_back(static_cast<float>(i) / count);
		return axis;
	};
	SetTransformGrid(geometry, uniform(cols), uniform(rows));
}

bool SplitTransformGrid(TransformGeometry& geometry, float u, float v) {
	if (!IsValidTransform(geometry) || geometry.grid.empty()) return false;
	auto insert = [](std::vector<float>& axis, float t) {
		if (!(t > 0 && t < 1) || axis.size() > max_cells) return false;
		auto pos = std::lower_bound(axis.begin(), axis.end(), t);
		if (t - pos[-1] < min_interval || *pos - t < min_interval) return false;
		axis.insert(pos, t);
		return true;
	};
	auto x = geometry.grid_x, y = geometry.grid_y;
	bool split_x = insert(x, u);
	bool split_y = insert(y, v);
	if (!split_x && !split_y) return false;
	return SetTransformGrid(geometry, std::move(x), std::move(y));
}

std::optional<TransformedPixels> RenderTransformed(Layer const& source, TransformGeometry const& geometry,
	ResampleMethod method, int preview_max_side) {
	if (!ValidSize(source.width, source.height) || !IsValidTransform(geometry)) return std::nullopt;
	size_t count = static_cast<size_t>(source.width) * source.height;
	if (source.rgba.size() != count * 4 || (source.has_mask && source.mask.size() != count))
		return std::nullopt;

	Surface surface(geometry);
	Mesh mesh(surface);
	// A quarter turn about a half-integer centre can put both axes half a pixel
	// off the pixel grid. Snap exact quarter turns to keep each source texel.
	auto const& q = surface.quad;
	auto horizontal = q[1] - q[0], vertical = q[3] - q[0];
	if (surface.max_offset == 0 && horizontal.X() == 0 && vertical.Y() == 0 &&
		std::abs(horizontal.Y()) == source.width && std::abs(vertical.X()) == source.height &&
		q[2] == q[1] + vertical) {
		for (auto& p : mesh.vertices) {
			p.x = std::floor(p.x + .5);
			p.y = std::floor(p.y + .5);
		}
	}
	auto bounds = Bounds(mesh);
	if (!bounds) return std::nullopt;
	TransformedPixels output;
	output.bounds = *bounds;
	int longest = std::max(bounds->w, bounds->h);
	double ratio = preview_max_side > 0 ? std::min(1., static_cast<double>(preview_max_side) / longest) : 1.;
	output.width = std::max(1, static_cast<int>(std::lround(bounds->w * ratio)));
	output.height = std::max(1, static_cast<int>(std::lround(bounds->h * ratio)));
	if (surface.max_offset == 0 && ratio == 1 && horizontal == Vector2D(source.width, 0) &&
		vertical == Vector2D(0, source.height) && q[2] == q[1] + vertical &&
		q[0].X() == bounds->x && q[0].Y() == bounds->y) {
		output.rgba = source.rgba;
		if (source.has_mask) output.mask = source.mask;
		return output;
	}
	size_t pixels = static_cast<size_t>(output.width) * output.height;
	output.rgba.resize(pixels * 4);
	if (source.has_mask) output.mask.resize(pixels);
	for (auto& vertex : mesh.vertices) {
		vertex.x = (vertex.x - bounds->x) * output.width / bounds->w;
		vertex.y = (vertex.y - bounds->y) * output.height / bounds->h;
		vertex.u *= source.width;
		vertex.v *= source.height;
	}
	RasterView view{source.width, source.height, source.rgba, source.mask, source.has_mask, source.mask_enabled};
	RenderMesh({view, output, method}, mesh);
	return output;
}

} // namespace image_editor
