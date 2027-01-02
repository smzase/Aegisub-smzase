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

#include "image_editor_dialogs.h"
#include "image_editor_actions.h"
#include "image_editor_controls.h"
#include "image_editor_transform.h"
#include "image_editor_view.h"

#include <wx/display.h>
#include <wx/fileconf.h>
#include <wx/filename.h>
#include <wx/log.h>
#include <wx/mstream.h>
#include <wx/msgdlg.h>
#include <wx/scrolwin.h>
#include <wx/stdpaths.h>
#include <wx/wfstream.h>

#include "compat.h"

#include <algorithm>
#include <array>
#include <boost/scope_exit.hpp>
#include <cmath>
#include <cstring>
#include <numbers>

#include <wx/button.h>
#include <wx/dcbuffer.h>
#include <wx/dialog.h>
#include <wx/graphics.h>
#include <wx/intl.h>
#include <wx/panel.h>
#include <wx/sizer.h>
#include <wx/spinctrl.h>
#include <wx/stattext.h>
#include <wx/textctrl.h>

namespace image_editor::ui {

std::vector<uint8_t> WxImageToRGBA(wxImage const& img) {
	if (!img.IsOk()) return {};
	int w = img.GetWidth(), h = img.GetHeight();
	std::vector<uint8_t> out(static_cast<size_t>(w) * h * 4, 255);
	unsigned char const *rgb = img.GetData();
	unsigned char const *alpha = img.HasAlpha() ? img.GetAlpha() : nullptr;
	bool masked = img.HasMask();
	for (size_t i = 0; i < static_cast<size_t>(w) * h; ++i) {
		out[i * 4] = rgb[i * 3];
		out[i * 4 + 1] = rgb[i * 3 + 1];
		out[i * 4 + 2] = rgb[i * 3 + 2];
		if (masked && rgb[i * 3] == img.GetMaskRed() && rgb[i * 3 + 1] == img.GetMaskGreen() && rgb[i * 3 + 2] == img.GetMaskBlue())
			out[i * 4 + 3] = 0;
		else if (alpha) out[i * 4 + 3] = alpha[i];
	}
	return out;
}

wxImage RGBAToWxImage(std::vector<uint8_t> const& rgba, int w, int h) {
	if (w <= 0 || h <= 0 || rgba.size() != static_cast<size_t>(w) * h * 4) return {};
	wxImage img(w, h, false);
	img.InitAlpha();
	unsigned char *rgb = img.GetData();
	unsigned char *alpha = img.GetAlpha();
	for (size_t i = 0; i < static_cast<size_t>(w) * h; ++i) {
		rgb[i * 3] = rgba[i * 4];
		rgb[i * 3 + 1] = rgba[i * 4 + 1];
		rgb[i * 3 + 2] = rgba[i * 4 + 2];
		alpha[i] = rgba[i * 4 + 3];
	}
	return img;
}

namespace {

void ApplyDarkDialogTheme(wxWindow *win, wxColour const& bg = kPanelBodyBg) {
	win->SetFont(EditorFont(win, 11));
	win->SetBackgroundColour(bg);
	win->SetForegroundColour(kTextPrimary);
	ApplyDarkTitleBar(win, bg);
}

wxStaticText *DarkLabel(wxWindow *parent, wxString const& text, bool muted = false) {
	auto *lbl = new wxStaticText(parent, wxID_ANY, text);
	lbl->SetForegroundColour(muted ? kTextMuted : kTextPrimary);
	return lbl;
}

wxButton *PsButton(wxWindow *parent, wxWindowID id, wxString const& label, bool primary = false) {
	return new EditorButton(parent, id, label, primary ? ButtonStyle::Primary : ButtonStyle::Outline, wxSize(75, 25));
}

struct SliderRow {
	EditorSlider *slider = nullptr;
	EditorNumber *spin = nullptr;
	wxBoxSizer *sizer = nullptr;
};

SliderRow MakeSliderRow(wxWindow *parent, wxString const& label, int min_v, int max_v, int init_v,
	std::function<void(int)> on_change) {
	SliderRow row;
	row.sizer = new wxBoxSizer(wxHORIZONTAL);
	auto *lbl = DarkLabel(parent, label);
	lbl->SetMinSize(parent->FromDIP(wxSize(96, -1)));
	row.slider = new EditorSlider(parent, init_v, min_v, max_v);
	row.slider->SetMinSize(parent->FromDIP(wxSize(132, 22)));
	row.spin = new EditorNumber(parent, min_v, max_v, init_v, wxSize(68, 22));
	row.spin->SetBackgroundColour(kInputBg);
	row.spin->SetForegroundColour(kTextPrimary);
	row.sizer->Add(lbl, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 6);
	row.sizer->Add(row.slider, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, 6);
	row.sizer->Add(row.spin, 0, wxALIGN_CENTER_VERTICAL);

	row.slider->Bind(wxEVT_SLIDER, [row, on_change](wxCommandEvent&) {
		int v = row.slider->GetValue();
		row.spin->SetValue(v);
		if (on_change) on_change(v);
	});
	row.spin->Bind(wxEVT_SPINCTRL, [row, on_change](wxSpinEvent&) {
		int v = row.spin->GetValue();
		row.slider->SetValue(v);
		if (on_change) on_change(v);
	});
	return row;
}

// ============================================================================
// Photoshop Color Picker (2D S/B square + Hue rainbow bar + HSB/RGB/Hex)
// ============================================================================
class PsColorPickerDialog final : public wxDialog {
	RGBA orig_;
	float h_ = 0.f, s_ = 1.f, v_ = 1.f;
	RGBA cur_;
	bool updating_ = false;

	wxPanel *sb_panel_ = nullptr;
	wxPanel *hue_panel_ = nullptr;
	wxPanel *swatch_panel_ = nullptr;
	EditorNumber *sp_h_ = nullptr, *sp_s_ = nullptr, *sp_b_ = nullptr;
	EditorNumber *sp_r_ = nullptr, *sp_g_ = nullptr, *sp_bl_ = nullptr;
	wxTextCtrl *hex_ctrl_ = nullptr;
	wxBitmap sb_bmp_;
	wxBitmap hue_bmp_;

	void RebuildHueBitmap() {
		int w = FromDIP(24), h = FromDIP(256);
		wxImage img(w, h, false);
		unsigned char *d = img.GetData();
		for (int y = 0; y < h; ++y) {
			float hh = 1.f - static_cast<float>(y) / (h - 1);
			float r, g, b;
			HsvToRgb(hh, 1.f, 1.f, r, g, b);
			uint8_t rb = static_cast<uint8_t>(r * 255.f + 0.5f);
			uint8_t gb = static_cast<uint8_t>(g * 255.f + 0.5f);
			uint8_t bb = static_cast<uint8_t>(b * 255.f + 0.5f);
			for (int x = 0; x < w; ++x) {
				size_t o = (static_cast<size_t>(y) * w + x) * 3;
				d[o] = rb; d[o + 1] = gb; d[o + 2] = bb;
			}
		}
		hue_bmp_ = wxBitmap(img);
	}

	void RebuildSBBitmap() {
		int sz = FromDIP(256);
		wxImage img(sz, sz, false);
		unsigned char *d = img.GetData();
		for (int y = 0; y < sz; ++y) {
			float vv = 1.f - static_cast<float>(y) / (sz - 1);
			for (int x = 0; x < sz; ++x) {
				float ss = static_cast<float>(x) / (sz - 1);
				float r, g, b;
				HsvToRgb(h_, ss, vv, r, g, b);
				size_t o = (static_cast<size_t>(y) * sz + x) * 3;
				d[o] = static_cast<uint8_t>(r * 255.f + 0.5f);
				d[o + 1] = static_cast<uint8_t>(g * 255.f + 0.5f);
				d[o + 2] = static_cast<uint8_t>(b * 255.f + 0.5f);
			}
		}
		sb_bmp_ = wxBitmap(img);
	}

	void SyncFromHsv(bool rebuild_sb) {
		float r, g, b;
		HsvToRgb(h_, s_, v_, r, g, b);
		cur_ = {
			static_cast<uint8_t>(r * 255.f + 0.5f),
			static_cast<uint8_t>(g * 255.f + 0.5f),
			static_cast<uint8_t>(b * 255.f + 0.5f),
			255
		};
		if (rebuild_sb) RebuildSBBitmap();
		updating_ = true;
		sp_h_->SetValue(static_cast<int>(std::lround(h_ * 360.f)) % 360);
		sp_s_->SetValue(static_cast<int>(std::lround(s_ * 100.f)));
		sp_b_->SetValue(static_cast<int>(std::lround(v_ * 100.f)));
		sp_r_->SetValue(cur_.r);
		sp_g_->SetValue(cur_.g);
		sp_bl_->SetValue(cur_.b);
		hex_ctrl_->ChangeValue(wxString::Format("%02X%02X%02X", cur_.r, cur_.g, cur_.b));
		updating_ = false;
		sb_panel_->Refresh(false);
		hue_panel_->Refresh(false);
		swatch_panel_->Refresh(false);
	}

	void SyncFromRgb(RGBA c) {
		cur_ = c;
		RgbToHsv(c.r / 255.f, c.g / 255.f, c.b / 255.f, h_, s_, v_);
		RebuildSBBitmap();
		updating_ = true;
		sp_h_->SetValue(static_cast<int>(std::lround(h_ * 360.f)) % 360);
		sp_s_->SetValue(static_cast<int>(std::lround(s_ * 100.f)));
		sp_b_->SetValue(static_cast<int>(std::lround(v_ * 100.f)));
		sp_r_->SetValue(cur_.r);
		sp_g_->SetValue(cur_.g);
		sp_bl_->SetValue(cur_.b);
		hex_ctrl_->ChangeValue(wxString::Format("%02X%02X%02X", cur_.r, cur_.g, cur_.b));
		updating_ = false;
		sb_panel_->Refresh(false);
		hue_panel_->Refresh(false);
		swatch_panel_->Refresh(false);
	}

public:
	PsColorPickerDialog(wxWindow *parent, wxString const& title, RGBA initial)
	: wxDialog(parent, wxID_ANY, title, wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE)
	, orig_(initial), cur_(initial) {
		ApplyDarkDialogTheme(this, kPanelBodyBg);
		RgbToHsv(initial.r / 255.f, initial.g / 255.f, initial.b / 255.f, h_, s_, v_);
		RebuildHueBitmap();
		RebuildSBBitmap();

		auto *root = new wxBoxSizer(wxHORIZONTAL);

		// 256x256 S/B square
		sb_panel_ = new wxPanel(this, wxID_ANY, wxDefaultPosition, sb_bmp_.GetSize(), wxBORDER_NONE);
		sb_panel_->SetBackgroundStyle(wxBG_STYLE_PAINT);
		sb_panel_->Bind(wxEVT_PAINT, [this](wxPaintEvent&) {
			wxAutoBufferedPaintDC dc(sb_panel_);
			dc.DrawBitmap(sb_bmp_, 0, 0, false);
			int cx = static_cast<int>(std::lround(s_ * (sb_bmp_.GetWidth() - 1)));
			int cy = static_cast<int>(std::lround((1.f - v_) * (sb_bmp_.GetHeight() - 1)));
			dc.SetBrush(*wxTRANSPARENT_BRUSH);
			dc.SetPen(wxPen(*wxBLACK, 1));
			dc.DrawCircle(cx, cy, 6);
			dc.SetPen(wxPen(*wxWHITE, 1));
			dc.DrawCircle(cx, cy, 5);
		});
		auto pick_sb = [this](wxMouseEvent& ev) {
			if (!ev.LeftIsDown() && !ev.LeftDown()) return;
			s_ = std::clamp(static_cast<float>(ev.GetX()) / (sb_bmp_.GetWidth() - 1), 0.f, 1.f);
			v_ = std::clamp(1.f - static_cast<float>(ev.GetY()) / (sb_bmp_.GetHeight() - 1), 0.f, 1.f);
			SyncFromHsv(false);
		};
		sb_panel_->Bind(wxEVT_LEFT_DOWN, [this, pick_sb](wxMouseEvent& ev) { sb_panel_->CaptureMouse(); pick_sb(ev); });
		sb_panel_->Bind(wxEVT_MOTION, pick_sb);
		sb_panel_->Bind(wxEVT_LEFT_UP, [this](wxMouseEvent&) { if (sb_panel_->HasCapture()) sb_panel_->ReleaseMouse(); });

		// 24x256 Hue bar
		hue_panel_ = new wxPanel(this, wxID_ANY, wxDefaultPosition, hue_bmp_.GetSize(), wxBORDER_NONE);
		hue_panel_->SetBackgroundStyle(wxBG_STYLE_PAINT);
		hue_panel_->Bind(wxEVT_PAINT, [this](wxPaintEvent&) {
			wxAutoBufferedPaintDC dc(hue_panel_);
			dc.DrawBitmap(hue_bmp_, 0, 0, false);
			int cy = static_cast<int>(std::lround((1.f - h_) * (hue_bmp_.GetHeight() - 1)));
			dc.SetPen(wxPen(*wxWHITE, 2));
			dc.DrawLine(0, cy, hue_bmp_.GetWidth(), cy);
		});
		auto pick_hue = [this](wxMouseEvent& ev) {
			if (!ev.LeftIsDown() && !ev.LeftDown()) return;
			h_ = std::clamp(1.f - static_cast<float>(ev.GetY()) / (hue_bmp_.GetHeight() - 1), 0.f, 0.9999f);
			SyncFromHsv(true);
		};
		hue_panel_->Bind(wxEVT_LEFT_DOWN, [this, pick_hue](wxMouseEvent& ev) { hue_panel_->CaptureMouse(); pick_hue(ev); });
		hue_panel_->Bind(wxEVT_MOTION, pick_hue);
		hue_panel_->Bind(wxEVT_LEFT_UP, [this](wxMouseEvent&) { if (hue_panel_->HasCapture()) hue_panel_->ReleaseMouse(); });

		// Right column: New/Current swatch + HSB + RGB + Hex + OK/Cancel
		auto *right = new wxBoxSizer(wxVERTICAL);
		auto *top_row = new wxBoxSizer(wxHORIZONTAL);

		auto *swatch_col = new wxBoxSizer(wxVERTICAL);
		swatch_col->Add(DarkLabel(this, _("New Color"), true), 0, wxALIGN_CENTER_HORIZONTAL | wxBOTTOM, 2);
		swatch_panel_ = new wxPanel(this, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(68, 68)), wxBORDER_SIMPLE);
		swatch_panel_->SetBackgroundStyle(wxBG_STYLE_PAINT);
		swatch_panel_->Bind(wxEVT_PAINT, [this](wxPaintEvent&) {
			wxAutoBufferedPaintDC dc(swatch_panel_);
			wxSize sz = swatch_panel_->GetClientSize();
			dc.SetPen(*wxTRANSPARENT_PEN);
			dc.SetBrush(wxBrush(ToWx(cur_)));
			dc.DrawRectangle(0, 0, sz.x, sz.y / 2);
			dc.SetBrush(wxBrush(ToWx(orig_)));
			dc.DrawRectangle(0, sz.y / 2, sz.x, sz.y - sz.y / 2);
		});
		swatch_panel_->Bind(wxEVT_LEFT_DOWN, [this](wxMouseEvent& ev) {
			if (ev.GetY() >= swatch_panel_->GetClientSize().y / 2)
				SyncFromRgb(orig_);
		});
		swatch_col->Add(swatch_panel_, 0, wxALIGN_CENTER_HORIZONTAL);
		swatch_col->Add(DarkLabel(this, _("Current"), true), 0, wxALIGN_CENTER_HORIZONTAL | wxTOP, 2);

		auto *btn_col = new wxBoxSizer(wxVERTICAL);
		auto *ok_btn = PsButton(this, wxID_OK, _("OK"), true);
		auto *cancel_btn = PsButton(this, wxID_CANCEL, _("Cancel"));
		ok_btn->SetDefault();
		btn_col->Add(ok_btn, 0, wxEXPAND | wxBOTTOM, 6);
		btn_col->Add(cancel_btn, 0, wxEXPAND);

		top_row->Add(swatch_col, 0, wxRIGHT, 14);
		top_row->Add(btn_col, 1, wxALIGN_TOP);
		right->Add(top_row, 0, wxEXPAND | wxBOTTOM, 12);

		auto make_spin = [&](int mn, int mx, int v) {
			auto *sp = new EditorNumber(this, mn, mx, v, wxSize(64, 22));
			sp->SetBackgroundColour(kInputBg);
			sp->SetForegroundColour(kTextPrimary);
			return sp;
		};

		auto *grid = new wxFlexGridSizer(3, 4, 5, 6);
		sp_h_ = make_spin(0, 359, 0);
		sp_s_ = make_spin(0, 100, 0);
		sp_b_ = make_spin(0, 100, 0);
		sp_r_ = make_spin(0, 255, cur_.r);
		sp_g_ = make_spin(0, 255, cur_.g);
		sp_bl_ = make_spin(0, 255, cur_.b);

		grid->Add(DarkLabel(this, "H:"), 0, wxALIGN_CENTER_VERTICAL);
		grid->Add(sp_h_, 0, wxALIGN_CENTER_VERTICAL);
		grid->Add(DarkLabel(this, "R:"), 0, wxALIGN_CENTER_VERTICAL | wxLEFT, 8);
		grid->Add(sp_r_, 0, wxALIGN_CENTER_VERTICAL);

		grid->Add(DarkLabel(this, "S:"), 0, wxALIGN_CENTER_VERTICAL);
		grid->Add(sp_s_, 0, wxALIGN_CENTER_VERTICAL);
		grid->Add(DarkLabel(this, "G:"), 0, wxALIGN_CENTER_VERTICAL | wxLEFT, 8);
		grid->Add(sp_g_, 0, wxALIGN_CENTER_VERTICAL);

		grid->Add(DarkLabel(this, "B:"), 0, wxALIGN_CENTER_VERTICAL);
		grid->Add(sp_b_, 0, wxALIGN_CENTER_VERTICAL);
		grid->Add(DarkLabel(this, "B:"), 0, wxALIGN_CENTER_VERTICAL | wxLEFT, 8);
		grid->Add(sp_bl_, 0, wxALIGN_CENTER_VERTICAL);
		right->Add(grid, 0, wxBOTTOM, 10);

		auto *hex_row = new wxBoxSizer(wxHORIZONTAL);
		hex_row->Add(DarkLabel(this, "#"), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 6);
		hex_ctrl_ = new wxTextCtrl(this, wxID_ANY, "", wxDefaultPosition, FromDIP(wxSize(92, 22)), wxBORDER_NONE);
		hex_ctrl_->SetMargins(FromDIP(4), FromDIP(3));
		hex_ctrl_->SetBackgroundColour(kInputBg);
		hex_ctrl_->SetForegroundColour(kTextPrimary);
		hex_row->Add(hex_ctrl_, 0, wxALIGN_CENTER_VERTICAL);
		right->Add(hex_row, 0);

		auto on_hsv = [this](wxSpinEvent&) {
			if (updating_) return;
			h_ = sp_h_->GetValue() / 360.f;
			s_ = sp_s_->GetValue() / 100.f;
			v_ = sp_b_->GetValue() / 100.f;
			SyncFromHsv(true);
		};
		sp_h_->Bind(wxEVT_SPINCTRL, on_hsv);
		sp_s_->Bind(wxEVT_SPINCTRL, on_hsv);
		sp_b_->Bind(wxEVT_SPINCTRL, on_hsv);

		auto on_rgb = [this](wxSpinEvent&) {
			if (updating_) return;
			SyncFromRgb({
				static_cast<uint8_t>(sp_r_->GetValue()),
				static_cast<uint8_t>(sp_g_->GetValue()),
				static_cast<uint8_t>(sp_bl_->GetValue()),
				255
			});
		};
		sp_r_->Bind(wxEVT_SPINCTRL, on_rgb);
		sp_g_->Bind(wxEVT_SPINCTRL, on_rgb);
		sp_bl_->Bind(wxEVT_SPINCTRL, on_rgb);

		hex_ctrl_->Bind(wxEVT_TEXT, [this](wxCommandEvent&) {
			if (updating_) return;
			wxString s = hex_ctrl_->GetValue().Trim().Trim(false);
			if (s.StartsWith("#")) s = s.Mid(1);
			if (s.length() == 6) {
				unsigned long val = 0;
				if (s.ToULong(&val, 16)) {
					SyncFromRgb({
						static_cast<uint8_t>((val >> 16) & 0xFF),
						static_cast<uint8_t>((val >> 8) & 0xFF),
						static_cast<uint8_t>(val & 0xFF),
						255
					});
				}
			}
		});

		SyncFromHsv(false);

		root->Add(sb_panel_, 0, wxALL, 12);
		root->Add(hue_panel_, 0, wxTOP | wxBOTTOM | wxRIGHT, 12);
		root->Add(right, 1, wxTOP | wxBOTTOM | wxRIGHT | wxEXPAND, 12);
		SetSizerAndFit(root);
		CenterOnParent();
	}

	RGBA Result() const { return cur_; }
};

// ============================================================================
// Keep print sizes in their original units, including non-integral pixel sizes.
// Round to whole pixels only when creating a document or displaying pixels.
std::optional<double> ReadDimension(wxTextCtrl *field) {
	double value = 0;
	auto text = field->GetValue().Trim().Trim(false);
	if ((!text.ToDouble(&value) && !text.ToCDouble(&value)) || !std::isfinite(value)) return {};
	return value;
}

wxString FormatDimension(double value) {
	wxString text = wxString::Format("%.6f", value);
	while (text.EndsWith("0")) text.RemoveLast();
	if (text.EndsWith(".") || text.EndsWith(",")) text.RemoveLast();
	return text;
}

class PsNewDocumentDialog final : public wxDialog {
	enum Unit { Pixels, Inches, Centimeters, Millimeters, Points, Picas };
	enum Fill { Transparent, White, Black, Background, Custom };
	struct Preset {
		wxString title;
		double width, height;
		int dpi = 72;
		int units = Pixels;
		int resolution_units = 0;
		int fill = Transparent;
		RGBA color{};
		bool is_clipboard = false;
		bool default_photo = false;
	};
	using Presets = std::vector<Preset>;
	std::array<Presets, 8> categories;
	Presets history;
	std::array<wxString, 8> tabs = {wxGETTEXT_IN_CONTEXT("image_editor", "Recent"), _("Saved"),
		_("Photo"), _("Print"), _("Art & Illustration"), _("Web"), _("Mobile"), _("Film & Video")};
	std::array<wxRect, 8> tab_rects;
	int category = 0;
	int selected = -1;
	int hovered = -1;
	int units = Pixels;
	int resolution_units = 0;
	int scroll = 0;
	int fill_mode = Transparent;
	double aspect = 0;
	bool paste = false;
	RGBA background, custom_color;
	wxPanel *cards, *tab_bar;
	wxTextCtrl *name, *width, *height, *resolution;
	EditorChoice *size_unit, *dpi_unit, *fill;
	EditorButton *portrait, *landscape, *swatch, *remove;
	EditorCheck *constrain;
	wxStaticText *pixel_size;
	wxString initial_name, profile;

	static double Number(wxTextCtrl *field) {
		return std::max(0., ReadDimension(field).value_or(0));
	}
	static double Scale(int unit, int dpi) {
		return PixelsPerUnit(static_cast<RulerUnit>(unit), 1, dpi);
	}
	int Dpi() const {
		double dpi = Number(resolution) * (resolution_units ? 2.54 : 1.0);
		if (dpi < 0.99999 || dpi > 1200.00001) return 0;
		return static_cast<int>(std::lround(dpi));
	}
	static int ToPixels(double value, int unit, int dpi) {
		double result = value * Scale(unit, dpi);
		if (!std::isfinite(result) || result < 0.5 || result >= 8192.5) return 0;
		return static_cast<int>(std::lround(result));
	}
	int PixelCount(wxTextCtrl *field) const { return ToPixels(Number(field), units, Dpi()); }
	bool Validate() override {
		if (Dpi() && PixelCount(width) && PixelCount(height)) return true;
		wxMessageBox(_("Enter dimensions from 1 to 8192 pixels and a resolution from 1 to 1200 ppi."),
			GetTitle(), wxOK | wxICON_INFORMATION, this);
		auto *invalid = !Dpi() ? resolution : !PixelCount(width) ? width : height;
		invalid->SetFocus();
		invalid->SelectAll();
		return false;
	}

	static wxString Describe(Preset const& p) {
		if (p.units == Pixels)
			return wxString::Format(_("%d x %d px @ %d ppi"), int(p.width), int(p.height), p.dpi);
		wxString suffix[] = {"", _("in"), _("cm"), _("mm"), _("pt"), _("pc")};
		return wxString::Format(_("%s x %s %s @ %d ppi"), FormatDimension(p.width), FormatDimension(p.height), suffix[p.units], p.dpi);
	}
	Preset Capture(wxString const& title) const {
		Preset p{title, Number(width), Number(height), Dpi(), units, resolution_units, fill_mode};
		if (units == Pixels) {
			p.width = PixelCount(width);
			p.height = PixelCount(height);
		}
		if (fill_mode == Background) p.color = background;
		if (fill_mode == Custom) p.color = custom_color;
		return p;
	}
	void ReadPresets() {
		wxLogNull quiet;
		wxFileName file(profile);
		if (!file.FileExists() || file.GetSize() > 4 * 1024 * 1024) return;
		wxFileConfig config({}, {}, profile, {}, wxCONFIG_USE_LOCAL_FILE, wxConvUTF8);
		config.DisableAutoSave();
		config.SetExpandEnvVars(false);
		auto read = [&](wxString const& group, Presets& list) {
			int count = 0;
			config.Read(group + "Count", &count);
			for (int i = 0; i < count && i < 4096; ++i) {
				auto key = group + wxString::Format("%d/", i);
				Preset p{};
				wxString w, h, color;
				unsigned long rgba = 0;
				if (!config.Read(key + "Name", &p.title) || p.title.empty() ||
					!config.Read(key + "Width", &w) || !w.ToCDouble(&p.width) ||
					!config.Read(key + "Height", &h) || !h.ToCDouble(&p.height) ||
					!config.Read(key + "Dpi", &p.dpi) || p.dpi < 1 || p.dpi > 1200 ||
					!config.Read(key + "Units", &p.units) || p.units < Pixels || p.units > Picas ||
					!config.Read(key + "ResolutionUnits", &p.resolution_units) || p.resolution_units < 0 || p.resolution_units > 1 ||
					!config.Read(key + "Fill", &p.fill) || p.fill < Transparent || p.fill > Custom ||
					!config.Read(key + "Color", &color) || color.size() != 8 || !color.ToULong(&rgba, 16) ||
					!ToPixels(p.width, p.units, p.dpi) || !ToPixels(p.height, p.units, p.dpi)) continue;
				p.color = {uint8_t(rgba >> 24), uint8_t(rgba >> 16), uint8_t(rgba >> 8), uint8_t(rgba)};
				list.push_back(std::move(p));
			}
		};
		read("/Saved/", categories[1]);
		read("/Recent/", history);
	}
	bool WritePresets(Presets const& saved) const {
		wxLogNull quiet;
		wxFileName file(profile);
		if (!file.DirExists() && !file.Mkdir(0700, wxPATH_MKDIR_FULL)) return false;
		wxMemoryInputStream empty("", 0);
		wxFileConfig config(empty, wxConvUTF8);
		config.DisableAutoSave();
		auto write = [&](wxString const& group, Presets const& list) {
			config.Write(group + "Count", int(list.size()));
			int i = 0;
			for (auto const& p : list) {
				auto key = group + wxString::Format("%d/", i++);
				config.Write(key + "Name", p.title);
				config.Write(key + "Width", wxString::FromCDouble(p.width, 9));
				config.Write(key + "Height", wxString::FromCDouble(p.height, 9));
				config.Write(key + "Dpi", p.dpi);
				config.Write(key + "Units", p.units);
				config.Write(key + "ResolutionUnits", p.resolution_units);
				config.Write(key + "Fill", p.fill);
				config.Write(key + "Color", wxString::Format("%02X%02X%02X%02X", p.color.r, p.color.g, p.color.b, p.color.a));
			}
		};
		write("/Saved/", saved);
		write("/Recent/", history);
		wxTempFileOutputStream out(profile);
		return out.IsOk() && config.Save(out, wxConvUTF8) && out.Commit();
	}
	bool ChangeSaved(Presets&& updated) {
		if (updated.size() > 4096 || !WritePresets(updated)) {
			wxMessageBox(_("Could not save document presets."), GetTitle(), wxOK | wxICON_ERROR, this);
			return false;
		}
		categories[1] = std::move(updated);
		return true;
	}
	void SavePreset() {
		if (!Validate()) return;
		wxDialog dialog(this, wxID_ANY, _("Save Preset"));
		ApplyDarkDialogTheme(&dialog, kHomeHeaderBg);
		auto *root = new wxBoxSizer(wxVERTICAL);
		root->Add(DarkLabel(&dialog, _("Preset Name")), 0, wxALL, FromDIP(12));
		wxString title = category == 1 && selected >= 0 ? categories[1][selected].title : name->GetValue();
		auto *input = new wxTextCtrl(&dialog, wxID_ANY, title.Left(128), wxDefaultPosition, FromDIP(wxSize(264, 25)), wxBORDER_SIMPLE);
		input->SetBackgroundColour(kModalBg);
		input->SetForegroundColour(kTextPrimary);
		input->SetMaxLength(128);
		root->Add(input, 0, wxEXPAND | wxLEFT | wxRIGHT, FromDIP(12));
		auto *buttons = new wxBoxSizer(wxHORIZONTAL);
		buttons->AddStretchSpacer();
		auto *save = new EditorButton(&dialog, wxID_OK, _("Save Preset"), ButtonStyle::Primary, wxSize(-1, 25));
		save->SetDefault();
		auto update = [save, input] { save->Enable(!input->GetValue().Trim().Trim(false).empty()); };
		update();
		input->Bind(wxEVT_TEXT, [update](wxCommandEvent&) { update(); });
		buttons->Add(save, 0, wxRIGHT, FromDIP(8));
		buttons->Add(PsButton(&dialog, wxID_CANCEL, _("Cancel")));
		root->Add(buttons, 0, wxEXPAND | wxALL, FromDIP(12));
		dialog.SetSizerAndFit(root);
		dialog.CenterOnParent();
		input->SelectAll();
		input->SetFocus();
		if (dialog.ShowModal() != wxID_OK) return;
		title = input->GetValue().Trim().Trim(false);
		if (title.empty()) return;
		auto saved = categories[1];
		auto match = std::find_if(saved.begin(), saved.end(), [&](Preset const& p) { return !p.title.CmpNoCase(title); });
		if (match != saved.end()) {
			if (wxMessageBox(wxString::Format(_("Replace preset “%s”?"), match->title), GetTitle(),
				wxYES_NO | wxNO_DEFAULT | wxICON_QUESTION, this) != wxYES) return;
			saved.erase(match);
		}
		saved.insert(saved.begin(), Capture(title));
		if (!ChangeSaved(std::move(saved))) return;
		bool with_clipboard = paste;
		SetCategory(1);
		paste = with_clipboard;
	}
	void DeletePreset() {
		if (category != 1 || selected < 0) return;
		auto saved = categories[1];
		if (wxMessageBox(wxString::Format(_("Delete preset “%s”?"), saved[selected].title), GetTitle(),
			wxYES_NO | wxNO_DEFAULT | wxICON_QUESTION, this) != wxYES) return;
		saved.erase(saved.begin() + selected);
		if (ChangeSaved(std::move(saved))) SetCategory(1, std::min(selected, int(categories[1].size()) - 1));
	}
	void UpdateOrientation() {
		int w = PixelCount(width), h = PixelCount(height);
		pixel_size->SetLabel(w && h && Dpi() ? wxString::Format(_("%d x %d px @ %d ppi"), w, h, Dpi()) : wxString());
		bool vertical = Number(height) > Number(width);
		for (auto *button : {portrait, landscape}) {
			bool tall = button == portrait;
			wxString color = w && h && w != h && tall == vertical ? "#3895ff" : "#b0b0b0";
			wxString svg = wxString::Format(R"(<rect x="%d" y="%d" width="%d" height="%d" rx="1" fill="none" stroke="%s" stroke-width="1.6"/><circle cx="12" cy="9" r="2.3" fill="%s"/><path d="M7.6 18v-2.8a4.4 3.4 0 0 1 8.8 0V18z" fill="%s"/>)",
				tall ? 4 : 2, tall ? 2 : 4, tall ? 16 : 20, tall ? 20 : 16, color, color, color);
			button->SetBitmap(MakeSvgIcon(svg.utf8_str(), FromDIP(20)));
		}
	}
	void SetDimensions(double w, double h) {
		width->ChangeValue(FormatDimension(w));
		height->ChangeValue(FormatDimension(h));
		if (constrain->GetValue() && w > 0 && h > 0) aspect = w / h;
		UpdateOrientation();
	}
	void EditDimension(wxTextCtrl *edited) {
		if (constrain->GetValue() && aspect > 0 && Number(edited) > 0) {
			bool wide = edited == width;
			double value = wide ? Number(width) / aspect : Number(height) * aspect;
			if (units == Pixels) value = std::max(1.0, std::round(value));
			(wide ? height : width)->ChangeValue(FormatDimension(value));
		}
		UpdateOrientation();
	}
	void ChangeUnits() {
		int dpi = Dpi();
		if (!dpi || !Number(width) || !Number(height)) {
			size_unit->SetSelection(units);
			Validate();
			return;
		}
		int next = size_unit->GetSelection();
		if (next == units) return;
		double factor = Scale(units, dpi) / Scale(next, dpi);
		units = next;
		double w = Number(width) * factor, h = Number(height) * factor;
		if (units == Pixels) {
			w = std::round(w);
			h = std::round(h);
		}
		SetDimensions(w, h);
	}
	void ShowFill(int mode) {
		fill_mode = mode;
		fill->SetSelection(mode);
		wxColour colors[] = {kHomeHeaderBg, *wxWHITE, *wxBLACK, ToWx(background), ToWx(custom_color)};
		swatch->SetBackgroundColour(colors[mode]);
		swatch->SetBitmap(mode == Transparent ? MakeSvgIcon(R"(<rect width="24" height="24" fill="#e7e7e7"/><path fill="#adadad" d="M0 0h6v6H0zM12 0h6v6h-6zM6 6h6v6H6zM18 6h6v6h-6zM0 12h6v6H0zM12 12h6v6h-6zM6 18h6v6H6zM18 18h6v6h-6z"/>)", FromDIP(16)) : wxNullBitmap);
		swatch->Refresh(false);
	}
	void PickColor() {
		RGBA start = fill_mode == Custom || fill_mode == Transparent ? custom_color : FromWx(swatch->GetBackgroundColour());
		if (auto color = ShowPsColorPicker(this, _("Color Picker (Background Color)"), start)) {
			custom_color = *color;
			ShowFill(Custom);
		}
		else fill->SetSelection(fill_mode);
	}
	void SelectPreset(int index) {
		if (index < 0 || index >= int(categories[category].size())) return;
		selected = index;
		auto const& p = categories[category][index];
		paste = p.is_clipboard;
		size_unit->SetSelection(units = p.units);
		dpi_unit->SetSelection(resolution_units = p.resolution_units);
		resolution->ChangeValue(FormatDimension(p.dpi / (resolution_units ? 2.54 : 1.0)));
		SetDimensions(p.width, p.height);
		if (p.fill == Custom || (p.fill == Background && p.color != background)) {
			custom_color = p.color;
			ShowFill(Custom);
		}
		else ShowFill(p.fill);
		auto r = CardRect(index);
		if (r.y < FromDIP(35)) SetScroll(scroll + r.y - FromDIP(39));
		else if (r.GetBottom() >= cards->GetClientSize().y)
			SetScroll(scroll + r.GetBottom() - cards->GetClientSize().y + FromDIP(5));
		cards->Refresh(false);
	}
	void SetCategory(int index, int item = 0) {
		category = index;
		selected = -1;
		paste = false;
		remove->Show(index == 1 && !categories[1].empty());
		SetScroll(0);
		SelectPreset(item);
		tab_bar->Refresh(false);
	}
	int Columns() const {
		return std::clamp((cards->GetClientSize().x - FromDIP(30)) / FromDIP(123), 1, 4);
	}
	void SetScroll(int pos) {
		int cols = Columns();
		int rows = (int(categories[category].size()) + cols - 1) / cols;
		int total = FromDIP(39 + 140 * rows);
		int page = std::max(1, cards->GetClientSize().y);
		scroll = std::clamp(pos, 0, std::max(0, total - page));
		cards->SetScrollbar(wxVERTICAL, scroll, page, std::max(page, total));
		hovered = -1;
		cards->UnsetToolTip();
		cards->Refresh(false);
	}
	wxRect CardRect(int i) const {
		int pad = FromDIP(15);
		int cols = Columns();
		int step = (cards->GetClientSize().x - 2 * pad) / cols;
		int side = std::clamp(step - FromDIP(6), FromDIP(24), FromDIP(130));
		return wxRect(pad + (i % cols) * step + (step-side)/2, FromDIP(39 + 140 * (i / cols)) - scroll, side, side);
	}
	int CardAt(wxPoint pt) const {
		if (pt.y < FromDIP(35)) return -1;
		for (int i = 0; i < static_cast<int>(categories[category].size()); ++i)
			if (CardRect(i).Contains(pt)) return i;
		return -1;
	}
	void PaintCards(wxPaintEvent&) {
		wxAutoBufferedPaintDC dc(cards);
		ClearPanel(dc, kModalBg);
		auto const& list = categories[category];
		dc.SetTextForeground(kTextMuted);
		dc.SetFont(EditorFont(this, 10));
		auto title = category == 0 ? _("Your Recent Items (%zu)") : _("Presets (%zu)");
		dc.DrawText(wxString::Format(title, list.size()), FromDIP(20), FromDIP(14));
		if (list.empty()) {
			dc.DrawText(_("Save the current preset using the icon next to its name."), FromDIP(20), FromDIP(42));
			return;
		}
		dc.SetClippingRegion(0, FromDIP(35), cards->GetSize().x, cards->GetSize().y);
		for (int i = 0; i < static_cast<int>(list.size()); ++i) {
			auto const& p = list[i];
			wxRect r = CardRect(i);
			if (r.y >= cards->GetClientSize().y) break;
			if (r.GetBottom() < FromDIP(35)) continue;
			dc.SetBrush(wxBrush(i == hovered ? kModalCardBg : kModalBg));
			dc.SetPen(i == selected ? wxPen(kAccentBlue, FromDIP(2)) : *wxTRANSPARENT_PEN);
			dc.DrawRoundedRectangle(r, FromDIP(2));
			char const *path;
			if (p.is_clipboard)
				path = R"(<path d="M8 4H5V22H19V4H16M9 4h1a2 2 0 0 1 4 0h1v2H9z"/>)";
			else if (category == 2 || p.default_photo)
				path = R"(<rect x="1" y="4" width="22" height="16" rx="0.7"/><circle cx="19" cy="8" r="1.7"/><path d="M3 18l6.5-6.5 6.5 6.5m-2-4 2-2 5 6"/>)";
			else if (p.width < p.height)
				path = R"(<path d="M2 6h3M7 1v3m1 2h7l4 4v11H8zM15 6v4h4"/>)";
			else
				path = R"(<path d="M1 7h3M6 2v3m0 2h11l4 4v7H6zM17 7v4h4"/>)";
			std::string svg = R"(<g stroke="#b6b6b6" stroke-width="0.55" stroke-linejoin="round" fill="none">)";
			svg += path;
			svg += "</g>";
			int side = std::min(FromDIP(69), r.width / 2);
			dc.DrawBitmap(MakeSvgIcon(svg.c_str(), side), r.x + (r.width - side) / 2, r.y + r.height * 36 / 100 - side/2, true);
			dc.SetFont(EditorFont(this, 10));
			dc.SetTextForeground(kTextPrimary);
			wxRect caption(r.x, r.y + r.height * 65 / 100, r.width, FromDIP(15));
			dc.DrawLabel(wxControl::Ellipsize(p.title, dc, wxELLIPSIZE_MIDDLE, r.width-6), caption, wxALIGN_CENTER);
			dc.SetTextForeground(kTextMuted);
			dc.SetFont(EditorFont(this, 9));
			caption.y += FromDIP(14);
			wxString dim = Describe(p);
			dc.DrawLabel(wxControl::Ellipsize(dim, dc, wxELLIPSIZE_END, r.width-4), caption, wxALIGN_CENTER);
		}
	}

	void BuildGrid(wxBoxSizer *root, wxBoxSizer *body) {
		tab_bar = new wxPanel(this, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(-1, 37)));
		tab_bar->SetBackgroundStyle(wxBG_STYLE_PAINT);
		tab_bar->Bind(wxEVT_PAINT, [this](wxPaintEvent&) {
			wxAutoBufferedPaintDC dc(tab_bar);
			ClearPanel(dc, kHomeHeaderBg);
			dc.SetFont(GetFont());
			int x = FromDIP(20);
			for (int i = 0; i < static_cast<int>(tabs.size()); ++i) {
				int width = dc.GetTextExtent(tabs[i]).x + (i == 0 ? FromDIP(18) : 0);
				wxRect r(x, 0, width, tab_bar->GetClientSize().y);
				tab_rects[i] = r;
				if (i == 0) {
					auto icon = MakeSvgIcon(R"(<circle cx="12" cy="12" r="10" fill="none" stroke="#bcbcbc" stroke-width="2"/><path d="M12 4v8l5 5" fill="none" stroke="#bcbcbc" stroke-width="2"/>)", FromDIP(14));
					dc.DrawBitmap(icon, x, (r.height - icon.GetHeight())/2, true);
				}
				dc.SetTextForeground(i == category ? kTextPrimary : kTextMuted);
				dc.DrawLabel(tabs[i], r, wxALIGN_RIGHT | wxALIGN_CENTER_VERTICAL);
				if (i == category) {
					dc.SetBrush(wxBrush(kTextPrimary));
					dc.DrawRectangle(x, r.height - FromDIP(2), width, FromDIP(2));
				}
				x += width + FromDIP(18);
			}
		});
		tab_bar->Bind(wxEVT_LEFT_DOWN, [this](wxMouseEvent& e) {
			for (int i = 0; i < static_cast<int>(tabs.size()); ++i) {
				if (!tab_rects[i].Contains(e.GetPosition())) continue;
				SetCategory(i);
				break;
			}
		});
		root->Add(tab_bar, 0, wxEXPAND);
		cards = new wxPanel(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxVSCROLL | wxWANTS_CHARS);
		cards->SetBackgroundColour(kModalBg);
		remove = IconButton(cards, MakeLayerTrashIcon(FromDIP(17)), _("Delete Preset"));
		remove->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { DeletePreset(); });
		cards->Bind(wxEVT_SIZE, [this](wxSizeEvent& e) {
			SetScroll(scroll);
			remove->Move(cards->GetClientSize().x - FromDIP(43), FromDIP(8));
			e.Skip();
		});
		cards->Bind(wxEVT_KEY_DOWN, [this](wxKeyEvent& e) {
			int index = selected;
			switch (e.GetKeyCode()) {
				case WXK_UP: index -= Columns(); break;
				case WXK_DOWN: index += Columns(); break;
				case WXK_LEFT: --index; break;
				case WXK_RIGHT: ++index; break;
				case WXK_HOME: index = 0; break;
				case WXK_END: index = int(categories[category].size()) - 1; break;
				case WXK_DELETE: DeletePreset(); return;
				case WXK_RETURN: case WXK_NUMPAD_ENTER: if (Validate()) EndModal(wxID_OK); return;
				default: e.Skip(); return;
			}
			SelectPreset(index);
		});
		Bind(wxEVT_CHAR_HOOK, [this](wxKeyEvent& e) {
			if (e.ControlDown() && e.GetKeyCode() == WXK_TAB)
				SetCategory((category + (e.ShiftDown() ? 7 : 1)) % 8);
			else e.Skip();
		});
		cards->SetBackgroundStyle(wxBG_STYLE_PAINT);
		cards->Bind(wxEVT_PAINT, &PsNewDocumentDialog::PaintCards, this);
		cards->Bind(wxEVT_MOTION, [this](wxMouseEvent& e) {
			int hit = CardAt(e.GetPosition());
			if (hovered == hit) return;
			hovered = hit;
			if (hit >= 0) {
				auto const& p = categories[category][hit];
				cards->SetToolTip(p.title + "\n" + Describe(p));
			}
			else cards->UnsetToolTip();
			cards->Refresh(false);
		});
		cards->Bind(wxEVT_LEAVE_WINDOW, [this](wxMouseEvent&) { hovered = -1; cards->Refresh(false); });
		cards->Bind(wxEVT_LEFT_DOWN, [this](wxMouseEvent& e) {
			cards->SetFocusIgnoringChildren();
			SelectPreset(CardAt(e.GetPosition()));
		});
		cards->Bind(wxEVT_LEFT_DCLICK, [this](wxMouseEvent& e) {
			int hit = CardAt(e.GetPosition());
			if (hit < 0) return;
			SelectPreset(hit);
			if (Validate()) EndModal(wxID_OK);
		});
		cards->Bind(wxEVT_MOUSEWHEEL, [this](wxMouseEvent& e) {
			SetScroll(scroll + FromDIP(e.GetWheelRotation() > 0 ? -55 : 55));
		});
		for (auto event : {wxEVT_SCROLLWIN_THUMBTRACK, wxEVT_SCROLLWIN_THUMBRELEASE, wxEVT_SCROLLWIN_LINEUP,
			wxEVT_SCROLLWIN_LINEDOWN, wxEVT_SCROLLWIN_PAGEUP, wxEVT_SCROLLWIN_PAGEDOWN}) {
			cards->Bind(event, [this](wxScrollWinEvent& e) {
				auto type = e.GetEventType();
				if (type == wxEVT_SCROLLWIN_LINEUP) SetScroll(scroll - FromDIP(35));
				else if (type == wxEVT_SCROLLWIN_LINEDOWN) SetScroll(scroll + FromDIP(35));
				else if (type == wxEVT_SCROLLWIN_PAGEUP) SetScroll(scroll - cards->GetClientSize().y + FromDIP(35));
				else if (type == wxEVT_SCROLLWIN_PAGEDOWN) SetScroll(scroll + cards->GetClientSize().y - FromDIP(35));
				else SetScroll(e.GetPosition());
			});
		}
		body->Add(cards, 1, wxEXPAND);
	}

	void BuildDetails(wxBoxSizer *body) {
		auto *details = new wxPanel(this, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(250, -1)));
		details->SetBackgroundColour(kHomeHeaderBg);
		auto *column = new wxBoxSizer(wxVERTICAL);
		auto *form = new wxScrolledWindow(details, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxVSCROLL | wxBORDER_NONE);
		form->SetBackgroundColour(kHomeHeaderBg);
		form->SetFont(GetFont());
		form->SetScrollRate(0, FromDIP(12));
		form->SetVirtualSize(FromDIP(wxSize(226, 424)));
		column->Add(form, 1, wxEXPAND);
		auto place = [this](wxWindow *w, int x, int y, int width, int height) {
			w->SetSize(FromDIP(x), FromDIP(y), FromDIP(width), FromDIP(height));
		};
		auto label = [&](wxString const& text, int y, int x = 16) {
			auto *l = DarkLabel(form, text, true);
			l->SetFont(EditorFont(this, 10));
			l->Move(FromDIP(wxPoint(x, y)));
			return l;
		};
		auto choice = [&](wxArrayString const& items, int x, int y, int width) {
			auto *box = new EditorChoice(form, items, FromDIP(wxSize(width, 24)));
			box->Move(FromDIP(wxPoint(x, y)));
			box->SetBackgroundColour(wxColour(47, 47, 47));
			return box;
		};
		auto input = [&](int y) {
			auto *value = new wxTextCtrl(form, wxID_ANY, {}, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE);
			value->SetBackgroundColour(kModalBg);
			value->SetForegroundColour(kTextPrimary);
			value->SetMargins(FromDIP(6), FromDIP(4));
			place(value, 16, y, 70, 24);
			return value;
		};
		label(_("Preset Details"), 13);
		name = new wxTextCtrl(form, wxID_ANY, initial_name, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE);
		name->SetBackgroundColour(kHomeHeaderBg);
		name->SetForegroundColour(kTextPrimary);
		place(name, 16, 37, 187, 19);
		auto *save = IconButton(form, MakeSvgIcon(R"(<path d="M3 10v10h18V10M12 2v12m-6-6 6 6 6-6" stroke="#bcbcbc" stroke-width="2" fill="none"/>)", FromDIP(20)), _("Save Preset"));
		place(save, 206, 32, 22, 22);
		save->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { SavePreset(); });
		label(_("Width"), 66);
		width = input(83);
		size_unit = choice(RulerUnitNames(false), 94, 83, 132);
		size_unit->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) { ChangeUnits(); });
		label(_("Height"), 115);
		height = input(131);
		label(_("Orientation"), 115, 94);
		portrait = IconButton(form, wxNullBitmap, _("Portrait"));
		landscape = IconButton(form, wxNullBitmap, _("Landscape"));
		place(portrait, 92, 131, 22, 24);
		place(landscape, 117, 131, 22, 24);
		for (auto *btn : {portrait, landscape}) {
			btn->Bind(wxEVT_BUTTON, [this, btn](wxCommandEvent&) {
				double w = Number(width), h = Number(height);
				if (w && h && w != h && (btn == portrait) != (h > w)) SetDimensions(h, w);
			});
		}
		for (auto *field : {width, height})
			field->Bind(wxEVT_TEXT, [this, field](wxCommandEvent&) { EditDimension(field); });
		constrain = new EditorCheck(form, wxID_ANY, _("Lock Ratio"));
		constrain->SetToolTip(_("Constrain Proportions"));
		place(constrain, 149, 131, 77, 24);
		constrain->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) {
			if (!constrain->GetValue()) return;
			if (!Number(width) || !Number(height)) {
				constrain->SetValue(false);
				Validate();
				return;
			}
			aspect = Number(width) / Number(height);
		});
		label(_("Resolution"), 162);
		resolution = input(178);
		resolution->Bind(wxEVT_TEXT, [this](wxCommandEvent&) { UpdateOrientation(); });
		dpi_unit = choice({_("Pixels/Inch"), _("Pixels/Centimeter")}, 94, 178, 132);
		dpi_unit->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) {
			int dpi = Dpi();
			if (!dpi) {
				dpi_unit->SetSelection(resolution_units);
				Validate();
				return;
			}
			resolution_units = dpi_unit->GetSelection();
			resolution->ChangeValue(FormatDimension(dpi / (resolution_units ? 2.54 : 1.0)));
			UpdateOrientation();
		});
		auto value = [&](wxString const& text, int y) {
			auto *result = label(text, y);
			result->SetForegroundColour(kTextPrimary);
			return result;
		};
		label(_("Color Mode"), 213);
		value(_("RGB Color   8 bit"), 231);
		label(_("Background Contents"), 258);
		fill = choice({_("Transparent"), _("White"), _("Black"), _("Background Color"), _("Custom")}, 16, 274, 176);
		swatch = new EditorButton(form, wxID_ANY, {}, ButtonStyle::Swatch);
		place(swatch, 202, 274, 24, 24);
		swatch->SetToolTip(_("Color Picker (Background Color)"));
		swatch->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { PickColor(); });
		fill->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) {
			if (fill->GetSelection() == Custom) PickColor();
			else ShowFill(fill->GetSelection());
		});
		auto *advanced = label(wxString::FromUTF8("⌄  ") + _("Advanced Options"), 305);
		auto *profile_title = label(_("Color Profile"), 331);
		auto *profile_value = value(_("Working RGB: sRGB IEC61966-2.1"), 348);
		auto *aspect_title = label(_("Pixel Aspect Ratio"), 370);
		auto *aspect_value = value(_("Square Pixels"), 387);
		pixel_size = value({}, 408);
		advanced->SetCursor(wxCURSOR_HAND);
		advanced->Bind(wxEVT_LEFT_DOWN, [=, this](wxMouseEvent&) {
			bool show = !profile_title->IsShown();
			advanced->SetLabel(wxString::FromUTF8(show ? "⌄  " : "›  ") + _("Advanced Options"));
			for (auto *item : {profile_title, profile_value, aspect_title, aspect_value, pixel_size}) item->Show(show);
			form->SetVirtualSize(FromDIP(wxSize(226, show ? 424 : 328)));
		});
		form->Bind(wxEVT_PAINT, [this, form](wxPaintEvent&) {
			wxPaintDC dc(form);
			form->PrepareDC(dc);
			dc.SetPen(wxPen(kTextDim));
			dc.DrawLine(FromDIP(16), FromDIP(57), FromDIP(203), FromDIP(57));
			dc.SetPen(wxPen(kInputBorder));
			dc.SetBrush(*wxTRANSPARENT_BRUSH);
			for (auto *w : form->GetChildren()) {
				if (!w->IsShown() || w == name || !dynamic_cast<wxTextCtrl *>(w)) continue;
				wxRect rect = w->GetRect();
				rect.SetPosition(form->CalcUnscrolledPosition(rect.GetPosition()));
				dc.DrawRoundedRectangle(rect.Inflate(1), FromDIP(2));
			}
		});
		auto *foot = new wxBoxSizer(wxHORIZONTAL);
		foot->AddStretchSpacer();
		auto *create = new EditorButton(details, wxID_OK, _("Create"), ButtonStyle::Primary, wxSize(56, 26));
		create->SetDefault();
		foot->Add(create, 0, wxRIGHT, FromDIP(12));
		foot->Add(new EditorButton(details, wxID_CANCEL, _("Close"), ButtonStyle::Outline, wxSize(56, 26)));
		column->Add(foot, 0, wxEXPAND | wxRIGHT | wxBOTTOM | wxTOP, FromDIP(18));
		details->SetSizer(column);
		body->Add(details, 0, wxEXPAND);
	}

	static bool SameSettings(Preset const& a, Preset const& b) {
		return a.width == b.width && a.height == b.height && a.units == b.units && a.dpi == b.dpi &&
			a.resolution_units == b.resolution_units && a.fill == b.fill && a.color == b.color && a.is_clipboard == b.is_clipboard;
	}
	void PopulatePresets(int script_w, int script_h, std::optional<wxSize> clipboard_size,
		std::vector<NewDocPreset> const& recent_presets) {
		auto& recent = categories[0];
		if (clipboard_size) {
			Preset clip{_("Clipboard"), double(clipboard_size->x), double(clipboard_size->y)};
			clip.is_clipboard = true;
			recent.push_back(clip);
		}
		recent.push_back({wxString::Format("%dx%d", script_w, script_h), double(script_w), double(script_h)});
		auto add = [&](Preset const& p) {
			if (std::none_of(recent.begin(), recent.end(), [&](Preset const& item) { return SameSettings(item, p); }))
				recent.push_back(p);
		};
		for (auto const& p : history) add(p);
		for (auto const& p : recent_presets) {
			Preset entry{p.title, double(p.width), double(p.height), p.dpi};
			entry.is_clipboard = p.is_clipboard;
			if (p.default_photo) {
				entry = {p.title, 16, 12, p.dpi, Centimeters};
				entry.default_photo = true;
			}
			recent.push_back(entry);
		}
		add({"1920x1080", 1920, 1080});
		add({"1280x720", 1280, 720});
		Preset photo{_("Default Photoshop Size"), 16, 12, 300, Centimeters};
		photo.default_photo = true;
		add(photo);
		categories[2] = {{"6 x 4", 6, 4, 300, Inches}, {"4 x 6", 4, 6, 300, Inches},
			{"5 x 7", 5, 7, 300, Inches}, {"8 x 10", 8, 10, 300, Inches}, {_("Square"), 2000, 2000, 300},
			{"10 x 15", 10, 15, 300, Centimeters}, {"13 x 18", 13, 18, 300, Centimeters},
			{"20 x 30", 20, 30, 300, Centimeters}, {"11 x 14", 11, 14, 300, Inches}, photo};
		categories[3] = {{"A4", 210, 297, 300, Millimeters}, {"A5", 148, 210, 300, Millimeters},
			{"A3", 297, 420, 300, Millimeters}, {"A6", 105, 148, 300, Millimeters},
			{"A2", 420, 594, 300, Millimeters}, {"B5", 176, 250, 300, Millimeters},
			{_("Letter"), 8.5, 11, 300, Inches}, {_("Legal"), 8.5, 14, 300, Inches},
			{_("Tabloid"), 11, 17, 300, Inches}, {"A4 150 ppi", 210, 297, 150, Millimeters}};
		categories[4] = {{"1000 x 1000", 1000, 1000, 300}, {"2000 x 2000", 2000, 2000, 300},
			{"3000 x 3000", 3000, 3000, 300}, {_("Poster"), 11, 17, 300, Inches},
			{"4000 x 4000", 4000, 4000, 300}, {"2:3", 2000, 3000, 300}, {"3:2", 3000, 2000, 300}, {"16:9", 3840, 2160, 300}};
		categories[5] = {{_("Web Large"), 1920, 1080}, {_("Web"), 1366, 768}, {_("Web Medium"), 1440, 900},
			{_("Square"), 1080, 1080}, {_("Icon"), 512, 512}, {_("Banner"), 1200, 400},
			{_("Thumbnail"), 1280, 720}, {_("Favicon"), 32, 32}, {"4:5", 1080, 1350}, {"9:16", 1080, 1920}};
		categories[6] = {{"iPhone", 1170, 2532}, {"iPad", 1536, 2048}, {"Android", 1080, 1920}, {"HD", 720, 1280},
			{"iPhone 15 Pro", 1179, 2556}, {"iPhone 15 Pro Max", 1290, 2796}, {"iPad Pro 12.9", 2048, 2732},
			{"Android 20:9", 1080, 2400}, {"Android QHD+", 1440, 3200}};
		categories[7] = {{"HDTV 1080p", 1920, 1080}, {"HDTV 720p", 1280, 720}, {"QHD", 2560, 1440},
			{"UHD 4K", 3840, 2160}, {"DCI 2K", 2048, 1080}, {"DCI 4K", 4096, 2160}, {"SD 480p", 854, 480},
			{"UHD 8K", 7680, 4320}, {"DCI 2K Scope", 2048, 858}, {"DCI 4K Scope", 4096, 1716},
			{"SD 4:3", 640, 480}, {"HD 9:16", 1080, 1920}};
	}

public:
	PsNewDocumentDialog(wxWindow *parent, int script_w, int script_h,
		std::optional<wxSize> clipboard_size, std::vector<NewDocPreset> const& recent_presets,
		RGBA bg_color, wxString const& title, wxString const& directory)
	: wxDialog(parent, wxID_ANY, _("New Document"), wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE)
	, background(bg_color), custom_color(bg_color), initial_name(title) {
		SetBackgroundColour(kModalBg);
		SetFont(EditorFont(parent, 11));
		auto dir = directory.empty() ? wxStandardPaths::Get().GetUserDataDir() : directory;
		profile = wxFileName(dir, "image-editor-document-presets.ini").GetFullPath();
		ReadPresets();
		PopulatePresets(script_w, script_h, clipboard_size, recent_presets);
		auto *root = new wxBoxSizer(wxVERTICAL);
		auto *body = new wxBoxSizer(wxHORIZONTAL);
		BuildGrid(root, body);
		BuildDetails(body);
		root->Add(body, 1, wxEXPAND);
		SetSizer(root);
		auto area = wxDisplay(parent).GetClientArea();
		SetClientSize(std::min(FromDIP(843), area.width - FromDIP(32)), std::min(FromDIP(538), area.height - FromDIP(54)));
		Layout();
		SetCategory(0, clipboard_size ? 1 : 0);
		CenterOnParent();
	}

	NewDocumentSpec CreateSpec() {
		NewDocumentSpec s;
		auto title = name->GetValue().Trim().Trim(false);
		if (title.empty()) title = initial_name;
		s.name = from_wx(title);
		s.width = PixelCount(width);
		s.height = PixelCount(height);
		s.dpi = Dpi();
		s.bg_mode = fill_mode == Custom ? Background : fill_mode;
		s.background = fill_mode == Custom ? custom_color : background;
		s.from_clipboard = paste;

		auto p = Capture(title.Left(128));
		if (selected >= 0 && SameSettings(p, categories[category][selected]))
			p.title = categories[category][selected].title.Left(128);
		history.erase(std::remove_if(history.begin(), history.end(),
			[&](Preset const& item) { return SameSettings(item, p); }), history.end());
		history.insert(history.begin(), std::move(p));
		if (history.size() > 20) history.resize(20);
		if (!WritePresets(categories[1]))
			wxMessageBox(_("Could not save recent document settings."), GetTitle(), wxOK | wxICON_WARNING, GetParent());
		return s;
	}
};

// ============================================================================
// Live-preview helper base for Adjustment/Filter dialogs
// ============================================================================
struct LivePreviewGuard {
	Document& doc;
	Layer *layer = nullptr;
	std::vector<uint8_t> backup;
	PreviewRefreshFn refresh;

	LivePreviewGuard(Document& d, PreviewRefreshFn const& r)
	: doc(d), layer(d.ActiveLayer()), refresh(r) {
		if (layer && !layer->IsLockedForPaint() && !layer->IsEmpty())
			backup = layer->rgba;
	}

	bool Valid() const { return layer && !backup.empty(); }

	void Restore() {
		if (Valid()) {
			layer->rgba = backup;
			if (refresh) refresh();
		}
	}

	void Preview(std::function<void(Document&)> const& apply_fn) {
		if (!Valid()) return;
		layer->rgba = backup;
		{
			bool was_previewing = doc.previewing_filter;
			BOOST_SCOPE_EXIT_ALL(&) { doc.previewing_filter = was_previewing; };
			doc.previewing_filter = true;
			apply_fn(doc);
		}
		if (refresh) refresh();
	}

	void Commit(std::function<void(Document&)> const& apply_fn) {
		if (!Valid()) return;
		layer->rgba = backup;
		apply_fn(doc);
		if (refresh) refresh();
	}
};

bool RunMultiSliderAdjustment(wxWindow *parent, wxString const& title,
	Document& doc, PreviewRefreshFn const& on_preview,
	std::vector<std::tuple<wxString, int, int, int>> const& specs,
	std::function<void(Document&, std::vector<int> const&)> const& apply_fn,
	wxString const& checkbox_label = wxString(),
	std::function<void(Document&, std::vector<int> const&, bool)> const& apply_cb_fn = {}) {
	LivePreviewGuard guard(doc, on_preview);
	if (!guard.Valid()) return false;

	wxDialog dlg(parent, wxID_ANY, title, wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE);
	ApplyDarkDialogTheme(&dlg);
	auto *root = new wxBoxSizer(wxVERTICAL);

	std::vector<int> vals(specs.size());
	EditorCheck *extra_cb = nullptr;
	EditorCheck *preview_cb = nullptr;

	auto do_preview = [&]() {
		if (!preview_cb->GetValue()) { guard.Restore(); return; }
		guard.Preview([&](Document& d) {
			if (apply_cb_fn) apply_cb_fn(d, vals, extra_cb && extra_cb->GetValue());
			else apply_fn(d, vals);
		});
	};

	for (size_t i = 0; i < specs.size(); ++i) {
		vals[i] = std::get<3>(specs[i]);
		auto row = MakeSliderRow(&dlg, std::get<0>(specs[i]),
			std::get<1>(specs[i]), std::get<2>(specs[i]), vals[i],
			[&vals, i, &do_preview](int v) { vals[i] = v; do_preview(); });
		root->Add(row.sizer, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 10);
	}

	if (!checkbox_label.empty()) {
		extra_cb = new EditorCheck(&dlg, wxID_ANY, checkbox_label);
		extra_cb->SetForegroundColour(kTextPrimary);
		extra_cb->Bind(wxEVT_CHECKBOX, [&do_preview](wxCommandEvent&) { do_preview(); });
		root->Add(extra_cb, 0, wxLEFT | wxRIGHT | wxTOP, 10);
	}

	auto *foot = new wxBoxSizer(wxHORIZONTAL);
	preview_cb = new EditorCheck(&dlg, wxID_ANY, _("Preview"));
	preview_cb->SetForegroundColour(kTextPrimary);
	preview_cb->SetValue(true);
	preview_cb->Bind(wxEVT_CHECKBOX, [&do_preview](wxCommandEvent&) { do_preview(); });
	auto *ok_btn = PsButton(&dlg, wxID_OK, _("OK"), true);
	auto *cancel_btn = PsButton(&dlg, wxID_CANCEL, _("Cancel"));
	ok_btn->SetDefault();
	foot->Add(preview_cb, 0, wxALIGN_CENTER_VERTICAL);
	foot->AddStretchSpacer(1);
	foot->Add(ok_btn, 0, wxRIGHT, 6);
	foot->Add(cancel_btn, 0);
	root->Add(foot, 0, wxEXPAND | wxALL, 12);

	dlg.SetSizerAndFit(root);
	dlg.SetMinSize(dlg.FromDIP(wxSize(380, -1)));
	dlg.SetSize(dlg.FromDIP(wxSize(400, dlg.ToDIP(dlg.GetSize().y))));
	dlg.CenterOnParent();
	do_preview();

	if (dlg.ShowModal() == wxID_OK) {
		guard.Commit([&](Document& d) {
			if (apply_cb_fn) apply_cb_fn(d, vals, extra_cb && extra_cb->GetValue());
			else apply_fn(d, vals);
		});
		if (extra_cb) vals.push_back(extra_cb->GetValue());
		CaptureActionParameters(std::move(vals));
		return true;
	}
	guard.Restore();
	return false;
}

} // namespace

std::optional<NewDocumentSpec> ShowNewDocumentDialog(wxWindow *parent,
	int script_w, int script_h, std::optional<wxSize> clipboard_size,
	std::vector<NewDocPreset> const& recent_presets, RGBA bg_color, wxString const& title, wxString const& directory) {
	PsNewDocumentDialog dlg(parent, script_w, script_h, clipboard_size, recent_presets, bg_color, title, directory);
	if (dlg.ShowModal() == wxID_OK) return dlg.CreateSpec();
	return std::nullopt;
}

std::optional<RGBA> ShowPsColorPicker(wxWindow *parent, wxString const& title, RGBA initial) {
	PsColorPickerDialog dlg(parent, title, initial);
	if (dlg.ShowModal() == wxID_OK) return dlg.Result();
	return std::nullopt;
}

bool ShowBrightnessContrastDialog(wxWindow *parent, Document& doc, PreviewRefreshFn const& on_preview) {
	return RunMultiSliderAdjustment(parent, _("Brightness/Contrast"), doc, on_preview,
		{{_("Brightness:"), -100, 100, 0}, {_("Contrast:"), -100, 100, 0}},
		[](Document& d, std::vector<int> const& v) { d.AdjustBrightnessContrast(v[0], v[1]); });
}

bool ShowLevelsDialog(wxWindow *parent, Document& doc, PreviewRefreshFn const& on_preview) {
	LivePreviewGuard guard(doc, on_preview);
	if (!guard.Valid()) return false;

	wxDialog dlg(parent, wxID_ANY, _("Levels"), wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE);
	ApplyDarkDialogTheme(&dlg);
	auto *root = new wxBoxSizer(wxVERTICAL);

	int channel = 0, in_b = 0, gamma100 = 100, in_w = 255, out_b = 0, out_w = 255;
	auto hist = doc.ComputeHistogram(0);

	wxArrayString chs;
	chs.Add("RGB"); chs.Add(_("Red")); chs.Add(_("Green")); chs.Add(_("Blue"));
	auto *ch_row = new wxBoxSizer(wxHORIZONTAL);
	ch_row->Add(DarkLabel(&dlg, _("Channel:")), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
	auto *ch_choice = new EditorChoice(&dlg, chs, wxDefaultSize);
	ch_choice->SetSelection(0);
	ch_row->Add(ch_choice, 0);
	root->Add(ch_row, 0, wxALL, 10);

	auto *hist_panel = new wxPanel(&dlg, wxID_ANY, wxDefaultPosition, dlg.FromDIP(wxSize(320, 96)), wxBORDER_SIMPLE);
	hist_panel->SetBackgroundStyle(wxBG_STYLE_PAINT);
	hist_panel->Bind(wxEVT_PAINT, [&hist, hist_panel, &in_b, &in_w](wxPaintEvent&) {
		wxAutoBufferedPaintDC dc(hist_panel);
		wxSize sz = hist_panel->GetClientSize();
		dc.SetBrush(wxBrush(kInputBg));
		dc.SetPen(*wxTRANSPARENT_PEN);
		dc.DrawRectangle(0, 0, sz.x, sz.y);
		int mx = 1;
		for (int v : hist) mx = std::max(mx, v);
		dc.SetPen(wxPen(kTextPrimary, 1));
		for (int x = 0; x < sz.x; ++x) {
			int bin = std::clamp(x * 256 / std::max(1, sz.x), 0, 255);
			int h = static_cast<int>(std::log1p(hist[static_cast<size_t>(bin)]) / std::log1p(mx) * (sz.y - 6));
			dc.DrawLine(x, sz.y - 1, x, sz.y - 1 - h);
		}
		dc.SetPen(wxPen(kAccentBlue, 1));
		int xb = in_b * sz.x / 255;
		int xw = in_w * sz.x / 255;
		dc.DrawLine(xb, 0, xb, sz.y);
		dc.DrawLine(xw, 0, xw, sz.y);
	});
	root->Add(hist_panel, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 10);

	EditorCheck *preview_cb = nullptr;
	auto do_preview = [&]() {
		hist_panel->Refresh(false);
		if (!preview_cb || !preview_cb->GetValue()) { guard.Restore(); return; }
		guard.Preview([&](Document& d) {
			d.AdjustLevels(in_b, gamma100 / 100.f, std::max(in_b + 1, in_w), out_b, out_w, channel);
		});
	};

	ch_choice->Bind(wxEVT_COMBOBOX, [&](wxCommandEvent&) {
		channel = ch_choice->GetSelection();
		guard.Restore();
		hist = doc.ComputeHistogram(channel);
		do_preview();
	});

	root->Add(MakeSliderRow(&dlg, _("Shadow Input:"), 0, 253, 0, [&](int v) { in_b = v; do_preview(); }).sizer, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 8);
	root->Add(MakeSliderRow(&dlg, _("Midtone (%):"), 10, 400, 100, [&](int v) { gamma100 = v; do_preview(); }).sizer, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 8);
	root->Add(MakeSliderRow(&dlg, _("Highlight Input:"), 2, 255, 255, [&](int v) { in_w = v; do_preview(); }).sizer, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 8);
	root->Add(MakeSliderRow(&dlg, _("Output Black:"), 0, 255, 0, [&](int v) { out_b = v; do_preview(); }).sizer, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 8);
	root->Add(MakeSliderRow(&dlg, _("Output White:"), 0, 255, 255, [&](int v) { out_w = v; do_preview(); }).sizer, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 8);

	auto *foot = new wxBoxSizer(wxHORIZONTAL);
	preview_cb = new EditorCheck(&dlg, wxID_ANY, _("Preview"));
	preview_cb->SetForegroundColour(kTextPrimary);
	preview_cb->SetValue(true);
	preview_cb->Bind(wxEVT_CHECKBOX, [&](wxCommandEvent&) { do_preview(); });
	auto *ok_btn = PsButton(&dlg, wxID_OK, _("OK"), true);
	auto *cancel_btn = PsButton(&dlg, wxID_CANCEL, _("Cancel"));
	ok_btn->SetDefault();
	foot->Add(preview_cb, 0, wxALIGN_CENTER_VERTICAL);
	foot->AddStretchSpacer(1);
	foot->Add(ok_btn, 0, wxRIGHT, 6);
	foot->Add(cancel_btn, 0);
	root->Add(foot, 0, wxEXPAND | wxALL, 12);

	dlg.SetSizerAndFit(root);
	dlg.CenterOnParent();
	if (dlg.ShowModal() == wxID_OK) {
		guard.Commit([&](Document& d) {
			d.AdjustLevels(in_b, gamma100 / 100.f, std::max(in_b + 1, in_w), out_b, out_w, channel);
		});
		CaptureActionParameters({in_b, gamma100, std::max(in_b + 1, in_w), out_b, out_w, channel});
		return true;
	}
	guard.Restore();
	return false;
}

bool ShowCurvesDialog(wxWindow *parent, Document& doc, PreviewRefreshFn const& on_preview) {
	LivePreviewGuard guard(doc, on_preview);
	if (!guard.Valid()) return false;

	wxDialog dlg(parent, wxID_ANY, _("Curves"), wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE);
	ApplyDarkDialogTheme(&dlg);
	auto *root = new wxBoxSizer(wxVERTICAL);

	int channel = 0;
	std::vector<PointF> ctrl_pts[4];
	for (int c = 0; c < 4; ++c) ctrl_pts[c] = {{0.f, 0.f}, {128.f, 128.f}, {255.f, 255.f}};
	int drag_idx = -1;
	auto hist = doc.ComputeHistogram(0);

	auto build_lut = [](std::vector<PointF> pts) {
		std::sort(pts.begin(), pts.end(), [](PointF const& a, PointF const& b) { return a.x < b.x; });
		std::array<uint8_t, 256> lut{};
		for (int x = 0; x < 256; ++x) {
			if (x <= pts.front().x) { lut[static_cast<size_t>(x)] = static_cast<uint8_t>(std::clamp(std::lround(pts.front().y), 0l, 255l)); continue; }
			if (x >= pts.back().x) { lut[static_cast<size_t>(x)] = static_cast<uint8_t>(std::clamp(std::lround(pts.back().y), 0l, 255l)); continue; }
			// Monotone Catmull-Rom interpolation across control points
			size_t seg = 0;
			while (seg + 1 < pts.size() && pts[seg + 1].x < x) ++seg;
			auto p0 = pts[seg > 0 ? seg - 1 : seg];
			auto p1 = pts[seg];
			auto p2 = pts[seg + 1];
			auto p3 = pts[seg + 2 < pts.size() ? seg + 2 : seg + 1];
			float span = std::max(1.f, p2.x - p1.x);
			float t = (x - p1.x) / span;
			float t2 = t * t, t3 = t2 * t;
			float y = 0.5f * ((2.f * p1.y) + (-p0.y + p2.y) * t +
				(2.f * p0.y - 5.f * p1.y + 4.f * p2.y - p3.y) * t2 +
				(-p0.y + 3.f * p1.y - 3.f * p2.y + p3.y) * t3);
			lut[static_cast<size_t>(x)] = static_cast<uint8_t>(std::clamp(std::lround(y), 0l, 255l));
		}
		return lut;
	};

	auto make_params = [&]() {
		CurvesParams cp;
		cp.rgb = build_lut(ctrl_pts[0]);
		cp.r = build_lut(ctrl_pts[1]);
		cp.g = build_lut(ctrl_pts[2]);
		cp.b = build_lut(ctrl_pts[3]);
		return cp;
	};

	wxArrayString chs;
	chs.Add("RGB"); chs.Add(_("Red")); chs.Add(_("Green")); chs.Add(_("Blue"));
	auto *ch_row = new wxBoxSizer(wxHORIZONTAL);
	ch_row->Add(DarkLabel(&dlg, _("Channel:")), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
	auto *ch_choice = new EditorChoice(&dlg, chs, wxDefaultSize);
	ch_choice->SetSelection(0);
	auto *reset_btn = PsButton(&dlg, wxID_ANY, _("Reset"));
	ch_row->Add(ch_choice, 0, wxRIGHT, 12);
	ch_row->Add(reset_btn, 0);
	root->Add(ch_row, 0, wxALL, 10);

	auto *curve_panel = new wxPanel(&dlg, wxID_ANY, wxDefaultPosition, wxSize(256, 256), wxBORDER_SIMPLE);
	curve_panel->SetBackgroundStyle(wxBG_STYLE_PAINT);

	EditorCheck *preview_cb = nullptr;
	auto do_preview = [&]() {
		curve_panel->Refresh(false);
		if (!preview_cb || !preview_cb->GetValue()) { guard.Restore(); return; }
		auto cp = make_params();
		guard.Preview([&](Document& d) { d.AdjustCurves(cp); });
	};

	curve_panel->Bind(wxEVT_PAINT, [&, curve_panel](wxPaintEvent&) {
		wxAutoBufferedPaintDC dc(curve_panel);
		dc.SetBrush(wxBrush(kInputBg));
		dc.SetPen(*wxTRANSPARENT_PEN);
		dc.DrawRectangle(0, 0, 256, 256);

		// Grid lines
		dc.SetPen(wxPen(wxColour(0x4D, 0x4D, 0x4D), 1));
		for (int g = 64; g < 256; g += 64) {
			dc.DrawLine(g, 0, g, 256);
			dc.DrawLine(0, g, 256, g);
		}
		// Histogram backdrop
		int mx = 1;
		for (int v : hist) mx = std::max(mx, v);
		dc.SetPen(wxPen(wxColour(0x5A, 0x5A, 0x5A), 1));
		for (int x = 0; x < 256; ++x) {
			int h = static_cast<int>(std::log1p(hist[static_cast<size_t>(x)]) / std::log1p(mx) * 240);
			dc.DrawLine(x, 255, x, 255 - h);
		}
		// Diagonal baseline
		dc.SetPen(wxPen(wxColour(0x70, 0x70, 0x70), 1, wxPENSTYLE_DOT));
		dc.DrawLine(0, 255, 255, 0);

		// Curve
		auto lut = build_lut(ctrl_pts[channel]);
		wxColour col = channel == 1 ? wxColour(240, 80, 80) :
			(channel == 2 ? wxColour(80, 220, 80) :
			(channel == 3 ? wxColour(90, 150, 255) : kTextPrimary));
		dc.SetPen(wxPen(col, 2));
		for (int x = 1; x < 256; ++x)
			dc.DrawLine(x - 1, 255 - lut[static_cast<size_t>(x - 1)], x, 255 - lut[static_cast<size_t>(x)]);

		// Control handles
		dc.SetBrush(wxBrush(kAccentBlue));
		dc.SetPen(wxPen(*wxWHITE, 1));
		for (auto const& pt : ctrl_pts[channel])
			dc.DrawCircle(static_cast<int>(pt.x), 255 - static_cast<int>(pt.y), 4);
	});

	curve_panel->Bind(wxEVT_LEFT_DOWN, [&, curve_panel](wxMouseEvent& ev) {
		float mx = static_cast<float>(std::clamp(ev.GetX(), 0, 255));
		float my = static_cast<float>(std::clamp(255 - ev.GetY(), 0, 255));
		auto& pts = ctrl_pts[channel];
		drag_idx = -1;
		for (size_t i = 0; i < pts.size(); ++i) {
			if (std::hypot(pts[i].x - mx, pts[i].y - my) < 10.f) {
				drag_idx = static_cast<int>(i);
				break;
			}
		}
		if (drag_idx < 0 && pts.size() < 12) {
			pts.push_back({mx, my});
			drag_idx = static_cast<int>(pts.size()) - 1;
			do_preview();
		}
		curve_panel->CaptureMouse();
	});
	curve_panel->Bind(wxEVT_MOTION, [&](wxMouseEvent& ev) {
		if (drag_idx < 0 || !ev.LeftIsDown()) return;
		auto& pts = ctrl_pts[channel];
		float mx = static_cast<float>(std::clamp(ev.GetX(), 0, 255));
		float my = static_cast<float>(std::clamp(255 - ev.GetY(), 0, 255));
		if (drag_idx == 0) mx = 0.f;
		else if (drag_idx == static_cast<int>(pts.size()) - 1 && pts[static_cast<size_t>(drag_idx)].x >= 254.f) mx = 255.f;
		pts[static_cast<size_t>(drag_idx)] = {mx, my};
		do_preview();
	});
	curve_panel->Bind(wxEVT_LEFT_UP, [&, curve_panel](wxMouseEvent&) {
		drag_idx = -1;
		if (curve_panel->HasCapture()) curve_panel->ReleaseMouse();
	});
	curve_panel->Bind(wxEVT_RIGHT_DOWN, [&](wxMouseEvent& ev) {
		auto& pts = ctrl_pts[channel];
		if (pts.size() <= 2) return;
		float mx = static_cast<float>(ev.GetX()), my = static_cast<float>(255 - ev.GetY());
		for (size_t i = 1; i + 1 < pts.size(); ++i) {
			if (std::hypot(pts[i].x - mx, pts[i].y - my) < 12.f) {
				pts.erase(pts.begin() + static_cast<ptrdiff_t>(i));
				do_preview();
				return;
			}
		}
	});

	ch_choice->Bind(wxEVT_COMBOBOX, [&](wxCommandEvent&) {
		channel = ch_choice->GetSelection();
		guard.Restore();
		hist = doc.ComputeHistogram(channel);
		do_preview();
	});
	reset_btn->Bind(wxEVT_BUTTON, [&](wxCommandEvent&) {
		ctrl_pts[channel] = {{0.f, 0.f}, {128.f, 128.f}, {255.f, 255.f}};
		do_preview();
	});

	root->Add(curve_panel, 0, wxALIGN_CENTER_HORIZONTAL | wxLEFT | wxRIGHT | wxBOTTOM, 10);
	root->Add(DarkLabel(&dlg, _("Click to add/drag point; right-click point to remove."), true),
		0, wxALIGN_CENTER_HORIZONTAL | wxBOTTOM, 6);

	auto *foot = new wxBoxSizer(wxHORIZONTAL);
	preview_cb = new EditorCheck(&dlg, wxID_ANY, _("Preview"));
	preview_cb->SetForegroundColour(kTextPrimary);
	preview_cb->SetValue(true);
	preview_cb->Bind(wxEVT_CHECKBOX, [&](wxCommandEvent&) { do_preview(); });
	auto *ok_btn = PsButton(&dlg, wxID_OK, _("OK"), true);
	auto *cancel_btn = PsButton(&dlg, wxID_CANCEL, _("Cancel"));
	ok_btn->SetDefault();
	foot->Add(preview_cb, 0, wxALIGN_CENTER_VERTICAL);
	foot->AddStretchSpacer(1);
	foot->Add(ok_btn, 0, wxRIGHT, 6);
	foot->Add(cancel_btn, 0);
	root->Add(foot, 0, wxEXPAND | wxALL, 12);

	dlg.SetSizerAndFit(root);
	dlg.CenterOnParent();
	if (dlg.ShowModal() == wxID_OK) {
		auto cp = make_params();
		guard.Commit([&](Document& d) { d.AdjustCurves(cp); });
		std::vector<int> levels;
		for (auto *lut : {&cp.rgb, &cp.r, &cp.g, &cp.b}) levels.insert(levels.end(), lut->begin(), lut->end());
		CaptureActionParameters(std::move(levels));
		return true;
	}
	guard.Restore();
	return false;
}

bool ShowExposureDialog(wxWindow *parent, Document& doc, PreviewRefreshFn const& on_preview) {
	return RunMultiSliderAdjustment(parent, _("Exposure"), doc, on_preview,
		{{_("Exposure (x0.1):"), -50, 50, 0}, {_("Offset (x0.01):"), -50, 50, 0}, {_("Gamma (x0.01):"), 20, 300, 100}},
		[](Document& d, std::vector<int> const& v) { d.AdjustExposure(v[0] * 0.1f, v[1] * 0.01f, v[2] * 0.01f); });
}

bool ShowHueSaturationDialog(wxWindow *parent, Document& doc, PreviewRefreshFn const& on_preview) {
	return RunMultiSliderAdjustment(parent, _("Hue/Saturation"), doc, on_preview,
		{{_("Hue:"), -180, 180, 0}, {_("Saturation:"), -100, 100, 0}, {_("Lightness:"), -100, 100, 0}},
		{}, _("Colorize"),
		[](Document& d, std::vector<int> const& v, bool col) { d.AdjustHueSaturation(v[0], v[1], v[2], col); });
}

bool ShowColorBalanceDialog(wxWindow *parent, Document& doc, PreviewRefreshFn const& on_preview) {
	LivePreviewGuard guard(doc, on_preview);
	if (!guard.Valid()) return false;

	wxDialog dlg(parent, wxID_ANY, _("Color Balance"), wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE);
	ApplyDarkDialogTheme(&dlg);
	auto *root = new wxBoxSizer(wxVERTICAL);

	ColorBalanceParams params;
	int range = 1; // 0 shadows, 1 midtones, 2 highlights
	auto *cur_arr = &params.midtones;
	EditorCheck *preview_cb = nullptr;
	EditorCheck *lum_cb = nullptr;

	auto do_preview = [&]() {
		if (!preview_cb || !preview_cb->GetValue()) { guard.Restore(); return; }
		params.preserve_luminosity = lum_cb->GetValue();
		guard.Preview([&](Document& d) { d.AdjustColorBalance(params); });
	};

	auto r0 = MakeSliderRow(&dlg, _("Cyan - Red:"), -100, 100, 0, [&](int v) { (*cur_arr)[0] = v; do_preview(); });
	auto r1 = MakeSliderRow(&dlg, _("Magenta - Green:"), -100, 100, 0, [&](int v) { (*cur_arr)[1] = v; do_preview(); });
	auto r2 = MakeSliderRow(&dlg, _("Yellow - Blue:"), -100, 100, 0, [&](int v) { (*cur_arr)[2] = v; do_preview(); });
	root->Add(r0.sizer, 0, wxEXPAND | wxALL, 8);
	root->Add(r1.sizer, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 8);
	root->Add(r2.sizer, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 8);

	auto *trow = new wxBoxSizer(wxHORIZONTAL);
	std::array<EditorButton *, 3> tones;
	wxString labels[] = {_("Shadows"), _("Midtones"), _("Highlights")};
	for (int i = 0; i < 3; ++i) {
		tones[i] = new EditorButton(&dlg, wxID_ANY, labels[i], ButtonStyle::Tool);
		tones[i]->SetSelected(i == range);
		trow->Add(tones[i], 1, wxRIGHT, 2);
	}
	root->Add(trow, 0, wxLEFT | wxRIGHT | wxBOTTOM, 10);

	auto switch_range = [&](int nr) {
		range = nr;
		cur_arr = range == 0 ? &params.shadows : (range == 1 ? &params.midtones : &params.highlights);
		r0.slider->SetValue((*cur_arr)[0]); r0.spin->SetValue((*cur_arr)[0]);
		r1.slider->SetValue((*cur_arr)[1]); r1.spin->SetValue((*cur_arr)[1]);
		r2.slider->SetValue((*cur_arr)[2]); r2.spin->SetValue((*cur_arr)[2]);
	};
	for (int i = 0; i < 3; ++i) {
		tones[i]->Bind(wxEVT_BUTTON, [&, i](wxCommandEvent&) {
			switch_range(i);
			for (int j = 0; j < 3; ++j) tones[j]->SetSelected(j == i);
		});
	}

	lum_cb = new EditorCheck(&dlg, wxID_ANY, _("Preserve Luminosity"));
	lum_cb->SetForegroundColour(kTextPrimary);
	lum_cb->SetValue(true);
	lum_cb->Bind(wxEVT_CHECKBOX, [&](wxCommandEvent&) { do_preview(); });
	root->Add(lum_cb, 0, wxLEFT | wxRIGHT | wxBOTTOM, 8);

	auto *foot = new wxBoxSizer(wxHORIZONTAL);
	preview_cb = new EditorCheck(&dlg, wxID_ANY, _("Preview"));
	preview_cb->SetForegroundColour(kTextPrimary);
	preview_cb->SetValue(true);
	preview_cb->Bind(wxEVT_CHECKBOX, [&](wxCommandEvent&) { do_preview(); });
	auto *ok_btn = PsButton(&dlg, wxID_OK, _("OK"), true);
	auto *cancel_btn = PsButton(&dlg, wxID_CANCEL, _("Cancel"));
	ok_btn->SetDefault();
	foot->Add(preview_cb, 0, wxALIGN_CENTER_VERTICAL);
	foot->AddStretchSpacer(1);
	foot->Add(ok_btn, 0, wxRIGHT, 6);
	foot->Add(cancel_btn, 0);
	root->Add(foot, 0, wxEXPAND | wxALL, 12);

	dlg.SetSizerAndFit(root);
	dlg.CenterOnParent();
	if (dlg.ShowModal() == wxID_OK) {
		params.preserve_luminosity = lum_cb->GetValue();
		guard.Commit([&](Document& d) { d.AdjustColorBalance(params); });
		std::vector<int> levels;
		for (auto *values : {&params.shadows, &params.midtones, &params.highlights})
			levels.insert(levels.end(), values->begin(), values->end());
		levels.push_back(params.preserve_luminosity);
		CaptureActionParameters(std::move(levels));
		return true;
	}
	guard.Restore();
	return false;
}

bool ShowBlackWhiteDialog(wxWindow *parent, Document& doc, PreviewRefreshFn const& on_preview) {
	return RunMultiSliderAdjustment(parent, _("Black & White"), doc, on_preview,
		{{_("Reds:"), -100, 200, 40}, {_("Yellows:"), -100, 200, 60},
		 {_("Greens:"), -100, 200, 40}, {_("Cyans:"), -100, 200, 60},
		 {_("Blues:"), -100, 200, 20}, {_("Magentas:"), -100, 200, 80}},
		[](Document& d, std::vector<int> const& v) {
			d.AdjustBlackAndWhite({v[0], v[1], v[2], v[3], v[4], v[5]});
		});
}

bool ShowThresholdDialog(wxWindow *parent, Document& doc, PreviewRefreshFn const& on_preview) {
	return RunMultiSliderAdjustment(parent, _("Threshold"), doc, on_preview,
		{{_("Threshold Level:"), 1, 255, 128}},
		[](Document& d, std::vector<int> const& v) { d.AdjustThreshold(v[0]); });
}

bool ShowPosterizeDialog(wxWindow *parent, Document& doc, PreviewRefreshFn const& on_preview) {
	return RunMultiSliderAdjustment(parent, _("Posterize"), doc, on_preview,
		{{_("Levels:"), 2, 64, 4}},
		[](Document& d, std::vector<int> const& v) { d.AdjustPosterize(v[0]); });
}

// ============================================================================
// Layer Styles (fx) Dialog
// ============================================================================
namespace {

struct StyleSettings {
	LayerEffects effects;
	BlendMode mode;
	int opacity, fill;

	explicit StyleSettings(Layer const& layer)
	: effects(layer.effects), mode(layer.blend_mode), opacity(layer.opacity), fill(layer.fill_opacity) {}

	bool operator==(StyleSettings const&) const = default;

	void Apply(Layer& layer) const {
		layer.effects = effects;
		layer.blend_mode = mode;
		layer.opacity = opacity;
		layer.fill_opacity = fill;
	}
};

class LayerStyleDialog final : public wxDialog {
	struct Entry {
		wxString name;
		bool LayerEffects::*flag;
		wxPanel *row = nullptr;
		EditorCheck *check = nullptr;
		wxStaticText *label = nullptr;
	};

	std::array<Entry, 11> entries{{
		{_("Blending Options"), nullptr},
		{_("Bevel && Emboss"), &LayerEffects::bevel},
		{_("Stroke"), &LayerEffects::stroke},
		{_("Inner Shadow"), &LayerEffects::inner_shadow},
		{_("Inner Glow"), &LayerEffects::inner_glow},
		{_("Satin"), &LayerEffects::satin},
		{_("Color Overlay"), &LayerEffects::color_overlay},
		{_("Gradient Overlay"), &LayerEffects::gradient_overlay},
		{_("Pattern Overlay"), &LayerEffects::pattern_overlay},
		{_("Outer Glow"), &LayerEffects::outer_glow},
		{_("Drop Shadow"), &LayerEffects::drop_shadow}
	}};
	Layer& layer;
	StyleSettings original, current;
	PreviewRefreshFn refresh;
	wxTimer preview_timer;
	wxScrolledWindow *page = nullptr;
	wxBoxSizer *fields = nullptr;
	EditorCheck *preview = nullptr;
	wxPanel *sample = nullptr;
	std::vector<wxWindow *> live_fields;
	wxArrayString modes;
	size_t selected = 0;
	bool finished = false;

	void Apply(StyleSettings const& settings) {
		if (settings == StyleSettings(layer)) return;
		settings.Apply(layer);
		if (refresh) refresh();
	}

	void QueuePreview() {
		if (finished) return;
		sample->Refresh(false);
		for (auto *field : live_fields) field->Refresh(false);
		// Coalesce mouse motion while dragging. The last edit is also applied
		// synchronously on OK, even if a timer tick is still pending.
		if (preview->GetValue() && !preview_timer.IsRunning()) preview_timer.StartOnce(32);
	}

	void PaintSample() {
		wxAutoBufferedPaintDC dc(sample);
		ClearPanel(dc, kPanelBorder);
		int side = FromDIP(88), inset = side / 4;
		Document example;
		example.width = example.height = side;
		example.layers.resize(2);
		auto& base = example.layers[0];
		base.width = base.height = side;
		base.rgba.assign(static_cast<size_t>(side) * side * 4, 255);
		int cell = FromDIP(7);
		for (int y = 0; y < side; ++y) {
			for (int x = 0; x < side; ++x) {
				auto *pixel = base.rgba.data() + (static_cast<size_t>(y) * side + x) * 4;
				pixel[0] = pixel[1] = pixel[2] = (x / cell + y / cell) % 2 ? 205 : 230;
			}
		}
		auto& tile = example.layers[1];
		tile.x = tile.y = inset;
		tile.width = tile.height = side - 2 * inset;
		tile.rgba.assign(static_cast<size_t>(tile.width) * tile.height * 4, 152);
		for (size_t i = 3; i < tile.rgba.size(); i += 4) tile.rgba[i] = 255;
		current.Apply(tile);
		// Scale large radii for this swatch so the shadow stays within view.
		auto& fx = tile.effects;
		float ratio = std::min(1.f, static_cast<float>(inset) / std::max(1, fx.Padding()));
		for (int *v : {&fx.shadow_distance, &fx.shadow_size, &fx.glow_size, &fx.stroke_size,
			&fx.bevel_size, &fx.bevel_soften, &fx.inner_shadow_distance, &fx.inner_shadow_size,
			&fx.inner_glow_size, &fx.satin_size, &fx.satin_distance}) {
			if (*v > 0) *v = std::max(1, static_cast<int>(std::lround(*v * ratio)));
		}
		dc.DrawBitmap(wxBitmap(RGBAToWxImage(example.Composite(), side, side)), 1, 1, false);
	}

	void Select(size_t index) {
		// Commit an active numeric field before its controls are replaced.
		if (auto *focus = FindFocus(); focus && page->IsDescendant(focus)) page->SetFocus();
		selected = index;
		for (auto& entry : entries) {
			auto color = &entry == &entries[selected] ? kPanelRowSel : kPanelHeaderBg;
			entry.row->SetBackgroundColour(color);
			entry.label->SetBackgroundColour(color);
			if (entry.check) {
				entry.check->SetBackgroundColour(color);
				entry.check->SetValue(current.effects.*entry.flag);
			}
			entry.row->Refresh();
		}
		page->Freeze();
		page->Scroll(0, 0);
		live_fields.clear();
		page->DestroyChildren();
		fields = new wxBoxSizer(wxVERTICAL);
		page->SetSizer(fields);
		auto *title = DarkLabel(page, entries[selected].name);
		title->SetFont(EditorFont(page, 13).Bold());
		fields->Add(title, 0, wxALL, FromDIP(12));
		BuildFields();
		fields->AddSpacer(FromDIP(14));
		page->Layout();
		page->FitInside();
		page->Thaw();
	}

	wxPanel *BuildEffectList() {
		auto *list = new wxPanel(this);
		list->SetBackgroundColour(kPanelHeaderBg);
		auto *rows = new wxBoxSizer(wxVERTICAL);
		for (size_t i = 0; i < entries.size(); ++i) {
			auto& item = entries[i];
			item.row = new wxPanel(list);
			item.row->SetMinSize(FromDIP(wxSize(166, 28)));
			auto *line = new wxBoxSizer(wxHORIZONTAL);
			line->AddSpacer(FromDIP(9));
			if (item.flag) {
				item.check = new EditorCheck(item.row, wxID_ANY, {});
				item.check->SetName(item.name);
				item.check->SetMinSize(FromDIP(wxSize(18, 19)));
				item.check->Bind(wxEVT_CHECKBOX, [this, i](wxCommandEvent&) {
					auto& entry = entries[i];
					current.effects.*entry.flag = entry.check->GetValue();
					current.effects.enabled = current.effects.HasEffects();
					Select(i);
					QueuePreview();
				});
				line->Add(item.check, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(3));
			}
			item.label = DarkLabel(item.row, item.name);
			auto activate = [this, i](wxMouseEvent&) {
				if (auto flag = entries[i].flag) {
					current.effects.*flag = true;
					current.effects.enabled = true;
				}
				Select(i);
				QueuePreview();
			};
			item.label->Bind(wxEVT_LEFT_DOWN, activate);
			item.row->Bind(wxEVT_LEFT_DOWN, activate);
			line->Add(item.label, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(10));
			item.row->SetSizer(line);
			rows->Add(item.row, 0, wxEXPAND);
			auto *rule = new wxPanel(list, wxID_ANY, wxDefaultPosition, wxSize(1, 1));
			rule->SetBackgroundColour(kPanelBorder);
			rows->Add(rule, 0, wxEXPAND);
		}
		list->SetSizer(rows);
		return list;
	}

	void Section(wxString const& caption) {
		auto *line = new wxBoxSizer(wxHORIZONTAL);
		auto *label = DarkLabel(page, caption);
		label->SetFont(GetFont().Bold());
		line->Add(label, 0, wxRIGHT | wxALIGN_CENTER_VERTICAL, FromDIP(8));
		auto *rule = new wxPanel(page, wxID_ANY, wxDefaultPosition, wxSize(1, 1));
		rule->SetBackgroundColour(kPanelBorder);
		line->Add(rule, 1, wxALIGN_CENTER_VERTICAL);
		fields->Add(line, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, FromDIP(10));
	}

	wxBoxSizer *Row(wxString const& label) {
		auto *line = new wxBoxSizer(wxHORIZONTAL);
		auto *name = new wxStaticText(page, wxID_ANY, label, wxDefaultPosition,
			FromDIP(wxSize(110, -1)), wxALIGN_RIGHT | wxST_NO_AUTORESIZE);
		name->SetForegroundColour(kTextPrimary);
		line->Add(name, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(9));
		fields->Add(line, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, FromDIP(7));
		line->AddSpacer(FromDIP(2));
		return line;
	}

	void Changed() {
		auto& entry = entries[selected];
		if (entry.flag) {
			current.effects.*entry.flag = true;
			current.effects.enabled = true;
			entry.check->SetValue(true);
		}
		QueuePreview();
	}

	void Slider(wxString const& label, int& value, int minimum = 0, int maximum = 100, wxString const& unit = "%") {
		auto *line = Row(label);
		auto *slider = new EditorSlider(page, value, minimum, maximum);
		auto *number = new EditorNumber(page, minimum, maximum, value, wxSize(66, 22), unit);
		slider->SetName(label);
		number->SetName(label);
		slider->Bind(wxEVT_SLIDER, [this, &value, slider, number](wxCommandEvent&) {
			value = slider->GetValue();
			number->SetValue(value);
			Changed();
		});
		number->Bind(wxEVT_SPINCTRL, [this, &value, number, slider](wxSpinEvent&) {
			value = number->GetValue();
			slider->SetValue(value);
			Changed();
		});
		line->Add(slider, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(7));
		line->Add(number, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));
	}

	void Size(int& value, int minimum = 0) { Slider(_("Size"), value, minimum, 250, " px"); }
	void Opacity(int& value) { Slider(_("Opacity"), value); }
	void Distance(int& value) { Slider(_("Distance"), value, 0, 300, " px"); }

	template<typename Number>
	void Angle(Number& value) {
		auto *line = Row(_("Angle"));
		auto *dial = new wxPanel(page, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(42, 42)));
		dial->SetBackgroundStyle(wxBG_STYLE_PAINT);
		live_fields.push_back(dial);
		auto *number = new EditorNumber(page, -180, 180, static_cast<int>(value), wxSize(58, 22), wxString::FromUTF8("°"));
		dial->Bind(wxEVT_PAINT, [this, dial, &value](wxPaintEvent&) {
			wxAutoBufferedPaintDC dc(dial);
			ClearPanel(dc, page->GetBackgroundColour());
			wxPoint center(dial->GetClientSize().x / 2, dial->GetClientSize().y / 2);
			int radius = center.x - FromDIP(2);
			dc.SetBrush(wxBrush(kPanelBodyBg));
			dc.SetPen(wxPen(kTextMuted));
			dc.DrawCircle(center, radius);
			double rad = value * 3.141592653589793 / 180.;
			dc.SetPen(wxPen(kTextPrimary, FromDIP(2)));
			dc.DrawLine(center, center + wxPoint(static_cast<int>(std::lround(std::cos(rad) * radius)),
				-static_cast<int>(std::lround(std::sin(rad) * radius))));
			dc.SetBrush(wxBrush(kTextPrimary));
			dc.DrawCircle(center, FromDIP(2));
		});
		auto drag = [this, dial, number, &value](wxMouseEvent& e) {
			if (e.LeftDown()) dial->CaptureMouse();
			if (!dial->HasCapture()) return;
			int x = e.GetX() - dial->GetClientSize().x / 2;
			int y = dial->GetClientSize().y / 2 - e.GetY();
			double angle = std::atan2(y, x) * 180. / 3.141592653589793;
			if (e.ShiftDown()) angle = std::round(angle / 15.) * 15.;
			value = static_cast<Number>(std::lround(angle));
			number->SetValue(static_cast<int>(value));
			Changed();
		};
		dial->Bind(wxEVT_LEFT_DOWN, drag);
		dial->Bind(wxEVT_MOTION, drag);
		dial->Bind(wxEVT_LEFT_UP, [dial](wxMouseEvent&) { if (dial->HasCapture()) dial->ReleaseMouse(); });
		dial->Bind(wxEVT_MOUSE_CAPTURE_LOST, [](wxMouseCaptureLostEvent&) {});
		number->Bind(wxEVT_SPINCTRL, [this, number, &value](wxSpinEvent&) {
			value = static_cast<Number>(number->GetValue());
			Changed();
		});
		line->Add(dial, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(9));
		line->Add(number, 0, wxALIGN_CENTER_VERTICAL);
	}

	void Check(wxString const& title, bool& value) {
		auto *check = new EditorCheck(page, wxID_ANY, title);
		check->SetValue(value);
		check->Bind(wxEVT_CHECKBOX, [this, check, &value](wxCommandEvent&) {
			value = check->GetValue();
			Changed();
		});
		Row({})->Add(check);
	}

	EditorButton *Swatch(RGBA& color) {
		auto *button = new EditorButton(page, wxID_ANY, {}, ButtonStyle::Swatch, wxSize(44, 23));
		button->SetName(_("Select Color"));
		button->SetBackgroundColour(ToWx(color));
		button->Bind(wxEVT_BUTTON, [this, &color, button](wxCommandEvent&) {
			if (auto next = ShowPsColorPicker(this, _("Select Color"), color)) {
				color = *next;
				button->SetBackgroundColour(ToWx(color));
				button->Refresh(false);
				Changed();
			}
		});
		return button;
	}

	template<typename Enum>
	void Choice(wxString const& label, Enum& value, wxArrayString const& items, RGBA *color = nullptr) {
		auto *line = Row(label);
		auto *choice = new EditorChoice(page, items, FromDIP(wxSize(125, 23)));
		choice->SetSelection(static_cast<int>(value));
		choice->SetName(label);
		choice->Bind(wxEVT_COMBOBOX, [this, choice, &value](wxCommandEvent&) {
			value = static_cast<Enum>(choice->GetSelection());
			Changed();
		});
		line->Add(choice, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(7));
		if (color) line->Add(Swatch(*color), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));
		else line->AddSpacer(FromDIP(28));
	}

	void Colors(bool gradient) {
		auto *line = Row(gradient ? _("Gradient") : _("Pattern"));
		auto& fx = current.effects;
		auto *strip = new wxPanel(page, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(92, 24)));
		strip->SetBackgroundStyle(wxBG_STYLE_PAINT);
		live_fields.push_back(strip);
		strip->Bind(wxEVT_PAINT, [this, strip, gradient](wxPaintEvent&) {
			wxAutoBufferedPaintDC dc(strip);
			auto size = strip->GetClientSize();
			if (size.x <= 0 || size.y <= 0) return;
			auto fx = current.effects;
			fx.gradient_angle = 0;
			fx.gradient_scale = 100;
			fx.gradient_style = GradientStyle::Linear;
			LayerEffects::Paint paint(fx, {0, 0, size.x, size.y}, size.x, size.y);
			wxImage image(size.x, size.y);
			auto *dst = image.GetData();
			for (int y = 0; y < size.y; ++y) {
				for (int x = 0; x < size.x; ++x) {
					auto c = gradient ? paint.Gradient(x, y) : paint.Texture(x, y);
					*dst++ = c.r;
					*dst++ = c.g;
					*dst++ = c.b;
				}
			}
			dc.DrawBitmap(wxBitmap(image), 0, 0, false);
		});
		line->Add(Swatch(gradient ? fx.gradient_start : fx.pattern_fg), 0, wxRIGHT, FromDIP(4));
		line->Add(strip, 1, wxRIGHT, FromDIP(4));
		line->Add(Swatch(gradient ? fx.gradient_end : fx.pattern_bg), 0, wxRIGHT, FromDIP(8));
	}

	void BuildFields() {
		auto& fx = current.effects;
		auto effect = entries[selected].flag;
		if (!effect) {
			Section(_("General Blending"));
			Choice(_("Blend Mode"), current.mode, modes);
			Opacity(current.opacity);
			Section(_("Advanced Blending"));
			Slider(_("Fill Opacity"), current.fill);
			return;
		}
		Section(effect == &LayerEffects::gradient_overlay || effect == &LayerEffects::pattern_overlay ||
			effect == &LayerEffects::color_overlay ? _("Blending") : _("Structure"));
		if (effect == &LayerEffects::bevel) {
			Choice(_("Style"), fx.bevel_style, {_("Outer Bevel"), _("Inner Bevel"), _("Emboss"), _("Pillow Emboss"), _("Stroke Emboss")});
			Slider(_("Depth"), fx.bevel_depth, 1, 1000);
			Choice(_("Direction"), fx.bevel_down, {_("Up"), _("Down")});
			Size(fx.bevel_size, 1);
			Slider(_("Soften"), fx.bevel_soften, 0, 16, " px");
			Section(_("Shading"));
			Angle(fx.bevel_angle);
			Slider(_("Altitude"), fx.bevel_altitude, 0, 90, wxString::FromUTF8("°"));
			Choice(_("Highlight Mode"), fx.highlight_mode, modes, &fx.highlight_color);
			Opacity(fx.highlight_opacity);
			Choice(_("Shadow Mode"), fx.shade_mode, modes, &fx.shade_color);
			Opacity(fx.shade_opacity);
		}
		else if (effect == &LayerEffects::stroke) {
			Size(fx.stroke_size, 1);
			Choice(_("Position"), fx.stroke_pos, {_("Outside"), _("Inside"), _("Center")});
			Choice(_("Blend Mode"), fx.stroke_mode, modes);
			Opacity(fx.stroke_opacity);
			Section(_("Fill"));
			Row(_("Color"))->Add(Swatch(fx.stroke_color));
		}
		else if (effect == &LayerEffects::inner_shadow) {
			Choice(_("Blend Mode"), fx.inner_shadow_mode, modes, &fx.inner_shadow_color);
			Opacity(fx.inner_shadow_opacity);
			Angle(fx.inner_shadow_angle);
			Distance(fx.inner_shadow_distance);
			Slider(_("Choke"), fx.inner_shadow_choke);
			Size(fx.inner_shadow_size);
		}
		else if (effect == &LayerEffects::inner_glow) {
			Choice(_("Blend Mode"), fx.inner_glow_mode, modes, &fx.inner_glow_color);
			Opacity(fx.inner_glow_opacity);
			Section(_("Elements"));
			Choice(_("Source"), fx.inner_glow_center, {_("Edge"), _("Center")});
			Slider(_("Choke"), fx.inner_glow_choke);
			Size(fx.inner_glow_size);
		}
		else if (effect == &LayerEffects::satin) {
			Choice(_("Blend Mode"), fx.satin_mode, modes, &fx.satin_color);
			Opacity(fx.satin_opacity);
			Angle(fx.satin_angle);
			Distance(fx.satin_distance);
			Size(fx.satin_size);
			Check(_("Invert"), fx.satin_invert);
		}
		else if (effect == &LayerEffects::color_overlay) {
			Choice(_("Blend Mode"), fx.overlay_mode, modes, &fx.overlay_color);
			Opacity(fx.overlay_opacity);
		}
		else if (effect == &LayerEffects::gradient_overlay) {
			Choice(_("Blend Mode"), fx.gradient_mode, modes);
			Opacity(fx.gradient_opacity);
			Section(_("Gradient"));
			Colors(true);
			Check(_("Reverse"), fx.gradient_reverse);
			Choice(_("Style"), fx.gradient_style, {_("Linear"), _("Radial"), _("Angle"), _("Reflected"), _("Diamond")});
			Check(_("Align with Layer"), fx.gradient_align);
			Angle(fx.gradient_angle);
			Slider(_("Scale"), fx.gradient_scale, 1, 1000);
		}
		else if (effect == &LayerEffects::pattern_overlay) {
			Choice(_("Blend Mode"), fx.pattern_mode, modes);
			Opacity(fx.pattern_opacity);
			Section(_("Pattern"));
			Choice(_("Style"), fx.pattern, {_("Checkerboard"), _("Stripes"), _("Dots"), _("Grid"), _("Weave"), _("Noise")});
			Colors(false);
			Angle(fx.pattern_angle);
			Slider(_("Scale"), fx.pattern_scale, 1, 1000);
			Check(_("Link with Layer"), fx.pattern_link);
		}
		else if (effect == &LayerEffects::outer_glow) {
			Choice(_("Blend Mode"), fx.glow_mode, modes, &fx.glow_color);
			Opacity(fx.glow_opacity);
			Section(_("Elements"));
			Slider(_("Spread"), fx.glow_spread);
			Size(fx.glow_size);
		}
		else if (effect == &LayerEffects::drop_shadow) {
			Choice(_("Blend Mode"), fx.shadow_mode, modes, &fx.shadow_color);
			Opacity(fx.shadow_opacity);
			Angle(fx.shadow_angle);
			Distance(fx.shadow_distance);
			Slider(_("Spread"), fx.shadow_spread);
			Size(fx.shadow_size);
		}
	}

public:
	LayerStyleDialog(wxWindow *parent, Layer& active, PreviewRefreshFn const& on_preview)
	: wxDialog(parent, wxID_ANY, _("Layer Style"), wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER)
	, layer(active), original(active), current(active), refresh(on_preview), preview_timer(this) {
		ApplyDarkDialogTheme(this);
		SetFont(EditorFont(this, 12));
		for (int i = 0; i < static_cast<int>(BlendMode::Count); ++i)
			modes.Add(BlendModeName(static_cast<BlendMode>(i)));
		auto *root = new wxBoxSizer(wxHORIZONTAL);
		auto *list = BuildEffectList();
		root->Add(list, 0, wxEXPAND | wxALL, FromDIP(11));
		page = new wxScrolledWindow(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxVSCROLL | wxBORDER_NONE);
		page->SetBackgroundColour(kPanelRowAlt);
		page->SetScrollRate(0, FromDIP(12));
		root->Add(page, 1, wxEXPAND | wxTOP | wxBOTTOM, FromDIP(11));
		auto *actions = new wxBoxSizer(wxVERTICAL);
		auto *ok = PsButton(this, wxID_OK, _("OK"));
		ok->SetDefault();
		ok->SetFont(GetFont().Bold());
		actions->Add(ok, 0, wxEXPAND | wxBOTTOM, FromDIP(8));
		actions->Add(PsButton(this, wxID_CANCEL, _("Cancel")), 0, wxEXPAND | wxBOTTOM, FromDIP(8));
		auto *reset = PsButton(this, wxID_ANY, _("Reset"));
		reset->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
			current = original;
			Select(selected);
			QueuePreview();
		});
		actions->Add(reset, 0, wxEXPAND | wxBOTTOM, FromDIP(12));
		preview = new EditorCheck(this, wxID_ANY, _("Preview"));
		preview->SetValue(true);
		preview->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) {
			preview_timer.Stop();
			Apply(preview->GetValue() ? current : original);
		});
		actions->Add(preview, 0, wxALIGN_CENTER_HORIZONTAL | wxBOTTOM, FromDIP(10));
		sample = new wxPanel(this, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(90, 90)));
		sample->SetBackgroundStyle(wxBG_STYLE_PAINT);
		sample->Bind(wxEVT_PAINT, [this](wxPaintEvent&) { PaintSample(); });
		actions->Add(sample, 0, wxALIGN_CENTER_HORIZONTAL | wxLEFT | wxRIGHT, FromDIP(6));
		root->Add(actions, 0, wxALL, FromDIP(14));
		Bind(wxEVT_TIMER, [this](wxTimerEvent&) {
			if (!finished && preview->GetValue()) Apply(current);
		}, preview_timer.GetId());
		SetSizer(root);
		auto area = wxDisplay(parent).GetClientArea();
		SetClientSize(std::min(FromDIP(734), area.width - FromDIP(32)), std::min(FromDIP(476), area.height - FromDIP(56)));
		SetMinSize(FromDIP(wxSize(655, 394)));
		for (size_t i = 1; i < entries.size(); ++i) {
			if (current.effects.*entries[i].flag) {
				selected = i;
				break;
			}
		}
		Select(selected);
		CenterOnParent();
	}

	bool Edit() {
		bool accept = ShowModal() == wxID_OK;
		finished = true;
		preview_timer.Stop();
		Apply(accept ? current : original);
		return accept && current != original;
	}
};

} // namespace

bool ShowLayerStylesDialog(wxWindow *parent, Document& doc, PreviewRefreshFn const& on_preview) {
	auto *layer = doc.ActiveLayer();
	if (!layer || layer->is_group || layer->is_reference || layer->IsAdjustment()) return false;
	LayerStyleDialog dialog(parent, *layer, on_preview);
	if (!dialog.Edit()) return false;
	doc.PushHistory("Layer Style");
	return true;
}

// ============================================================================
// Image Size & Canvas Size Dialogs
// ============================================================================
namespace {

// The preview uses a bounded copy of the current display. Nothing in the
// document or its undo history changes while a field is being edited.
class GeometryPreview final : public wxPanel {
	wxBitmap image;
	wxSize output;
	wxRect content;
	std::optional<RGBA> fill;
	double radians = 0;
	ResampleMethod method = ResampleMethod::Bicubic;

	void Paint(wxPaintEvent&) {
		wxAutoBufferedPaintDC dc(this);
		ClearPanel(dc, kPasteboardBg);
		if (!image.IsOk() || output.x <= 0 || output.y <= 0) return;
		auto size = GetClientSize();
		int pad = FromDIP(12);
		double scale = std::min(double(size.x - pad * 2) / output.x, double(size.y - pad * 2) / output.y);
		if (scale <= 0) return;
		int w = std::max(1, int(std::lround(output.x * scale)));
		int h = std::max(1, int(std::lround(output.y * scale)));
		wxRect area((size.x - w) / 2, (size.y - h) / 2, w, h);
		dc.SetClippingRegion(area);
		if (fill) {
			dc.SetBrush(wxBrush(ToWx(*fill)));
			dc.DrawRectangle(area);
		}
		else {
			int tile = FromDIP(6);
			dc.SetBrush(*wxWHITE_BRUSH);
			dc.DrawRectangle(area);
			dc.SetBrush(wxBrush(wxColour(204, 204, 204)));
			for (int y = 0; y < h; y += tile)
				for (int x = (y / tile % 2) * tile; x < w; x += 2 * tile)
					dc.DrawRectangle(area.x + x, area.y + y, tile, tile);
		}
		auto gc = std::unique_ptr<wxGraphicsContext>(wxGraphicsContext::CreateFromUnknownDC(dc));
		if (!gc) return;
		gc->Clip(area.x, area.y, w, h);
		gc->SetInterpolationQuality(method == ResampleMethod::Nearest ? wxINTERPOLATION_NONE : wxINTERPOLATION_GOOD);
		gc->Translate(area.x + w * .5, area.y + h * .5);
		gc->Rotate(radians);
		double sx = double(w) / output.x, sy = double(h) / output.y;
		double x = radians ? -content.width * .5 : content.x - output.x * .5;
		double y = radians ? -content.height * .5 : content.y - output.y * .5;
		gc->DrawBitmap(image, x * sx, y * sy, content.width * sx, content.height * sy);
	}
public:
	GeometryPreview(wxWindow *parent, wxImage const& display, int side)
	: wxPanel(parent, wxID_ANY, wxDefaultPosition, parent->FromDIP(wxSize(side, side))) {
		SetMinSize(GetSize());
		SetBackgroundStyle(wxBG_STYLE_PAINT);
		if (display.IsOk()) {
			int w = display.GetWidth(), h = display.GetHeight();
			double scale = double(FromDIP(side * 2)) / std::max(w, h);
			if (scale < 1) image = wxBitmap(display.Scale(std::max(1, int(w * scale)),
				std::max(1, int(h * scale)), wxIMAGE_QUALITY_BILINEAR));
			else image = wxBitmap(display);
		}
		Bind(wxEVT_PAINT, &GeometryPreview::Paint, this);
	}
	void UpdateLayout(wxSize target, wxRect rect, std::optional<RGBA> color = {}, double angle = 0,
		ResampleMethod sampling = ResampleMethod::Bicubic) {
		output = target;
		content = rect;
		fill = color;
		radians = angle;
		method = sampling;
		Refresh(false);
	}
};

wxTextCtrl *DimensionField(wxWindow *parent, wxString const& label) {
	auto *field = new wxTextCtrl(parent, wxID_ANY, {}, wxDefaultPosition,
		parent->FromDIP(wxSize(94, 24)), wxBORDER_NONE | wxTE_RIGHT);
	field->SetMargins(parent->FromDIP(6), parent->FromDIP(4));
	field->SetBackgroundColour(kInputBg);
	field->SetForegroundColour(kTextPrimary);
	field->SetName(label);
	return field;
}

wxButton *GeometryButtons(wxDialog& dialog, wxBoxSizer *column, wxButton *reset = nullptr) {
	auto *buttons = new wxBoxSizer(wxHORIZONTAL);
	if (reset) buttons->Add(reset, 0, wxALIGN_CENTER_VERTICAL);
	buttons->AddStretchSpacer();
	auto *ok = PsButton(&dialog, wxID_OK, _("OK"), true);
	ok->SetDefault();
	buttons->Add(ok, 0, wxRIGHT, dialog.FromDIP(6));
	buttons->Add(PsButton(&dialog, wxID_CANCEL, _("Cancel")));
	column->Add(buttons, 0, wxEXPAND | wxTOP, dialog.FromDIP(16));
	return ok;
}

wxString PixelDimensions(wxSize size) {
	return wxString::Format(wxString::FromUTF8("%d × %d px"), size.x, size.y);
}

void GeometryError(wxWindow *parent, wxString const& title) {
	wxMessageBox(_("The image or a retained layer is too large."), title, wxOK | wxICON_WARNING, parent);
}

class SizeDialog final : public wxDialog {
	enum Extension { Transparent, Foreground, Background, White, Black, Gray, Custom };
	Document& doc;
	bool canvas;
	wxSize original, script_size;
	GeometryPreview *preview;
	wxStaticText *dimensions;
	wxButton *ok;
	wxTextCtrl *width, *height, *resolution = nullptr;
	EditorChoice *width_unit, *height_unit, *resolution_unit = nullptr, *method = nullptr;
	EditorCheck *linked = nullptr, *resample = nullptr, *scale_styles = nullptr, *relative = nullptr;
	RulerUnit unit = RulerUnit::Pixels;
	std::array<EditorButton *, 9> anchors{};
	int anchor = 4;
	EditorChoice *extension = nullptr;
	EditorButton *swatch = nullptr;
	int extension_mode = Transparent;
	RGBA foreground, background, custom;

	bool Relative() const { return canvas && relative->GetValue(); }
	bool FixedPixels() const { return !canvas && !resample->GetValue(); }
	bool Physical() const { return unit != RulerUnit::Pixels && unit != RulerUnit::Percent; }
	double ResolutionScale() const { return resolution_unit->GetSelection() ? 2.54 : 1.; }
	int Resolution() const {
		if (canvas) return doc.dpi;
		double dpi = ReadDimension(resolution).value_or(0) * ResolutionScale();
		if (dpi < .99999 || dpi > 1200.00001) return 0;
		return int(std::lround(dpi));
	}
	void SetResolution(int dpi) {
		resolution->ChangeValue(FormatDimension(dpi / ResolutionScale()));
	}
	int Pixels(wxTextCtrl *field, int extent) const {
		auto value = ReadDimension(field);
		if (!value) return 0;
		double pixels = *value * PixelsPerUnit(unit, extent, Resolution());
		if (Relative()) pixels += extent;
		if (pixels < .5 || pixels >= 8192.5) return 0;
		return int(std::lround(pixels));
	}
	wxSize Target() const {
		if (FixedPixels()) return original;
		return {Pixels(width, original.x), Pixels(height, original.y)};
	}
	void WriteSize(wxSize size, wxTextCtrl *except = nullptr) {
		if (Relative()) size -= original;
		int dpi = Resolution();
		if (!dpi) dpi = doc.dpi;
		if (width != except) width->ChangeValue(FormatDimension(size.x / PixelsPerUnit(unit, original.x, dpi)));
		if (height != except) height->ChangeValue(FormatDimension(size.y / PixelsPerUnit(unit, original.y, dpi)));
	}
	void UpdateFields() {
		auto target = Target();
		if (!Resolution() || target.x < 1 || target.y < 1) {
			dimensions->SetLabel(Resolution() ? _("Enter a size from 1 to 8192 pixels.") : _("Enter a resolution from 1 to 1200 ppi."));
			ok->Disable();
			return;
		}
		ok->Enable();
		dimensions->SetLabel(PixelDimensions(original) + wxString::FromUTF8("  →  ") + PixelDimensions(target));
		if (canvas) {
			int dx = CanvasOffset(target.x - original.x, anchor % 3 - 1);
			int dy = CanvasOffset(target.y - original.y, anchor / 3 - 1);
			preview->UpdateLayout(target, wxRect(wxPoint(dx, dy), original), Fill());
		}
		else preview->UpdateLayout(target, wxRect(target), {}, 0, static_cast<ResampleMethod>(method->GetSelection()));
	}
	void ChangeUnit(RulerUnit next, wxSize size) {
		unit = next;
		width_unit->SetSelection(int(unit));
		height_unit->SetSelection(int(unit));
		width->Enable(!FixedPixels() || Physical());
		height->Enable(width->IsEnabled());
		if (size.x < 1 || size.y < 1) size = original;
		WriteSize(size);
		UpdateFields();
	}
	void Edited(wxTextCtrl *field) {
		if (canvas) return UpdateFields();
		bool wide = field == width;
		int extent = wide ? original.x : original.y;
		auto value = ReadDimension(field).value_or(0);
		if (FixedPixels()) {
			// Editing either print dimension updates the density and the other
			// dimension. Pixel counts stay tied to the source document.
			double dpi = value > 0 ? extent / (value * PixelsPerUnit(unit, extent, 1)) : 0;
			if (dpi < .5 || dpi >= 1200.5) resolution->ChangeValue({});
			else {
				SetResolution(int(std::lround(dpi)));
				WriteSize(original, field);
			}
		}
		else if (linked->GetValue() && value > 0 && Pixels(field, extent)) {
			auto *other = wide ? height : width;
			int other_extent = wide ? original.y : original.x;
			if (unit != RulerUnit::Percent) value = value * other_extent / extent;
			if (unit == RulerUnit::Pixels) value = std::max(1., std::round(value));
			other->ChangeValue(FormatDimension(value));
		}
		UpdateFields();
	}
	void AddDimension(wxSizer *grid, wxString const& label, wxTextCtrl *&field, EditorChoice *&units) {
		grid->Add(DarkLabel(this, label), 0, wxALIGN_CENTER_VERTICAL | wxALIGN_RIGHT);
		field = DimensionField(this, label);
		grid->Add(field, 0, wxEXPAND);
		units = new EditorChoice(this, RulerUnitNames(), FromDIP(wxSize(142, 24)));
		grid->Add(units, 1, wxEXPAND);
		units->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent& event) {
			ChangeUnit(static_cast<RulerUnit>(event.GetSelection()), Target());
		});
		field->Bind(wxEVT_TEXT, [this, field](wxCommandEvent&) { Edited(field); });
		field->Bind(wxEVT_KILL_FOCUS, [this](wxFocusEvent& event) {
			if (FixedPixels() && Resolution()) WriteSize(original);
			event.Skip();
		});
	}
	void AddImageOptions(wxBoxSizer *column, wxFlexGridSizer *grid) {
		grid->Add(DarkLabel(this, _("Resolution")), 0, wxALIGN_CENTER_VERTICAL | wxALIGN_RIGHT);
		resolution = DimensionField(this, _("Resolution"));
		grid->Add(resolution, 0, wxEXPAND);
		resolution_unit = new EditorChoice(this, {_("Pixels/Inch"), _("Pixels/Centimeter")}, FromDIP(wxSize(142, 24)));
		grid->Add(resolution_unit, 0, wxEXPAND);
		resolution->Bind(wxEVT_TEXT, [this](wxCommandEvent&) {
			if (FixedPixels() && Resolution()) WriteSize(original);
			UpdateFields();
		});
		resolution_unit->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) {
			double old_scale = resolution_unit->GetSelection() ? 1. : 2.54;
			double dpi = ReadDimension(resolution).value_or(0) * old_scale;
			SetResolution(dpi >= .99999 && dpi <= 1200.00001 ? int(std::lround(dpi)) : doc.dpi);
			UpdateFields();
		});
		linked = new EditorCheck(this, wxID_ANY, _("Constrain Proportions"));
		linked->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) { Edited(width); });
		column->Add(linked, 0, wxTOP, FromDIP(11));
		auto *row = new wxBoxSizer(wxHORIZONTAL);
		resample = new EditorCheck(this, wxID_ANY, _("Resample"));
		row->Add(resample, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(10));
		method = new EditorChoice(this, {_("Nearest Neighbor"), _("Bilinear"), _("Bicubic")}, FromDIP(wxSize(162, 24)));
		method->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) { UpdateFields(); });
		row->Add(method, 1, wxALIGN_CENTER_VERTICAL);
		column->Add(row, 0, wxEXPAND | wxTOP, FromDIP(10));
		scale_styles = new EditorCheck(this, wxID_ANY, _("Scale Styles"));
		column->Add(scale_styles, 0, wxTOP, FromDIP(10));
		resample->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) {
			if (FixedPixels()) linked->SetValue(true);
			EnableResampling();
			ChangeUnit(FixedPixels() && !Physical() ? RulerUnit::Centimeters : unit, original);
		});
	}
	void EnableResampling() {
		linked->Enable(!FixedPixels());
		method->Enable(!FixedPixels());
		scale_styles->Enable(!FixedPixels());
	}
	std::optional<RGBA> Fill() const {
		switch (extension_mode) {
		case Foreground: return foreground;
		case Background: return background;
		case White: return RGBA{255, 255, 255};
		case Black: return RGBA{0, 0, 0};
		case Gray: return RGBA{128, 128, 128};
		case Custom: return custom;
		default: return {};
		}
	}
	void ChangeFill(int selection) {
		if (selection == Custom) {
			auto color = ShowPsColorPicker(this, _("Canvas Extension"), Fill().value_or(custom));
			if (!color) {
				extension->SetSelection(extension_mode);
				return;
			}
			custom = *color;
		}
		extension_mode = selection;
		extension->SetSelection(selection);
		swatch->SetBackgroundColour(ToWx(Fill().value_or(custom)));
		swatch->Refresh(false);
		UpdateFields();
	}
	void SelectAnchor(int index) {
		anchor = index;
		// Show the directions in which the original canvas will extend.
		constexpr const char *arrows[] = {"↖", "↑", "↗", "←", "●", "→", "↙", "↓", "↘"};
		for (int i = 0; i < 9; ++i) {
			int dx = i % 3 - index % 3, dy = i / 3 - index / 3;
			bool adjacent = std::abs(dx) <= 1 && std::abs(dy) <= 1;
			auto *button = anchors[i];
			button->SetBackgroundColour(i == index ? kAccentBlue : kInputBg);
			button->SetLabel(adjacent ? wxString::FromUTF8(arrows[4 + dy * 3 + dx]) : wxString());
			button->Refresh(false);
		}
		UpdateFields();
	}
	void AddCanvasOptions(wxBoxSizer *column) {
		relative = new EditorCheck(this, wxID_ANY, _("Relative"));
		relative->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) {
			// Preserve the requested result when switching to and from deltas.
			for (auto *field : {width, height}) {
				int extent = field == width ? original.x : original.y;
				double base = extent / PixelsPerUnit(unit, extent, doc.dpi);
				double value = ReadDimension(field).value_or(Relative() ? base : 0.);
				field->ChangeValue(FormatDimension(value + (Relative() ? -base : base)));
			}
			UpdateFields();
		});
		column->Add(relative, 0, wxTOP, FromDIP(10));
		auto *row = new wxBoxSizer(wxHORIZONTAL);
		row->Add(DarkLabel(this, _("Anchor:")), 0, wxALIGN_CENTER_VERTICAL);
		row->AddStretchSpacer();
		auto *grid = new wxGridSizer(3, 3, FromDIP(2), FromDIP(2));
		wxString labels[] = {_("Top Left"), _("Top Center"), _("Top Right"), _("Center Left"), _("Center"),
			_("Center Right"), _("Bottom Left"), _("Bottom Center"), _("Bottom Right")};
		for (int i = 0; i < 9; ++i) {
			auto *button = new EditorButton(this, wxID_ANY, {}, ButtonStyle::Tool, wxSize(27, 27));
			button->SetName(labels[i]);
			button->SetToolTip(labels[i]);
			button->SetFont(EditorFont(this, 15));
			button->Bind(wxEVT_BUTTON, [this, i](wxCommandEvent&) { SelectAnchor(i); });
			anchors[i] = button;
			grid->Add(button);
		}
		row->Add(grid);
		row->AddStretchSpacer(2);
		column->Add(row, 0, wxEXPAND | wxTOP, FromDIP(7));
		auto *colors = new wxBoxSizer(wxHORIZONTAL);
		colors->Add(DarkLabel(this, _("Canvas extension color:")), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(7));
		extension = new EditorChoice(this, {_("Transparent"), _("Foreground Color"), _("Background Color"),
			_("White"), _("Black"), _("50% Gray"), _("Custom")}, FromDIP(wxSize(144, 24)));
		extension->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent& event) { ChangeFill(event.GetSelection()); });
		colors->Add(extension, 1, wxRIGHT, FromDIP(5));
		swatch = new EditorButton(this, wxID_ANY, {}, ButtonStyle::Swatch, wxSize(26, 24));
		swatch->SetToolTip(_("Color Picker (Background Color)"));
		swatch->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { ChangeFill(Custom); });
		colors->Add(swatch);
		column->Add(colors, 0, wxEXPAND | wxTOP, FromDIP(12));
	}
	void FitScript() {
		auto size = script_size;
		if (!canvas) {
			resample->SetValue(true);
			EnableResampling();
			if (linked->GetValue()) {
				double factor = std::min(double(size.x) / original.x, double(size.y) / original.y);
				size = {std::max(1, int(std::lround(original.x * factor))), std::max(1, int(std::lround(original.y * factor)))};
			}
		}
		ChangeUnit(RulerUnit::Pixels, size);
	}
	void Reset() {
		if (canvas) {
			relative->SetValue(false);
			custom = background;
			SelectAnchor(4);
			ChangeFill(Transparent);
		}
		else {
			resolution_unit->SetSelection(0);
			SetResolution(doc.dpi);
			linked->SetValue(true);
			resample->SetValue(true);
			method->SetSelection(int(ResampleMethod::Bicubic));
			scale_styles->SetValue(true);
			EnableResampling();
		}
		ChangeUnit(RulerUnit::Pixels, original);
		width->SetFocus();
		width->SelectAll();
	}
public:
	SizeDialog(wxWindow *parent, Document& document, wxImage const& display, wxSize script,
		bool adjust_canvas, RGBA fg = {}, RGBA bg = {})
	: wxDialog(parent, wxID_ANY, adjust_canvas ? _("Canvas Size") : _("Image Size"))
	, doc(document), canvas(adjust_canvas), original(doc.width, doc.height), script_size(script)
	, foreground(fg), background(bg), custom(bg) {
		ApplyDarkDialogTheme(this);
		auto *root = new wxBoxSizer(wxHORIZONTAL);
		preview = new GeometryPreview(this, display, canvas ? 286 : 266);
		root->Add(preview, 1, wxALL | wxEXPAND, FromDIP(14));
		auto *column = new wxBoxSizer(wxVERTICAL);
		dimensions = new wxStaticText(this, wxID_ANY, {}, wxDefaultPosition,
			FromDIP(wxSize(328, 22)), wxST_NO_AUTORESIZE);
		dimensions->SetForegroundColour(kTextPrimary);
		dimensions->SetFont(EditorFont(this, 12).Bold());
		column->Add(dimensions, 0, wxEXPAND | wxBOTTOM, FromDIP(5));
		auto *fit = new EditorButton(this, wxID_ANY, wxString::Format(_("Fit to Script (%d x %d)"), script.x, script.y), ButtonStyle::Tool);
		fit->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { FitScript(); });
		fit->Enable(script.x > 0 && script.y > 0 && script.x <= 8192 && script.y <= 8192);
		column->Add(fit, 0, wxEXPAND | wxBOTTOM, FromDIP(13));
		auto *grid = new wxFlexGridSizer(3, FromDIP(7), FromDIP(8));
		grid->AddGrowableCol(2);
		AddDimension(grid, _("Width"), width, width_unit);
		AddDimension(grid, _("Height"), height, height_unit);
		column->Add(grid, 0, wxEXPAND);
		if (canvas) AddCanvasOptions(column);
		else AddImageOptions(column, grid);
		column->AddStretchSpacer();
		auto *reset = new EditorButton(this, wxID_ANY, _("Reset"), ButtonStyle::Tool);
		reset->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { Reset(); });
		ok = GeometryButtons(*this, column, reset);
		root->Add(column, 0, wxEXPAND | wxTOP | wxRIGHT | wxBOTTOM, FromDIP(16));
		SetSizerAndFit(root);
		CenterOnParent();
		Reset();
	}
	bool Apply() {
		if (ShowModal() != wxID_OK || !ok->IsEnabled()) return false;
		auto size = Target();
		int dpi = Resolution();
		if (size == original && dpi == doc.dpi) return false;
		bool percent = unit == RulerUnit::Percent && !FixedPixels();
		auto values = Relative() ? size - original : size;
		if (percent) {
			values.x = int(std::lround(*ReadDimension(width) * ActionPercentScale));
			values.y = int(std::lround(*ReadDimension(height) * ActionPercentScale));
		}
		if (canvas) {
			int ax = anchor % 3 - 1, ay = anchor / 3 - 1;
			auto fill = Fill();
			if (!doc.ResizeCanvas(size.x, size.y, ax, ay, fill, from_wx(_("Canvas Extension")))) {
				GeometryError(GetParent(), GetTitle());
				return false;
			}
			RGBA color = fill.value_or(RGBA{});
			CaptureActionParameters({values.x, values.y, ax, ay, fill.has_value(),
				color.r, color.g, color.b, color.a, Relative(), percent});
		}
		else {
			int filter = method->GetSelection();
			bool styles = scale_styles->GetValue() && !FixedPixels();
			if (dpi == doc.dpi) dpi = 0;
			if (!doc.ResizeImage(size.x, size.y, static_cast<ResampleMethod>(filter), dpi, styles)) {
				GeometryError(GetParent(), GetTitle());
				return false;
			}
			CaptureActionParameters({values.x, values.y, filter, dpi, styles, !FixedPixels(), percent});
		}
		return true;
	}
};

} // namespace

bool ShowImageSizeDialog(wxWindow *parent, Document& doc, wxImage const& display, wxSize script) {
	return SizeDialog(parent, doc, display, script, false).Apply();
}

bool ShowCanvasSizeDialog(wxWindow *parent, Document& doc, wxImage const& display, wxSize script, RGBA fg, RGBA bg) {
	return SizeDialog(parent, doc, display, script, true, fg, bg).Apply();
}

bool ShowCanvasRotationDialog(wxWindow *parent, Document& doc, wxImage const& display) {
	wxDialog dialog(parent, wxID_ANY, _("Rotate Canvas"));
	ApplyDarkDialogTheme(&dialog);
	auto *root = new wxBoxSizer(wxHORIZONTAL);
	int padding = dialog.FromDIP(15);
	auto *preview = new GeometryPreview(&dialog, display, 200);
	root->Add(preview, 1, wxALL | wxEXPAND, padding);
	auto *column = new wxBoxSizer(wxVERTICAL);
	auto *dimensions = new wxStaticText(&dialog, wxID_ANY, {}, wxDefaultPosition,
		dialog.FromDIP(wxSize(232, 22)), wxST_NO_AUTORESIZE);
	dimensions->SetFont(EditorFont(&dialog, 12).Bold());
	column->Add(dimensions, 0, wxEXPAND | wxBOTTOM, padding);
	auto *row = new wxBoxSizer(wxHORIZONTAL);
	row->Add(DarkLabel(&dialog, _("Angle")), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, padding);
	auto *angle = DimensionField(&dialog, _("Angle"));
	row->Add(angle, 1, wxEXPAND);
	row->Add(DarkLabel(&dialog, wxString::FromUTF8("°")), 0, wxALIGN_CENTER_VERTICAL | wxLEFT, dialog.FromDIP(4));
	column->Add(row, 0, wxEXPAND | wxBOTTOM, dialog.FromDIP(9));
	auto *direction = new EditorChoice(&dialog, {_("Clockwise"), _("Counterclockwise")}, dialog.FromDIP(wxSize(195, 24)));
	column->Add(direction, 0, wxEXPAND | wxBOTTOM, padding);
	auto *expand = new EditorCheck(&dialog, wxID_ANY, _("Expand Canvas"));
	expand->SetValue(true);
	column->Add(expand);
	column->AddStretchSpacer();
	auto *ok = GeometryButtons(dialog, column);
	root->Add(column, 0, wxEXPAND | wxTOP | wxRIGHT | wxBOTTOM, padding);
	int initial = int(std::lround(StraightenAngle(doc.measurements.line) * 18000 / std::numbers::pi));
	direction->SetSelection(initial < 0);
	angle->ChangeValue(FormatDimension(std::abs(initial) / 100.));
	int hundredths = 0;
	auto refresh = [&] {
		double value = ReadDimension(angle).value_or(-1);
		if (value < 0 || value > 360) {
			ok->Disable();
			dimensions->SetLabel(_("Enter an angle from 0 to 360 degrees."));
			return;
		}
		hundredths = int(std::lround(value * 100)) * (direction->GetSelection() ? -1 : 1);
		double radians = hundredths * std::numbers::pi / 18000;
		CanvasRotation transform(doc.width, doc.height, radians, expand->GetValue());
		wxSize size(transform.width, transform.height);
		bool valid = size.x <= 8192 && size.y <= 8192;
		ok->Enable(valid);
		dimensions->SetLabel(valid ? PixelDimensions(size) : _("Enter a size from 1 to 8192 pixels."));
		preview->UpdateLayout(size, wxRect(0, 0, doc.width, doc.height), {}, radians);
	};
	angle->Bind(wxEVT_TEXT, [&](wxCommandEvent&) { refresh(); });
	direction->Bind(wxEVT_COMBOBOX, [&](wxCommandEvent&) { refresh(); });
	expand->Bind(wxEVT_CHECKBOX, [&](wxCommandEvent&) { refresh(); });
	refresh();
	dialog.SetSizerAndFit(root);
	dialog.CenterOnParent();
	angle->SetFocus();
	angle->SelectAll();
	if (dialog.ShowModal() != wxID_OK || !ok->IsEnabled() || !(hundredths % 36000)) return false;
	if (!doc.RotateCanvas(hundredths * std::numbers::pi / 18000, expand->GetValue())) {
		GeometryError(parent, dialog.GetTitle());
		return false;
	}
	CaptureActionParameters({hundredths, expand->GetValue()});
	return true;
}

bool ShowTrimDialog(wxWindow *parent, Document& doc) {
	wxDialog dialog(parent, wxID_ANY, _("Trim"));
	ApplyDarkDialogTheme(&dialog);
	int padding = dialog.FromDIP(15);
	auto *root = new wxBoxSizer(wxVERTICAL);
	auto *column = new wxBoxSizer(wxVERTICAL);
	column->Add(DarkLabel(&dialog, _("Based On")), 0, wxBOTTOM, dialog.FromDIP(6));
	auto *source = new EditorChoice(&dialog, {_("Transparent Pixels"), _("Top Left Pixel Color"),
		_("Bottom Right Pixel Color")}, dialog.FromDIP(wxSize(244, 24)));
	column->Add(source, 0, wxEXPAND | wxBOTTOM, padding);
	column->Add(DarkLabel(&dialog, _("Trim Away")), 0, wxBOTTOM, dialog.FromDIP(6));
	auto *grid = new wxGridSizer(2, 2, dialog.FromDIP(6), padding);
	std::array<EditorCheck *, 4> sides;
	wxString labels[] = {_("Top"), _("Bottom"), _("Left"), _("Right")};
	for (size_t i = 0; i < sides.size(); ++i) {
		sides[i] = new EditorCheck(&dialog, wxID_ANY, labels[i]);
		sides[i]->SetValue(true);
		grid->Add(sides[i]);
	}
	column->Add(grid, 0, wxEXPAND);
	auto *ok = GeometryButtons(dialog, column);
	for (auto *side : sides) side->Bind(wxEVT_CHECKBOX, [&](wxCommandEvent&) {
		ok->Enable(std::any_of(sides.begin(), sides.end(), [](auto *item) { return item->GetValue(); }));
	});
	root->Add(column, 0, wxALL | wxEXPAND, padding);
	dialog.SetSizerAndFit(root);
	dialog.CenterOnParent();
	if (dialog.ShowModal() != wxID_OK || !ok->IsEnabled()) return false;
	int mode = source->GetSelection();
	bool top = sides[0]->GetValue(), bottom = sides[1]->GetValue();
	bool left = sides[2]->GetValue(), right = sides[3]->GetValue();
	if (!doc.Trim(static_cast<Document::TrimSource>(mode), top, bottom, left, right)) {
		GeometryError(parent, dialog.GetTitle());
		return false;
	}
	CaptureActionParameters({mode, top, bottom, left, right});
	return true;
}

std::optional<int> ShowPixelAmountDialog(wxWindow *parent, wxString const& title,
	wxString const& label, int def_val, int min_v, int max_v) {
	wxDialog dlg(parent, wxID_ANY, title, wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE);
	ApplyDarkDialogTheme(&dlg);
	auto *root = new wxBoxSizer(wxVERTICAL);
	int val = def_val;
	root->Add(MakeSliderRow(&dlg, label, min_v, max_v, def_val, [&](int v) { val = v; }).sizer, 0, wxEXPAND | wxALL, 12);
	auto *foot = new wxBoxSizer(wxHORIZONTAL);
	auto *ok_btn = PsButton(&dlg, wxID_OK, _("OK"), true);
	auto *cancel_btn = PsButton(&dlg, wxID_CANCEL, _("Cancel"));
	ok_btn->SetDefault();
	foot->AddStretchSpacer(1);
	foot->Add(ok_btn, 0, wxRIGHT, 6);
	foot->Add(cancel_btn, 0);
	root->Add(foot, 0, wxEXPAND | wxALL, 12);
	dlg.SetSizerAndFit(root);
	dlg.CenterOnParent();
	if (dlg.ShowModal() == wxID_OK) {
		CaptureActionParameters({val});
		return val;
	}
	return std::nullopt;
}

} // namespace image_editor::ui
