// Copyright (c) 2026, Aegisub-smzase contributors
// Distributed under the same ISC license as image_editor_canvas.h.

#include "image_editor_view.h"
#include "image_editor_canvas.h"
#include "image_editor_controls.h"
#include "image_editor_dialogs.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <wx/dcmemory.h>
#include <wx/dialog.h>
#include <wx/menu.h>
#include <wx/msgdlg.h>
#include <wx/stattext.h>

namespace image_editor::ui {
namespace {

void AddGuide(std::vector<int>& guides, int value) {
	if (std::find(guides.begin(), guides.end(), value) == guides.end()) guides.push_back(value);
}

// A guide is stored in document pixels. Rulers, the drag readout and numeric
// entry share the same scale, including the different X and Y percent bases.
constexpr auto ruler_labels = std::array{
	wxTRANSLATE("Pixels"), wxTRANSLATE("Inches"), wxTRANSLATE("Centimeters"),
	wxTRANSLATE("Millimeters"), wxTRANSLATE("Points"), wxTRANSLATE("Picas"), wxTRANSLATE("Percent")
};
constexpr auto ruler_suffixes = std::array{"px", "in", "cm", "mm", "pt", "pc", "%"};

} // namespace

wxArrayString RulerUnitNames(bool percent) {
	wxArrayString names;
	for (size_t i = 0; i < ruler_labels.size(); ++i) {
		if (!percent && i == size_t(RulerUnit::Percent)) continue;
		names.Add(wxGetTranslation(ruler_labels[i]));
	}
	return names;
}

double PixelsPerUnit(RulerUnit unit, int extent, int resolution) {
	double dpi = std::max(1, resolution);
	switch (unit) {
	case RulerUnit::Inches: return dpi;
	case RulerUnit::Centimeters: return dpi / 2.54;
	case RulerUnit::Millimeters: return dpi / 25.4;
	case RulerUnit::Points: return dpi / 72;
	case RulerUnit::Picas: return dpi / 6;
	case RulerUnit::Percent: return std::max(1, extent) / 100.0;
	default: return 1;
	}
}

namespace {

struct RulerTicks {
	double interval;
	int divisions;
};

RulerTicks TickSpacing(double screen_per_unit, int label_width, RulerUnit unit) {
	double wanted = label_width / screen_per_unit;
	double base = std::pow(10.0, std::floor(std::log10(wanted)));
	double major = base;
	for (int factor : {1, 2, 5, 10}) {
		major = base * factor;
		if (major >= wanted) break;
	}
	if (unit == RulerUnit::Pixels && major < 10)
		return {1, std::max(1, int(std::lround(major)))};
	int divisions = major * screen_per_unit >= label_width * 1.5 ? 10 : 5;
	return {major / divisions, divisions};
}

wxString FormatMeasure(double value) {
	wxString text = wxString::Format("%.5f", value);
	while (text.EndsWith("0")) text.RemoveLast();
	if (text.EndsWith(".") || text.EndsWith(",")) text.RemoveLast();
	return text;
}

int ReadMeasure(wxTextCtrl *field, RulerUnit unit, int extent, int dpi) {
	wxString text = field->GetValue().Trim().Trim(false).Lower();
	for (size_t i = 0; i < ruler_suffixes.size(); ++i) {
		if (text.EndsWith(ruler_suffixes[i], &text)) {
			unit = static_cast<RulerUnit>(i);
			text.Trim();
			break;
		}
	}
	double number = 0;
	if (!text.ToDouble(&number) && !text.ToCDouble(&number)) return -1;
	double pixels = number * PixelsPerUnit(unit, extent, dpi);
	if (!std::isfinite(pixels) || pixels < 0 || pixels >= extent + 0.5) return -1;
	return int(std::lround(pixels));
}

// Use the same replacement rules for the numeric dialog, drag and context
// menu. Accepting an unchanged position preserves order and undo history.
void PlaceGuide(std::vector<int>& xs, std::vector<int>& ys, bool was_vertical, int index,
	bool vertical, int position) {
	auto& source = was_vertical ? xs : ys;
	auto& target = vertical ? xs : ys;
	if (index >= 0 && index < int(source.size())) {
		if (was_vertical == vertical && source[index] == position) return;
		source.erase(source.begin() + index);
	}
	AddGuide(target, position);
}

class ViewDialog final : public wxDialog {
	wxFlexGridSizer *fields;
public:
	ViewDialog(wxWindow *parent, wxString const& title)
	: wxDialog(parent, wxID_ANY, title) {
		SetFont(EditorFont(parent, 11));
		SetBackgroundColour(kPanelBodyBg);
		SetForegroundColour(kTextPrimary);
		ApplyDarkTitleBar(this, kPanelBodyBg);
		auto *root = new wxBoxSizer(wxHORIZONTAL);
		fields = new wxFlexGridSizer(2, FromDIP(7), FromDIP(9));
		fields->AddGrowableCol(1);
		root->Add(fields, 1, wxALL | wxEXPAND, FromDIP(16));
		auto *buttons = new wxBoxSizer(wxVERTICAL);
		auto *ok = new EditorButton(this, wxID_OK, _("OK"), ButtonStyle::Primary, wxSize(80, 24));
		ok->SetDefault();
		buttons->Add(ok, 0, wxBOTTOM, FromDIP(7));
		buttons->Add(new EditorButton(this, wxID_CANCEL, _("Cancel"), ButtonStyle::Outline, wxSize(80, 24)));
		root->Add(buttons, 0, wxTOP | wxRIGHT | wxBOTTOM, FromDIP(16));
		SetSizer(root);
	}
	void Row(wxString const& title, wxWindow *field) {
		auto *label = new wxStaticText(this, wxID_ANY, title);
		label->SetForegroundColour(kTextPrimary);
		fields->Add(label, 0, wxALIGN_RIGHT | wxALIGN_CENTER_VERTICAL);
		fields->Add(field, 1, wxEXPAND);
	}
	EditorNumber *Number(wxString const& title, int low, int high, int value, wxString const& suffix = {}) {
		auto *field = new EditorNumber(this, low, high, value, wxSize(110, 22), suffix);
		Row(title, field);
		return field;
	}
	EditorCheck *Check(wxString const& title, bool enabled) {
		auto *field = new EditorCheck(this, wxID_ANY, title);
		field->SetValue(enabled);
		Row({}, field);
		return field;
	}
	wxTextCtrl *Measure(wxString const& title, double value = 0) {
		auto *field = new wxTextCtrl(this, wxID_ANY, FormatMeasure(value), wxDefaultPosition,
			FromDIP(wxSize(130, 22)), wxBORDER_NONE);
		field->SetBackgroundColour(kInputBg);
		field->SetForegroundColour(kTextPrimary);
		field->SetMargins(FromDIP(5), FromDIP(3));
		Row(title, field);
		return field;
	}
	EditorChoice *Choice(wxString const& title, wxArrayString const& labels, int index) {
		auto *field = new EditorChoice(this, labels, FromDIP(wxSize(130, 22)));
		field->SetSelection(index);
		Row(title, field);
		return field;
	}
	void Color(wxString const& title, RGBA& value, std::function<void()> changed = {}) {
		auto *swatch = new EditorButton(this, wxID_ANY, {}, ButtonStyle::Swatch, wxSize(72, 22));
		swatch->SetBackgroundColour(ToWx(value));
		swatch->Bind(wxEVT_BUTTON, [this, title, &value, swatch, changed](wxCommandEvent&) {
			if (auto choice = ShowPsColorPicker(this, title, value)) {
				value = *choice;
				swatch->SetBackgroundColour(ToWx(value));
				swatch->Refresh(false);
				if (changed) changed();
			}
		});
		Row(title, swatch);
	}
	bool Accept() {
		Fit();
		CentreOnParent();
		return ShowModal() == wxID_OK;
	}
};

bool GuideDialog(wxWindow *parent, Document& doc, CanvasView& view, PsCanvasPanel& canvas,
	bool layout, bool was_vertical = true, int index = -1) {
	ViewDialog dialog(parent, layout ? _("New Guide Layout") : index >= 0 ? _("Edit Guide") : _("New Guide"));
	EditorChoice *orientation = nullptr;
	EditorNumber *cols = nullptr, *rows = nullptr;
	wxTextCtrl *position = nullptr, *col_gap = nullptr, *row_gap = nullptr;
	wxTextCtrl *left = nullptr, *right = nullptr, *top = nullptr, *bottom = nullptr;
	EditorCheck *clear = nullptr;
	RulerUnit unit = layout || index >= 0 ? view.ruler_unit : RulerUnit::Percent;
	auto units = RulerUnitNames();
	auto *unit_choice = dialog.Choice(_("Units"), units, static_cast<int>(unit));
	if (layout) {
		cols = dialog.Number(_("Columns"), 0, 100, 3);
		col_gap = dialog.Measure(_("Column Gutter"));
		rows = dialog.Number(_("Rows"), 0, 100, 3);
		row_gap = dialog.Measure(_("Row Gutter"));
		left = dialog.Measure(_("Left Margin"));
		right = dialog.Measure(_("Right Margin"));
		top = dialog.Measure(_("Top Margin"));
		bottom = dialog.Measure(_("Bottom Margin"));
		clear = dialog.Check(_("Clear Existing Guides"), false);
	}
	else {
		orientation = dialog.Choice(_("Orientation"), {_("Vertical"), _("Horizontal")}, !was_vertical);
		auto const& guides = was_vertical ? doc.guides_x : doc.guides_y;
		double scale = PixelsPerUnit(unit, was_vertical ? doc.width : doc.height, doc.dpi);
		position = dialog.Measure(_("Position"), index >= 0 ? guides.at(index) / scale : 50);
		position->SetFocus();
		position->SelectAll();
	}
	auto *preview = dialog.Check(_("Preview"), true);
	unit_choice->Bind(wxEVT_COMBOBOX, [&](wxCommandEvent& ev) {
		auto next = static_cast<RulerUnit>(unit_choice->GetSelection());
		auto convert = [&](wxTextCtrl *field, int extent) {
			int px = ReadMeasure(field, unit, extent, doc.dpi);
			if (px >= 0) field->ChangeValue(FormatMeasure(px / PixelsPerUnit(next, extent, doc.dpi)));
		};
		if (layout) {
			for (auto *field : {left, right, col_gap}) convert(field, doc.width);
			for (auto *field : {top, bottom, row_gap}) convert(field, doc.height);
		}
		else convert(position, orientation->GetSelection() == 0 ? doc.width : doc.height);
		unit = next;
		ev.Skip();
	});
	auto calculate = [&]() {
		bool keep = !clear || !clear->GetValue();
		view.preview_x = keep ? doc.guides_x : std::vector<int>();
		view.preview_y = keep ? doc.guides_y : std::vector<int>();
		if (!layout) {
			bool vertical = orientation->GetSelection() == 0;
			int extent = vertical ? doc.width : doc.height;
			int value = ReadMeasure(position, unit, extent, doc.dpi);
			if (value < 0) return false;
			PlaceGuide(view.preview_x, view.preview_y, was_vertical, index, vertical, value);
			return true;
		}
		auto divide = [&](std::vector<int>& guides, int extent, int count, wxTextCtrl *gutter,
			wxTextCtrl *start, wxTextCtrl *end) {
			int gap = count > 1 ? ReadMeasure(gutter, unit, extent, doc.dpi) : 0;
			int a = ReadMeasure(start, unit, extent, doc.dpi);
			int b = ReadMeasure(end, unit, extent, doc.dpi);
			if (gap < 0 || a < 0 || b < 0 || a + b >= extent) return false;
			if (a) AddGuide(guides, a);
			if (b) AddGuide(guides, extent - b);
			if (!count) return true;
			int space = extent - a - b - gap * (count - 1);
			if (space < count) return false;
			for (int i = 1; i < count; ++i) {
				int edge = a + int(std::lround(double(space) * i / count)) + (i - 1) * gap;
				AddGuide(guides, edge);
				if (gap) AddGuide(guides, edge + gap);
			}
			return true;
		};
		return divide(view.preview_x, doc.width, cols->GetValue(), col_gap, left, right) &&
			divide(view.preview_y, doc.height, rows->GetValue(), row_gap, top, bottom);
	};
	auto update = [&] {
		if (layout) {
			col_gap->Enable(cols->GetValue() > 1);
			row_gap->Enable(rows->GetValue() > 1);
		}
		view.preview_layout = preview->GetValue() && calculate();
		canvas.Refresh(false);
	};
	// Dialog owns the controls. Keep their callbacks alive only during the modal loop.
	dialog.Bind(wxEVT_TEXT, [&](wxCommandEvent& ev) { update(); ev.Skip(); });
	dialog.Bind(wxEVT_SPINCTRL, [&](wxSpinEvent& ev) { update(); ev.Skip(); });
	dialog.Bind(wxEVT_COMBOBOX, [&](wxCommandEvent& ev) { update(); ev.Skip(); });
	dialog.Bind(wxEVT_CHECKBOX, [&](wxCommandEvent& ev) { update(); ev.Skip(); });
	update();
	bool changed = false;
	while (dialog.Accept()) {
		if (!calculate()) {
			wxMessageBox(_("Guide positions, margins and gutters must fit inside the canvas."),
				dialog.GetTitle(), wxOK | wxICON_INFORMATION, &dialog);
			continue;
		}
		changed = view.preview_x != doc.guides_x || view.preview_y != doc.guides_y;
		doc.guides_x = std::move(view.preview_x);
		doc.guides_y = std::move(view.preview_y);
		view.guides = view.extras = true;
		break;
	}
	view.preview_layout = false;
	view.preview_x.clear();
	view.preview_y.clear();
	return changed;
}

} // namespace

void AppendViewCommands(wxMenu& menu, PsCanvasPanel& canvas, Document const *doc) {
	auto const& view = canvas.GetView();
	auto add = [doc](wxMenu& target, int id, wxString const& label, bool enabled = true) {
		target.Append(id, label)->Enable(doc && enabled);
	};
	auto check = [doc](wxMenu& target, int id, wxString const& label, bool checked) {
		auto *item = target.AppendCheckItem(id, label);
		item->Check(checked);
		item->Enable(doc != nullptr);
	};
	menu.AppendSeparator();
	add(menu, ViewZoom200, _("200%"));
	add(menu, ViewZoomCustom, _("Zoom To..."));
	add(menu, ViewZoomSelection, _("Zoom to Selection"), doc && doc->selection.active);
	add(menu, ViewCenter, _("Center on Screen"));
	check(menu, ViewScrubbyZoom, _("Scrubby Zoom"), view.scrubby_zoom);
	menu.AppendSeparator();
	check(menu, ViewExtras, _("Extras\tCtrl+H"), view.extras);
	auto *show = new EditorMenu;
	check(*show, ViewSelectionEdges, _("Selection Edges"), view.selection_edges);
	check(*show, ViewTargetPath, _("Target Path\tCtrl+Shift+H"), view.target_path);
	check(*show, ViewPixelGrid, _("Pixel Grid"), view.pixel_grid);
	check(*show, ViewGuides, _("Guides\tCtrl+;"), view.guides);
	check(*show, ViewSmartGuides, _("Smart Guides"), view.smart);
	menu.AppendSubMenu(show, _("Show"))->Enable(doc != nullptr);
	add(menu, ViewGridOptions, _("Grid Settings..."));
	check(menu, ViewSnap, _("Snap\tCtrl+Shift+;"), view.snap);
	auto *snap = new EditorMenu;
	check(*snap, ViewSnapGuides, _("Guides"), view.snap_guides);
	check(*snap, ViewSnapGrid, _("Grid"), view.snap_grid);
	check(*snap, ViewSnapLayers, _("Layers"), view.snap_layers);
	check(*snap, ViewSnapDocument, _("Document Bounds"), view.snap_document);
	menu.AppendSubMenu(snap, _("Snap To"))->Enable(doc != nullptr);
	menu.AppendSeparator();
	check(menu, ViewLockGuides, _("Lock Guides\tCtrl+Alt+;"), view.locked);
	add(menu, ViewClearGuides, _("Clear Guides"), !view.locked && doc && (!doc->guides_x.empty() || !doc->guides_y.empty()));
	add(menu, ViewNewGuide, _("New Guide..."), !view.locked);
	add(menu, ViewNewLayout, _("New Guide Layout..."), !view.locked);
	add(menu, ViewGuidesFromLayer, _("New Guides from Layer"), !view.locked && doc && doc->ActiveLayer());
	add(menu, ViewGuideOptions, _("Guide Options..."));
	menu.AppendSeparator();
	check(menu, ViewQuickMask, _("Edit in Quick Mask Mode\tQ"), view.quick_mask);
	add(menu, ViewMaskOptions, _("Quick Mask Options..."));
}

bool HandleViewCommand(int id, wxWindow *parent, PsCanvasPanel& canvas, Document& doc,
	std::function<void()> const& refresh) {
	if (id < ViewQuickMask || id > ViewGuideOptions) return false;
	auto& view = canvas.view_;
	if (canvas.HasCapture()) return true;
	auto toggle = [&](bool& flag) { flag = !flag || !view.extras; view.extras = true; };
	char const *history = nullptr;
	switch (id) {
	case ViewQuickMask: canvas.SetQuickMask(!view.quick_mask); break;
	case ViewExtras: view.extras = !view.extras; break;
	case ViewSelectionEdges: toggle(view.selection_edges); break;
	case ViewTargetPath: toggle(view.target_path); break;
	case ViewGuides: toggle(view.guides); break;
	case ViewSmartGuides: toggle(view.smart); break;
	case ViewPixelGrid: toggle(view.pixel_grid); break;
	case ViewLockGuides: view.locked = !view.locked; break;
	case ViewSnap: view.snap = !view.snap; break;
	case ViewSnapGuides: view.snap_guides = !view.snap_guides; break;
	case ViewSnapDocument: view.snap_document = !view.snap_document; break;
	case ViewSnapLayers: view.snap_layers = !view.snap_layers; break;
	case ViewSnapGrid: view.snap_grid = !view.snap_grid; break;
	case ViewScrubbyZoom: view.scrubby_zoom = !view.scrubby_zoom; break;
	case ViewCenter: {
		auto vp = canvas.ViewportRect();
		canvas.pan_x_ = (vp.width - doc.width * canvas.zoom_) * 0.5;
		canvas.pan_y_ = (vp.height - doc.height * canvas.zoom_) * 0.5;
		canvas.ClampPan();
		break;
	}
	case ViewZoom200: canvas.SetZoom(2.0); break;
	case ViewZoomSelection: canvas.ZoomToBounds(doc.selection.Bounds()); break;
	case ViewZoomCustom:
		if (auto zoom = ShowPixelAmountDialog(parent, _("Zoom To"), _("Zoom (%)"), int(std::lround(canvas.zoom_ * 100)), 5, 3200))
			canvas.SetZoom(*zoom / 100.0);
		break;
	case ViewGridOptions: {
		ViewDialog dialog(parent, _("Grid Settings"));
		auto *interval = dialog.Number(_("Gridline Every"), 1, 8192, view.grid_interval, " px");
		auto *subdivisions = dialog.Number(_("Subdivisions"), 1, 64, view.grid_subdivisions);
		if (dialog.Accept()) {
			view.grid_interval = interval->GetValue();
			view.grid_subdivisions = subdivisions->GetValue();
			canvas.SetShowGrid(true);
		}
		break;
	}
	case ViewMaskOptions: {
		ViewDialog dialog(parent, _("Quick Mask Options"));
		auto *mode = dialog.Choice(_("Color Indicates"), {_("Masked Areas"), _("Selected Areas")}, view.mask_selected);
		RGBA color = canvas.mask_color_;
		dialog.Color(_("Quick Mask Color"), color);
		auto *opacity = dialog.Number(_("Opacity"), 1, 100, view.mask_opacity, "%");
		if (dialog.Accept()) {
			canvas.mask_color_ = color;
			view.mask_selected = mode->GetSelection() == 1;
			view.mask_opacity = opacity->GetValue();
			if (view.quick_mask) canvas.RebuildComposite();
		}
		break;
	}
	case ViewGuideOptions: {
		ViewDialog dialog(parent, _("Guide Options"));
		auto guide_color = view.guide_color;
		auto smart_color = view.smart_color;
		bool dashed = view.dashed_guides;
		dialog.Color(_("Guide Color"), view.guide_color, [&] { canvas.Refresh(false); });
		dialog.Color(_("Smart Guide Color"), view.smart_color, [&] { canvas.Refresh(false); });
		auto *style = dialog.Choice(_("Style"), {_("Lines"), _("Dashed Lines")}, dashed);
		style->Bind(wxEVT_COMBOBOX, [&](wxCommandEvent&) {
			view.dashed_guides = style->GetSelection() == 1;
			canvas.Refresh(false);
		});
		if (!dialog.Accept()) {
			view.guide_color = guide_color;
			view.smart_color = smart_color;
			view.dashed_guides = dashed;
		}
		break;
	}
	case ViewClearGuides:
		if (!view.locked && (!doc.guides_x.empty() || !doc.guides_y.empty())) {
			doc.guides_x.clear();
			doc.guides_y.clear();
			history = "Clear Guides";
		}
		break;
	case ViewNewGuide: case ViewNewLayout:
		if (!view.locked && GuideDialog(parent, doc, view, canvas, id == ViewNewLayout))
			history = id == ViewNewLayout ? "New Guide Layout" : "New Guide";
		break;
	case ViewGuidesFromLayer: {
		if (view.locked || !doc.ActiveLayer()) break;
		auto bounds = TransformContentBounds(*doc.ActiveLayer());
		if (bounds.Empty()) break;
		auto count = doc.guides_x.size() + doc.guides_y.size();
		for (int value : {bounds.x, bounds.Right()})
			if (value >= 0 && value <= doc.width) AddGuide(doc.guides_x, value);
		for (int value : {bounds.y, bounds.Bottom()})
			if (value >= 0 && value <= doc.height) AddGuide(doc.guides_y, value);
		if (count != doc.guides_x.size() + doc.guides_y.size()) history = "New Guides from Layer";
		view.guides = view.extras = true;
		break;
	}
	}
	if (history) {
		doc.PushHistory(history);
		if (refresh) refresh();
	}
	canvas.Refresh(false);
	canvas.SetFocus();
	return true;
}

void PsCanvasPanel::ZoomToBounds(RectI bounds) {
	if (bounds.Empty()) return;
	auto vp = ViewportRect();
	int margin = FromDIP(12);
	double width = double(std::max(1, vp.width - margin * 2)) / bounds.w;
	double height = double(std::max(1, vp.height - margin * 2)) / bounds.h;
	SetZoom(std::min(width, height));
	pan_x_ = vp.width * 0.5 - (bounds.x + bounds.w * 0.5) * zoom_;
	pan_y_ = vp.height * 0.5 - (bounds.y + bounds.h * 0.5) * zoom_;
	ClampPan();
	Refresh(false);
}

void PsCanvasPanel::MoveSelection(int dx, int dy) {
	auto& mask = doc_->selection;
	if (!mask.active || (!dx && !dy)) return;
	int count = mask.width - std::abs(dx);
	std::vector<uint8_t> moved(mask.alpha.size(), 0);
	if (count > 0) {
		for (int y = std::max(0, -dy); y < std::min(mask.height, mask.height - dy); ++y) {
			size_t pos = static_cast<size_t>(y) * mask.width + std::max(0, -dx);
			size_t dest = static_cast<size_t>(y + dy) * mask.width + std::max(0, dx);
			std::copy_n(mask.alpha.data() + pos, count, moved.data() + dest);
		}
	}
	if (mask.alpha == moved) return;
	mask.alpha = std::move(moved);
	if (IsQuickMask()) {
		CommitMaskChange();
		return;
	}
	mask.UpdateActiveFlag();
	doc_->PushHistory("Move Selection");
	RebuildSelectionOutline();
	if (cb_.on_document_changed) cb_.on_document_changed();
	Refresh(false);
}

bool PsCanvasPanel::HandleViewKey(wxKeyEvent& ev) {
	if (!doc_ || !opts_) return false;
	int key = ev.GetKeyCode();
	if (key == WXK_ESCAPE && view_drag_ != ViewDrag::None) {
		CancelViewDrag();
		return true;
	}
	if (HasCapture()) return view_drag_ != ViewDrag::None && key != WXK_SHIFT && key != WXK_ALT && key != WXK_CONTROL;
	bool ctrl = ev.CmdDown(), shift = ev.ShiftDown(), alt = ev.AltDown();
	int id = 0;
	if (ctrl && !alt && key == 'H') id = shift ? ViewTargetPath : ViewExtras;
	if (ctrl && (key == ';' || key == ':')) id = alt ? ViewLockGuides : shift ? ViewSnap : ViewGuides;
	if (!ctrl && !alt && key == 'Q') id = ViewQuickMask;
	if (id) return HandleViewCommand(id, this, *this, *doc_, cb_.on_document_changed);
	if (EditingChannel() && (key == WXK_DELETE || key == WXK_BACK || (key == 'I' && ctrl && !shift && !alt))) {
		auto channel = std::make_shared<SelectionMask>(*doc_->saved_selections.at(doc_->visible_alpha_channel));
		RGBA color = alt ? opts_->fg : opts_->bg;
		int gray = (299 * color.r + 587 * color.g + 114 * color.b + 500) / 1000;
		for (size_t i = 0; i < channel->alpha.size(); ++i) {
			int a = channel->alpha[i];
			int strength = doc_->selection.active ? doc_->selection.alpha[i] : 255;
			int target = key == 'I' ? 255 - a : gray;
			channel->alpha[i] = static_cast<uint8_t>((target * strength + a * (255 - strength) + 127) / 255);
		}
		WriteChannel(std::move(channel));
		return true;
	}
	if (IsQuickMask()) {
		if (key == WXK_ESCAPE) { SetQuickMask(false); return true; }
		if (key == 'I' && ctrl && !shift && !alt) { FillQuickMask({}, true); return true; }
		if (!ctrl && !alt && (key == WXK_UP || key == WXK_DOWN || key == WXK_LEFT || key == WXK_RIGHT)) {
			int step = shift ? 10 : 1;
			int dx = key == WXK_LEFT ? -step : key == WXK_RIGHT ? step : 0;
			int dy = key == WXK_UP ? -step : key == WXK_DOWN ? step : 0;
			MoveSelection(dx, dy);
			return true;
		}
		if (key == WXK_DELETE || key == WXK_BACK) {
			FillQuickMask(alt ? opts_->fg : opts_->bg);
			return true;
		}
	}
	if (ctrl) return false;
	auto vp = ViewportRect();
	if (key == WXK_HOME || key == WXK_END) {
		pan_x_ = key == WXK_HOME ? 0 : vp.width - doc_->width * zoom_;
		pan_y_ = key == WXK_HOME ? 0 : vp.height - doc_->height * zoom_;
	}
	else if (key == WXK_PAGEUP || key == WXK_PAGEDOWN) {
		double delta = (key == WXK_PAGEUP ? 1 : -1) * (shift ? 0.1 : 0.9);
		if (alt) pan_x_ += delta * vp.width;
		else pan_y_ += delta * vp.height;
	}
	else return false;
	ClampPan();
	Refresh(false);
	return true;
}

int PsCanvasPanel::GridStep() const {
	int minor = std::max(1, int(std::lround(double(view_.grid_interval) / view_.grid_subdivisions)));
	return minor * zoom_ < FromDIP(5) ? view_.grid_interval : minor;
}

void PsCanvasPanel::PaintRulers(wxDC& dc, wxSize sz) {
	int r = ruler_size_;
	if (sz.x <= r || sz.y <= r) return;
	auto draw = [&](wxBitmap& bitmap, bool vertical, int length, double offset, double& cached_scale) {
		double scale = doc_ ? PixelsPerUnit(view_.ruler_unit, vertical ? doc_->height : doc_->width, doc_->dpi) : 0;
		wxSize size = vertical ? wxSize(r, length) : wxSize(length, r);
		if (bitmap.IsOk() && bitmap.GetSize() == size && cached_scale == scale) return;
		cached_scale = scale;
		bitmap = wxBitmap(size);
		wxMemoryDC ruler(bitmap);
		ClearPanel(ruler, kRulerBg);
		ruler.SetPen(wxPen(kPanelBorder));
		if (vertical) ruler.DrawLine(r - 1, 0, r - 1, length);
		else ruler.DrawLine(0, r - 1, length, r - 1);
		if (!doc_) return;
		ruler.SetFont(EditorFont(this, 9));
		ruler.SetTextForeground(kRulerText);
		ruler.SetPen(wxPen(kRulerTick));
		auto ticks = TickSpacing(scale * zoom_, FromDIP(48), view_.ruler_unit);
		double step = ticks.interval * scale * zoom_;
		int first = int(std::floor(-offset / step));
		for (int i = first; ; ++i) {
			int pos = r + int(std::lround(offset + i * step));
			if (pos >= length) break;
			if (pos < r) continue;
			bool major = i % ticks.divisions == 0;
			bool half = ticks.divisions == 10 && i % 5 == 0;
			int tick = major ? FromDIP(2) : r - FromDIP(half ? 8 : 5);
			if (vertical) ruler.DrawLine(tick, pos, r - 1, pos);
			else ruler.DrawLine(pos, tick, pos, r - 1);
			if (!major) continue;
			auto label = FormatMeasure(i * ticks.interval);
			if (vertical) ruler.DrawRotatedText(label, 1, pos + FromDIP(2) + ruler.GetTextExtent(label).x, 90.0);
			else ruler.DrawText(label, pos + FromDIP(2), 1);
		}
	};
	draw(horizontal_ruler_, false, sz.x, pan_x_, view_.ruler_scale_x);
	draw(vertical_ruler_, true, sz.y, pan_y_, view_.ruler_scale_y);
	dc.DrawBitmap(horizontal_ruler_, 0, 0, false);
	dc.DrawBitmap(vertical_ruler_, 0, 0, false);
	if (doc_ && mouse_inside_) {
		dc.SetPen(wxPen(kAccentBlue));
		if (mouse_screen_.x >= r) dc.DrawLine(mouse_screen_.x, 0, mouse_screen_.x, r - 1);
		if (mouse_screen_.y >= r) dc.DrawLine(0, mouse_screen_.y, r - 1, mouse_screen_.y);
	}
}

void PsCanvasPanel::PaintGrid(wxDC& dc, wxRect const& vp, wxPoint origin, wxSize scaled) {
	if (!view_.extras) return;
	bool pixels = view_.pixel_grid && zoom_ >= 6;
	if (!show_grid_ && !pixels) return;

	// Limit strokes to the visible image. Use the damage box to select lines,
	// but keep their starting points fixed so partial repaints align the dots.
	wxRect visible = vp.Intersect(wxRect(origin, scaled));
	wxRect dirty;
	dc.GetClippingBox(dirty);
	dirty.Intersect(visible);
	if (dirty.IsEmpty()) return;
	auto start = ScreenToDoc(dirty.GetTopLeft());
	auto grid = [&](int step, unsigned char gray, wxPenStyle style = wxPENSTYLE_DOT) {
		if (step * zoom_ < 3) return;
		// wxMSW's default geometric pen strokes every dot before clipping.
		// A one-pixel cosmetic pen keeps dense grids fast even at high zoom.
		wxPenInfo pen(wxColour(gray, gray, gray), 1, style);
		dc.SetPen(wxPen(pen.LowQuality()));
		int left = std::max(1, int(start.x / step)) * step;
		int top = std::max(1, int(start.y / step)) * step;
		for (int x = left; x < doc_->width; x += step) {
			int sx = DocToScreen({float(x), 0.f}).x;
			if (sx > dirty.GetRight()) break;
			if (sx >= dirty.x) dc.DrawLine(sx, visible.y, sx, visible.GetBottom() + 1);
		}
		for (int y = top; y < doc_->height; y += step) {
			int sy = DocToScreen({0.f, float(y)}).y;
			if (sy > dirty.GetBottom()) break;
			if (sy >= dirty.y) dc.DrawLine(visible.x, sy, visible.GetRight() + 1, sy);
		}
	};
	if (pixels) grid(1, 180);
	if (show_grid_) {
		int minor = GridStep();
		if (minor < view_.grid_interval) grid(minor, 129);
		grid(view_.grid_interval, 115, wxPENSTYLE_SOLID);
	}
}

void PsCanvasPanel::PaintViewOverlay(wxDC& dc) {
	auto vp = ViewportRect();
	auto line = [&](bool vertical, int value) {
		if (vertical) {
			int x = vp.x + int(std::lround(pan_x_ + value * zoom_));
			if (x >= vp.x && x <= vp.GetRight()) dc.DrawLine(x, vp.y, x, vp.GetBottom() + 1);
		}
		else {
			int y = vp.y + int(std::lround(pan_y_ + value * zoom_));
			if (y >= vp.y && y <= vp.GetBottom()) dc.DrawLine(vp.x, y, vp.GetRight() + 1, y);
		}
	};
	if ((view_.extras && view_.guides) || view_.preview_layout) {
		dc.SetPen(wxPen(ToWx(view_.guide_color), 1, view_.dashed_guides ? wxPENSTYLE_SHORT_DASH : wxPENSTYLE_SOLID));
		auto guides = [&](std::vector<int> const& positions, bool vertical) {
			for (int i = 0; i < int(positions.size()); ++i) {
				if (view_drag_ == ViewDrag::Guide && guide_index_ == i && guide_from_x_ == vertical) continue;
				line(vertical, positions[i]);
			}
		};
		guides(view_.preview_layout ? view_.preview_x : doc_->guides_x, true);
		guides(view_.preview_layout ? view_.preview_y : doc_->guides_y, false);
	}
	if (view_.extras && view_.smart && (smart_x_ || smart_y_)) {
		dc.SetPen(wxPen(ToWx(view_.smart_color)));
		if (smart_x_) line(true, *smart_x_);
		if (smart_y_) line(false, *smart_y_);
	}
	if (view_drag_ == ViewDrag::Guide) {
		dc.SetPen(wxPen(ToWx(view_.guide_color), 1, wxPENSTYLE_SHORT_DASH));
		line(guide_x_, guide_value_);
		dc.SetFont(EditorFont(this, 11));
		dc.SetPen(*wxTRANSPARENT_PEN);
		dc.SetBrush(wxBrush(wxColour(29, 29, 29)));
		dc.DrawRoundedRectangle(view_.guide_badge, FromDIP(3));
		dc.SetTextForeground(*wxWHITE);
		dc.DrawLabel(view_.guide_label, view_.guide_badge, wxALIGN_CENTER);
	}
	if (view_drag_ == ViewDrag::Zoom && zoom_moved_ && !view_.scrubby_zoom) {
		dc.SetBrush(*wxTRANSPARENT_BRUSH);
		dc.SetPen(wxPen(*wxBLACK));
		dc.DrawRectangle(wxRect(view_start_, mouse_screen_));
		dc.SetPen(wxPen(*wxWHITE, 1, wxPENSTYLE_SHORT_DASH));
		dc.DrawRectangle(wxRect(view_start_, mouse_screen_));
	}
}

int PsCanvasPanel::HitGuide(wxPoint at, bool& vertical, bool ctrl, bool context) const {
	if (!doc_ || !opts_ || xform_.active || space_down_ || !view_.extras || !view_.guides) return -1;
	if (!context && (view_.locked || (!ctrl && opts_->active_tool != ToolId::Move))) return -1;
	auto vp = ViewportRect();
	if (!vp.Contains(at)) return -1;
	int nearest = FromDIP(4) + 1, index = -1;
	auto scan = [&](std::vector<int> const& guides, bool x, double pan, int cursor, int length) {
		for (int i = 0; i < int(guides.size()); ++i) {
			int pos = int(std::lround(pan + guides[i] * zoom_));
			if (pos < 0 || pos >= length) continue;
			int distance = std::abs(pos - cursor);
			if (distance < nearest) {
				nearest = distance;
				vertical = x;
				index = i;
				if (!distance) break;
			}
		}
	};
	scan(doc_->guides_x, true, pan_x_, at.x - vp.x, vp.width);
	if (nearest) scan(doc_->guides_y, false, pan_y_, at.y - vp.y, vp.height);
	return index;
}

bool PsCanvasPanel::BeginViewDrag(wxMouseEvent& ev) {
	bool ruler = show_rulers_ && !ViewportRect().Contains(mouse_screen_);
	if (ruler && (view_.locked || xform_.active || (mouse_screen_.x < ruler_size_ && mouse_screen_.y < ruler_size_)))
		return true;
	if (xform_.active) return false;
	if (space_down_ && !ev.CmdDown() && !ruler) return false;
	view_start_ = mouse_screen_;
	guide_index_ = ruler ? -1 : HitGuide(mouse_screen_, guide_from_x_, ev.CmdDown());
	if (ruler || guide_index_ >= 0) {
		if (ruler) guide_from_x_ = mouse_screen_.x < ruler_size_;
		guide_x_ = guide_from_x_;
		if (!ruler) guide_value_ = (guide_from_x_ ? doc_->guides_x : doc_->guides_y)[guide_index_];
		view_.guide_badge = {};
		view_drag_ = ViewDrag::Guide;
		MoveViewDrag(ev);
	}
	else if (opts_->active_tool == ToolId::Zoom || (ev.CmdDown() && space_down_)) {
		view_drag_ = ViewDrag::Zoom;
		zoom_start_ = zoom_;
		zoom_out_ = ev.AltDown();
		zoom_moved_ = false;
		pan_start_x_ = pan_x_;
		pan_start_y_ = pan_y_;
	}
	else return false;
	CaptureMouse();
	return true;
}

void PsCanvasPanel::MoveViewDrag(wxMouseEvent& ev) {
	if (view_drag_ == ViewDrag::Guide) {
		auto const& guides = guide_from_x_ ? doc_->guides_x : doc_->guides_y;
		if (view_.locked || (guide_index_ >= 0 && (!view_.guides || !view_.extras || guide_index_ >= int(guides.size())))) {
			CancelViewDrag();
			return;
		}
		auto vp = ViewportRect();
		auto invalidate_line = [&] {
			auto pos = DocToScreen({float(guide_value_), float(guide_value_)});
			if (guide_x_) RefreshRect(wxRect(pos.x - 1, vp.y, 3, vp.height), false);
			else RefreshRect(wxRect(vp.x, pos.y - 1, vp.width, 3), false);
		};
		bool first = view_.guide_badge.IsEmpty();
		if (!first) RefreshRect(view_.guide_badge, false);
		if (!first || guide_index_ >= 0) invalidate_line();
		bool previous_axis = guide_x_;
		int previous_value = guide_value_;
		guide_x_ = guide_from_x_ != ev.AltDown();
		double coord = guide_x_ ? mouse_doc_.x : mouse_doc_.y;
		int extent = guide_x_ ? doc_->width : doc_->height;
		double scale = PixelsPerUnit(view_.ruler_unit, extent, doc_->dpi);
		// Keep the pickup offset when a low zoom puts several pixels under the cursor.
		bool grabbed = guide_index_ >= 0 && guide_x_ == guide_from_x_;
		int delta = guide_x_ ? mouse_screen_.x - view_start_.x : mouse_screen_.y - view_start_.y;
		if (grabbed) coord = guides[guide_index_] + delta / zoom_;
		guide_value_ = int(std::lround(coord));
		if (ev.ShiftDown() && (!grabbed || delta)) {
			double step = TickSpacing(scale * zoom_, FromDIP(48), view_.ruler_unit).interval * scale;
			guide_value_ = int(std::lround(std::round(coord / step) * step));
		}
		else if (view_.snap && !ev.CmdDown() && (!grabbed || delta)) {
			int nearest = guide_value_;
			double distance = FromDIP(5);
			auto match = [&](int value) {
				double gap = std::abs(coord - value) * zoom_;
				if (gap <= distance) { nearest = value; distance = gap; }
			};
			if (view_.snap_document) { match(0); match(extent / 2); match(extent); }
			if (view_.snap_grid && show_grid_ && view_.extras) {
				int grid = int(std::lround(coord / GridStep())) * GridStep();
				if (grid >= 0 && grid <= extent) match(grid);
			}
			guide_value_ = nearest;
		}
		if (coord >= 0 && coord <= extent) guide_value_ = std::clamp(guide_value_, 0, extent);
		if (first || guide_x_ != previous_axis) SetCursor(wxCursor(guide_x_ ? wxCURSOR_SIZEWE : wxCURSOR_SIZENS));
		auto size = view_.guide_badge.GetSize();
		if (first || guide_value_ != previous_value || guide_x_ != previous_axis) {
			view_.guide_label = guide_x_ ? "X  " : "Y  ";
			view_.guide_label += FormatMeasure(guide_value_ / scale) + " " + ruler_suffixes[static_cast<size_t>(view_.ruler_unit)];
			auto font = EditorFont(this, 11);
			GetTextExtent(view_.guide_label, &size.x, &size.y, nullptr, nullptr, &font);
			size += FromDIP(wxSize(14, 8));
		}
		int x = std::min(mouse_screen_.x + FromDIP(16), vp.GetRight() - size.x);
		int y = std::clamp(mouse_screen_.y - size.y - FromDIP(12), vp.y, std::max(vp.y, vp.GetBottom() - size.y));
		view_.guide_badge = wxRect(wxPoint(std::max(x, vp.x), y), size);
		RefreshRect(view_.guide_badge, false);
		invalidate_line();
	}
	else if (view_drag_ == ViewDrag::Zoom) {
		int dx = mouse_screen_.x - view_start_.x;
		int dy = mouse_screen_.y - view_start_.y;
		if (!zoom_moved_ && std::max(std::abs(dx), std::abs(dy)) < FromDIP(3)) return;
		zoom_moved_ = true;
		if (view_.scrubby_zoom)
			SetZoom(zoom_start_ * std::exp2(double(dx) / FromDIP(150)), &view_start_);
		else Refresh(false);
	}
}

void PsCanvasPanel::EndViewDrag(wxMouseEvent& ev) {
	mouse_screen_ = ev.GetPosition();
	mouse_doc_ = ScreenToDoc(mouse_screen_);
	MoveViewDrag(ev);
	if (view_drag_ == ViewDrag::None) return;
	auto drag = view_drag_;
	view_drag_ = ViewDrag::None;
	if (HasCapture()) ReleaseMouse();
	SetCursor(wxNullCursor);
	guide_cursor_ = false;
	if (drag == ViewDrag::Zoom) {
		if (!zoom_moved_) SetZoom(zoom_ * (zoom_out_ ? 0.75 : 4.0 / 3.0), &view_start_);
		else if (!view_.scrubby_zoom) {
			auto a = ScreenToDoc(view_start_);
			int left = int(std::floor(std::min(a.x, mouse_doc_.x)));
			int top = int(std::floor(std::min(a.y, mouse_doc_.y)));
			ZoomToBounds({left, top, int(std::ceil(std::abs(a.x - mouse_doc_.x))),
				int(std::ceil(std::abs(a.y - mouse_doc_.y)))});
		}
		Refresh(false);
		return;
	}
	auto& old = guide_from_x_ ? doc_->guides_x : doc_->guides_y;
	auto& dest = guide_x_ ? doc_->guides_x : doc_->guides_y;
	bool existed = guide_index_ >= 0 && guide_index_ < int(old.size());
	bool keep = ViewportRect().Contains(mouse_screen_) && guide_value_ >= 0 &&
		guide_value_ <= (guide_x_ ? doc_->width : doc_->height);
	bool duplicate = std::find(dest.begin(), dest.end(), guide_value_) != dest.end();
	bool same = existed && guide_from_x_ == guide_x_ && old[guide_index_] == guide_value_;
	if (!(keep && same) && (existed || (keep && !duplicate))) {
		if (keep) PlaceGuide(doc_->guides_x, doc_->guides_y, guide_from_x_, guide_index_, guide_x_, guide_value_);
		else old.erase(old.begin() + guide_index_);
		doc_->PushHistory(!keep ? "Delete Guide" : existed ? "Move Guide" : "New Guide");
		if (cb_.on_document_changed) cb_.on_document_changed();
	}
	if (keep) view_.guides = view_.extras = true;
	Refresh(false);
}

void PsCanvasPanel::CancelViewDrag() {
	if (view_drag_ == ViewDrag::None) return;
	if (view_drag_ == ViewDrag::Zoom) {
		SetZoom(zoom_start_);
		pan_x_ = pan_start_x_;
		pan_y_ = pan_start_y_;
		ClampPan();
	}
	view_drag_ = ViewDrag::None;
	if (HasCapture()) ReleaseMouse();
	guide_cursor_ = false;
	SetCursor(wxNullCursor);
	Refresh(false);
}

bool PsCanvasPanel::EditGuideAt(wxPoint pos, bool ctrl) {
	if (HasCapture()) return false;
	bool vertical = false;
	int index = HitGuide(pos, vertical, ctrl);
	if (index < 0) return false;
	if (GuideDialog(this, *doc_, view_, *this, false, vertical, index)) {
		doc_->PushHistory("Edit Guide");
		if (cb_.on_document_changed) cb_.on_document_changed();
	}
	Refresh(false);
	SetFocus();
	return true;
}

bool PsCanvasPanel::ShowViewMenu(wxPoint pos) {
	enum { ZoomIn = 25360, ZoomOut, Fit, OneToOne, EditHere, FlipHere, DeleteHere, ClearAxis, UnitFirst };
	EditorMenu menu;
	bool vertical = false;
	int guide = HitGuide(pos, vertical, false, true);
	bool ruler = show_rulers_ && !ViewportRect().Contains(pos);
	if (guide >= 0 || ruler) {
		if (ruler) {
			for (int i = 0; i < int(ruler_labels.size()); ++i) {
				auto *item = menu.AppendRadioItem(UnitFirst + i, wxGetTranslation(ruler_labels[i]));
				if (i == int(view_.ruler_unit)) item->Check(true);
			}
		}
		else {
			menu.Append(EditHere, _("Edit Guide..."))->Enable(!view_.locked);
			menu.Append(FlipHere, vertical ? _("Make Horizontal") : _("Make Vertical"))->Enable(!view_.locked);
			menu.Append(DeleteHere, _("Delete Guide Here"))->Enable(!view_.locked);
		}
		menu.AppendSeparator();
		menu.Append(ViewNewGuide, _("New Guide..."))->Enable(!view_.locked);
		menu.Append(ViewNewLayout, _("New Guide Layout..."))->Enable(!view_.locked);
		menu.Append(ViewGuidesFromLayer, _("New Guides from Layer"))->Enable(!view_.locked && doc_->ActiveLayer());
		menu.Append(ViewGuideOptions, _("Guide Options..."));
		menu.AppendSeparator();
		menu.AppendCheckItem(ViewGuides, _("Guides\tCtrl+;"))->Check(view_.guides && view_.extras);
		menu.AppendCheckItem(ViewLockGuides, _("Lock Guides\tCtrl+Alt+;"))->Check(view_.locked);
		if (guide >= 0)
			menu.Append(ClearAxis, vertical ? _("Clear Vertical Guides") : _("Clear Horizontal Guides"))->Enable(!view_.locked);
		menu.Append(ViewClearGuides, _("Clear Guides"))->Enable(!view_.locked && (!doc_->guides_x.empty() || !doc_->guides_y.empty()));
	}
	else if (opts_->active_tool == ToolId::Zoom || opts_->active_tool == ToolId::Hand) {
		menu.Append(Fit, _("Fit on Screen"));
		menu.Append(OneToOne, _("100%"));
		menu.Append(ViewZoom200, _("200%"));
		menu.Append(ViewZoomCustom, _("Zoom To..."));
		menu.Append(ViewZoomSelection, _("Zoom to Selection"))->Enable(doc_->selection.active);
		menu.Append(ViewCenter, _("Center on Screen"));
		menu.AppendSeparator();
		menu.Append(ZoomIn, _("Zoom In"));
		menu.Append(ZoomOut, _("Zoom Out"));
		menu.AppendCheckItem(ViewScrubbyZoom, _("Scrubby Zoom"))->Check(view_.scrubby_zoom);
	}
	else return false;
	auto *document = doc_;
	int id = GetPopupMenuSelectionFromUser(menu, pos);
	if (!doc_ || document != doc_ || HasCapture()) return true;
	if (id >= UnitFirst && id < UnitFirst + int(ruler_labels.size())) {
		view_.ruler_unit = static_cast<RulerUnit>(id - UnitFirst);
		horizontal_ruler_ = vertical_ruler_ = wxBitmap();
		SyncMeasureOptions();
		Refresh(false);
		return true;
	}
	switch (id) {
	case ZoomIn: SetZoom(zoom_ * 1.25, &pos); break;
	case ZoomOut: SetZoom(zoom_ * 0.8, &pos); break;
	case Fit: FitToWindow(); break;
	case OneToOne: Zoom100(); break;
	case EditHere: EditGuideAt(pos, true); break;
	case FlipHere: case DeleteHere: case ClearAxis: {
		auto& list = vertical ? doc_->guides_x : doc_->guides_y;
		if (view_.locked || guide < 0 || guide >= int(list.size())) break;
		if (id == ClearAxis) {
			list.clear();
			doc_->PushHistory(vertical ? "Clear Vertical Guides" : "Clear Horizontal Guides");
		}
		else if (id == FlipHere) {
			auto at = ScreenToDoc(pos);
			int value = std::clamp(int(std::lround(vertical ? at.y : at.x)), 0, vertical ? doc_->height : doc_->width);
			PlaceGuide(doc_->guides_x, doc_->guides_y, vertical, guide, !vertical, value);
			doc_->PushHistory("Edit Guide");
		}
		else {
			list.erase(list.begin() + guide);
			doc_->PushHistory("Delete Guide");
		}
		if (cb_.on_document_changed) cb_.on_document_changed();
		Refresh(false);
		break;
	}
	default: HandleViewCommand(id, this, *this, *doc_, cb_.on_document_changed); break;
	}
	return true;
}

void PsCanvasPanel::PrepareSnap() {
	snap_x_.clear();
	snap_y_.clear();
	if (!view_.snap) return;
	if (view_.snap_document) {
		snap_x_ = {0, doc_->width / 2, doc_->width};
		snap_y_ = {0, doc_->height / 2, doc_->height};
	}
	if (view_.snap_guides && view_.guides && view_.extras) {
		snap_x_.insert(snap_x_.end(), doc_->guides_x.begin(), doc_->guides_x.end());
		snap_y_.insert(snap_y_.end(), doc_->guides_y.begin(), doc_->guides_y.end());
	}
	// Cache visible content boundaries once per drag, independent of mouse rate.
	if (view_.snap_layers) {
		for (int i = 0; i < int(doc_->layers.size()); ++i) {
			auto const& layer = doc_->layers[i];
			if (moving_layer_ && std::binary_search(move_target_.indices.begin(), move_target_.indices.end(), i)) continue;
			if (layer.is_reference || layer.is_group || !layer.opacity ||
				!doc_->IsLayerVisibleInHierarchy(i)) continue;
			auto bounds = TransformContentBounds(layer);
			if (bounds.Empty()) continue;
			snap_x_.insert(snap_x_.end(), {bounds.x, bounds.x + bounds.w / 2, bounds.Right()});
			snap_y_.insert(snap_y_.end(), {bounds.y, bounds.y + bounds.h / 2, bounds.Bottom()});
		}
	}
}

void PsCanvasPanel::ClearSmartGuides() {
	if (!smart_x_ && !smart_y_) return;
	auto vp = ViewportRect();
	if (smart_x_) RefreshRect(wxRect(DocToScreen({float(*smart_x_), 0}).x - 1, vp.y, 3, vp.height), false);
	if (smart_y_) RefreshRect(wxRect(vp.x, DocToScreen({0, float(*smart_y_)}).y - 1, vp.width, 3), false);
	smart_x_.reset();
	smart_y_.reset();
}

void PsCanvasPanel::SnapLayer(int& dx, int& dy, bool bypass) {
	ClearSmartGuides();
	if (bypass || !view_.snap || (!dx && !dy)) return;
	auto bounds = move_target_.bounds;
	if (bounds.Empty()) return;
	auto vp = ViewportRect();
	auto snap = [&](int& delta, int pos, int extent, std::vector<int> const& targets, std::optional<int>& guide) {
		if (!delta) return;
		int best = int(std::floor(FromDIP(5) / zoom_)) + 1;
		int adjustment = 0;
		for (int edge : {pos, pos + extent / 2, pos + extent}) {
			auto match = [&](int target) {
				int distance = std::abs(target - edge);
				if (distance >= best) return;
				best = distance;
				adjustment = target - edge;
				if (view_.smart && view_.extras) guide = target;
			};
			for (int target : targets) match(target);
			if (view_.snap_grid && show_grid_ && view_.extras)
				match(int(std::lround(double(edge) / GridStep())) * GridStep());
		}
		delta += adjustment;
	};
	snap(dx, bounds.x + dx - move_offset_.x, bounds.w, snap_x_, smart_x_);
	snap(dy, bounds.y + dy - move_offset_.y, bounds.h, snap_y_, smart_y_);
	if (smart_x_) RefreshRect(wxRect(DocToScreen({float(*smart_x_), 0}).x - 1, vp.y, 3, vp.height), false);
	if (smart_y_) RefreshRect(wxRect(vp.x, DocToScreen({0, float(*smart_y_)}).y - 1, vp.width, 3), false);
}

bool PsCanvasPanel::IsQuickMaskTool(ToolId tool) const {
	return tool == ToolId::Brush || tool == ToolId::Pencil || tool == ToolId::Eraser ||
		tool == ToolId::PaintBucket || tool == ToolId::Gradient ||
		tool == ToolId::Eyedropper || tool == ToolId::Hand || tool == ToolId::Zoom ||
		tool == ToolId::MarqueeRect || tool == ToolId::MarqueeEllipse || tool == ToolId::Lasso ||
		tool == ToolId::LassoPolygon || tool == ToolId::MagicWand ||
		tool == ToolId::MarqueeRow || tool == ToolId::MarqueeColumn;
}

void PsCanvasPanel::SetQuickMask(bool enabled, bool restore_tool) {
	if (!doc_ || !opts_ || enabled == IsQuickMask()) return;
	if (enabled && !CommitFreeTransform()) return;
	CancelCrop();
	FinishMaskStroke();
	view_.quick_mask = enabled;
	mask_empty_ = false;
	if (enabled) {
		doc_->visible_alpha_channel.clear();
		before_mask_fg_ = opts_->fg;
		before_mask_bg_ = opts_->bg;
		before_mask_tool_ = opts_->active_tool;
		opts_->fg = {0, 0, 0, 255};
		opts_->bg = {255, 255, 255, 255};
		if (!IsQuickMaskTool(opts_->active_tool) || opts_->active_tool == ToolId::Zoom || opts_->active_tool == ToolId::Hand) {
			if (cb_.on_view_tool) cb_.on_view_tool(ToolId::Brush);
			else opts_->active_tool = ToolId::Brush;
		}
	}
	else {
		opts_->fg = before_mask_fg_;
		opts_->bg = before_mask_bg_;
		if (restore_tool && before_mask_tool_ != opts_->active_tool) {
			if (cb_.on_view_tool) cb_.on_view_tool(before_mask_tool_);
			else opts_->active_tool = before_mask_tool_;
		}
		RebuildComposite();
	}
	if (cb_.on_color_changed) cb_.on_color_changed();
	RebuildSelectionOutline();
	Refresh(false);
}

void PsCanvasPanel::PaintQuickMask(wxRect const& area) {
	auto const& sel = doc_->selection;
	if (sel.alpha.size() != static_cast<size_t>(doc_->width) * doc_->height) return;
	for (int y = area.y; y < area.y + area.height; ++y) {
		size_t i = static_cast<size_t>(y) * doc_->width + area.x;
		auto *pixel = display_img_.GetData() + i * 3;
		for (int x = 0; x < area.width; ++x, ++i, pixel += 3) {
			int selected = sel.active || mask_empty_ || mask_paint_ ? sel.alpha[i] : 255;
			int alpha = ((view_.mask_selected ? selected : 255 - selected) * view_.mask_opacity + 50) / 100;
			if (!alpha) continue;
			pixel[0] = static_cast<uint8_t>((pixel[0] * (255 - alpha) + mask_color_.r * alpha + 127) / 255);
			pixel[1] = static_cast<uint8_t>((pixel[1] * (255 - alpha) + mask_color_.g * alpha + 127) / 255);
			pixel[2] = static_cast<uint8_t>((pixel[2] * (255 - alpha) + mask_color_.b * alpha + 127) / 255);
		}
	}
}

bool PsCanvasPanel::EditingChannel() const {
	return doc_ && !IsQuickMask() && !doc_->visible_alpha_channel.empty() &&
		doc_->saved_selections.contains(doc_->visible_alpha_channel);
}

void PsCanvasPanel::WriteChannel(std::shared_ptr<SelectionMask> mask) {
	mask->UpdateActiveFlag();
	doc_->saved_selections.at(doc_->visible_alpha_channel) = std::move(mask);
	doc_->PushHistory("Edit Alpha Channel");
	RebuildComposite();
	if (cb_.on_document_changed) cb_.on_document_changed();
}

void PsCanvasPanel::PrepareMask(Document& target) {
	target.editing_mask = true;
	target.previewing_filter = true;
	auto& layer = target.layers.emplace_back();
	layer.has_mask = true;
	target.width = layer.width = doc_->width;
	target.height = layer.height = doc_->height;
	auto& selection = doc_->selection;
	if (EditingChannel()) {
		if (selection.active) target.selection = selection;
		return;
	}
	if (!selection.active && !mask_empty_) std::fill(selection.alpha.begin(), selection.alpha.end(), uint8_t{255});
}

void PsCanvasPanel::MaskStroke(PointF at, bool start, bool repeat, BrushSettings const *brush) {
	// Reuse mask painting (spacing, hardness, flow and touched tiles). The
	// live selection owns the bytes except during each synchronous dab.
	if (start) {
		PrepareMask(mask_paint_.emplace());
		if (EditingChannel()) {
			// Publish a writable copy for live preview, leaving all earlier history states intact.
			auto& channel = doc_->saved_selections.at(doc_->visible_alpha_channel);
			painting_channel_ = std::make_shared<SelectionMask>(*channel);
			channel = painting_channel_;
		}
	}
	auto& selection = painting_channel_ ? *painting_channel_ : doc_->selection;
	auto& mask = *mask_paint_;
	auto& layer = mask.layers.front();
	layer.mask.swap(selection.alpha);
	RectI dirty;
	if (start) {
		auto settings = brush ? *brush : opts_->brush;
		settings.pencil = opts_->active_tool == ToolId::Pencil;
		mask.BeginBrushStroke(at, opts_->active_tool == ToolId::Eraser ? opts_->bg : opts_->fg, settings, false);
		dirty = mask.stroke.dirty_rect;
	}
	else if (repeat) dirty = mask.RepeatDab();
	else dirty = mask.ContinueStroke(at);
	layer.mask.swap(selection.alpha);
	if (!dirty.Empty()) UpdateStrokeDisplay(dirty);
}

void PsCanvasPanel::FinishMaskStroke() {
	if (!mask_paint_) return;
	bool painted = !mask_paint_->stroke.dirty_rect.Empty();
	mask_paint_.reset();
	if (painting_channel_) {
		if (painted) WriteChannel(std::move(painting_channel_));
		else painting_channel_.reset();
		return;
	}
	auto& sel = doc_->selection;
	if (!sel.active && !mask_empty_ && std::all_of(sel.alpha.begin(), sel.alpha.end(), [](uint8_t a) { return a == 255; })) {
		std::fill(sel.alpha.begin(), sel.alpha.end(), uint8_t{0});
		return;
	}
	if (!painted) return;
	CommitMaskChange(false);
}

void PsCanvasPanel::ApplyMaskFill(LayerAdjustment const *gradient) {
	int x = int(std::floor(mouse_doc_.x)), y = int(std::floor(mouse_doc_.y));
	if (!gradient && (x < 0 || y < 0 || x >= doc_->width || y >= doc_->height)) return;
	Document target;
	PrepareMask(target);
	auto& layer = target.layers.front();
	bool channel = EditingChannel();
	layer.mask = channel ? doc_->saved_selections.at(doc_->visible_alpha_channel)->alpha : doc_->selection.alpha;
	if (gradient) {
		target.ApplyGradient(*gradient, opts_->grad_opacity, opts_->gradient_mode);
	}
	else {
		target.PaintBucket(x, y, opts_->fg, opts_->fill_tolerance, opts_->fill_contiguous,
			opts_->fill_antialias, false, opts_->fill_opacity);
	}
	if (channel) {
		auto result = std::make_shared<SelectionMask>();
		result->width = doc_->width;
		result->height = doc_->height;
		result->alpha = std::move(layer.mask);
		WriteChannel(std::move(result));
	}
	else {
		doc_->selection.alpha = std::move(layer.mask);
		CommitMaskChange();
	}
}

void PsCanvasPanel::FillQuickMask(RGBA color, bool invert) {
	auto& sel = doc_->selection;
	if (invert) {
		if (!sel.active && !mask_empty_) std::fill(sel.alpha.begin(), sel.alpha.end(), uint8_t{255});
		for (auto& a : sel.alpha) a = 255 - a;
	}
	else {
		auto value = static_cast<uint8_t>((299 * color.r + 587 * color.g + 114 * color.b + 500) / 1000);
		std::fill(sel.alpha.begin(), sel.alpha.end(), value);
	}
	CommitMaskChange();
}

void PsCanvasPanel::CommitMaskChange(bool rebuild) {
	doc_->selection.UpdateActiveFlag();
	mask_empty_ = !doc_->selection.active;
	doc_->PushHistory("Quick Mask");
	if (rebuild) RebuildComposite();
	if (cb_.on_document_changed) cb_.on_document_changed();
}

} // namespace image_editor::ui
