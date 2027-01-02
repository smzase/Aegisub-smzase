// Copyright (c) 2026, Aegisub-smzase contributors
//
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.
//
// THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
// WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
// MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
// ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
// WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
// ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
// OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.

#include "image_editor_brush.h"

#include "image_editor_controls.h"
#include "image_editor_dialogs.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iomanip>
#include <optional>
#include <sstream>

#include <wx/dialog.h>
#include <wx/display.h>
#include <wx/file.h>
#include <wx/filename.h>
#include <wx/log.h>
#include <wx/msgdlg.h>
#include <wx/statbmp.h>
#include <wx/stattext.h>
#include <wx/timer.h>
#include <wx/utils.h>
#include <wx/vlbox.h>

namespace image_editor::ui {
namespace {

constexpr float pi = 3.14159265358979323846f;
constexpr int min_spacing = 5;
constexpr int max_size = 500;
constexpr size_t max_profile_bytes = 1024 * 1024;

// Use the document's actual dab, flow accumulation and spacing for both kinds
// of previews. A disposable layer avoids history snapshots on slider drags.
wxBitmap Preview(BrushSettings brush, int width, int height, bool stroke) {
	if (width < 1 || height < 1) return {};
	Document doc;
	doc.width = width;
	doc.height = height;
	auto& layer = doc.layers.emplace_back();
	layer.width = width;
	layer.height = height;
	layer.rgba.resize(static_cast<size_t>(width) * height * 4);
	if (!stroke) {
		brush.opacity = brush.flow = 100;
		brush.mode = BlendMode::Normal;
		brush.size = std::max(1, width - 2);
		PointF center{width / 2 + .5f, height / 2 + .5f};
		doc.BeginBrushStroke(center, {235, 235, 235, 255}, brush, false);
	}
	else {
		// A second stroke underneath makes non-normal blend modes visible.
		if (brush.mode != BlendMode::Normal) {
			BrushSettings underpaint;
			underpaint.size = std::max(1, height / 3);
			doc.BeginBrushStroke({width * .44f, height * .78f}, {73, 103, 141, 255}, underpaint, false);
			doc.ContinueStroke({width * .55f, height * .22f});
		}
		brush.size = std::clamp(brush.size, 1, std::max(1, height / 2));
		float x0 = brush.size * .5f + 3.f;
		float length = std::max(1.f, width - 2 * x0);
		float amplitude = (height - brush.size) * .38f;
		for (int i = 0; i <= 72; ++i) {
			float t = i / 72.f;
			PointF p{x0 + t * length, height * .5f + amplitude * std::sin((2.f * t - .75f) * pi)};
			if (!i) doc.BeginBrushStroke(p, {232, 232, 232, 255}, brush, false);
			else doc.ContinueStroke(p);
		}
	}
	return wxBitmap(RGBAToWxImage(layer.rgba, width, height));
}

enum class Group { General, Dry, Wet, Effects, Custom, Count };

struct PickerState {
	wxSize size{282, 372};
	int preview = 42;
	std::array<bool, static_cast<size_t>(Group::Count)> expanded{};
	std::vector<BrushSettings> recent;

	void Remember(BrushSettings const& brush, bool fallback = false) {
		auto duplicate = [&](BrushSettings const& other) {
			return other.size == brush.size && other.hardness == brush.hardness &&
				other.angle == brush.angle && other.roundness == brush.roundness &&
				other.flow == brush.flow && other.opacity == brush.opacity &&
				other.spacing == brush.spacing && other.mode == brush.mode;
		};
		if (fallback) {
			if (std::none_of(recent.begin(), recent.end(), duplicate)) recent.push_back(brush);
			return;
		}
		std::erase_if(recent, duplicate);
		recent.insert(recent.begin(), brush);
		if (recent.size() > 7) recent.pop_back();
	}
};

PickerState& Session() {
	static thread_local PickerState state;
	return state;
}

struct Preset {
	wxString name;
	BrushSettings brush;
	Group group = Group::Custom;
	mutable wxBitmap tip, stroke;

	Preset(wxString const& label, BrushSettings const& settings, Group category = Group::Custom)
	: name(label), brush(settings), group(category) {}
};

std::vector<Preset> Builtins() {
	std::vector<Preset> items;
	Group group = Group::General;
	auto add = [&](wxString name, int size, int hardness, int angle = 0, int roundness = 100,
		int spacing = 15, int flow = 100, int opacity = 100) {
		BrushSettings brush;
		brush.size = size;
		brush.hardness = hardness;
		brush.angle = angle;
		brush.roundness = roundness;
		brush.spacing = spacing / 100.f;
		brush.flow = flow;
		brush.opacity = opacity;
		items.emplace_back(name, brush, group);
	};
	add(_("Soft Round"), 48, 0);
	add(_("Hard Round"), 24, 100);
	add(_("Soft Round Low Flow"), 72, 0, 0, 100, 8, 12);
	add(_("Hard Round Low Flow"), 48, 100, 0, 100, 12, 18);
	group = Group::Dry;
	add(_("Fine Liner"), 3, 95, 0, 100, 10);
	add(_("Soft Pastel"), 18, 35, 20, 60, 22, 35, 74);
	add(_("Chisel Tip"), 20, 95, 90, 15, 5, 90);
	group = Group::Wet;
	add(_("Soft Wash"), 100, 10, 0, 80, 9, 8, 65);
	add(_("Flat Fan"), 45, 65, -20, 32, 8, 55);
	add(_("Calligraphy"), 30, 100, 45, 23, 5);
	group = Group::Effects;
	add(_("Highlighter"), 28, 82, 75, 42, 10, 100, 45);
	add(_("Dotted Line"), 10, 100, 0, 100, 160);
	add(_("Dashed Line"), 16, 100, 0, 24, 145);
	return items;
}

bool ReadProfile(wxString const& path, std::string& data) {
	wxLogNull quiet;
	if (!wxFileExists(path)) return true;
	wxFile file(path);
	auto length = file.IsOpened() ? file.Length() : wxInvalidOffset;
	if (length < 0 || length > static_cast<wxFileOffset>(max_profile_bytes)) return false;
	data.resize(static_cast<size_t>(length));
	return !length || file.Read(data.data(), data.size()) == length;
}

bool LoadPresets(std::string const& data, std::vector<Preset>& presets) {
	if (data.empty()) return true;
	std::istringstream stream(data);
	std::string magic;
	int version;
	if (!(stream >> magic >> version) || magic != "ImageBrushes" || version != 1) return false;
	while (!(stream >> std::ws).eof()) {
		std::string name;
		BrushSettings brush;
		int spacing, mode;
		if (!(stream >> std::quoted(name) >> brush.size >> brush.hardness >> spacing >> brush.flow >> brush.opacity
			>> mode >> brush.angle >> brush.roundness)) return false;
		if (brush.size < 1 || brush.size > max_size || brush.hardness < 0 || brush.hardness > 100 ||
			spacing < min_spacing || spacing > 1000 || brush.flow < 1 || brush.flow > 100 ||
			brush.opacity < 1 || brush.opacity > 100 || mode < 0 || mode >= static_cast<int>(BlendMode::Count) ||
			brush.angle < -180 || brush.angle > 180 || brush.roundness < 1 || brush.roundness > 100) return false;
		wxString label = wxString::FromUTF8(name);
		if (label.empty() || label.size() > 128 || name.find_first_of("\r\n") != std::string::npos) return false;
		brush.spacing = spacing / 100.f;
		brush.mode = static_cast<BlendMode>(mode);
		presets.emplace_back(label, brush);
	}
	return true;
}

class BrushList final : public wxVListBox {
	struct Row {
		size_t group;
		int index;
	};
	std::vector<Preset> const& items;
	bool grouped;
	std::array<wxString, static_cast<size_t>(Group::Count)> names = {
		_("General Brushes"), _("Dry Media Brushes"), _("Wet Media Brushes"),
		_("Special Effects Brushes"), _("Custom Brushes")
	};
	std::vector<Row> rows;
	wxBitmap folder;
	wxString filter;

	void Rebuild(int preset, int header = wxNOT_FOUND) {
		SetSelection(wxNOT_FOUND);
		rows.clear();
		int selection = wxNOT_FOUND;
		size_t previous = names.size();
		for (size_t i = 0; i < items.size(); ++i) {
			auto const& item = items[i];
			auto group = static_cast<size_t>(item.group);
			if (grouped) {
				if (!filter.empty() && !item.name.Lower().Contains(filter) &&
					!names[group].Lower().Contains(filter) && !wxString::Format("%d", item.brush.size).Contains(filter)) continue;
				if (previous != group) {
					if (header == static_cast<int>(group)) selection = static_cast<int>(rows.size());
					rows.push_back({group, wxNOT_FOUND});
					previous = group;
				}
				if (filter.empty() && !Session().expanded[group]) continue;
			}
			if (preset == static_cast<int>(i)) selection = static_cast<int>(rows.size());
			rows.push_back({group, static_cast<int>(i)});
		}
		SetItemCount(rows.size());
		SetSelection(selection);
		Refresh(false);
	}

	void DrawGroup(wxDC& dc, wxRect rect, size_t group) const {
		int x = rect.x + FromDIP(11), y = rect.y + rect.height / 2;
		int d = FromDIP(3);
		dc.SetPen(wxPen(kTextMuted));
		if (!filter.empty() || Session().expanded[group]) {
			dc.DrawLine(x - d, y - d / 2, x, y + d / 2);
			dc.DrawLine(x, y + d / 2, x + d, y - d / 2);
		}
		else {
			dc.DrawLine(x - d / 2, y - d, x + d / 2, y);
			dc.DrawLine(x + d / 2, y, x - d / 2, y + d);
		}
		dc.DrawBitmap(folder, rect.x + FromDIP(18), y - folder.GetHeight() / 2, true);
		rect.x += FromDIP(43);
		rect.width -= FromDIP(46);
		dc.DrawLabel(wxControl::Ellipsize(names[group], dc, wxELLIPSIZE_END, rect.width), rect, wxALIGN_CENTER_VERTICAL);
	}

public:
	BrushList(wxWindow *parent, std::vector<Preset> const& presets, bool compact = false)
	: wxVListBox(parent, wxID_ANY, wxDefaultPosition, parent->FromDIP(compact ? wxSize(164, 76) : wxSize(224, 300)), wxBORDER_NONE)
	, items(presets), grouped(compact) {
		SetFont(parent->GetFont());
		SetBackgroundColour(grouped ? kPanelBodyBg : kPanelHeaderBg);
		SetSelectionBackground(kPanelRowSel);
		if (grouped) folder = MakeLayerGroupIcon(FromDIP(19));
		Bind(wxEVT_KEY_DOWN, [this](wxKeyEvent& e) {
			// wxVListBox's Home handler assumes at least one row.
			if (rows.empty() && (e.GetKeyCode() == WXK_HOME || e.GetKeyCode() == WXK_NUMPAD_HOME)) return;
			e.Skip();
		});
	}

	int Index() const {
		int row = GetSelection();
		return row < 0 ? wxNOT_FOUND : rows[row].index;
	}

	void Reload(int preset) {
		filter.clear();
		if (grouped && preset >= 0) Session().expanded[static_cast<size_t>(items[preset].group)] = true;
		Rebuild(preset);
	}

	void Filter(wxString query) {
		filter = query.Trim().Trim(false).Lower();
		Rebuild(wxNOT_FOUND);
		if (!rows.empty()) ScrollToRow(0);
	}

	bool SelectFirstMatch() {
		if (filter.empty() || rows.size() < 2) return false;
		SetSelection(1);
		return true;
	}

	bool Toggle(int row, std::optional<bool> expand = {}) {
		if (row < 0 || rows[row].index != wxNOT_FOUND) return false;
		SetFocus();
		if (!filter.empty()) return true;
		auto group = rows[row].group;
		auto& open = Session().expanded[group];
		open = expand.value_or(!open);
		Rebuild(wxNOT_FOUND, static_cast<int>(group));
		return true;
	}

	wxCoord OnMeasureItem(size_t row) const override {
		if (!grouped) return FromDIP(41);
		return FromDIP(rows[row].index == wxNOT_FOUND ? 29 : Session().preview);
	}
	void OnDrawBackground(wxDC& dc, wxRect const& rect, size_t row) const override {
		if (!grouped) return wxVListBox::OnDrawBackground(dc, rect, row);
		dc.SetBrush(wxBrush(IsSelected(row) ? kPanelRowSel : kPanelHeaderBg));
		dc.SetPen(wxPen(IsSelected(row) ? kAccentBlue : kInputBorder));
		dc.DrawRectangle(rect);
	}
	void OnDrawItem(wxDC& dc, wxRect const& rect, size_t row) const override {
		dc.SetFont(GetFont());
		dc.SetTextForeground(kTextPrimary);
		auto index = rows[row].index;
		if (index == wxNOT_FOUND) return DrawGroup(dc, rect, rows[row].group);
		auto const& item = items[index];
		int side = grouped ? rect.height - FromDIP(8) : FromDIP(30);
		if (!item.tip.IsOk() || item.tip.GetWidth() != side) item.tip = BrushTipIcon(item.brush, side);
		dc.DrawBitmap(item.tip, rect.x + FromDIP(8), rect.y + (rect.height - side) / 2, true);
		wxRect text = rect;
		text.x += side + FromDIP(15);
		text.width -= side + FromDIP(22);
		if (grouped) {
			int width = std::min(FromDIP(105), text.width / 2);
			if (width > FromDIP(44)) {
				if (!item.stroke.IsOk() || item.stroke.GetWidth() != width || item.stroke.GetHeight() != side)
					item.stroke = Preview(item.brush, width, side, true);
				dc.DrawBitmap(item.stroke, text.GetRight() - width, rect.y + (rect.height - side) / 2, true);
				text.width -= width + FromDIP(3);
			}
		}
		if (!grouped || rect.height >= FromDIP(39)) {
			text.y += (rect.height - FromDIP(38)) / 2;
			text.height = FromDIP(21);
			dc.SetTextForeground(kTextMuted);
			wxRect size = text;
			size.y += FromDIP(17);
			dc.DrawLabel(wxString::Format("%d px", item.brush.size), size, wxALIGN_CENTER_VERTICAL);
			dc.SetTextForeground(kTextPrimary);
		}
		dc.DrawLabel(wxControl::Ellipsize(item.name, dc, wxELLIPSIZE_END, text.width), text, wxALIGN_CENTER_VERTICAL);
		dc.SetPen(wxPen(kPanelBorder));
		dc.DrawLine(rect.x, rect.GetBottom(), rect.GetRight(), rect.GetBottom());
	}
};

class BrushDialog final : public wxDialog {
	BrushSettings original, brush;
	int spacing;
	std::vector<Preset> presets = Builtins();
	size_t const first_custom = presets.size();
	wxString profile;
	std::string loaded_data;
	bool changed = false;
	BrushList *list;
	EditorButton *update = nullptr, *rename = nullptr, *remove = nullptr;
	EditorChoice *mode = nullptr;
	wxPanel *shape, *stroke = nullptr;
	wxTextCtrl *search = nullptr;
	wxPoint grip_offset;
	std::vector<BrushSettings> recent_tips;
	wxTimer dismiss{this};
	bool pressed = false;
	bool show_settings = false;
	bool drag_roundness = false;
	struct Field {
		int& value;
		EditorNumber *number;
		EditorSlider *slider;
		bool curved;
		void SyncSlider() const {
			slider->SetValue(curved ? static_cast<int>(std::lround(std::sqrt(value * max_size))) : value);
		}
	};
	std::vector<Field> fields;

	bool Save() {
		if (!changed) return true;
		// Preserve edits made in a second editor since this dialog opened.
		std::string data;
		if (!ReadProfile(profile, data) || data != loaded_data) return false;
		std::ostringstream stream;
		stream << "ImageBrushes 1\n";
		for (size_t i = first_custom; i < presets.size(); ++i) {
			auto const& item = presets[i];
			auto const& b = item.brush;
			stream << std::quoted(item.name.utf8_string()) << ' ' << b.size << ' ' << b.hardness << ' '
				<< std::lround(b.spacing * 100) << ' ' << b.flow << ' ' << b.opacity << ' '
				<< static_cast<int>(b.mode) << ' ' << b.angle << ' ' << b.roundness << '\n';
		}
		data = stream.str();
		if (data.size() > max_profile_bytes) return false;
		wxLogNull quiet;
		auto dir = wxFileName(profile).GetPath();
		if (!wxDirExists(dir) && !wxFileName::Mkdir(dir, wxS_DIR_DEFAULT, wxPATH_MKDIR_FULL)) return false;
		wxTempFile file(profile);
		return file.IsOpened() && file.Write(data.data(), data.size()) && file.Commit();
	}

	bool Custom(int index) const {
		return index >= static_cast<int>(first_custom) && index < static_cast<int>(presets.size());
	}

	void RefreshList(int index) {
		if (search) search->ChangeValue({});
		list->Reload(index);
		if (update) for (auto *button : {update, rename, remove}) button->Enable(Custom(index));
	}

	void SetNameForPreset(bool add) {
		int index = list->Index();
		if (profile.empty() || (!add && !Custom(index))) return;
		wxDialog dialog(this, wxID_ANY, add ? _("New Brush Preset") : _("Rename Brush"));
		dialog.SetBackgroundColour(kPanelBodyBg);
		dialog.SetFont(GetFont());
		ApplyDarkTitleBar(&dialog);
		auto *root = new wxBoxSizer(wxVERTICAL);
		auto name = add ? wxString::Format(_("Brush %d"), static_cast<int>(presets.size() - first_custom + 1)) : presets[index].name;
		auto *input = new wxTextCtrl(&dialog, wxID_ANY, name, wxDefaultPosition, FromDIP(wxSize(260, 25)), wxBORDER_SIMPLE);
		input->SetBackgroundColour(kInputBg);
		input->SetForegroundColour(kTextPrimary);
		input->SetMaxLength(128);
		root->Add(input, 0, wxALL, FromDIP(12));
		auto *buttons = new wxBoxSizer(wxHORIZONTAL);
		buttons->AddStretchSpacer();
		auto *ok = new EditorButton(&dialog, wxID_OK, _("OK"), ButtonStyle::Primary, wxSize(76, 25));
		ok->SetDefault();
		buttons->Add(ok, 0, wxRIGHT, FromDIP(8));
		buttons->Add(new EditorButton(&dialog, wxID_CANCEL, _("Cancel"), ButtonStyle::Outline, wxSize(76, 25)));
		root->Add(buttons, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(12));
		dialog.SetSizerAndFit(root);
		dialog.CenterOnParent();
		input->SelectAll();
		input->SetFocus();
		for (;;) {
			dialog.SetReturnCode(0);
			if (dialog.ShowModal() != wxID_OK) break;
			name = input->GetValue().Trim().Trim(false);
			if (name.empty()) continue;
			bool duplicate = false;
			for (size_t i = 0; i < presets.size(); ++i) {
				if (!add && static_cast<int>(i) == index) continue;
				if (presets[i].name.CmpNoCase(name) == 0) duplicate = true;
			}
			if (duplicate) {
				wxMessageBox(_("A brush with this name already exists."), GetTitle(), wxOK | wxICON_INFORMATION, this);
				input->SelectAll();
				input->SetFocus();
				continue;
			}
			if (add) {
				index = static_cast<int>(presets.size());
				presets.emplace_back(name, brush);
			}
			else presets[index].name = name;
			changed = true;
			RefreshList(index);
			break;
		}
	}

	void DeletePreset() {
		int index = list->Index();
		if (!Custom(index)) return;
		if (wxMessageBox(wxString::Format(_("Delete brush “%s”?"), presets[index].name), GetTitle(),
			wxYES_NO | wxNO_DEFAULT | wxICON_QUESTION, this) != wxYES) return;
		presets.erase(presets.begin() + index);
		changed = true;
		RefreshList(wxNOT_FOUND);
	}

	void UpdatePreset() {
		int index = list->Index();
		if (!Custom(index)) return;
		presets[index].brush = brush;
		presets[index].tip = presets[index].stroke = wxNullBitmap;
		changed = true;
		list->Refresh(false);
	}

	void RefreshPreviews() {
		shape->Refresh(false);
		if (stroke) stroke->Refresh(false);
	}

	void SyncFields() {
		spacing = static_cast<int>(std::lround(brush.spacing * 100));
		for (auto const& field : fields) {
			field.number->SetValue(field.value);
			field.SyncSlider();
		}
		if (mode) mode->SetSelection(static_cast<int>(brush.mode));
		RefreshPreviews();
	}

	void SelectPreset(int index) {
		if (index < 0 || index >= static_cast<int>(presets.size())) return;
		brush = presets[index].brush;
		brush.pencil = original.pencil;
		if (update) for (auto *button : {update, rename, remove}) button->Enable(Custom(index));
		SyncFields();
	}

	void AddSlider(wxWindow *parent, wxSizer *rows, wxString const& label, int& value, int low, int high,
		wxString const& unit = "%") {
		auto *row = new wxBoxSizer(wxHORIZONTAL);
		auto *text = new wxStaticText(parent, wxID_ANY, label, wxDefaultPosition,
			search ? wxDefaultSize : FromDIP(wxSize(80, -1)), search ? wxALIGN_LEFT : wxALIGN_RIGHT);
		text->SetForegroundColour(kTextPrimary);
		auto *slider = new EditorSlider(parent, value, low, high);
		auto *number = new EditorNumber(parent, low, high, value, wxSize(67, 22), unit);
		bool curved = search && &value == &brush.size;
		Field field{value, number, slider, curved};
		fields.push_back(field);
		slider->SetName(label);
		number->SetName(label);
		auto apply = [this, &value](int next) {
			value = next;
			if (&value == &spacing) brush.spacing = next / 100.f;
			RefreshPreviews();
		};
		slider->Bind(wxEVT_SLIDER, [apply, field](wxCommandEvent&) {
			int next = field.slider->GetValue();
			if (field.curved) next = std::max(1, (next * next + max_size / 2) / max_size);
			field.number->SetValue(next);
			apply(next);
		});
		number->Bind(wxEVT_SPINCTRL, [apply, field](wxSpinEvent&) {
			apply(field.number->GetValue());
			field.SyncSlider();
		});
		if (search) {
			row->Add(text, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(5));
			row->AddStretchSpacer();
			row->Add(number, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(4));
			rows->Add(row, 0, wxEXPAND);
			slider->SetMinSize(FromDIP(wxSize(90, 20)));
			rows->Add(slider, 0, wxEXPAND | wxBOTTOM, FromDIP(8));
			return;
		}
		row->Add(text, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));
		row->Add(slider, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));
		row->Add(number, 0, wxALIGN_CENTER_VERTICAL);
		rows->Add(row, 0, wxEXPAND | wxBOTTOM, FromDIP(7));
	}

	void DrawTip() {
		wxAutoBufferedPaintDC dc(shape);
		ClearPanel(dc, search ? kOptionsBarBg : kInputBg);
		int half = shape->GetClientSize().x / 2;
		int radius = half - FromDIP(search ? 12 : 9);
		if (radius < 1) return;
		float angle = brush.angle * pi / 180.f;
		auto point = [&](float x, float y) {
			return wxPoint(half + static_cast<int>(std::lround(x * std::cos(angle) + y * std::sin(angle))),
				half + static_cast<int>(std::lround(y * std::cos(angle) - x * std::sin(angle))));
		};
		if (search) {
			dc.SetBrush(*wxTRANSPARENT_BRUSH);
			dc.SetPen(wxPen(kTextDim));
			dc.DrawRectangle(wxRect(shape->GetClientSize()));
			float minor = radius * brush.roundness / 100.f;
			if (auto gc = std::unique_ptr<wxGraphicsContext>(wxGraphicsContext::CreateFromUnknownDC(dc))) {
				gc->Translate(half, half);
				gc->Rotate(-angle);
				gc->SetPen(wxPen(kTextDim));
				gc->StrokeLine(0, -minor, 0, minor);
				gc->StrokeLine(-radius, 0, radius, 0);
				gc->SetPen(wxPen(kTextMuted));
				gc->SetBrush(*wxTRANSPARENT_BRUSH);
				gc->DrawEllipse(-radius, -minor, radius * 2, minor * 2);
			}
			dc.SetBrush(wxBrush(kTextPrimary));
			dc.SetPen(wxPen(kPanelBorder));
			for (int sign : {-1, 1}) dc.DrawCircle(point(0, sign * minor), FromDIP(4));
			wxPoint arrow[] = {point(radius + FromDIP(8), 0), point(radius + 1, -FromDIP(4)), point(radius + 1, FromDIP(4))};
			dc.DrawPolygon(3, arrow);
			return;
		}
		dc.DrawBitmap(BrushTipIcon(brush, 2 * radius + 1), half - radius, half - radius, true);
		dc.SetBrush(*wxTRANSPARENT_BRUSH);
		dc.SetPen(wxPen(kTextDim));
		dc.DrawCircle(half, half, radius);
		dc.SetPen(wxPen(kAccentBlue, FromDIP(2)));
		float extent = static_cast<float>(radius);
		dc.DrawLine(point(-extent, 0), point(extent, 0));
		dc.SetBrush(wxBrush(kAccentBlue));
		dc.DrawCircle(point(extent, 0), FromDIP(3));
		dc.SetBrush(wxBrush(kTextPrimary));
		dc.SetPen(wxPen(kPanelBorder));
		for (int sign : {-1, 1}) {
			auto grip = point(0, sign * radius * brush.roundness / 100.f);
			int side = FromDIP(7);
			dc.DrawRectangle(grip.x - side / 2, grip.y - side / 2, side, side);
		}
	}

	void DragTip(wxMouseEvent& event) {
		int half = shape->GetClientSize().x / 2;
		float radius = static_cast<float>(std::max(1, half - FromDIP(search ? 12 : 9)));
		float x = static_cast<float>(event.GetX() - half), y = static_cast<float>(event.GetY() - half);
		float angle = brush.angle * pi / 180.f;
		float across = std::abs(x * std::sin(angle) + y * std::cos(angle));
		if (event.LeftDown()) {
			shape->SetFocus();
			float along = x * std::cos(angle) - y * std::sin(angle);
			drag_roundness = std::abs(along) <= FromDIP(6) && std::abs(across - radius * brush.roundness / 100.f) <= FromDIP(6);
			shape->CaptureMouse();
		}
		if (!shape->HasCapture()) return;
		if (drag_roundness)
			brush.roundness = std::clamp(static_cast<int>(std::lround(across / radius * 100)), 1, 100);
		else {
			float degrees = std::atan2(-y, x) * 180.f / pi;
			if (event.ShiftDown()) degrees = std::round(degrees / 15.f) * 15.f;
			brush.angle = static_cast<int>(std::lround(degrees));
		}
		SyncFields();
	}

	wxPanel *BuildShape() {
		int side = FromDIP(search ? 72 : 104);
		shape = new wxPanel(this, wxID_ANY, wxDefaultPosition, wxSize(side, side));
		shape->SetBackgroundStyle(wxBG_STYLE_PAINT);
		shape->SetToolTip(search ? _("Drag the arrow to rotate the tip or the dots to adjust roundness.")
			: _("Drag to rotate the tip. Drag a square handle to change roundness."));
		shape->Bind(wxEVT_PAINT, [this](wxPaintEvent&) { DrawTip(); });
		shape->Bind(wxEVT_LEFT_DOWN, &BrushDialog::DragTip, this);
		shape->Bind(wxEVT_MOTION, &BrushDialog::DragTip, this);
		shape->Bind(wxEVT_LEFT_UP, [this](wxMouseEvent&) { if (shape->HasCapture()) shape->ReleaseMouse(); });
		shape->Bind(wxEVT_MOUSE_CAPTURE_LOST, [](wxMouseCaptureLostEvent&) {});
		return shape;
	}

	wxPanel *BuildPresets() {
		auto *panel = new wxPanel(this);
		panel->SetBackgroundColour(kPanelHeaderBg);
		auto *layout = new wxBoxSizer(wxVERTICAL);
		auto *title = new wxStaticText(panel, wxID_ANY, _("Brush Presets"));
		title->SetForegroundColour(kTextPrimary);
		title->SetFont(GetFont().Bold());
		layout->Add(title, 0, wxALL, FromDIP(10));
		list = new BrushList(panel, presets);
		list->Bind(wxEVT_LISTBOX, [this](wxCommandEvent& e) { SelectPreset(e.GetInt()); });
		list->Bind(wxEVT_LEFT_DOWN, [this](wxMouseEvent& e) {
			int index = list->VirtualHitTest(e.GetY());
			if (index == list->GetSelection()) SelectPreset(index);
			e.Skip();
		});
		list->Bind(wxEVT_KEY_DOWN, [this](wxKeyEvent& e) {
			if (e.GetKeyCode() == WXK_DELETE) DeletePreset();
			else if (e.GetKeyCode() == WXK_F2) SetNameForPreset(false);
			else e.Skip();
		});
		layout->Add(list, 1, wxEXPAND);
		auto *tools = new wxBoxSizer(wxHORIZONTAL);
		auto *create = IconButton(panel, MakeLayerAddIcon(FromDIP(16)), _("New Brush Preset"));
		update = IconButton(panel, MakeSvgIcon(R"(<path d="M4 4h13l3 3v13H4zM8 4v6h8V4M8 20v-6h8v6" fill="none" stroke="#ddd" stroke-width="2"/>)", FromDIP(16)),
			_("Update Brush Preset"));
		rename = IconButton(panel, MakeToolIcon(ToolId::Pencil, FromDIP(16)), _("Rename Brush"));
		remove = IconButton(panel, MakeLayerTrashIcon(FromDIP(16)), _("Delete Brush"));
		create->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { SetNameForPreset(true); });
		update->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { UpdatePreset(); });
		rename->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { SetNameForPreset(false); });
		remove->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { DeletePreset(); });
		create->Enable(!profile.empty());
		if (profile.empty()) create->SetToolTip(_("Brush presets are read-only."));
		tools->AddStretchSpacer();
		for (auto *tool : {create, update, rename, remove}) tools->Add(tool, 0, wxRIGHT, FromDIP(4));
		layout->Add(tools, 0, wxEXPAND | wxALL, FromDIP(4));
		panel->SetSizer(layout);
		return panel;
	}

	wxBoxSizer *BuildEditor() {
		auto *rows = new wxBoxSizer(wxVERTICAL);
		auto *title = new wxStaticText(this, wxID_ANY, _("Brush Tip Shape"));
		title->SetFont(GetFont().Bold());
		title->SetForegroundColour(kTextPrimary);
		rows->Add(title, 0, wxTOP | wxBOTTOM, FromDIP(10));
		auto *top = new wxBoxSizer(wxHORIZONTAL);
		auto *sizes = new wxBoxSizer(wxVERTICAL);
		AddSlider(this, sizes, _("Size"), brush.size, 1, max_size, " px");
		AddSlider(this, sizes, _("Hardness"), brush.hardness, 0, 100);
		AddSlider(this, sizes, _("Angle"), brush.angle, -180, 180, wxString::FromUTF8("°"));
		AddSlider(this, sizes, _("Roundness"), brush.roundness, 1, 100);
		top->Add(sizes, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(13));
		top->Add(BuildShape(), 0, wxALIGN_CENTER_VERTICAL);
		rows->Add(top, 0, wxEXPAND);
		AddSlider(this, rows, _("Spacing"), spacing, min_spacing, 1000);
		auto *rule = new wxPanel(this, wxID_ANY, wxDefaultPosition, wxSize(1, 1));
		rule->SetBackgroundColour(kPanelBorder);
		rows->Add(rule, 0, wxEXPAND | wxTOP | wxBOTTOM, FromDIP(9));
		auto *blending = new wxBoxSizer(wxHORIZONTAL);
		auto *label = new wxStaticText(this, wxID_ANY, _("Mode"), wxDefaultPosition, FromDIP(wxSize(80, -1)), wxALIGN_RIGHT);
		label->SetForegroundColour(kTextPrimary);
		blending->Add(label, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));
		wxArrayString modes;
		for (int i = 0; i < static_cast<int>(BlendMode::Count); ++i) modes.Add(BlendModeName(static_cast<BlendMode>(i)));
		mode = new EditorChoice(this, modes, FromDIP(wxSize(161, 23)));
		mode->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) {
			brush.mode = static_cast<BlendMode>(mode->GetSelection());
			RefreshPreviews();
		});
		blending->Add(mode, 0, wxALIGN_CENTER_VERTICAL);
		rows->Add(blending, 0, wxEXPAND | wxBOTTOM, FromDIP(7));
		AddSlider(this, rows, _("Opacity"), brush.opacity, 1, 100);
		AddSlider(this, rows, _("Flow"), brush.flow, 1, 100);
		stroke = new wxPanel(this, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(390, 92)));
		stroke->SetBackgroundStyle(wxBG_STYLE_PAINT);
		stroke->Bind(wxEVT_PAINT, [this](wxPaintEvent&) {
			wxAutoBufferedPaintDC dc(stroke);
			ClearPanel(dc, kInputBg);
			auto size = stroke->GetClientSize();
			auto bitmap = Preview(brush, size.x, size.y, true);
			if (bitmap.IsOk()) dc.DrawBitmap(bitmap, 0, 0, true);
		});
		rows->Add(stroke, 1, wxEXPAND | wxTOP | wxBOTTOM, FromDIP(8));
		return rows;
	}

	void StartDismissTimer() {
		pressed = wxGetMouseState().ButtonIsDown(wxMOUSE_BTN_ANY);
		dismiss.Start(15);
	}

	void FinishPicker(int code, bool settings = false) {
		if (!IsModal() || wxWindow::GetCapture()) return;
		dismiss.Stop();
		show_settings = settings;
		if (code == wxID_OK) {
			for (auto const& field : fields) field.value = field.number->GetValue();
		}
		EndModal(code);
	}

	void CheckDismiss(wxTimerEvent&) {
		if (!IsModal() || !IsEnabled() || !dismiss.IsRunning()) return;
		// Modal owners don't receive mouse events. Only a new press outside
		// commits, never the release of the button that opened the picker.
		// On Windows, also observe a short click entirely between timer ticks.
#ifdef __WXMSW__
		int buttons = ::GetAsyncKeyState(VK_LBUTTON) | ::GetAsyncKeyState(VK_RBUTTON) | ::GetAsyncKeyState(VK_MBUTTON);
		bool outside = !pressed && (buttons & 0x8001) && !GetScreenRect().Contains(wxGetMousePosition());
		pressed = (buttons & 0x8000) != 0;
#else
		auto state = wxGetMouseState();
		bool down = state.ButtonIsDown(wxMOUSE_BTN_ANY);
		bool outside = !pressed && down && !GetScreenRect().Contains(state.GetPosition());
		pressed = down;
#endif
		if (outside || !IsActive()) FinishPicker(wxID_OK);
	}

	void PresetAction(int action) {
		dismiss.Stop();
		switch (action) {
		case wxID_MORE:
			FinishPicker(wxID_OK, true);
			if (IsModal()) StartDismissTimer();
			return;
		case wxID_ADD: SetNameForPreset(true); break;
		case wxID_SAVE: UpdatePreset(); break;
		case wxID_EDIT: SetNameForPreset(false); break;
		case wxID_DELETE: DeletePreset(); break;
		case wxID_RESET:
			brush = original;
			RefreshList(wxNOT_FOUND);
			SyncFields();
			break;
		}
		list->SetFocus();
		StartDismissTimer();
	}

	void PresetMenu(wxWindow *owner, wxPoint pos) {
		dismiss.Stop();
		EditorMenu menu;
		bool custom = Custom(list->Index());
		menu.Append(wxID_MORE, _("Brush Settings") + "\tF5");
		menu.AppendSeparator();
		menu.Append(wxID_ADD, _("New Brush Preset"))->Enable(!profile.empty());
		menu.Append(wxID_SAVE, _("Update Brush Preset"))->Enable(custom);
		menu.Append(wxID_EDIT, _("Rename Brush") + "\tF2")->Enable(custom);
		menu.Append(wxID_DELETE, _("Delete Brush") + "\tDel")->Enable(custom);
		menu.AppendSeparator();
		menu.Append(wxID_RESET, _("Reset"));
		PresetAction(owner->GetPopupMenuSelectionFromUser(menu, pos));
	}

	void PickerKeys(wxKeyEvent& event) {
		int key = event.GetKeyCode();
		if (key == WXK_ESCAPE) FinishPicker(wxID_CANCEL);
		else if (key == WXK_F5) FinishPicker(wxID_OK, true);
		else if (key == WXK_RETURN || key == WXK_NUMPAD_ENTER) {
			if (dynamic_cast<EditorButton *>(FindFocus())) { event.Skip(); return; }
			if (list->HasFocus() && list->Toggle(list->GetSelection())) return;
			if (search->HasFocus() && !search->IsEmpty()) {
				if (!list->SelectFirstMatch()) return;
				SelectPreset(list->Index());
			}
			FinishPicker(wxID_OK);
		}
		else if (search->HasFocus() && key == WXK_DOWN) {
			list->SetFocus();
			if (list->SelectFirstMatch()) SelectPreset(list->Index());
		}
		else if (list->HasFocus() && key == WXK_DELETE) PresetAction(wxID_DELETE);
		else if (list->HasFocus() && key == WXK_F2) PresetAction(wxID_EDIT);
		else if (list->HasFocus() && (key == WXK_LEFT || key == WXK_RIGHT)) list->Toggle(list->GetSelection(), key == WXK_RIGHT);
		else if (list->HasFocus() && key == WXK_SPACE && list->Toggle(list->GetSelection())) return;
		else event.Skip();
	}

	wxPanel *BuildRecent() {
		// Keep the order fixed while choosing. F5 and this picker share the
		// accepted history. Fill unused slots with common tips on first use.
		auto history = Session();
		history.Remember(brush);
		for (auto const& item : presets) {
			if (history.recent.size() >= 5) break;
			history.Remember(item.brush, true);
		}
		recent_tips = std::move(history.recent);
		auto *strip = new wxPanel(this, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(125, 34)));
		strip->SetBackgroundStyle(wxBG_STYLE_PAINT);
		strip->SetName(_("Recent Brushes"));
		int side = FromDIP(32);
		std::vector<wxBitmap> icons;
		for (auto const& tip : recent_tips) icons.push_back(BrushTipIcon(tip, side - FromDIP(3)));
		auto mark = MakeToolIcon(ToolId::Brush, FromDIP(11));
		strip->Bind(wxEVT_PAINT, [strip, side, icons, mark](wxPaintEvent&) {
			wxAutoBufferedPaintDC dc(strip);
			ClearPanel(dc, kPanelBodyBg);
			dc.SetPen(wxPen(kPanelHeaderBg));
			dc.SetBrush(*wxTRANSPARENT_BRUSH);
			dc.DrawRectangle(wxRect(strip->GetClientSize()));
			int x = 1;
			for (auto const& icon : icons) {
				if (x + side > strip->GetClientSize().x) break;
				int pad = (side - icon.GetWidth()) / 2;
				dc.DrawBitmap(icon, x + pad, 1 + pad, true);
				int inset = x + side - mark.GetWidth();
				dc.SetBrush(wxBrush(kPanelBodyBg));
				dc.DrawRectangle(inset, 1, mark.GetWidth(), mark.GetHeight());
				dc.DrawBitmap(mark, inset, 1, true);
				x += side;
				dc.DrawLine(x, 0, x, side + 1);
			}
		});
		strip->Bind(wxEVT_LEFT_DOWN, [this, side, strip](wxMouseEvent& e) {
			int index = (e.GetX() - 1) / side;
			if (index >= static_cast<int>(recent_tips.size()) || (index + 1) * side >= strip->GetClientSize().x) return;
			list->SetFocus();
			list->SetSelection(wxNOT_FOUND);
			brush = recent_tips[index];
			brush.pencil = original.pencil;
			SyncFields();
		});
		return strip;
	}

	wxPanel *BuildGrip(wxRect area) {
		auto *grip = new wxPanel(this, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(15, 15)));
		grip->SetBackgroundStyle(wxBG_STYLE_PAINT);
		grip->SetCursor(wxCursor(wxCURSOR_SIZENWSE));
		grip->Bind(wxEVT_PAINT, [grip](wxPaintEvent&) {
			wxAutoBufferedPaintDC dc(grip);
			ClearPanel(dc, kOptionsBarBg);
			dc.SetPen(wxPen(kTextDim));
			int end = grip->GetSize().x - grip->FromDIP(2);
			for (int i : {4, 7, 10}) dc.DrawLine(end - grip->FromDIP(i), end, end, end - grip->FromDIP(i));
		});
		grip->Bind(wxEVT_LEFT_DOWN, [this, grip](wxMouseEvent& e) {
			grip->CaptureMouse();
			grip_offset = GetScreenRect().GetBottomRight() - grip->ClientToScreen(e.GetPosition());
		});
		grip->Bind(wxEVT_MOTION, [this, grip, area](wxMouseEvent& e) {
			if (!grip->HasCapture()) return;
			auto bottom = grip->ClientToScreen(e.GetPosition()) + grip_offset;
			bottom.x = std::min(area.GetRight(), bottom.x);
			bottom.y = std::min(area.GetBottom(), bottom.y);
			auto minimum = GetMinSize();
			SetSize(std::max(minimum.x, bottom.x - GetPosition().x + 1), std::max(minimum.y, bottom.y - GetPosition().y + 1));
			Session().size = ToDIP(GetSize());
		});
		grip->Bind(wxEVT_LEFT_UP, [grip](wxMouseEvent&) { if (grip->HasCapture()) grip->ReleaseMouse(); });
		grip->Bind(wxEVT_MOUSE_CAPTURE_LOST, [](wxMouseCaptureLostEvent&) {});
		return grip;
	}

	void BuildPicker(wxPoint pos) {
		int display = wxDisplay::GetFromPoint(pos);
		wxRect area = wxDisplay(display == wxNOT_FOUND ? 0 : display).GetClientArea();
		SetBackgroundStyle(wxBG_STYLE_PAINT);
		Bind(wxEVT_PAINT, [this](wxPaintEvent&) {
			wxAutoBufferedPaintDC dc(this);
			ClearPanel(dc, kOptionsBarBg);
			dc.SetPen(wxPen(kInputBg, FromDIP(2)));
			dc.SetBrush(*wxTRANSPARENT_BRUSH);
			dc.DrawRectangle(wxRect(GetClientSize()));
		});

		search = new wxTextCtrl(this, wxID_ANY, {}, wxDefaultPosition, FromDIP(wxSize(112, 21)), wxBORDER_SIMPLE);
		search->SetFont(GetFont());
		search->SetBackgroundColour(kPanelHeaderBg);
		search->SetForegroundColour(kTextPrimary);
		search->SetHint(_("Search Brushes"));
		search->SetName(_("Search Brushes"));
		auto *outer = new wxBoxSizer(wxHORIZONTAL);
		auto *layout = new wxBoxSizer(wxVERTICAL);
		auto *top = new wxBoxSizer(wxHORIZONTAL);
		top->Add(BuildShape(), 0, wxTOP | wxRIGHT, FromDIP(10));
		auto *sliders = new wxBoxSizer(wxVERTICAL);
		AddSlider(this, sliders, _("Size:"), brush.size, 1, max_size, _(" px"));
		AddSlider(this, sliders, _("Hardness:"), brush.hardness, 0, 100, " %");
		top->Add(sliders, 1, wxRIGHT, FromDIP(5));
		layout->Add(top, 0, wxEXPAND | wxBOTTOM, FromDIP(14));

		auto *query = new wxBoxSizer(wxHORIZONTAL);
		auto icon = MakeToolIcon(ToolId::Zoom, FromDIP(14));
		query->Add(new wxStaticBitmap(this, wxID_ANY, icon), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(5));
		query->Add(search, 1, wxALIGN_CENTER_VERTICAL);
		layout->Add(query, 0, wxEXPAND | wxBOTTOM, FromDIP(11));
		layout->Add(BuildRecent(), 0, wxEXPAND | wxBOTTOM, FromDIP(9));
		list = new BrushList(this, presets, true);
		list->SetName(_("Brush Presets"));
		list->Bind(wxEVT_LISTBOX, [this](wxCommandEvent&) { SelectPreset(list->Index()); });
		list->Bind(wxEVT_LEFT_DOWN, [this](wxMouseEvent& e) {
			int row = list->VirtualHitTest(e.GetY());
			if (row < 0 || list->Toggle(row)) return;
			list->SetFocus();
			list->SetSelection(row);
			SelectPreset(list->Index());
		});
		list->Bind(wxEVT_LEFT_DCLICK, [this](wxMouseEvent& e) {
			if (list->VirtualHitTest(e.GetY()) == list->GetSelection() && list->Index() >= 0) FinishPicker(wxID_OK);
		});
		list->Bind(wxEVT_RIGHT_DOWN, [this](wxMouseEvent& e) {
			list->SetFocus();
			int row = list->VirtualHitTest(e.GetY());
			if (row != list->GetSelection()) {
				list->SetSelection(row);
				SelectPreset(list->Index());
			}
			PresetMenu(list, e.GetPosition());
		});
		search->Bind(wxEVT_TEXT, [this](wxCommandEvent&) { list->Filter(search->GetValue()); });
		layout->Add(list, 1, wxEXPAND | wxBOTTOM, FromDIP(6));
		auto *zoom = new EditorSlider(this, Session().preview, 24, 72);
		zoom->SetName(_("Brush Preview Size"));
		zoom->SetToolTip(_("Brush Preview Size"));
		zoom->Bind(wxEVT_SLIDER, [this, zoom](wxCommandEvent&) {
			if (Session().preview == zoom->GetValue()) return;
			Session().preview = zoom->GetValue();
			list->SetItemCount(list->GetItemCount());
			list->Refresh(false);
		});
		layout->Add(zoom, 0, wxEXPAND);
		outer->Add(layout, 1, wxEXPAND | wxTOP | wxLEFT | wxBOTTOM, FromDIP(13));

		auto *actions = new wxBoxSizer(wxVERTICAL);
		auto gear = MakeSvgIcon(R"(<path fill="#ddd" d="M9 3h4l.6 2.5 2 1 2.3-.8 2 3-1.8 2v2.5l1.8 2-2 3-2.3-.8-2 1L13 21H9l-.6-2.6-2-1-2.3.8-2-3 1.8-2v-2.5l-1.8-2 2-3 2.3.8 2-1z"/><circle cx="11" cy="12" r="3.5" fill="#535353"/>)", FromDIP(16));
		auto *settings = IconButton(this, gear, _("Brush Preset Options"));
		settings->Bind(wxEVT_BUTTON, [this, settings](wxCommandEvent&) {
			PresetMenu(settings, wxPoint(0, settings->GetSize().y));
		});
		actions->Add(settings, 0, wxTOP | wxBOTTOM, FromDIP(11));
		auto *create = IconButton(this, MakeLayerAddIcon(FromDIP(16)), _("New Brush Preset"));
		create->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { PresetAction(wxID_ADD); });
		create->Enable(!profile.empty());
		if (profile.empty()) create->SetToolTip(_("Brush presets are read-only."));
		actions->Add(create);
		actions->AddStretchSpacer();
		actions->Add(BuildGrip(area), 0, wxALIGN_RIGHT | wxBOTTOM, FromDIP(3));
		outer->Add(actions, 0, wxEXPAND | wxLEFT | wxRIGHT, FromDIP(8));
		SetSizer(outer);
		auto initial = FromDIP(Session().size);
		auto minimum = outer->GetMinSize();
		SetMinSize(minimum);
		initial.x = std::min(area.width, std::max(initial.x, minimum.x));
		initial.y = std::min(area.height, std::max(initial.y, minimum.y));
		pos.x = std::clamp(pos.x, area.x, area.GetRight() - initial.x + 1);
		pos.y = std::clamp(pos.y, area.y, area.GetBottom() - initial.y + 1);
		SetSize(wxRect(pos, initial), wxSIZE_ALLOW_MINUS_ONE);
		Layout();
		RefreshList(wxNOT_FOUND);
		SyncFields();
		Bind(wxEVT_CHAR_HOOK, &BrushDialog::PickerKeys, this);
		Bind(wxEVT_TIMER, &BrushDialog::CheckDismiss, this, dismiss.GetId());
		Bind(wxEVT_SHOW, [this](wxShowEvent& e) {
			if (e.IsShown()) {
				list->SetFocus();
				StartDismissTimer();
			}
			else dismiss.Stop();
			e.Skip();
		});
	}

public:
	BrushDialog(wxWindow *parent, BrushSettings const& initial, wxString const& directory, std::optional<wxPoint> pos = {})
	: wxDialog(parent, wxID_ANY, pos ? _("Brush Presets") : _("Brush Settings"), pos.value_or(wxDefaultPosition),
		wxDefaultSize, pos ? wxBORDER_NONE : wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER)
	, original(initial), brush(initial), spacing(static_cast<int>(std::lround(initial.spacing * 100))) {
		SetBackgroundColour(pos ? kOptionsBarBg : kPanelBodyBg);
		SetForegroundColour(kTextPrimary);
		SetFont(EditorFont(this, 12));
		if (!directory.empty()) {
			profile = wxFileName(directory, "image-editor-brushes.txt").GetFullPath();
			if (!ReadProfile(profile, loaded_data) || !LoadPresets(loaded_data, presets)) {
				presets.erase(presets.begin() + first_custom, presets.end());
				profile.clear();
			}
		}
		if (pos) {
			BuildPicker(*pos);
			return;
		}
		ApplyDarkTitleBar(this);
		auto *layout = new wxBoxSizer(wxHORIZONTAL);
		layout->Add(BuildPresets(), 0, wxEXPAND | wxALL, FromDIP(10));
		auto *settings = BuildEditor();
		auto *buttons = new wxBoxSizer(wxHORIZONTAL);
		auto *reset = new EditorButton(this, wxID_ANY, _("Reset"), ButtonStyle::Outline, wxSize(82, 25));
		reset->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
			brush = original;
			RefreshList(wxNOT_FOUND);
			SyncFields();
		});
		buttons->Add(reset);
		buttons->AddStretchSpacer();
		auto *ok = new EditorButton(this, wxID_OK, _("OK"), ButtonStyle::Primary, wxSize(82, 25));
		ok->SetDefault();
		buttons->Add(ok, 0, wxRIGHT, FromDIP(8));
		buttons->Add(new EditorButton(this, wxID_CANCEL, _("Cancel"), ButtonStyle::Outline, wxSize(82, 25)));
		settings->Add(buttons, 0, wxEXPAND | wxTOP | wxBOTTOM, FromDIP(6));
		layout->Add(settings, 1, wxEXPAND | wxRIGHT | wxTOP | wxBOTTOM, FromDIP(10));
		SetSizerAndFit(layout);
		RefreshList(wxNOT_FOUND);
		SyncFields();
		CenterOnParent();
	}

	bool Accept(BrushSettings& result) {
		for (;;) {
			SetReturnCode(0);
			int code = ShowModal();
			dismiss.Stop();
			if (code != wxID_OK) return false;
			if (Save()) {
				result = brush;
				Session().Remember(result);
				return true;
			}
			wxMessageBox(_("Could not save the brush presets."), GetTitle(), wxOK | wxICON_ERROR, GetParent());
		}
	}

	bool ShowSettings() const { return show_settings; }
};

} // namespace

wxBitmap BrushTipIcon(BrushSettings const& brush, int pixels) {
	return Preview(brush, pixels, pixels, false);
}

bool ShowBrushSettings(wxWindow *parent, BrushSettings& brush, wxString const& directory) {
	BrushDialog dialog(parent, brush, directory);
	return dialog.Accept(brush);
}

bool ShowBrushPicker(wxWindow *parent, wxPoint screen_pos, BrushSettings& brush, wxString const& directory) {
	BrushDialog dialog(parent, brush, directory, screen_pos);
	if (!dialog.Accept(brush)) return false;
	if (dialog.ShowSettings()) ShowBrushSettings(parent, brush, directory);
	return true;
}

} // namespace image_editor::ui
