// Copyright (c) 2026, Aegisub-smzase contributors
// Distributed under the same ISC license as image_editor_canvas.h.

#pragma once

#include "image_editor_doc.h"

#include <wx/bitmap.h>
#include <wx/panel.h>
#include <wx/timer.h>

class wxTextCtrl;

namespace image_editor::ui {

class EditorChoice;
class EditorSlider;
class PsCanvasPanel;

std::optional<RGBA> SampleInspectorColor(Document const& doc, wxPoint at, int radius, bool all_layers);

class InspectorPanel final : public wxPanel {
	PsCanvasPanel& canvas;
	std::function<void()> refresh;
	enum Mode { Navigator, Histogram, Info };
	int mode = -1;
	wxPanel *body, *choices, *zoom_bar;
	EditorChoice *source, *channel, *radius;
	wxTimer timer{this};
	bool dirty = true;

	wxTextCtrl *zoom_field;
	EditorSlider *zoom_slider;
	wxBitmap thumbnail;
	wxPoint grab, drag;
	bool box_zoom = false;
	double original_x = 0, original_y = 0;

	// Bin values are in units of 1/255 pixel to retain feathered selections.
	using Bins = std::array<uint64_t, 256>;
	std::array<Bins, 5> bins{};
	int rows = 0;
	int first_level = -1, last_level = -1, hover_level = -1;
	wxPoint pointer{-1, -1};
	std::optional<RGBA> sample;
	Document const *document = nullptr;

	void BuildZoomBar();
	void CommitZoom();
	void SyncZoom();
	wxRect ImageRect() const;
	wxRect ViewRect(wxRect image) const;
	void Navigate(wxMouseEvent& event);
	void DrawNavigator(wxDC& dc);

	wxRect PlotRect() const;
	void PickLevel(wxMouseEvent& event);
	void ScanHistogram(Document const& doc);
	void DrawHistogram(wxDC& dc);
	void DrawInfo(wxDC& dc);
	void ColorMenu(wxPoint where);
	void Tick();

public:
	InspectorPanel(wxWindow *parent, PsCanvasPanel& canvas, std::function<void()> refresh);
	void ShowMode(int mode); // 0 Navigator, 1 Histogram, 2 Info, otherwise hidden
	void RefreshDocument();
	void UpdatePointer(int x, int y);
	void RefreshViewport();
};

} // namespace image_editor::ui
