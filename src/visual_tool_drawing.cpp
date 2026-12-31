// Drawing transforms adapted from croni1012/Aegisub's visual_tool_vector_clip.cpp.
// Copyright (c) 2011, Thomas Goyne <plorkyeran@aegisub.org>
// Copyright (c) 2026, Aegisub contributors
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

#include "visual_tool_vector_clip.h"

#include "ass_dialogue.h"
#include "include/aegisub/context.h"
#include "vector3d.h"
#include "video_controller.h"

#include <algorithm>
#include <numbers>

namespace {
	template<class Transform>
	void transform(Spline& path, Transform map) {
		for (auto& curve : path) {
			curve.p1 = map(curve.p1);
			if (curve.type != SplineCurve::POINT) curve.p2 = map(curve.p2);
			if (curve.type == SplineCurve::BICUBIC) {
				curve.p3 = map(curve.p3);
				curve.p4 = map(curve.p4);
			}
		}
	}

	Vector2D alignment_offset(Spline& path, int align) {
		if (path.empty()) return {0, 0};
		auto lo = path.front().p1, hi = lo;
		for (auto& curve : path) {
			for (auto point : curve.AnchorPoints()) {
				lo = lo.Min(point);
				hi = hi.Max(point);
			}
		}
		return (hi - lo) * Vector2D((align - 1) % 3, 2 - (align - 1) / 3) * -.5f;
	}
}

Vector2D VisualToolVectorClip::DrawingToScreen(Vector2D p) const {
	Vector2D leaned(p.X() + p.Y() * shear.X(), p.Y() + p.X() * shear.Y());
	Vector3D q((leaned + alignment) * scale + pos - org);
	q = q.RotateZ(-rz).RotateX(-rx).RotateY(ry);
	return FromScriptCoords(q.XY() * (depth / (depth + q.Z())) + org);
}

Vector2D VisualToolVectorClip::ScreenToDrawing(Vector2D point) const {
	// Intersect the projection ray with the rotated drawing plane.
	auto normal = Vector3D(0, 0, 1).RotateZ(-rz).RotateX(-rx).RotateY(ry);
	Vector3D ray(ToScriptCoords(point) - org, depth);
	float denominator = normal.Dot(ray);
	if (std::abs(denominator) < 1e-5f) return {};
	auto q = ray * (normal.Z() * depth / denominator) - Vector3D(0, 0, depth);
	q = q.RotateY(-ry).RotateX(rx).RotateZ(rz);
	return (q.XY() - pos + org) / scale;
}

void VisualToolVectorClip::LoadDrawing() {
	drawing_level = 0;
	Spline local;
	bool found = false;
	for (auto& block : active_line->ParseTags()) {
		if (block->GetType() != AssBlockType::DRAWING) continue;
		auto& drawing = static_cast<AssDialogueBlockDrawing&>(*block);
		// Do not silently discard unsupported ASS commands on writeback.
		if (drawing.Scale < 1 || drawing.Scale > 30) return;
		local.SetScale(drawing.Scale);
		if (!local.DecodeFromAss(drawing.text)) return;
		found = true;
		break;
	}
	if (!found) return;
	pos = GetLinePosition(active_line);
	Vector2D start, end;
	int t1, t2;
	if (GetLineMove(active_line, start, end, t1, t2)) {
		if (t2 <= t1) {
			t1 = 0;
			t2 = active_line->End - active_line->Start;
		}
		int now = c->videoController->TimeAtFrame(frame_number, agi::vfr::EXACT) - active_line->Start;
		pos = start + (end - start) * std::clamp(float(now - t1) / std::max(1, t2 - t1), 0.f, 1.f);
	}
	org = GetLineOrigin(active_line);
	if (!org) org = pos;
	GetLineScale(active_line, scale);
	scale = scale / 100;
	float fax, fay;
	GetLineShear(active_line, fax, fay);
	shear = {fax, fay};
	if (std::abs(scale.X() * scale.Y()) < 1e-6f || std::abs(1 - fax * fay) < 1e-6f) return;
	GetLineRotation(active_line, rx, ry, rz);
	constexpr float radians = std::numbers::pi_v<float> / 180.f;
	rx *= radians;
	ry *= radians;
	rz *= radians;
	depth = 312.5f * script_res.Y() / std::max(1.f, layout_res.Y());
	alignment = alignment_offset(local, GetLineAlignment(active_line));
	drawing_level = local.GetScale();
	transform(local, [&](Vector2D p) { return DrawingToScreen(p); });
	spline.insert(spline.end(), local.begin(), local.end());
}

void VisualToolVectorClip::SaveDrawing() {
	// Work on the active drawing block only; leave surrounding plain text,
	// overrides, other drawing blocks and other selected lines intact.
	Spline local;
	local.SetScale(drawing_level);
	local.insert(local.end(), spline.begin(), spline.end());
	float det = 1 - shear.X() * shear.Y();
	bool valid = true;
	auto unshear = [&](Vector2D p) {
		return Vector2D(p.X() - p.Y() * shear.X(), p.Y() - p.X() * shear.Y()) / det;
	};
	transform(local, [&](Vector2D p) {
		auto aligned = ScreenToDrawing(p);
		if (!aligned || !std::isfinite(aligned.X()) || !std::isfinite(aligned.Y())) valid = false;
		return unshear(aligned - alignment);
	});
	if (!valid) return;
	// Moving an extremum changes the alignment shift. Compensate without
	// rewriting \pos, \move or \org, so untouched points stay put.
	auto new_alignment = alignment_offset(local, GetLineAlignment(active_line));
	auto delta = unshear(alignment - new_alignment);
	transform(local, [&](Vector2D p) { return p + delta; });
	alignment = new_alignment;
	auto blocks = active_line->ParseTags();
	for (auto& block : blocks) {
		if (block->GetType() != AssBlockType::DRAWING) continue;
		// Keep this block addressable even if all its points were erased.
		// Otherwise the next stroke would replace the following drawing.
		static_cast<AssDialogueBlockDrawing&>(*block).text = local.empty() ? " " : local.EncodeToAss();
		active_line->UpdateText(blocks);
		break;
	}
}
