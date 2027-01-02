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

#pragma once

#include "image_editor_doc.h"

#include <wx/bmpbndl.h>
#include <wx/colour.h>
#include <wx/intl.h>
#include <wx/string.h>
#include <wx/window.h>

#ifdef __WXMSW__
#include <windows.h>
#endif

namespace image_editor::ui {

// Adobe Photoshop 2027 Dark Theme Palette (sampled directly from PS 2027 UI)
inline const wxColour kHomeBg(0x1E, 0x1E, 0x1E);
inline const wxColour kHomeHeaderBg(0x32, 0x32, 0x32);
inline const wxColour kModalBg(0x25, 0x25, 0x25);
inline const wxColour kModalCardBg(0x2C, 0x2C, 0x2C);
inline const wxColour kModalCardHover(0x36, 0x36, 0x36);

inline const wxColour kMenuBarBg(0x53, 0x53, 0x53);
inline const wxColour kOptionsBarBg(0x53, 0x53, 0x53);
inline const wxColour kDocTabBarBg(0x42, 0x42, 0x42);
inline const wxColour kDocTabActiveBg(0x53, 0x53, 0x53);
inline const wxColour kToolbarBg(0x53, 0x53, 0x53);
inline const wxColour kToolActiveBg(0x38, 0x38, 0x38);
inline const wxColour kToolHoverBg(0x5F, 0x5F, 0x5F);

inline const wxColour kRulerBg(0x47, 0x47, 0x47);
inline const wxColour kRulerTick(0x8E, 0x8E, 0x8E);
inline const wxColour kRulerText(0xBC, 0xBC, 0xBC);
inline const wxColour kPasteboardBg(0x28, 0x28, 0x28);

inline const wxColour kPanelHeaderBg(0x42, 0x42, 0x42);
inline const wxColour kPanelBodyBg(0x4D, 0x4D, 0x4D);
inline const wxColour kPanelRowAlt(0x47, 0x47, 0x47);
inline const wxColour kPanelRowSel(0x6B, 0x6B, 0x6B);
inline const wxColour kPanelBorder(0x38, 0x38, 0x38);
inline const wxColour kInputBg(0x30, 0x30, 0x30);
inline const wxColour kInputBorder(0x47, 0x47, 0x47);
inline const wxColour kStatusBarBg(0x4A, 0x4A, 0x4A);

inline const wxColour kTextPrimary(0xE6, 0xE6, 0xE6);
inline const wxColour kTextMuted(0xB4, 0xB4, 0xB4);
inline const wxColour kTextDim(0x88, 0x88, 0x88);

inline const wxColour kAccentBlue(0x14, 0x73, 0xE6);
inline const wxColour kAccentBlueHover(0x0D, 0x66, 0xD0);
inline const wxColour kPsBadgeBg(0x00, 0x1E, 0x36);
inline const wxColour kPsBadgeFg(0x31, 0xA8, 0xFF);

inline wxColour ToWx(RGBA c) { return wxColour(c.r, c.g, c.b, c.a); }
inline RGBA FromWx(wxColour const& c) { return {c.Red(), c.Green(), c.Blue(), c.Alpha()}; }

inline void ApplyDarkTitleBar(wxWindow *win, wxColour const& caption_color = kMenuBarBg) {
#ifdef __WXMSW__
	if (!win) return;
	HWND hwnd = static_cast<HWND>(win->GetHandle());
	if (!hwnd) return;
	HMODULE dwm = GetModuleHandleA("dwmapi.dll");
	if (!dwm) dwm = LoadLibraryA("dwmapi.dll");
	if (!dwm) return;
	using DwmSetWindowAttributeFn = HRESULT (WINAPI *)(HWND, DWORD, LPCVOID, DWORD);
	auto fn = reinterpret_cast<DwmSetWindowAttributeFn>(GetProcAddress(dwm, "DwmSetWindowAttribute"));
	if (!fn) return;
	BOOL dark = TRUE;
	if (FAILED(fn(hwnd, 20, &dark, sizeof(dark))))
		fn(hwnd, 19, &dark, sizeof(dark));
	COLORREF cap = RGB(caption_color.Red(), caption_color.Green(), caption_color.Blue());
	fn(hwnd, 35, &cap, sizeof(cap));
	COLORREF txt = RGB(0xEC, 0xEC, 0xEC);
	fn(hwnd, 36, &txt, sizeof(txt));
#else
	(void)win;
	(void)caption_color;
#endif
}

enum class ToolId {
	Move = 0,
	MarqueeRect,
	MarqueeEllipse,
	Lasso,
	LassoPolygon,
	MagicWand,
	Crop,
	Frame,
	Eyedropper,
	SpotHeal,
	Brush,
	Pencil,
	CloneStamp,
	HistoryBrush,
	Eraser,
	MagicEraser,
	Gradient,
	PaintBucket,
	Blur,
	Sharpen,
	Smudge,
	AdjustmentBrush,
	Dodge,
	Burn,
	Sponge,
	Pen,
	TypeHorizontal,
	TypeVertical,
	PathSelect,
	ShapeRect,
	ShapeRoundedRect,
	ShapeEllipse,
	ShapePolygon,
	ShapeLine,
	Hand,
	Zoom,
	QuickSelection,
	SelectionBrush,
	MarqueeRow,
	MarqueeColumn,
	DirectSelect,
	FreeformPen,
	AddAnchor,
	DeleteAnchor,
	ConvertAnchor,
	MagneticLasso,
	BackgroundEraser,
	ColorReplacement,
	MixerBrush,
	HealingBrush,
	ObjectSelection,
	Patch,
	RedEye,
	ColorSampler,
	Ruler,
	Count
};

inline wxString BlendModeName(BlendMode mode) {
	switch (mode) {
	case BlendMode::Normal: return wxGETTEXT_IN_CONTEXT("image_editor", "Normal");
	case BlendMode::Dissolve: return _("Dissolve");
	case BlendMode::Darken: return _("Darken");
	case BlendMode::Multiply: return _("Multiply");
	case BlendMode::ColorBurn: return _("Color Burn");
	case BlendMode::LinearBurn: return _("Linear Burn");
	case BlendMode::DarkerColor: return _("Darker Color");
	case BlendMode::Lighten: return _("Lighten");
	case BlendMode::Screen: return _("Screen");
	case BlendMode::ColorDodge: return _("Color Dodge");
	case BlendMode::LinearDodge: return _("Linear Dodge (Add)");
	case BlendMode::LighterColor: return _("Lighter Color");
	case BlendMode::Overlay: return _("Overlay");
	case BlendMode::SoftLight: return _("Soft Light");
	case BlendMode::HardLight: return _("Hard Light");
	case BlendMode::VividLight: return _("Vivid Light");
	case BlendMode::LinearLight: return _("Linear Light");
	case BlendMode::PinLight: return _("Pin Light");
	case BlendMode::HardMix: return _("Hard Mix");
	case BlendMode::Difference: return _("Difference");
	case BlendMode::Exclusion: return _("Exclusion");
	case BlendMode::Subtract: return _("Subtract");
	case BlendMode::Divide: return _("Divide");
	case BlendMode::Hue: return _("Hue");
	case BlendMode::Saturation: return _("Saturation");
	case BlendMode::Color: return _("Color");
	case BlendMode::Luminosity: return _("Luminosity");
	default: return wxGETTEXT_IN_CONTEXT("image_editor", "Normal");
	}
}

inline wxString ToolDisplayName(ToolId id) {
	switch (id) {
	case ToolId::Move: return _("Move Tool (V)");
	case ToolId::MarqueeRect: return _("Rectangular Marquee Tool (M)");
	case ToolId::MarqueeEllipse: return _("Elliptical Marquee Tool (M)");
	case ToolId::Lasso: return _("Lasso Tool (L)");
	case ToolId::LassoPolygon: return _("Polygonal Lasso Tool (L)");
	case ToolId::MagneticLasso: return _("Magnetic Lasso Tool (L)");
	case ToolId::MagicWand: return _("Magic Wand Tool (W)");
	case ToolId::ObjectSelection: return _("Object Selection Tool (W)");
	case ToolId::Frame: return _("Frame Tool (K)");
	case ToolId::PathSelect: return _("Path Selection Tool (A)");
	case ToolId::Crop: return _("Crop Tool (C)");
	case ToolId::Eyedropper: return _("Eyedropper Tool (I)");
	case ToolId::ColorSampler: return _("Color Sampler Tool (I)");
	case ToolId::Ruler: return _("Ruler Tool (I)");
	case ToolId::Count: return _("Count Tool (I)");
	case ToolId::SpotHeal: return _("Spot Healing Brush Tool (J)");
	case ToolId::Patch: return _("Patch Tool (J)");
	case ToolId::RedEye: return _("Red Eye Tool (J)");
	case ToolId::Brush: return _("Brush Tool (B)");
	case ToolId::Pencil: return _("Pencil Tool (B)");
	case ToolId::CloneStamp: return _("Clone Stamp Tool (S)");
	case ToolId::HistoryBrush: return _("History Brush Tool (Y)");
	case ToolId::Eraser: return _("Eraser Tool (E)");
	case ToolId::MagicEraser: return _("Magic Eraser Tool (E)");
	case ToolId::Gradient: return _("Gradient Tool (G)");
	case ToolId::PaintBucket: return _("Paint Bucket Tool (G)");
	case ToolId::Blur: return _("Blur Tool (R)");
	case ToolId::Sharpen: return _("Sharpen Tool (R)");
	case ToolId::Smudge: return _("Smudge Tool (R)");
	case ToolId::AdjustmentBrush: return _("Adjustment Brush Tool");
	case ToolId::Dodge: return _("Dodge Tool (O)");
	case ToolId::Burn: return _("Burn Tool (O)");
	case ToolId::Sponge: return _("Sponge Tool (O)");
	case ToolId::Pen: return _("Pen Tool (P)");
	case ToolId::TypeHorizontal: return _("Horizontal Type Tool (T)");
	case ToolId::TypeVertical: return _("Vertical Type Tool (T)");
	case ToolId::ShapeRect: return _("Rectangle Tool (U)");
	case ToolId::ShapeRoundedRect: return _("Rounded Rectangle Tool (U)");
	case ToolId::ShapeEllipse: return _("Ellipse Tool (U)");
	case ToolId::ShapePolygon: return _("Polygon Tool (U)");
	case ToolId::ShapeLine: return _("Line Tool (U)");
	case ToolId::Hand: return _("Hand Tool (H)");
	case ToolId::BackgroundEraser: return _("Background Eraser Tool (E)");
	case ToolId::ColorReplacement: return _("Color Replacement Tool (B)");
	case ToolId::MixerBrush: return _("Mixer Brush Tool (B)");
	case ToolId::HealingBrush: return _("Healing Brush Tool (J)");
	case ToolId::QuickSelection: return _("Quick Selection Tool (W)");
	case ToolId::SelectionBrush: return _("Selection Brush Tool (L)");
	case ToolId::MarqueeRow: return _("Single Row Marquee Tool");
	case ToolId::MarqueeColumn: return _("Single Column Marquee Tool");
	case ToolId::DirectSelect: return _("Direct Selection Tool (A)");
	case ToolId::FreeformPen: return _("Freeform Pen Tool (P)");
	case ToolId::AddAnchor: return _("Add Anchor Point Tool (+)");
	case ToolId::DeleteAnchor: return _("Delete Anchor Point Tool (-)");
	case ToolId::ConvertAnchor: return _("Convert Point Tool");
	case ToolId::Zoom: return _("Zoom Tool (Z)");
	}
	return {};
}

inline wxBitmap MakeSvgIcon(char const *inner_svg, int size_px) {
	std::string svg = "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 24 24\">";
	svg += inner_svg;
	svg += "</svg>";
	auto bundle = wxBitmapBundle::FromSVG(svg.c_str(), wxSize(size_px, size_px));
	return bundle.IsOk() ? bundle.GetBitmap(wxSize(size_px, size_px)) : wxBitmap(size_px, size_px);
}

inline char const *ToolSvgPaths(ToolId id) {
	switch (id) {
	case ToolId::Move:
		return R"(<path fill="#e6e6e6" d="M12 1l4 5h-3v5h5V8l5 4-5 4v-3h-5v5h3l-4 5-4-5h3v-5H6v3l-5-4 5-4v3h5V6H8z"/>)";
	case ToolId::MarqueeRect:
		return R"(<rect x="4" y="5" width="16" height="14" fill="none" stroke="#e6e6e6" stroke-width="1.6" stroke-dasharray="3 2"/>)";
	case ToolId::MarqueeEllipse:
		return R"(<ellipse cx="12" cy="12" rx="8" ry="6.5" fill="none" stroke="#e6e6e6" stroke-width="1.6" stroke-dasharray="3 2"/>)";
	case ToolId::Lasso:
		return R"(<path d="M17 13c2.5-2.5 1.5-7-3-8-4.5-1-9 1.5-9.5 5.5-.5 3.5 3 5.5 6.5 5.5 2 0 3.5-.5 4.5-1.5" fill="none" stroke="#e6e6e6" stroke-width="1.6" stroke-linecap="round"/>
			<circle cx="11" cy="18" r="2.2" fill="none" stroke="#e6e6e6" stroke-width="1.5"/>
			<path d="M12.6 16.5L15 14" stroke="#e6e6e6" stroke-width="1.5"/>)";
	case ToolId::LassoPolygon:
		return R"(<path d="M5 17L4 7l9-3 7 6-4 8-7-1z" fill="none" stroke="#e6e6e6" stroke-width="1.6" stroke-linejoin="round"/>
			<circle cx="12" cy="19" r="1.8" fill="none" stroke="#e6e6e6" stroke-width="1.4"/>)";
	case ToolId::MagneticLasso:
		return R"(<path d="M9 19C1 15 3 4 13 5c6 0 8 9 0 12" fill="none" stroke="#eee" stroke-width="1.6"/><path d="M13 17l4-4m0 0a3 3 0 0 1 4 4l-4 4" fill="none" stroke="#eee" stroke-width="2.5"/>)";
	case ToolId::ObjectSelection:
		return R"(<path d="M11 18H3V4h17v7" fill="none" stroke="#e6e6e6" stroke-width="1.7" stroke-dasharray="3 2"/><path d="M10 9l12 6-5 1 3 5-3 1-3-5-3 4z" fill="#e6e6e6"/>)";
	case ToolId::MagicWand:
		return R"(<path d="M4 20L14 10" stroke="#e6e6e6" stroke-width="4" stroke-linecap="round"/>
			<path d="M16 4v3m0 4v3m-5-5h3m4 0h3m-8.2-3.2l2 2m5.4 5.4l2 2m0-9.4l-2 2" stroke="#e6e6e6" stroke-width="1.4" stroke-linecap="round"/>)";
	case ToolId::Frame:
		return R"(<path d="M4 4h16v16H4zM4 4l16 16M4 20 20 4" fill="none" stroke="#e6e6e6" stroke-width="1.6"/><path d="M2 2h4v4H2zM18 2h4v4h-4zM18 18h4v4h-4zM2 18h4v4H2z" fill="#e6e6e6"/>)";
	case ToolId::PathSelect:
		return R"(<path d="M6 3v17l5-5 4 7 3-2-4-6h6z" stroke="#e6e6e6" stroke-width="1.6" fill="#292929"/>)";
	case ToolId::Crop:
		return R"(<path d="M7 3v14h14M3 7h14v14" fill="none" stroke="#e6e6e6" stroke-width="2.5" stroke-linecap="round" stroke-linejoin="round"/>)";
	case ToolId::Eyedropper:
		return R"(<path d="M12 7l5-5a3.5 3.5 0 0 1 5 5l-5 5 1 1-2 2-7-7 2-2z" fill="#e6e6e6"/><path d="M11 9l-7 7-1 5 5-1 7-7" fill="none" stroke="#e6e6e6" stroke-width="2"/>)";
	case ToolId::ColorSampler:
		return R"(<path d="M12 8l6-6 4 4-6 6 1 1-2 2-6-6 2-2z" fill="#e6e6e6"/><path d="M10 10l-3 3m6 0-3 3M2 18h9m-4.5-4.5v9" stroke="#e6e6e6" stroke-width="1.6"/><circle cx="6.5" cy="18" r="3" fill="none" stroke="#e6e6e6"/>)";
	case ToolId::Ruler:
		return R"(<path d="M2 16L16 2l6 6L8 22zM5 13l3 3m0-6 2 2m1-5 3 3m0-6 2 2" fill="none" stroke="#e6e6e6" stroke-width="1.6"/>)";
	case ToolId::Count:
		return R"(<circle cx="6" cy="6" r="3" fill="#e6e6e6"/><circle cx="17" cy="17" r="3" fill="#e6e6e6"/><path d="M12 5l2-2v7m-2 0h4M3 15a3 3 0 1 1 5 2l-5 4h7" stroke="#e6e6e6" stroke-width="1.6" fill="none"/>)";
	case ToolId::Patch:
		return R"(<path d="M6 4l13 1 1 13-15 2zM5 8H2m3 5H2m3 4H2m18-9h3m-3 4h3m-3 4h3M9 4V1m5 3V1M9 20v3m6-4v3" stroke="#e6e6e6" stroke-width="1.5" fill="none"/><path d="M9 8l7 1v6l-8 1z" fill="#e6e6e6"/>)";
	case ToolId::RedEye:
		return R"(<path d="M2 14Q12 2 22 14 12 26 2 14zM2 5h7M5.5 1.5v7" fill="none" stroke="#e6e6e6" stroke-width="1.7"/><circle cx="12" cy="14" r="3.7" fill="#e6e6e6"/><circle cx="13" cy="13" r="1.6" fill="#535353"/>)";
	case ToolId::SpotHeal:
		return R"svg(<rect x="1" y="8.5" width="22" height="7" rx="3.5" transform="rotate(-45 12 12)" fill="#e6e6e6"/><path d="M9 15l6-6" stroke="#686868" stroke-width="2" stroke-dasharray="1.2 1.4"/>)svg";
	case ToolId::Brush:
		return R"(<path d="M18.5 3.5l2 2-8.5 8.5-2-2 8.5-8.5z" fill="#e6e6e6"/>
			<path d="M10 12c-2.5 0-4 1.8-4 4 0 1.5-1 2.5-2 2.8 1.8.8 5.2.7 7-1.1 1.4-1.4 1.3-3.5 1-3.7l-2-2z" fill="#e6e6e6"/>)";
	case ToolId::Pencil:
		return R"(<path d="M17.5 3.5l3 3L8 19H5v-3L17.5 3.5z" fill="none" stroke="#e6e6e6" stroke-width="1.6" stroke-linejoin="round"/>
			<path d="M14.5 6.5l3 3" stroke="#e6e6e6" stroke-width="1.5"/>)";
	case ToolId::CloneStamp:
		return R"(<path d="M9 13h6c1.5 0 2.5 1 2.5 2.2V17H6.5v-1.8C6.5 14 7.5 13 9 13z" fill="#e6e6e6"/>
			<path d="M5 18.5h14v2H5z" fill="#e6e6e6"/>
			<path d="M10.5 13l-.7-4.2A2.8 2.8 0 0 1 12 4a2.8 2.8 0 0 1 2.2 4.8L13.5 13z" fill="#e6e6e6"/>)";
	case ToolId::HistoryBrush:
		return R"(<path d="M18 4l2 2-7 7-2-2 7-7z" fill="#e6e6e6"/>
			<path d="M11 11c-2 0-3 1.5-3 3 0 1-.8 1.8-1.5 2 1.5.6 4 .5 5.2-.8.9-.9.8-2.2.5-2.4l-1.2-1.8z" fill="#e6e6e6"/>
			<path d="M6 10a6 6 0 1 1 5 9.5" fill="none" stroke="#e6e6e6" stroke-width="1.5" stroke-linecap="round"/>
			<path d="M4 7.5L6 10.5L9 8.5" fill="none" stroke="#e6e6e6" stroke-width="1.5" stroke-linecap="round"/>)";
	case ToolId::Eraser:
		return R"(<path d="M15 4l6 6-8.5 8.5H6L3 15.5 15 4z" fill="none" stroke="#e6e6e6" stroke-width="1.6" stroke-linejoin="round"/>
			<path d="M9 10l6-6 6 6-6 6zM12 18.5h8" fill="#e6e6e6" stroke="#e6e6e6" stroke-width="1.5" stroke-linecap="round"/>)";
	case ToolId::MagicEraser:
		return R"(<path d="M14 5l5 5-7 7H7L4 14l10-9z" fill="none" stroke="#e6e6e6" stroke-width="1.5" stroke-linejoin="round"/>
			<path d="M18 4v3m-1.5-1.5h3M19 15v3m-1.5-1.5h3" stroke="#e6e6e6" stroke-width="1.4" stroke-linecap="round"/>)";
	case ToolId::Gradient:
		return R"(<rect x="4" y="5" width="16" height="14" rx="1" fill="none" stroke="#e6e6e6" stroke-width="1.5"/>
			<rect x="5" y="6" width="4" height="12" fill="#e6e6e6"/>
			<rect x="9" y="6" width="3.5" height="12" fill="#a8a8a8"/>
			<rect x="12.5" y="6" width="3.5" height="12" fill="#777777"/>)";
	case ToolId::PaintBucket:
		return R"(<path d="M12 4l7 7-6.5 6.5a2 2 0 0 1-2.8 0L5.5 13.3a2 2 0 0 1 0-2.8L12 4z" fill="none" stroke="#e6e6e6" stroke-width="1.6"/>
			<path d="M19 14c1.2 1.8 1.8 3 1.8 3.8a1.8 1.8 0 1 1-3.6 0c0-.8.6-2 1.8-3.8z" fill="#e6e6e6"/>)";
	case ToolId::Blur:
		return R"(<path d="M12 3.5C12 3.5 6 10.5 6 14.5a6 6 0 0 0 12 0C18 10.5 12 3.5 12 3.5z" fill="#e6e6e6" stroke="#e6e6e6" stroke-width="1.7"/>)";
	case ToolId::Sharpen:
		return R"(<path d="M12 4L4.5 19h15L12 4z" fill="none" stroke="#e6e6e6" stroke-width="1.7" stroke-linejoin="round"/>)";
	case ToolId::Smudge:
		return R"(<path d="M9 19v-7a1.5 1.5 0 0 1 3 0v2h1a1.5 1.5 0 0 1 1.5 1.5v1a1.5 1.5 0 0 1 1.5 1.5V19H9z" fill="none" stroke="#e6e6e6" stroke-width="1.5" stroke-linejoin="round"/>
			<path d="M10.5 12V6a1.5 1.5 0 0 1 3 0v6" fill="none" stroke="#e6e6e6" stroke-width="1.5"/>)";
	case ToolId::AdjustmentBrush:
		return R"(<path d="M7 13L17 3Q20 1 19 5L10 16Z M6 14Q3 14 3 18L1 20Q9 21 9 16Z" fill="#e6e6e6"/>
			<circle cx="17" cy="17" r="4.2" fill="none" stroke="#e6e6e6" stroke-width="1.6"/>
			<path d="M17 13a4 4 0 0 1 0 8z" fill="#e6e6e6"/>)";
	case ToolId::Dodge:
		return R"(<circle cx="14.5" cy="8.5" r="4.5" fill="#e6e6e6"/>
			<path d="M11 12L4.5 19.5" stroke="#e6e6e6" stroke-width="2" stroke-linecap="round"/>)";
	case ToolId::Burn:
		return R"(<path d="M12 4a5 5 0 0 0-5 5v4a5 5 0 0 0 10 0V9a5 5 0 0 0-5-5zm0 2.5a2.5 2.5 0 0 1 2.5 2.5v1h-5V9A2.5 2.5 0 0 1 12 6.5z" fill="#e6e6e6"/>)";
	case ToolId::Sponge:
		return R"(<rect x="5" y="6" width="14" height="12" rx="3" fill="none" stroke="#e6e6e6" stroke-width="1.6"/>
			<circle cx="9" cy="10" r="1" fill="#e6e6e6"/><circle cx="14.5" cy="9.5" r="1" fill="#e6e6e6"/>
			<circle cx="11.5" cy="14" r="1.2" fill="#e6e6e6"/><circle cx="15.5" cy="14" r="0.9" fill="#e6e6e6"/>)";
	case ToolId::Pen:
		return R"(<path d="M12 3l6 10-3 3.5H9L6 13 12 3z" fill="none" stroke="#e6e6e6" stroke-width="1.6" stroke-linejoin="round"/>
			<path d="M12 3v8" stroke="#e6e6e6" stroke-width="1.4"/>
			<circle cx="12" cy="11.5" r="1.4" fill="#e6e6e6"/>
			<rect x="8.5" y="17.5" width="7" height="2.5" fill="#e6e6e6"/>)";
	case ToolId::TypeHorizontal:
		return R"(<path d="M5 6h14M12 6v13M9 19h6M5 6v2.5M19 6v2.5" fill="none" stroke="#e6e6e6" stroke-width="2" stroke-linecap="round"/>)";
	case ToolId::TypeVertical:
		return R"(<path d="M7 5h10M12 5v11M9.5 16h5M5 9v10m-1.5-2L5 19.5 6.5 17" fill="none" stroke="#e6e6e6" stroke-width="1.7" stroke-linecap="round" stroke-linejoin="round"/>)";
	case ToolId::ShapeRect:
		return R"(<rect x="4.5" y="5.5" width="15" height="13" fill="none" stroke="#e6e6e6" stroke-width="1.8"/>)";
	case ToolId::ShapeRoundedRect:
		return R"(<rect x="4.5" y="5.5" width="15" height="13" rx="3.5" fill="none" stroke="#e6e6e6" stroke-width="1.8"/>)";
	case ToolId::ShapeEllipse:
		return R"(<ellipse cx="12" cy="12" rx="7.5" ry="6.5" fill="none" stroke="#e6e6e6" stroke-width="1.8"/>)";
	case ToolId::ShapePolygon:
		return R"(<polygon points="12,4 19,8.5 16.5,18 7.5,18 5,8.5" fill="none" stroke="#e6e6e6" stroke-width="1.7" stroke-linejoin="round"/>)";
	case ToolId::ShapeLine:
		return R"(<line x1="5" y1="19" x2="19" y2="5" stroke="#e6e6e6" stroke-width="2" stroke-linecap="round"/>)";
	case ToolId::Hand:
		return R"(<path fill="#e6e6e6" d="M7 13 5 6a1.3 1.3 0 0 1 2.5-.7L10 11 9 3a1.4 1.4 0 0 1 2.8-.2l1 8 1-8a1.4 1.4 0 0 1 2.8.4l-.8 8 2.7-5.6a1.3 1.3 0 0 1 2.4.9L18 17q-1 4-5 5H9q-2-1-3-3l-5-7q1-3 4 0z"/>)";
	case ToolId::ColorReplacement:
		return R"(<path d="M18 2l3 3-10 10-3-3zM7 13c-3 2-1 4-5 6q9 0 8-4z" fill="#e6e6e6"/><path d="M15 13h7v7h-7z" fill="#777" stroke="#eee" stroke-width="1.5"/>)";
	case ToolId::MixerBrush:
		return R"(<path d="M18 2l3 3-10 10-3-3zM7 13c-3 2-1 4-5 6q9 0 8-4zM18 12q-7 9 0 10 7-1 0-10z" fill="#e6e6e6"/>)";
	case ToolId::BackgroundEraser:
		return R"(<path d="M15 3l6 6-9 9H7l-4-4zm-6 6 6 6M2 20h13" fill="none" stroke="#e6e6e6" stroke-width="1.5"/><path d="M16 22c-2-2-1-5 2-5l5-1-2 4-5 2" fill="#eee"/>)";
	case ToolId::HealingBrush:
		return R"(<path d="M16 3a4 4 0 0 1 5 5L8 21a4 4 0 0 1-5-5zM8 12l5 5M12 8l5 5" fill="none" stroke="#e6e6e6" stroke-width="1.5"/>)";
	case ToolId::QuickSelection:
		return R"(<path d="M8 6a7 7 0 1 0 9 8" fill="none" stroke="#e6e6e6" stroke-dasharray="3 2" stroke-width="1.6"/><path fill="#e6e6e6" d="M21 1l2 2-9 9-3-3zm-11 9c-4 1-1 4-5 6 6 1 9-3 8-4z"/>)";
	case ToolId::SelectionBrush:
		return R"(<ellipse cx="12" cy="16" rx="10" ry="5" fill="none" stroke="#e6e6e6" stroke-width="1.6" stroke-dasharray="3 2"/><path fill="#e6e6e6" d="M19 2l2 2-9 10-3-3zm-11 10c-3 1-1 4-4 6 5 0 8-1 7-4z"/>)";
	case ToolId::MarqueeRow:
		return R"(<path d="M2 12h20" stroke="#e6e6e6" stroke-width="2" stroke-dasharray="3 2"/>)";
	case ToolId::MarqueeColumn:
		return R"(<path d="M12 2v20" stroke="#e6e6e6" stroke-width="2" stroke-dasharray="3 2"/>)";
	case ToolId::DirectSelect:
		return R"(<path d="M6 3v17l5-5 4 7 3-2-4-6h6z" stroke="#292929" stroke-width="1.5" fill="#e6e6e6"/>)";
	case ToolId::FreeformPen:
		return R"(<path d="M19 1l-9 5-1 6 6-1zm-8 10 4-5M7 10C1 9 1 14 4 16s8-4 12-1 1 7-3 7" fill="none" stroke="#e6e6e6" stroke-width="1.6"/>)";
	case ToolId::AddAnchor:
		return R"(<path d="M9 4l5 11-3 3H7l-3-3zm0 0v10M5 20h8M16 7h7m-3.5-3.5v7" fill="none" stroke="#e6e6e6" stroke-width="1.8"/>)";
	case ToolId::DeleteAnchor:
		return R"(<path d="M9 4l5 11-3 3H7l-3-3zm0 0v10M5 20h8M16 7h7" fill="none" stroke="#e6e6e6" stroke-width="1.8"/>)";
	case ToolId::ConvertAnchor:
		return R"(<path d="M3 19 11 4l10 14" fill="none" stroke="#e6e6e6" stroke-width="1.8"/><rect x="9" y="2" width="4" height="4" fill="#e6e6e6"/>)";
	case ToolId::Zoom:
		return R"(<circle cx="10.5" cy="10.5" r="6" fill="none" stroke="#e6e6e6" stroke-width="1.8"/>
			<line x1="15" y1="15" x2="20" y2="20" stroke="#e6e6e6" stroke-width="2.2" stroke-linecap="round"/>)";
	}
	return "";
}

inline wxBitmap MakeToolIcon(ToolId id, int size_px = 18) {
	return MakeSvgIcon(ToolSvgPaths(id), size_px);
}

inline wxBitmap MakeHomeIcon(int size_px = 16) {
	return MakeSvgIcon(R"(<path d="M1 11l11-9 11 9-2 2-2-1.6V21h-5v-7h-4v7H5v-9.6L3 13z" fill="#e6e6e6"/>)", size_px);
}

inline wxBitmap MakeEyeIcon(bool visible, int size_px = 14) {
	if (!visible) return MakeSvgIcon("", size_px);
	return MakeSvgIcon(R"(<path d="M2.5 12S6 6.5 12 6.5 21.5 12 21.5 12 18 17.5 12 17.5 2.5 12 2.5 12z" fill="none" stroke="#dcdcdc" stroke-width="1.7"/>
		<circle cx="12" cy="12" r="2.6" fill="#dcdcdc"/>)", size_px);
}

inline wxBitmap MakeLockIcon(bool locked, int size_px = 14) {
	char const *col = locked ? "#e8e8e8" : "#9c9c9c";
	std::string s = std::string(R"(<rect x="5" y="11" width="14" height="9.5" rx="1.8" fill="none" stroke=")") + col +
		R"(" stroke-width="1.7"/><path d="M8 11V8a4 4 0 0 1 8 0v3" fill="none" stroke=")" + col + R"(" stroke-width="1.7"/>)";
	return MakeSvgIcon(s.c_str(), size_px);
}

inline wxBitmap MakeLockTransparentIcon(int size_px = 14) {
	return MakeSvgIcon(R"svg(<rect x="4" y="4" width="6" height="6" fill="#d8d8d8"/><rect x="14" y="4" width="6" height="6" fill="#d8d8d8"/><rect x="9" y="9" width="6" height="6" fill="#d8d8d8"/><rect x="4" y="14" width="6" height="6" fill="#d8d8d8"/><rect x="14" y="14" width="6" height="6" fill="#d8d8d8"/>)svg", size_px);
}

inline wxBitmap MakeLockPixelsIcon(int size_px = 14) {
	return MakeSvgIcon(R"svg(<path d="M17.5 4.5l2 2-7.5 7.5-2-2 7.5-7.5zM9.5 12.5c-2 0-3.5 1.5-3.5 3.5 0 1-.8 1.8-1.5 2 1.5.7 4.2.6 5.6-.8 1.1-1.1 1-2.8.8-3l-1.4-1.7z" fill="#dcdcdc"/>)svg", size_px);
}

inline wxBitmap MakeLockPositionIcon(int size_px = 14) {
	return MakeSvgIcon(R"svg(<path d="M12 3v18M3 12h18M12 3l-2.5 3h5L12 3zM12 21l-2.5-3h5L12 21zM3 12l3-2.5v5L3 12zM21 12l-3-2.5v5L21 12z" fill="#dcdcdc" stroke="#dcdcdc" stroke-width="1.4"/>)svg", size_px);
}

inline wxBitmap MakeLayerMaskIcon(int size_px = 15) {
	return MakeSvgIcon(R"svg(<rect x="3" y="5" width="18" height="14" rx="1.5" fill="none" stroke="#dcdcdc" stroke-width="1.7"/><circle cx="12" cy="12" r="4.2" fill="#dcdcdc"/>)svg", size_px);
}

inline wxBitmap MakeLayerUpIcon(int size_px = 14) {
	return MakeSvgIcon(R"svg(<path d="M12 5l6 7h-4v7h-4v-7H6l6-7z" fill="#dcdcdc"/>)svg", size_px);
}

inline wxBitmap MakeLayerDownIcon(int size_px = 14) {
	return MakeSvgIcon(R"svg(<path d="M12 19l6-7h-4V5h-4v7H6l6 7z" fill="#dcdcdc"/>)svg", size_px);
}

inline wxBitmap MakeLayerGroupIcon(int size_px = 15) {
	return MakeSvgIcon(R"svg(<path d="M3 7a2 2 0 0 1 2-2h4.5l2 2H19a2 2 0 0 1 2 2v8a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2V7z" fill="#dcdcdc"/>)svg", size_px);
}

inline wxBitmap MakeLayerAddIcon(int size_px = 15) {
	return MakeSvgIcon(R"svg(<rect x="4" y="4" width="16" height="16" rx="2" fill="none" stroke="#dcdcdc" stroke-width="1.7"/><path d="M12 8v8M8 12h8" stroke="#dcdcdc" stroke-width="1.8" stroke-linecap="round"/>)svg", size_px);
}

inline wxBitmap MakeLayerTrashIcon(int size_px = 15) {
	return MakeSvgIcon(R"svg(<path d="M5 7h14M9 7V5h6v2M7 7l1 12h8l1-12M10 10.5v5.5M14 10.5v5.5" fill="none" stroke="#dcdcdc" stroke-width="1.6" stroke-linecap="round" stroke-linejoin="round"/>)svg", size_px);
}

} // namespace image_editor::ui
