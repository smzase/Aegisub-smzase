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

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include <wx/image.h>
#include <wx/string.h>
#include <wx/window.h>

namespace image_editor::ui {

struct NewDocumentSpec {
	std::string name = "Untitled-1";
	int width = 1920;
	int height = 1080;
	int dpi = 72;
	int bg_mode = 0; // 0=Transparent, 1=White, 2=Black, 3=Background Color
	RGBA background;
	bool from_clipboard = false;
};

struct NewDocPreset {
	wxString title;
	int width = 1920;
	int height = 1080;
	int dpi = 72;
	bool is_clipboard = false;
	bool default_photo = false;
};

/// Photoshop "New Document" modal (matching PS 2027 Home -> New File).
std::optional<NewDocumentSpec> ShowNewDocumentDialog(wxWindow *parent,
	int script_w, int script_h,
	std::optional<wxSize> clipboard_size,
	std::vector<NewDocPreset> const& recent_presets,
	RGBA bg_color, wxString const& title, wxString const& directory = {});

/// Photoshop Color Picker (2D S/B square + Hue rainbow bar + HSB/RGB/Hex).
std::optional<RGBA> ShowPsColorPicker(wxWindow *parent, wxString const& title, RGBA initial);

using PreviewRefreshFn = std::function<void()>;

// Live-preview Photoshop Adjustment & Filter & Style Dialogs
bool ShowBrightnessContrastDialog(wxWindow *parent, Document& doc, PreviewRefreshFn const& on_preview);
bool ShowLevelsDialog(wxWindow *parent, Document& doc, PreviewRefreshFn const& on_preview);
bool ShowCurvesDialog(wxWindow *parent, Document& doc, PreviewRefreshFn const& on_preview);
bool ShowExposureDialog(wxWindow *parent, Document& doc, PreviewRefreshFn const& on_preview);
bool ShowHueSaturationDialog(wxWindow *parent, Document& doc, PreviewRefreshFn const& on_preview);
bool ShowColorBalanceDialog(wxWindow *parent, Document& doc, PreviewRefreshFn const& on_preview);
bool ShowBlackWhiteDialog(wxWindow *parent, Document& doc, PreviewRefreshFn const& on_preview);
bool ShowThresholdDialog(wxWindow *parent, Document& doc, PreviewRefreshFn const& on_preview);
bool ShowPosterizeDialog(wxWindow *parent, Document& doc, PreviewRefreshFn const& on_preview);

bool ShowLayerStylesDialog(wxWindow *parent, Document& doc, PreviewRefreshFn const& on_preview);
bool ShowImageSizeDialog(wxWindow *parent, Document& doc, wxImage const& display, wxSize script);
bool ShowCanvasSizeDialog(wxWindow *parent, Document& doc, wxImage const& display, wxSize script, RGBA fg, RGBA bg);
bool ShowCanvasRotationDialog(wxWindow *parent, Document& doc, wxImage const& display);
bool ShowTrimDialog(wxWindow *parent, Document& doc);

bool ShowGaussianBlurDialog(wxWindow *parent, Document& doc, PreviewRefreshFn const& on_preview);
bool ShowBoxBlurDialog(wxWindow *parent, Document& doc, PreviewRefreshFn const& on_preview);
bool ShowMotionBlurDialog(wxWindow *parent, Document& doc, PreviewRefreshFn const& on_preview);
bool ShowRadialBlurDialog(wxWindow *parent, Document& doc, PreviewRefreshFn const& on_preview);
bool ShowUnsharpMaskDialog(wxWindow *parent, Document& doc, PreviewRefreshFn const& on_preview);
bool ShowAddNoiseDialog(wxWindow *parent, Document& doc, PreviewRefreshFn const& on_preview);
bool ShowMedianDialog(wxWindow *parent, Document& doc, PreviewRefreshFn const& on_preview);
bool ShowMosaicDialog(wxWindow *parent, Document& doc, PreviewRefreshFn const& on_preview);
bool ShowEmbossDialog(wxWindow *parent, Document& doc, PreviewRefreshFn const& on_preview);
bool ShowHighPassDialog(wxWindow *parent, Document& doc, PreviewRefreshFn const& on_preview);
bool ShowOffsetDialog(wxWindow *parent, Document& doc, PreviewRefreshFn const& on_preview);
bool ShowMinMaxDialog(wxWindow *parent, Document& doc, bool is_max, PreviewRefreshFn const& on_preview);

std::optional<int> ShowPixelAmountDialog(wxWindow *parent, wxString const& title, wxString const& label, int def_val, int min_v, int max_v);

/// Text tool dialog that renders anti-aliased RGBA text using system fonts.
struct TextRenderResult {
	TextMetadata meta;
	int width = 0;
	int height = 0;
	std::vector<uint8_t> rgba;
};
std::optional<TextRenderResult> ShowTextEditorDialog(wxWindow *parent, TextMetadata initial);
enum class TypePanel { Character, Paragraph, Warp };
bool ShowTypeSettings(wxWindow *parent, Document& doc, TypePanel panel, TextMetadata& defaults);

/// Helper to convert wxImage <-> straight RGBA buffer
std::vector<uint8_t> WxImageToRGBA(wxImage const& img);
wxImage RGBAToWxImage(std::vector<uint8_t> const& rgba, int w, int h);

} // namespace image_editor::ui
