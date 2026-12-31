// Copyright (c) 2026, Aegisub contributors
//
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.

#pragma once

#include "visual_feature.h"
#include "visual_tool.h"
#include "visual_tool_popup.h"

#include <libaegisub/color.h>
#include <optional>

enum class VisualShapeKind {
	Line,
	Rectangle,
	Ellipse,
	Triangle,
	Diamond,
	Hexagon,
	Heart,
	WideHeart,
	Star5,
	Star6,
	Star8,
	Arrow,
	Freehand
};

class VisualToolShape final : public VisualTool<VisualDraggableFeature> {
	struct PendingShape {
		std::vector<Vector2D> geometry;
		VisualShapeKind kind;
		bool closed, filled;
		float stroke_size;
		int corner_radius;
	};
	wxToolBar *toolbar = nullptr;
	VisualToolPopup settings_popup;
	VisualShapeKind shape = VisualShapeKind::Rectangle;
	std::vector<PendingShape> pending_shapes, redo;
	std::vector<Vector2D> freehand_points;
	Vector2D shape_start, shape_end;
	bool filled = true;
	double stroke_size = 4.;
	int corner_radius = 0;
	double blur = .4;
	std::optional<agi::Color> selected_colour;

	PendingShape Preview() const;
	void DrawShape(PendingShape const& item);
	void Draw() override;
	void OnToolbar(wxCommandEvent& event);
	void UpdateToolbar();
	void Settings();
	void UpdatePreview();
	void CreateShape();
	void ClearPreview();
	void OnLineChanged() override { ClearPreview(); }
	void OnFileChanged() override { ClearPreview(); }

public:
	VisualToolShape(VideoDisplay *parent, agi::Context *context);
	void OnMouseEvent(wxMouseEvent& event) override;
	bool OnKeyEvent(wxKeyEvent& event) override;
	void SetToolbar(wxToolBar *tb) override;
};
