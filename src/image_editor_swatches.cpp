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

#include "image_editor_swatches.h"

#include "image_editor_canvas.h"
#include "image_editor_controls.h"
#include "image_editor_dialogs.h"

#include <boost/locale/encoding_utf.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <iomanip>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <vector>

#include <wx/clipbrd.h>
#include <wx/dataobj.h>
#include <wx/dialog.h>
#include <wx/file.h>
#include <wx/filedlg.h>
#include <wx/filename.h>
#include <wx/log.h>
#include <wx/msgdlg.h>
#include <wx/snglinst.h>
#include <wx/statbmp.h>
#include <wx/stattext.h>
#include <wx/vlbox.h>

namespace image_editor::ui {
namespace {

constexpr size_t max_profile_bytes = 16 * 1024 * 1024;
constexpr size_t max_name = 256;
constexpr size_t max_groups = 1024;
constexpr size_t max_swatches = 65535;
// Both ACO sections, with a UTF-16 name and terminator for every v2 entry.
constexpr size_t max_aco_bytes = 8 + max_swatches * (26 + 2 * max_name);

struct Swatch {
	wxString name;
	RGBA color;
};

struct Group {
	wxString name;
	std::vector<Swatch> items;
	bool open = true;
};
using Groups = std::vector<Group>;

wxString Hex(RGBA c) {
	return wxString::Format("#%02X%02X%02X", c.r, c.g, c.b);
}

RGBA Rgb(double r, double g, double b) {
	auto byte = [](double value) { return static_cast<uint8_t>(std::lround(std::clamp(value, 0., 1.) * 255)); };
	return {byte(r), byte(g), byte(b)};
}

RGBA Hsb(float h, float s, float v) {
	float r, g, b;
	HsvToRgb(h, s, v, r, g, b);
	return Rgb(r, g, b);
}

Groups Defaults() {
	Groups groups = {
		{"RGB", {{_("Red"), {255, 0, 0}}, {_("Yellow"), {255, 255, 0}}, {_("Green"), {0, 255, 0}},
			{_("Cyan"), {0, 255, 255}}, {_("Blue"), {0, 0, 255}}, {_("Magenta"), {255, 0, 255}},
			{_("White"), {255, 255, 255}}, {_("Black"), {0, 0, 0}}}},
		{_("Grayscale"), {}}, {_("Spectrum"), {}}, {_("Pastels"), {}}
	};
	for (int gray = 0; gray <= 100; gray += 10) {
		double value = 1 - gray / 100.;
		groups[1].items.push_back({wxString::Format(_("%d%% Gray"), gray), Rgb(value, value, value)});
	}
	for (int hue = 0; hue < 360; hue += 15) {
		auto vivid = Hsb(hue / 360.f, .85f, .95f);
		auto pastel = Hsb(hue / 360.f, .32f, 1.f);
		groups[2].items.push_back({Hex(vivid), vivid});
		groups[3].items.push_back({Hex(pastel), pastel});
	}
	return groups;
}

// Photoshop stores both Lab and floating-point XYZ relative to ICC D50.
// Invert the D50-adapted sRGB primaries, including the D50 to D65 adaptation.
RGBA FromXyz(double x, double y, double z) {
	auto gamma = [](double v) { return v <= .0031308 ? 12.92 * v : 1.055 * std::pow(v, 1 / 2.4) - .055; };
	return Rgb(gamma(3.13419988 * x - 1.61720877 * y - .49069528 * z),
		gamma(-.97875259 * x + 1.91612986 * y + .03343357 * z),
		gamma(.07196392 * x - .22899354 * y + 1.40575745 * z));
}

class AcoReader {
	std::string_view data;

	static void Check(bool valid) {
		if (!valid) throw std::runtime_error("Invalid ACO swatch file");
	}

	uint16_t Short() {
		Check(data.size() >= 2);
		uint16_t value = (uint8_t(data[0]) << 8) | uint8_t(data[1]);
		data.remove_prefix(2);
		return value;
	}

	uint32_t Long() {
		uint32_t high = Short();
		return (high << 16) | Short();
	}

	float Coordinate() {
		float value = std::bit_cast<float>(Long());
		Check(std::isfinite(value));
		return value;
	}

	RGBA Color() {
		int space = Short();
		if (space == 20) {
			float x = Coordinate(), y = Coordinate(), z = Coordinate();
			return FromXyz(x, y, z);
		}
		auto a = Short(), b = Short(), c = Short(), d = Short();
		switch (space) {
		case 0: return Rgb(a / 65535., b / 65535., c / 65535.);
		case 1: return Hsb(a / 65535.f, b / 65535.f, c / 65535.f);
		// ACO carries no ICC profile. CMYK is inverted in space 2 and
		// expressed in hundredths of a percent in the wide CMYK space.
		case 2: {
			double scale = (d / 65535.) / 65535.;
			return Rgb(a * scale, b * scale, c * scale);
		}
		case 7: {
			int chroma_a = int16_t(b), chroma_b = int16_t(c);
			Check(a <= 10000 && chroma_a >= -12800 && chroma_a <= 12700 && chroma_b >= -12800 && chroma_b <= 12700);
			auto inverse = [](double t) { return t > 6. / 29 ? t * t * t : (116 * t - 16) / 903.296296; };
			double y = (a / 100. + 16) / 116;
			return FromXyz(.9642 * inverse(y + chroma_a / 50000.), inverse(y),
				.8249 * inverse(y - chroma_b / 20000.));
		}
		case 8: {
			Check(a <= 10000);
			double gray = 1 - a / 10000.;
			return Rgb(gray, gray, gray);
		}
		case 9: {
			Check(std::max({a, b, c, d}) <= 10000);
			double scale = (1 - d / 10000.) / 10000.;
			return Rgb((10000 - a) * scale, (10000 - b) * scale, (10000 - c) * scale);
		}
		default: throw std::runtime_error("Unsupported ACO color space");
		}
	}

	wxString Name() {
		uint32_t length = Long();
		if (!length) return {};
		Check(length <= max_name + 1);
		std::u16string text;
		for (uint32_t i = 1; i < length; ++i) {
			auto ch = Short();
			Check(ch != 0);
			text += static_cast<char16_t>(ch);
		}
		Check(Short() == 0);
		auto name = wxString::FromUTF8(boost::locale::conv::utf_to_utf<char>(text, boost::locale::conv::stop));
		// Some bundled libraries store a localization key before the label.
		if (name.StartsWith("$$$/Presets/") && name.Contains("=")) name = name.AfterFirst('=');
		name.Replace("\r", " ");
		name.Replace("\n", " ");
		return name;
	}

	std::vector<Swatch> Section(int version) {
		Check(version == 1 || version == 2);
		size_t count = Short();
		Check(count && count <= data.size() / 10);
		std::vector<Swatch> items;
		items.reserve(count);
		for (size_t i = 0; i < count; ++i) {
			auto color = Color();
			wxString name;
			if (version == 2) name = Name();
			items.push_back({name.empty() ? Hex(color) : name, color});
		}
		return items;
	}

public:
	explicit AcoReader(std::string_view bytes) : data(bytes) {}
	std::vector<Swatch> Read() {
		int version = Short();
		auto items = Section(version);
		// When a file contains both sections, the second supplies names.
		if (version == 1 && !data.empty() && !data.starts_with("8BIM")) {
			Check(Short() == 2);
			auto named = Section(2);
			Check(named.size() == items.size());
			items = std::move(named);
		}
		// A file becomes a single editable group. Photoshop's optional
		// hierarchy descriptor follows the actual color records.
		if (!data.empty()) {
			Check(data.starts_with("8BIMphry"));
			data.remove_prefix(8);
			size_t length = Long();
			Check(data.size() == length);
		}
		return items;
	}
};

std::string WriteAco(Group const& group) {
	std::string bytes;
	auto word = [&](uint16_t value) {
		bytes += static_cast<char>(value >> 8);
		bytes += static_cast<char>(value);
	};
	for (int version : {1, 2}) {
		word(version);
		word(static_cast<uint16_t>(group.items.size()));
		for (auto const& item : group.items) {
			word(0); // RGB
			word(item.color.r * 257);
			word(item.color.g * 257);
			word(item.color.b * 257);
			word(0);
			if (version == 1) continue;
			auto label = boost::locale::conv::utf_to_utf<char16_t>(item.name.utf8_string());
			word(0);
			word(static_cast<uint16_t>(label.size() + 1));
			for (char16_t unit : label) word(unit);
			word(0);
		}
	}
	return bytes;
}

std::optional<std::string> ReadData(wxString const& path, size_t limit) {
	wxLogNull quiet;
	wxFile file(path);
	auto length = file.IsOpened() ? file.Length() : wxInvalidOffset;
	if (length <= 0 || length > static_cast<wxFileOffset>(limit)) return {};
	std::string bytes(static_cast<size_t>(length), '\0');
	if (file.Read(bytes.data(), bytes.size()) != length) return {};
	return bytes;
}

bool WriteData(wxString const& path, std::string const& bytes) {
	wxLogNull quiet;
	wxTempFile file(path);
	return file.IsOpened() && file.Write(bytes.data(), bytes.size()) && file.Commit();
}

std::optional<std::string> ReadLibrary(wxString const& path) {
	if (path.empty() || !wxFileExists(path)) return std::string{};
	return ReadData(path, max_profile_bytes);
}

enum class SaveResult { Saved, Changed, Failed };

SaveResult SaveLibrary(wxString const& path, std::string const& original, std::string const& next) {
	if (path.empty()) return SaveResult::Saved;
	wxLogNull quiet;
	auto dir = wxFileName(path).GetPath();
	if (!wxDirExists(dir) && !wxFileName::Mkdir(dir, wxS_DIR_DEFAULT, wxPATH_MKDIR_FULL)) return SaveResult::Failed;
	// As in the gradient browser, hold the lock across both the comparison
	// and the atomic replacement when several editors share the library.
#if wxUSE_SNGLINST_CHECKER
	wxSingleInstanceChecker lock;
	if (!lock.Create("Aegisub-ImageEditor-Swatches", dir) || lock.IsAnotherRunning()) return SaveResult::Failed;
#endif
	auto current = ReadLibrary(path);
	if (!current) return SaveResult::Failed;
	if (*current != original) return SaveResult::Changed;
	return WriteData(path, next) ? SaveResult::Saved : SaveResult::Failed;
}

bool ReadProfile(std::string const& bytes, Groups& groups) {
	if (bytes.empty()) {
		groups.push_back({_("My Swatches"), {}});
		return true;
	}
	std::istringstream in(bytes);
	std::string magic;
	int version;
	if (!(in >> magic >> version) || magic != "ImageSwatches" || version != 1) return false;
	auto read_name = [&](wxString& name) {
		std::string text;
		if (!(in >> std::quoted(text)) || text.find_first_of("\r\n\0", 0, 3) != std::string::npos) return false;
		name = wxString::FromUTF8(text);
		return !name.empty() && name.size() <= max_name;
	};
	size_t first = groups.size(), remaining = max_swatches;
	while (!(in >> std::ws).eof()) {
		Group group;
		size_t count;
		if (groups.size() - first >= max_groups || !read_name(group.name) || !(in >> count) || count > remaining) return false;
		remaining -= count;
		if (groups.size() == first) group.name = _("My Swatches");
		for (size_t i = 0; i < count; ++i) {
			wxString name;
			unsigned r, g, b;
			if (!(in >> r >> g >> b) || std::max({r, g, b}) > 255 || !read_name(name)) return false;
			group.items.push_back({name, {uint8_t(r), uint8_t(g), uint8_t(b)}});
		}
		groups.push_back(std::move(group));
	}
	return groups.size() > first;
}

std::optional<std::string> WriteProfile(Groups const& groups, size_t first) {
	if (groups.size() - first > max_groups) return {};
	std::ostringstream out;
	out << "ImageSwatches 1\n";
	size_t remaining = max_swatches;
	for (size_t i = first; i < groups.size(); ++i) {
		auto const& group = groups[i];
		if (group.items.size() > remaining) return {};
		remaining -= group.items.size();
		out << std::quoted(group.name.utf8_string()) << ' ' << group.items.size() << '\n';
		for (auto const& item : group.items) {
			auto color = item.color;
			out << int(color.r) << ' ' << int(color.g) << ' ' << int(color.b) << ' '
				<< std::quoted(item.name.utf8_string()) << '\n';
		}
		if (out.tellp() > static_cast<std::streamoff>(max_profile_bytes)) return {};
	}
	return out.str();
}

struct Selection {
	int group = -1;
	int item = -1;
	bool operator==(Selection const&) const = default;
};

enum Command {
	Foreground = 1, Background, CopyHex, NewSwatch, EditSwatch, NewGroup, RenameGroup, Remove,
	Import, Export, SmallThumbs, LargeThumbs, ListView, ExpandAll, CollapseAll
};

class SwatchesPanel final : public wxPanel {
	ToolOptionsState& options;
	std::function<void()> changed;
	wxString profile;
	std::optional<std::string> saved;
	Groups groups = Defaults();
	int const first_custom = static_cast<int>(groups.size());
	Command view = SmallThumbs;
	wxTextCtrl *search;
	EditorButton *fg = nullptr, *bg = nullptr, *remove = nullptr, *view_button = nullptr;
	wxStaticText *hex_label = nullptr;

	class List final : public wxVListBox {
		SwatchesPanel& panel;
		wxBitmap folder;
		// Filtered rows share a flat item index, including in list mode, so
		// there is no widget or drawing cache per color in a large library.
		struct Row {
			int group;
			size_t first;
			int count;
		};
		std::vector<Row> rows;
		std::vector<int> items;
		int columns = 0, column = 0;
		wxString filter;
		Selection hover;

		int Side() const { return FromDIP(panel.view == LargeThumbs ? 31 : 19); }
		int Margin() const { return FromDIP(7); }
		int Columns() const {
			if (panel.view == ListView) return 1;
			// Reserve the scrollbar width independently of its visibility.
			return std::max(1, (GetSize().x - FromDIP(30)) / Side());
		}
		Selection At(int row, int col) const {
			if (row < 0 || row >= int(rows.size())) return {};
			auto const& line = rows[row];
			if (!line.count) return {line.group};
			if (col < 0 || col >= line.count) return {};
			return {line.group, items[line.first + col]};
		}
		int HitColumn(int x) const {
			if (panel.view == ListView) return 0;
			return x < Margin() ? -1 : (x - Margin()) / Side();
		}
		bool Hit(wxPoint pos) {
			int row = VirtualHitTest(pos.y), col = HitColumn(pos.x);
			if (At(row, col).group < 0) return false;
			SetFocus();
			SelectCell(row, col);
			return true;
		}
		void SelectCell(int row, int col) {
			column = std::clamp(col, 0, std::max(0, rows[row].count - 1));
			SetSelection(row);
			RefreshRow(row);
			panel.SyncButtons();
		}
		void Activate(bool background) {
			auto sel = Current();
			if (sel.group < 0) return;
			if (sel.item >= 0) panel.Execute(background ? Background : Foreground);
			else if (filter.empty()) {
				auto& group = panel.groups[sel.group];
				group.open = !group.open;
				Rebuild(sel);
			}
		}
		void Keys(wxKeyEvent& e) {
			int key = e.GetKeyCode(), row = GetSelection();
			auto sel = Current();
			switch (key) {
			case WXK_DELETE: case WXK_BACK: panel.Execute(Remove); break;
			case WXK_F2: panel.Execute(sel.item < 0 ? RenameGroup : EditSwatch); break;
			case WXK_RETURN: case WXK_NUMPAD_ENTER: case WXK_SPACE: Activate(e.CmdDown()); break;
			case WXK_LEFT: case WXK_RIGHT:
				if (sel.group < 0) break;
				if (sel.item >= 0) SelectCell(row, column + (key == WXK_RIGHT ? 1 : -1));
				else if (panel.groups[sel.group].open != (key == WXK_RIGHT)) Activate(false);
				break;
			case WXK_UP: case WXK_DOWN:
				if (!rows.empty()) SelectCell(std::clamp(row + (key == WXK_DOWN ? 1 : -1), 0, int(rows.size()) - 1), column);
				break;
			case WXK_WINDOWS_MENU: panel.Popup(); break;
			default: e.Skip();
			}
		}
		void Tooltip(wxMouseEvent& e) {
			auto hit = At(VirtualHitTest(e.GetY()), HitColumn(e.GetX()));
			if (hover == hit) return;
			hover = hit;
			if (hit.item < 0) { UnsetToolTip(); return; }
			auto const& swatch = panel.groups[hit.group].items[hit.item];
			auto tip = swatch.name;
			auto hex = Hex(swatch.color);
			if (tip != hex) tip += "   " + hex;
			SetToolTip(tip + "\n" + _("Click for foreground, Ctrl-click for background."));
		}

		wxCoord OnMeasureItem(size_t row) const override {
			if (row >= rows.size() || !rows[row].count) return FromDIP(24);
			return panel.view == ListView ? FromDIP(25) : Side();
		}
		void OnDrawBackground(wxDC& dc, wxRect const& rect, size_t row) const override {
			bool header = !rows[row].count;
			bool selected = IsSelected(row) && (header || panel.view == ListView);
			dc.SetPen(*wxTRANSPARENT_PEN);
			dc.SetBrush(wxBrush(selected ? kPanelRowSel : header ? kPanelHeaderBg : kPanelBodyBg));
			dc.DrawRectangle(rect);
			if (header) {
				dc.SetPen(wxPen(kPanelBorder));
				dc.DrawLine(rect.x, rect.GetBottom(), rect.GetRight(), rect.GetBottom());
			}
		}
		void DrawHeader(wxDC& dc, wxRect rect, Group const& group) const {
			int x = Margin() + FromDIP(4), y = rect.y + rect.height / 2, d = FromDIP(3);
			if (filter.empty()) {
				dc.SetPen(wxPen(kTextPrimary));
				if (group.open) {
					dc.DrawLine(x - d, y - d / 2, x, y + d / 2);
					dc.DrawLine(x, y + d / 2, x + d, y - d / 2);
				}
				else {
					dc.DrawLine(x - d / 2, y - d, x + d / 2, y);
					dc.DrawLine(x + d / 2, y, x - d / 2, y + d);
				}
			}
			dc.DrawBitmap(folder, FromDIP(18), y - folder.GetHeight() / 2, true);
			rect.x += FromDIP(41);
			rect.width -= FromDIP(48);
			if (rect.width > 0) dc.DrawLabel(wxControl::Ellipsize(group.name, dc, wxELLIPSIZE_END, rect.width),
				rect, wxALIGN_CENTER_VERTICAL);
		}
		void OnDrawItem(wxDC& dc, wxRect const& rect, size_t row) const override {
			dc.SetFont(GetFont());
			dc.SetTextForeground(kTextPrimary);
			auto const& line = rows[row];
			if (line.group < 0) { dc.DrawLabel(_("No results"), rect, wxALIGN_CENTER); return; }
			auto const& group = panel.groups[line.group];
			if (!line.count) return DrawHeader(dc, rect, group);
			int side = Side(), inset = FromDIP(1);
			for (int i = 0; i < line.count; ++i) {
				auto const& item = group.items[items[line.first + i]];
				wxRect box(Margin() + i * side, rect.y + (rect.height - side) / 2, side, side);
				bool selected = IsSelected(row) && column == i;
				if (selected) {
					dc.SetBrush(*wxTRANSPARENT_BRUSH);
					dc.SetPen(wxPen(*wxWHITE, inset));
					dc.DrawRectangle(box);
				}
				box.Deflate(inset);
				dc.SetBrush(wxBrush(ToWx(item.color)));
				dc.SetPen(wxPen(selected ? *wxBLACK : kPanelBorder));
				dc.DrawRectangle(box);
				if (panel.view != ListView) continue;
				wxRect text = rect;
				text.x += FromDIP(34);
				text.width -= FromDIP(42);
				auto hex = Hex(item.color);
				if (text.width > FromDIP(120) && item.name != hex) {
					dc.SetTextForeground(kTextMuted);
					dc.DrawLabel(hex, text, wxALIGN_CENTER_VERTICAL | wxALIGN_RIGHT);
					text.width -= dc.GetTextExtent(hex).x + Margin();
					dc.SetTextForeground(kTextPrimary);
				}
				if (text.width > 0) dc.DrawLabel(wxControl::Ellipsize(item.name, dc, wxELLIPSIZE_END, text.width),
					text, wxALIGN_CENTER_VERTICAL);
			}
		}

	public:
		explicit List(SwatchesPanel *owner)
		: wxVListBox(owner, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE | wxWANTS_CHARS)
		, panel(*owner), folder(MakeLayerGroupIcon(FromDIP(18))) {
			SetName(_("Swatches"));
			SetFont(owner->GetFont());
			SetBackgroundColour(kPanelBodyBg);
			SetMinSize(FromDIP(wxSize(90, 46)));
			Bind(wxEVT_LEFT_DOWN, [this](wxMouseEvent& e) { if (Hit(e.GetPosition())) Activate(e.CmdDown()); });
			Bind(wxEVT_LEFT_DCLICK, [this](wxMouseEvent& e) {
				auto hit = At(VirtualHitTest(e.GetY()), HitColumn(e.GetX()));
				if (!e.CmdDown() && hit.item >= 0 && hit == Current()) panel.Execute(EditSwatch);
			});
			Bind(wxEVT_RIGHT_UP, [this](wxMouseEvent& e) { Hit(e.GetPosition()); panel.Popup(); });
			Bind(wxEVT_MOTION, &List::Tooltip, this);
			Bind(wxEVT_CHAR_HOOK, &List::Keys, this);
			Bind(wxEVT_LISTBOX, [this](wxCommandEvent&) {
				if (GetSelection() >= 0) SelectCell(GetSelection(), 0);
			});
			Bind(wxEVT_SIZE, [this](wxSizeEvent& e) {
				if (columns && columns != Columns()) Rebuild(Current());
				e.Skip();
			});
		}

		Selection Current() const { return At(GetSelection(), column); }
		bool Filtering() const { return !filter.empty(); }

		void SelectFirst(bool apply, bool background) {
			for (size_t i = 0; i < rows.size(); ++i) {
				if (!rows[i].count) continue;
				SelectCell(int(i), 0);
				SetFocus();
				if (apply) Activate(background);
				break;
			}
		}

		void Rebuild(Selection select = {}) {
			columns = Columns();
			auto scroll = GetVisibleRowsBegin();
			SetItemCount(0);
			hover = {};
			UnsetToolTip();
			rows.clear();
			items.clear();
			filter = panel.search->GetValue().Trim().Trim(false).Lower();
			bool hex = filter.size() <= 7 && filter.find_first_not_of("#0123456789abcdef") == wxString::npos;
			int selected = wxNOT_FOUND;
			for (int g = 0; g < int(panel.groups.size()); ++g) {
				auto const& group = panel.groups[g];
				bool all = filter.empty() || group.name.Lower().Contains(filter);
				size_t first = items.size();
				if (group.open || Filtering()) {
					for (int i = 0; i < int(group.items.size()); ++i) {
						auto const& item = group.items[i];
						if (!all && !item.name.Lower().Contains(filter) && !(hex && Hex(item.color).Lower().Contains(filter))) continue;
						if (select == Selection{g, i}) {
							int offset = int(items.size() - first);
							selected = int(rows.size()) + 1 + offset / columns;
							column = offset % columns;
						}
						items.push_back(i);
					}
				}
				if (!all && first == items.size()) continue;
				if (select == Selection{g}) selected = int(rows.size());
				rows.push_back({g, first, 0});
				for (size_t start = first; start < items.size(); start += columns) {
					int count = std::min(columns, int(items.size() - start));
					rows.push_back({g, start, count});
				}
			}
			if (rows.empty()) rows.push_back({-1, 0, 0});
			SetItemCount(rows.size());
			if (select.group >= 0 && scroll) ScrollToRow(std::min(scroll, rows.size() - 1));
			SetSelection(selected);
			Refresh(false);
			panel.SyncButtons();
		}
	};
	List *list = nullptr;

	bool Editable(Selection sel) const {
		return sel.item < 0 ? sel.group > first_custom : sel.group >= first_custom;
	}

	void SyncButtons() {
		if (!remove) return;
		auto sel = list->Current();
		remove->Enable(Editable(sel));
		view_button->SetSelected(view == ListView);
	}

	void SyncColors() {
		if (!hex_label) return;
		if (fg->GetBackgroundColour() != ToWx(options.fg)) {
			fg->SetBackgroundColour(ToWx(options.fg));
			fg->Refresh(false);
		}
		if (bg->GetBackgroundColour() != ToWx(options.bg)) {
			bg->SetBackgroundColour(ToWx(options.bg));
			bg->Refresh(false);
		}
		auto label = Hex(options.fg);
		if (hex_label->GetLabel() != label) hex_label->SetLabel(label);
	}

	void SetColor(RGBA color, bool background) {
		auto& target = background ? options.bg : options.fg;
		if (target == color) return;
		target = color;
		SyncColors();
		if (changed) changed();
	}

	void Error(wxString const& message) {
		wxMessageBox(message, _("Swatches"), wxOK | wxICON_ERROR, this);
	}

	void Load() {
		groups.resize(first_custom);
		saved = ReadLibrary(profile);
		if (!saved || !ReadProfile(*saved, groups)) {
			groups.resize(first_custom);
			groups.push_back({_("My Swatches"), {}});
			saved.reset();
		}
	}

	void Open() {
		if (int(groups.size()) == first_custom) {
			Load();
			list->Rebuild();
		}
		SyncColors();
	}

	// Publish a mutation only after the complete replacement has been saved.
	// A stale panel reloads the newer file instead of replacing another edit.
	void Commit(Groups next, Selection sel) {
		if (!saved) return Error(_("Could not read the personal swatch library."));
		auto bytes = WriteProfile(next, first_custom);
		if (!bytes) return Error(_("The swatch library is full."));
		auto result = SaveLibrary(profile, *saved, *bytes);
		if (result == SaveResult::Failed) return Error(_("Could not save the personal swatch library."));
		if (result == SaveResult::Changed) {
			Load();
			list->Rebuild();
			return Error(_("The swatch library changed on disk. Check the reloaded swatches and try again."));
		}
		saved = std::move(bytes);
		groups = std::move(next);
		search->ChangeValue({});
		if (sel.group >= 0) groups[sel.group].open = true;
		list->Rebuild(sel);
	}

	void Edit(Command command, Selection sel) {
		bool group = command == NewGroup || command == RenameGroup;
		bool existing = command == RenameGroup || (command == EditSwatch && Editable(sel));
		wxString title = group ? (existing ? _("Rename Group") : _("New Group"))
			: (existing ? _("Edit Swatch") : _("New Swatch"));
		Swatch value{Hex(options.fg), options.fg};
		value.color.a = 255;
		if (command == EditSwatch) value = groups[sel.group].items[sel.item];
		if (group) value.name = existing ? groups[sel.group].name
			: wxString::Format(_("Group %d"), int(groups.size()) - first_custom);
		wxDialog dialog(this, wxID_ANY, title);
		dialog.SetBackgroundColour(kPanelBodyBg);
		dialog.SetForegroundColour(kTextPrimary);
		dialog.SetFont(GetFont());
		ApplyDarkTitleBar(&dialog);
		auto *layout = new wxBoxSizer(wxVERTICAL);
		auto *row = new wxBoxSizer(wxHORIZONTAL);
		auto *label = new wxStaticText(&dialog, wxID_ANY, _("Name"));
		label->SetForegroundColour(kTextPrimary);
		row->Add(label, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));
		auto *name = new wxTextCtrl(&dialog, wxID_ANY, value.name, wxDefaultPosition, FromDIP(wxSize(206, 23)), wxBORDER_NONE);
		name->SetBackgroundColour(kInputBg);
		name->SetForegroundColour(kTextPrimary);
		name->SetMargins(FromDIP(5), FromDIP(3));
		name->SetMaxLength(max_name);
		row->Add(name, 1, wxALIGN_CENTER_VERTICAL);
		EditorChoice *choice = nullptr;
		if (!group) {
			auto *chip = new EditorButton(&dialog, wxID_ANY, {}, ButtonStyle::Swatch, wxSize(32, 23));
			chip->SetToolTip(_("Color Picker..."));
			chip->SetBackgroundColour(ToWx(value.color));
			chip->Bind(wxEVT_BUTTON, [&, chip](wxCommandEvent&) {
				if (auto c = ShowPsColorPicker(&dialog, _("Select Color"), value.color)) {
					if (name->GetValue() == Hex(value.color)) name->ChangeValue(Hex(*c));
					value.color = *c;
					chip->SetBackgroundColour(ToWx(*c));
					chip->Refresh(false);
				}
			});
			row->Add(chip, 0, wxLEFT, FromDIP(7));
		}
		layout->Add(row, 0, wxALL | wxEXPAND, FromDIP(12));
		if (!group) {
			wxArrayString names;
			for (int i = first_custom; i < int(groups.size()); ++i) names.Add(groups[i].name);
			choice = new EditorChoice(&dialog, names, FromDIP(wxSize(125, 23)));
			choice->SetName(_("Swatch Group"));
			choice->SetSelection(std::max(0, sel.group - first_custom));
			layout->Add(choice, 0, wxEXPAND | wxBOTTOM | wxLEFT | wxRIGHT, FromDIP(12));
		}
		auto *buttons = new wxBoxSizer(wxHORIZONTAL);
		auto *ok = new EditorButton(&dialog, wxID_OK, _("OK"), ButtonStyle::Primary, wxSize(72, 24));
		ok->SetDefault();
		buttons->Add(ok, 0, wxRIGHT, FromDIP(8));
		buttons->Add(new EditorButton(&dialog, wxID_CANCEL, _("Cancel"), ButtonStyle::Outline, wxSize(72, 24)));
		layout->Add(buttons, 0, wxALIGN_RIGHT | wxRIGHT | wxBOTTOM, FromDIP(12));
		dialog.SetSizerAndFit(layout);
		dialog.CentreOnParent();
		name->SetFocus();
		name->SelectAll();
		while (dialog.ShowModal() == wxID_OK) {
			value.name = name->GetValue().Trim().Trim(false);
			if (value.name.empty()) continue;
			if (group) {
				bool duplicate = false;
				for (int i = 0; i < int(groups.size()); ++i) {
					if (existing && i == sel.group) continue;
					if (groups[i].name.CmpNoCase(value.name) == 0) duplicate = true;
				}
				if (duplicate) {
					wxMessageBox(_("A swatch group with this name already exists."), title, wxOK | wxICON_INFORMATION, this);
					name->SelectAll();
					continue;
				}
			}
			auto next = groups;
			if (group) {
				if (existing) next[sel.group].name = value.name;
				else {
					sel = {int(next.size())};
					next.push_back({value.name, {}});
				}
			}
			else {
				int target = first_custom + std::max(0, choice->GetSelection());
				auto& items = next[target].items;
				if (existing && target == sel.group) items[sel.item] = value;
				else {
					if (existing) {
						auto& from = next[sel.group].items;
						from.erase(from.begin() + sel.item);
					}
					sel = {target, int(items.size())};
					items.push_back(value);
				}
			}
			Commit(std::move(next), sel);
			return;
		}
	}

	void DeleteSelected(Selection sel) {
		auto const& group = groups[sel.group];
		auto message = sel.item < 0 ? wxString::Format(_("Delete the group “%s” and its swatches?"), group.name)
			: wxString::Format(_("Delete swatch “%s”?"), group.items[sel.item].name);
		if (wxMessageBox(message, _("Swatches"), wxYES_NO | wxNO_DEFAULT | wxICON_QUESTION, this) != wxYES) return;
		auto next = groups;
		if (sel.item < 0) {
			next.erase(next.begin() + sel.group);
			sel.group = std::min(sel.group, int(next.size()) - 1);
		}
		else {
			auto& items = next[sel.group].items;
			items.erase(items.begin() + sel.item);
			sel.item = std::min(sel.item, int(items.size()) - 1);
		}
		Commit(std::move(next), sel);
	}

	void ImportFile() {
		wxFileDialog file(this, _("Import Swatches"), {}, {}, _("Photoshop Swatches (*.aco)|*.aco"), wxFD_OPEN | wxFD_FILE_MUST_EXIST);
		if (file.ShowModal() != wxID_OK) return;
		auto data = ReadData(file.GetPath(), max_aco_bytes);
		if (!data) return Error(_("Could not read the swatch file."));
		Group group;
		try { group.items = AcoReader(*data).Read(); }
		catch (std::exception const&) { return Error(_("Invalid or unsupported Photoshop swatch file.")); }
		auto base = wxFileName(file.GetPath()).GetName().Left(max_name - 8);
		if (base.empty()) base = _("Swatches");
		group.name = base;
		int suffix = 2;
		while (std::any_of(groups.begin(), groups.end(), [&](auto const& other) { return other.name.CmpNoCase(group.name) == 0; }))
			group.name = base + wxString::Format(" %d", suffix++);
		auto next = groups;
		next.push_back(std::move(group));
		Commit(std::move(next), {int(groups.size())});
	}

	void ExportFile(Group const& group) {
		auto name = group.name;
		for (auto ch : wxFileName::GetForbiddenChars(wxPATH_DOS)) name.Replace(wxString(ch), "_");
		wxFileDialog file(this, _("Export Swatch Group"), {}, name + ".aco", _("Photoshop Swatches (*.aco)|*.aco"),
			wxFD_SAVE | wxFD_OVERWRITE_PROMPT);
		if (file.ShowModal() != wxID_OK) return;
		if (!file.GetPath().Lower().EndsWith(".aco"))
			return Error(wxString::Format(_("Use the %s file extension for this format."), ".aco"));
		if (!WriteData(file.GetPath(), WriteAco(group))) Error(_("Could not export the swatch group."));
	}

	void Execute(Command command) {
		auto sel = list->Current();
		switch (command) {
		case Foreground: case Background:
			if (sel.item >= 0) SetColor(groups[sel.group].items[sel.item].color, command == Background);
			break;
		case CopyHex:
			if (sel.item >= 0 && wxTheClipboard) {
				auto text = Hex(groups[sel.group].items[sel.item].color).Mid(1);
				wxClipboardLocker locker;
				if (!locker || !wxTheClipboard->SetData(new wxTextDataObject(text)))
					Error(_("Could not copy the sampled color to the clipboard."));
			}
			break;
		case NewSwatch: case NewGroup: Edit(command, sel); break;
		case EditSwatch: if (sel.item >= 0) Edit(command, sel); break;
		case RenameGroup: if (sel.item < 0 && Editable(sel)) Edit(command, sel); break;
		case Remove: if (Editable(sel)) DeleteSelected(sel); break;
		case Import: ImportFile(); break;
		case Export: if (sel.group >= 0 && !groups[sel.group].items.empty()) ExportFile(groups[sel.group]); break;
		case SmallThumbs: case LargeThumbs: case ListView:
			view = command;
			list->Rebuild(sel);
			break;
		case ExpandAll: case CollapseAll:
			for (auto& group : groups) group.open = command == ExpandAll;
			if (command == CollapseAll) sel.item = -1;
			list->Rebuild(sel);
			break;
		}
	}

	void Popup() {
		EditorMenu menu;
		auto sel = list->Current();
		if (sel.item >= 0) {
			menu.Append(Foreground, _("Set Foreground Color"));
			menu.Append(Background, _("Set Background Color"));
			menu.Append(CopyHex, _("Copy Color's Hex Code"));
			menu.AppendSeparator();
		}
		menu.Append(NewSwatch, _("New Swatch..."));
		menu.Append(NewGroup, _("New Swatch Group..."));
		if (sel.item >= 0) menu.Append(EditSwatch, Editable(sel) ? _("Edit Swatch...") : _("Copy Swatch to Group..."));
		else if (sel.group > first_custom) menu.Append(RenameGroup, _("Rename Group..."));
		menu.Append(Remove, sel.item < 0 ? _("Delete Swatch Group") : _("Delete Swatch"))->Enable(Editable(sel));
		menu.AppendSeparator();
		menu.Append(Import, _("Import Swatches..."));
		menu.Append(Export, _("Export Swatch Group..."))->Enable(sel.group >= 0 && !groups[sel.group].items.empty());
		menu.AppendSeparator();
		menu.AppendRadioItem(SmallThumbs, _("Small Thumbnail"));
		menu.AppendRadioItem(LargeThumbs, _("Large Thumbnail"));
		menu.AppendRadioItem(ListView, _("Swatch List"));
		menu.Check(view, true);
		menu.AppendSeparator();
		menu.Append(ExpandAll, _("Expand All Groups"))->Enable(!list->Filtering());
		menu.Append(CollapseAll, _("Collapse All Groups"))->Enable(!list->Filtering());
		int command = GetPopupMenuSelectionFromUser(menu);
		if (command != wxID_NONE) Execute(static_cast<Command>(command));
	}

public:
	SwatchesPanel(wxWindow *parent, ToolOptionsState& opts, wxString const& directory, std::function<void()> notify)
	: wxPanel(parent), options(opts), changed(std::move(notify)) {
		SetBackgroundColour(kPanelBodyBg);
		SetFont(EditorFont(this, 12));
		if (!directory.empty()) profile = wxFileName(directory, "image-editor-swatches.txt").GetFullPath();
		auto *layout = new wxBoxSizer(wxVERTICAL);
		auto *top = new wxBoxSizer(wxHORIZONTAL);
		top->Add(new wxStaticBitmap(this, wxID_ANY, MakeToolIcon(ToolId::Zoom, FromDIP(14))), 0,
			wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(5));
		search = new wxTextCtrl(this, wxID_ANY, {}, wxDefaultPosition, FromDIP(wxSize(90, 22)), wxBORDER_SIMPLE);
		search->SetBackgroundColour(kInputBg);
		search->SetForegroundColour(kTextPrimary);
		search->SetFont(GetFont());
		search->SetHint(_("Search Swatches"));
		search->SetName(_("Search Swatches"));
		top->Add(search, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(5));
		auto *menu = IconButton(this, MakeSvgIcon(R"(<path d="M4 6h16M4 12h16M4 18h16" stroke="#ddd" stroke-width="2"/>)",
			FromDIP(15)), _("Swatches Panel Menu"));
		menu->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { Popup(); });
		top->Add(menu, 0, wxALIGN_CENTER_VERTICAL);
		layout->Add(top, 0, wxEXPAND | wxALL, FromDIP(5));
		list = new List(this);
		layout->Add(list, 1, wxEXPAND);
		search->Bind(wxEVT_TEXT, [this](wxCommandEvent&) { list->Rebuild(); });
		search->Bind(wxEVT_CHAR_HOOK, [this](wxKeyEvent& e) {
			switch (e.GetKeyCode()) {
			case WXK_ESCAPE: search->Clear(); list->SetFocus(); break;
			case WXK_RETURN: case WXK_NUMPAD_ENTER: list->SelectFirst(true, e.CmdDown()); break;
			case WXK_DOWN: list->SelectFirst(false, false); break;
			default: e.Skip();
			}
		});

		auto *footer = new wxBoxSizer(wxHORIZONTAL);
		auto color_button = [&](bool background) {
			auto *button = new EditorButton(this, wxID_ANY, {}, ButtonStyle::Swatch, wxSize(21, 18));
			auto label = background ? _("Background Color") : _("Foreground Color");
			button->SetName(label);
			button->SetToolTip(label);
			button->Bind(wxEVT_BUTTON, [this, background](wxCommandEvent&) {
				auto title = background ? _("Color Picker (Background Color)") : _("Color Picker (Foreground Color)");
				if (auto c = ShowPsColorPicker(this, title, background ? options.bg : options.fg)) SetColor(*c, background);
			});
			footer->Add(button, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(2));
			return button;
		};
		fg = color_button(false);
		bg = color_button(true);
		hex_label = new wxStaticText(this, wxID_ANY, "#000000", wxDefaultPosition, FromDIP(wxSize(63, -1)), wxST_NO_AUTORESIZE);
		hex_label->SetForegroundColour(kTextPrimary);
		hex_label->SetFont(EditorFont(this, 11));
		footer->Add(hex_label, 0, wxLEFT | wxALIGN_CENTER_VERTICAL, FromDIP(3));
		footer->AddStretchSpacer();
		auto add = [&](Command command, wxBitmap const& bitmap, wxString const& tip) {
			auto *button = IconButton(this, bitmap, tip, wxSize(26, 23));
			button->Bind(wxEVT_BUTTON, [this, command](wxCommandEvent&) {
				if (command == ListView && view == ListView) Execute(SmallThumbs);
				else Execute(command);
			});
			footer->Add(button, 0, wxALIGN_CENTER_VERTICAL);
			return button;
		};
		int size = FromDIP(16);
		view_button = add(ListView, MakeSvgIcon(R"(<path d="M3 5h3m3 0h12M3 12h3m3 0h12M3 19h3m3 0h12" stroke="#ddd" stroke-width="2.3"/>)",
			size), _("Toggle Swatch List"));
		add(NewGroup, MakeLayerGroupIcon(size), _("New Swatch Group"));
		add(NewSwatch, MakeLayerAddIcon(size), _("New Swatch"));
		remove = add(Remove, MakeLayerTrashIcon(size), _("Delete"));
		layout->Add(footer, 0, wxEXPAND | wxALL, FromDIP(4));
		SetSizer(layout);
		// The dock constructs every tab at startup. Read the personal
		// library only once the Swatches tab is actually requested.
		Bind(wxEVT_SHOW, [this](wxShowEvent& e) {
			if (e.IsShown()) Open();
			e.Skip();
		});
		Bind(wxEVT_PAINT, [this](wxPaintEvent& e) {
			if (int(groups.size()) == first_custom) Open();
			e.Skip();
		});
	}

	void Refresh(bool erase = true, wxRect const *rect = nullptr) override {
		SyncColors();
		wxPanel::Refresh(erase, rect);
	}
};

} // namespace

wxPanel *BuildSwatchesPanel(wxWindow *parent, ToolOptionsState& opts, wxString const& directory,
	std::function<void()> changed) {
	return new SwatchesPanel(parent, opts, directory, std::move(changed));
}

} // namespace image_editor::ui
