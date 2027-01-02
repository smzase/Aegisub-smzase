// Copyright (c) 2026, Aegisub-smzase contributors
// Distributed under the same ISC license as image_editor_canvas.h.

#include "image_editor_measure.h"

#include "image_editor_canvas.h"
#include "image_editor_controls.h"
#include "image_editor_dialogs.h"
#include "image_editor_inspect.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>
#include <wx/clipbrd.h>
#include <wx/dataobj.h>
#include <wx/dialog.h>
#include <wx/msgdlg.h>
#include <wx/stattext.h>

namespace image_editor::ui {
namespace {

constexpr int max_samples = 10;
constexpr int sample_radii[] = {0, 1, 2, 5};
constexpr auto unit_names = std::array{"px", "in", "cm", "mm", "pt", "pc", "%"};
constexpr int line_body = 3;

enum Command {
	RemovePoint = 1, ClearPoints, Foreground, Background, CopyHex, CopySamples,
	CopyMeasurement, RemoveArm, Straighten, NewGroup, RenameGroup, DeleteGroup,
	GroupVisibility, GroupColor, ClearGroups
};

bool Inside(Document const& doc, MeasurePoint point) {
	return point.x >= 0 && point.y >= 0 && point.x < doc.width && point.y < doc.height;
}

MeasurePoint Pixel(PointF at) {
	return {int(std::floor(at.x)), int(std::floor(at.y))};
}

MeasurePoint Bounded(MeasurePoint at, int width, int height) {
	return {std::clamp(at.x, 0, width), std::clamp(at.y, 0, height)};
}

void CheckExtent(Document& doc) {
	auto& data = doc.measurements;
	MeasurePoint extent{doc.width, doc.height};
	if (extent == data.extent) return;
	data.extent = extent;
	// Temporary marks keep their canvas coordinates after resizing. Discard
	// inaccessible points so they cannot inflate counts or exhaust sampler slots.
	auto outside = [&](MeasurePoint point) { return !Inside(doc, point); };
	if (std::erase_if(data.samples, outside)) data.sample = std::min(data.sample, int(data.samples.size()) - 1);
	for (int i = 0; i < int(data.groups.size()); ++i) {
		if (std::erase_if(data.groups[i].marks, outside) && i == data.group) data.mark = -1;
	}
	for (int i = 0; i < data.line.size; ++i) {
		auto point = data.line.points[i];
		if (point.x > doc.width || point.y > doc.height) data.line = {};
	}
}

struct Hit {
	int index = -1, group = -1;
};

// The zoom-independent pickup radius is expressed in document pixels here.
// Ruler points go on pixel edges, samples and counts at pixel centres.
Hit HitMeasure(MeasureData const& data, ToolId tool, PointF at, double radius) {
	Hit best;
	if (tool == ToolId::Ruler) {
		auto const& line = data.line;
		for (int i = 0; i < line.size; ++i) {
			auto pt = line.points[i];
			double distance = std::hypot(at.x - pt.x, at.y - pt.y);
			if (distance <= radius) {
				best.index = i;
				radius = distance;
			}
		}
		if (best.index >= 0) return best;
		auto start = line.points[0];
		for (int i = 1; i < line.size; ++i) {
			double dx = line.points[i].x - start.x, dy = line.points[i].y - start.y;
			double length2 = dx * dx + dy * dy;
			if (!length2) continue;
			double x = at.x - start.x, y = at.y - start.y;
			double t = std::clamp((x * dx + y * dy) / length2, 0., 1.);
			if (std::hypot(x - t * dx, y - t * dy) <= radius * .65) return {line_body};
		}
		return {};
	}
	auto pixel = Pixel(at);
	double closest = radius * radius;
	auto test = [&](std::vector<MeasurePoint> const& points, int group) {
		for (int i = 0; i < int(points.size()); ++i) {
			double x = at.x - points[i].x - .5, y = at.y - points[i].y - .5;
			double distance = x * x + y * y;
			if (distance <= closest || points[i] == pixel) {
				best = {i, group};
				closest = distance;
			}
		}
	};
	if (tool != ToolId::Count) test(data.samples, -1);
	else {
		for (int i = 0; i < int(data.groups.size()); ++i) {
			auto const& group = data.groups[i];
			if (group.visible) test(group.marks, i);
		}
	}
	return best;
}

void MoveLine(Document const& doc, MeasureLine& line, MeasurePoint delta) {
	// Clamp the translation once for all endpoints to preserve the angle.
	for (int i = 0; i < line.size; ++i) {
		auto point = line.points[i];
		delta.x = std::clamp(delta.x, -point.x, doc.width - point.x);
		delta.y = std::clamp(delta.y, -point.y, doc.height - point.y);
	}
	for (int i = 0; i < line.size; ++i) {
		line.points[i].x += delta.x;
		line.points[i].y += delta.y;
	}
}

MeasurePoint Constrain(Document const& doc, MeasurePoint anchor, MeasurePoint at) {
	int dx = at.x - anchor.x, dy = at.y - anchor.y;
	constexpr double boundary = std::numbers::sqrt2 - 1;
	if (std::abs(dx) < std::abs(dy) * boundary) at.x = anchor.x;
	else if (std::abs(dy) < std::abs(dx) * boundary) at.y = anchor.y;
	else {
		int length = std::min({(std::abs(dx) + std::abs(dy) + 1) / 2,
			dx > 0 ? doc.width - anchor.x : anchor.x, dy > 0 ? doc.height - anchor.y : anchor.y});
		at.x = anchor.x + (dx > 0 ? length : -length);
		at.y = anchor.y + (dy > 0 ? length : -length);
	}
	return Bounded(at, doc.width, doc.height);
}

double Direction(MeasurePoint start, MeasurePoint end) {
	return std::atan2(double(start.y - end.y), double(end.x - start.x));
}

double Angle(MeasureLine const& line) {
	auto const& p = line.points;
	double first = Direction(p[0], p[1]);
	if (line.size != 3) return first;
	return std::remainder(Direction(p[0], p[2]) - first, 2 * std::numbers::pi);
}

wxString Readout(Document const& doc, RulerUnit unit) {
	auto const& line = doc.measurements.line;
	if (!line.size) return _("Drag to measure. Hold Shift for 45 degree steps. Alt-drag an endpoint for a second arm.");
	auto const& p = line.points;
	double sx = PixelsPerUnit(unit, doc.width, doc.dpi), sy = PixelsPerUnit(unit, doc.height, doc.dpi);
	double x = p[0].x / sx, y = p[0].y / sy;
	double w = (p[1].x - p[0].x) / sx, h = (p[1].y - p[0].y) / sy;
	double angle = Angle(line) * 180 / std::numbers::pi;
	if (line.size == 3) angle = std::abs(angle);
	auto text = wxString::Format(wxString::FromUTF8("X: %.5g   Y: %.5g   W: %.5g   H: %.5g   A: %.2f°   L1: %.6g"),
		x, y, w, h, angle, std::hypot(w, h));
	if (line.size == 3) text += wxString::Format("   L2: %.6g", std::hypot(p[2].x / sx - x, p[2].y / sy - y));
	return text + " " + unit_names[static_cast<int>(unit)];
}

std::optional<RGBA> Sample(Document const& doc, int index) {
	auto const& data = doc.measurements;
	if (index < 0 || index >= int(data.samples.size())) return {};
	auto pt = data.samples[index];
	return SampleInspectorColor(doc, {pt.x, pt.y}, sample_radii[data.sample_size], data.all_layers);
}

wxString Hex(RGBA color) {
	return wxString::Format("%02X%02X%02X", color.r, color.g, color.b);
}

wxString SampleTable(Document const& doc) {
	wxString table = "#\tX\tY\tR\tG\tB\tA\tHex";
	auto const& samples = doc.measurements.samples;
	for (int i = 0; i < int(samples.size()); ++i) {
		auto pt = samples[i];
		table += wxString::Format("\n%d\t%d\t%d", i + 1, pt.x, pt.y);
		if (auto c = Sample(doc, i))
			table += wxString::Format("\t%d\t%d\t%d\t%d\t#%s", c->r, c->g, c->b, c->a, Hex(*c));
	}
	return table;
}

void CopyText(wxWindow *parent, wxString const& text) {
	if (wxTheClipboard) {
		wxClipboardLocker clipboard;
		if (wxTheClipboard->IsOpened() && wxTheClipboard->SetData(new wxTextDataObject(text))) return;
	}
	wxMessageBox(_("Could not copy measurements to the clipboard."), _("Copy"), wxOK | wxICON_ERROR, parent);
}

wxString GroupName(CountGroup const& group) {
	return group.name.empty() ? wxString::Format(_("Count Group %d"), 1) : wxString::FromUTF8(group.name);
}

RGBA GroupInk(CountGroup const& group) {
	return {group.color[0], group.color[1], group.color[2]};
}

std::string AskGroupName(wxWindow *parent, wxString const& title, wxString const& current) {
	wxDialog dialog(parent, wxID_ANY, title);
	dialog.SetBackgroundColour(kPanelBodyBg);
	dialog.SetForegroundColour(kTextPrimary);
	dialog.SetFont(EditorFont(&dialog, 12));
	ApplyDarkTitleBar(&dialog);
	auto *layout = new wxBoxSizer(wxVERTICAL);
	auto *row = new wxBoxSizer(wxHORIZONTAL);
	auto *label = new wxStaticText(&dialog, wxID_ANY, _("Name"));
	label->SetForegroundColour(kTextPrimary);
	row->Add(label, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, dialog.FromDIP(8));
	auto *name = new wxTextCtrl(&dialog, wxID_ANY, current, wxDefaultPosition, dialog.FromDIP(wxSize(218, 23)), wxBORDER_NONE);
	name->SetMaxLength(128);
	name->SetBackgroundColour(kInputBg);
	name->SetForegroundColour(kTextPrimary);
	name->SetMargins(dialog.FromDIP(5), dialog.FromDIP(3));
	row->Add(name);
	layout->Add(row, 0, wxALL, dialog.FromDIP(14));
	auto *buttons = new wxBoxSizer(wxHORIZONTAL);
	auto *ok = new EditorButton(&dialog, wxID_OK, _("OK"), ButtonStyle::Primary, wxSize(70, 24));
	ok->SetDefault();
	name->Bind(wxEVT_TEXT, [ok, name](wxCommandEvent&) { ok->Enable(!name->GetValue().Trim().Trim(false).empty()); });
	buttons->Add(ok, 0, wxRIGHT, dialog.FromDIP(8));
	buttons->Add(new EditorButton(&dialog, wxID_CANCEL, _("Cancel"), ButtonStyle::Outline, wxSize(70, 24)));
	layout->Add(buttons, 0, wxALIGN_RIGHT | wxRIGHT | wxBOTTOM, dialog.FromDIP(14));
	dialog.SetSizerAndFit(layout);
	dialog.CentreOnParent();
	name->SetFocus();
	name->SelectAll();
	if (dialog.ShowModal() != wxID_OK) return {};
	return name->GetValue().Trim().Trim(false).utf8_string();
}

void Remove(std::vector<MeasurePoint>& points, int& index) {
	if (index < 0 || index >= int(points.size())) return;
	points.erase(points.begin() + index);
	index = std::min(index, int(points.size()) - 1);
}

class MeasureBar final : public wxPanel {
public:
	using wxPanel::wxPanel;
	ToolId tool = ToolId::ColorSampler;
	wxStaticText *readout = nullptr;
	EditorChoice *selection = nullptr, *size = nullptr, *source = nullptr;
	EditorButton *swatch = nullptr, *clear = nullptr, *copy = nullptr, *straighten = nullptr;
	EditorButton *eye = nullptr, *delete_group = nullptr;
	EditorNumber *marker_size = nullptr, *label_size = nullptr;
};

} // namespace

double StraightenAngle(MeasureLine const& line) {
	if (line.size < 2) return 0;
	double dx = line.points[1].x - line.points[0].x;
	double dy = line.points[1].y - line.points[0].y;
	if (!dx || !dy) return 0;
	return std::abs(dx) >= std::abs(dy) ? -std::atan(dy / dx) : std::atan(dx / dy);
}

bool IsMeasureTool(ToolId tool) {
	return tool == ToolId::ColorSampler || tool == ToolId::Ruler || tool == ToolId::Count;
}

wxWindow *PsCanvasPanel::BuildMeasureOptions(wxWindow *parent) {
	auto *bar = new MeasureBar(parent, wxID_ANY);
	measure_bar_ = bar;
	bar->tool = opts_->active_tool;
	bar->SetFont(EditorFont(parent, 11));
	bar->SetBackgroundColour(kOptionsBarBg);
	bar->SetForegroundColour(kTextPrimary);
	auto *row = new wxBoxSizer(wxHORIZONTAL);
	auto add = [&](wxWindow *control, int gap = 4) {
		row->Add(control, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(gap));
	};
	auto bind = [this](EditorButton *button, int command) {
		button->Bind(wxEVT_BUTTON, [this, command](wxCommandEvent&) {
			SetFocus();
			MeasureCommand(command);
		});
	};
	auto button = [&](wxString const& label, int command) {
		auto *control = new EditorButton(bar, wxID_ANY, label, ButtonStyle::Tool, wxSize(-1, 21));
		bind(control, command);
		add(control);
		return control;
	};
	auto icon = [&](char const *svg, wxString const& tip, int command) {
		auto *control = IconButton(bar, MakeSvgIcon(svg, FromDIP(16)), tip, wxSize(22, 21));
		bind(control, command);
		add(control, 2);
		return control;
	};
	auto swatch = [&](wxString const& tip, int command) {
		bar->swatch = new EditorButton(bar, wxID_ANY, {}, ButtonStyle::Swatch, wxSize(26, 18));
		bar->swatch->SetName(tip);
		bar->swatch->SetToolTip(tip);
		bind(bar->swatch, command);
		add(bar->swatch, 7);
	};
	auto choice = [&](wxString const& name, int width, wxArrayString const& items = {}) {
		auto *control = new EditorChoice(bar, items, FromDIP(wxSize(width, 21)));
		control->SetName(name);
		control->SetToolTip(name);
		control->SetPopupMinWidth(FromDIP(std::max(width, 132)));
		add(control, 6);
		return control;
	};
	auto readout = [&](int width) {
		bar->readout = new wxStaticText(bar, wxID_ANY, {}, wxDefaultPosition, FromDIP(wxSize(width, 18)),
			wxST_NO_AUTORESIZE | wxST_ELLIPSIZE_END | wxALIGN_CENTER_VERTICAL);
		bar->readout->SetForegroundColour(kTextPrimary);
		row->Add(bar->readout, bar->tool == ToolId::Count ? 0 : 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(6));
	};
	constexpr char copy[] = R"(<path d="M5 15H2V3h13v3M8 9h13v12H8z" fill="none" stroke="#ddd" stroke-width="1.9"/>)";
	if (bar->tool == ToolId::ColorSampler) {
		bar->size = choice(_("Sample Size"), 118,
			{_("Point Sample"), _("3 by 3 Average"), _("5 by 5 Average"), _("11 by 11 Average")});
		bar->source = choice(_("Sample"), 105, {_("Current Layer"), _("All Layers")});
		bar->selection = choice(_("Color Sampler"), 49);
		bar->size->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent& e) {
			if (!doc_ || e.GetSelection() < 0) return;
			doc_->measurements.sample_size = e.GetSelection();
			SetFocus();
			SyncMeasureOptions();
		});
		bar->source->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent& e) {
			if (!doc_) return;
			doc_->measurements.all_layers = e.GetSelection() == 1;
			SetFocus();
			SyncMeasureOptions();
		});
		swatch(_("Set Foreground Color"), Foreground);
		readout(190);
		bar->copy = icon(copy, _("Copy All Samples"), CopySamples);
		bar->clear = button(_("Clear All"), ClearPoints);
	}
	else if (bar->tool == ToolId::Ruler) {
		wxArrayString units;
		for (auto name : unit_names) units.Add(name);
		bar->size = choice(_("Units"), 51, units);
		bar->size->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent& e) {
			if (e.GetSelection() < 0) return;
			view_.ruler_unit = static_cast<RulerUnit>(e.GetSelection());
			horizontal_ruler_ = vertical_ruler_ = wxBitmap();
			SetFocus();
			SyncMeasureOptions();
			Refresh(false);
		});
		readout(325);
		bar->copy = icon(copy, _("Copy Measurement"), CopyMeasurement);
		bar->straighten = button(_("Straighten"), Straighten);
		bar->straighten->SetToolTip(_("Preview straightening in the Crop tool using the first line."));
		bar->clear = button(_("Clear"), ClearPoints);
	}
	else {
		readout(110);
		bar->selection = choice(_("Count Group"), 114);
		bar->selection->SetPopupMinWidth(FromDIP(196));
		bar->eye = icon(R"(<path d="M2 12Q12-3 22 12 12 27 2 12z" fill="none" stroke="#ddd" stroke-width="1.9"/><circle cx="12" cy="12" r="3.4" fill="#ddd"/>)",
			_("Show Count Group"), GroupVisibility);
		icon(R"(<path d="M2 6h8l2 3h10v12H2z" fill="none" stroke="#ddd" stroke-width="1.8"/><path d="M12 11v8m-4-4h8" stroke="#ddd" stroke-width="2"/>)",
			_("New Count Group..."), NewGroup);
		bar->delete_group = icon(R"(<path d="M4 6h16M9 5V3h6v2M6 8l1 13h10l1-13m-8 1v9m4-9v9" fill="none" stroke="#ddd" stroke-width="1.8"/>)",
			_("Delete Count Group"), DeleteGroup);
		bar->clear = button(_("Clear"), ClearPoints);
		bar->clear->SetToolTip(_("Clear Count Group"));
		swatch(_("Count Color"), GroupColor);
		auto number = [&](wxString const& label, int low, int high, int CountGroup::*member) {
			auto *caption = new wxStaticText(bar, wxID_ANY, label);
			caption->SetForegroundColour(kTextPrimary);
			add(caption);
			auto *field = new EditorNumber(bar, low, high, low, wxSize(39, 21));
			field->Bind(wxEVT_SPINCTRL, [this, bar, field, member](wxSpinEvent&) {
				if (!doc_ || bar != measure_bar_.get() || bar->IsBeingDeleted()) return;
				auto& data = doc_->measurements;
				data.groups[data.group].*member = field->GetValue();
				Refresh(false);
			});
			add(field, 8);
			return field;
		};
		bar->marker_size = number(_("Marker Size"), 1, 10, &CountGroup::marker_size);
		bar->label_size = number(_("Label Size"), 8, 72, &CountGroup::label_size);
	}
	if (bar->selection) {
		bar->selection->Bind(wxEVT_COMBOBOX, [this, bar](wxCommandEvent& e) {
			if (!doc_ || e.GetSelection() < 0 || bar != measure_bar_.get()) return;
			auto& data = doc_->measurements;
			int index = e.GetSelection();
			if (bar->tool == ToolId::Count && index < int(data.groups.size())) {
				data.group = index;
				data.mark = -1;
			}
			else if (bar->tool == ToolId::ColorSampler && index < int(data.samples.size())) data.sample = index;
			SetFocus();
			SyncMeasureOptions();
			Refresh(false);
		});
	}
	bar->SetSizer(row);
	SyncMeasureOptions();
	return bar;
}

void PsCanvasPanel::SyncMeasureOptions() {
	if (!doc_ || !opts_) return;
	if (!measure_drag_.active) CheckExtent(*doc_);
	auto *panel = measure_bar_.get();
	if (!panel || panel->IsBeingDeleted()) return;
	auto *bar = static_cast<MeasureBar *>(panel);
	if (bar->tool != opts_->active_tool) return;
	auto const& data = doc_->measurements;
	auto select = [bar](wxArrayString const& items, int index) {
		if (bar->selection->GetStrings() != items) {
			bar->selection->Clear();
			bar->selection->Append(items);
		}
		if (bar->selection->GetSelection() != index) bar->selection->SetSelection(index);
		bar->selection->Enable(index >= 0);
	};
	wxString text;
	if (bar->tool == ToolId::Ruler) {
		text = Readout(*doc_, view_.ruler_unit);
		if (bar->size->GetSelection() != int(view_.ruler_unit)) bar->size->SetSelection(int(view_.ruler_unit));
		bar->straighten->Enable(data.line.size > 1 && StraightenAngle(data.line) != 0);
		bar->clear->Enable(data.line.size > 0);
		bar->copy->Enable(data.line.size > 0);
	}
	else if (bar->tool == ToolId::ColorSampler) {
		if (bar->size->GetSelection() != data.sample_size) bar->size->SetSelection(data.sample_size);
		if (bar->source->GetSelection() != int(data.all_layers)) bar->source->SetSelection(int(data.all_layers));
		wxArrayString samples;
		for (int i = 0; i < int(data.samples.size()); ++i) samples.Add(wxString::Format("#%d", i + 1));
		select(samples, data.sample);
		auto color = Sample(*doc_, data.sample);
		if (data.sample < 0) text = _("Click to add up to 10 samplers. Alt-click to remove.");
		else {
			auto point = data.samples[data.sample];
			text = wxString::Format("X: %d   Y: %d   ", point.x, point.y);
			if (color) text += wxString::Format("#%s   R: %d   G: %d   B: %d   A: %d",
				Hex(*color), color->r, color->g, color->b, color->a);
			else text += wxString::FromUTF8("—");
		}
		bar->swatch->Enable(color && color->a);
		bar->swatch->SetBackgroundColour(color && color->a ? wxColour(color->r, color->g, color->b) : kInputBg);
		bar->swatch->Refresh(false);
		bar->clear->Enable(!data.samples.empty());
		bar->copy->Enable(!data.samples.empty());
	}
	else {
		auto const& group = data.groups[data.group];
		int total = 0;
		wxArrayString groups;
		for (auto const& item : data.groups) {
			total += int(item.marks.size());
			groups.Add(GroupName(item));
		}
		select(groups, data.group);
		text = wxString::Format(_("Count: %d   Total: %d"), int(group.marks.size()), total);
		bar->marker_size->SetValue(group.marker_size);
		bar->label_size->SetValue(group.label_size);
		bar->swatch->SetBackgroundColour(ToWx(GroupInk(group)));
		bar->swatch->Refresh(false);
		bar->eye->SetSelected(group.visible);
		bar->delete_group->Enable(data.groups.size() > 1);
		bar->clear->Enable(!group.marks.empty());
	}
	if (text != bar->readout->GetLabel()) {
		bar->readout->SetLabel(text);
		bar->readout->SetToolTip(text);
	}
}

void PsCanvasPanel::BeginMeasure(wxMouseEvent& ev) {
	if (!doc_ || !opts_ || HasCapture() || !ViewportRect().Contains(ev.GetPosition())) return;
	auto tool = opts_->active_tool;
	auto& data = doc_->measurements;
	auto at = ScreenToDoc(ev.GetPosition());
	auto point = Pixel(at);
	auto hit = view_.extras ? HitMeasure(data, tool, at, FromDIP(6) / zoom_) : Hit{};
	if (hit.index < 0 && !Inside(*doc_, point)) return;
	auto& drag = measure_drag_;
	drag = {};
	drag.start = point;
	if (tool == ToolId::Ruler) {
		drag.kind = MeasureDrag::Kind::Ruler;
		auto& line = data.line;
		drag.previous_line = line;
		drag.start = {wxRound(at.x), wxRound(at.y)};
		if (hit.index < 0) {
			line = {};
			line.size = 2;
			line.points[0] = line.points[1] = drag.start;
			line.selected = 1;
		}
		else if (ev.AltDown() && hit.index != line_body) {
			// Either endpoint can become the vertex of a new protractor.
			if (hit.index != 0) {
				auto vertex = line.points[hit.index];
				line.points[1] = line.points[0];
				line.points[0] = vertex;
			}
			line.size = 3;
			line.points[2] = line.points[0];
			line.selected = 2;
		}
		else line.selected = hit.index == line_body ? -1 : hit.index;
		if (line.selected >= 0) drag.original = line.points[line.selected];
	}
	else {
		bool count = tool == ToolId::Count;
		drag.kind = count ? MeasureDrag::Kind::Count : MeasureDrag::Kind::Sample;
		int& selected = count ? data.mark : data.sample;
		drag.previous_group = data.group;
		drag.previous_index = selected;
		if (count && hit.group >= 0) data.group = hit.group;
		auto& group = data.groups[data.group];
		auto& points = count ? group.marks : data.samples;
		if (ev.AltDown()) {
			if (hit.index < 0) return;
			selected = hit.index;
			Remove(points, selected);
			SyncMeasureOptions();
			Refresh(false);
			return;
		}
		if (hit.index < 0) {
			if (!count && int(points.size()) >= max_samples) {
				wxMessageBox(_("You can place up to 10 color samplers. Alt-click a sampler to remove it."),
					_("Color Sampler"), wxOK | wxICON_INFORMATION, this);
				return;
			}
			if (count && !group.visible) {
				drag.revealed_group = true;
				group.visible = true;
			}
			drag.added = true;
			selected = int(points.size());
			points.push_back(point);
		}
		else selected = hit.index;
		drag.original = points[selected];
	}
	drag.active = true;
	CaptureMouse();
	SyncMeasureOptions();
	Refresh(false);
}

void PsCanvasPanel::MoveMeasure(wxMouseEvent& ev) {
	if (!doc_ || !opts_) return;
	auto& drag = measure_drag_;
	auto& data = doc_->measurements;
	auto at = ScreenToDoc(ev.GetPosition());
	if (!drag.active) {
		if (space_down_ || guide_cursor_ || panning_ || xform_.active || HasCapture() || view_drag_ != ViewDrag::None) return;
		auto tool = opts_->active_tool;
		if (!IsMeasureTool(tool) || !ViewportRect().Contains(ev.GetPosition())) return;
		bool hit = view_.extras && HitMeasure(data, tool, at, FromDIP(6) / zoom_).index >= 0;
		SetCursor(wxCursor(hit ? wxCURSOR_SIZING : wxCURSOR_CROSS));
		return;
	}
	if (!ev.LeftIsDown() && !ev.LeftUp()) return;
	if (drag.kind == MeasureDrag::Kind::Ruler) {
		auto& line = data.line;
		auto before = line.points;
		MeasurePoint delta{wxRound(at.x) - drag.start.x, wxRound(at.y) - drag.start.y};
		if (line.selected < 0) {
			line.points = drag.previous_line.points;
			MoveLine(*doc_, line, delta);
		}
		else {
			auto end = MeasurePoint{drag.original.x + delta.x, drag.original.y + delta.y};
			auto anchor = line.points[line.selected == 0 ? 1 : 0];
			line.points[line.selected] = ev.ShiftDown() ? Constrain(*doc_, anchor, end) : Bounded(end, doc_->width, doc_->height);
		}
		if (line.points == before) return;
		// Include both arm positions and the angle arc in the damaged region.
		wxRect dirty;
		for (int i = 0; i < line.size; ++i) {
			auto from = DocToScreen({float(before[i].x), float(before[i].y)});
			auto to = DocToScreen({float(line.points[i].x), float(line.points[i].y)});
			dirty.Union(wxRect(from, to));
		}
		dirty.Inflate(FromDIP(line.size == 3 ? 27 : 9)).Intersect(ViewportRect());
		if (!dirty.IsEmpty()) RefreshRect(dirty, false);
	}
	else {
		bool count = drag.kind == MeasureDrag::Kind::Count;
		auto& group = data.groups[data.group];
		auto& point = count ? group.marks[data.mark] : data.samples[data.sample];
		auto pixel = Pixel(at);
		MeasurePoint next{drag.original.x + pixel.x - drag.start.x, drag.original.y + pixel.y - drag.start.y};
		if (next == point) return;
		int digits = count ? int(std::to_string(data.mark + 1).size()) : 2;
		int label = count ? group.label_size : 12;
		auto padding = FromDIP(wxSize(20 + (digits + 1) * label, 16 + label * 2));
		for (auto mark : {point, next}) {
			auto center = DocToScreen({mark.x + .5f, mark.y + .5f});
			auto damage = wxRect(center, center).Inflate(padding).Intersect(ViewportRect());
			if (!damage.IsEmpty()) RefreshRect(damage, false);
		}
		point = next;
		drag.outside = !Inside(*doc_, point);
		SetCursor(wxCursor(drag.outside ? wxCURSOR_NO_ENTRY : wxCURSOR_SIZING));
		if (count) return;
	}
	SyncMeasureOptions();
}

void PsCanvasPanel::EndMeasure(bool cancel) {
	auto& drag = measure_drag_;
	if (!drag.active) return;
	drag.active = false;
	if (HasCapture()) ReleaseMouse();
	SetCursor(wxNullCursor);
	if (!doc_) return;
	auto& data = doc_->measurements;
	if (drag.kind == MeasureDrag::Kind::Ruler) {
		auto& line = data.line;
		auto const& p = line.points;
		if (cancel || p[0] == p[1] || (line.size == 3 && p[0] == p[2])) line = drag.previous_line;
	}
	else {
		bool count = drag.kind == MeasureDrag::Kind::Count;
		int& selected = count ? data.mark : data.sample;
		auto& points = count ? data.groups[data.group].marks : data.samples;
		if (cancel || (drag.added && drag.outside)) {
			if (drag.revealed_group) data.groups[data.group].visible = false;
			if (drag.added) points.pop_back();
			else points[selected] = drag.original;
			data.group = drag.previous_group;
			selected = drag.previous_index;
		}
		else if (drag.outside) Remove(points, selected);
		else if (drag.added && !count && points.size() == 1 && opts_->active_tool == ToolId::Eyedropper) {
			data.sample_size = std::clamp(opts_->eyedropper_radius, 0, 2);
			data.all_layers = opts_->eyedropper_all_layers;
		}
	}
	SyncMeasureOptions();
	Refresh(false);
}

bool PsCanvasPanel::MeasureKey(wxKeyEvent& ev) {
	if (!opts_ || !doc_) return false;
	int key = ev.GetKeyCode();
	if (measure_drag_.active) {
		if (key == WXK_ESCAPE || (ev.CmdDown() && key == 'Z')) {
			EndMeasure(true);
			return true;
		}
		return false;
	}
	auto tool = opts_->active_tool;
	if (!IsMeasureTool(tool) || xform_.active || HasCapture() || ev.CmdDown() || ev.AltDown()) return false;
	if (key == WXK_DELETE || key == WXK_BACK) {
		MeasureCommand(ev.ShiftDown() || tool == ToolId::Ruler ? ClearPoints : RemovePoint);
		return true;
	}
	if (key != WXK_LEFT && key != WXK_RIGHT && key != WXK_UP && key != WXK_DOWN) return false;
	int step = ev.ShiftDown() ? 10 : 1;
	MeasurePoint delta{(int(key == WXK_RIGHT) - int(key == WXK_LEFT)) * step, (int(key == WXK_DOWN) - int(key == WXK_UP)) * step};
	auto& data = doc_->measurements;
	if (tool == ToolId::Ruler) {
		auto& line = data.line;
		if (line.selected < 0) MoveLine(*doc_, line, delta);
		else {
			auto moved = line.points;
			auto& point = moved[line.selected];
			point = Bounded({point.x + delta.x, point.y + delta.y}, doc_->width, doc_->height);
			if (moved[0] != moved[1] && (line.size != 3 || moved[0] != moved[2])) line.points = moved;
		}
	}
	else {
		bool count = tool == ToolId::Count;
		int index = count ? data.mark : data.sample;
		if (index < 0 || (count && !data.groups[data.group].visible)) return true;
		auto& point = count ? data.groups[data.group].marks[index] : data.samples[index];
		point = Bounded({point.x + delta.x, point.y + delta.y}, doc_->width - 1, doc_->height - 1);
	}
	SyncMeasureOptions();
	Refresh(false);
	return true;
}

void PsCanvasPanel::MeasureMenu(wxPoint position) {
	if (!doc_ || !opts_ || HasCapture()) return;
	auto *document = doc_;
	auto tool = opts_->active_tool;
	auto& data = doc_->measurements;
	auto hit = view_.extras ? HitMeasure(data, tool, ScreenToDoc(position), FromDIP(6) / zoom_) : Hit{};
	EditorMenu menu;
	if (tool == ToolId::Ruler) {
		menu.Append(CopyMeasurement, _("Copy Measurement"))->Enable(data.line.size > 0);
		menu.Append(Straighten, _("Straighten"))->Enable(data.line.size > 1 && StraightenAngle(data.line) != 0);
		menu.AppendSeparator();
		menu.Append(RemoveArm, _("Remove Second Arm"))->Enable(data.line.size == 3);
		menu.Append(ClearPoints, _("Clear Measurement"))->Enable(data.line.size > 0);
	}
	else if (tool == ToolId::ColorSampler) {
		if (hit.index >= 0) data.sample = hit.index;
		auto color = Sample(*doc_, data.sample);
		menu.Append(Foreground, _("Set Foreground Color"))->Enable(color && color->a);
		menu.Append(Background, _("Set Background Color"))->Enable(color && color->a);
		menu.Append(CopyHex, _("Copy Color's Hex Code"))->Enable(bool(color));
		menu.Append(CopySamples, _("Copy All Samples"))->Enable(!data.samples.empty());
		menu.AppendSeparator();
		menu.Append(RemovePoint, _("Delete Sampler"))->Enable(data.sample >= 0);
		menu.Append(ClearPoints, _("Clear All"))->Enable(!data.samples.empty());
	}
	else if (tool == ToolId::Count) {
		if (hit.index >= 0) {
			data.group = hit.group;
			data.mark = hit.index;
		}
		auto const& group = data.groups[data.group];
		menu.Append(NewGroup, _("New Count Group..."));
		menu.Append(RenameGroup, _("Rename Count Group..."));
		menu.Append(DeleteGroup, _("Delete Count Group"))->Enable(data.groups.size() > 1);
		menu.AppendCheckItem(GroupVisibility, _("Show Count Group"))->Check(group.visible);
		menu.Append(GroupColor, _("Count Color..."));
		menu.AppendSeparator();
		menu.Append(RemovePoint, _("Remove Count Marker"))->Enable(data.mark >= 0 && group.visible);
		menu.Append(ClearPoints, _("Clear Count Group"))->Enable(!group.marks.empty());
		bool any = std::any_of(data.groups.begin(), data.groups.end(), [](CountGroup const& g) { return !g.marks.empty(); });
		menu.Append(ClearGroups, _("Clear All Counts"))->Enable(any);
	}
	else return;
	SyncMeasureOptions();
	Refresh(false);
	int id = GetPopupMenuSelectionFromUser(menu, position);
	if (doc_ == document && opts_->active_tool == tool) MeasureCommand(id);
}

void PsCanvasPanel::MeasureCommand(int id) {
	if (!doc_ || !opts_ || id <= 0 || HasCapture() || xform_.active) return;
	auto& data = doc_->measurements;
	auto tool = opts_->active_tool;
	auto& group = data.groups[data.group];
	switch (id) {
	case ClearPoints:
		if (tool == ToolId::Ruler) data.line = {};
		else if (tool == ToolId::ColorSampler) { data.samples.clear(); data.sample = -1; }
		else if (tool == ToolId::Count) { group.marks.clear(); data.mark = -1; }
		break;
	case RemovePoint:
		if (tool == ToolId::ColorSampler) Remove(data.samples, data.sample);
		if (tool == ToolId::Count && group.visible) Remove(group.marks, data.mark);
		break;
	case Foreground: case Background: case CopyHex: {
		auto color = Sample(*doc_, data.sample);
		if (!color) return;
		if (id == CopyHex) { CopyText(this, Hex(*color)); return; }
		if (!color->a) return;
		color->a = 255;
		if (id == Foreground) opts_->fg = *color;
		else opts_->bg = *color;
		if (cb_.on_color_changed) cb_.on_color_changed();
		return;
	}
	case CopySamples:
		CopyText(this, SampleTable(*doc_));
		return;
	case CopyMeasurement:
		CopyText(this, Readout(*doc_, view_.ruler_unit));
		return;
	case RemoveArm:
		if (data.line.size != 3) return;
		data.line.size = 2;
		data.line.selected = -1;
		break;
	case Straighten: {
		if (data.line.size < 2 || !cb_.on_view_tool) return;
		double angle = StraightenAngle(data.line);
		if (!angle) return;
		// Changing tools destroys the current button. Let its event unwind first.
		CallAfter([this, document = doc_, angle] {
			if (doc_ != document || !opts_ || opts_->active_tool != ToolId::Ruler || HasCapture()) return;
			cb_.on_view_tool(ToolId::Crop);
			if (doc_ == document && opts_->active_tool == ToolId::Crop) StraightenCrop(angle);
		});
		return;
	}
	case GroupVisibility:
		group.visible = !group.visible;
		break;
	case GroupColor:
		if (auto color = ShowPsColorPicker(this, _("Count Color"), GroupInk(group)))
			group.color = {color->r, color->g, color->b};
		break;
	case NewGroup: {
		auto name = AskGroupName(this, _("New Count Group"), wxString::Format(_("Count Group %d"), data.next_group));
		if (name.empty()) return;
		constexpr std::array<std::uint8_t, 3> palette[] = {
			{0, 220, 240}, {255, 182, 42}, {244, 75, 177}, {107, 238, 92}, {156, 130, 255}
		};
		CountGroup next;
		next.name = std::move(name);
		next.marker_size = group.marker_size;
		next.label_size = group.label_size;
		next.color = palette[(data.next_group - 1) % std::size(palette)];
		data.groups.push_back(std::move(next));
		++data.next_group;
		data.group = int(data.groups.size()) - 1;
		data.mark = -1;
		break;
	}
	case RenameGroup: {
		auto name = AskGroupName(this, _("Rename Count Group"), GroupName(group));
		if (!name.empty()) group.name = std::move(name);
		break;
	}
	case DeleteGroup:
		if (data.groups.size() < 2) return;
		data.groups.erase(data.groups.begin() + data.group);
		data.group = std::min(data.group, int(data.groups.size()) - 1);
		data.mark = -1;
		break;
	case ClearGroups:
		for (auto& item : data.groups) item.marks.clear();
		data.mark = -1;
		break;
	default: return;
	}
	SetFocus();
	SyncMeasureOptions();
	Refresh(false);
}

void PsCanvasPanel::PaintMeasure(wxDC& dc) {
	if (!doc_ || !opts_ || (!view_.extras && !measure_drag_.active)) return;
	auto tool = opts_->active_tool;
	auto const& data = doc_->measurements;
	auto viewport = ViewportRect();
	auto screen = [&](MeasurePoint point, float offset = 0.f) {
		return DocToScreen({point.x + offset, point.y + offset});
	};
	if (tool == ToolId::Ruler) {
		auto const& line = data.line;
		if (line.size < 2) return;
		std::array<wxPoint, 3> points;
		for (int i = 0; i < line.size; ++i) points[i] = screen(line.points[i]);
		int radius = FromDIP(5);
		dc.SetBrush(*wxTRANSPARENT_BRUSH);
		for (bool outline : {true, false}) {
			dc.SetPen(wxPen(outline ? *wxBLACK : *wxWHITE, outline ? FromDIP(3) : 1));
			for (int i = 1; i < line.size; ++i) dc.DrawLine(points[0], points[i]);
			for (int i = 0; i < line.size; ++i) {
				auto pt = points[i];
				dc.DrawLine(pt.x - radius, pt.y, pt.x + radius + 1, pt.y);
				dc.DrawLine(pt.x, pt.y - radius, pt.x, pt.y + radius + 1);
				if (line.selected == i) dc.DrawCircle(pt, radius + FromDIP(1));
			}
			if (line.size < 3) continue;
			auto center = points[0];
			double arc = Angle(line);
			double angle = Direction(line.points[0], line.points[1]);
			double length = FromDIP(24);
			for (int i : {1, 2}) length = std::min(length, .5 * std::hypot(points[i].x - center.x, points[i].y - center.y));
			if (length <= radius) continue;
			std::array<wxPoint, 25> path;
			for (int i = 0; i < int(path.size()); ++i) {
				double theta = angle + arc * i / (path.size() - 1);
				path[i] = center + wxPoint(wxRound(length * std::cos(theta)), -wxRound(length * std::sin(theta)));
			}
			dc.DrawLines(int(path.size()), path.data());
		}
		return;
	}
	if (tool != ToolId::ColorSampler && tool != ToolId::Eyedropper && tool != ToolId::Count) return;
	auto label = [&](wxPoint at, int index, wxColour ink, wxColour outline) {
		auto text = wxString::Format("%d", index + 1);
		auto size = dc.GetTextExtent(text);
		if (at.x + size.x > viewport.GetRight()) at.x -= size.x + FromDIP(14);
		if (at.y < viewport.GetTop()) at.y += size.y + FromDIP(8);
		dc.SetTextForeground(outline);
		for (int d : {-1, 1}) {
			dc.DrawText(text, at.x + d, at.y);
			dc.DrawText(text, at.x, at.y + d);
		}
		dc.SetTextForeground(ink);
		dc.DrawText(text, at);
	};
	dc.SetBackgroundMode(wxTRANSPARENT);
	if (tool == ToolId::Count) {
		wxRect damage;
		dc.GetClippingBox(damage);
		for (int g = 0; g < int(data.groups.size()); ++g) {
			auto const& group = data.groups[g];
			if (!group.visible || group.marks.empty()) continue;
			auto color = GroupInk(group);
			auto ink = ToWx(color);
			auto border = (299 * color.r + 587 * color.g + 114 * color.b < 128000) ? *wxWHITE : *wxBLACK;
			dc.SetFont(EditorFont(this, group.label_size - 1).Bold());
			dc.SetPen(wxPen(border));
			wxBrush fill(ink);
			int radius = FromDIP(group.marker_size);
			int height = dc.GetCharHeight();
			int width = dc.GetTextExtent(wxString::Format("%d", int(group.marks.size()))).x;
			auto visible = damage;
			visible.Inflate(width + FromDIP(20), height + FromDIP(16)).Intersect(viewport);
			for (int i = 0; i < int(group.marks.size()); ++i) {
				auto pt = screen(group.marks[i], .5f);
				if (!visible.Contains(pt) || !Inside(*doc_, group.marks[i])) continue;
				dc.SetBrush(fill);
				dc.DrawCircle(pt, radius);
				if (g == data.group && i == data.mark) {
					dc.SetBrush(*wxTRANSPARENT_BRUSH);
					dc.DrawCircle(pt, radius + FromDIP(3));
				}
				label(pt + wxPoint(radius + FromDIP(3), -height), i, ink, border);
			}
		}
		return;
	}
	dc.SetFont(EditorFont(this, 11).Bold());
	dc.SetBrush(*wxTRANSPARENT_BRUSH);
	int radius = FromDIP(6);
	for (int i = 0; i < int(data.samples.size()); ++i) {
		auto pt = screen(data.samples[i], .5f);
		if (!viewport.Contains(pt) || !Inside(*doc_, data.samples[i])) continue;
		auto ink = i == data.sample ? wxColour(48, 220, 255) : *wxWHITE;
		for (bool outline : {true, false}) {
			dc.SetPen(wxPen(outline ? *wxBLACK : ink, outline ? FromDIP(3) : 1));
			dc.DrawCircle(pt, radius - FromDIP(2));
			dc.DrawLine(pt.x - radius, pt.y, pt.x + radius + 1, pt.y);
			dc.DrawLine(pt.x, pt.y - radius, pt.x, pt.y + radius + 1);
		}
		label(pt + wxPoint(radius, -dc.GetCharHeight()), i, ink, *wxBLACK);
	}
}

} // namespace image_editor::ui
