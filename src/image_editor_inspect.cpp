// Copyright (c) 2026, Aegisub-smzase contributors
// Distributed under the same ISC license as image_editor_canvas.h.

#include "image_editor_inspect.h"

#include "image_editor_canvas.h"
#include "image_editor_controls.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <wx/clipbrd.h>
#include <wx/dataobj.h>
#include <wx/msgdlg.h>

namespace image_editor::ui {
namespace {

enum Source { Entire, Current, Selected };
enum Channel { Red, Green, Blue, Luminosity, Alpha, Combined, Colors };

int Gray(uint8_t r, uint8_t g, uint8_t b) {
	return (299 * r + 587 * g + 114 * b + 500) / 1000;
}

wxString Hex(RGBA color) {
	return wxString::Format("#%02X%02X%02X", color.r, color.g, color.b);
}

// Read composite strips without a full canvas-sized RGBA copy. A selected
// group contributes its visible descendants, an adjustment the stack below it.
std::vector<uint8_t> Pixels(Document const& doc, RectI region, int source) {
	if (source != Current) return doc.CompositeRegion(region);
	auto *layer = doc.ActiveLayer();
	if (!layer) return {};
	int first = layer->IsAdjustment() ? 0 : doc.LayerRangeStart(doc.active_layer);
	int count = doc.active_layer - first + (layer->is_group ? 0 : 1);
	auto stack = std::span(doc.layers).subspan(first, count);
	return doc.CompositeLayers(stack, region, true, false, !layer->is_group && !layer->IsAdjustment());
}

std::optional<RGBA> Sample(Document const& doc, wxPoint at, int radius, int source) {
	if (at.x < 0 || at.x >= doc.width || at.y < 0 || at.y >= doc.height) return {};
	if (source == Entire) return doc.SampleColor(at.x, at.y, radius);
	if (source == Selected && (!doc.selection.active || !doc.selection.Sample(at.x, at.y))) return {};
	wxRect area(at.x - radius, at.y - radius, 2 * radius + 1, 2 * radius + 1);
	area.Intersect(wxRect(0, 0, doc.width, doc.height));
	auto data = Pixels(doc, {area.x, area.y, area.width, area.height}, source);
	if (data.empty()) return {};
	unsigned count = 0;
	std::array<unsigned, 4> sum{};
	auto *pixel = data.data();
	for (int y = area.y; y <= area.GetBottom(); ++y) {
		for (int x = area.x; x <= area.GetRight(); ++x, pixel += 4) {
			unsigned weight = source == Selected ? doc.selection.Sample(x, y) : 255;
			count += weight;
			for (int i = 0; i < 4; ++i) sum[i] += pixel[i] * weight;
		}
	}
	if (!count) return {};
	return RGBA{uint8_t(sum[0] / count), uint8_t(sum[1] / count), uint8_t(sum[2] / count), uint8_t(sum[3] / count)};
}

// The logarithmic slider spans the same 5% to 3200% range as SetZoom.
constexpr double minimum_zoom = .05, zoom_ratio = 32 / minimum_zoom;
int ZoomStep(double zoom) {
	return wxRound(1000 * std::log(zoom / minimum_zoom) / std::log(zoom_ratio));
}

void StepZoom(PsCanvasPanel& canvas, bool in) {
	constexpr double steps[] = {.05, .0625, .08333333, .125, .16666667, .25, .33333333, .5, .66666667,
		1, 2, 3, 4, 5, 6, 7, 8, 12, 16, 24, 32};
	double zoom = canvas.GetZoom();
	if (in) {
		auto level = std::upper_bound(std::begin(steps), std::end(steps), zoom + .00001);
		if (level != std::end(steps)) canvas.SetZoom(*level);
	}
	else {
		auto level = std::lower_bound(std::begin(steps), std::end(steps), zoom - .00001);
		if (level != std::begin(steps)) canvas.SetZoom(*--level);
	}
}

} // namespace

std::optional<RGBA> SampleInspectorColor(Document const& doc, wxPoint at, int radius, bool all_layers) {
	return Sample(doc, at, radius, all_layers ? Entire : Current);
}

InspectorPanel::InspectorPanel(wxWindow *parent, PsCanvasPanel& view, std::function<void()> on_refresh)
: wxPanel(parent), canvas(view), refresh(std::move(on_refresh)) {
	SetBackgroundColour(kPanelBodyBg);
	SetFont(EditorFont(this, 11));
	choices = new wxPanel(this);
	choices->SetBackgroundColour(kPanelBodyBg);
	choices->SetFont(GetFont());
	auto *row = new wxBoxSizer(wxHORIZONTAL);
	auto choice = [&](wxArrayString const& items, wxString const& label, int index) {
		auto *list = new EditorChoice(choices, items, FromDIP(wxSize(72, 21)));
		list->SetName(label);
		list->SetToolTip(label);
		list->SetSelection(index);
		row->Add(list, 1, wxEXPAND | wxLEFT | wxRIGHT, FromDIP(3));
		return list;
	};
	source = choice({_("Entire Image"), _("Current Layer"), _("Selection")}, _("Source"), Entire);
	channel = choice({_("Red"), _("Green"), _("Blue"), _("Luminosity"), _("Alpha"), wxString("RGB"), _("Colors")},
		_("Channel"), Colors);
	radius = choice({_("Point Sample"), _("3 by 3 Average"), _("5 by 5 Average"), _("11 by 11 Average")}, _("Sample Size"), 0);
	choices->SetSizer(row);
	source->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) { RefreshDocument(); });
	channel->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) { body->Refresh(false); });
	radius->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) { Tick(); });

	body = new wxPanel(this);
	body->SetBackgroundStyle(wxBG_STYLE_PAINT);
	body->Bind(wxEVT_SIZE, [this](wxSizeEvent& e) {
		if (IsShownOnScreen()) body->Refresh(false);
		e.Skip();
	});
	body->Bind(wxEVT_PAINT, [this](wxPaintEvent&) {
		wxAutoBufferedPaintDC dc(body);
		ClearPanel(dc, kPanelBodyBg);
		if (!IsShownOnScreen() || !canvas.doc_) return;
		if (dirty || canvas.doc_ != document) RefreshDocument();
		dc.SetFont(GetFont());
		dc.SetTextForeground(kTextPrimary);
		if (mode == Navigator) DrawNavigator(dc);
		else if (mode == Histogram) DrawHistogram(dc);
		else if (mode == Info) DrawInfo(dc);
	});
	auto mouse = [this](wxMouseEvent& e) {
		if (!canvas.doc_) return;
		if (mode == Navigator) Navigate(e);
		else if (mode == Histogram) PickLevel(e);
		else if (mode == Info && e.LeftDown()) ColorMenu(e.GetPosition());
	};
	body->Bind(wxEVT_LEFT_DOWN, mouse);
	body->Bind(wxEVT_MOTION, mouse);
	body->Bind(wxEVT_LEFT_UP, mouse);
	body->Bind(wxEVT_LEAVE_WINDOW, [this](wxMouseEvent& e) {
		if (mode == Histogram && hover_level != -1) {
			hover_level = -1;
			body->Refresh(false);
		}
		e.Skip();
	});
	body->Bind(wxEVT_MOUSE_CAPTURE_LOST, [this](wxMouseCaptureLostEvent&) {
		box_zoom = false;
		body->Refresh(false);
	});
	body->Bind(wxEVT_LEFT_DCLICK, [this](wxMouseEvent&) {
		if (mode == Navigator) canvas.FitToWindow();
		else if (mode == Histogram) { first_level = last_level = -1; body->Refresh(false); }
	});
	body->Bind(wxEVT_RIGHT_DOWN, [this](wxMouseEvent& e) {
		if (!canvas.doc_ || body->HasCapture()) return;
		if (mode == Info) ColorMenu(e.GetPosition());
		else if (mode == Histogram) { first_level = last_level = -1; body->Refresh(false); }
		else {
			EditorMenu menu;
			menu.Append(1, _("Fit on Screen"));
			menu.Append(2, _("100%"));
			menu.Append(3, "200%");
			int action = body->GetPopupMenuSelectionFromUser(menu, e.GetPosition());
			if (action == 1) canvas.FitToWindow();
			else if (action == 2) canvas.Zoom100();
			else if (action == 3) canvas.SetZoom(2);
		}
	});
	body->Bind(wxEVT_MOUSEWHEEL, [this](wxMouseEvent& e) {
		if (mode == Navigator && e.GetWheelRotation()) StepZoom(canvas, e.GetWheelRotation() > 0);
		else e.Skip();
	});
	BuildZoomBar();
	auto *layout = new wxBoxSizer(wxVERTICAL);
	layout->Add(choices, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, FromDIP(5));
	layout->Add(body, 1, wxEXPAND);
	layout->Add(zoom_bar, 0, wxEXPAND | wxALL, FromDIP(5));
	SetSizer(layout);
	Bind(wxEVT_TIMER, [this](wxTimerEvent&) { Tick(); }, timer.GetId());
	Bind(wxEVT_SHOW, [this](wxShowEvent& event) {
		if (event.IsShown()) RefreshDocument();
		else { timer.Stop(); dirty = true; }
		event.Skip();
	});
	Hide();
}

void InspectorPanel::ShowMode(int next) {
	if (next == mode && IsShown() && IsShownOnScreen() && !dirty) return;
	if (body->HasCapture()) body->ReleaseMouse();
	box_zoom = false;
	mode = next;
	if (mode < Navigator || mode > Info) {
		Hide();
		return;
	}
	choices->Show(mode != Navigator);
	channel->Show(mode == Histogram);
	radius->Show(mode == Info);
	zoom_bar->Show(mode == Navigator);
	body->SetCursor(wxCursor(mode == Navigator ? wxCURSOR_HAND : wxCURSOR_CROSS));
	if (mode == Navigator) body->SetToolTip(_("Drag to pan. Ctrl-drag to zoom into an area. Double-click to fit."));
	else if (mode == Histogram) body->SetToolTip(_("Drag across levels to measure a range. Right-click to reset."));
	else body->SetToolTip(_("Click to use or copy the sampled color."));
	Show();
	choices->Layout();
	Layout();
	RefreshDocument();
}

void InspectorPanel::RefreshDocument() {
	if (timer.IsRunning()) timer.Stop();
	dirty = !IsShownOnScreen();
	if (dirty) return;
	thumbnail = wxBitmap();
	sample.reset();
	rows = 0;
	if (document != canvas.doc_) {
		document = canvas.doc_;
		pointer = {-1, -1};
		first_level = last_level = hover_level = -1;
	}
	if (mode == Histogram) bins = {};
	if (mode == Navigator) {
		SyncZoom();
		// A brush or move can notify us before the canvas flushes its dirty
		// patches. An off-screen patch may have skipped viewport invalidation.
		if (!canvas.pending_composite_.empty()) {
			canvas.Refresh(false);
			timer.StartOnce(32);
		}
	}
	if (mode == Info && canvas.mouse_inside_) {
		auto p = canvas.ScreenToDoc(canvas.mouse_screen_);
		pointer = {int(std::floor(p.x)), int(std::floor(p.y))};
	}
	if (document && mode != Navigator) timer.StartOnce(mode == Histogram ? 60 : 1);
	body->Refresh(false);
}

void InspectorPanel::RefreshViewport() {
	if ((mode != Navigator && mode != Info) || !IsShownOnScreen()) return;
	if (mode == Navigator) {
		SyncZoom();
		body->Refresh(false);
	}
	else if (mode == Info && canvas.mouse_inside_) {
		auto p = canvas.ScreenToDoc(canvas.mouse_screen_);
		UpdatePointer(int(std::floor(p.x)), int(std::floor(p.y)));
	}
}

void InspectorPanel::UpdatePointer(int x, int y) {
	if (mode != Info || !IsShownOnScreen() || !canvas.doc_) return;
	// Preserve the last valid sample when moving into the panel to copy it.
	if (x < 0 || y < 0 || x >= canvas.doc_->width || y >= canvas.doc_->height) return;
	if (pointer == wxPoint(x, y) && sample) return;
	pointer = {x, y};
	if (!timer.IsRunning()) timer.StartOnce(16);
}

void InspectorPanel::Tick() {
	if (!IsShownOnScreen() || !canvas.doc_) { dirty = true; return; }
	if (document != canvas.doc_) { RefreshDocument(); return; }
	if (mode == Navigator) thumbnail = wxBitmap();
	else if (mode == Histogram) ScanHistogram(*document);
	else if (mode == Info) {
		constexpr int widths[] = {0, 1, 2, 5};
		sample = Sample(*document, pointer, widths[radius->GetSelection()], source->GetSelection());
	}
	body->Refresh(false);
}

void InspectorPanel::BuildZoomBar() {
	zoom_bar = new wxPanel(this);
	zoom_bar->SetBackgroundColour(kPanelBodyBg);
	zoom_bar->SetFont(GetFont());
	zoom_field = new wxTextCtrl(zoom_bar, wxID_ANY, "100%", wxDefaultPosition, FromDIP(wxSize(56, 20)),
		wxTE_PROCESS_ENTER | wxTE_RIGHT | wxBORDER_NONE);
	zoom_field->SetBackgroundColour(kInputBg);
	zoom_field->SetForegroundColour(kTextPrimary);
	zoom_field->SetMargins(FromDIP(3), FromDIP(2));
	zoom_field->SetName(_("Zoom (%)"));
	zoom_field->Bind(wxEVT_TEXT_ENTER, [this](wxCommandEvent&) {
		CommitZoom();
		canvas.SetFocus();
	});
	zoom_field->Bind(wxEVT_KILL_FOCUS, [this](wxFocusEvent& event) {
		if (!IsBeingDeleted() && !wxGetTopLevelParent(this)->IsBeingDeleted() && zoom_field->IsModified()) CommitZoom();
		event.Skip();
	});
	zoom_field->Bind(wxEVT_KEY_DOWN, [this](wxKeyEvent& event) {
		int key = event.GetKeyCode();
		if (key == WXK_ESCAPE) {
			SyncZoom();
			canvas.SetFocus();
		}
		else if (key == WXK_UP || key == WXK_DOWN) {
			StepZoom(canvas, key == WXK_UP);
			zoom_field->SelectAll();
		}
		else event.Skip();
	});
	auto *out = IconButton(zoom_bar, MakeSvgIcon(R"(<path d="M3 18l8-12 10 12z" fill="#ccc"/>)", FromDIP(13)),
		_("Zoom Out"), wxSize(21, 20));
	auto *in = IconButton(zoom_bar, MakeSvgIcon(R"(<path d="M1 19l5-8 3 4 6-10 8 14z" fill="#ccc"/>)", FromDIP(19)),
		_("Zoom In"), wxSize(23, 20));
	out->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { StepZoom(canvas, false); });
	in->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { StepZoom(canvas, true); });
	zoom_slider = new EditorSlider(zoom_bar, ZoomStep(1), 0, 1000);
	zoom_slider->SetName(_("Zoom (%)"));
	zoom_slider->Bind(wxEVT_SLIDER, [this](wxCommandEvent& event) {
		int pos = event.GetInt();
		canvas.SetZoom(pos == ZoomStep(1) ? 1. : minimum_zoom * std::pow(zoom_ratio, pos / 1000.));
	});
	auto *row = new wxBoxSizer(wxHORIZONTAL);
	row->Add(zoom_field, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(5));
	row->Add(out, 0, wxALIGN_CENTER_VERTICAL);
	row->Add(zoom_slider, 1, wxALIGN_CENTER_VERTICAL);
	row->Add(in, 0, wxALIGN_CENTER_VERTICAL);
	zoom_bar->SetSizer(row);
}

void InspectorPanel::CommitZoom() {
	double percent;
	if (zoom_field->GetValue().BeforeFirst('%').Trim().ToDouble(&percent) && std::isfinite(percent))
		canvas.SetZoom(percent / 100);
	SyncZoom();
}

void InspectorPanel::SyncZoom() {
	double zoom = canvas.GetZoom();
	auto value = wxString::Format("%g%%", std::round(zoom * 10000) / 100);
	if (value != zoom_field->GetValue()) zoom_field->ChangeValue(value);
	zoom_field->DiscardEdits();
	int position = ZoomStep(zoom);
	if (position != zoom_slider->GetValue()) zoom_slider->SetValue(position);
}

wxRect InspectorPanel::ImageRect() const {
	auto size = body->GetClientSize();
	int pad = FromDIP(7);
	auto *doc = canvas.doc_;
	if (!doc || size.x <= 2 * pad || size.y <= 2 * pad) return {};
	double ratio = std::min(double(size.x - 2 * pad) / doc->width, double(size.y - 2 * pad) / doc->height);
	int w = std::max(1, wxRound(doc->width * ratio));
	int h = std::max(1, wxRound(doc->height * ratio));
	return {(size.x - w) / 2, (size.y - h) / 2, w, h};
}

wxRect InspectorPanel::ViewRect(wxRect image) const {
	auto vp = canvas.ViewportRect();
	double rx = image.width / (canvas.doc_->width * canvas.zoom_);
	double ry = image.height / (canvas.doc_->height * canvas.zoom_);
	wxRect frame(image.x - wxRound(rx * canvas.pan_x_), image.y - wxRound(ry * canvas.pan_y_),
		std::max(1, wxRound(rx * vp.width)), std::max(1, wxRound(ry * vp.height)));
	return frame.Intersect(image);
}

void InspectorPanel::DrawNavigator(wxDC& dc) {
	auto image = ImageRect();
	auto const& pixels = canvas.display_img_;
	if (image.IsEmpty() || !pixels.IsOk()) return;
	if (!thumbnail.IsOk() || thumbnail.GetSize() != image.GetSize()) {
		// Bilinear resampling visits only four source pixels per thumbnail pixel.
		thumbnail = wxBitmap(pixels.Scale(image.width, image.height, wxIMAGE_QUALITY_BILINEAR));
	}
	dc.DrawBitmap(thumbnail, image.GetPosition());
	dc.SetBrush(*wxTRANSPARENT_BRUSH);
	dc.SetPen(wxPen(kInputBg));
	dc.DrawRectangle(wxRect(image).Inflate(1));
	dc.SetPen(wxPen(wxColour(245, 40, 38), FromDIP(2)));
	dc.DrawRectangle(ViewRect(image));
	if (box_zoom) {
		dc.SetPen(wxPen(*wxWHITE, 1, wxPENSTYLE_SHORT_DASH));
		dc.DrawRectangle(wxRect(grab, drag));
	}
}

void InspectorPanel::Navigate(wxMouseEvent& event) {
	if (!event.LeftDown() && !body->HasCapture()) return;
	auto image = ImageRect();
	if (image.IsEmpty()) {
		if (body->HasCapture()) body->ReleaseMouse();
		box_zoom = false;
		return;
	}
	auto pos = event.GetPosition();
	double dx = double(canvas.doc_->width) / image.width;
	double dy = double(canvas.doc_->height) / image.height;
	if (event.LeftDown()) {
		if (!image.Contains(pos) || body->HasCapture()) return;
		body->CaptureMouse();
		grab = pos;
		box_zoom = event.CmdDown();
		original_x = canvas.pan_x_;
		original_y = canvas.pan_y_;
		if (!ViewRect(image).Contains(pos)) {
			auto vp = canvas.ViewportRect();
			original_x = vp.width * .5 - (pos.x - image.x + .5) * dx * canvas.zoom_;
			original_y = vp.height * .5 - (pos.y - image.y + .5) * dy * canvas.zoom_;
		}
	}
	if (event.LeftUp()) body->ReleaseMouse();
	if (box_zoom) {
		drag = {std::clamp(pos.x, image.x, image.GetRight()), std::clamp(pos.y, image.y, image.GetBottom())};
		if (event.LeftUp()) {
			box_zoom = false;
			wxRect box(grab, drag);
			canvas.ZoomToBounds({int((box.x - image.x) * dx), int((box.y - image.y) * dy),
				std::max(1, wxRound(box.width * dx)), std::max(1, wxRound(box.height * dy))});
		}
	}
	else {
		canvas.pan_x_ = original_x - (pos.x - grab.x) * dx * canvas.zoom_;
		canvas.pan_y_ = original_y - (pos.y - grab.y) * dy * canvas.zoom_;
		canvas.ClampPan();
		canvas.Refresh(false);
	}
	body->Refresh(false);
}

// Work only while visible, yielding between bounded strips. Repainting the
// plot, selecting another channel and dragging a level range all reuse bins.
void InspectorPanel::ScanHistogram(Document const& doc) {
	int input = source->GetSelection();
	if (input == Selected && !doc.selection.active) return;
	if (canvas.HasCapture() || doc.stroke.active || doc.previewing_filter) {
		rows = 0;
		bins = {};
		timer.StartOnce(100);
		return;
	}
	using namespace std::chrono;
	auto deadline = steady_clock::now() + milliseconds(5);
	int block = std::clamp(65536 / doc.width, 1, 256);
	while (rows < doc.height) {
		int height = std::min(block, doc.height - rows);
		auto data = Pixels(doc, {0, rows, doc.width, height}, input);
		if (data.empty()) return;
		auto *mask = input == Selected ? doc.selection.alpha.data() + size_t(rows) * doc.width : nullptr;
		for (size_t i = 0; i < data.size(); i += 4) {
			auto *pixel = data.data() + i;
			unsigned weight = mask ? mask[i / 4] : 255;
			bins[Alpha][pixel[3]] += weight;
			if (!pixel[3] || !weight) continue;
			bins[Red][pixel[0]] += weight;
			bins[Green][pixel[1]] += weight;
			bins[Blue][pixel[2]] += weight;
			bins[Luminosity][Gray(pixel[0], pixel[1], pixel[2])] += weight;
		}
		rows += height;
		if (steady_clock::now() >= deadline) break;
	}
	if (rows < doc.height) timer.StartOnce(1);
}

wxRect InspectorPanel::PlotRect() const {
	int pad = FromDIP(8);
	auto size = body->GetClientSize();
	int footer = std::max(FromDIP(70), 4 * GetCharHeight() + FromDIP(14));
	return {pad, pad, std::max(1, size.x - 2 * pad), std::max(1, size.y - footer - pad)};
}

void InspectorPanel::PickLevel(wxMouseEvent& event) {
	auto plot = PlotRect();
	bool inside = plot.Contains(event.GetPosition());
	int at = std::clamp(wxRound((event.GetX() - plot.x) * 255. / std::max(1, plot.width - 1)), 0, 255);
	if (event.LeftDown() && inside && !body->HasCapture()) {
		hover_level = -1;
		first_level = at;
		body->CaptureMouse();
	}
	else if (!body->HasCapture()) {
		int hover = inside ? at : -1;
		if (first_level >= 0 || hover == hover_level) return;
		hover_level = hover;
		body->Refresh(false);
		return;
	}
	last_level = at;
	if (event.LeftUp()) body->ReleaseMouse();
	body->Refresh(false);
}

namespace {

void Pair(wxDC& dc, wxRect rect, wxString const& label, wxString const& value) {
	dc.SetTextForeground(kTextPrimary);
	dc.DrawLabel(value, rect, wxALIGN_CENTER_VERTICAL | wxALIGN_RIGHT);
	rect.width -= dc.GetTextExtent(value).x + 3;
	if (rect.width <= 0) return;
	dc.SetTextForeground(kTextMuted);
	dc.DrawLabel(wxControl::Ellipsize(label, dc, wxELLIPSIZE_END, rect.width), rect, wxALIGN_CENTER_VERTICAL);
}

wxString Count(double value) {
	if (std::abs(value - std::round(value)) < .005 || value >= 1000000.) return wxString::Format("%.0f", value);
	return wxString::Format("%.2f", value);
}

} // namespace

void InspectorPanel::DrawHistogram(wxDC& dc) {
	wxRect plot = PlotRect();
	dc.SetPen(wxPen(kPanelBorder));
	dc.SetBrush(wxBrush(kInputBg));
	dc.DrawRectangle(wxRect(plot).Inflate(1));
	if (source->GetSelection() == Selected && !canvas.doc_->selection.active) {
		dc.DrawLabel(_("No selection"), plot, wxALIGN_CENTER);
		return;
	}
	int selected = channel->GetSelection();
	bool combined = selected == Combined || selected == Colors;
	int lo = std::min(first_level, last_level), hi = std::max(first_level, last_level);
	int start = lo < 0 ? 0 : lo, end = hi < 0 ? 255 : hi;
	std::array<double, 256> values;
	double sum = 0, squares = 0, total = 0, count = 0, peak = 0;
	for (int level = 0; level < 256; ++level) {
		double amount = combined ? (bins[Red][level] + bins[Green][level] + bins[Blue][level]) / 3. : bins[selected][level];
		values[level] = amount;
		if (selected == Colors) amount = std::max({bins[Red][level], bins[Green][level], bins[Blue][level]});
		peak = std::max(peak, amount);
		total += values[level];
		if (level < start || level > end) continue;
		count += values[level];
		sum += level * values[level];
		squares += level * level * values[level];
	}
	if (lo >= 0 || hover_level >= 0) {
		int left = plot.x + (hover_level >= 0 ? hover_level : start) * plot.width / 256;
		int right = plot.x + ((hover_level >= 0 ? hover_level : end) + 1) * plot.width / 256;
		dc.SetBrush(wxBrush(kPanelRowSel));
		dc.SetPen(*wxTRANSPARENT_PEN);
		dc.DrawRectangle(left, plot.y, std::max(1, right - left), plot.height);
	}
	// Compress large spikes while keeping empty levels at the baseline.
	double scale = (plot.height - 1) / std::log1p(std::max(1., peak / 255));
	auto height = [&](double n) { return n > 0 ? std::max(1, wxRound(std::log1p(n / 255) * scale)) : 0; };
	// The three low bits specify which channels overlap at a given height.
	const wxPen pens[] = {wxPen(kTextPrimary), wxPen(wxColour(243, 86, 78)), wxPen(wxColour(96, 219, 113)),
		wxPen(wxColour(243, 214, 92)), wxPen(wxColour(89, 145, 245)), wxPen(wxColour(234, 100, 231)),
		wxPen(wxColour(74, 216, 231)), wxPen(kTextPrimary)};
	if (selected != Colors) dc.SetPen(pens[selected <= Blue ? 1 << selected : 0]);
	int bottom = plot.y + plot.height;
	for (int x = 0; x < plot.width; ++x) {
		int a = x * 256 / plot.width, b = std::max(a + 1, (x + 1) * 256 / plot.width);
		auto column = [&](auto const& levels) {
			return height(*std::max_element(levels.begin() + a, levels.begin() + b));
		};
		if (selected != Colors) {
			int size = column(values);
			if (!size) continue;
			dc.DrawLine(plot.x + x, bottom - size, plot.x + x, bottom);
			continue;
		}
		// Stack the three channel heights, colouring overlaps additively.
		int heights[] = {column(bins[Red]), column(bins[Green]), column(bins[Blue])};
		int previous = 0;
		for (;;) {
			int next = plot.height, mask = 0;
			for (int i = 0; i < 3; ++i) {
				if (heights[i] <= previous) continue;
				next = std::min(next, heights[i]);
				mask |= 1 << i;
			}
			if (!mask) break;
			dc.SetPen(pens[mask]);
			dc.DrawLine(plot.x + x, bottom - next, plot.x + x, bottom - previous);
			previous = next;
		}
	}
	if (timer.IsRunning()) {
		dc.SetPen(wxPen(kAccentBlue, FromDIP(2)));
		dc.DrawLine(plot.x, bottom, plot.x + plot.width * rows / canvas.doc_->height, bottom);
	}
	double mean = count ? sum / count : 0;
	double dev = count ? std::sqrt(std::max(0., squares / count - mean * mean)) : 0;
	double cumulative = 0;
	int median = start;
	for (; median < end; ++median) {
		cumulative += values[median];
		if (cumulative >= count / 2) break;
	}
	int half = plot.width / 2, gap = FromDIP(6);
	int h = std::max(FromDIP(14), GetCharHeight() + 1);
	auto stat = [&](int col, int line, wxString const& label, wxString const& text) {
		Pair(dc, {plot.x + col * (half + gap), bottom + gap + h * line, half - gap, h}, label, text);
	};
	dc.SetFont(EditorFont(this, 10));
	wxString level = wxString::Format("%d", start);
	if (start != end) level += wxString::Format("-%d", end);
	stat(0, 0, _("Mean"), count ? wxString::Format("%.2f", mean) : wxString("-"));
	stat(0, 1, _("Std Dev"), count ? wxString::Format("%.2f", dev) : wxString("-"));
	stat(0, 2, _("Median"), count ? wxString::Format("%d", median) : wxString("-"));
	stat(0, 3, _("Pixels"), Count(total / 255));
	if (hover_level >= 0) {
		level = wxString::Format("%d", hover_level);
		count = values[hover_level];
	}
	stat(1, 0, _("Level"), level);
	stat(1, 1, _("Count"), Count(count / 255));
	stat(1, 2, _("Share"), wxString::Format("%.2f%%", total ? 100 * count / total : 0.));
}

void InspectorPanel::DrawInfo(wxDC& dc) {
	auto size = body->GetClientSize();
	int pad = FromDIP(9), half = size.x / 2;
	int line = std::max(GetCharHeight(), std::min(FromDIP(20), (size.y - pad * 4) / 8));
	auto field = [&](int col, int row, wxString const& key, wxString const& value) {
		int y = pad + row * line + (row >= 4 ? pad : 0);
		Pair(dc, {col * half + pad, y, half - 2 * pad, line}, key, value);
	};
	int split = pad + 4 * line + pad / 2;
	dc.SetPen(wxPen(kPanelBorder));
	dc.DrawLine(half, pad, half, split + pad / 2 + 2 * line);
	dc.DrawLine(pad, split, size.x - pad, split);
	auto *doc = canvas.doc_;
	bool valid = pointer.x >= 0 && pointer.y >= 0 && pointer.x < doc->width && pointer.y < doc->height;
	RGBA c = sample.value_or(RGBA{});
	float hue, saturation, brightness;
	RgbToHsv(c.r / 255.f, c.g / 255.f, c.b / 255.f, hue, saturation, brightness);
	auto readout = [&](int n, wxString const& unit = {}) {
		return sample && c.a ? wxString::Format("%d", n) + unit : wxString("-");
	};
	field(0, 0, "R", readout(c.r));
	field(0, 1, "G", readout(c.g));
	field(0, 2, "B", readout(c.b));
	field(0, 3, _("Alpha"), sample ? wxString::Format("%d", c.a) : wxString("-"));
	field(1, 0, "H", readout(wxRound(hue * 360) % 360, wxString::FromUTF8("°")));
	field(1, 1, "S", readout(wxRound(saturation * 100), "%"));
	field(1, 2, "B", readout(wxRound(brightness * 100), "%"));
	field(1, 3, _("Gray"), readout(Gray(c.r, c.g, c.b)));
	field(0, 4, "X", valid ? wxString::Format("%d px", pointer.x) : wxString("-"));
	field(0, 5, "Y", valid ? wxString::Format("%d px", pointer.y) : wxString("-"));
	field(1, 4, "W", wxString::Format("%d px", doc->width));
	field(1, 5, "H", wxString::Format("%d px", doc->height));
	int y = 3 * pad + 6 * line;
	wxRect swatch(pad, y, 2 * line, line);
	dc.SetBrush(wxBrush(sample && c.a ? wxColour(c.r, c.g, c.b) : kInputBg));
	dc.DrawRectangle(swatch);
	dc.SetTextForeground(kTextPrimary);
	wxString text = sample && c.a ? Hex(c) : wxString("-");
	if (!doc->selection.active && source->GetSelection() == Selected) text = _("No selection");
	dc.DrawLabel(text, {swatch.GetRight() + pad, y, half, line}, wxALIGN_CENTER_VERTICAL);
	dc.SetTextForeground(kTextMuted);
	dc.DrawLabel(wxString::Format("%d ppi", doc->dpi), {half, y, half - pad, line}, wxALIGN_RIGHT | wxALIGN_CENTER_VERTICAL);
}

void InspectorPanel::ColorMenu(wxPoint where) {
	if (timer.IsRunning()) { timer.Stop(); Tick(); }
	if (!sample || !sample->a) return;
	auto c = *sample;
	EditorMenu menu;
	menu.Append(1, _("Set Foreground Color"));
	menu.Append(2, _("Set Background Color"));
	menu.AppendSeparator();
	menu.Append(3, _("Copy Color's Hex Code"));
	menu.Append(4, _("Copy Color as HTML"));
	menu.Append(5, _("Copy Color as RGB"));
	int action = body->GetPopupMenuSelectionFromUser(menu, where);
	if (action == 1 || action == 2) {
		if (!canvas.opts_) return;
		c.a = 255;
		if (action == 1) canvas.opts_->fg = c;
		else canvas.opts_->bg = c;
		if (refresh) refresh();
	}
	else if (action >= 3 && action <= 5) {
		wxString text = Hex(c);
		if (action == 3) text = text.Mid(1);
		if (action == 5) text = wxString::Format("rgb(%d, %d, %d)", c.r, c.g, c.b);
		if (!wxTheClipboard) return;
		wxClipboardLocker clipboard;
		if (!clipboard || !wxTheClipboard->SetData(new wxTextDataObject(text)))
			wxMessageBox(_("Could not copy the sampled color to the clipboard."), _("Info"), wxOK | wxICON_ERROR, this);
	}
}

} // namespace image_editor::ui
