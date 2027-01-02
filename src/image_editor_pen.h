// Copyright (c) 2026, Aegisub-smzase contributors
//
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.

#pragma once

#include "image_editor_ui_theme.h"

namespace image_editor::ui {

inline bool IsPenSubtool(ToolId tool) {
	return tool == ToolId::DirectSelect || tool == ToolId::FreeformPen || tool == ToolId::AddAnchor ||
		tool == ToolId::DeleteAnchor || tool == ToolId::ConvertAnchor;
}

namespace path_tools {

inline constexpr size_t max_paths = 4096;
inline constexpr size_t max_anchors = 1024 * 1024;

enum class HitKind { None, Anchor, Incoming, Outgoing, Edge };

struct PathHit {
	HitKind kind = HitKind::None;
	int path = -1;
	size_t index = 0;
	float t = 0;
	float distance = 0;
};

PathHit PickPath(Document const& doc, PointF at, float radius);
void InsertAnchor(VectorPath& path, size_t index, float t);
void DeleteAnchor(VectorPath& path, size_t index);
void ConvertAnchor(VectorPath& path, size_t index);
void Translate(PathAnchor& a, PointF delta);
void AppendPaths(Document& doc, std::vector<int>& rows, std::vector<VectorPath> paths, char const *label);
std::vector<PathAnchor> SimplifyStroke(std::vector<PointF> const& line, float tolerance);

} // namespace path_tools

struct PenState {
	enum class Mode { Points, Handle, Convert, Marquee, Freeform };
	bool active = false;
	Mode mode = Mode::Points;
	bool moved = false, additive = false, unlinked = false, inserted = false;
	int path = -1;
	uintptr_t snapshot = 0;
	PointF start, current;
	path_tools::PathHit hit;
	PointF preceding_handle, following_handle;
	std::vector<size_t> selected;
	std::vector<size_t> before_selection;
	std::vector<PathAnchor> original;
	std::vector<PointF> line;
};

} // namespace image_editor::ui
