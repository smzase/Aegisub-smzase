// Copyright (c) 2026, Aegisub-smzase contributors
// Distributed under the same ISC license as image_editor_canvas.h.

#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace image_editor {

struct MeasurePoint {
	int x = 0, y = 0;
	bool operator==(MeasurePoint const&) const = default;
};

struct MeasureLine {
	// The first point is the common vertex of both arms of the protractor.
	std::array<MeasurePoint, 3> points{};
	int size = 0;
	int selected = -1; // -1 moves the entire line
};

struct CountGroup {
	std::string name;
	std::array<std::uint8_t, 3> color{0, 220, 240};
	int marker_size = 3, label_size = 12;
	bool visible = true;
	std::vector<MeasurePoint> marks;
};

// Transient document overlays. Neither snapshots nor exported pixels include them.
struct MeasureData {
	MeasurePoint extent;
	std::vector<MeasurePoint> samples;
	int sample = -1;
	int sample_size = 0;
	bool all_layers = true;
	MeasureLine line;
	std::vector<CountGroup> groups{CountGroup{}};
	int group = 0, mark = -1;
	int next_group = 2;
};

namespace ui {

enum class ToolId;
bool IsMeasureTool(ToolId tool);
double StraightenAngle(MeasureLine const& line);

struct MeasureDrag {
	enum class Kind { Sample, Ruler, Count } kind = Kind::Sample;
	bool active = false;
	bool added = false, outside = false, revealed_group = false;
	MeasurePoint start, original;
	int previous_group = 0, previous_index = -1;
	MeasureLine previous_line;
};

} // namespace ui
} // namespace image_editor
