// Copyright (c) 2026, Aegisub contributors
//
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.
// Shape geometry adapted from croni1012/Aegisub, visual_tool_shape.cpp.

#include "visual_tool_shape.h"

#include "ass_dialogue.h"
#include "ass_file.h"
#include "ass_style.h"
#include "command/command.h"
#include "compat.h"
#include "dialogs.h"
#include "format.h"
#include "include/aegisub/context.h"
#include "libresrc/libresrc.h"
#include "selection_controller.h"
#include "utils.h"
#include "vector_brush.h"
#include "video_controller.h"
#include "video_display.h"

#include <libaegisub/color.h>
#include <algorithm>
#include <cmath>
#include <memory>
#include <wx/brush.h>
#include <wx/graphics.h>
#include <wx/image.h>
#include <wx/menu.h>
#include <wx/pen.h>
#include <wx/settings.h>
#include <wx/slider.h>
#include <wx/spinctrl.h>
#include <wx/stattext.h>

namespace {
	enum { KIND = 1800, FILL, COLOUR = 1803, UNDO_SHAPE, REDO_SHAPE, ACCEPT, CLEAR_SHAPES };
	constexpr int first_shape_id = 1900;
	constexpr double pi = 3.14159265358979323846;

	struct ShapeChoice {
		VisualShapeKind kind;
		const char *label;
	};

	constexpr ShapeChoice shape_choices[] = {
		{VisualShapeKind::Line, wxTRANSLATE("Line")},
		{VisualShapeKind::Rectangle, wxTRANSLATE("Rectangle")},
		{VisualShapeKind::Ellipse, wxTRANSLATE("Ellipse")},
		{VisualShapeKind::Triangle, wxTRANSLATE("Triangle")},
		{VisualShapeKind::Diamond, wxTRANSLATE("Diamond")},
		{VisualShapeKind::Hexagon, wxTRANSLATE("Hexagon")},
		{VisualShapeKind::Heart, wxTRANSLATE("Heart")},
		{VisualShapeKind::WideHeart, wxTRANSLATE("Wide heart")},
		{VisualShapeKind::Star5, wxTRANSLATE("5-point star")},
		{VisualShapeKind::Star6, wxTRANSLATE("6-point star")},
		{VisualShapeKind::Star8, wxTRANSLATE("8-point star")},
		{VisualShapeKind::Arrow, wxTRANSLATE("Arrow")},
		{VisualShapeKind::Freehand, wxTRANSLATE("Freehand")}
	};

	bool is_closed(VisualShapeKind kind) {
		return kind != VisualShapeKind::Line && kind != VisualShapeKind::Freehand;
	}
	std::vector<Vector2D> regular_polygon(Vector2D centre, float rx, float ry,
		int count, double start_angle = -pi / 2) {
		std::vector<Vector2D> result;
		result.reserve(count);
		for (int i = 0; i < count; ++i) {
			double angle = start_angle + 2.0 * pi * i / count;
			result.emplace_back(centre.X() + static_cast<float>(std::cos(angle) * rx),
				centre.Y() + static_cast<float>(std::sin(angle) * ry));
		}
		return result;
	}

	bool can_round(VisualShapeKind kind) {
		switch (kind) {
			case VisualShapeKind::Rectangle:
			case VisualShapeKind::Triangle:
			case VisualShapeKind::Diamond:
			case VisualShapeKind::Hexagon:
			case VisualShapeKind::Star5:
			case VisualShapeKind::Star6:
			case VisualShapeKind::Star8:
			case VisualShapeKind::Arrow:
			return true;
			default:
			return false;
		}
	}

	struct RoundedCorner {
		Vector2D incoming;
		Vector2D corner;
		Vector2D outgoing;
	};

	std::vector<RoundedCorner> rounded_corners(std::vector<Vector2D> const& points, float radius) {
		std::vector<RoundedCorner> result;
		if (points.size() < 3 || radius <= 0.f) return result;
		result.reserve(points.size());
		for (size_t i = 0; i < points.size(); ++i) {
			Vector2D corner = points[i];
			Vector2D to_previous = points[(i + points.size() - 1) % points.size()] - corner;
			Vector2D to_next = points[(i + 1) % points.size()] - corner;
			float distance = std::min({radius, to_previous.Len() * .5f, to_next.Len() * .5f});
			if (distance < .01f || to_previous.Len() < .01f || to_next.Len() < .01f)
				result.push_back({corner, corner, corner});
			else
				result.push_back({corner + to_previous.Unit() * distance, corner,
					corner + to_next.Unit() * distance});
		}
		return result;
	}

	std::vector<Vector2D> rounded_polygon_points(std::vector<Vector2D> const& points, float radius) {
		auto corners = rounded_corners(points, radius);
		if (corners.empty()) return points;
		std::vector<Vector2D> result;
		result.reserve(corners.size() * 5);
		for (auto const& corner : corners) {
			result.push_back(corner.incoming);
			for (int step = 1; step <= 4; ++step) {
				float t = step / 4.f;
				float inverse = 1.f - t;
				result.push_back(corner.incoming * (inverse * inverse) +
					corner.corner * (2.f * inverse * t) + corner.outgoing * (t * t));
			}
		}
		return result;
	}

	agi::Color active_colour(AssDialogue *line, AssStyle const *style) {
		agi::Color colour = style ? style->primary : agi::Color(255, 255, 255);
		if (!line) return colour;
		for (auto const& block : line->ParseTags()) {
			if (block->GetType() != AssBlockType::OVERRIDE) continue;
			auto const& override_block = static_cast<AssDialogueBlockOverride const&>(*block);
			for (auto const& tag : override_block.Tags) {
				if ((tag.Name == "\\c" || tag.Name == "\\1c") && !tag.Params.empty() && !tag.Params[0].omitted) {
					try { colour = agi::Color(tag.Params[0].Get<std::string>()); }
					catch (...) { }
				}
			}
		}
		return colour;
	}

	void append_polygon(std::string& drawing, std::vector<Vector2D> const& points,
		double centre_x, double centre_y) {
		if (points.size() < 3) return;
		if (!drawing.empty()) drawing += " ";
		drawing += "m ";
		for (size_t i = 0; i < points.size(); ++i) {
			if (i == 1) drawing += " l ";
			else if (i > 1) drawing += " ";
			drawing += float_to_string(points[i].X() - centre_x, 1) + " " +
				float_to_string(points[i].Y() - centre_y, 1);
		}
	}

	void append_rounded_polygon(std::string& drawing, std::vector<Vector2D> const& points,
		float radius, double centre_x, double centre_y) {
		if (radius <= 0 || points.size() < 3) {
			append_polygon(drawing, points, centre_x, centre_y);
			return;
		}
		auto corners = rounded_corners(points, static_cast<float>(radius));
		if (corners.empty()) {
			append_polygon(drawing, points, centre_x, centre_y);
			return;
		}
		auto coord = [&](Vector2D point) {
			return float_to_string(point.X() - centre_x, 1) + " " +
				float_to_string(point.Y() - centre_y, 1);
		};
		if (!drawing.empty()) drawing += " ";
		drawing += "m " + coord(corners.front().incoming);
		for (size_t i = 0; i < corners.size(); ++i) {
			auto const& corner = corners[i];
			if (i > 0) drawing += " l " + coord(corner.incoming);
			Vector2D control1 = corner.incoming + (corner.corner - corner.incoming) * (2.f / 3.f);
			Vector2D control2 = corner.outgoing + (corner.corner - corner.outgoing) * (2.f / 3.f);
			drawing += " b " + coord(control1) + " " + coord(control2) + " " + coord(corner.outgoing);
		}
	}

	std::vector<Vector2D> inset_polygon(std::vector<Vector2D> const& points, float distance) {
		if (points.size() < 3 || distance <= 0.f) return points;
		float area_twice = 0.f;
		for (size_t i = 0; i < points.size(); ++i)
			area_twice += points[i].Cross(points[(i + 1) % points.size()]);
		float direction = area_twice >= 0.f ? 1.f : -1.f;
		std::vector<Vector2D> result;
		result.reserve(points.size());
		for (size_t i = 0; i < points.size(); ++i) {
			Vector2D previous_edge = points[i] - points[(i + points.size() - 1) % points.size()];
			Vector2D next_edge = points[(i + 1) % points.size()] - points[i];
			if (previous_edge.Len() < .01f || next_edge.Len() < .01f) {
				result.push_back(points[i]);
				continue;
			}
			Vector2D previous_normal = previous_edge.Perpendicular().Unit() * direction;
			Vector2D next_normal = next_edge.Perpendicular().Unit() * direction;
			Vector2D join = previous_normal + next_normal;
			if (join.Len() < .01f) {
				result.push_back(points[i] + next_normal * distance);
				continue;
			}
			join = join.Unit();
			float denominator = join.Dot(next_normal);
			if (std::abs(denominator) < .25f) denominator = std::copysign(.25f, denominator == 0.f ? 1.f : denominator);
			float scale = std::clamp(distance / denominator, -distance * 4.f, distance * 4.f);
			result.push_back(points[i] + join * scale);
		}
		return result;
	}

	void append_outline(std::string& drawing, std::vector<Vector2D> const& points,
		float stroke_size, int corner_radius, double centre_x, double centre_y) {
		if (points.size() < 3) return;
		append_rounded_polygon(drawing, points, static_cast<float>(corner_radius), centre_x, centre_y);
		auto inner = inset_polygon(points, std::max(.1f, stroke_size));
		// If an edge has turned back on itself the stroke fills this shape.
		// Don't emit an inverted hole outside the original outline.
		for (size_t i = 0; i < inner.size(); ++i) {
			auto j = (i + 1) % inner.size();
			if ((inner[j] - inner[i]).Dot(points[j] - points[i]) <= 0) return;
		}
		std::reverse(inner.begin(), inner.end());
		append_rounded_polygon(drawing, inner,
			std::max(0.f, static_cast<float>(corner_radius) - stroke_size), centre_x, centre_y);
	}

	void append_ellipse(std::string& drawing, std::vector<Vector2D> const& geometry,
		float stroke_size, bool filled, double centre_x, double centre_y) {
		if (geometry.empty()) return;
		float left = geometry.front().X(), right = left;
		float top = geometry.front().Y(), bottom = top;
		for (auto point : geometry) {
			left = std::min(left, point.X()); right = std::max(right, point.X());
			top = std::min(top, point.Y()); bottom = std::max(bottom, point.Y());
		}

		auto contour = [&](float l, float t, float r, float b, bool reverse) {
			if (r - l < 1.f || b - t < 1.f) return;
			constexpr float kappa = .5522847498f;
			float cx = (l + r) * .5f, cy = (t + b) * .5f;
			float rx = (r - l) * .5f, ry = (b - t) * .5f;
			auto coord = [&](float x, float y) {
				return float_to_string(x - centre_x, 1) + " " + float_to_string(y - centre_y, 1);
			};
			if (!drawing.empty()) drawing += " ";
			drawing += "m " + coord(cx + rx, cy);
			if (!reverse) {
				drawing += " b " + coord(cx + rx, cy + kappa * ry) + " " + coord(cx + kappa * rx, cy + ry) + " " + coord(cx, cy + ry);
				drawing += " b " + coord(cx - kappa * rx, cy + ry) + " " + coord(cx - rx, cy + kappa * ry) + " " + coord(cx - rx, cy);
				drawing += " b " + coord(cx - rx, cy - kappa * ry) + " " + coord(cx - kappa * rx, cy - ry) + " " + coord(cx, cy - ry);
				drawing += " b " + coord(cx + kappa * rx, cy - ry) + " " + coord(cx + rx, cy - kappa * ry) + " " + coord(cx + rx, cy);
			}
			else {
				drawing += " b " + coord(cx + rx, cy - kappa * ry) + " " + coord(cx + kappa * rx, cy - ry) + " " + coord(cx, cy - ry);
				drawing += " b " + coord(cx - kappa * rx, cy - ry) + " " + coord(cx - rx, cy - kappa * ry) + " " + coord(cx - rx, cy);
				drawing += " b " + coord(cx - rx, cy + kappa * ry) + " " + coord(cx - kappa * rx, cy + ry) + " " + coord(cx, cy + ry);
				drawing += " b " + coord(cx + kappa * rx, cy + ry) + " " + coord(cx + rx, cy + kappa * ry) + " " + coord(cx + rx, cy);
			}
		};

		contour(left, top, right, bottom, false);
		if (!filled) {
			float inset = std::max(.1f, stroke_size);
			if (right - left > inset * 2.f && bottom - top > inset * 2.f)
				contour(left + inset, top + inset, right - inset, bottom - inset, true);
		}
	}

	std::vector<Vector2D> shape_geometry(VisualShapeKind shape, Vector2D shape_start, Vector2D shape_end, bool alt_down) {
		if (!shape_start || !shape_end) return {};

		Vector2D end = shape_end;
		if (alt_down && shape == VisualShapeKind::Line) {
			Vector2D delta = end - shape_start;
			float length = delta.Len();
			if (length > .01f) {
				double angle = std::round(delta.Angle() / (pi / 4.0)) * (pi / 4.0);
				end = shape_start + Vector2D(static_cast<float>(std::cos(angle) * length),
					static_cast<float>(std::sin(angle) * length));
			}
		}
		if (shape == VisualShapeKind::Line) return {shape_start, end};
		if (alt_down) {
			float dx = end.X() - shape_start.X();
			float dy = end.Y() - shape_start.Y();
			float side = std::max(std::abs(dx), std::abs(dy));
			end = shape_start + Vector2D(std::copysign(side, dx == 0.f ? 1.f : dx),
				std::copysign(side, dy == 0.f ? 1.f : dy));
		}
		float left = std::min(shape_start.X(), end.X());
		float right = std::max(shape_start.X(), end.X());
		float top = std::min(shape_start.Y(), end.Y());
		float bottom = std::max(shape_start.Y(), end.Y());
		Vector2D centre((left + right) * .5f, (top + bottom) * .5f);
		float rx = (right - left) * .5f;
		float ry = (bottom - top) * .5f;
		if (rx < .5f || ry < .5f) return {};

		switch (shape) {
			case VisualShapeKind::Rectangle:
			return {{left, top}, {right, top}, {right, bottom}, {left, bottom}};
			case VisualShapeKind::Ellipse:
			return regular_polygon(centre, rx, ry, 64);
			case VisualShapeKind::Triangle:
			return {{centre.X(), top}, {right, bottom}, {left, bottom}};
			case VisualShapeKind::Diamond:
			return {{centre.X(), top}, {right, centre.Y()}, {centre.X(), bottom}, {left, centre.Y()}};
			case VisualShapeKind::Hexagon:
			return regular_polygon(centre, rx, ry, 6);
			case VisualShapeKind::Heart:
			case VisualShapeKind::WideHeart: {
				std::vector<Vector2D> result;
				result.reserve(64);
				float width_factor = shape == VisualShapeKind::WideHeart ? 1.15f : 1.f;
				for (int i = 0; i < 64; ++i) {
					double t = 2.0 * pi * i / 64.0;
					double x = 16.0 * std::pow(std::sin(t), 3.0) / 17.0 * width_factor;
					double y = (13.0 * std::cos(t) - 5.0 * std::cos(2 * t) -
						2.0 * std::cos(3 * t) - std::cos(4 * t)) / 18.0;
					result.emplace_back(centre.X() + static_cast<float>(x * rx),
						centre.Y() - static_cast<float>(y * ry));
				}
				return result;
			}
			case VisualShapeKind::Star5:
			case VisualShapeKind::Star6:
			case VisualShapeKind::Star8: {
				int tips = shape == VisualShapeKind::Star5 ? 5 : shape == VisualShapeKind::Star6 ? 6 : 8;
				std::vector<Vector2D> result;
				result.reserve(tips * 2);
				for (int i = 0; i < tips * 2; ++i) {
					double angle = -pi / 2 + i * pi / tips;
					float inner = (i & 1) ? .42f : 1.f;
					result.emplace_back(centre.X() + static_cast<float>(std::cos(angle) * rx * inner),
						centre.Y() + static_cast<float>(std::sin(angle) * ry * inner));
				}
				return result;
			}
			case VisualShapeKind::Arrow:
			return {{left, centre.Y() - ry * .22f}, {left + rx * 1.15f, centre.Y() - ry * .22f},
				{left + rx * 1.15f, top}, {right, centre.Y()}, {left + rx * 1.15f, bottom},
				{left + rx * 1.15f, centre.Y() + ry * .22f}, {left, centre.Y() + ry * .22f}};
			default:
			return {};
		}
	}

	// Use the same path as the drawing tool, including the two different hearts
	// and the inner/outer proportions of the stars. Draw into transparent images
	// so native menu highlighting and the dark theme work without white squares.
	wxBitmap shape_preview(VisualShapeKind kind, int size) {
		wxImage image(size, size);
		image.InitAlpha();
		std::fill_n(image.GetAlpha(), size * size, 0);
		std::unique_ptr<wxGraphicsContext> gc(wxGraphicsContext::Create(image));
		if (!gc) return {};
		gc->Scale(size / 24., size / 24.);
		auto ink = wxSystemSettings::GetColour(wxSYS_COLOUR_MENUTEXT);
		gc->SetPen(wxPen(ink, is_closed(kind) ? 1 : 2));
		gc->SetBrush(wxBrush(wxColour(170, 213, 255)));
		auto path = gc->CreatePath();
		if (kind == VisualShapeKind::Freehand) {
			path.MoveToPoint(2, 17);
			path.AddCurveToPoint(12, -6, 10, 30, 22, 6);
		}
		else {
			auto points = shape_geometry(kind, {3, 21}, {21, 3}, false);
			path.MoveToPoint(points.front().X(), points.front().Y());
			for (size_t i = 1; i < points.size(); ++i) path.AddLineToPoint(points[i].X(), points[i].Y());
			if (is_closed(kind)) path.CloseSubpath();
		}
		if (is_closed(kind)) gc->DrawPath(path);
		else gc->StrokePath(path);
		gc.reset(); // Flush the image before making the bitmap.
		return wxBitmap(image);
	}
}

void VisualToolShape::DrawShape(PendingShape const& item) {
	auto geometry = item.geometry;
	if (item.closed && item.corner_radius > 0 && can_round(item.kind))
		geometry = rounded_polygon_points(geometry, static_cast<float>(item.corner_radius));
	if (geometry.size() < 2) return;
	std::vector<Vector2D> screen;
	std::vector<float> flat;
	screen.reserve(geometry.size() + 1);
	flat.reserve((geometry.size() + 1) * 2);
	for (auto point : geometry) screen.push_back(FromScriptCoords(point));
	if (item.closed) screen.push_back(screen.front());
	for (auto point : screen) {
		flat.push_back(point.X());
		flat.push_back(point.Y());
	}

	wxColour colour = to_wx(selected_colour.value_or(highlight_color_primary_opt->GetColor()));
	int visible_width = std::max(1, static_cast<int>(std::lround(
		item.stroke_size * video_size.X() / std::max(1.f, script_res.X()))));
	if (item.filled && item.closed) {
		std::vector<float> polygon_flat(flat.begin(), flat.end() - 2);
		std::vector<int> starts{0};
		std::vector<int> counts{static_cast<int>(geometry.size())};
		gl.SetFillColour(colour, .24f);
		gl.SetLineColour(colour, .9f, 2);
		gl.DrawMultiPolygon(polygon_flat, starts, counts, video_pos, video_size, false);
	}
	gl.SetLineColour(colour, .95f, item.filled && item.closed ? 1 : visible_width);
	gl.DrawLineStrip(2, flat);
}

void VisualToolShape::CreateShape() {
	if (pending_shapes.empty() || holding) return;
	AssDialogue *source = c->selectionController->GetActiveLine();
	if (!source) return;
	AssStyle *style = c->ass->GetStyle(source->Style.get());
	agi::Color colour = selected_colour.value_or(active_colour(source, style));

	float min_x = pending_shapes.front().geometry.front().X(), max_x = min_x;
	float min_y = pending_shapes.front().geometry.front().Y(), max_y = min_y;
	for (auto const& item : pending_shapes) {
		for (auto point : item.geometry) {
			min_x = std::min(min_x, point.X()); max_x = std::max(max_x, point.X());
			min_y = std::min(min_y, point.Y()); max_y = std::max(max_y, point.Y());
		}
	}
	double centre_x = std::round(((min_x + max_x) * .5) * 100.0) / 100.0;
	double centre_y = std::round(((min_y + max_y) * .5) * 100.0) / 100.0;
	std::string drawing_text;
	for (auto const& item : pending_shapes) {
		if (item.kind == VisualShapeKind::Ellipse)
			append_ellipse(drawing_text, item.geometry, item.stroke_size, item.filled, centre_x, centre_y);
		else if (item.closed && item.filled)
			append_rounded_polygon(drawing_text, item.geometry,
				can_round(item.kind) ? item.corner_radius : 0, centre_x, centre_y);
		else if (item.closed)
			append_outline(drawing_text, item.geometry, item.stroke_size,
				can_round(item.kind) ? item.corner_radius : 0, centre_x, centre_y);
		else {
			auto path = item.geometry;
			for (auto& p : path) p = p - Vector2D(centre_x, centre_y);
			Spline stroke;
			if (PaintVectorStroke(stroke, path, item.stroke_size / 2, false)) {
				if (!drawing_text.empty()) drawing_text += ' ';
				drawing_text += stroke.EncodeToAss();
			}
		}
	}
	if (drawing_text.empty()) return;
	auto line = new AssDialogue;
	line->Style = source->Style;
	line->Layer = source->Layer;
	int now = c->videoController->TimeAtFrame(frame_number, agi::vfr::EXACT);
	if (source->Start <= now && now < source->End) {
		line->Start = source->Start;
		line->End = source->End;
	}
	else {
		line->Start = c->videoController->TimeAtFrame(frame_number, agi::vfr::START);
		line->End = c->videoController->TimeAtFrame(frame_number, agi::vfr::END);
	}
	std::string tags = "{\\an7\\bord0\\shad0\\fscx100\\fscy100\\frz0\\pos" + Vector2D(centre_x, centre_y).PStr();
	if (blur > 0) tags += "\\blur" + float_to_string(blur);
	line->Text = tags + "\\1a&H00&\\1c" + colour.GetAssOverrideFormatted() + "\\p1}" + drawing_text;
	c->ass->Events.insert(c->ass->iterator_to(*source), *line);
	c->ass->Commit(_("Add shape"), AssFile::COMMIT_DIAG_ADDREM);
	c->selectionController->SetSelectionAndActive({line}, line);
}

VisualToolShape::VisualToolShape(VideoDisplay *parent, agi::Context *context)
: VisualTool(parent, context) { }

void VisualToolShape::SetToolbar(wxToolBar *tb) {
	toolbar = tb;
	int size = OPT_GET("App/Toolbar Icon Size")->GetInt();
	auto add = [&](int id, wxString const& label, wxBitmapBundle const& icon) {
		tb->AddTool(id, label, icon, label);
	};
	tb->AddSeparator();
	add(KIND, _("Choose shape"), VisualToolPopup::WithMenuArrow(cmd::get("video/tool/shape")->Icon(size)));
	add(FILL, _("Fill shape"), VisualToolPopup::WithMenuArrow(GETBUNDLE(visual_perspective_plane, size)));
	add(COLOUR, _("Shape color"), GETBUNDLE(button_color_one, size));
	tb->AddSeparator();
	add(UNDO_SHAPE, _("Undo shape"), GETBUNDLE(undo_button, size));
	add(REDO_SHAPE, _("Redo shape"), GETBUNDLE(redo_button, size));
	add(ACCEPT, _("Add shape (Enter)"), GETBUNDLE(kara_split_accept, size));
	add(CLEAR_SHAPES, _("Clear shapes (Esc)"), GETBUNDLE(kara_split_cancel, size));
	tb->Bind(wxEVT_TOOL, &VisualToolShape::OnToolbar, this);
	settings_popup.BindToTool(tb, FILL, [this] {
		if (!holding) Settings();
	});
	tb->Realize();
	tb->Show();
	UpdateToolbar();
}

void VisualToolShape::UpdateToolbar() {
	if (!toolbar) return;
	toolbar->SetToolShortHelp(KIND, agi::wxformat(_("Choose shape: %s"), wxGetTranslation(shape_choices[int(shape)].label)));
	toolbar->EnableTool(ACCEPT, !pending_shapes.empty());
	toolbar->EnableTool(CLEAR_SHAPES, !pending_shapes.empty() || !redo.empty());
	toolbar->EnableTool(UNDO_SHAPE, !pending_shapes.empty());
	toolbar->EnableTool(REDO_SHAPE, !redo.empty());
}

void VisualToolShape::UpdatePreview() {
	// Restyle only the latest uncommitted shape. Earlier shapes in a batch
	// keep their own styles, and changing tools does not edit another kind.
	if (!pending_shapes.empty() && pending_shapes.back().kind == shape) {
		auto& item = pending_shapes.back();
		item.filled = filled;
		item.stroke_size = stroke_size;
		item.corner_radius = corner_radius;
	}
	parent->Render();
}

void VisualToolShape::Settings() {
	auto panel = settings_popup.Create(toolbar);
	auto layout = new wxBoxSizer(wxVERTICAL);
	int padding = panel->FromDIP(10);
	if (is_closed(shape)) {
		settings_popup.AddModes(layout, _("Fill"), _("Outline"), filled, [this](bool value) {
			filled = value;
			UpdatePreview();
		});
	}
	else layout->AddSpacer(padding);

	// Keep exact numeric input alongside the sliders: a single slider pixel
	// can span several tenths of a blur unit at the full range.
	auto add = [&](wxString const& label, auto& value, double min, double max, double step) {
		auto row = new wxBoxSizer(wxHORIZONTAL);
		row->Add(new wxStaticText(panel, wxID_ANY, label), 1, wxALIGN_CENTER_VERTICAL);
		auto spin = new wxSpinCtrlDouble(panel, wxID_ANY, wxEmptyString, wxDefaultPosition,
			wxSize(panel->FromDIP(78), -1), wxSP_ARROW_KEYS, min, max, value, step);
		row->Add(spin);
		layout->Add(row, 0, wxEXPAND | wxLEFT | wxRIGHT, padding);
		auto slider = new wxSlider(panel, wxID_ANY, std::lround(value / step), std::lround(min / step),
			std::lround(max / step), wxDefaultPosition, wxSize(panel->FromDIP(220), -1), wxSL_HORIZONTAL);
		layout->Add(slider, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, padding);
		slider->Bind(wxEVT_SLIDER, [this, &value, step, spin](wxCommandEvent& event) {
			value = event.GetInt() * step;
			spin->SetValue(value);
			UpdatePreview();
		});
		auto update = [this, &value, min, max, step, slider](double number) {
			if (!std::isfinite(number) || number < min || number > max) return;
			value = number;
			slider->SetValue(std::lround(number / step));
			UpdatePreview();
		};
		spin->Bind(wxEVT_SPINCTRLDOUBLE, [update](wxSpinDoubleEvent& event) { update(event.GetValue()); });
		// On MSW GetValue() can still hold the previous value while typing.
		spin->Bind(wxEVT_TEXT, [update](wxCommandEvent& event) {
			double number;
			if (event.GetString().ToDouble(&number)) update(number);
		});
	};
	add(_("Stroke width (px):"), stroke_size, .5, 200., .5);
	if (can_round(shape)) add(_("Corner radius (px):"), corner_radius, 0., 500., 1.);
	add(_("Blur:"), blur, 0., 100., .1);
	settings_popup.Show(toolbar, layout);
}

void VisualToolShape::OnToolbar(wxCommandEvent& event) {
	if (holding) return;
	if (event.GetId() == FILL) return;
	settings_popup.Close();
	switch (event.GetId()) {
		case KIND: {
			wxMenu menu;
			// Radio menu items reserve the bitmap slot for the checkmark on MSW.
			// Use regular items so every choice always displays its own preview.
			for (auto const& choice : shape_choices) {
				wxString label = wxGetTranslation(choice.label);
				if (choice.kind == shape) label += wxS("  \u2713");
				auto item = new wxMenuItem(&menu, first_shape_id + int(choice.kind), label);
				item->SetBitmap(wxBitmapBundle::FromBitmaps(shape_preview(choice.kind, 22), shape_preview(choice.kind, 44)));
				menu.Append(item);
			}
			int id = toolbar->GetPopupMenuSelectionFromUser(menu);
			if (id >= first_shape_id && id < first_shape_id + int(std::size(shape_choices)))
				shape = shape_choices[id - first_shape_id].kind;
			break;
		}
		case COLOUR: {
			auto line = c->selectionController->GetActiveLine();
			if (!line) break;
			auto colour = selected_colour.value_or(active_colour(line, c->ass->GetStyle(line->Style)));
			if (GetColorFromUser(parent, colour, false, [&](agi::Color value) { colour = value; }))
				selected_colour = colour;
			break;
		}
		case UNDO_SHAPE:
			if (pending_shapes.empty()) return;
			redo.push_back(std::move(pending_shapes.back()));
			pending_shapes.pop_back();
			break;
		case REDO_SHAPE:
			if (redo.empty()) return;
			pending_shapes.push_back(std::move(redo.back()));
			redo.pop_back();
			break;
		case ACCEPT: CreateShape(); break;
		case CLEAR_SHAPES: ClearPreview(); break;
	}
	UpdateToolbar();
	parent->SetFocus();
	parent->Render();
}

void VisualToolShape::ClearPreview() {
	pending_shapes.clear();
	redo.clear();
	freehand_points.clear();
	UpdateToolbar();
}

VisualToolShape::PendingShape VisualToolShape::Preview() const {
	auto points = shape == VisualShapeKind::Freehand ? freehand_points : shape_geometry(shape, shape_start, shape_end, alt_down);
	return {std::move(points), shape, is_closed(shape), filled, float(stroke_size), corner_radius};
}

void VisualToolShape::Draw() {
	for (auto const& item : pending_shapes) DrawShape(item);
	if (holding) DrawShape(Preview());
}

void VisualToolShape::OnMouseEvent(wxMouseEvent& event) {
	if (!event.LeftDown() && !holding) return;
	alt_down = event.AltDown();
	shape_end = ToScriptCoords(event.GetPosition());
	if (event.LeftDown()) {
		shape_start = shape_end;
		freehand_points = {shape_start};
		holding = true;
		parent->CaptureMouse();
	}
	else if (shape == VisualShapeKind::Freehand && (shape_end - freehand_points.back()).Len() >= 1.f)
		freehand_points.push_back(shape_end);
	if (event.LeftUp()) {
		holding = false;
		parent->ReleaseMouse();
		auto item = Preview();
		if (item.geometry.size() >= 2 && (shape != VisualShapeKind::Line || shape_start != shape_end)) {
			pending_shapes.push_back(std::move(item));
			redo.clear();
		}
		UpdateToolbar();
	}
	parent->Render();
}

bool VisualToolShape::OnKeyEvent(wxKeyEvent& event) {
	int key = event.GetKeyCode();
	if (holding && key == WXK_ESCAPE) {
		holding = false;
		parent->ReleaseMouse();
		parent->Render();
		return true;
	}
	if (holding || (pending_shapes.empty() && redo.empty())) return false;
	int id;
	if (key == WXK_RETURN || key == WXK_NUMPAD_ENTER) id = ACCEPT;
	else if (key == WXK_ESCAPE) id = CLEAR_SHAPES;
	else if (event.CmdDown() && key == 'Z') id = event.ShiftDown() ? REDO_SHAPE : UNDO_SHAPE;
	else if (event.CmdDown() && key == 'Y') id = REDO_SHAPE;
	else return false;
	wxCommandEvent action(wxEVT_TOOL, id);
	OnToolbar(action);
	return true;
}
