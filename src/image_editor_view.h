// Copyright (c) 2026, Aegisub-smzase contributors
// Distributed under the same ISC license as image_editor_canvas.h.

#pragma once

#include "image_editor_doc.h"

#include <functional>
#include <vector>
#include <wx/arrstr.h>
#include <wx/gdicmn.h>
#include <wx/string.h>

class wxMenu;
class wxWindow;

namespace image_editor::ui {
class PsCanvasPanel;

enum ViewCommand {
	ViewQuickMask = 25300, ViewExtras, ViewSelectionEdges, ViewTargetPath,
	ViewGuides, ViewSmartGuides, ViewLockGuides, ViewNewGuide, ViewNewLayout,
	ViewClearGuides, ViewSnap, ViewSnapGuides, ViewSnapLayers, ViewSnapDocument,
	ViewSnapGrid, ViewPixelGrid, ViewGridOptions, ViewZoomSelection, ViewZoom200,
	ViewZoomCustom, ViewScrubbyZoom, ViewCenter, ViewGuidesFromLayer, ViewMaskOptions,
	ViewGuideOptions
};

enum class RulerUnit { Pixels, Inches, Centimeters, Millimeters, Points, Picas, Percent };
wxArrayString RulerUnitNames(bool percent = true);
double PixelsPerUnit(RulerUnit unit, int extent, int resolution);

struct CanvasView {
	bool extras = true;
	bool selection_edges = true;
	bool target_path = true;
	bool guides = true;
	bool smart = true;
	bool locked = false;
	RGBA guide_color{0, 230, 255, 255};
	RGBA smart_color{248, 35, 200, 255};
	bool dashed_guides = false;
	RulerUnit ruler_unit = RulerUnit::Pixels;
	double ruler_scale_x = 0, ruler_scale_y = 0;
	wxRect guide_badge;
	wxString guide_label;
	bool snap = true;
	bool snap_guides = true;
	bool snap_layers = true;
	bool snap_document = true;
	bool snap_grid = true;
	bool pixel_grid = true;
	int grid_interval = 64, grid_subdivisions = 4;
	bool scrubby_zoom = true;
	bool quick_mask = false;
	bool mask_selected = false;
	int mask_opacity = 50;
	bool preview_layout = false;
	std::vector<int> preview_x, preview_y;
};

void AppendViewCommands(wxMenu& menu, PsCanvasPanel& canvas, Document const *document);
bool HandleViewCommand(int id, wxWindow *parent, PsCanvasPanel& canvas, Document& document,
	std::function<void()> const& refresh);

} // namespace image_editor::ui
