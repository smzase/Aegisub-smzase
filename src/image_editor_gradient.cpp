// Copyright (c) 2026, Aegisub-smzase contributors
//
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.

#include "image_editor_gradient.h"
#include "image_editor_controls.h"
#include "image_editor_dialogs.h"

#include <libaegisub/io.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <future>
#include <iterator>
#include <map>
#include <numbers>
#include <ostream>
#include <set>
#include <wx/combobox.h>
#include <wx/dialog.h>
#include <wx/display.h>
#include <wx/file.h>
#include <wx/filedlg.h>
#include <wx/filename.h>
#include <wx/frame.h>
#include <wx/log.h>
#include <wx/msgdlg.h>
#include <wx/snglinst.h>
#include <wx/stattext.h>
#include <wx/timer.h>
#include <wx/utils.h>
#include <wx/vlbox.h>

namespace image_editor::ui {

void DrawGradientStrip(wxDC& dc, wxRect const& rect, LayerAdjustment const& settings) {
	if (rect.width <= 0 || rect.height <= 0) return;
	auto ramp = GradientRamp(settings, rect.width);
	wxImage result(rect.width, rect.height, false);
	auto *dest = result.GetData();
	int tile = std::max(3, std::min(rect.height / 3, 8));
	for (int y = 0; y < rect.height; ++y) {
		for (int x = 0; x < rect.width; ++x) {
			auto c = ramp[x];
			int base = ((x / tile + y / tile) & 1) ? 192 : 255;
			for (int channel : {c.r, c.g, c.b})
				*dest++ = static_cast<uint8_t>((channel * c.a + base * (255 - c.a) + 127) / 255);
		}
	}
	dc.DrawBitmap(wxBitmap(result), rect.GetPosition());
}

namespace {

wxString preset_path;

wxStaticText *Label(wxWindow *parent, wxString const& label) {
	auto *control = new wxStaticText(parent, wxID_ANY, label);
	control->SetForegroundColour(kTextPrimary);
	control->SetFont(parent->GetFont());
	return control;
}

wxBitmap StripBitmap(wxSize size, LayerAdjustment const& settings) {
	wxBitmap bitmap(size.x, size.y);
	wxMemoryDC dc(bitmap);
	DrawGradientStrip(dc, wxRect(size), settings);
	dc.SelectObject(wxNullBitmap);
	return bitmap;
}

void ExpandTracks(LayerAdjustment& settings) {
	if (settings.gradient_colors.size() < 2)
		settings.gradient_colors = {{0, 50, settings.color}, {4096, 50, settings.color2}};
	if (settings.gradient_opacity.size() < 2)
		settings.gradient_opacity = {{0, 50, settings.color}, {4096, 50, settings.color2}};
}

void SyncEndpoints(LayerAdjustment& settings) {
	settings.color = settings.gradient_colors.front().color;
	settings.color2 = settings.gradient_colors.back().color;
	settings.color.a = settings.gradient_opacity.front().color.a;
	settings.color2.a = settings.gradient_opacity.back().color.a;
	// PSD and GRD store RGB and opacity in separate records.
	for (auto& stop : settings.gradient_colors) stop.color.a = 255;
	for (auto& stop : settings.gradient_opacity) stop.color = {0, 0, 0, stop.color.a};
}

void ApplyRamp(LayerAdjustment const& source, LayerAdjustment& target) {
	target.color = source.color;
	target.color2 = source.color2;
	target.values[10] = LegacyGradient(source) ? 100 : source.values[10];
	target.gradient_colors = source.gradient_colors;
	target.gradient_opacity = source.gradient_opacity;
}

LayerAdjustment PresetRamp(LayerAdjustment const& current) {
	LayerAdjustment sample;
	sample.kind = AdjustmentKind::Gradient;
	sample.values[2] = 100;
	sample.values[11] = 1;
	ApplyRamp(current, sample);
	ExpandTracks(sample);
	SyncEndpoints(sample);
	return sample;
}

std::vector<GradientPreset> DefaultGradients(LayerAdjustment const& current) {
	std::vector<GradientPreset> presets;
	wxString group = _("Basics");
	auto add = [&](wxString const& name, std::initializer_list<RGBA> colors) {
		LayerAdjustment sample;
		for (auto color : colors) {
			int position = static_cast<int>(sample.gradient_colors.size() * 4096 / (colors.size() - 1));
			sample.gradient_colors.push_back({position, 50, color});
			sample.gradient_opacity.push_back({position, 50, color});
		}
		if (std::all_of(colors.begin(), colors.end(), [](RGBA c) { return c.a == 255; }))
			sample.gradient_opacity.clear();
		presets.push_back({name.utf8_string(), {group.utf8_string()}, PresetRamp(sample)});
	};
	// These first three indices are shared with GradientType in the tool bar.
	auto first = current.color;
	first.a = 255;
	add(_("Start to End"), {first, current.color2});
	add(_("Start to Transparent"), {first, {first.r, first.g, first.b, 0}});
	add(_("Black, White"), {{0, 0, 0}, {255, 255, 255}});
	add(_("Spotlight"), {{255, 255, 255, 0}, {255, 255, 255}, {255, 255, 255, 0}});
	add(_("Edge Shadow"), {{0, 0, 0}, {0, 0, 0, 0}, {0, 0, 0}});
	add(_("Spectrum"), {{255, 0, 0}, {255, 255, 0}, {0, 255, 0}, {0, 255, 255}, {0, 0, 255}, {255, 0, 255}, {255, 0, 0}});
	group = _("Cool Colors");
	add(_("Blue"), {{0, 48, 125}, {31, 133, 228}, {108, 229, 251}});
	add(_("Violet"), {{75, 35, 137}, {163, 112, 241}, {233, 183, 245}});
	add(_("Green"), {{0, 100, 79}, {61, 202, 128}, {221, 255, 176}});
	add(_("Lagoon"), {{6, 32, 55}, {18, 128, 137}, {157, 253, 224}});
	add(_("Northern Lights"), {{5, 18, 45}, {56, 93, 182}, {38, 223, 180}, {197, 255, 135}});
	add(_("Lilac Mist"), {{156, 163, 228}, {219, 204, 250}, {250, 244, 255}});
	group = _("Warm Colors");
	add(_("Sunset"), {{64, 25, 113}, {243, 69, 113}, {255, 208, 91}});
	add(_("Pink"), {{209, 147, 147}, {197, 34, 109}});
	add(_("Coral"), {{219, 54, 78}, {255, 143, 120}, {255, 232, 197}});
	add(_("Amber"), {{114, 34, 23}, {245, 109, 4}, {255, 226, 102}});
	add(_("Peach"), {{255, 183, 151}, {255, 242, 199}});
	add(_("Embers"), {{25, 2, 9}, {164, 26, 9}, {253, 134, 18}, {255, 246, 190}});
	group = _("Metals");
	add(_("Gold"), {{137, 75, 33}, {255, 232, 114}, {188, 119, 42}, {252, 226, 144}});
	add(_("Silver"), {{99, 112, 132}, {244, 250, 255}, {135, 150, 170}, {231, 241, 255}});
	add(_("Copper"), {{85, 32, 12}, {205, 103, 45}, {255, 218, 180}, {146, 55, 20}});
	add(_("Rose Gold"), {{126, 72, 70}, {255, 205, 184}, {207, 131, 134}, {255, 234, 219}});
	add(_("Steel"), {{27, 38, 49}, {166, 188, 210}, {61, 85, 114}, {211, 228, 246}});
	add(_("Chrome"), {{50, 61, 76}, {244, 255, 255}, {38, 35, 39}, {173, 157, 141}, {250, 249, 242}});
	return presets;
}

bool ReadGradientFile(wxString const& path, std::string& bytes) {
	wxLogNull quiet;
	if (!wxFileExists(path)) return true;
	wxFile file(path);
	auto length = file.IsOpened() ? file.Length() : wxInvalidOffset;
	if (length <= 0 || length > static_cast<wxFileOffset>(MaxGradientFileBytes)) return false;
	bytes.resize(static_cast<size_t>(length));
	return file.Read(bytes.data(), bytes.size()) == length;
}

bool WriteGradientFile(wxString const& path, std::string const& bytes) {
	try {
		agi::io::Save file(agi::fs::path(path.utf8_string()), true, true);
		auto& output = file.Get();
		output.exceptions(std::ios::badbit | std::ios::failbit);
		output.write(bytes.data(), bytes.size());
		output.flush();
		return true;
	}
	catch (agi::Exception const&) { return false; }
	catch (std::exception const&) { return false; }
}

using GradientGroup = std::vector<std::string>;

wxString GroupLabel(GradientGroup const& groups) {
	wxString label;
	for (auto const& group : groups) {
		if (!label.empty()) label += " / ";
		label += wxString::FromUTF8(group);
	}
	return label.empty() ? _("Custom Gradients") : label;
}

// Use virtual rows instead of a child window for every thumbnail. A GRD
// can hold hundreds of presets with independently positioned opacity stops.
class GradientList final : public wxVListBox {
	struct Folder {
		wxString label;
		std::vector<int> items;
		bool expanded;
	};
	struct Row {
		size_t folder;
		int first;
	};
	std::vector<GradientPreset> const& items;
	size_t const builtin_count;
	std::vector<Folder> folders;
	std::vector<Row> rows;
	std::set<wxString> collapsed;
	wxBitmap folder_icon;
	wxString filter;
	int method, columns, column = 0;
	bool names = false;

	int Columns() const { return names ? 1 : columns; }

	int Width() const { return std::max(1, GetClientSize().x / Columns()); }

	int Item(int row, int col) const {
		if (row < 0 || col < 0 || row >= static_cast<int>(rows.size()) || rows[row].first < 0) return wxNOT_FOUND;
		auto const& folder = folders[rows[row].folder];
		int offset = rows[row].first + col;
		return offset < static_cast<int>(folder.items.size()) ? folder.items[offset] : wxNOT_FOUND;
	}

	void BuildRows(int active, int header = wxNOT_FOUND) {
		SetSelection(wxNOT_FOUND);
		SetItemCount(0);
		rows.clear();
		int selection = wxNOT_FOUND;
		column = 0;
		for (size_t i = 0; i < folders.size(); ++i) {
			auto const& group = folders[i];
			if (static_cast<int>(i) == header) selection = static_cast<int>(rows.size());
			rows.push_back({i, wxNOT_FOUND});
			if (!group.expanded) continue;
			for (int n = 0; n < static_cast<int>(group.items.size()); ++n) {
				if (n % Columns() == 0) rows.push_back({i, n});
				if (group.items[n] == active) {
					column = n % Columns();
					selection = static_cast<int>(rows.size() - 1);
				}
			}
		}
		SetItemCount(rows.size());
		SetSelection(selection);
		if (selection < 0 && !rows.empty()) ScrollToRow(0);
		Refresh(false);
	}

	void DrawHeader(wxDC& dc, wxRect rect, Folder const& group) const {
		int x = rect.x + FromDIP(11), y = rect.y + rect.height / 2;
		int d = FromDIP(3);
		dc.SetPen(wxPen(kTextMuted));
		if (group.expanded) {
			dc.DrawLine(x - d, y - d / 2, x, y + d / 2);
			dc.DrawLine(x, y + d / 2, x + d, y - d / 2);
		}
		else {
			dc.DrawLine(x - d / 2, y - d, x + d / 2, y);
			dc.DrawLine(x + d / 2, y, x - d / 2, y + d);
		}
		dc.DrawBitmap(folder_icon, rect.x + FromDIP(20), y - folder_icon.GetHeight() / 2, true);
		rect.x += FromDIP(42);
		rect.width -= FromDIP(47);
		dc.DrawLabel(wxControl::Ellipsize(group.label, dc, wxELLIPSIZE_MIDDLE, rect.width), rect, wxALIGN_CENTER_VERTICAL);
	}

	wxCoord OnMeasureItem(size_t row) const override {
		return FromDIP(rows[row].first < 0 ? 23 : 32);
	}

	void OnDrawBackground(wxDC& dc, wxRect const& rect, size_t row) const override {
		bool header = rows[row].first < 0;
		dc.SetBrush(wxBrush(header ? kPanelHeaderBg : kInputBg));
		dc.SetPen(wxPen(header && IsSelected(row) ? kAccentBlue : kInputBg));
		dc.DrawRectangle(rect);
	}

	void OnDrawItem(wxDC& dc, wxRect const& rect, size_t row) const override {
		dc.SetFont(GetFont());
		dc.SetTextForeground(kTextPrimary);
		if (rows[row].first < 0) return DrawHeader(dc, rect, folders[rows[row].folder]);
		int width = Width();
		for (int col = 0; col < Columns(); ++col) {
			int index = Item(static_cast<int>(row), col);
			if (index < 0) break;
			wxRect cell(rect.x + col * width, rect.y, width, rect.height);
			auto const& item = items[index];
			if (IsSelected(row) && column == col) {
				dc.SetBrush(wxBrush(kPanelRowSel));
				dc.SetPen(wxPen(kAccentBlue, FromDIP(2)));
				dc.DrawRectangle(wxRect(cell).Deflate(1));
			}
			cell.Deflate(FromDIP(3));
			if (names) {
				wxRect label = cell;
				label.x += FromDIP(100);
				label.width -= FromDIP(100);
				dc.DrawLabel(wxControl::Ellipsize(wxString::FromUTF8(item.name), dc, wxELLIPSIZE_END, label.width),
					label, wxALIGN_CENTER_VERTICAL);
				cell.width = FromDIP(90);
			}
			auto sample = item.gradient;
			sample.values[7] = method;
			DrawGradientStrip(dc, cell, sample);
		}
	}

public:
	GradientList(wxWindow *parent, std::vector<GradientPreset> const& items, size_t builtin_count, int method, bool compact)
	: wxVListBox(parent, wxID_ANY, wxDefaultPosition, parent->FromDIP(compact ? wxSize(285, 260) : wxSize(404, 168)), wxBORDER_NONE)
	, items(items), builtin_count(builtin_count), method(method), columns(compact ? 5 : 6) {
		SetName(_("Gradient Presets"));
		SetFont(parent->GetFont());
		SetBackgroundColour(kInputBg);
		folder_icon = MakeLayerGroupIcon(FromDIP(17));
		Bind(wxEVT_MOTION, [this](wxMouseEvent& event) {
			int row = VirtualHitTest(event.GetY());
			int col = event.GetX() / Width();
			int index = col < Columns() ? Item(row, col) : wxNOT_FOUND;
			wxString tip;
			if (index >= 0) tip = wxString::FromUTF8(this->items[index].name);
			else if (row >= 0 && rows[row].first < 0) tip = folders[rows[row].folder].label;
			if (tip != GetToolTipText()) SetToolTip(tip);
		});
	}

	int Index() const { return Item(GetSelection(), column); }
	bool ListMode() const { return names; }
	void SetListMode(bool list) { names = list; BuildRows(Index()); }

	void Reload(wxString query, int active = wxNOT_FOUND) {
		filter = query.Trim().Trim(false).Lower();
		folders.clear();
		std::map<std::pair<bool, GradientGroup>, size_t> groups;
		for (size_t i = 0; i < items.size(); ++i) {
			auto const& item = items[i];
			wxString label = GroupLabel(item.groups);
			if (i >= builtin_count && !item.groups.empty()) label = _("Custom Gradients") + " / " + label;
			if (!filter.empty() && !label.Lower().Contains(filter) &&
				!wxString::FromUTF8(item.name).Lower().Contains(filter)) continue;
			auto [group, added] = groups.emplace(std::pair{i >= builtin_count, item.groups}, folders.size());
			if (added) folders.push_back({label, {}, !filter.empty() || !collapsed.contains(label)});
			auto& folder = folders[group->second];
			folder.items.push_back(static_cast<int>(i));
			if (active == static_cast<int>(i)) {
				collapsed.erase(label);
				folder.expanded = true;
			}
		}
		BuildRows(active);
	}

	void Toggle() {
		int row = GetSelection();
		if (row < 0 || rows[row].first >= 0 || !filter.empty()) return;
		auto folder = rows[row].folder;
		auto& group = folders[folder];
		group.expanded = !group.expanded;
		if (group.expanded) collapsed.erase(group.label);
		else collapsed.insert(group.label);
		BuildRows(wxNOT_FOUND, static_cast<int>(folder));
	}

	bool SelectAt(wxPoint point, bool toggle) {
		int row = VirtualHitTest(point.y);
		if (row < 0) return false;
		int col = point.x / Width();
		if (rows[row].first >= 0 && (col >= Columns() || Item(row, col) < 0)) return false;
		column = rows[row].first < 0 ? 0 : col;
		SetSelection(row);
		if (toggle && rows[row].first < 0) Toggle();
		Refresh(false);
		return true;
	}

	bool SelectFirst() {
		for (size_t i = 0; i < rows.size(); ++i) {
			if (rows[i].first < 0) continue;
			column = 0;
			SetSelection(static_cast<int>(i));
			return true;
		}
		return false;
	}

	void MoveColumn(int step) {
		int row = GetSelection();
		if (row < 0) return;
		if (rows[row].first < 0) {
			if (step && folders[rows[row].folder].expanded != (step > 0)) Toggle();
			return;
		}
		column = std::clamp(column + step, 0, Columns() - 1);
		while (column && Index() < 0) --column;
		Refresh(false);
	}
};

class GradientBrowser final : public wxPanel {
	LayerAdjustment const& current;
	LayerAdjustment const& original;
	std::function<void(int, LayerAdjustment const&)> apply;
	std::vector<GradientPreset> presets;
	size_t const builtin_count;
	std::string loaded;
	wxTextCtrl *search;
	GradientList *list;
	EditorButton *remove;
	bool writable = false;
	bool compact;
	bool managing = false;
	bool menu_closed = false;

	bool Custom() const { return writable && list->Index() >= static_cast<int>(builtin_count); }

	void Error(wxString const& message) {
		wxMessageBox(message, _("Gradient Presets"), wxOK | wxICON_ERROR, this);
	}

	void Select(bool accept = false) {
		remove->Enable(Custom());
		int index = list->Index();
		if (index >= 0 && (accept || !compact)) apply(index, presets[index].gradient);
	}

	void ReadLibrary() {
		if (preset_path.empty() || !ReadGradientFile(preset_path, loaded)) return;
		if (!loaded.empty()) {
			auto library = ReadGrd(loaded, original.color, original.color2);
			if (!library || library->skipped_noise) return;
			auto& items = library->presets;
			presets.insert(presets.end(), std::make_move_iterator(items.begin()), std::make_move_iterator(items.end()));
		}
		writable = true;
	}

	bool SaveLibrary(std::string const& bytes) {
		wxLogNull quiet;
		auto directory = wxFileName(preset_path).GetPath();
		if (!wxDirExists(directory) && !wxFileName::Mkdir(directory, wxS_DIR_DEFAULT, wxPATH_MKDIR_FULL)) return false;
		// Hold the profile lock across the compare and replace. Two editor
		// processes must not silently overwrite each other's saved presets.
#if wxUSE_SNGLINST_CHECKER
		wxSingleInstanceChecker lock;
		if (!lock.Create("Aegisub-ImageEditor-Gradients", directory) || lock.IsAnotherRunning()) return false;
#endif
		std::string data;
		return ReadGradientFile(preset_path, data) && data == loaded && WriteGradientFile(preset_path, bytes);
	}

	void Commit(std::vector<GradientPreset> next, int selected) {
		auto bytes = WriteGrd(std::span<GradientPreset const>(next).subspan(builtin_count));
		if (!bytes || !SaveLibrary(*bytes)) {
			Error(_("Could not save the gradient presets. Reopen the preset list and try again."));
			return;
		}
		loaded = std::move(*bytes);
		presets = std::move(next);
		search->ChangeValue({});
		list->Reload({}, selected);
		remove->Enable(Custom());
	}

	void EditName(bool create) {
		if (!writable || (!create && !Custom())) return;
		if (create && presets.size() - builtin_count >= MaxGradientPresets)
			return Error(wxString::Format(_("The library can hold up to %d custom gradients."), static_cast<int>(MaxGradientPresets)));
		int index = list->Index();
		wxDialog dialog(this, wxID_ANY, create ? _("New Gradient Preset") : _("Rename Gradient"));
		dialog.SetBackgroundColour(kPanelBodyBg);
		dialog.SetFont(GetFont());
		ApplyDarkTitleBar(&dialog);
		auto *layout = new wxBoxSizer(wxVERTICAL);
		auto *fields = new wxFlexGridSizer(2, FromDIP(8), FromDIP(9));
		auto input_size = FromDIP(wxSize(260, 24));
		wxString name = create ? wxString::Format(_("Gradient %d"), static_cast<int>(presets.size() - builtin_count + 1))
			: wxString::FromUTF8(presets[index].name);
		auto *input = new wxTextCtrl(&dialog, wxID_ANY, name, wxDefaultPosition, input_size, wxBORDER_SIMPLE);
		input->SetName(_("Name:"));
		input->SetMaxLength(128);
		fields->Add(Label(&dialog, _("Name:")), 0, wxALIGN_CENTER_VERTICAL);
		fields->Add(input);
		wxArrayString labels;
		std::vector<GradientGroup> paths;
		auto add_group = [&](GradientGroup const& path) {
			wxString label = GroupLabel(path);
			if (labels.Index(label) != wxNOT_FOUND) return;
			labels.Add(label);
			paths.push_back(path);
		};
		add_group({});
		for (size_t i = builtin_count; i < presets.size(); ++i) add_group(presets[i].groups);
		wxString group = Custom() ? GroupLabel(presets[index].groups) : labels.front();
		auto *folder = new wxComboBox(&dialog, wxID_ANY, group, wxDefaultPosition, input_size, labels, wxCB_DROPDOWN);
		folder->SetName(_("Group:"));
		folder->SetToolTip(_("Choose a group or type a new group name."));
		fields->Add(Label(&dialog, _("Group:")), 0, wxALIGN_CENTER_VERTICAL);
		fields->Add(folder);
		for (auto *field : {static_cast<wxWindow *>(input), static_cast<wxWindow *>(folder)}) {
			field->SetBackgroundColour(kInputBg);
			field->SetForegroundColour(kTextPrimary);
			field->SetFont(GetFont());
		}
		layout->Add(fields, 0, wxALL, FromDIP(12));
		auto *buttons = new wxBoxSizer(wxHORIZONTAL);
		buttons->AddStretchSpacer();
		auto *ok = new EditorButton(&dialog, wxID_OK, _("OK"), ButtonStyle::Primary, wxSize(76, 25));
		ok->SetDefault();
		buttons->Add(ok, 0, wxRIGHT, FromDIP(8));
		buttons->Add(new EditorButton(&dialog, wxID_CANCEL, _("Cancel"), ButtonStyle::Outline, wxSize(76, 25)));
		layout->Add(buttons, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(12));
		dialog.SetSizerAndFit(layout);
		dialog.CenterOnParent();
		for (;;) {
			input->SelectAll();
			input->SetFocus();
			dialog.SetReturnCode(0);
			if (dialog.ShowModal() != wxID_OK) return;
			name = input->GetValue().Trim().Trim(false);
			group = folder->GetValue().Trim().Trim(false);
			if (name.empty()) continue;
			int group_index = group.empty() ? 0 : labels.Index(group);
			if (group_index < 0 && group.size() > 128) {
				Error(_("Group names can contain up to 128 characters."));
				continue;
			}
			GradientGroup path = group_index < 0 ? GradientGroup{group.utf8_string()} : paths[group_index];
			bool duplicate = false;
			for (size_t i = builtin_count; i < presets.size(); ++i) {
				if (!create && static_cast<int>(i) == index) continue;
				if (presets[i].groups == path && wxString::FromUTF8(presets[i].name).CmpNoCase(name) == 0) duplicate = true;
			}
			if (duplicate) {
				Error(_("A gradient with this name already exists in the group."));
				continue;
			}
			auto next = presets;
			if (create) {
				index = static_cast<int>(next.size());
				next.push_back({name.utf8_string(), std::move(path), PresetRamp(current)});
			}
			else {
				next[index].name = name.utf8_string();
				next[index].groups = std::move(path);
			}
			Commit(std::move(next), index);
			return;
		}
	}

	void Import() {
		wxFileDialog file(this, _("Import Gradients"), {}, {}, _("Photoshop Gradients (*.grd)|*.grd"),
			wxFD_OPEN | wxFD_FILE_MUST_EXIST);
		if (file.ShowModal() != wxID_OK) return;
		std::string data;
		if (!ReadGradientFile(file.GetPath(), data)) return Error(_("Could not read the gradient file."));
		auto library = ReadGrd(data, original.color, original.color2);
		if (!library) return Error(_("This file is not a supported Photoshop GRD v5 gradient library."));
		if (library->presets.empty()) return Error(_("The file contains no solid gradients."));
		if (library->presets.size() + presets.size() - builtin_count > MaxGradientPresets)
			return Error(wxString::Format(_("The library can hold up to %d custom gradients."), static_cast<int>(MaxGradientPresets)));
		if (library->skipped_noise && wxMessageBox(wxString::Format(
			_("Import %d solid gradients and skip %d unsupported noise gradients?"),
			static_cast<int>(library->presets.size()), static_cast<int>(library->skipped_noise)),
			_("Import Gradients"), wxYES_NO | wxICON_QUESTION, this) != wxYES) return;
		std::map<GradientGroup, std::set<wxString>> used;
		for (size_t i = builtin_count; i < presets.size(); ++i)
			used[presets[i].groups].insert(wxString::FromUTF8(presets[i].name).Lower());
		auto next = presets;
		for (auto& item : library->presets) {
			auto& names = used[item.groups];
			wxString name = wxString::FromUTF8(item.name);
			wxString label = name;
			int suffix = 2;
			while (!names.insert(label.Lower()).second)
				label = name.Left(119) + wxString::Format(" (%d)", suffix++);
			item.name = label.utf8_string();
			next.push_back(std::move(item));
		}
		Commit(std::move(next), static_cast<int>(presets.size()));
	}

	void Export(bool all) {
		int index = list->Index();
		if (all ? presets.size() == builtin_count : index < 0) return;
		auto items = std::span<GradientPreset const>(presets);
		auto bytes = WriteGrd(all ? items.subspan(builtin_count) : items.subspan(index, 1));
		if (!bytes) return Error(_("Could not save the gradient file."));
		wxFileDialog file(this, _("Export Gradients"), {}, "Gradients.grd", _("Photoshop Gradients (*.grd)|*.grd"),
			wxFD_SAVE | wxFD_OVERWRITE_PROMPT);
		if (file.ShowModal() != wxID_OK) return;
		if ((!preset_path.empty() && wxFileName(file.GetPath()).SameAs(wxFileName(preset_path))) ||
			!WriteGradientFile(file.GetPath(), *bytes)) Error(_("Could not save the gradient file."));
	}

	void Action(int id) {
		int index = list->Index();
		if (id == wxID_EDIT || id == wxID_ADD) EditName(id == wxID_ADD);
		else if (id == wxID_DELETE && Custom()) {
			if (wxMessageBox(wxString::Format(_("Delete gradient “%s”?"), wxString::FromUTF8(presets[index].name)),
				_("Gradient Presets"), wxYES_NO | wxNO_DEFAULT | wxICON_QUESTION, this) != wxYES) return;
			auto next = presets;
			next.erase(next.begin() + index);
			Commit(std::move(next), wxNOT_FOUND);
		}
		else if (id == wxID_REPLACE && Custom()) {
			auto next = presets;
			next[index].gradient = PresetRamp(current);
			Commit(std::move(next), index);
		}
		else if (id == wxID_OPEN && writable) Import();
		else if (id == wxID_SAVE || id == wxID_SAVEAS) Export(id == wxID_SAVEAS);
		else if (id == wxID_VIEW_LIST || id == wxID_VIEW_SMALLICONS) list->SetListMode(id == wxID_VIEW_LIST);
	}

	void Manage(int action, wxWindow *owner = nullptr, wxPoint pos = {}) {
		managing = true;
		if (owner) {
			EditorMenu menu;
			menu.AppendRadioItem(wxID_VIEW_SMALLICONS, _("Thumbnails"));
			menu.AppendRadioItem(wxID_VIEW_LIST, _("List"));
			menu.Check(list->ListMode() ? wxID_VIEW_LIST : wxID_VIEW_SMALLICONS, true);
			menu.AppendSeparator();
			menu.Append(wxID_ADD, _("New Gradient Preset..."))->Enable(writable);
			menu.Append(wxID_REPLACE, _("Update Gradient Preset"))->Enable(Custom());
			menu.Append(wxID_EDIT, _("Rename Gradient...") + "\tF2")->Enable(Custom());
			menu.Append(wxID_DELETE, _("Delete Gradient") + "\tDel")->Enable(Custom());
			menu.AppendSeparator();
			menu.Append(wxID_OPEN, _("Import Gradients..."))->Enable(writable);
			menu.Append(wxID_SAVE, _("Export Selected Gradient..."))->Enable(list->Index() >= 0);
			menu.Append(wxID_SAVEAS, _("Export Custom Gradients..."))->Enable(presets.size() > builtin_count);
			action = owner->GetPopupMenuSelectionFromUser(menu, pos);
		}
		Action(action);
		list->SetFocus();
		managing = false;
		menu_closed = true;
	}

	void Key(wxKeyEvent& e) {
		int key = e.GetKeyCode();
		bool enter = key == WXK_RETURN || key == WXK_NUMPAD_ENTER;
		if (enter && !compact && ((search->HasFocus() && search->IsEmpty()) ||
			(list->HasFocus() && (list->GetSelection() < 0 || list->Index() >= 0)))) {
			// Let the editor's default button accept the edited ramp, without
			// re-applying the preset and discarding the user's stop changes.
			e.Skip();
		}
		else if (search->HasFocus() && (enter || key == WXK_DOWN)) {
			if (list->SelectFirst()) {
				list->SetFocus();
				Select(enter);
			}
		}
		else if (!list->HasFocus()) e.Skip();
		else if (key == WXK_F2 || key == WXK_DELETE) Manage(key == WXK_F2 ? wxID_EDIT : wxID_DELETE);
		else if (enter || key == WXK_SPACE) {
			if (list->GetSelection() < 0) list->SelectFirst();
			if (list->Index() < 0) list->Toggle();
			else Select(true);
		}
		else if (key == WXK_LEFT || key == WXK_RIGHT) {
			list->MoveColumn(key == WXK_LEFT ? -1 : 1);
			Select();
		}
		else e.Skip();
	}

public:
	GradientBrowser(wxWindow *parent, LayerAdjustment const& original, LayerAdjustment const& current, bool compact,
		std::function<void(int, LayerAdjustment const&)> apply)
	: wxPanel(parent), current(current), original(original), apply(std::move(apply))
	, presets(DefaultGradients(original)), builtin_count(presets.size()), compact(compact) {
		SetFont(parent->GetFont());
		SetBackgroundColour(parent->GetBackgroundColour());
		ReadLibrary();
		auto *layout = new wxBoxSizer(wxVERTICAL);
		auto *tools = new wxBoxSizer(wxHORIZONTAL);
		if (!compact) tools->Add(Label(this, _("Presets")), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(12));
		search = new wxTextCtrl(this, wxID_ANY, {}, wxDefaultPosition, FromDIP(wxSize(120, 22)), wxBORDER_SIMPLE);
		search->SetBackgroundColour(kInputBg);
		search->SetForegroundColour(kTextPrimary);
		search->SetFont(GetFont());
		search->SetHint(_("Search Gradients"));
		search->SetName(_("Search Gradients"));
		tools->Add(search, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));
		auto *add = IconButton(this, MakeLayerAddIcon(FromDIP(17)), _("New Gradient Preset"));
		add->Enable(writable);
		if (!writable) add->SetToolTip(_("Gradient presets are read-only."));
		add->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { Manage(wxID_ADD); });
		remove = IconButton(this, MakeLayerTrashIcon(FromDIP(17)), _("Delete Gradient"));
		remove->Disable();
		remove->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { Manage(wxID_DELETE); });
		auto *options = IconButton(this, CaretIcon(FromDIP(16)), _("Gradient Preset Options"));
		options->Bind(wxEVT_BUTTON, [this, options](wxCommandEvent&) {
			Manage(wxID_NONE, options, {0, options->GetSize().y});
		});
		for (auto *button : {add, remove, options}) tools->Add(button, 0, wxALIGN_CENTER_VERTICAL);
		layout->Add(tools, 0, wxEXPAND | wxBOTTOM, FromDIP(6));
		list = new GradientList(this, presets, builtin_count, current.values[7], compact);
		// Locate a saved ramp independently of the layer's angle, reverse
		// flag, interpolation method and other tool-specific properties.
		auto ramp = PresetRamp(current);
		auto active = std::find_if(presets.begin() + builtin_count, presets.end(), [&](auto const& item) {
			return item.gradient == ramp;
		});
		list->Reload({}, active == presets.end() ? wxNOT_FOUND : static_cast<int>(active - presets.begin()));
		remove->Enable(Custom());
		list->Bind(wxEVT_LISTBOX, [this](wxCommandEvent&) { list->MoveColumn(0); Select(); });
		list->Bind(wxEVT_LEFT_DOWN, [this](wxMouseEvent& e) {
			list->SetFocus();
			if (list->SelectAt(e.GetPosition(), true)) Select(true);
		});
		list->Bind(wxEVT_RIGHT_DOWN, [this](wxMouseEvent& e) {
			list->SetFocus();
			if (!list->SelectAt(e.GetPosition(), false)) list->SetSelection(wxNOT_FOUND);
			remove->Enable(Custom());
			Manage(wxID_NONE, list, e.GetPosition());
		});
		list->Bind(wxEVT_KEY_DOWN, [this](wxKeyEvent& e) {
			if (list->GetItemCount() || e.GetKeyCode() == WXK_TAB) e.Skip();
		});
		search->Bind(wxEVT_TEXT, [this](wxCommandEvent&) {
			list->Reload(search->GetValue());
			remove->Disable();
		});
		Bind(wxEVT_CHAR_HOOK, &GradientBrowser::Key, this);
		layout->Add(list, 1, wxEXPAND);
		SetSizerAndFit(layout);
	}

	bool Managing() const { return managing; }
	bool ResumeAfterMenu() { return std::exchange(menu_closed, false); }
	void FocusList() { list->SetFocus(); }
};

class GradientEditor final : public wxDialog {
	LayerAdjustment& output;
	LayerAdjustment original, settings;
	std::function<void()> preview;
	wxPanel *track;
	EditorNumber *smoothness, *opacity, *alpha_position, *color_position;
	EditorButton *swatch, *delete_color, *delete_alpha;
	bool alpha = false, midpoint = false;
	size_t selected = 0;

	std::vector<GradientStop>& Stops() {
		return alpha ? settings.gradient_opacity : settings.gradient_colors;
	}

	wxRect Strip() const {
		return track->GetClientRect().Deflate(FromDIP(8), FromDIP(20));
	}

	int X(int position) const {
		auto rect = Strip();
		return rect.x + (position * (rect.width - 1) + 2048) / 4096;
	}

	int Position(int x) const {
		auto rect = Strip();
		int width = std::max(1, rect.width - 1);
		return (std::clamp(x - rect.x, 0, width) * 4096 + width / 2) / width;
	}

	int MidpointX(std::vector<GradientStop> const& stops, size_t index) const {
		int left = stops[index].position;
		return X(left + (stops[index+1].position - left) * stops[index].midpoint / 100);
	}

	void Paint() {
		wxAutoBufferedPaintDC dc(track);
		ClearPanel(dc, kPanelBodyBg);
		auto rect = Strip();
		DrawGradientStrip(dc, rect, settings);
		dc.SetBrush(*wxTRANSPARENT_BRUSH);
		dc.SetPen(wxPen(track->HasFocus() ? kAccentBlue : kInputBg));
		dc.DrawRectangle(rect.Inflate(1));
		for (bool upper : {true, false}) {
			auto const& stops = upper ? settings.gradient_opacity : settings.gradient_colors;
			int sign = upper ? -1 : 1;
			int tip = upper ? rect.y - 1 : rect.GetBottom() + 1;
			int y = tip + sign * FromDIP(10);
			int half = FromDIP(5);
			if (upper == alpha) {
				for (size_t i = 0; i + 1 < stops.size(); ++i) {
					if (X(stops[i+1].position) - X(stops[i].position) < 3 * half) continue;
					int x = MidpointX(stops, i), r = FromDIP(4);
					wxPoint diamond[] = {{x, y-r}, {x+r, y}, {x, y+r}, {x-r, y}};
					dc.SetBrush(wxBrush(midpoint && selected == i ? kInputBg : kTextPrimary));
					dc.SetPen(wxPen(kTextPrimary));
					dc.DrawPolygon(4, diamond);
				}
			}
			for (size_t i = 0; i < stops.size(); ++i) {
				int x = X(stops[i].position);
				bool active = upper == alpha && !midpoint && selected == i;
				wxPoint handle[] = {{x, tip}, {x+half, y-sign*half}, {x+half, y+sign*half},
					{x-half, y+sign*half}, {x-half, y-sign*half}};
				dc.SetPen(wxPen(kTextPrimary));
				dc.SetBrush(wxBrush(active ? kInputBg : kTextPrimary));
				dc.DrawPolygon(5, handle);
				auto c = stops[i].color;
				int gray = 255 - c.a;
				dc.SetBrush(wxBrush(upper ? wxColour(gray, gray, gray) : wxColour(c.r, c.g, c.b)));
				dc.SetPen(wxPen(kInputBg));
				dc.DrawRectangle(x - half + 1, y - half + 1, 2 * half - 1, 2 * half - 1);
			}
		}
	}

	void Sync() {
		auto const& stop = Stops()[selected];
		int location = midpoint ? stop.midpoint : (stop.position * 100 + 2048) / 4096;
		smoothness->SetValue(100 - settings.values[10]);
		swatch->Enable(!alpha && !midpoint);
		auto c = stop.color;
		swatch->SetBackgroundColour(swatch->IsEnabled() ? wxColour(c.r, c.g, c.b) : kToolHoverBg);
		swatch->Refresh(false);
		auto show = [](EditorNumber *field, bool enabled, int value) {
			field->Enable(enabled);
			if (enabled) field->SetValue(value);
		};
		show(opacity, alpha && !midpoint, (c.a * 100 + 127) / 255);
		show(alpha_position, alpha, location);
		show(color_position, !alpha, location);
		delete_alpha->Enable(alpha && !midpoint && Stops().size() > 2);
		delete_color->Enable(!alpha && !midpoint && Stops().size() > 2);
		track->Refresh(false);
	}

	void Changed() {
		SyncEndpoints(settings);
		output = settings;
		// Preserve implicit tracks if the user only edited the other channel.
		auto implicit = [](std::vector<GradientStop> const& stops) {
			return stops.size() == 2 && stops.front().position == 0 && stops.back().position == 4096 &&
				stops.front().midpoint == 50 && stops.back().midpoint == 50;
		};
		bool legacy = LegacyGradient(original);
		if (original.gradient_opacity.empty() && implicit(output.gradient_opacity)) output.gradient_opacity.clear();
		if (original.gradient_colors.empty() && implicit(output.gradient_colors)) {
			output.gradient_colors.clear();
			// An explicit track is required to distinguish a fully smooth
			// ramp from a legacy two-endpoint ramp with zero smoothness.
			if (LegacyGradient(output)) output.gradient_colors = settings.gradient_colors;
		}
		if (legacy && output.gradient_colors.empty() && output.gradient_opacity.empty() &&
			output.values[10] == 100) output.values[10] = 0;
		Sync();
		if (preview) preview();
	}

	void MoveStop(int value) {
		auto& stops = Stops();
		if (midpoint) stops[selected].midpoint = std::clamp(value, 1, 99);
		else {
			stops[selected].position = std::clamp(value, 0, 4096);
			while (selected && stops[selected].position < stops[selected-1].position) {
				std::swap(stops[selected], stops[selected-1]);
				--selected;
			}
			while (selected + 1 < stops.size() && stops[selected].position > stops[selected+1].position) {
				std::swap(stops[selected], stops[selected+1]);
				++selected;
			}
		}
		Changed();
	}

	void RemoveStop() {
		auto& stops = Stops();
		if (midpoint || stops.size() <= 2) return;
		stops.erase(stops.begin() + selected);
		selected = std::min(selected, stops.size()-1);
		Changed();
	}

	void EditStop() {
		if (midpoint) return;
		if (alpha) {
			opacity->SetFocus();
			return;
		}
		auto& color = Stops()[selected].color;
		if (auto result = ShowPsColorPicker(this, _("Select Stop Color"), {color.r, color.g, color.b})) {
			color = *result;
			Changed();
		}
	}

	void Press(wxMouseEvent& e) {
		track->SetFocus();
		auto strip = Strip();
		if (e.GetY() >= strip.y && e.GetY() <= strip.GetBottom()) return;
		bool was_alpha = alpha;
		alpha = e.GetY() < strip.y;
		auto& stops = Stops();
		midpoint = false;
		size_t hit = stops.size();
		int distance = FromDIP(7);
		for (size_t i = 0; i < stops.size(); ++i) {
			int delta = std::abs(X(stops[i].position) - e.GetX());
			if (delta <= distance) {
				hit = i;
				distance = delta;
			}
		}
		int midpoint_y = alpha ? strip.y - FromDIP(10) - 2 : strip.GetBottom() + FromDIP(10) + 2;
		if (hit == stops.size() && was_alpha == alpha && std::abs(midpoint_y - e.GetY()) <= FromDIP(5)) {
			for (size_t i = 0; i + 1 < stops.size(); ++i) {
				if (std::abs(MidpointX(stops, i) - e.GetX()) > FromDIP(5)) continue;
				midpoint = true;
				hit = i;
				break;
			}
		}
		if (hit == stops.size() || (e.AltDown() && !midpoint)) {
			if (stops.size() >= MaxGradientStops) { selected = 0; Sync(); return; }
			int position = Position(e.GetX());
			auto color = hit < stops.size() ? stops[hit].color : GradientRamp(settings, 4097)[position];
			selected = stops.size();
			stops.push_back({position, 50, color});
			MoveStop(position);
		}
		else {
			selected = hit;
			Sync();
		}
		if (e.LeftDClick()) EditStop();
		else if (!track->HasCapture()) track->CaptureMouse();
	}

	void Drag(wxMouseEvent& e) {
		if (!track->HasCapture()) return;
		if (e.LeftUp()) {
			track->ReleaseMouse();
			if (e.GetY() < -FromDIP(4) || e.GetY() > track->GetClientSize().y + FromDIP(4)) RemoveStop();
			return;
		}
		int location = Position(e.GetX());
		if (!midpoint) MoveStop(location);
		else {
			int start = Stops()[selected].position;
			int gap = std::max(1, Stops()[selected+1].position - start);
			MoveStop(((location - start) * 100 + gap / 2) / gap);
		}
	}

	void Keys(wxKeyEvent& e) {
		auto const& stop = Stops()[selected];
		int location = midpoint ? stop.midpoint : stop.position;
		int step = (midpoint ? 1 : 41) * (e.ShiftDown() ? 10 : 1);
		switch (e.GetKeyCode()) {
		case WXK_DELETE: case WXK_BACK: RemoveStop(); break;
		case WXK_LEFT: MoveStop(location - step); break;
		case WXK_RIGHT: MoveStop(location + step); break;
		case WXK_HOME: MoveStop(0); break;
		case WXK_END: MoveStop(4096); break;
		case WXK_SPACE: EditStop(); break;
		default: e.Skip();
		}
	}

	void AddStopControls(wxBoxSizer *body, bool upper) {
		auto *row = new wxBoxSizer(wxHORIZONTAL);
		auto *label = Label(this, upper ? _("Opacity:") : _("Color:"));
		label->SetMinSize(FromDIP(wxSize(66, -1)));
		row->Add(label, 0, wxALIGN_CENTER_VERTICAL);
		if (upper) {
			opacity = new EditorNumber(this, 0, 100, 100, wxSize(69, 22), "%");
			opacity->Bind(wxEVT_SPINCTRL, [this](wxSpinEvent&) {
				if (!alpha || midpoint) return;
				Stops()[selected].color.a = static_cast<uint8_t>((opacity->GetValue() * 255 + 50) / 100);
				Changed();
			});
			row->Add(opacity, 0, wxALIGN_CENTER_VERTICAL);
		}
		else {
			swatch = new EditorButton(this, wxID_ANY, {}, ButtonStyle::Swatch, wxSize(69, 22));
			swatch->SetName(_("Select Stop Color"));
			swatch->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { EditStop(); });
			row->Add(swatch, 0, wxALIGN_CENTER_VERTICAL);
		}
		row->AddStretchSpacer();
		row->Add(Label(this, _("Location:")), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(6));
		auto *location = new EditorNumber(this, 0, 100, 0, wxSize(65, 22), "%");
		location->Bind(wxEVT_SPINCTRL, [this, location, upper](wxSpinEvent&) {
			if (upper != alpha) return;
			MoveStop(midpoint ? location->GetValue() : (location->GetValue() * 4096 + 50) / 100);
		});
		row->Add(location, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(12));
		auto *remove = new EditorButton(this, wxID_ANY, _("Delete"), ButtonStyle::Tool, wxSize(65, 23));
		remove->SetBackgroundColour(kToolActiveBg);
		remove->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { RemoveStop(); });
		row->Add(remove, 0, wxALIGN_CENTER_VERTICAL);
		if (upper) { delete_alpha = remove; alpha_position = location; }
		else { delete_color = remove; color_position = location; }
		body->Add(row, 0, wxEXPAND | wxTOP, FromDIP(8));
	}

public:
	GradientEditor(wxWindow *parent, LayerAdjustment& gradient, std::function<void()> const& update)
	: wxDialog(parent, wxID_ANY, _("Gradient Editor"))
	, output(gradient), original(gradient), settings(gradient), preview(update) {
		if (LegacyGradient(original)) settings.values[10] = 100;
		ExpandTracks(settings);
		SetFont(EditorFont(this, 12));
		SetBackgroundColour(kPanelBodyBg);
		SetForegroundColour(kTextPrimary);
		ApplyDarkTitleBar(this);
		auto *root = new wxBoxSizer(wxHORIZONTAL);
		auto *body = new wxBoxSizer(wxVERTICAL);
		auto *browser = new GradientBrowser(this, original, settings, false,
			[this](int, LayerAdjustment const& preset) {
				ApplyRamp(preset, settings);
				ExpandTracks(settings);
				selected = 0;
				midpoint = alpha = false;
				Changed();
			});
		body->Add(browser, 0, wxEXPAND | wxBOTTOM, FromDIP(14));
		auto *smooth = new wxBoxSizer(wxHORIZONTAL);
		smooth->Add(Label(this, _("Smoothness:")), 0, wxRIGHT | wxALIGN_CENTER_VERTICAL, FromDIP(7));
		smoothness = new EditorNumber(this, 0, 100, 100, wxSize(70, 22), "%");
		smoothness->Bind(wxEVT_SPINCTRL, [this](wxSpinEvent&) {
			settings.values[10] = 100 - smoothness->GetValue();
			Changed();
		});
		smooth->Add(smoothness, 0, wxALIGN_CENTER_VERTICAL);
		body->Add(smooth, 0, wxBOTTOM, FromDIP(6));
		track = new wxPanel(this, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(370, 70)), wxWANTS_CHARS);
		track->SetBackgroundStyle(wxBG_STYLE_PAINT);
		track->SetName(_("Stops"));
		track->SetToolTip(_("Click above to add opacity stops or below to add color stops. Drag a diamond to adjust the midpoint."));
		track->Bind(wxEVT_PAINT, [this](wxPaintEvent&) { Paint(); });
		track->Bind(wxEVT_LEFT_DOWN, &GradientEditor::Press, this);
		track->Bind(wxEVT_LEFT_DCLICK, &GradientEditor::Press, this);
		track->Bind(wxEVT_MOTION, &GradientEditor::Drag, this);
		track->Bind(wxEVT_LEFT_UP, &GradientEditor::Drag, this);
		track->Bind(wxEVT_KEY_DOWN, &GradientEditor::Keys, this);
		track->Bind(wxEVT_MOUSE_CAPTURE_LOST, [](wxMouseCaptureLostEvent&) {});
		body->Add(track, 0, wxEXPAND | wxBOTTOM, FromDIP(8));
		body->Add(Label(this, _("Stops")));
		AddStopControls(body, true);
		AddStopControls(body, false);
		root->Add(body, 0, wxALL, FromDIP(15));
		auto *buttons = new wxBoxSizer(wxVERTICAL);
		auto *ok = new EditorButton(this, wxID_OK, _("OK"), ButtonStyle::Outline, wxSize(76, 25));
		ok->SetDefault();
		buttons->Add(ok, 0, wxBOTTOM, FromDIP(8));
		buttons->Add(new EditorButton(this, wxID_CANCEL, _("Cancel"), ButtonStyle::Outline, wxSize(76, 25)));
		root->Add(buttons, 0, wxTOP | wxRIGHT, FromDIP(15));
		SetSizerAndFit(root);
		CenterOnParent();
		Sync();
	}

	void EndModal(int code) override {
		if (!track->HasCapture()) wxDialog::EndModal(code);
	}

	bool Run() {
		if (ShowModal() == wxID_OK) return true;
		if (output != original) {
			output = original;
			if (preview) preview();
		}
		return false;
	}
};

#ifdef __WXMSW__
// The editor stays disabled by ShowModal(). This unactivated input surface
// receives canvas drags only, without forwarding clicks to the editor below.
class DragSurface final : public wxFrame {
public:
	DragSurface(wxWindow *owner, wxRect area)
	: wxFrame(owner, wxID_ANY, {}, area.GetPosition(), area.GetSize(),
		wxBORDER_NONE | wxFRAME_TOOL_WINDOW | wxFRAME_FLOAT_ON_PARENT | wxFRAME_NO_TASKBAR) {
		SetCursor(wxCursor(wxCURSOR_SIZING));
		Bind(wxEVT_CLOSE_WINDOW, [](wxCloseEvent& e) { if (e.CanVeto()) e.Veto(); });
	}

	WXLRESULT MSWWindowProc(WXUINT message, WXWPARAM wParam, WXLPARAM lParam) override {
		if (message == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
		return wxFrame::MSWWindowProc(message, wParam, lParam);
	}
};
#endif

class GradientFill final : public wxDialog {
	Document& doc;
	Layer& layer;
	LayerAdjustment original, settings;
	std::function<void()> preview;
	wxWindow *canvas;
	double zoom;
	wxTimer timer{this};
	std::future<Layer> job;
	std::vector<uint8_t> saved, reuse;
	std::optional<RectI> aligned;
	EditorButton *strip, *cancel;
	EditorChoice *style, *method;
	EditorNumber *scale;
	EditorCheck *reverse, *dither, *align;
	wxTextCtrl *angle;
	wxPanel *dial;
	wxPoint drag_origin, drag_offset;
	bool dragging = false, reset = false;
#ifdef __WXMSW__
	std::unique_ptr<DragSurface> surface;
#else
	bool left_down = false;
#endif

	RectI Bounds() {
		if (settings.values[9]) return {0, 0, doc.width, doc.height};
		if (!settings.values[11]) return {layer.x, layer.y, layer.width, layer.height};
		if (!aligned) {
			// Resolve the mask once for the entire edit, even when the initial
			// gradient is document-aligned or uses the old coordinate system.
			auto previous = layer.adjustment.values;
			layer.adjustment.values = settings.values;
			aligned = GradientBounds(layer, doc.width, doc.height);
			layer.adjustment.values = previous;
		}
		return *aligned;
	}

	void BeginDrag(wxPoint point) {
		dragging = true;
		drag_origin = point;
		drag_offset = {settings.values[5], settings.values[6]};
	}

	void Drag(wxPoint point) {
		if (!dragging) return;
		auto delta = point - drag_origin;
		auto bounds = Bounds();
		auto offset = [this](int origin, int distance, int size) {
			double value = origin + distance * 10000. / (std::max(1, size) * zoom);
			return static_cast<int>(std::lround(std::clamp(value, -1000000., 1000000.)));
		};
		settings.values[5] = offset(drag_offset.x, delta.x, bounds.w);
		settings.values[6] = offset(drag_offset.y, delta.y, bounds.h);
	}

	void SetupCanvas() {
		if (!canvas || zoom <= 0) return;
#ifdef __WXMSW__
		surface = std::make_unique<DragSurface>(GetParent(), canvas->GetScreenRect());
		if (!surface->SetTransparent(1)) { surface.reset(); return; }
		surface->Bind(wxEVT_LEFT_DOWN, [this](wxMouseEvent& e) {
			BeginDrag(e.GetPosition());
			surface->CaptureMouse();
		});
		surface->Bind(wxEVT_MOTION, [this](wxMouseEvent& e) { Drag(e.GetPosition()); });
		surface->Bind(wxEVT_LEFT_UP, [this](wxMouseEvent& e) {
			Drag(e.GetPosition());
			dragging = false;
			if (surface->HasCapture()) surface->ReleaseMouse();
		});
		surface->Bind(wxEVT_MOUSE_CAPTURE_LOST, [this](wxMouseCaptureLostEvent&) { dragging = false; });
		Bind(wxEVT_SHOW, [this](wxShowEvent& e) {
			if (surface && e.IsShown()) {
				surface->ShowWithoutActivating();
				::SetWindowPos(static_cast<HWND>(surface->GetHandle()), static_cast<HWND>(GetHandle()),
					0, 0, 0, 0, SWP_NOACTIVATE | SWP_NOSIZE | SWP_NOMOVE);
			}
			else if (surface) surface->Hide();
			e.Skip();
		});
#endif
	}

	void RestorePixels() {
		if (layer.adjustment == original) return;
		reuse = std::move(layer.rgba);
		layer.rgba = std::move(saved);
		layer.adjustment = original;
	}

	void Publish(Layer result) {
		if (layer.adjustment == original) saved = std::move(layer.rgba);
		else reuse = std::move(layer.rgba);
		layer.rgba = std::move(result.rgba);
		layer.adjustment = std::move(result.adjustment);
	}

	void ReadScale() {
		auto& v = settings.values;
		int displayed = std::clamp(v[2] + (v[11] > 5000), 1, MaxGradientScale);
		int value = scale->GetValue();
		if (value == displayed) return;
		v[2] = value;
		if (v[11]) v[11] = 1;
	}

	void Tick() {
#ifndef __WXMSW__
		auto mouse = wxGetMouseState();
		auto pos = mouse.GetPosition();
		if (canvas && !left_down && mouse.LeftIsDown() && zoom > 0 && IsActive() && !wxWindow::GetCapture() &&
			canvas->GetScreenRect().Contains(pos) && !GetScreenRect().Contains(pos)) BeginDrag(pos);
		Drag(pos);
		left_down = mouse.LeftIsDown();
		if (!left_down) dragging = false;
#endif
		ReadScale();
		bool alt = wxGetKeyState(WXK_ALT);
		if (reset != alt) {
			reset = alt;
			cancel->SetLabel(reset ? _("Reset") : _("Cancel"));
			cancel->Refresh(false);
		}
		if (job.valid()) {
			if (job.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) return;
			auto result = job.get();
			// During continuous drags, show successive completed frames instead
			// of waiting for the pointer to come to rest.
			if (settings != original && settings != layer.adjustment) {
				Publish(std::move(result));
				if (preview) preview();
			}
			else reuse = std::move(result.rgba);
		}
		if (layer.adjustment == settings) return;
		if (settings == original) {
			RestorePixels();
			if (preview) preview();
			return;
		}
		Layer copy;
		copy.width = layer.width;
		copy.height = layer.height;
		copy.x = layer.x;
		copy.y = layer.y;
		copy.adjustment = settings;
		copy.rgba = std::move(reuse);
		// At most one render in flight. The worker owns all mutable storage.
		job = std::async(std::launch::async, [target = std::move(copy), area = Bounds()]() mutable {
			RenderGradientPreview(target, area, {target.x, target.y, target.width, target.height});
			return std::move(target);
		});
	}

	void UpdateStrip() {
		strip->SetBitmap(StripBitmap(FromDIP(wxSize(110, 22)), settings));
		strip->Refresh(false);
	}

	double Angle() const { return settings.values[1] + settings.values[4] / 100.; }

	void SetAngle(double degrees, bool format) {
		int value = static_cast<int>(std::lround(std::clamp(degrees, -360., 360.) * 100));
		settings.values[1] = value / 100;
		settings.values[4] = value % 100;
		if (format) angle->ChangeValue(wxString::FromDouble(Angle(), value % 100 ? 2 : 0));
		dial->Refresh(false);
	}

	void Sync() {
		auto const& v = settings.values;
		UpdateStrip();
		style->SetSelection(std::clamp(v[0], 0, 4));
		SetAngle(Angle(), true);
		scale->SetValue(v[2] + (v[11] > 5000));
		reverse->SetValue(v[3] != 0);
		dither->SetValue(v[8] != 0);
		align->SetValue(!v[9]);
		method->SetSelection(std::clamp(v[7], 0, 3));
	}

	void PickPreset(wxWindow *button) {
		if (ShowGradientPresets(button, original, settings) >= 0) UpdateStrip();
	}

	void AddDial(wxBoxSizer *row) {
		dial = new wxPanel(this, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(38, 38)));
		dial->SetBackgroundStyle(wxBG_STYLE_PAINT);
		dial->SetCursor(wxCursor(wxCURSOR_CROSS));
		dial->Bind(wxEVT_PAINT, [this](wxPaintEvent&) {
			wxAutoBufferedPaintDC dc(dial);
			ClearPanel(dc, GetBackgroundColour());
			int center = dial->GetClientSize().x / 2;
			int radius = center - FromDIP(1);
			double radians = Angle() * std::numbers::pi / 180;
			auto gc = std::unique_ptr<wxGraphicsContext>(wxGraphicsContext::CreateFromUnknownDC(dc));
			if (!gc) return;
			gc->SetPen(wxPen(kTextDim));
			gc->SetBrush(wxBrush(GetBackgroundColour()));
			gc->DrawEllipse(center-radius, center-radius, 2*radius, 2*radius);
			gc->StrokeLine(center, center, center + radius * std::cos(radians), center - radius * std::sin(radians));
			gc->SetBrush(wxBrush(kTextMuted));
			int dot = FromDIP(2);
			gc->DrawEllipse(center-dot, center-dot, 2*dot, 2*dot);
		});
		auto drag = [this](wxMouseEvent& e) {
			if (e.LeftDown()) dial->CaptureMouse();
			if (!dial->HasCapture()) return;
			int x = e.GetX() - dial->GetClientSize().x / 2;
			int y = dial->GetClientSize().y / 2 - e.GetY();
			double a = std::atan2(y, x) * 180 / std::numbers::pi;
			SetAngle(e.ShiftDown() ? std::round(a / 15) * 15 : a, true);
			if (e.LeftUp()) dial->ReleaseMouse();
		};
		dial->Bind(wxEVT_LEFT_DOWN, drag);
		dial->Bind(wxEVT_MOTION, drag);
		dial->Bind(wxEVT_LEFT_UP, drag);
		dial->Bind(wxEVT_MOUSE_CAPTURE_LOST, [](wxMouseCaptureLostEvent&) {});
		row->Add(dial, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(6));
		angle = new wxTextCtrl(this, wxID_ANY, {}, wxDefaultPosition, FromDIP(wxSize(83, 22)), wxBORDER_NONE);
		angle->SetBackgroundColour(kInputBg);
		angle->SetForegroundColour(kTextPrimary);
		angle->SetMargins(FromDIP(5), FromDIP(3));
		angle->SetName(_("Angle"));
		angle->Bind(wxEVT_TEXT, [this](wxCommandEvent&) {
			double value;
			if ((angle->GetValue().ToDouble(&value) || angle->GetValue().ToCDouble(&value)) && std::isfinite(value))
				SetAngle(value, false);
		});
		angle->Bind(wxEVT_KILL_FOCUS, [this](wxFocusEvent& e) {
			if (IsModal()) SetAngle(Angle(), true);
			e.Skip();
		});
		angle->Bind(wxEVT_KEY_DOWN, [this](wxKeyEvent& e) {
			int key = e.GetKeyCode();
			if (key != WXK_UP && key != WXK_DOWN) { e.Skip(); return; }
			double step = e.ShiftDown() ? 10. : e.ControlDown() ? .01 : 1.;
			SetAngle(Angle() + (key == WXK_UP ? step : -step), true);
			angle->SelectAll();
		});
		row->Add(angle, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(5));
		row->Add(Label(this, _("degrees")), 0, wxALIGN_CENTER_VERTICAL);
	}

public:
	GradientFill(wxWindow *parent, Document& d, std::function<void()> const& update, wxWindow *view, double view_zoom)
	: wxDialog(parent, wxID_ANY, _("Gradient Fill")), doc(d), layer(*d.ActiveLayer())
	, original(layer.adjustment), settings(original), preview(update), canvas(view), zoom(view_zoom) {
		SetBackgroundColour(kOptionsBarBg);
		SetForegroundColour(kTextPrimary);
		SetFont(EditorFont(this, 12));
		auto *root = new wxBoxSizer(wxHORIZONTAL);
		auto *fields = new wxFlexGridSizer(2, FromDIP(7), FromDIP(7));
		auto row = [&](wxString const& title = {}) {
			if (title.empty()) fields->AddSpacer(1);
			else fields->Add(Label(this, title), 0, wxALIGN_RIGHT | wxALIGN_CENTER_VERTICAL);
			auto *line = new wxBoxSizer(wxHORIZONTAL);
			fields->Add(line, 0, wxALIGN_CENTER_VERTICAL);
			return line;
		};
		auto *gradient = row(_("Gradient:"));
		strip = new EditorButton(this, wxID_ANY, {}, ButtonStyle::Swatch, wxSize(112, 24));
		strip->SetName(_("Gradient Editor"));
		strip->SetToolTip(_("Gradient Editor"));
		strip->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
			EditGradient(this, settings, [this] { UpdateStrip(); });
		});
		gradient->Add(strip, 0, wxALIGN_CENTER_VERTICAL);
		auto *arrow = IconButton(this, CaretIcon(FromDIP(11)), _("Presets"), wxSize(14, 24), ButtonStyle::Tool);
		arrow->SetBackgroundColour(kToolActiveBg);
		arrow->Bind(wxEVT_BUTTON, [this, arrow](wxCommandEvent&) { PickPreset(arrow); });
		gradient->Add(arrow, 0, wxALIGN_CENTER_VERTICAL);
		auto choice = [&](wxString const& label, int slot, std::initializer_list<wxString> items) {
			wxArrayString names;
			int width = FromDIP(67);
			for (auto const& item : items) {
				names.Add(item);
				width = std::max(width, GetTextExtent(item).x + FromDIP(28));
			}
			auto *field = new EditorChoice(this, names, wxSize(width, FromDIP(22)));
			field->SetName(label);
			field->Bind(wxEVT_COMBOBOX, [this, field, slot](wxCommandEvent&) {
				settings.values[slot] = std::max(0, field->GetSelection());
				if (slot == 7) UpdateStrip();
			});
			row(label)->Add(field, 0, wxALIGN_CENTER_VERTICAL);
			return field;
		};
		style = choice(_("S&tyle:"), 0, {_("Linear"), _("Radial"), _("Angle"), _("Reflected"), _("Diamond")});
		AddDial(row(_("&Angle:")));
		int scale_limit = std::max(1000, original.values[2] + (original.values[11] > 5000));
		scale = new EditorNumber(this, 1, scale_limit, 100, wxSize(scale_limit > 1000 ? 79 : 67, 22), "%");
		scale->SetName(_("Scale"));
		scale->Bind(wxEVT_SPINCTRL, [this](wxSpinEvent&) { ReadScale(); });
		row(_("&Scale:"))->Add(scale);
		auto *checks = row();
		reverse = new EditorCheck(this, wxID_ANY, _("&Reverse"));
		reverse->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) { settings.values[3] = reverse->GetValue(); });
		checks->Add(reverse, 0, wxRIGHT, FromDIP(14));
		dither = new EditorCheck(this, wxID_ANY, _("&Dither"));
		dither->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) { settings.values[8] = dither->GetValue(); });
		checks->Add(dither);
		align = new EditorCheck(this, wxID_ANY, _("Align with &Layer"));
		align->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) {
			settings.values[9] = !align->GetValue();
			if (!settings.values[11]) settings.values[11] = 1;
		});
		row()->Add(align);
		auto *alignment = row();
		auto alignment_button = [&](wxString const& name) {
			int width = std::max(78, ToDIP(GetTextExtent(name).x) + 16);
			auto *button = new EditorButton(this, wxID_ANY, name, ButtonStyle::Tool, wxSize(width, 24));
			button->SetBackgroundColour(kToolActiveBg);
			alignment->Add(button, 0, wxRIGHT, FromDIP(5));
			return button;
		};
		alignment_button(_("Reset Alignment"))->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
			settings.values[5] = settings.values[6] = 0;
		});
		alignment_button(_("Fit to Document"))->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
			auto& v = settings.values;
			v[5] = v[6] = 0;
			v[9] = v[11] = 1;
			v[2] = 100;
			Sync();
		});
		method = choice(_("Method:"), 7, {_("Classic"), _("Perceptual"), _("Linear"), _("Smooth")});
		root->Add(fields, 0, wxALL, FromDIP(12));
		auto *buttons = new wxBoxSizer(wxVERTICAL);
		int width = std::max(54, ToDIP(std::max(GetTextExtent(_("Cancel")).x, GetTextExtent(_("Reset")).x)) + 17);
		auto *ok = new EditorButton(this, wxID_OK, _("OK"), ButtonStyle::Outline, wxSize(width, 25));
		ok->SetDefault();
		buttons->Add(ok, 0, wxBOTTOM, FromDIP(8));
		cancel = new EditorButton(this, wxID_CANCEL, _("Cancel"), ButtonStyle::Outline, wxSize(width, 25));
		cancel->Bind(wxEVT_BUTTON, [this](wxCommandEvent& e) {
			if (dragging) return;
			if (!wxGetKeyState(WXK_ALT)) { e.Skip(); return; }
			settings = original;
			Sync();
		});
		buttons->Add(cancel);
		root->Add(buttons, 0, wxTOP | wxRIGHT, FromDIP(12));
		Sync();
		SetSizerAndFit(root);
		CenterOnParent();
		SetupCanvas();
		Bind(wxEVT_CLOSE_WINDOW, [this](wxCloseEvent& e) {
			if (dragging && e.CanVeto()) e.Veto();
			else if (IsModal()) EndModal(wxID_CANCEL);
			else e.Skip();
		});
		Bind(wxEVT_CHAR_HOOK, [this](wxKeyEvent& e) {
			if (dragging) return;
			if (e.AltDown()) {
				switch (e.GetKeyCode()) {
				case 'T': style->SetFocus(); return;
				case 'A': angle->SetFocus(); angle->SelectAll(); return;
				case 'S': scale->SetFocus(); return;
				default: break;
				}
			}
			e.Skip();
		});
		Bind(wxEVT_TIMER, [this](wxTimerEvent&) { Tick(); }, timer.GetId());
	}

	void EndModal(int code) override {
		// wxMSW skips CHAR_HOOK while another window has mouse capture.
		if (!dragging && !dial->HasCapture()) wxDialog::EndModal(code);
	}

	bool Run(bool creating) {
		timer.Start(16);
		bool accept = ShowModal() == wxID_OK;
		timer.Stop();
		if (accept) ReadScale();
#ifdef __WXMSW__
		if (surface && surface->HasCapture()) surface->ReleaseMouse();
		surface.reset();
#endif
		if (job.valid()) {
			auto result = job.get();
			if (accept && result.adjustment == settings) Publish(std::move(result));
		}
		if (!accept || settings == original) {
			if (!creating || accept) RestorePixels();
		}
		else if (layer.adjustment != settings) {
			layer.adjustment = settings;
			doc.UpdateFillLayer(layer);
		}
		return accept;
	}
};

} // namespace

void SetGradientPresetDirectory(wxString const& directory) {
	preset_path.clear();
	if (!directory.empty()) preset_path = wxFileName(directory, "image-editor-gradients.grd").GetFullPath();
}

int ShowGradientPresets(wxWindow *button, LayerAdjustment const& original, LayerAdjustment& settings) {
	int index = wxNOT_FOUND;
	auto target = button->GetScreenRect();
	wxDialog popup(button, wxID_ANY, _("Gradient Presets"), target.GetBottomLeft(), wxDefaultSize, wxBORDER_SIMPLE);
	popup.SetBackgroundColour(kOptionsBarBg);
	popup.SetFont(EditorFont(&popup, 12));
	auto *layout = new wxBoxSizer(wxVERTICAL);
	auto *browser = new GradientBrowser(&popup, original, settings, true,
		[&](int selected, LayerAdjustment const& preset) {
			index = selected;
			ApplyRamp(preset, settings);
			popup.EndModal(wxID_OK);
		});
	layout->Add(browser, 1, wxEXPAND | wxALL, popup.FromDIP(8));
	popup.SetSizerAndFit(layout);
	int display = wxDisplay::GetFromWindow(button);
	auto area = wxDisplay(display == wxNOT_FOUND ? 0 : display).GetClientArea();
	auto size = popup.GetSize();
	int x = target.x;
	int y = target.GetBottom() + 1;
	if (y + size.y > area.GetBottom() + 1) y = target.y - size.y;
	popup.Move(std::clamp(x, area.x, std::max(area.x, area.GetRight() + 1 - size.x)),
		std::clamp(y, area.y, std::max(area.y, area.GetBottom() + 1 - size.y)));
	// While ShowModal disables the owner, a press outside the picker can't
	// reach the owner. Ignore the button release that opened the picker.
	wxTimer timer(&popup);
	bool pressed = wxGetMouseState().ButtonIsDown(wxMOUSE_BTN_ANY);
	popup.Bind(wxEVT_TIMER, [&](wxTimerEvent&) {
		if (!popup.IsModal() || !popup.IsEnabled() || browser->Managing() || wxWindow::GetCapture()) return;
		// A native file picker or a menu can finish outside the popup. Clear
		// the click used to dismiss it before looking for an outside press.
		if (browser->ResumeAfterMenu()) {
			pressed = wxGetMouseState().ButtonIsDown(wxMOUSE_BTN_ANY);
			return;
		}
		// Also handle clicks that started and finished between timer ticks.
#ifdef __WXMSW__
		int buttons = ::GetAsyncKeyState(VK_LBUTTON) | ::GetAsyncKeyState(VK_RBUTTON) | ::GetAsyncKeyState(VK_MBUTTON);
		bool click = (buttons & 0x8001) != 0;
		bool down = (buttons & 0x8000) != 0;
#else
		bool down = wxGetMouseState().ButtonIsDown(wxMOUSE_BTN_ANY);
		bool click = down;
#endif
		if ((!pressed && click && !popup.GetScreenRect().Contains(wxGetMousePosition())) || !popup.IsActive())
			popup.EndModal(wxID_CANCEL);
		pressed = down;
	}, timer.GetId());
	popup.Bind(wxEVT_CHAR_HOOK, [&](wxKeyEvent& e) {
		if (e.GetKeyCode() == WXK_ESCAPE && !browser->Managing()) popup.EndModal(wxID_CANCEL);
		else e.Skip();
	});
	popup.Bind(wxEVT_SHOW, [browser, &timer](wxShowEvent& e) {
		if (e.IsShown()) {
			browser->FocusList();
			timer.Start(15);
		}
		else timer.Stop();
		e.Skip();
	});
	return popup.ShowModal() == wxID_OK ? index : wxNOT_FOUND;
}

bool EditGradient(wxWindow *parent, LayerAdjustment& settings, std::function<void()> const& preview) {
	return GradientEditor(parent, settings, preview).Run();
}

bool ShowGradientFillDialog(wxWindow *parent, Document& doc, bool creating,
	std::function<void()> const& refresh, wxWindow *canvas, double zoom) {
	return GradientFill(parent, doc, refresh, canvas, zoom).Run(creating);
}

} // namespace image_editor::ui
