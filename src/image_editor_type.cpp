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

#include "image_editor_type.h"

#include "compat.h"
#include "image_editor_canvas.h"
#include "image_editor_controls.h"
#include "image_editor_paths.h"
#include "image_editor_selection.h"
#include "image_editor_transform.h"

#include <libaegisub/unicode.h>
#include <unicode/regex.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <numbers>
#include <string_view>
#include <unordered_set>
#include <utility>

#include <wx/checklst.h>
#include <wx/dialog.h>
#include <wx/fontenum.h>
#include <wx/menu.h>
#include <wx/msgdlg.h>
#include <wx/stattext.h>
#include <wx/timer.h>

namespace image_editor::ui {
namespace {

constexpr size_t max_text_bytes = 262144;

struct Glyph {
	wxString text;
	int width = 0;
	bool small_caps = false;
	bool can_break = false;
};

struct Line {
	std::vector<Glyph> glyphs;
	int indent = 0, offset = 0, length = 0;
	bool last = false;
};

int Anchor(int alignment) {
	return alignment >= 3 ? alignment % 3 : alignment;
}

// Use the editor's spline mesh so that warping and ordinary transforms
// resample straight RGBA with the same transparent-edge handling.
bool WarpType(TextRenderResult& result, int preview) {
	auto& meta = result.meta;
	if (!meta.warp || (!meta.bend && !meta.distort_x && !meta.distort_y)) return true;
	float w = float(result.width), h = float(result.height);
	TransformGeometry geometry;
	geometry.corners = {PointF{0, 0}, {w, 0}, {w, h}, {0, h}};
	InitTransformGrid(geometry, 12, 8);
	if (geometry.grid.empty()) return false;
	float bend = meta.bend / 100.f;
	for (auto& p : geometry.grid) {
		float x = 2 * p.x / w - 1, y = 2 * p.y / h - 1;
		if (meta.vertical) std::swap(x, y);
		float curve = 1 - x * x;
		constexpr float pi = std::numbers::pi_v<float>;
		switch (meta.warp) {
		case 1: {
			float arc = x * bend * 1.1f;
			float radius = 1.f - .45f * bend * y;
			y = y * std::cos(arc) - bend * curve;
			x = radius * (bend == 0 ? x : std::sin(arc) / std::sin(bend * 1.1f));
			break;
		}
		case 2: y -= bend * curve; break;
		case 3: y *= 1 + .8f * bend * curve; break;
		case 4: y += bend * .65f * std::sin(x * pi); break;
		case 5: y += bend * .5f * std::sin(x * pi * 2); break;
		case 6: y *= 1 - bend * .7f * std::sin(x * pi); break;
		case 7: y -= bend * x; break;
		case 8: {
			float angle = bend * 1.1f * std::exp(-1.4f * (x * x + y * y));
			float old_x = x;
			x = x * std::cos(angle) - y * std::sin(angle);
			y = y * std::cos(angle) + old_x * std::sin(angle);
			break;
		}
		}
		if (meta.vertical) std::swap(x, y);
		x *= 1.f + meta.distort_x * .0065f * std::tanh(y);
		y *= 1.f + meta.distort_y * .0065f * std::tanh(x);
		p = {(x + 1) * w * .5f, (y + 1) * h * .5f};
	}
	Layer source;
	source.width = result.width;
	source.height = result.height;
	source.rgba = std::move(result.rgba);
	auto transformed = RenderTransformed(source, geometry, ResampleMethod::Bicubic, preview);
	if (!transformed) return false;
	result.width = transformed->width;
	result.height = transformed->height;
	result.rgba = std::move(transformed->rgba);
	meta.origin_x -= transformed->bounds.x;
	meta.origin_y -= transformed->bounds.y;
	return true;
}

// Draw monochrome coverage at high resolution, then downsample before tinting.
// This keeps the chosen alpha, with no ClearType colour fringes on transparency.
std::optional<TextRenderResult> RenderType(TextMetadata meta, int preview = 0) {
	if (meta.text.empty() || meta.text.size() > max_text_bytes) return {};
	int ss = meta.antialias == 2 && meta.font_size < 256 ? 2 : 1;
	int em = meta.font_size * ss;
	auto font = [&](int size) {
		return wxFont(wxFontInfo(wxSize(0, std::max(1, size))).FaceName(to_wx(meta.font_family))
			.Bold(meta.bold).Italic(meta.italic).AntiAliased(meta.antialias != 0));
	};
	int font_height = meta.script ? em * 2 / 3 : em;
	wxFont normal = font(font_height);
	wxFont small_font = font(font_height * 3 / 4);
	wxBitmap probe(8, 8, 24);
	wxMemoryDC dc(probe);
	dc.SetFont(normal);
	int height = std::max(1, dc.GetCharHeight());
	int tracking = int(std::lround(meta.tracking * em / 1000.));
	int line_step = meta.leading ? meta.leading * ss : std::max(height, em) + meta.line_gap * ss;
	int limit = meta.box_width * ss;
	int pad = std::max(4 * ss, em / 3);
	int hanging = std::max(0, -meta.indent_first - meta.indent_left) * ss;
	int length = limit + hanging, offset = 0, cross = height;
	std::vector<Line> lines;
	agi::BreakIterator chars;
	wxString text = to_wx(meta.text);
	text.Replace("\r", "");
	text.Replace("\t", "    ");
	if (meta.all_caps) text.MakeUpper();
	for (auto const& paragraph : wxSplit(text, '\n', '\0')) {
		std::vector<Glyph> glyphs;
		if (!meta.vertical && !meta.small_caps && !tracking && !limit && meta.align < 3) {
			// Give the native shaper complete runs for ligatures and complex scripts.
			if (paragraph.size() > 32767) return {};
			glyphs.push_back({paragraph, dc.GetTextExtent(paragraph).x});
		}
		else {
			auto utf8 = from_wx(paragraph);
			chars.set_text(utf8);
			for (; !chars.done(); chars.next()) {
				auto cluster = chars.current();
				Glyph g;
				g.text = to_wx(cluster);
				g.can_break = agi::unicode::is_whitespace(cluster) || g.text == "-" || g.text[0].GetValue() >= 0x2e80;
				if (meta.small_caps && g.text.Upper() != g.text) {
					g.text.MakeUpper();
					g.small_caps = true;
					dc.SetFont(small_font);
				}
				g.width = dc.GetTextExtent(g.text).x;
				if (g.small_caps) dc.SetFont(normal);
				glyphs.push_back(std::move(g));
			}
		}
		offset += ss * meta.space_before;
		size_t begin = 0;
		do {
			Line line;
			line.offset = offset;
			line.indent = hanging + (meta.indent_left + (begin ? 0 : meta.indent_first)) * ss;
			int available = limit + hanging - line.indent - meta.indent_right * ss;
			int break_width = 0, cursor = 0;
			size_t end = begin, last_break = begin;
			for (; end < glyphs.size(); ++end) {
				auto const& glyph = glyphs[end];
				int advance = meta.vertical ? height : glyph.width;
				int next = std::max(line.length, cursor + advance);
				if (limit && next > available && end > begin) {
					if (last_break != begin) { end = last_break; line.length = break_width; }
					break;
				}
				if (next > 16384 * ss) return {};
				line.length = next;
				cursor += std::max(1, tracking + advance);
				if (glyph.can_break) { last_break = end + 1; break_width = next; }
			}
			line.last = end == glyphs.size();
			for (size_t i = begin; i < end; ++i) {
				if (meta.vertical) cross = std::max(cross, glyphs[i].width);
				line.glyphs.push_back(std::move(glyphs[i]));
			}
			length = std::max(length, line.indent + line.length + meta.indent_right * ss);
			lines.push_back(std::move(line));
			begin = end;
			offset += line_step;
			if (offset - line_step > 16384 * ss) return {};
		} while (begin < glyphs.size());
		offset += ss * meta.space_after;
	}
	if (lines.empty()) return {};
	int breadth = offset - line_step + cross;
	int w = (meta.vertical ? breadth : length) + 2 * pad;
	int h = (meta.vertical ? length : breadth) + 2 * pad;
	int out_w = std::max(1, int(std::lround(w * meta.width_scale / (100. * ss))));
	int out_h = std::max(1, int(std::lround(h * meta.height_scale / (100. * ss))));
	if (w > 32767 || h > 32767 || int64_t(w) * h > 32 * 1024 * 1024 ||
		out_w > 16384 || out_h > 16384 || int64_t(out_w) * out_h > 16 * 1024 * 1024) return {};
	if (preview && std::max(out_w, out_h) > preview) {
		double ratio = double(preview) / std::max(out_w, out_h);
		out_w = std::max(1, int(std::lround(out_w * ratio)));
		out_h = std::max(1, int(std::lround(out_h * ratio)));
	}
	wxBitmap mask(w, h, 24);
	if (!mask.IsOk()) return {};
	dc.SelectObject(mask);
	dc.SetBackground(*wxBLACK_BRUSH);
	dc.Clear();
	dc.SetFont(normal);
	dc.SetTextForeground(*wxWHITE);
	dc.SetBackgroundMode(wxBRUSHSTYLE_TRANSPARENT);
	dc.SetPen(wxPen(*wxWHITE, std::max(1, height / 18)));
	for (auto const& line : lines) {
		int free = length - line.indent - line.length - meta.indent_right * ss;
		bool justify = (meta.align == 6 || (meta.align >= 3 && !line.last)) && line.glyphs.size() > 1;
		int start = pad + line.indent + (justify ? 0 : free * Anchor(meta.align) / 2);
		int edge = pad + (meta.vertical ? breadth - line.offset - cross : line.offset);
		int advance = 0;
		for (size_t i = 0; i < line.glyphs.size(); ++i) {
			auto const& g = line.glyphs[i];
			int cursor = start + advance;
			if (justify) cursor += int(i * free / (line.glyphs.size() - 1));
			if (g.small_caps) dc.SetFont(small_font);
			if (meta.vertical) dc.DrawText(g.text, edge + (cross - g.width) / 2, cursor);
			else dc.DrawText(g.text, cursor, edge + (g.small_caps ? height / 5 : 0));
			if (g.small_caps) dc.SetFont(normal);
			advance += std::max(1, (meta.vertical ? height : g.width) + tracking);
		}
		auto rule = [&](int at) {
			int stop = start + line.length + (justify ? free : 0);
			if (meta.vertical) dc.DrawLine(at, start, at, stop);
			else dc.DrawLine(start, at, stop, at);
		};
		if (meta.underline) rule(edge + cross * 9 / 10);
		if (meta.strike) rule(edge + cross / 2);
	}
	dc.SelectObject(wxNullBitmap);
	wxImage image = mask.ConvertToImage();
	if (!image.IsOk()) return {};
	if (w != out_w || h != out_h) image.Rescale(out_w, out_h, meta.antialias ? wxIMAGE_QUALITY_HIGH : wxIMAGE_QUALITY_NEAREST);
	if (!image.IsOk()) return {};
	int baseline = meta.baseline_shift + (meta.script > 0 ? meta.font_size / 3 : meta.script < 0 ? -meta.font_size / 4 : 0);
	int origin = pad + hanging + (limit ? 0 : Anchor(meta.align) * (length - hanging) / 2);
	meta.origin_x = ((meta.vertical ? pad : origin) * meta.width_scale) / (100 * ss) - (meta.vertical ? baseline : 0);
	meta.origin_y = ((meta.vertical ? origin : pad) * meta.height_scale) / (100 * ss) + (meta.vertical ? 0 : baseline);
	TextRenderResult result{std::move(meta), out_w, out_h, {}};
	result.rgba.resize(size_t(out_w) * out_h * 4);
	auto color = result.meta.color;
	auto *rgb = image.GetData();
	for (size_t i = 0; i < result.rgba.size() / 4; ++i) {
		int coverage = (rgb[3*i] + rgb[3*i+1] + rgb[3*i+2] + 1) / 3;
		if (result.meta.antialias == 0) coverage = coverage >= 128 ? 255 : 0;
		int alpha = (coverage * color.a + 127) / 255;
		if (!alpha) continue;
		result.rgba[i*4] = color.r;
		result.rgba[i*4+1] = color.g;
		result.rgba[i*4+2] = color.b;
		result.rgba[i*4+3] = static_cast<uint8_t>(alpha);
	}
	if (!WarpType(result, preview)) return {};
	if (result.meta.rotation || result.meta.mirrored) {
		CanvasRotation rotation(result.width, result.height, result.meta.rotation * std::numbers::pi / 18000, true);
		auto geometry = rotation.Geometry({0, 0, result.width, result.height});
		if (result.meta.mirrored) {
			std::swap(geometry.corners[0], geometry.corners[1]);
			std::swap(geometry.corners[2], geometry.corners[3]);
			result.meta.origin_x = result.width - result.meta.origin_x;
		}
		auto point = rotation.Map(result.meta.origin_x, result.meta.origin_y);
		Layer source;
		source.width = result.width;
		source.height = result.height;
		source.rgba = std::move(result.rgba);
		auto pixels = RenderTransformed(source, geometry, ResampleMethod::Bicubic, preview);
		if (!pixels) return {};
		result.meta.origin_x = int(std::lround(point.x)) - pixels->bounds.x;
		result.meta.origin_y = int(std::lround(point.y)) - pixels->bounds.y;
		result.width = pixels->width;
		result.height = pixels->height;
		result.rgba = std::move(pixels->rgba);
	}
	if (!preview) result.meta.raster_checksum = RasterChecksum(result.width, result.height, result.rgba);
	return result;
}

wxArrayString const& Fonts() {
	static auto const fonts = [] {
		auto list = wxFontEnumerator::GetFacenames();
		list.Sort();
		return list;
	}();
	return fonts;
}

wxArrayString AntialiasChoices() {
	wxArrayString items;
	items.Add(_("None"));
	items.Add(_("Sharp"));
	items.Add(_("Smooth"));
	return items;
}

EditorChoice *FontChoice(wxWindow *parent, std::string const& family, int width) {
	auto const& fonts = Fonts();
	auto *choice = new EditorChoice(parent, fonts, parent->FromDIP(wxSize(width, 21)));
	choice->SetToolTip(_("Font Family"));
	choice->SetPopupMinWidth(parent->FromDIP(235));
	int index = fonts.Index(to_wx(family), false);
	if (index == wxNOT_FOUND) index = fonts.Index(wxString::FromUTF8("微软雅黑"));
	if (index != wxNOT_FOUND) choice->SetSelection(index);
	return choice;
}

void AddAlignment(wxWindow *parent, wxBoxSizer *row, int align, bool full, std::function<void(int)> select) {
	std::array<wxString, 7> labels = {_("Left Align Text"), _("Center Text"), _("Right Align Text"),
		_("Justify Last Left"), _("Justify Last Centered"), _("Justify Last Right"), _("Justify All")};
	std::vector<EditorButton *> buttons;
	int count = full ? 7 : 3;
	for (int i = 0; i < count; ++i) {
		if (i == 3) row->AddSpacer(parent->FromDIP(12));
		int left = 3 + Anchor(i) * 3;
		auto svg = wxString::Format(R"(<path d="M3 4h18M%d 9h%dM3 14h18M%d 19h%d" fill="none" stroke="#ddd" stroke-width="2"/>)",
			i < 3 ? left : 3, i < 3 ? 12 : 18, left, i == 6 ? 18 : 12);
		auto *button = IconButton(parent, MakeSvgIcon(svg.utf8_str(), parent->FromDIP(16)), labels[i], wxSize(23, 21));
		button->SetSelected(align == i);
		buttons.push_back(button);
		row->Add(button, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, parent->FromDIP(2));
	}
	for (int i = 0; i < count; ++i) {
		buttons[i]->Bind(wxEVT_BUTTON, [buttons, select, i](wxCommandEvent&) {
			for (size_t j = 0; j < buttons.size(); ++j) buttons[j]->SetSelected(i == int(j));
			select(i);
		});
	}
}

wxString RenderError() {
	return _("Text exceeds the render bounds or the warp overlaps itself. Reduce the size or distortion.");
}

class TypeDialog final : public wxDialog {
	TextMetadata meta;
	bool editing;
	wxTextCtrl *input = nullptr;
	wxPanel *preview = nullptr;
	wxBitmap bitmap;
	wxTimer delay{this};
	wxString error;
	std::array<EditorButton *, 3> tabs{};
	std::array<wxPanel *, 3> pages{};
	std::vector<std::pair<EditorNumber *, int *>> fields;

	void Schedule() { delay.StartOnce(80); }

	void InsertCharacter(wxWindow *button) {
		EditorMenu menu;
		std::vector<wxString> values;
		auto group = [&](wxString const& name, std::u32string_view characters) {
			auto *items = new EditorMenu;
			for (auto code : characters) {
				wxString glyph{wxUniChar(static_cast<unsigned int>(code))};
				values.push_back(glyph);
				items->Append(int(values.size()), wxString::Format("%s    U+%04X", glyph, unsigned(code)));
			}
			menu.AppendSubMenu(items, name);
		};
		group(_("Punctuation"), U"‘’“”‹›«»…–—‐·•※");
		group(_("CJK Punctuation"), U"，。！？、：；「」『』《》【】〜");
		group(_("Symbols"), U"©®™§¶†‡°℃℉★☆♥♪♫✓");
		group(_("Arrows"), U"←↑→↓↔↕↖↗↘↙⇐⇒⇔");
		group(_("Math Symbols"), U"±×÷−≈≠≤≥∞√∑∫π‰");
		group(_("Currency Symbols"), U"¥€£¢₩₹₽฿");
		int choice = button->GetPopupMenuSelectionFromUser(menu, wxPoint(0, button->GetSize().y));
		if (choice <= 0 || choice > int(values.size())) return;
		input->SetFocus();
		input->WriteText(values[choice - 1]);
	}

	void Read() {
		for (auto const& [field, value] : fields) *value = field->GetValue();
		if (editing) meta.text = from_wx(input->GetValue());
	}

	void UpdatePreview() {
		Read();
		auto sample = meta;
		if (sample.text.empty()) sample.text = from_wx(_("Sample Text"));
		int limit = std::max(32, preview->GetClientSize().x - FromDIP(16));
		auto pixels = RenderType(std::move(sample), limit);
		bitmap = wxBitmap();
		error.clear();
		if (pixels) {
			wxImage image = RGBAToWxImage(pixels->rgba, pixels->width, pixels->height);
			int h = std::max(16, preview->GetClientSize().y - FromDIP(16));
			if (image.GetHeight() > h)
				image.Rescale(std::max(1, image.GetWidth() * h / image.GetHeight()), h, wxIMAGE_QUALITY_HIGH);
			bitmap = wxBitmap(image);
		}
		else error = RenderError();
		preview->Refresh(false);
	}

	void Paint(wxPaintEvent&) {
		wxAutoBufferedPaintDC dc(preview);
		auto size = preview->GetClientSize();
		if (!error.empty()) {
			ClearPanel(dc, kToolActiveBg);
			dc.SetTextForeground(kTextPrimary);
			dc.DrawLabel(error, wxRect(size), wxALIGN_CENTER);
			return;
		}
		bool dark = meta.color.r * 299 + meta.color.g * 587 + meta.color.b * 114 < 128000;
		ClearPanel(dc, dark ? wxColour(208, 208, 208) : kToolActiveBg);
		int tile = FromDIP(8);
		dc.SetBrush(wxBrush(dark ? wxColour(234, 234, 234) : kPanelHeaderBg));
		for (int y = 0; y < size.y; y += tile)
			for (int x = (y / tile % 2) * tile; x < size.x; x += tile * 2)
				dc.DrawRectangle(x, y, tile, tile);
		if (bitmap.IsOk()) dc.DrawBitmap(bitmap, (size.x - bitmap.GetWidth()) / 2, (size.y - bitmap.GetHeight()) / 2, true);
	}

	void Select(int page) {
		if (!editing) SetTitle(tabs[page]->GetLabel());
		for (int i = 0; i < 3; ++i) {
			tabs[i]->SetSelected(page == i);
			pages[i]->Show(page == i);
		}
		Layout();
	}

	EditorNumber *Number(wxWindow *panel, wxSizer *row, wxString const& label, int& value, int low, int high, wxString unit = " px") {
		auto *title = new wxStaticText(panel, wxID_ANY, label);
		title->SetForegroundColour(kTextMuted);
		auto *field = new EditorNumber(panel, low, high, value, wxSize(73, 21), unit);
		fields.emplace_back(field, &value);
		field->Bind(wxEVT_SPINCTRL, [this](wxSpinEvent&) { Schedule(); });
		field->Bind(wxEVT_TEXT, [this](wxCommandEvent& e) { Schedule(); e.Skip(); });
		row->Add(title, 0, wxALIGN_CENTER_VERTICAL);
		row->Add(field, 0, wxALIGN_CENTER_VERTICAL);
		return field;
	}

	void Character(wxPanel *panel, wxBoxSizer *page) {
		auto *row = new wxBoxSizer(wxHORIZONTAL);
		auto *font = FontChoice(panel, meta.font_family, 185);
		font->Bind(wxEVT_COMBOBOX, [this, font](wxCommandEvent&) {
			meta.font_family = from_wx(font->GetString(font->GetSelection()));
			Schedule();
		});
		row->Add(font, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));
		auto *aa = new EditorChoice(panel, AntialiasChoices(), FromDIP(wxSize(82, 21)));
		aa->SetSelection(meta.antialias);
		aa->SetToolTip(_("Anti-aliasing"));
		aa->Bind(wxEVT_COMBOBOX, [this, aa](wxCommandEvent&) { meta.antialias = aa->GetSelection(); Schedule(); });
		row->Add(aa, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));
		auto *color = new EditorButton(panel, wxID_ANY, {}, ButtonStyle::Swatch, wxSize(47, 21));
		color->SetBackgroundColour(ToWx(meta.color));
		color->SetToolTip(_("Text Color"));
		color->Bind(wxEVT_BUTTON, [this, color](wxCommandEvent&) {
			if (auto chosen = ShowPsColorPicker(this, _("Text Color"), meta.color)) {
				meta.color = *chosen;
				color->SetBackgroundColour(ToWx(*chosen));
				color->Refresh(false);
				Schedule();
			}
		});
		row->Add(color, 0, wxALIGN_CENTER_VERTICAL);
		page->Add(row, 0, wxEXPAND | wxBOTTOM, FromDIP(9));
		auto *grid = new wxFlexGridSizer(6, FromDIP(6), FromDIP(9));
		for (int i : {0, 2, 4}) grid->AddGrowableCol(i);
		Number(panel, grid, _("Font Size"), meta.font_size, 1, 2048);
		Number(panel, grid, _("Leading"), meta.leading, 0, 4096)->SetToolTip(_("0 uses automatic leading"));
		Number(panel, grid, _("Tracking"), meta.tracking, -1000, 5000, {})->SetToolTip(_("Spacing in thousandths of an em"));
		Number(panel, grid, _("Horizontal Scale"), meta.width_scale, 1, 1000, "%");
		Number(panel, grid, _("Vertical Scale"), meta.height_scale, 1, 1000, "%");
		Number(panel, grid, _("Baseline Shift"), meta.baseline_shift, -4096, 4096);
		page->Add(grid, 0, wxEXPAND | wxBOTTOM, FromDIP(10));
		auto *styles = new wxBoxSizer(wxHORIZONTAL);
		std::array<wxString, 8> symbols = {"B", "I", "TT", wxString::FromUTF8("Tᴛ"), wxString::FromUTF8("T²"),
			wxString::FromUTF8("T₂"), "U", "S"};
		std::array<wxString, 8> names = {_("Faux Bold"), _("Faux Italic"), _("All Caps"), _("Small Caps"),
			_("Superscript"), _("Subscript"), _("Underline"), _("Strikethrough")};
		std::array<EditorButton *, 8> buttons{};
		for (int i = 0; i < 8; ++i) {
			auto *button = new EditorButton(panel, wxID_ANY, symbols[i], ButtonStyle::Flat, wxSize(28, 22));
			button->SetName(names[i]);
			button->SetToolTip(names[i]);
			auto face = EditorFont(panel, 13);
			if (i == 0) face.MakeBold();
			if (i == 1) face.MakeItalic();
			if (i == 6) face.MakeUnderlined();
			if (i == 7) face.MakeStrikethrough();
			button->SetFont(face);
			styles->Add(button, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(2));
			buttons[i] = button;
		}
		auto sync = [this, buttons] {
			bool active[] = {meta.bold, meta.italic, meta.all_caps, meta.small_caps, meta.script == 1, meta.script == -1,
				meta.underline, meta.strike};
			for (int i = 0; i < 8; ++i) buttons[i]->SetSelected(active[i]);
		};
		sync();
		for (int i = 0; i < 8; ++i) {
			buttons[i]->Bind(wxEVT_BUTTON, [this, i, sync](wxCommandEvent&) {
				switch (i) {
				case 0: meta.bold = !meta.bold; break;
				case 1: meta.italic = !meta.italic; break;
				case 2: meta.all_caps = !meta.all_caps; meta.small_caps = false; break;
				case 3: meta.small_caps = !meta.small_caps; meta.all_caps = false; break;
				case 4: meta.script = meta.script == 1 ? 0 : 1; break;
				case 5: meta.script = meta.script == -1 ? 0 : -1; break;
				case 6: meta.underline = !meta.underline; break;
				case 7: meta.strike = !meta.strike; break;
				}
				sync();
				Schedule();
			});
		}
		styles->AddStretchSpacer();
		auto *vert = new EditorCheck(panel, wxID_ANY, _("Vertical"));
		vert->SetValue(meta.vertical);
		vert->Bind(wxEVT_CHECKBOX, [this, vert](wxCommandEvent&) { meta.vertical = vert->GetValue(); Schedule(); });
		styles->Add(vert, 0, wxALIGN_CENTER_VERTICAL);
		page->Add(styles, 0, wxEXPAND);
	}

	void Paragraph(wxPanel *panel, wxBoxSizer *page) {
		auto *alignment = new wxBoxSizer(wxHORIZONTAL);
		AddAlignment(panel, alignment, meta.align, true, [this](int align) { meta.align = align; Schedule(); });
		page->Add(alignment, 0, wxBOTTOM, FromDIP(8));
		auto *grid = new wxFlexGridSizer(6, FromDIP(7), FromDIP(9));
		for (int i : {0, 2, 4}) grid->AddGrowableCol(i);
		Number(panel, grid, _("Left Indent"), meta.indent_left, 0, 4096);
		Number(panel, grid, _("Right Indent"), meta.indent_right, 0, 4096);
		Number(panel, grid, _("First Line Indent"), meta.indent_first, -4096, 4096);
		Number(panel, grid, _("Space Before"), meta.space_before, 0, 4096);
		Number(panel, grid, _("Space After"), meta.space_after, 0, 4096);
		Number(panel, grid, _("Line Gap:"), meta.line_gap, 0, 4096);
		Number(panel, grid, _("Line Length"), meta.box_width, 0, 16384)->SetToolTip(_("0 uses point text"));
		page->Add(grid, 0, wxEXPAND);
	}

	void Warp(wxPanel *panel, wxBoxSizer *page) {
		wxArrayString modes;
		for (auto const& s : {_("None"), _("Arc"), _("Arch"), _("Bulge"), _("Flag"), _("Wave"), _("Fish"), _("Rise"), _("Twist")})
			modes.Add(s);
		auto *style = new EditorChoice(panel, modes, FromDIP(wxSize(170, 21)));
		style->SetSelection(meta.warp);
		page->Add(style, 0, wxBOTTOM, FromDIP(8));
		auto *grid = new wxFlexGridSizer(3, FromDIP(7), FromDIP(9));
		grid->AddGrowableCol(2);
		auto adjust = [&](wxString const& label, int& value) {
			auto *field = Number(panel, grid, label, value, -100, 100, "%");
			auto *slider = new EditorSlider(panel, value, -100, 100);
			grid->Add(slider, 1, wxEXPAND);
			slider->Bind(wxEVT_SLIDER, [this, slider, field](wxCommandEvent&) { field->SetValue(slider->GetValue()); Schedule(); });
			field->Bind(wxEVT_SPINCTRL, [this, slider, field](wxSpinEvent&) { slider->SetValue(field->GetValue()); Schedule(); });
			return std::pair{field, slider};
		};
		auto bend = adjust(_("Bend"), meta.bend);
		adjust(_("Horizontal Distortion"), meta.distort_x);
		adjust(_("Vertical Distortion"), meta.distort_y);
		style->Bind(wxEVT_COMBOBOX, [this, style, bend](wxCommandEvent&) {
			Read();
			meta.warp = style->GetSelection();
			if (meta.warp && !meta.bend && !meta.distort_x && !meta.distort_y) {
				bend.first->SetValue(30);
				bend.second->SetValue(30);
			}
			Schedule();
		});
		page->Add(grid, 1, wxEXPAND);
	}

public:
	TypeDialog(wxWindow *parent, TextMetadata initial, TypePanel tab, bool edit)
	: wxDialog(parent, wxID_ANY, initial.vertical ? _("Vertical Type Tool") : _("Horizontal Type Tool"),
		wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER)
	, meta(std::move(initial)), editing(edit) {
		SetFont(EditorFont(parent, 11));
		SetBackgroundColour(kPanelBodyBg);
		SetForegroundColour(kTextPrimary);
		ApplyDarkTitleBar(this, kPanelBodyBg);
		auto *root = new wxBoxSizer(wxVERTICAL);
		auto *header = new wxBoxSizer(wxHORIZONTAL);
		wxString names[] = {_("Character"), _("Paragraph"), _("Warp Text")};
		for (int i = 0; i < 3; ++i) {
			tabs[i] = new EditorButton(this, wxID_ANY, names[i], ButtonStyle::Flat, wxSize(-1, 24));
			tabs[i]->Bind(wxEVT_BUTTON, [this, i](wxCommandEvent&) { Select(i); });
			header->Add(tabs[i], 0, wxRIGHT, FromDIP(2));
		}
		root->Add(header, 0, wxEXPAND | wxALL, FromDIP(8));
		wxSize min_page = FromDIP(wxSize(508, 128));
		for (int i = 0; i < 3; ++i) {
			auto *panel = pages[i] = new wxPanel(this);
			panel->SetFont(GetFont());
			panel->SetBackgroundColour(kPanelBodyBg);
			auto *page = new wxBoxSizer(wxVERTICAL);
			if (!i) Character(panel, page);
			else if (i == 1) Paragraph(panel, page);
			else Warp(panel, page);
			panel->SetSizer(page);
			min_page.IncTo(page->GetMinSize());
			root->Add(panel, 0, wxEXPAND | wxLEFT | wxRIGHT, FromDIP(12));
		}
		for (auto *panel : pages) panel->SetMinSize(min_page);
		if (editing) {
			input = new wxTextCtrl(this, wxID_ANY, to_wx(meta.text), wxDefaultPosition,
				FromDIP(wxSize(-1, 85)), wxTE_MULTILINE | wxBORDER_NONE);
			input->SetMargins(FromDIP(6), FromDIP(5));
			input->SetFont(EditorFont(this, 15));
			input->SetBackgroundColour(kInputBg);
			input->SetForegroundColour(kTextPrimary);
			input->Bind(wxEVT_TEXT, [this](wxCommandEvent&) { Schedule(); });
			root->Add(input, 1, wxEXPAND | wxALL, FromDIP(10));
		}
		preview = new wxPanel(this, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(-1, 110)));
		preview->SetBackgroundStyle(wxBG_STYLE_PAINT);
		preview->Bind(wxEVT_PAINT, &TypeDialog::Paint, this);
		preview->Bind(wxEVT_SIZE, [this](wxSizeEvent& e) { Schedule(); e.Skip(); });
		root->Add(preview, 1, wxEXPAND | wxLEFT | wxRIGHT, FromDIP(10));
		auto *footer = new wxBoxSizer(wxHORIZONTAL);
		if (editing) {
			auto *insert = new EditorButton(this, wxID_ANY, _("Insert Special Character"), ButtonStyle::Outline);
			insert->Bind(wxEVT_BUTTON, [this, insert](wxCommandEvent&) { InsertCharacter(insert); });
			footer->Add(insert, 0, wxALIGN_CENTER_VERTICAL);
		}
		auto *ok = new EditorButton(this, wxID_OK, _("OK"), ButtonStyle::Primary, wxSize(76, 25));
		auto *cancel = new EditorButton(this, wxID_CANCEL, _("Cancel"), ButtonStyle::Outline, wxSize(76, 25));
		ok->SetToolTip(_("Apply Type") + " (Ctrl+Enter)");
		ok->SetDefault();
		footer->AddStretchSpacer();
		footer->Add(ok, 0, wxRIGHT, FromDIP(8));
		footer->Add(cancel);
		root->Add(footer, 0, wxEXPAND | wxALL, FromDIP(10));
		Bind(wxEVT_TIMER, [this](wxTimerEvent&) { UpdatePreview(); }, delay.GetId());
		Bind(wxEVT_CHAR_HOOK, [this](wxKeyEvent& e) {
			if (e.CmdDown() && (e.GetKeyCode() == WXK_RETURN || e.GetKeyCode() == WXK_NUMPAD_ENTER)) EndModal(wxID_OK);
			else e.Skip();
		});
		SetSizer(root);
		Select(int(tab));
		root->SetSizeHints(this);
		CentreOnParent();
		if (input) { input->SetFocus(); input->SelectAll(); }
		Schedule();
	}

	std::optional<TextRenderResult> Run() {
		while (ShowModal() == wxID_OK) {
			Read();
			if (!editing) return TextRenderResult{meta, 0, 0, {}};
			if (meta.text.empty()) return {};
			if (auto rendered = RenderType(meta)) return rendered;
			wxMessageBox(RenderError(), _("Type"), wxOK | wxICON_WARNING, GetParent());
		}
		return {};
	}
};

bool Editable(Layer const *layer) {
	return layer && layer->text_meta.active && !layer->IsLockedForPaint() && !layer->lock_transparent;
}

bool Matches(Layer const& layer) {
	auto expected = layer.text_meta.raster_checksum;
	if (expected) return expected == RasterChecksum(layer.width, layer.height, layer.rgba);
	auto original = RenderType(layer.text_meta);
	return original && original->width == layer.width && original->height == layer.height && original->rgba == layer.rgba;
}

std::string LayerTitle(TextMetadata const& meta) {
	agi::BreakIterator chars;
	chars.set_text(meta.text);
	std::string title;
	for (int n = 0; !chars.done() && n < 24; chars.next(), ++n) {
		auto glyph = chars.current();
		if (glyph == "\n" || glyph == "\r\n") break;
		title += glyph;
	}
	return title.empty() ? from_wx(_("Type")) : title;
}

TextMetadata Defaults(TextMetadata meta) {
	meta.active = false;
	meta.text.clear();
	meta.raster_checksum = 0;
	meta.origin_x = meta.origin_y = 0;
	meta.rotation = 0;
	meta.mirrored = false;
	return meta;
}

void ApplyType(Layer& layer, TextRenderResult result) {
	int dx = layer.lock_position ? 0 : layer.text_meta.origin_x - result.meta.origin_x;
	int dy = layer.lock_position ? 0 : layer.text_meta.origin_y - result.meta.origin_y;
	if (layer.has_mask && (dx || dy || layer.width != result.width || layer.height != result.height)) {
		std::vector<uint8_t> mask(size_t(result.width) * result.height, 255);
		int left = std::max(0, -dx), right = std::min(result.width, layer.width - dx);
		if (right > left) {
			for (int y = std::max(0, -dy); y < std::min(result.height, layer.height - dy); ++y) {
				std::memcpy(&mask[size_t(y) * result.width + left],
					&layer.mask[size_t(y + dy) * layer.width + left + dx], right - left);
			}
		}
		layer.mask = std::move(mask);
	}
	if (layer.name == LayerTitle(layer.text_meta)) layer.name = LayerTitle(result.meta);
	layer.x += dx;
	layer.y += dy;
	layer.width = result.width;
	layer.height = result.height;
	layer.rgba = std::move(result.rgba);
	layer.text_meta = std::move(result.meta);
}

void Replace(Document& doc, int index, TextRenderResult result, char const *action) {
	auto& layer = doc.layers[index];
	doc.active_layer = index;
	doc.editing_mask = false;
	if (layer.text_meta == result.meta && layer.rgba == result.rgba) return;
	ApplyType(layer, std::move(result));
	doc.PushHistory(action);
}

bool UpdateType(wxWindow *parent, Document& doc, int index, TypePanel tab, char const *action) {
	auto const& layer = doc.layers[index];
	if (!Editable(&layer)) return false;
	bool copy = !Matches(layer);
	if (copy && wxMessageBox(_("This layer has pixel edits. Create an editable copy from its original text?"),
		_("Type"), wxYES_NO | wxICON_QUESTION, parent) != wxYES) return false;
	auto rendered = TypeDialog(parent, layer.text_meta, tab, true).Run();
	if (!rendered) return false;
	if (copy) {
		int x = layer.x + layer.text_meta.origin_x - rendered->meta.origin_x;
		int y = layer.y + layer.text_meta.origin_y - rendered->meta.origin_y;
		auto name = LayerTitle(rendered->meta);
		doc.active_layer = index;
		doc.AddImageLayer(name, rendered->width, rendered->height, std::move(rendered->rgba), x, y, false, std::move(rendered->meta));
	}
	else Replace(doc, index, std::move(*rendered), action);
	return true;
}

} // namespace

std::optional<TextRenderResult> ShowTextEditorDialog(wxWindow *parent, TextMetadata initial) {
	initial.active = true;
	return TypeDialog(parent, std::move(initial), TypePanel::Character, true).Run();
}

bool ShowTypeSettings(wxWindow *parent, Document& doc, TypePanel panel, TextMetadata& defaults) {
	if (Editable(doc.ActiveLayer()) && !doc.editing_mask) {
		char const *actions[] = {"Character", "Paragraph", "Warp Text"};
		if (!UpdateType(parent, doc, doc.active_layer, panel, actions[int(panel)])) return false;
		defaults = Defaults(doc.ActiveLayer()->text_meta);
	}
	else {
		auto result = TypeDialog(parent, defaults, panel, false).Run();
		if (!result) return false;
		defaults = Defaults(std::move(result->meta));
	}
	return true;
}

bool PlaceType(wxWindow *parent, Document& doc, ToolOptionsState& opts, PointF point, RectI box, bool force_new) {
	if (!force_new && box.Empty()) {
		for (int i = int(doc.layers.size()) - 1; i >= 0; --i) {
			auto const& layer = doc.layers[i];
			if (!Editable(&layer) || !doc.IsLayerVisibleInHierarchy(i)) continue;
			if (point.x < layer.x || point.y < layer.y || point.x >= layer.x + layer.width || point.y >= layer.y + layer.height) continue;
			if (!UpdateType(parent, doc, i, TypePanel::Character, "Edit Type")) return false;
			opts.text_defaults = Defaults(doc.ActiveLayer()->text_meta);
			opts.fg = opts.text_defaults.color;
			return true;
		}
	}
	auto meta = opts.text_defaults;
	meta.vertical = opts.active_tool == ToolId::TypeVertical;
	meta.color = opts.fg;
	if (!box.Empty()) meta.box_width = std::clamp(meta.vertical ? box.h : box.w, 1, 16384);
	auto result = ShowTextEditorDialog(parent, std::move(meta));
	if (!result) return false;
	opts.text_defaults = Defaults(result->meta);
	if (!box.Empty()) opts.text_defaults.box_width = 0;
	opts.fg = result->meta.color;
	auto title = LayerTitle(result->meta);
	int x = (box.Empty() ? int(point.x) : box.x) - result->meta.origin_x;
	int y = (box.Empty() ? int(point.y) : box.y) - result->meta.origin_y;
	doc.AddImageLayer(title, result->width, result->height, std::move(result->rgba), x, y, false, std::move(result->meta));
	return true;
}

namespace {

enum TypeCommandId {
	EditText = EditTypeCommand, CharacterPanel, ParagraphPanel, WarpPanel,
	Horizontal, Vertical, ToPoint, ToParagraph, ToUpper, ToLower,
	FauxBold, FauxItalic, AllCaps, SmallCaps, Superscript, Subscript, Underline, Strike,
	NoAntialias, SharpAntialias, SmoothAntialias, ResetCharacter, ResetParagraph, Rasterize,
	FindType, ReplaceFonts, SelectType, TypePath
};

// Inspect pixels once when opening the modal dialog. A layer can still carry
// source text after painting or transforming the raster in another tool.
std::vector<int> EditableTypeLayers(Document const& doc) {
	std::vector<int> rows;
	std::unordered_set<int> locked_groups;
	for (int i = int(doc.layers.size()) - 1; i >= 0; --i) {
		auto const& layer = doc.layers[i];
		if (layer.lock_all || layer.lock_pixels || layer.lock_transparent || layer.lock_position ||
			locked_groups.count(layer.parent_group_id)) {
			if (layer.is_group) locked_groups.insert(layer.id);
			continue;
		}
		if (Editable(&layer) && Matches(layer)) rows.push_back(i);
	}
	return rows;
}

class ReplaceTypeDialog final : public wxDialog {
	Document& doc;
	std::vector<int> rows;
	PreviewRefreshFn refresh;
	wxCheckListBox *layers;
	wxTextCtrl *query = nullptr, *replacement = nullptr, *context = nullptr;
	EditorCheck *match_case = nullptr;
	EditorChoice *source = nullptr, *destination = nullptr;
	EditorButton *replace = nullptr;
	wxStaticText *status;

	using Changes = std::vector<std::pair<size_t, TextRenderResult>>;
	struct Match {
		size_t row, start, end;
	};
	std::optional<Match> found;

	wxString LayerName(size_t row) const {
		auto const& layer = doc.layers[rows[row]];
		return to_wx(layer.name) + wxString::FromUTF8("  ·  ") + to_wx(layer.text_meta.font_family);
	}

	void ResetSearch(wxString const& message = {}) {
		status->SetLabelText(message);
		found.reset();
		if (context) {
			context->Clear();
			replace->Disable();
		}
	}

	void ShowMatch(Match hit) {
		found = hit;
		layers->SetSelection(int(hit.row));
		layers->EnsureVisible(int(hit.row));
		auto const& text = doc.layers[rows[hit.row]].text_meta.text;
		auto before = to_wx(text.substr(0, hit.start)).size();
		auto length = to_wx(text.substr(hit.start, hit.end - hit.start)).size();
		auto value = to_wx(text);
		value.Replace("\r", " ");
		value.Replace("\n", " ");
		context->ChangeValue(value);
		context->SetSelection(long(before), long(before + length));
		context->ShowPosition(long(before));
		status->SetLabelText({});
		replace->Enable();
	}

	// ICU literal matching supports full Unicode case folding. UText keeps
	// match offsets in the original UTF-8, including folds of unequal length.
	void Search(bool replace_all, size_t first = 0, size_t offset = 0) {
		if (query->IsEmpty()) {
			query->SetFocus();
			return;
		}
		UErrorCode error = U_ZERO_ERROR;
		uint32_t flags = UREGEX_LITERAL;
		if (!match_case->GetValue()) flags |= UREGEX_CASE_INSENSITIVE;
		icu::RegexMatcher matcher(icu::UnicodeString::fromUTF8(from_wx(query->GetValue())), flags, error);
		Changes changes;
		auto insert = from_wx(replacement->GetValue());
		bool matched = false;
		for (size_t row = first; row < rows.size() && U_SUCCESS(error); ++row) {
			if (!layers->IsChecked(unsigned(row))) continue;
			auto const& meta = doc.layers[rows[row]].text_meta;
			auto const& text = meta.text;
			agi::UTextPtr input(utext_openUTF8(nullptr, text.data(), text.size(), &error));
			if (U_FAILURE(error)) break;
			matcher.reset(input.get());
			std::string updated;
			size_t previous = 0;
			for (bool match = matcher.find(row == first ? offset : 0, error); match; match = matcher.find(error)) {
				size_t start = matcher.start64(error), end = matcher.end64(error);
				if (U_FAILURE(error)) break;
				if (!replace_all) {
					ShowMatch({row, start, end});
					return;
				}
				if (updated.size() + start - previous + insert.size() > max_text_bytes) {
					wxMessageBox(RenderError(), GetTitle(), wxOK | wxICON_WARNING, this);
					return;
				}
				updated.append(text, previous, start - previous);
				updated += insert;
				previous = end;
				matched = true;
			}
			if (!previous) continue;
			updated.append(text, previous);
			auto changed = meta;
			changed.text = std::move(updated);
			if (!Stage(changes, row, std::move(changed))) return;
		}
		if (U_FAILURE(error)) {
			wxMessageBox(_("The text search failed."), GetTitle(), wxOK | wxICON_WARNING, this);
			return;
		}
		if (!matched) {
			ResetSearch(first || offset ? _("Search complete.") : _("No matching text found."));
			return;
		}
		Commit(changes, "Find and Replace Text");
	}

	// Finish rendering every affected layer before committing a single undo step.
	bool Stage(Changes& changes, size_t row, TextMetadata meta) {
		if (meta == doc.layers[rows[row]].text_meta) return true;
		if (meta.text.empty()) {
			wxMessageBox(_("The replacement would leave a type layer empty.") + "\n" + LayerName(row),
				GetTitle(), wxOK | wxICON_WARNING, this);
			return false;
		}
		auto result = RenderType(std::move(meta));
		if (!result) {
			wxMessageBox(RenderError() + "\n" + LayerName(row), GetTitle(), wxOK | wxICON_WARNING, this);
			return false;
		}
		changes.emplace_back(row, std::move(*result));
		return true;
	}

	void Commit(Changes& changes, char const *action) {
		for (auto& [row, result] : changes) {
			ApplyType(doc.layers[rows[row]], std::move(result));
			layers->SetString(unsigned(row), LayerName(row));
			layers->Check(unsigned(row));
		}
		if (!changes.empty()) {
			doc.PushHistory(action);
			refresh();
		}
		ResetSearch(wxString::Format(_("Updated type layers: %d"), int(changes.size())));
	}

	void ReplaceOne() {
		if (!found) return;
		auto hit = *found;
		auto meta = doc.layers[rows[hit.row]].text_meta;
		auto insert = from_wx(replacement->GetValue());
		meta.text.replace(hit.start, hit.end - hit.start, insert);
		Changes changes;
		if (!Stage(changes, hit.row, std::move(meta))) return;
		Commit(changes, "Find and Replace Text");
		Search(false, hit.row, hit.start + insert.size());
	}

	void ChangeFonts() {
		if (source->GetSelection() == wxNOT_FOUND || destination->GetSelection() == wxNOT_FOUND) return;
		auto old_font = source->GetString(source->GetSelection());
		auto new_font = from_wx(destination->GetString(destination->GetSelection()));
		Changes changes;
		for (size_t row = 0; row < rows.size(); ++row) {
			if (!layers->IsChecked(unsigned(row))) continue;
			auto meta = doc.layers[rows[row]].text_meta;
			if (!to_wx(meta.font_family).IsSameAs(old_font, false)) continue;
			meta.font_family = new_font;
			if (!Stage(changes, row, std::move(meta))) return;
		}
		Commit(changes, "Replace Fonts");
		if (!changes.empty()) EndModal(wxID_OK);
	}

public:
	ReplaceTypeDialog(wxWindow *parent, Document& document, std::vector<int> indices, bool fonts, PreviewRefreshFn update)
	: wxDialog(parent, wxID_ANY, fonts ? _("Replace Fonts") : _("Find and Replace Text"),
		wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER)
	, doc(document), rows(std::move(indices)), refresh(std::move(update)) {
		SetFont(EditorFont(parent, 11));
		SetBackgroundColour(kPanelBodyBg);
		SetForegroundColour(kTextPrimary);
		ApplyDarkTitleBar(this, kPanelBodyBg);
		auto *root = new wxBoxSizer(wxVERTICAL);
		auto *grid = new wxFlexGridSizer(2, FromDIP(8), FromDIP(10));
		grid->AddGrowableCol(1);
		auto field = [&](wxString const& label, wxWindow *control) {
			grid->Add(new wxStaticText(this, wxID_ANY, label), 0, wxALIGN_CENTER_VERTICAL);
			control->SetName(label);
			grid->Add(control, 1, wxEXPAND);
		};
		auto text = [&](long style = 0) {
			auto *ctrl = new wxTextCtrl(this, wxID_ANY, {}, wxDefaultPosition, FromDIP(wxSize(310, 24)), wxBORDER_NONE | style);
			ctrl->SetBackgroundColour(kInputBg);
			ctrl->SetForegroundColour(kTextPrimary);
			ctrl->SetMargins(FromDIP(5), FromDIP(3));
			return ctrl;
		};
		if (fonts) {
			wxArrayString used;
			for (int index : rows) {
				auto name = to_wx(doc.layers[index].text_meta.font_family);
				if (used.Index(name, false) == wxNOT_FOUND) used.Add(name);
			}
			used.Sort();
			source = new EditorChoice(this, used, FromDIP(wxSize(310, 23)));
			auto const *active = doc.ActiveLayer();
			auto family = active ? active->text_meta.font_family : from_wx(used[0]);
			int selected = used.Index(to_wx(family), false);
			if (selected != wxNOT_FOUND) source->SetSelection(selected);
			destination = FontChoice(this, family, 310);
			field(_("Font in Document"), source);
			field(_("Replace With"), destination);
		}
		else {
			field(_("Find What"), query = text());
			field(_("Replace With"), replacement = text());
			field(_("Match"), context = text(wxTE_READONLY | wxTE_NOHIDESEL));
			match_case = new EditorCheck(this, wxID_ANY, _("Match Case"));
			grid->AddSpacer(0);
			grid->Add(match_case);
			query->Bind(wxEVT_TEXT, [this](wxCommandEvent&) { ResetSearch(); });
			match_case->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) { ResetSearch(); });
		}
		root->Add(grid, 0, wxEXPAND | wxALL, FromDIP(12));
		layers = new wxCheckListBox(this, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(400, 112)));
		layers->SetBackgroundColour(kInputBg);
		layers->SetForegroundColour(kTextPrimary);
		for (size_t i = 0; i < rows.size(); ++i) layers->Append(LayerName(i));
		auto scope = [this](bool current) {
			for (size_t i = 0; i < rows.size(); ++i) {
				layers->Check(unsigned(i), !current || rows[i] == doc.active_layer);
				if (current && rows[i] == doc.active_layer) layers->SetSelection(int(i));
			}
			ResetSearch();
		};
		auto *heading = new wxBoxSizer(wxHORIZONTAL);
		heading->Add(new wxStaticText(this, wxID_ANY, _("Editable Type Layers")), 0, wxALIGN_CENTER_VERTICAL);
		heading->AddStretchSpacer();
		auto *current = new EditorButton(this, wxID_ANY, _("Current Layer"), ButtonStyle::Flat);
		current->Enable(std::find(rows.begin(), rows.end(), doc.active_layer) != rows.end());
		current->Bind(wxEVT_BUTTON, [scope](wxCommandEvent&) { scope(true); });
		heading->Add(current);
		auto *select = new EditorButton(this, wxID_ANY, _("Select All"), ButtonStyle::Flat);
		select->Bind(wxEVT_BUTTON, [scope](wxCommandEvent&) { scope(false); });
		heading->Add(select);
		root->Add(heading, 0, wxEXPAND | wxLEFT | wxRIGHT, FromDIP(12));
		layers->Bind(wxEVT_CHECKLISTBOX, [this](wxCommandEvent&) { ResetSearch(); });
		layers->Bind(wxEVT_LISTBOX, [this](wxCommandEvent& event) {
			if (found && int(found->row) != event.GetSelection()) ResetSearch();
		});
		root->Add(layers, 1, wxEXPAND | wxLEFT | wxRIGHT, FromDIP(12));
		status = new wxStaticText(this, wxID_ANY, {}, wxDefaultPosition, FromDIP(wxSize(-1, 18)), wxST_NO_AUTORESIZE);
		root->Add(status, 0, wxEXPAND | wxALL, FromDIP(12));
		auto *footer = new wxBoxSizer(wxHORIZONTAL);
		footer->AddStretchSpacer();
		if (!fonts) {
			auto *next = new EditorButton(this, wxID_ANY, _("Find Next"), ButtonStyle::Primary);
			next->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
				if (found) Search(false, found->row, found->end);
				else Search(false);
			});
			next->SetDefault();
			footer->Add(next, 0, wxRIGHT, FromDIP(8));
			replace = new EditorButton(this, wxID_ANY, _("Replace"), ButtonStyle::Outline);
			replace->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { ReplaceOne(); });
			footer->Add(replace, 0, wxRIGHT, FromDIP(8));
		}
		auto *all = new EditorButton(this, wxID_ANY, _("Replace All"), fonts ? ButtonStyle::Primary : ButtonStyle::Outline);
		all->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
			if (source) ChangeFonts();
			else Search(true);
		});
		footer->Add(all, 0, wxRIGHT, FromDIP(8));
		footer->Add(new EditorButton(this, wxID_CANCEL, _("Close"), ButtonStyle::Outline));
		root->Add(footer, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(12));
		scope(false);
		SetSizerAndFit(root);
		CentreOnParent();
		if (query) query->SetFocus();
	}
};

// Run the normal selection tracer on a temporary document. Its mask is
// independent of the user's selection, including the saved reselect channel.
bool LoadTypeOutline(wxWindow *parent, Document& doc, Layer const& layer, bool make_path) {
	Document outline;
	outline.width = doc.width;
	outline.height = doc.height;
	outline.selection.width = doc.width;
	outline.selection.height = doc.height;
	outline.previewing_filter = true;
	LoadLayerSelection(outline, layer, false, SelectionOp::Replace);
	if (!outline.selection.active) {
		wxMessageBox(_("The type layer has no visible pixels on the canvas."), _("Type"), wxOK | wxICON_INFORMATION, parent);
		return false;
	}
	if (!make_path) {
		if (doc.selection.alpha == outline.selection.alpha && doc.selection.active) return false;
		doc.selection.alpha = std::move(outline.selection.alpha);
		doc.selection.active = true;
		doc.PushHistory("Load Selection");
		return true;
	}
	outline.paths = doc.paths;
	MakeWorkPathFromSelection(parent, outline);
	if (outline.paths.size() == doc.paths.size()) return false;
	doc.paths = std::move(outline.paths);
	doc.active_path = outline.active_path;
	doc.PushHistory("Make Work Path");
	return true;
}

} // namespace

void AppendTypeCommands(wxMenu& menu, Document const *doc) {
	auto const *layer = doc ? doc->ActiveLayer() : nullptr;
	bool active = Editable(layer) && !doc->editing_mask;
	bool any = doc && !doc->editing_mask && std::any_of(doc->layers.begin(), doc->layers.end(), [](Layer const& item) {
		return Editable(&item) && !item.lock_position;
	});
	TextMetadata empty;
	auto const& meta = active ? layer->text_meta : empty;
	menu.AppendSeparator();
	menu.Append(EditText, _("Edit Text..."))->Enable(active);
	menu.Append(CharacterPanel, _("Character..."))->Enable(active);
	menu.Append(ParagraphPanel, _("Paragraph..."))->Enable(active);
	menu.Append(WarpPanel, _("Warp Text..."))->Enable(active);
	menu.Append(FindType, _("Find and Replace Text..."))->Enable(any);
	menu.Append(ReplaceFonts, _("Replace Fonts..."))->Enable(any);
	menu.AppendSeparator();
	auto check = [](wxMenu *owner, int id, wxString const& name, bool checked) {
		owner->AppendCheckItem(id, name)->Check(checked);
	};
	auto *orientation = new wxMenu;
	check(orientation, Horizontal, _("Horizontal"), !meta.vertical);
	check(orientation, Vertical, _("Vertical"), meta.vertical);
	menu.AppendSubMenu(orientation, _("Orientation"))->Enable(active);
	auto *style = new wxMenu;
	check(style, FauxBold, _("Faux Bold"), meta.bold);
	check(style, FauxItalic, _("Faux Italic"), meta.italic);
	check(style, AllCaps, _("All Caps"), meta.all_caps);
	check(style, SmallCaps, _("Small Caps"), meta.small_caps);
	check(style, Superscript, _("Superscript"), meta.script > 0);
	check(style, Subscript, _("Subscript"), meta.script < 0);
	check(style, Underline, _("Underline"), meta.underline);
	check(style, Strike, _("Strikethrough"), meta.strike);
	style->AppendSeparator();
	style->Append(ToUpper, _("Convert to Uppercase"));
	style->Append(ToLower, _("Convert to Lowercase"));
	menu.AppendSubMenu(style, _("Character Style"))->Enable(active);
	auto *aa = new wxMenu;
	auto choices = AntialiasChoices();
	for (int i = 0; i < 3; ++i) check(aa, NoAntialias + i, choices[i], meta.antialias == i);
	menu.AppendSubMenu(aa, _("Anti-aliasing"))->Enable(active);
	if (meta.box_width) menu.Append(ToPoint, _("Convert to Point Text"))->Enable(active);
	else menu.Append(ToParagraph, _("Convert to Paragraph Text"))->Enable(active);
	menu.Append(SelectType, _("Load Type as Selection"))->Enable(active);
	menu.Append(TypePath, _("Create Work Path from Type..."))->Enable(active);
	menu.AppendSeparator();
	menu.Append(ResetCharacter, _("Reset Character"))->Enable(active);
	menu.Append(ResetParagraph, _("Reset Paragraph"))->Enable(active);
	menu.Append(Rasterize, _("Rasterize Type"))->Enable(active);
}

bool HandleTypeCommand(int id, wxWindow *parent, Document& doc, PreviewRefreshFn const& refresh) {
	if (id < EditText || id > TypePath) return false;
	if (doc.editing_mask) return true;
	if (id == FindType || id == ReplaceFonts) {
		auto rows = EditableTypeLayers(doc);
		if (rows.empty()) wxMessageBox(_("No editable type layers found."), _("Type"), wxOK | wxICON_INFORMATION, parent);
		else ReplaceTypeDialog(parent, doc, std::move(rows), id == ReplaceFonts, refresh).ShowModal();
		return true;
	}
	auto *layer = doc.ActiveLayer();
	if (!Editable(layer)) return true;
	if (id <= WarpPanel) {
		auto panel = id == WarpPanel ? TypePanel::Warp : id == ParagraphPanel ? TypePanel::Paragraph : TypePanel::Character;
		if (UpdateType(parent, doc, doc.active_layer, panel, "Edit Type")) refresh();
		return true;
	}
	if (id == Rasterize) {
		layer->text_meta = {};
		doc.PushHistory("Rasterize Type");
		refresh();
		return true;
	}
	if (!Matches(*layer)) {
		wxMessageBox(_("Use Edit Text to recover the original type on a new layer."), _("Type"), wxOK | wxICON_INFORMATION, parent);
		return true;
	}
	if (id == SelectType || id == TypePath) {
		if (LoadTypeOutline(parent, doc, *layer, id == TypePath)) refresh();
		return true;
	}
	auto meta = layer->text_meta;
	switch (id) {
	case Horizontal: case Vertical: meta.vertical = id == Vertical; break;
	case ToPoint: meta.box_width = 0; break;
	case ToParagraph: meta.box_width = std::min(16384, meta.vertical ? layer->height : layer->width); break;
	case ToUpper: case ToLower:
		meta.all_caps = meta.small_caps = false;
		meta.text = from_wx(id == ToUpper ? to_wx(meta.text).Upper() : to_wx(meta.text).Lower());
		break;
	case FauxBold: meta.bold = !meta.bold; break;
	case FauxItalic: meta.italic = !meta.italic; break;
	case AllCaps: meta.all_caps = !meta.all_caps; meta.small_caps = false; break;
	case SmallCaps: meta.small_caps = !meta.small_caps; meta.all_caps = false; break;
	case Superscript: meta.script = meta.script == 1 ? 0 : 1; break;
	case Subscript: meta.script = meta.script == -1 ? 0 : -1; break;
	case Underline: meta.underline = !meta.underline; break;
	case Strike: meta.strike = !meta.strike; break;
	case NoAntialias: case SharpAntialias: case SmoothAntialias: meta.antialias = id - NoAntialias; break;
	case ResetCharacter:
		meta.bold = meta.italic = meta.underline = meta.strike = meta.all_caps = meta.small_caps = false;
		meta.tracking = meta.leading = meta.script = meta.baseline_shift = 0;
		meta.width_scale = meta.height_scale = 100;
		meta.antialias = TextMetadata{}.antialias;
		break;
	case ResetParagraph:
		meta.align = meta.line_gap = meta.indent_left = meta.indent_right = meta.indent_first = 0;
		meta.space_before = meta.space_after = 0;
		break;
	}
	if (auto result = RenderType(std::move(meta))) {
		Replace(doc, doc.active_layer, std::move(*result), "Edit Type");
		refresh();
	}
	else wxMessageBox(RenderError(), _("Type"), wxOK | wxICON_WARNING, parent);
	return true;
}

wxPanel *TypeOptionsBar(wxWindow *parent, ToolOptionsState *opts, std::function<void(TypePanel)> open,
	PreviewRefreshFn color_changed, std::function<Document *()> current, PreviewRefreshFn refresh) {
	auto *panel = new wxPanel(parent);
	panel->SetBackgroundColour(kOptionsBarBg);
	panel->SetForegroundColour(kTextPrimary);
	panel->SetFont(EditorFont(panel, 10));
	auto *row = new wxBoxSizer(wxHORIZONTAL);
	auto add = [&](wxWindow *window, int space = 5) {
		row->Add(window, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, panel->FromDIP(space));
	};
	auto selected = [current]() -> Layer * {
		auto *doc = current ? current() : nullptr;
		if (!doc || doc->editing_mask || !Editable(doc->ActiveLayer())) return nullptr;
		return doc->ActiveLayer();
	};
	auto *layer = selected();
	auto const& initial = layer ? layer->text_meta : opts->text_defaults;
	auto apply = [current, selected, refresh, opts, panel](auto change) {
		change(opts->text_defaults);
		auto *target = selected();
		if (!target || !Matches(*target)) return;
		auto meta = target->text_meta;
		change(meta);
		if (meta == target->text_meta) return;
		auto result = RenderType(std::move(meta));
		if (!result) {
			wxMessageBox(RenderError(), _("Type"), wxOK | wxICON_WARNING, panel);
			return;
		}
		auto& doc = *current();
		Replace(doc, doc.active_layer, std::move(*result), "Character");
		if (refresh) refresh();
	};
	auto *font = FontChoice(panel, initial.font_family, 146);
	font->Bind(wxEVT_COMBOBOX, [font, apply](wxCommandEvent&) {
		apply([font](TextMetadata& m) { m.font_family = from_wx(font->GetString(font->GetSelection())); });
	});
	add(font);
	wxArrayString styles;
	styles.Add(_("Regular"));
	styles.Add(_("Bold"));
	styles.Add(_("Italic"));
	styles.Add(_("Bold Italic"));
	auto *style = new EditorChoice(panel, styles, panel->FromDIP(wxSize(81, 21)));
	style->SetSelection(int(initial.bold) + 2 * int(initial.italic));
	style->Bind(wxEVT_COMBOBOX, [style, apply](wxCommandEvent&) {
		int value = style->GetSelection();
		apply([value](TextMetadata& m) { m.bold = value % 2; m.italic = value >= 2; });
	});
	add(style);
	auto *size = new EditorNumber(panel, 1, 2048, initial.font_size, wxSize(64, 21), " px");
	size->SetToolTip(_("Font Size"));
	size->Bind(wxEVT_SPINCTRL, [size, apply](wxSpinEvent&) {
		apply([size](TextMetadata& m) { m.font_size = size->GetValue(); });
	});
	add(size);
	auto *aa = new EditorChoice(panel, AntialiasChoices(), panel->FromDIP(wxSize(69, 21)));
	aa->SetSelection(initial.antialias);
	aa->SetToolTip(_("Anti-aliasing"));
	aa->Bind(wxEVT_COMBOBOX, [aa, apply](wxCommandEvent&) {
		apply([aa](TextMetadata& m) { m.antialias = aa->GetSelection(); });
	});
	add(aa, 9);
	AddAlignment(panel, row, initial.align, false, [apply](int align) {
		apply([align](TextMetadata& m) { m.align = align; });
	});
	auto *color = new EditorButton(panel, wxID_ANY, {}, ButtonStyle::Swatch, wxSize(32, 19));
	color->SetBackgroundColour(ToWx(layer ? initial.color : opts->fg));
	color->SetToolTip(_("Text Color"));
	color->Bind(wxEVT_BUTTON, [color, opts, apply, selected, color_changed](wxCommandEvent&) {
		auto *target = selected();
		if (auto chosen = ShowPsColorPicker(color, _("Text Color"), target ? target->text_meta.color : opts->fg)) {
			opts->fg = *chosen;
			color->SetBackgroundColour(ToWx(*chosen));
			color->Refresh(false);
			apply([chosen](TextMetadata& m) { m.color = *chosen; });
			if (color_changed) color_changed();
		}
	});
	add(color, 8);
	auto command = [&](wxString const& name, TypePanel tab, char const *svg) {
		auto *button = IconButton(panel, MakeSvgIcon(svg, panel->FromDIP(17)), name, wxSize(23, 21));
		button->Bind(wxEVT_BUTTON, [open, tab](wxCommandEvent&) { open(tab); });
		add(button, 1);
	};
	command(_("Warp Text"), TypePanel::Warp, R"(<path d="M5 8Q12 1 19 8M12 5v10M3 21Q12 13 21 21" stroke="#ddd" stroke-width="2" fill="none"/>)");
	command(_("Character"), TypePanel::Character, R"(<path d="M3 20L9 4l6 16M5 15h8M20 3v18" stroke="#ddd" stroke-width="2" fill="none"/>)");
	command(_("Paragraph"), TypePanel::Paragraph, R"(<path d="M12 20V4M17 20V4M12 4h8M12 4a5 5 0 1 0 0 10Z" stroke="#ddd" fill="#ddd" stroke-width="2"/>)");
	panel->SetSizer(row);
	return panel;
}

} // namespace image_editor::ui
