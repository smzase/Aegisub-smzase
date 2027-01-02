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

#include "compat.h"
#include "image_editor_actions.h"
#include "image_editor_adjustments.h"
#include "image_editor_align.h"
#include "image_editor_brush.h"
#include "image_editor_channels.h"
#include "image_editor_inpaint.h"
#include "image_editor_inspect.h"
#include "image_editor_layer_commands.h"
#include "image_editor_layer_utilities.h"
#include "image_editor_menu.h"
#include "image_editor_shortcuts.h"
#include "image_editor_paths.h"
#include "image_editor_commands.h"
#include "image_editor_files.h"
#include "image_editor_fill.h"
#include "image_editor_gradient.h"
#include "image_editor_more_filters.h"
#include "image_editor_photoshop.h"
#include "image_editor_project.h"
#include "image_editor_selection.h"
#include "image_editor_swatches.h"
#include "image_editor_type.h"
#include "image_editor_view.h"
#include "image_editor_canvas.h"
#include "image_editor_transform_bar.h"
#include "image_editor_dialogs.h"
#include "image_editor_doc.h"
#include "image_editor_controls.h"
#include "imagemask_codec.h"
#include <libaegisub/fs.h>
#include <libaegisub/util.h>
#include <wx/app.h>
#include <wx/stdpaths.h>
#include <wx/translation.h>

#include <algorithm>
#include <boost/scope_exit.hpp>
#include <chrono>
#include <cmath>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <vector>

#include <wx/accel.h>
#include <wx/button.h>
#include <wx/clipbrd.h>
#include <wx/dataobj.h>
#include <wx/dcbuffer.h>
#include <wx/dialog.h>
#include <wx/display.h>
#include <wx/dnd.h>
#include <wx/filedlg.h>
#include <wx/filename.h>
#include <wx/image.h>
#include <wx/intl.h>
#include <wx/menu.h>
#include <wx/msgdlg.h>
#include <wx/mstream.h>
#include <wx/panel.h>
#include <wx/progdlg.h>
#include <wx/process.h>
#include <wx/sizer.h>
#include <wx/spinctrl.h>
#include <wx/stattext.h>
#include <wx/textctrl.h>
#include <wx/vlbox.h>

namespace typesetting {
namespace {

using namespace image_editor;
using namespace image_editor::ui;

wxBitmap MakeThumb(wxImage const& img, int max_w, int max_h) {
	if (!img.IsOk()) return wxBitmap();
	double sc = std::min(static_cast<double>(max_w) / std::max(1, img.GetWidth()),
		static_cast<double>(max_h) / std::max(1, img.GetHeight()));
	int tw = std::max(1, static_cast<int>(std::lround(img.GetWidth() * sc)));
	int th = std::max(1, static_cast<int>(std::lround(img.GetHeight() * sc)));
	return wxBitmap(img.Scale(tw, th, wxIMAGE_QUALITY_BILINEAR));
}

// Try reading an image from the system clipboard (PNG with alpha -> DIB/Bitmap -> Copied image file)
std::optional<wxImage> ReadClipboardImage() {
	if (!wxTheClipboard->Open()) return std::nullopt;
	std::optional<wxImage> result;

	// 1. Check PNG clipboard format first to preserve full alpha channel
	wxCustomDataObject png_obj(wxDataFormat("PNG"));
	if (wxTheClipboard->IsSupported(png_obj.GetFormat()) && wxTheClipboard->GetData(png_obj)) {
		if (png_obj.GetDataSize() > 0) {
			wxMemoryInputStream ms(png_obj.GetData(), png_obj.GetDataSize());
			wxImage img;
			if (img.LoadFile(ms, wxBITMAP_TYPE_PNG) && img.IsOk())
				result = std::move(img);
		}
	}

	// 2. Fallback to standard wxDF_BITMAP
	if (!result && wxTheClipboard->IsSupported(wxDF_BITMAP)) {
		wxBitmapDataObject bmp_obj;
		if (wxTheClipboard->GetData(bmp_obj)) {
			wxBitmap bmp = bmp_obj.GetBitmap();
			if (bmp.IsOk()) {
				wxImage img = bmp.ConvertToImage();
				if (img.IsOk()) result = std::move(img);
			}
		}
	}

	// 3. Fallback to copied file path(s) from Explorer
	if (!result && wxTheClipboard->IsSupported(wxDF_FILENAME)) {
		wxFileDataObject file_obj;
		if (wxTheClipboard->GetData(file_obj)) {
			for (auto const& f : file_obj.GetFilenames()) {
				wxImage img;
				if (img.LoadFile(f) && img.IsOk()) {
					result = std::move(img);
					break;
				}
			}
		}
	}

	wxTheClipboard->Close();
	return result;
}

void WriteClipboardImage(std::vector<uint8_t> const& rgba, int w, int h) {
	if (w <= 0 || h <= 0) return;
	wxImage img = RGBAToWxImage(rgba, w, h);
	if (!img.IsOk() || !wxTheClipboard->Open()) return;
	wxMemoryOutputStream png_out;
	if (img.SaveFile(png_out, wxBITMAP_TYPE_PNG)) {
		const size_t png_len = png_out.GetSize();
		std::vector<uint8_t> png_bytes(png_len);
		if (png_len > 0) png_out.CopyTo(png_bytes.data(), png_len);
		auto *comp = new wxDataObjectComposite();
		auto *png_obj = new wxCustomDataObject(wxDataFormat("PNG"));
		png_obj->SetData(png_bytes.size(), png_bytes.data());
		comp->Add(png_obj, true);
		comp->Add(new wxBitmapDataObject(wxBitmap(img)), false);
		wxTheClipboard->SetData(comp);
	}
	else {
		wxTheClipboard->SetData(new wxBitmapDataObject(wxBitmap(img)));
	}
	wxTheClipboard->Close();
}

class WindowDropTarget final : public wxFileDropTarget {
	std::function<void(std::vector<wxString> const&)> cb_;
public:
	explicit WindowDropTarget(std::function<void(std::vector<wxString> const&)> cb)
	: cb_(std::move(cb)) {}

	bool OnDropFiles(wxCoord, wxCoord, wxArrayString const& filenames) override {
		if (!cb_ || filenames.empty()) return false;
		std::vector<wxString> out;
		for (auto const& f : filenames) out.push_back(f);
		cb_(out);
		return true;
	}
};

struct ToolSlot {
	std::vector<ToolId> tools;
	int key;
	size_t selected = 0;
	ToolId Current() const { return tools[selected]; }
};

class CommandList final : public wxVListBox {
	struct Entry {
		wxString name, path, shortcut;
		int command;
		std::optional<ToolId> tool;
	};
	wxFont path_font;
	std::vector<Entry> entries;
	std::vector<size_t> matches;

	wxCoord OnMeasureItem(size_t) const override { return FromDIP(38); }
	void OnDrawItem(wxDC& dc, wxRect const& area, size_t row) const override {
		auto const& item = entries[matches[row]];
		dc.SetFont(GetFont());
		dc.SetTextForeground(kTextMuted);
		int left = FromDIP(12);
		int right = area.GetRight() - FromDIP(14);
		if (!item.shortcut.empty()) {
			right -= dc.GetTextExtent(item.shortcut).x;
			dc.DrawText(item.shortcut, right, area.y + (area.height - dc.GetCharHeight()) / 2);
		}
		int width = std::max(1, right - left - FromDIP(8));
		dc.SetTextForeground(kTextPrimary);
		dc.DrawText(wxControl::Ellipsize(item.name, dc, wxELLIPSIZE_END, width), left, area.y + FromDIP(4));
		dc.SetTextForeground(kTextMuted);
		dc.SetFont(path_font);
		dc.DrawText(wxControl::Ellipsize(item.path, dc, wxELLIPSIZE_END, width), left, area.y + FromDIP(21));
	}
public:
	explicit CommandList(wxWindow *parent)
	: wxVListBox(parent, wxID_ANY, wxDefaultPosition, parent->FromDIP(wxSize(420, 305)), wxBORDER_NONE) {
		SetBackgroundColour(kPanelBodyBg);
		SetSelectionBackground(kPanelRowSel);
		SetFont(EditorFont(parent, 12));
		path_font = EditorFont(parent, 10);
	}

	void AddMenu(wxMenu& menu, wxString const& path) {
		for (size_t n = 0; n < menu.GetMenuItemCount(); ++n) {
			auto *item = menu.FindItemByPosition(n);
			if (item->IsSeparator() || !item->IsEnabled() || item->GetId() == ID_HELP_SEARCH) continue;
			auto name = item->GetItemLabelText();
			if (auto *sub = item->GetSubMenu()) {
				AddMenu(*sub, path + "  >  " + name);
				continue;
			}
			auto duplicate = std::find_if(entries.begin(), entries.end(), [&](auto const& entry) {
				return entry.command == item->GetId() && entry.name == name;
			});
			if (duplicate == entries.end())
				entries.push_back({name, path, item->GetItemLabel().AfterFirst('\t'), item->GetId(), {}});
		}
	}

	void AddTool(ToolId tool, wxString const& label) { entries.push_back({label, _("Tools"), {}, 0, tool}); }

	void Filter(wxString query) {
		query.Trim().Trim(false).MakeLower();
		SetItemCount(0);
		matches.clear();
		std::vector<size_t> related;
		for (size_t i = 0; i < entries.size(); ++i) {
			auto const& entry = entries[i];
			if (query.empty() || entry.name.Lower().Contains(query) || entry.shortcut.Lower().Contains(query))
				matches.push_back(i);
			else if (entry.path.Lower().Contains(query)) related.push_back(i);
		}
		matches.insert(matches.end(), related.begin(), related.end());
		SetItemCount(matches.size());
		if (!matches.empty()) SetSelection(0);
		Refresh(false);
	}

	auto const& Selected() const { return entries[matches[GetSelection()]]; }
};

class PsImageEmbedDialog final : public wxDialog {
#ifdef __WXMSW__
	WXLRESULT MSWWindowProc(WXUINT msg, WXWPARAM wp, WXLPARAM lp) override {
		auto result = wxDialog::MSWWindowProc(msg, wp, lp);
		if (msg == WM_GETMINMAXINFO && lp && GetHandle()) {
			// A captionless dialog otherwise maximizes over the taskbar.
			MONITORINFO monitor{sizeof(MONITORINFO)};
			auto screen = ::MonitorFromWindow(static_cast<HWND>(GetHandle()), MONITOR_DEFAULTTONEAREST);
			if (::GetMonitorInfoW(screen, &monitor)) {
				auto& limits = *reinterpret_cast<MINMAXINFO *>(lp);
				auto const& work = monitor.rcWork;
				limits.ptMaxPosition = {work.left - monitor.rcMonitor.left, work.top - monitor.rcMonitor.top};
				limits.ptMaxSize = {work.right - work.left, work.bottom - work.top};
			}
		}
		return result;
	}
#endif

	int script_w_ = 1920;
	int script_h_ = 1080;
	wxImage video_frame_img_;
	bool has_video_frame_ = false;

	image_embed::Request const& request_;
	std::filesystem::path exchange_;
	ProjectSettings settings_;
	RecentImages recent_;
	EditorActions actions_;
	EditorShortcuts shortcuts_;
	Document *batch_doc_ = nullptr;
	std::optional<LayerEffects> copied_style_;
	std::vector<Document> docs_;
	int active_doc_ = -1;
	bool has_original_tab_ = false;
	bool showing_home_ = true;
	int untitled_counter_ = 1;

	ToolOptionsState opts_;
	std::vector<ToolSlot> tool_slots_;
	wxString fold_name_override_;

	Document::CutCopyBuffer internal_clip_;

	// Top-level chrome
	wxPanel *menu_bar_panel_ = nullptr;
	std::vector<wxString> menu_names_;
	std::vector<EditorButton *> menu_buttons_;
	wxPanel *home_panel_ = nullptr;
	wxPanel *editor_panel_ = nullptr;

	// Home screen widgets
	wxPanel *home_cards_panel_ = nullptr;
	wxRect hovered_card_;
	wxButton *home_back_btn_ = nullptr;
	std::optional<wxImage> home_clip_img_;
	wxBitmap home_clip_thumb_, home_video_thumb_;

	// Editor widgets
	wxPanel *options_bar_ = nullptr;
	wxBoxSizer *options_dynamic_sizer_ = nullptr;
	wxPanel *doc_tabs_panel_ = nullptr;
	wxPanel *toolbar_panel_ = nullptr;
	bool double_toolbar_ = false;
	wxPanel *right_dock_ = nullptr;
	wxPanel *dock_rail_ = nullptr;
	PsCanvasPanel *canvas_ = nullptr;
	image_editor::ui::TransformBar *transform_bar_ = nullptr;
	wxPanel *status_bar_ = nullptr;
	wxStaticText *status_zoom_lbl_ = nullptr;
	wxStaticText *status_dim_lbl_ = nullptr;
	wxString document_size_;
	bool show_coordinates_ = false;

	// Right top panel group (History | Properties | Color)
	InspectorPanel *inspector_ = nullptr;
	int top_right_tab_ = 0;
	wxPanel *top_right_tabs_ = nullptr;
	wxPanel *history_panel_ = nullptr;
	wxPanel *props_panel_ = nullptr;
	wxPanel *color_panel_ = nullptr;
	wxPanel *swatches_panel_ = nullptr;
	wxPanel *history_list_canvas_ = nullptr;
	EditorNumber *prop_comp_spin_ = nullptr;
	wxTextCtrl *prop_fold_name_ = nullptr;
	EditorCheck *prop_fit_script_cb_ = nullptr;
	EditorCheck *prop_ref_frame_cb_ = nullptr;
	wxStaticText *prop_layer_info_ = nullptr;
	EditorSlider *col_r_sl_ = nullptr, *col_g_sl_ = nullptr, *col_b_sl_ = nullptr;
	wxStaticText *col_hex_lbl_ = nullptr;
	wxPanel *col_preview_ = nullptr;
	bool syncing_ui_ = false;

	// Right bottom panel group (Layers | Channels | Paths)
	int bot_right_tab_ = 0;
	wxPanel *bot_right_tabs_ = nullptr;
	wxPanel *layers_panel_ = nullptr;
	wxPanel *channels_panel_ = nullptr;
	wxPanel *paths_panel_ = nullptr;
	EditorChoice *blend_choice_ = nullptr;
	EditorNumber *opacity_spin_ = nullptr;
	EditorNumber *fill_spin_ = nullptr;
	EditorButton *lock_trans_btn_ = nullptr;
	EditorButton *lock_px_btn_ = nullptr;
	EditorButton *lock_pos_btn_ = nullptr;
	EditorButton *lock_all_btn_ = nullptr;
	wxPanel *layers_list_canvas_ = nullptr;
	int layer_filter_ = 0;
	int history_scroll_ = 0;
	int layers_scroll_y_ = 0;
	int shown_layer_id_ = 0;
	std::optional<TextMetadata> shown_type_;
	bool options_refresh_pending_ = false;
	std::vector<int> selected_layer_ids_;
	struct LayerDrag {
		int id = 0;
		wxPoint start;
		bool select_on_click = false;
		int target = -1;
		LayerDrop placement = LayerDrop::Above;
		wxRect marker;
	} layer_drag_;
	int hover_tool_slot_ = -1;
	std::chrono::steady_clock::time_point percentage_time_{};
	int percentage_digit_ = -1;
	int percentage_layer_ = 0;
	bool percentage_alternate_ = false;

	Document *Doc() {
		if (batch_doc_) return batch_doc_;
		if (active_doc_ < 0 || active_doc_ >= static_cast<int>(docs_.size())) return nullptr;
		return &docs_[static_cast<size_t>(active_doc_)];
	}

	void InitToolSlots() {
		tool_slots_ = {
			{{ToolId::Move}, 'V'},
			{{ToolId::MarqueeRect, ToolId::MarqueeEllipse, ToolId::MarqueeRow, ToolId::MarqueeColumn}, 'M'},
			{{ToolId::Lasso, ToolId::LassoPolygon, ToolId::MagneticLasso, ToolId::SelectionBrush}, 'L'},
			{{ToolId::MagicWand, ToolId::QuickSelection, ToolId::ObjectSelection}, 'W'},
			{{ToolId::Crop}, 'C'},
			{{ToolId::Frame}, 'K'},
			{{ToolId::Eyedropper, ToolId::ColorSampler, ToolId::Ruler, ToolId::Count}, 'I'},
			{{ToolId::SpotHeal, ToolId::HealingBrush, ToolId::Patch, ToolId::RedEye}, 'J'},
			{{ToolId::Brush, ToolId::Pencil, ToolId::ColorReplacement, ToolId::MixerBrush}, 'B'},
			{{ToolId::CloneStamp}, 'S'},
			{{ToolId::HistoryBrush}, 'Y'},
			{{ToolId::Eraser, ToolId::BackgroundEraser, ToolId::MagicEraser}, 'E'},
			{{ToolId::Gradient, ToolId::PaintBucket}, 'G'},
			{{ToolId::Blur, ToolId::Sharpen, ToolId::Smudge}, 'R'},
			{{ToolId::AdjustmentBrush}, 0},
			{{ToolId::Dodge, ToolId::Burn, ToolId::Sponge}, 'O'},
			{{ToolId::Pen, ToolId::FreeformPen, ToolId::AddAnchor, ToolId::DeleteAnchor, ToolId::ConvertAnchor}, 'P'},
			{{ToolId::TypeHorizontal, ToolId::TypeVertical}, 'T'},
			{{ToolId::PathSelect, ToolId::DirectSelect}, 'A'},
			{{ToolId::ShapeRect, ToolId::ShapeRoundedRect, ToolId::ShapeEllipse, ToolId::ShapePolygon, ToolId::ShapeLine}, 'U'},
			{{ToolId::Hand}, 'H'},
			{{ToolId::Zoom}, 'Z'}
		};
		opts_.active_tool = ToolId::MarqueeRect;
		opts_.fg = {0, 0, 0, 255};
		opts_.bg = {255, 255, 255, 255};
		opts_.brush.size = 24;
		opts_.brush.hardness = 85;
	}

	bool FinishTransform() {
		if (!canvas_ || !canvas_->IsFreeTransformActive()) return true;
		canvas_->SetFocus();
		return canvas_->CommitFreeTransform();
	}

	void SwitchToHome(bool home) {
		if (home && !FinishTransform()) return;
		showing_home_ = home;
		if (home) {
			home_clip_img_ = ReadClipboardImage();
			recent_.SetQuickItem(RecentKind::Clipboard, home_clip_img_.value_or(wxImage()));
			if (home_clip_img_) home_clip_thumb_ = MakeThumb(*home_clip_img_, FromDIP(158), FromDIP(134));
		}
		home_back_btn_->Show(!docs_.empty());
		home_back_btn_->GetParent()->Layout();
		home_panel_->Show(home);
		editor_panel_->Show(!home);
		Layout();
		if (home) home_cards_panel_->Refresh(false);
		else if (canvas_) canvas_->SetFocus();
	}

	void SelectTool(ToolId id) {
		if (!FinishTransform()) return;
		if (canvas_ && id != opts_.active_tool) canvas_->ToolChanging();
		if (canvas_ && canvas_->IsCropActive() && id != ToolId::Crop)
			canvas_->CancelCrop();
		if (canvas_ && canvas_->IsQuickMask() && !canvas_->IsQuickMaskTool(id)) canvas_->SetQuickMask(false, false);
		opts_.active_tool = id;
		percentage_digit_ = -1;
		for (auto& slot : tool_slots_) {
			for (size_t i = 0; i < slot.tools.size(); ++i) {
				if (slot.tools[i] == id) { slot.selected = i; break; }
			}
		}
		if (id == ToolId::Crop && canvas_ && Doc())
			canvas_->BeginCrop();
		RebuildOptionsBar();
		toolbar_panel_->Refresh(false);
		if (canvas_) {
			canvas_->SetFocus();
			canvas_->Refresh(false);
		}
	}

	void OpenDocumentTab(Document doc) {
		if (!FinishTransform()) return;
		canvas_->SetDocument(nullptr);
		docs_.push_back(std::move(doc));
		active_doc_ = static_cast<int>(docs_.size()) - 1;
		SwitchToHome(false);
		ActivateDoc(active_doc_);
	}

	void ActivateDoc(int idx) {
		if (!FinishTransform()) return;
		percentage_digit_ = -1;
		if (layers_list_canvas_ && layers_list_canvas_->HasCapture()) layers_list_canvas_->ReleaseMouse();
		layer_drag_ = {};
		selected_layer_ids_.clear();
		shown_layer_id_ = 0;
		layers_scroll_y_ = 0;
		if (idx < 0 || idx >= static_cast<int>(docs_.size())) {
			active_doc_ = -1;
			canvas_->SetDocument(nullptr);
			SwitchToHome(true);
			return;
		}
		active_doc_ = idx;
		canvas_->SetDocument(&docs_[static_cast<size_t>(idx)]);
		SyncAllPanels();
	}

	void CycleDoc(bool previous) {
		int count = static_cast<int>(docs_.size());
		if (count > 1) ActivateDoc((active_doc_ + (previous ? count - 1 : 1)) % count);
	}

	void CloseDoc(int idx) {
		if (!FinishTransform()) return;
		if (idx < 0 || idx >= static_cast<int>(docs_.size())) return;
		canvas_->SetDocument(nullptr);
		docs_.erase(docs_.begin() + idx);
		if (idx == 0) has_original_tab_ = false;
		if (idx < active_doc_) --active_doc_;
		if (docs_.empty()) ActivateDoc(-1);
		else ActivateDoc(std::min(active_doc_, static_cast<int>(docs_.size()) - 1));
	}

	void CreateNewDocInteractive() {
		auto clipboard = ReadClipboardImage();
		std::optional<wxSize> clip_sz;
		if (clipboard && clipboard->IsOk())
			clip_sz = wxSize(clipboard->GetWidth(), clipboard->GetHeight());
		std::vector<NewDocPreset> rec;
		for (auto const& r : recent_.Entries())
			rec.push_back({r.name, r.width, r.height, 72, false});
		auto spec = ShowNewDocumentDialog(this, script_w_, script_h_, clip_sz, rec, opts_.bg,
			wxString::Format(_("Untitled-%d"), untitled_counter_), to_wx(request_.user_dir));
		if (!spec) return;
		++untitled_counter_;
		if (spec->from_clipboard && clipboard && clipboard->IsOk() &&
			spec->width == clipboard->GetWidth() && spec->height == clipboard->GetHeight() && !spec->bg_mode) {
			auto doc = Document::CreateFromImage(spec->name,
				clipboard->GetWidth(), clipboard->GetHeight(),
				WxImageToRGBA(*clipboard), from_wx(_("Layer 1")), spec->dpi);
			OpenDocumentTab(std::move(doc));
			return;
		}
		std::optional<RGBA> bg;
		if (spec->bg_mode == 1) bg = RGBA{255, 255, 255, 255};
		else if (spec->bg_mode == 2) bg = RGBA{0, 0, 0, 255};
		else if (spec->bg_mode == 3) bg = spec->background;
		auto doc = Document::CreateBlank(spec->name, spec->width, spec->height, spec->dpi, bg, from_wx(_("Layer 1")));
		if (spec->from_clipboard && clipboard) {
			int w = clipboard->GetWidth(), h = clipboard->GetHeight();
			doc.AddImageLayer(from_wx(_("Pasted Layer")), w, h, WxImageToRGBA(*clipboard),
				(spec->width - w) / 2, (spec->height - h) / 2);
		}
		OpenDocumentTab(std::move(doc));
	}

	void OpenFilePath(wxString path, bool place_as_layer, bool composite = false, bool first = true) {
		auto doc = LoadImageFile(this, path, composite || place_as_layer);
		if (!doc || doc->layers.empty()) return;
		bool place = place_as_layer && Doc() && !showing_home_;
		auto const& layer = doc->layers.front();
		bool plain = doc->layers.size() == 1 && layer.visible && !layer.x && !layer.y &&
			layer.width == doc->width && layer.height == doc->height && !layer.has_mask &&
			!layer.IsParametric() && !layer.effects.HasAnyActive() && layer.opacity == 100 &&
			layer.fill_opacity == 100 && layer.blend_mode == BlendMode::Normal;
		std::vector<uint8_t> pixels;
		if (!plain) pixels = doc->Composite(false, false);
		recent_.Remember(path, doc->width, doc->height, plain ? layer.rgba : pixels);
		if (place) {
			if (plain) pixels = std::move(doc->layers.front().rgba);
			if (first && canvas_->CanFramePlace()) {
				canvas_->FramePlace(std::move(pixels), doc->width, doc->height);
				return;
			}
			auto *d = Doc();
			d->AddImageLayer(doc->name, doc->width, doc->height, std::move(pixels),
				(d->width - doc->width) / 2, (d->height - doc->height) / 2);
			canvas_->RebuildComposite();
			SyncAllPanels();
		}
		else OpenDocumentTab(std::move(*doc));
	}

	void OpenFileDialogInteractive(bool place_as_layer, bool composite = false) {
		wxFileDialog dlg(this, place_as_layer ? _("Place Embedded") : _("Open"), "", "",
			composite ? wxString("Photoshop (*.psd)|*.psd") : ImageFileWildcard(),
			wxFD_OPEN | wxFD_FILE_MUST_EXIST | wxFD_MULTIPLE);
		if (dlg.ShowModal() != wxID_OK) return;
		wxArrayString paths;
		dlg.GetPaths(paths);
		for (size_t i = 0; i < paths.size(); ++i) OpenFilePath(paths[i], place_as_layer, composite, i == 0);
	}

	void FromPhotoshop(int command) {
		if (command == ID_FILE_PHOTOSHOP_LAYERS) {
			if (auto layers = CapturePhotoshopLayers(this)) OpenDocumentTab(std::move(*layers));
			return;
		}
		wxString title;
		PhotoshopSource source;
		auto image = CapturePhotoshop(this, title, command == ID_FILE_PHOTOSHOP_WITH_SOURCE ? &source : nullptr);
		if (!image.IsOk()) return;
		std::string name = from_wx(wxFileName(title).GetName());
		int w = image.GetWidth(), h = image.GetHeight();
		auto pixels = WxImageToRGBA(image);
		auto *d = Doc();
		if (command == ID_FILE_GET_PHOTOSHOP || !d || showing_home_) {
			auto doc = Document::CreateFromImage(name, w, h, std::move(pixels), from_wx(title));
			if (source) {
				doc.photoshop_source = std::move(source);
				doc.history.back().photoshop_source = doc.photoshop_source;
			}
			OpenDocumentTab(std::move(doc));
			return;
		}
		if (canvas_->IsCropActive()) canvas_->CancelCrop();
		if (canvas_->IsQuickMask()) canvas_->SetQuickMask(false);
		if (command == ID_FILE_UPDATE_PHOTOSHOP || source) {
			if (!d->UpdateFromComposite(name, w, h, std::move(pixels), from_wx(_("Before Photoshop")), std::move(source))) {
				wxMessageBox(_("The image or a retained layer is too large."), _("Canvas Size"), wxOK | wxICON_WARNING, this);
				return;
			}
			selected_layer_ids_.clear();
			canvas_->RebuildSelectionOutline();
		}
		else d->AddImageLayer(name, w, h, std::move(pixels), (d->width - w) / 2, (d->height - h) / 2);
		canvas_->RebuildComposite();
		SyncAllPanels();
	}

	void PasteFromClipboard(bool force_new_doc, bool in_place = false) {
		auto img = ReadClipboardImage();
		bool new_doc = force_new_doc || showing_home_ || !Doc();
		Document::CutCopyBuffer buffer;
		if (img && img->IsOk()) {
			buffer.width = img->GetWidth();
			buffer.height = img->GetHeight();
			buffer.rgba = WxImageToRGBA(*img);
			in_place = in_place && internal_clip_.width == buffer.width && internal_clip_.height == buffer.height &&
				internal_clip_.rgba == buffer.rgba;
			if (in_place) {
				buffer.x = internal_clip_.x;
				buffer.y = internal_clip_.y;
			}
		}
		else if (!new_doc && internal_clip_.IsOk()) buffer = internal_clip_;
		else {
			wxMessageBox(_("No image found in clipboard."), _("Image Embed"), wxOK | wxICON_INFORMATION, this);
			return;
		}
		if (new_doc) {
			std::string title = from_wx(wxString::Format(_("Clipboard-%d"), untitled_counter_++));
			OpenDocumentTab(Document::CreateFromImage(title, buffer.width, buffer.height,
				std::move(buffer.rgba), from_wx(_("Layer 1"))));
		}
		else if (!in_place && canvas_->CanFramePlace()) {
			canvas_->FramePlace(std::move(buffer.rgba), buffer.width, buffer.height);
		}
		else {
			Doc()->PasteBuffer(std::move(buffer), from_wx(_("Pasted Layer")), in_place);
			canvas_->RebuildSelectionOutline();
			canvas_->RebuildComposite();
			SyncAllPanels();
		}
	}

	void CreateFromVideoFrame() {
		if (!has_video_frame_ || !video_frame_img_.IsOk()) return;
		std::string title = from_wx(wxString::Format(_("Frame-%d"), untitled_counter_++));
		auto doc = Document::CreateBlank(title, script_w_, script_h_, 72, std::nullopt, from_wx(_("Layer 1")));
		doc.SetReferenceLayer(video_frame_img_.GetWidth(), video_frame_img_.GetHeight(),
			WxImageToRGBA(video_frame_img_), from_wx(_("Video Frame (Reference)")), true);
		doc.history.clear();
		doc.PushHistory("New");
		OpenDocumentTab(std::move(doc));
	}

	void OnFilesDropped(std::vector<wxString> const& files) {
		if (!FinishTransform()) return;
		bool place = !showing_home_ && Doc() != nullptr;
		for (size_t i = 0; i < files.size(); ++i) {
			OpenFilePath(files[i], place, false, i == 0);
		}
	}

	bool HostAvailable() {
		if (wxProcess::Exists(request_.parent_pid)) return true;
		wxMessageBox(_("Aegisub has closed. Save the image project with Ctrl+Shift+S, then reopen it from Image Embed."),
			_("Image Embed"), wxOK | wxICON_WARNING, this);
		return false;
	}

	void SaveAndEmbed() {
		auto *d = Doc();
		if (!d || !HostAvailable() || !FinishTransform()) return;
		if (canvas_->IsCropActive()) canvas_->CommitCrop();
		if (canvas_->IsCropActive()) return;

		auto rgba = d->Composite(/*include_reference=*/false, /*apply_channels=*/false);
		bool has_visible = false;
		for (size_t i = 3; i < rgba.size(); i += 4) {
			if (rgba[i] > 0) { has_visible = true; break; }
		}
		if (!has_visible) {
			wxMessageBox(_("The image is completely transparent (note: the Video Frame reference layer is not exported). Paint, paste, or place an image layer before saving."),
				_("Image Embed"), wxOK | wxICON_WARNING, this);
			return;
		}

		int out_w = d->width;
		int out_h = d->height;
		int out_x = 0;
		int out_y = 0;
		if (settings_.fit && script_w_ > 0 && script_h_ > 0 &&
			(out_w != script_w_ || out_h != script_h_)) {
			// Fit proportionally inside script PlayRes if larger, or scale cleanly when matching aspect
			double aspect_doc = static_cast<double>(out_w) / std::max(1, out_h);
			double aspect_scr = static_cast<double>(script_w_) / std::max(1, script_h_);
			if (script_w_ <= 8192 && script_h_ <= 8192 && std::fabs(aspect_doc - aspect_scr) < 0.02) {
				rgba = ResampleRGBA(rgba, out_w, out_h, script_w_, script_h_, ResampleMethod::Bicubic);
				out_w = script_w_;
				out_h = script_h_;
			}
			else if (out_w > script_w_ || out_h > script_h_) {
				double sc = std::min(static_cast<double>(script_w_) / out_w,
					static_cast<double>(script_h_) / out_h);
				int nw = std::max(1, static_cast<int>(std::lround(out_w * sc)));
				int nh = std::max(1, static_cast<int>(std::lround(out_h * sc)));
				rgba = ResampleRGBA(rgba, out_w, out_h, nw, nh, ResampleMethod::Bicubic);
				out_w = nw;
				out_h = nh;
				out_x = (script_w_ - out_w) / 2;
				out_y = (script_h_ - out_h) / 2;
			}
			else {
				out_x = (script_w_ - out_w) / 2;
				out_y = (script_h_ - out_h) / 2;
			}
		}

		image_embed::Result result;
		result.replace = has_original_tab_ && active_doc_ == 0;
		auto name = fold_name_override_.Trim().Trim(false);
		result.name = name.empty() ? d->name : from_wx(name);
		wxProgressDialog progress(_("Image Embed"), _("Encoding image into seam-free ASS drawings..."),
			1000, this, wxPD_APP_MODAL | wxPD_AUTO_HIDE | wxPD_ELAPSED_TIME);
		try {
			int last = -1;
			auto update = [&](int value, wxString const& label) {
				if (value >= last + 5) progress.Update(last = value, label);
			};
			auto raster = imagemask::PrepareRGBA(out_x, out_y, out_w, out_h, std::move(rgba), settings_.compression,
				[&](size_t done, size_t total) { update(static_cast<int>(done * 300 / total), _("Optimizing image colors...")); });
			result.drawings = imagemask::EncodeTexts(raster, &request_.style,
				[&](size_t done, size_t total) { update(300 + static_cast<int>(done * 550 / total), _("Generating MPV-safe ASS drawings...")); });
			if (result.drawings.empty()) {
				wxMessageBox(_("The image is fully transparent; no subtitle lines were generated."), _("Image Embed"), wxOK, &progress);
				return;
			}
			progress.Update(860, _("Saving editable layers..."));
			if (!SaveRevision(&progress, *d, request_.user_dir, settings_, result)) return;
			progress.Update(960, _("Returning to Aegisub..."));
			if (!HostAvailable()) return;
			image_embed::Writer(exchange_).Write(result);
			progress.Update(1000);
		}
		catch (std::exception const&) {
			wxMessageBox(_("Could not return the drawing to Aegisub. Save the project before closing."), _("Image Embed"), wxOK | wxICON_ERROR, &progress);
			return;
		}
		EndModal(wxID_OK);
	}

	void AppendStyleMenu(wxMenu& menu, Layer const *layer) {
		bool allowed = layer && !layer->is_group && !layer->is_reference && !layer->IsAdjustment();
		bool has = allowed && layer->effects.HasEffects();
		menu.Append(ID_LAYER_STYLE, _("Layer Style (fx)..."))->Enable(allowed && !layer->lock_all);
		menu.Append(ID_STYLE_COPY, _("Copy Layer Style"))->Enable(has);
		menu.Append(ID_STYLE_PASTE, _("Paste Layer Style"))->Enable(allowed && !layer->lock_all && copied_style_.has_value());
		menu.Append(ID_STYLE_CLEAR, _("Clear Layer Style"))->Enable(has && !layer->lock_all);
		menu.Append(ID_STYLE_TOGGLE, has && layer->effects.enabled ? _("Hide Effects") : _("Show Effects"))->Enable(has && !layer->lock_all);
	}

	// ========================================================================
	// Menu Bar (Editor menu strip)
	// ========================================================================
#ifdef __WXMSW__
	void AppendPhotoshopToolsMenu(wxMenu& menu, bool has_doc) {
		auto *native = new EditorMenu;
		AppendPhotoshopTools(*native, has_doc ? Doc() : nullptr);
		menu.AppendSubMenu(native, _("Photoshop Tools"))->Enable(has_doc);
	}

	void AppendPhotoshopMenu(wxMenu& menu, bool has_doc) {
		menu.Append(ID_PHOTOSHOP_SESSION, _("Edit in Photoshop") + "...\tF12")->Enable(has_doc);
		menu.Append(ID_FILE_SEND_PHOTOSHOP, _("Edit in Photoshop...") + "\tAlt+Ctrl+P")->Enable(has_doc);
		menu.Append(ID_FILE_UPDATE_PHOTOSHOP, _("Update Canvas from Photoshop") + "\tAlt+Shift+Ctrl+P")->Enable(has_doc);
		menu.Append(ID_FILE_PHOTOSHOP_WITH_SOURCE, has_doc ? _("Update Canvas and Embed Photoshop Source")
			: _("Open from Photoshop with Embedded Source"));
		menu.Append(ID_FILE_GET_PHOTOSHOP, _("Open from Photoshop") + "\tShift+Ctrl+P");
		menu.Append(ID_FILE_PHOTOSHOP_LAYERS, _("Open Layers from Photoshop"));
		menu.Append(ID_FILE_PLACE_PHOTOSHOP, _("Place from Photoshop as Layer"))->Enable(has_doc);
	}
#endif

	void AppendSourceMenu(wxMenu& menu) {
		if (showing_home_ || !Doc() || !Doc()->photoshop_source) return;
		auto *source = new EditorMenu;
#ifdef __WXMSW__
		source->Append(ID_PHOTOSHOP_SOURCE_SESSION, _("Continue Editing Source in Photoshop..."));
		source->Append(ID_FILE_EDIT_PHOTOSHOP_SOURCE, _("Edit a Copy of the Source in Photoshop..."));
#endif
		source->Append(ID_FILE_EXPORT_PHOTOSHOP_SOURCE, _("Export Embedded Photoshop Source"));
		source->Append(ID_FILE_REMOVE_PHOTOSHOP_SOURCE, _("Remove Embedded Photoshop Source"));
		menu.AppendSubMenu(source, _("Embedded Photoshop Source"));
	}

	void AppendRecentMenu(wxMenu& menu) {
		auto *recent = new EditorMenu;
		for (auto const& file : recent_.Entries()) {
			auto name = file.path;
			name.Replace("&", "&&");
			name.Replace("\t", " ");
			auto *item = recent->Append(wxID_ANY, name);
			recent->Bind(wxEVT_MENU, [this, path = file.path](wxCommandEvent&) {
				OpenFilePath(path, false);
			}, item->GetId());
		}
		if (!recent_.Entries().empty()) recent->AppendSeparator();
		auto *clear = recent->Append(wxID_ANY, _("Clear Recent File List"));
		recent->Bind(wxEVT_MENU, [this](wxCommandEvent&) {
			recent_.Clear();
			home_cards_panel_->Refresh(false);
		}, clear->GetId());
		clear->Enable(!recent_.Empty());
		if (recent_.HasHiddenItems()) {
			auto *restore = recent->Append(wxID_ANY, _("Restore Hidden Quick Items"));
			recent->Bind(wxEVT_MENU, [this](wxCommandEvent&) {
				recent_.RestoreQuickItems();
				home_cards_panel_->Refresh(false);
			}, restore->GetId());
		}
		menu.AppendSubMenu(recent, _("Open Recent"))->Enable(!recent_.Empty() || recent_.HasHiddenItems());
	}

	void BuildMenu(EditorMenu& menu, int idx, bool searching = false) {
		bool has_doc = Doc() != nullptr && !showing_home_;
		auto add = [&](int id, wxString const& label, bool enabled = true) {
			auto *it = menu.Append(id, label);
			it->Enable(enabled);
			return it;
		};

		if (idx == 0) { // File
			add(ID_FILE_NEW, _("New...\tCtrl+N"));
			add(ID_FILE_OPEN, _("Open...\tCtrl+O"));
			if (!searching) AppendRecentMenu(menu);
			add(ID_FILE_OPEN_PSD_COMPOSITE, _("Open PSD Composite..."));
			add(ID_FILE_PLACE, _("Place Embedded..."), has_doc);
#ifdef __WXMSW__
			AppendPhotoshopMenu(menu, has_doc);
#endif
			AppendSourceMenu(menu);
			add(ID_FILE_PASTE_NEW, _("New from Clipboard"));
			if (has_video_frame_) add(ID_FILE_LOAD_VIDEO_FRAME, _("New with Current Video Frame"));
			menu.AppendSeparator();
			add(ID_FILE_SAVE_EMBED, _("Save & Embed into Subtitles\tCtrl+S"), has_doc);
			add(ID_FILE_SAVE_PROJECT, _("Save Image Project...") + "\tShift+Ctrl+S", has_doc);
			add(ID_FILE_SAVE_PSD, _("Save as PSD..."), has_doc);
			add(ID_FILE_EXPORT_PNG, _("Export as PNG..."), has_doc);
			add(ID_FILE_EXPORT_AS, _("Export As...") + "\tAlt+Shift+Ctrl+W", has_doc);
			add(ID_FILE_EXPORT_LAYERS, _("Layers to Files..."), has_doc);
			menu.AppendSeparator();
			add(ID_FILE_CLOSE_DOC, _("Close\tCtrl+W"), has_doc);
			add(ID_FILE_CLOSE_ALL, _("Close All") + "\tAlt+Ctrl+W", has_doc);
			add(ID_FILE_EXIT, _("Exit\tCtrl+Q"));
		}
		else if (idx == 1) { // Edit
			add(ID_EDIT_UNDO, _("Undo\tCtrl+Z"), has_doc && (canvas_->IsFreeTransformActive() || canvas_->IsCropActive() || Doc()->CanUndo()));
			add(ID_EDIT_REDO, _("Redo\tShift+Ctrl+Z"), has_doc &&
				(canvas_->IsFreeTransformActive() ? canvas_->CanStepTransform(1) :
				 canvas_->IsCropActive() ? canvas_->CanStepCrop(1) : Doc()->CanRedo()));
			add(ID_EDIT_FADE, _("Fade...") + "\tShift+Ctrl+F", has_doc && CanFade(*Doc()));
			menu.AppendSeparator();
			add(ID_EDIT_CUT, _("Cut\tCtrl+X"), has_doc);
			add(ID_EDIT_COPY, _("Copy\tCtrl+C"), has_doc);
			add(ID_EDIT_COPY_MERGED, _("Copy Merged\tShift+Ctrl+C"), has_doc);
			add(ID_EDIT_PASTE, _("Paste\tCtrl+V"));
			add(ID_PASTE_IN_PLACE, _("Paste in Place") + "\tShift+Ctrl+V", has_doc);
			add(ID_EDIT_CLEAR, _("Clear\tDel"), has_doc);
			add(DeleteAndFillSelectionCommand, _("Delete and Fill Selection") + "\tShift+Del", has_doc && Doc()->selection.active);
			menu.AppendSeparator();
			add(ID_EDIT_FILL, _("Fill...\tShift+F5"), has_doc && CanFill(*Doc()));
			add(StrokeSelectionCommand, _("Stroke..."), has_doc);
			add(ID_EDIT_CONTENT_FILL, _("Content-Aware Fill..."), has_doc && Doc()->selection.active);
			add(ID_EDIT_FREE_TRANSFORM, _("Free Transform\tCtrl+T"), has_doc);
			auto *layer = has_doc ? Doc()->ActiveLayer() : nullptr;
			bool can_copy = layer && !layer->is_group && !Doc()->editing_mask && selected_layer_ids_.size() < 2;
			add(ID_TRANSFORM_COPY, _("Free Transform Copy") + "\tAlt+Ctrl+T", can_copy);
			auto *tf = new EditorMenu;
			tf->Append(ID_TRANSFORM_AGAIN, _("Transform Again") + "\tShift+Ctrl+T")->Enable(canvas_->CanRepeatTransform());
			tf->Append(ID_TRANSFORM_AGAIN_COPY, _("Transform Again with Copy") + "\tAlt+Shift+Ctrl+T")->Enable(can_copy && canvas_->CanRepeatTransform());
			tf->AppendSeparator();
			tf->Append(ID_TRANSFORM_SCALE, _("Scale"));
			tf->Append(ID_TRANSFORM_ROTATE, _("Rotate"));
			tf->Append(ID_TRANSFORM_SKEW, _("Skew"));
			tf->Append(ID_TRANSFORM_DISTORT, _("Distort"));
			tf->Append(ID_TRANSFORM_PERSPECTIVE, _("Perspective"));
			tf->Append(ID_TRANSFORM_WARP, _("Warp"));
			tf->AppendSeparator();
			tf->Append(ID_EDIT_ROT_180, _("Rotate 180 deg"));
			tf->Append(ID_EDIT_ROT_90CW, _("Rotate 90 Clockwise"));
			tf->Append(ID_EDIT_ROT_90CCW, _("Rotate 90 Counter Clockwise"));
			tf->AppendSeparator();
			tf->Append(ID_EDIT_FLIP_H, _("Flip Horizontal"));
			tf->Append(ID_EDIT_FLIP_V, _("Flip Vertical"));
			menu.AppendSubMenu(tf, _("Transform"))->Enable(has_doc);
			add(ID_TRANSFORM_CONTENT, _("Content-Aware Scale") + "\tAlt+Shift+Ctrl+C", layer && !layer->is_group && selected_layer_ids_.size() < 2);
			add(ID_TRANSFORM_PUPPET, _("Puppet Warp"), has_doc);
			menu.AppendSeparator();
			add(ID_EDIT_DEFINE_PATTERN, _("Define Pattern..."), has_doc);
			add(ID_HELP_SHORTCUTS, _("Keyboard Shortcuts...") + "\tAlt+Shift+Ctrl+K");
		}
		else if (idx == 2) { // Image
			auto *adj = new EditorMenu;
			adj->Append(ID_IMG_BRIGHTNESS, _("Brightness/Contrast..."));
			adj->Append(ID_IMG_LEVELS, _("Levels...\tCtrl+L"));
			adj->Append(ID_IMG_CURVES, _("Curves...\tCtrl+M"));
			adj->Append(ID_IMG_EXPOSURE, _("Exposure..."));
			adj->AppendSeparator();
			adj->Append(ID_IMG_HUESAT, _("Hue/Saturation...\tCtrl+U"));
			adj->Append(ID_IMG_COLORBAL, _("Color Balance...\tCtrl+B"));
			adj->Append(ID_IMG_BW, _("Black & White...") + "\tAlt+Shift+Ctrl+B");
			adj->AppendSeparator();
			adj->Append(ID_IMG_INVERT, _("Invert\tCtrl+I"));
			adj->Append(ID_IMG_POSTERIZE, _("Posterize..."));
			adj->Append(ID_IMG_THRESHOLD, _("Threshold..."));
			adj->Append(ID_IMG_DESATURATE, _("Desaturate\tShift+Ctrl+U"));
			AppendImageCommands(*adj, has_doc ? Doc() : nullptr);
			menu.AppendSubMenu(adj, _("Adjustments"))->Enable(has_doc);
			menu.AppendSeparator();
			add(ID_IMG_AUTO_TONE, _("Auto Tone") + "\tShift+Ctrl+L", has_doc);
			add(ID_IMG_AUTO_CONTRAST, _("Auto Contrast") + "\tAlt+Shift+Ctrl+L", has_doc);
			add(ID_IMG_AUTO_COLOR, _("Auto Color") + "\tShift+Ctrl+B", has_doc);
			menu.AppendSeparator();
			add(ID_FILE_DUPLICATE, _("Duplicate Image"), has_doc);
			add(ID_IMG_SIZE, _("Image Size...\tAlt+Ctrl+I"), has_doc);
			add(ID_IMG_CANVAS_SIZE, _("Canvas Size...\tAlt+Ctrl+C"), has_doc);
			auto *rot = new EditorMenu;
			rot->Append(ID_IMG_ROT_180, _("180 deg"));
			rot->Append(ID_IMG_ROT_90CW, _("90 Clockwise"));
			rot->Append(ID_IMG_ROT_90CCW, _("90 Counter Clockwise"));
			rot->Append(ID_IMG_ROT_ARBITRARY, _("Arbitrary..."));
			rot->AppendSeparator();
			rot->Append(ID_IMG_FLIP_H, _("Flip Canvas Horizontal"));
			rot->Append(ID_IMG_FLIP_V, _("Flip Canvas Vertical"));
			menu.AppendSubMenu(rot, _("Image Rotation"))->Enable(has_doc);
			add(ID_IMG_CROP_SEL, _("Crop"), has_doc && Doc()->selection.active);
			add(ID_IMG_TRIM_OPTIONS, _("Trim..."), has_doc);
			add(ID_IMG_REVEAL_ALL, _("Reveal All"), has_doc);
		}
		else if (idx == 3) { // Layer
			auto *layer = has_doc ? Doc()->ActiveLayer() : nullptr;
			add(ID_LAYER_NEW_DIALOG, _("New Layer...") + "\tShift+Ctrl+N", has_doc);
			add(ID_LAYER_NEW, _("New Layer") + "\tAlt+Shift+Ctrl+N", has_doc);
			add(ID_LAYER_NEW_GROUP, _("New Group"), has_doc);
			add(ID_LAYER_GROUP, _("Group Layers") + "\tCtrl+G", layer && !layer->is_reference);
			add(ID_LAYER_UNGROUP, _("Ungroup Layers") + "\tShift+Ctrl+G", layer && layer->is_group);
			add(ID_LAYER_VIA_COPY, _("Layer via Copy\tCtrl+J"), has_doc);
			add(ID_LAYER_VIA_CUT, _("Layer via Cut\tShift+Ctrl+J"), layer && !layer->is_group && Doc()->selection.active &&
				!layer->IsLockedForErase(Doc()->editing_mask));
			menu.AppendSeparator();
			add(ID_LAYER_DUP, selected_layer_ids_.size() > 1 ? _("Duplicate Layers") : _("Duplicate Layer"), has_doc);
			add(ID_LAYER_DELETE, selected_layer_ids_.size() > 1 ? _("Delete Selected Layers") : _("Delete Layer"),
				layer && !layer->lock_all && Doc()->layers.size() > 1);
			add(ID_LAYER_RENAME, _("Rename Layer..."), has_doc);
			menu.AppendSeparator();
			AppendAdjustmentCommands(menu, has_doc ? Doc() : nullptr);
			menu.AppendSeparator();
			AppendStyleMenu(menu, layer);
			auto *msk = new EditorMenu;
			bool has_mask = layer && layer->has_mask;
			msk->Append(ID_LAYER_MASK_REVEAL, _("Reveal All"))->Enable(!has_mask);
			msk->Append(ID_LAYER_MASK_HIDE, _("Hide All"))->Enable(!has_mask);
			msk->AppendSeparator();
			msk->Append(ID_LAYER_MASK_TOGGLE, has_mask && !layer->mask_enabled ? _("Enable Layer Mask") : _("Disable Layer Mask"))->Enable(has_mask);
			msk->Append(ID_LAYER_MASK_INVERT, _("Invert Mask"))->Enable(has_mask);
			msk->Append(ID_LAYER_MASK_APPLY, _("Apply Layer Mask"))->Enable(has_mask && !layer->IsParametric());
			msk->Append(ID_LAYER_MASK_DELETE, _("Delete Layer Mask"))->Enable(has_mask);
			menu.AppendSubMenu(msk, _("Layer Mask"))->Enable(layer && !layer->is_group && !layer->is_reference && !layer->lock_all);
			menu.AppendSeparator();
			AppendArrangeCommands(menu, has_doc ? Doc() : nullptr, selected_layer_ids_);
			AppendLayerUtilities(menu, has_doc ? Doc() : nullptr, selected_layer_ids_);
			menu.AppendSeparator();
			AppendMergeCommand(menu, has_doc ? Doc() : nullptr, selected_layer_ids_);
			add(ID_LAYER_MERGE_VISIBLE, _("Merge Visible\tShift+Ctrl+E"), has_doc);
			add(ID_STAMP_VISIBLE, _("Stamp Visible") + "\tAlt+Shift+Ctrl+E", has_doc);
			add(ID_LAYER_FLATTEN, _("Flatten Image"), has_doc);
			if (has_video_frame_) {
				menu.AppendSeparator();
				add(ID_LAYER_TOGGLE_REF, _("Toggle Video Frame Reference"), has_doc);
			}
		}
		else if (idx == 4) { // Type
			add(ID_TYPE_HORIZ, _("Horizontal Type Tool\tT"), has_doc);
			add(ID_TYPE_VERT, _("Vertical Type Tool"), has_doc);
			AppendTypeCommands(menu, has_doc ? Doc() : nullptr);
		}
		else if (idx == 5) { // Select
			add(ID_SEL_ALL, _("All\tCtrl+A"), has_doc);
			add(ID_SEL_DESELECT, _("Deselect\tCtrl+D"), has_doc && Doc()->selection.active);
			add(ID_SEL_RESELECT, _("Reselect\tShift+Ctrl+D"), has_doc);
			add(ID_SEL_INVERSE, _("Inverse\tShift+Ctrl+I"), has_doc);
			menu.AppendSeparator();
			add(ID_SEL_SUBJECT, _("Subject"), has_doc);
			AppendSelectionCommands(menu, has_doc ? Doc() : nullptr);
			add(ID_MAKE_WORK_PATH, _("Make Work Path..."), has_doc && Doc()->selection.active);
		}
		else if (idx == 6) { // Filter
			auto *bl = new EditorMenu;
			bl->Append(ID_FLT_GAUSSIAN, _("Gaussian Blur..."));
			bl->Append(ID_FLT_BOX, _("Box Blur..."));
			bl->Append(ID_FLT_MOTION, _("Motion Blur..."));
			bl->Append(ID_FLT_RADIAL, _("Radial Blur..."));
			menu.AppendSubMenu(bl, _("Blur"))->Enable(has_doc);
			auto *sh = new EditorMenu;
			sh->Append(ID_FLT_USM, _("Unsharp Mask..."));
			sh->Append(ID_FLT_SHARPEN_MORE, _("Sharpen More"));
			menu.AppendSubMenu(sh, _("Sharpen"))->Enable(has_doc);
			auto *ns = new EditorMenu;
			ns->Append(ID_FLT_NOISE, _("Add Noise..."));
			ns->Append(ID_FLT_MEDIAN, _("Median..."));
			menu.AppendSubMenu(ns, _("Noise"))->Enable(has_doc);
			auto *px = new EditorMenu;
			px->Append(ID_FLT_MOSAIC, _("Mosaic..."));
			menu.AppendSubMenu(px, _("Pixelate"))->Enable(has_doc);
			auto *st = new EditorMenu;
			st->Append(ID_FLT_FIND_EDGES, _("Find Edges"));
			st->Append(ID_FLT_EMBOSS, _("Emboss..."));
			menu.AppendSubMenu(st, _("Stylize"))->Enable(has_doc);
			auto *ot = new EditorMenu;
			ot->Append(ID_FLT_HIGHPASS, _("High Pass..."));
			ot->Append(ID_FLT_OFFSET, _("Offset..."));
			ot->Append(ID_FLT_MAX, _("Maximum..."));
			ot->Append(ID_FLT_MIN, _("Minimum..."));
			menu.AppendSubMenu(ot, _("Other"))->Enable(has_doc);
			AppendFilterCommands(menu, has_doc ? Doc() : nullptr);
#ifdef __WXMSW__
			menu.AppendSeparator();
			AppendPhotoshopToolsMenu(menu, has_doc);
#endif
		}
		else if (idx == 7) { // View
			add(ID_VIEW_ZOOM_IN, _("Zoom In\tCtrl++"), has_doc);
			add(ID_VIEW_ZOOM_OUT, _("Zoom Out\tCtrl+-"), has_doc);
			add(ID_VIEW_FIT, _("Fit on Screen\tCtrl+0"), has_doc);
			add(ID_VIEW_100, _("100%\tCtrl+1"), has_doc);
			menu.AppendSeparator();
			auto *ri = menu.AppendCheckItem(ID_VIEW_RULERS, _("Rulers\tCtrl+R"));
			ri->Check(canvas_->GetShowRulers());
			auto *gi = menu.AppendCheckItem(ID_VIEW_GRID, _("Grid") + "\tCtrl+'");
			gi->Check(canvas_->GetShowGrid());
			AppendViewCommands(menu, *canvas_, has_doc ? Doc() : nullptr);
			menu.AppendSeparator();
			add(ID_VIEW_HOME, _("Home Screen"));
		}
		else if (idx == 8) { // Aegisub integration
#ifdef __WXMSW__
			if (!searching) {
				AppendPhotoshopMenu(menu, has_doc);
				AppendPhotoshopToolsMenu(menu, has_doc);
				menu.AppendSeparator();
			}
#endif
			if (!searching) AppendSourceMenu(menu);
			add(ID_WIN_PROPS, _("ASS Embed Settings"), has_doc);
			add(ID_FILE_LOAD_VIDEO_FRAME, _("New with Current Video Frame"), has_video_frame_);
			add(ID_LAYER_TOGGLE_REF, _("Toggle Video Frame Reference"), has_doc && has_video_frame_);
			menu.AppendSeparator();
			add(ID_FILE_SAVE_EMBED, _("Save & Embed into Subtitles\tCtrl+S"), has_doc);
			add(ID_FILE_EXPORT_PNG, _("Export as PNG..."), has_doc);
		}
		else if (idx == 9) { // Window
			add(ID_WIN_HISTORY, _("History"));
			add(ID_WIN_PROPS, wxGETTEXT_IN_CONTEXT("image_editor", "Properties"));
			add(ID_WIN_COLOR, _("Color") + "\tF6", has_doc);
			add(ID_WIN_SWATCHES, _("Swatches"), has_doc);
			add(ID_WIN_NAVIGATOR, _("Navigator"), has_doc);
			add(ID_WIN_HISTOGRAM, _("Histogram"), has_doc);
			add(ID_WIN_INFO, _("Info") + "\tF8", has_doc);
			add(ID_BRUSH_SETTINGS, _("Brush Settings") + "\tF5", has_doc);
			menu.AppendSeparator();
			add(ID_WIN_LAYERS, _("Layers") + "\tF7", has_doc);
			add(ID_WIN_CHANNELS, _("Channels"));
			add(ID_WIN_PATHS, _("Paths"));
			actions_.AppendActionCommands(menu, has_doc ? Doc() : nullptr);
		}
		else if (idx == 10) { // Help
			add(ID_HELP_SEARCH, _("Discover") + "\tCtrl+F", has_doc);
			add(ID_HELP_SHORTCUTS, _("Keyboard Shortcuts..."));
		}
	}

	void PopupMenuFor(int idx, wxPoint pos) {
		EditorMenu menu;
		BuildMenu(menu, idx);
		shortcuts_.Apply(menu);
		PopupMenu(&menu, menu_bar_panel_->GetPosition() + pos);
	}

	void SearchCommands() {
		wxDialog dialog(this, wxID_ANY, _("Discover"));
		dialog.SetBackgroundColour(kModalBg);
		dialog.SetFont(EditorFont(this, 12));
		ApplyDarkTitleBar(&dialog);
		auto *layout = new wxBoxSizer(wxVERTICAL);
		auto *query = new wxTextCtrl(&dialog, wxID_ANY, {}, wxDefaultPosition, FromDIP(wxSize(420, 28)),
			wxBORDER_NONE | wxTE_PROCESS_ENTER);
		query->SetBackgroundColour(kInputBg);
		query->SetForegroundColour(kTextPrimary);
		query->SetMargins(FromDIP(9), FromDIP(6));
		query->SetHint(_("Search tools and commands"));
		layout->Add(query, 0, wxEXPAND | wxALL, FromDIP(9));
		auto *results = new CommandList(&dialog);
		// Build the index only when requested. Reuse the actual menu state, labels and shortcuts.
		for (size_t i = 0; i < menu_names_.size(); ++i) {
			EditorMenu menu;
			BuildMenu(menu, static_cast<int>(i), true);
			shortcuts_.Apply(menu);
			results->AddMenu(menu, menu_names_[i].BeforeFirst('('));
		}
		for (auto const& slot : tool_slots_)
			for (auto tool : slot.tools) results->AddTool(tool, shortcuts_.ToolLabel(tool));
		layout->Add(results, 1, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(9));
		auto *empty = new wxStaticText(&dialog, wxID_ANY, _("No results"), wxDefaultPosition,
			FromDIP(wxSize(420, 305)), wxALIGN_CENTER_HORIZONTAL);
		empty->SetForegroundColour(kTextMuted);
		layout->Add(empty, 1, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(9));
		empty->Hide();
		results->Filter({});
		dialog.SetSizerAndFit(layout);
		dialog.CentreOnParent();
		query->Bind(wxEVT_TEXT, [query, results, empty, &dialog](wxCommandEvent&) {
			results->Filter(query->GetValue());
			results->Show(results->GetItemCount() > 0);
			empty->Show(!results->GetItemCount());
			dialog.Layout();
		});
		query->Bind(wxEVT_TEXT_ENTER, [results, &dialog](wxCommandEvent&) {
			if (results->GetSelection() != wxNOT_FOUND) dialog.EndModal(wxID_OK);
		});
		auto navigation = [results, &dialog](wxKeyEvent& ev) {
			int key = ev.GetKeyCode();
			if (key == WXK_ESCAPE) { dialog.EndModal(wxID_CANCEL); return; }
			if (key == WXK_RETURN || key == WXK_NUMPAD_ENTER) {
				if (results->GetSelection() != wxNOT_FOUND) dialog.EndModal(wxID_OK);
				return;
			}
			if ((key == WXK_UP || key == WXK_DOWN) && results->GetItemCount()) {
				int count = static_cast<int>(results->GetItemCount());
				results->SetSelection((results->GetSelection() + (key == WXK_UP ? count - 1 : 1)) % count);
				return;
			}
			ev.Skip();
		};
		dialog.Bind(wxEVT_CHAR_HOOK, navigation);
		query->Bind(wxEVT_KEY_DOWN, navigation);
		results->Bind(wxEVT_LEFT_UP, [results, &dialog](wxMouseEvent& ev) {
			int row = results->VirtualHitTest(ev.GetY());
			if (row != wxNOT_FOUND && row == results->GetSelection()) dialog.EndModal(wxID_OK);
		});
		query->SetFocus();
		if (dialog.ShowModal() != wxID_OK || results->GetSelection() == wxNOT_FOUND) return;
		auto const& result = results->Selected();
		if (result.tool) SelectTool(*result.tool);
		else RunCommand(result.command);
	}

	void RenameLayer(Document& doc) {
		auto *layer = doc.ActiveLayer();
		if (!layer) return;
		wxDialog dialog(this, wxID_ANY, _("Rename Layer"));
		dialog.SetFont(GetFont());
		dialog.SetBackgroundColour(kPanelBodyBg);
		dialog.SetForegroundColour(kTextPrimary);
		ApplyDarkTitleBar(&dialog);
		auto *layout = new wxBoxSizer(wxVERTICAL);
		auto *row = new wxBoxSizer(wxHORIZONTAL);
		auto *label = new wxStaticText(&dialog, wxID_ANY, _("Layer name:"));
		label->SetForegroundColour(kTextPrimary);
		row->Add(label, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));
		auto *name = new wxTextCtrl(&dialog, wxID_ANY, to_wx(layer->name), wxDefaultPosition,
			FromDIP(wxSize(214, 23)), wxBORDER_NONE);
		name->SetBackgroundColour(kInputBg);
		name->SetForegroundColour(kTextPrimary);
		name->SetMargins(FromDIP(5), FromDIP(3));
		row->Add(name, 1);
		layout->Add(row, 0, wxALL | wxEXPAND, FromDIP(14));
		auto *buttons = new wxBoxSizer(wxHORIZONTAL);
		auto *ok = new EditorButton(&dialog, wxID_OK, _("OK"), ButtonStyle::Primary, wxSize(66, 24));
		ok->SetDefault();
		buttons->Add(ok, 0, wxRIGHT, FromDIP(8));
		buttons->Add(new EditorButton(&dialog, wxID_CANCEL, _("Cancel"), ButtonStyle::Outline, wxSize(66, 24)));
		layout->Add(buttons, 0, wxALIGN_RIGHT | wxRIGHT | wxBOTTOM, FromDIP(14));
		dialog.SetSizerAndFit(layout);
		dialog.CenterOnParent();
		name->SetFocus();
		name->SelectAll();
		if (dialog.ShowModal() != wxID_OK || name->GetValue().empty()) return;
		layer->name = from_wx(name->GetValue());
		doc.PushHistory("Rename Layer");
		SyncAllPanels();
	}

	void RunCommand(int id) {
		wxCommandEvent event(wxEVT_MENU, id);
		OnMenuCommand(event);
	}

	void OnMenuCommand(wxCommandEvent& ev) {
		auto refresh_all = [this]() {
			if (canvas_) {
				canvas_->RebuildComposite();
				canvas_->RebuildSelectionOutline();
			}
			SyncAllPanels();
		};
		auto preview_cb = [this]() { if (canvas_) canvas_->RebuildComposite(); };

		Document *d = Doc();
		int id = ev.GetId();
		if (d && HandleViewCommand(id, this, *canvas_, *d, [this] { toolbar_panel_->Refresh(false); SyncAllPanels(); })) return;
		if (id >= ID_TRANSFORM_SCALE && id <= ID_TRANSFORM_PUPPET) {
			if (!d || (id == ID_TRANSFORM_CONTENT && (selected_layer_ids_.size() > 1 || (d->ActiveLayer() && d->ActiveLayer()->is_group)))) return;
			if (!canvas_->BeginFreeTransform()) return;
			if (id == ID_TRANSFORM_CONTENT) canvas_->ToggleContentAware();
			else if (id == ID_TRANSFORM_PUPPET) canvas_->TogglePuppet();
			else canvas_->SetTransformMode(static_cast<TransformMode>(int(TransformMode::Scale) + id - ID_TRANSFORM_SCALE));
			return;
		}
		bool transform_command = (id >= ID_EDIT_FREE_TRANSFORM && id <= ID_EDIT_ROT_180) ||
			id == ID_EDIT_UNDO || id == ID_EDIT_REDO || id == ID_FILE_EXIT;
		if (!transform_command && id != ID_HELP_SEARCH && (id < ID_VIEW_ZOOM_IN || id > ID_HELP_SHORTCUTS) && !FinishTransform()) return;
		if (d && d->ActiveLayer() && d->ActiveLayer()->lock_all && id >= ID_LAYER_MASK_REVEAL && id <= ID_LAYER_MASK_INVERT) return;
		if (actions_.HandleCommand(id, this, d, [this](int command) { RunCommand(command); }, refresh_all,
			[this](Document *doc) {
				batch_doc_ = doc;
				selected_layer_ids_.clear();
				canvas_->SetDocument(Doc());
				SyncAllPanels();
			})) return;
		if (id == ID_PHOTOSHOP_SESSION || id == ID_PHOTOSHOP_SOURCE_SESSION || IsPhotoshopTool(id)) {
			if (!d || showing_home_) return;
			if (canvas_->IsCropActive()) {
				canvas_->CommitCrop();
				if (canvas_->IsCropActive()) return;
			}
			if (canvas_->IsQuickMask()) canvas_->SetQuickMask(false);
			EditInPhotoshop(this, *d, id == ID_PHOTOSHOP_SOURCE_SESSION, [this, refresh_all] {
				selected_layer_ids_.clear();
				refresh_all();
				canvas_->FitToWindow();
			}, IsPhotoshopTool(id) ? id : 0);
			canvas_->SetFocus();
			return;
		}
		if (d && HandleLayerUtility(id, this, *d, selected_layer_ids_)) {
			refresh_all();
			return;
		}
		auto recording = actions_.Record(id, d);
		wxSize prior_size = d ? wxSize(d->width, d->height) : wxSize();
		auto finish_geometry = [&](bool applied) {
			if (!applied) {
				wxMessageBox(_("The image or a retained layer is too large."), _("Image Size"), wxOK | wxICON_WARNING, this);
				return;
			}
			refresh_all();
			if (prior_size != wxSize(d->width, d->height)) canvas_->FitToWindow();
		};
		if (d && selected_layer_ids_.size() > 1 && (id == ID_LAYER_DUP || id == ID_LAYER_MERGE_DOWN ||
			(id == ID_LAYER_VIA_COPY && !d->selection.active))) {
			if (HandleLayerCommand(id, this, *d, selected_layer_ids_)) refresh_all();
			return;
		}
		bool gradient_dialog = d && (id == ID_NEW_ADJUSTMENT_LAYER + int(AdjustmentKind::Gradient) ||
			(id == ID_EDIT_ADJUSTMENT_LAYER && d->ActiveLayer() && d->ActiveLayer()->adjustment.kind == AdjustmentKind::Gradient));
		if (gradient_dialog) {
			opts_.editing_gradient_fill = true;
			RebuildOptionsBar();
			canvas_->Refresh(false);
			BOOST_SCOPE_EXIT_ALL(&) {
				opts_.editing_gradient_fill = false;
				QueueOptionsRefresh();
			};
			HandleAdjustmentCommand(id, this, *d, *canvas_, refresh_all, preview_cb);
			return;
		}
		if (d && (HandleAdjustmentCommand(id, this, *d, *canvas_, refresh_all, preview_cb) ||
			HandleTypeCommand(id, this, *d, refresh_all) || HandleSelectionCommand(id, this, *d, refresh_all, opts_.fg) ||
			HandleFilterCommand(id, this, *d, refresh_all))) return;
		bool panel_command = (id >= ID_WIN_HISTORY && id <= ID_WIN_PATHS) || (id >= ID_WIN_NAVIGATOR && id <= ID_WIN_SWATCHES);
		if (panel_command && !right_dock_->IsShown())
			ToggleDock();
		switch (ev.GetId()) {
		case ID_FILE_NEW: CreateNewDocInteractive(); break;
		case ID_FILE_OPEN: OpenFileDialogInteractive(false); break;
		case ID_FILE_PLACE: OpenFileDialogInteractive(true); break;
		case ID_FILE_PASTE_NEW: PasteFromClipboard(true); break;
		case ID_FILE_LOAD_VIDEO_FRAME: CreateFromVideoFrame(); break;
		case ID_FILE_SAVE_EMBED: SaveAndEmbed(); break;
		case ID_FILE_OPEN_PSD_COMPOSITE: OpenFileDialogInteractive(false, true); break;
		case ID_FILE_SAVE_PROJECT: if (d) SaveLayeredFile(this, *d, false); break;
		case ID_FILE_SAVE_PSD: if (d) SaveLayeredFile(this, *d, true); break;
		case ID_FILE_SEND_PHOTOSHOP: if (d) SaveLayeredFile(this, *d, true, true); break;
		case ID_FILE_EDIT_PHOTOSHOP_SOURCE: case ID_FILE_EXPORT_PHOTOSHOP_SOURCE:
			if (d) SavePhotoshopSource(this, *d, id == ID_FILE_EDIT_PHOTOSHOP_SOURCE);
			break;
		case ID_FILE_REMOVE_PHOTOSHOP_SOURCE:
			if (d && d->photoshop_source) {
				d->photoshop_source.reset();
				d->PushHistory("Remove Embedded Photoshop Source");
				SyncAllPanels();
			}
			break;
		case ID_FILE_PHOTOSHOP_WITH_SOURCE:
		case ID_FILE_GET_PHOTOSHOP: case ID_FILE_PLACE_PHOTOSHOP:
		case ID_FILE_UPDATE_PHOTOSHOP: case ID_FILE_PHOTOSHOP_LAYERS: FromPhotoshop(id); break;
		case ID_FILE_EXPORT_PNG: case ID_FILE_EXPORT_AS: if (d) ExportImage(this, *d, id == ID_FILE_EXPORT_PNG); break;
		case ID_FILE_EXPORT_LAYERS: if (d) ExportLayers(this, *d, selected_layer_ids_); break;
		case ID_FILE_DUPLICATE:
			if (d) {
				auto copy = *d;
				copy.name = from_wx(wxString::Format(_("%s copy"), to_wx(d->name)));
				copy.source_path.clear();
				copy.history.clear();
				copy.history_index = copy.history_brush_index = -1;
				copy.PushHistory("Duplicate Image");
				OpenDocumentTab(std::move(copy));
			}
			break;
		case ID_FILE_CLOSE_ALL:
			if (wxMessageBox(_("Close all open images and discard unsaved edits?"), _("Close All"), wxYES_NO | wxNO_DEFAULT, this) == wxYES) {
				canvas_->SetDocument(nullptr);
				docs_.clear();
				has_original_tab_ = false;
				ActivateDoc(-1);
			}
			break;
		case ID_FILE_CLOSE_DOC: CloseDoc(active_doc_); break;
		case ID_FILE_EXIT: EndModal(wxID_CANCEL); break;

		case ID_EDIT_UNDO:
			if (canvas_->IsFreeTransformActive()) {
				if (canvas_->CanStepTransform(-1)) canvas_->StepTransform(-1);
				else canvas_->CancelFreeTransform();
			}
			else if (canvas_->IsCropActive()) {
				if (canvas_->CanStepCrop(-1)) canvas_->StepCrop(-1);
				else canvas_->CancelCrop();
			}
			else if (d && d->Undo()) refresh_all();
			break;
		case ID_EDIT_REDO:
			if (canvas_->IsFreeTransformActive()) canvas_->StepTransform(1);
			else if (canvas_->IsCropActive()) canvas_->StepCrop(1);
			else if (d && d->Redo()) refresh_all();
			break;
		case ID_EDIT_FADE:
			if (d && CanFade(*d) && ShowFade(this, *d, preview_cb)) SyncAllPanels();
			break;
		case ID_EDIT_CUT:
		case ID_EDIT_COPY:
		case ID_EDIT_COPY_MERGED:
			if (d) {
				bool cut = ev.GetId() == ID_EDIT_CUT;
				auto buffer = cut ? d->CutSelection() : d->CopySelection(ev.GetId() == ID_EDIT_COPY_MERGED);
				if (!buffer.IsOk()) break;
				internal_clip_ = std::move(buffer);
				WriteClipboardImage(internal_clip_.rgba, internal_clip_.width, internal_clip_.height);
				if (cut) refresh_all();
			}
			break;
		case ID_EDIT_PASTE: PasteFromClipboard(false); break;
		case ID_PASTE_IN_PLACE: PasteFromClipboard(false, true); break;
		case ID_TRANSFORM_COPY: if (d) canvas_->BeginFreeTransform(true); break;
		case ID_TRANSFORM_AGAIN: case ID_TRANSFORM_AGAIN_COPY:
			if (d) canvas_->RepeatTransform(id == ID_TRANSFORM_AGAIN_COPY);
			break;
		case ID_EDIT_CLEAR: if (d) { d->ClearSelection(); refresh_all(); } break;
		case ID_EDIT_FILL:
			if (d && CanFill(*d) && ShowFillDialog(this, *d, opts_.fg, opts_.bg, preview_cb)) refresh_all();
			break;
		case ID_EDIT_DEFINE_PATTERN:
			if (d) DefinePattern(this, *d);
			break;
		case ID_EDIT_CONTENT_FILL:
			if (d && d->selection.active && ContentAwareFill(this, *d, d->selection)) refresh_all();
			break;
		case ID_EDIT_FREE_TRANSFORM: if (d && canvas_) canvas_->BeginFreeTransform(); break;
		case ID_EDIT_FLIP_H: case ID_EDIT_FLIP_V:
		case ID_EDIT_ROT_90CW: case ID_EDIT_ROT_90CCW: case ID_EDIT_ROT_180: {
			bool interactive = canvas_->IsFreeTransformActive();
			if (!d || !canvas_->BeginFreeTransform()) break;
			if (id == ID_EDIT_FLIP_H || id == ID_EDIT_FLIP_V) canvas_->FlipTransform(id == ID_EDIT_FLIP_H);
			else if (id == ID_EDIT_ROT_180)
				canvas_->SetTransformField(TransformField::Angle, canvas_->GetFreeTransform().angle_deg + 180);
			else canvas_->RotateTransform90(id == ID_EDIT_ROT_90CW);
			if (!interactive) FinishTransform();
			break;
		}

		case ID_IMG_BRIGHTNESS: if (d && ShowBrightnessContrastDialog(this, *d, preview_cb)) SyncAllPanels(); break;
		case ID_IMG_LEVELS: if (d && ShowLevelsDialog(this, *d, preview_cb)) SyncAllPanels(); break;
		case ID_IMG_CURVES: if (d && ShowCurvesDialog(this, *d, preview_cb)) SyncAllPanels(); break;
		case ID_IMG_EXPOSURE: if (d && ShowExposureDialog(this, *d, preview_cb)) SyncAllPanels(); break;
		case ID_IMG_HUESAT: if (d && ShowHueSaturationDialog(this, *d, preview_cb)) SyncAllPanels(); break;
		case ID_IMG_COLORBAL: if (d && ShowColorBalanceDialog(this, *d, preview_cb)) SyncAllPanels(); break;
		case ID_IMG_BW: if (d && ShowBlackWhiteDialog(this, *d, preview_cb)) SyncAllPanels(); break;
		case ID_IMG_INVERT: if (d) { d->AdjustInvert(); refresh_all(); } break;
		case ID_IMG_THRESHOLD: if (d && ShowThresholdDialog(this, *d, preview_cb)) SyncAllPanels(); break;
		case ID_IMG_POSTERIZE: if (d && ShowPosterizeDialog(this, *d, preview_cb)) SyncAllPanels(); break;
		case ID_IMG_DESATURATE: if (d) { d->AdjustDesaturate(); refresh_all(); } break;
		case ID_IMG_AUTO_TONE: if (d) { d->AutoTone(); refresh_all(); } break;
		case ID_IMG_AUTO_CONTRAST: if (d) { d->AutoContrast(); refresh_all(); } break;
		case ID_IMG_AUTO_COLOR: if (d) { d->AutoColor(); refresh_all(); } break;
		case ID_IMG_SIZE:
			if (d && ShowImageSizeDialog(this, *d, canvas_->DisplayImage(), {script_w_, script_h_}))
				finish_geometry(true);
			break;
		case ID_IMG_CANVAS_SIZE:
			if (d && ShowCanvasSizeDialog(this, *d, canvas_->DisplayImage(), {script_w_, script_h_}, opts_.fg, opts_.bg))
				finish_geometry(true);
			break;
		case ID_IMG_ROT_ARBITRARY:
			if (d && ShowCanvasRotationDialog(this, *d, canvas_->DisplayImage())) finish_geometry(true);
			break;
		case ID_IMG_ROT_90CW: if (d) finish_geometry(d->RotateCanvas90CW()); break;
		case ID_IMG_ROT_90CCW: if (d) finish_geometry(d->RotateCanvas90CCW()); break;
		case ID_IMG_ROT_180: if (d) finish_geometry(d->RotateCanvas180()); break;
		case ID_IMG_FLIP_H: if (d) finish_geometry(d->FlipCanvasHorizontal()); break;
		case ID_IMG_FLIP_V: if (d) finish_geometry(d->FlipCanvasVertical()); break;
		case ID_IMG_CROP_SEL:
			if (d && d->selection.active) finish_geometry(d->Crop(d->selection.Bounds()));
			break;
		case ID_IMG_TRIM: if (d) finish_geometry(d->TrimTransparent()); break;
		case ID_IMG_TRIM_OPTIONS: if (d && ShowTrimDialog(this, *d)) finish_geometry(true); break;
		case ID_IMG_REVEAL_ALL: if (d) finish_geometry(d->RevealAll()); break;

		case ID_LAYER_NEW_DIALOG:
		case ID_LAYER_FRONT: case ID_LAYER_BACK:
		case ID_LAYER_MOVE_UP: case ID_LAYER_MOVE_DOWN:
			if (d && HandleLayerCommand(id, this, *d, selected_layer_ids_)) refresh_all();
			break;
		case ID_LAYER_NEW:
			if (d) {
				d->AddEmptyLayer(from_wx(wxString::Format(_("Layer %d"), d->next_layer_id)));
				refresh_all();
			}
			break;
		case ID_LAYER_NEW_GROUP:
		case ID_LAYER_GROUP:
			if (d && d->ActiveLayer()) {
				std::vector<int> members;
				if (ev.GetId() == ID_LAYER_GROUP) {
					members = selected_layer_ids_;
					if (members.empty()) members.push_back(d->ActiveLayer()->id);
				}
				int number = 1 + static_cast<int>(std::count_if(d->layers.begin(), d->layers.end(),
					[](Layer const& l) { return l.is_group; }));
				if (d->AddGroup(from_wx(wxString::Format(_("Group %d"), number)), members) >= 0) refresh_all();
			}
			break;
		case ID_LAYER_UNGROUP: if (d && d->UngroupLayer(d->active_layer)) refresh_all(); break;
		case ID_LAYER_DUP: case ID_LAYER_VIA_COPY: case ID_LAYER_VIA_CUT:
			if (d && d->ActiveLayer()) {
				bool duplicate = id == ID_LAYER_DUP;
				bool selected = d->selection.active && !d->ActiveLayer()->is_group && !duplicate;
				auto name = selected ? wxString::Format(_("Layer %d"), d->next_layer_id)
					: wxString::Format(_("%s copy"), to_wx(d->ActiveLayer()->name));
				int index = duplicate ? d->DuplicateActiveLayer(from_wx(name))
					: d->LayerViaCopy(id == ID_LAYER_VIA_CUT, from_wx(name));
				if (index >= 0) refresh_all();
			}
			break;
		case ID_LAYER_DELETE:
			if (d && d->ActiveLayer() && !d->ActiveLayer()->lock_all && d->DeleteLayer(d->active_layer)) refresh_all();
			break;
		case ID_LAYER_RENAME: if (d) RenameLayer(*d); break;
		case ID_STAMP_VISIBLE:
			if (d) {
				d->AddImageLayer(from_wx(_("Stamp Visible")), d->width, d->height, d->Composite(false, false));
				refresh_all();
			}
			break;
		case ID_STYLE_COPY: case ID_STYLE_PASTE: case ID_STYLE_CLEAR: case ID_STYLE_TOGGLE: {
			auto *layer = d ? d->ActiveLayer() : nullptr;
			if (!layer || layer->is_group || layer->is_reference || layer->IsAdjustment()) break;
			if (id == ID_STYLE_COPY) { copied_style_ = layer->effects; break; }
			if (layer->lock_all) break;
			if (id == ID_STYLE_CLEAR) layer->effects = {};
			else if (id == ID_STYLE_TOGGLE) layer->effects.enabled = !layer->effects.enabled;
			else if (copied_style_) layer->effects = *copied_style_;
			d->PushHistory("Layer Style");
			refresh_all();
			break;
		}
		case ID_LAYER_STYLE:
			if (d && d->ActiveLayer() && !d->ActiveLayer()->IsAdjustment() && !d->ActiveLayer()->lock_all && !d->ActiveLayer()->is_group && !d->ActiveLayer()->is_reference &&
				ShowLayerStylesDialog(this, *d, preview_cb)) SyncAllPanels();
			break;
		case ID_LAYER_MASK_REVEAL: case ID_LAYER_MASK_HIDE:
			if (d && d->ActiveLayer() && !d->ActiveLayer()->has_mask && !d->ActiveLayer()->lock_all) {
				d->AddLayerMask(d->active_layer, id == ID_LAYER_MASK_REVEAL);
				refresh_all();
			}
			break;
		case ID_LAYER_MASK_TOGGLE:
			if (d && d->ActiveLayer()) ToggleLayerMask(*d, *d->ActiveLayer());
			break;
		case ID_LAYER_MASK_INVERT: if (d) { d->InvertLayerMask(d->active_layer); refresh_all(); } break;
		case ID_LAYER_MASK_APPLY: if (d) { d->DeleteLayerMask(d->active_layer, true); refresh_all(); } break;
		case ID_LAYER_MASK_DELETE: if (d) { d->DeleteLayerMask(d->active_layer, false); refresh_all(); } break;
		case ID_LAYER_MERGE_DOWN: if (d && d->MergeDown(d->active_layer)) refresh_all(); break;
		case ID_LAYER_MERGE_VISIBLE: if (d) { d->MergeVisible(); refresh_all(); } break;
		case ID_LAYER_FLATTEN: if (d) { d->FlattenImage(); refresh_all(); } break;
		case ID_LAYER_TOGGLE_REF:
			if (d && has_video_frame_) {
				int ridx = d->FindReferenceLayer();
				if (ridx >= 0) d->layers[static_cast<size_t>(ridx)].visible = !d->layers[static_cast<size_t>(ridx)].visible;
				else d->SetReferenceLayer(video_frame_img_.GetWidth(), video_frame_img_.GetHeight(),
					WxImageToRGBA(video_frame_img_), from_wx(_("Video Frame (Reference)")), true);
				refresh_all();
			}
			break;

		case ID_TYPE_HORIZ: SelectTool(ToolId::TypeHorizontal); break;
		case ID_TYPE_VERT: SelectTool(ToolId::TypeVertical); break;

		case ID_SEL_ALL: if (d) { d->SelectAll(); refresh_all(); } break;
		case ID_SEL_DESELECT: if (d) { d->Deselect(); refresh_all(); } break;
		case ID_SEL_RESELECT: if (d) { d->Reselect(); refresh_all(); } break;
		case ID_SEL_INVERSE: if (d) { d->InverseSelection(); refresh_all(); } break;
		case ID_SEL_SUBJECT: if (d) canvas_->SelectSubject(); break;
		case ID_MAKE_WORK_PATH:
			if (d && d->selection.active) {
				MakeWorkPathFromSelection(this, *d);
				SyncAllPanels();
				canvas_->Refresh(false);
			}
			break;
		case ID_SEL_FEATHER:
			if (d) {
				if (auto r = ShowPixelAmountDialog(this, _("Feather Selection"), _("Feather Radius (px):"), 5, 1, 100)) {
					d->FeatherSelection(*r); refresh_all();
				}
			}
			break;
		case ID_SEL_EXPAND:
			if (d) {
				if (auto r = ShowPixelAmountDialog(this, _("Expand Selection"), _("Expand By (px):"), 4, 1, 100)) {
					d->ExpandSelection(*r); refresh_all();
				}
			}
			break;
		case ID_SEL_CONTRACT:
			if (d) {
				if (auto r = ShowPixelAmountDialog(this, _("Contract Selection"), _("Contract By (px):"), 4, 1, 100)) {
					d->ContractSelection(*r); refresh_all();
				}
			}
			break;

		case ID_FLT_GAUSSIAN: if (d && ShowGaussianBlurDialog(this, *d, preview_cb)) SyncAllPanels(); break;
		case ID_FLT_BOX: if (d && ShowBoxBlurDialog(this, *d, preview_cb)) SyncAllPanels(); break;
		case ID_FLT_MOTION: if (d && ShowMotionBlurDialog(this, *d, preview_cb)) SyncAllPanels(); break;
		case ID_FLT_RADIAL: if (d && ShowRadialBlurDialog(this, *d, preview_cb)) SyncAllPanels(); break;
		case ID_FLT_USM: if (d && ShowUnsharpMaskDialog(this, *d, preview_cb)) SyncAllPanels(); break;
		case ID_FLT_SHARPEN_MORE: if (d) { ApplyQuickFilter(*d, true); refresh_all(); } break;
		case ID_FLT_NOISE: if (d && ShowAddNoiseDialog(this, *d, preview_cb)) SyncAllPanels(); break;
		case ID_FLT_MEDIAN: if (d && ShowMedianDialog(this, *d, preview_cb)) SyncAllPanels(); break;
		case ID_FLT_MOSAIC: if (d && ShowMosaicDialog(this, *d, preview_cb)) SyncAllPanels(); break;
		case ID_FLT_FIND_EDGES: if (d) { ApplyQuickFilter(*d, false); refresh_all(); } break;
		case ID_FLT_EMBOSS: if (d && ShowEmbossDialog(this, *d, preview_cb)) SyncAllPanels(); break;
		case ID_FLT_HIGHPASS: if (d && ShowHighPassDialog(this, *d, preview_cb)) SyncAllPanels(); break;
		case ID_FLT_OFFSET: if (d && ShowOffsetDialog(this, *d, preview_cb)) SyncAllPanels(); break;
		case ID_FLT_MAX: if (d && ShowMinMaxDialog(this, *d, true, preview_cb)) SyncAllPanels(); break;
		case ID_FLT_MIN: if (d && ShowMinMaxDialog(this, *d, false, preview_cb)) SyncAllPanels(); break;

		case ID_VIEW_ZOOM_IN: if (canvas_) canvas_->SetZoom(canvas_->GetZoom() * 1.25); break;
		case ID_VIEW_ZOOM_OUT: if (canvas_) canvas_->SetZoom(canvas_->GetZoom() * 0.8); break;
		case ID_VIEW_FIT: if (canvas_) canvas_->FitToWindow(); break;
		case ID_VIEW_100: if (canvas_) canvas_->Zoom100(); break;
		case ID_VIEW_RULERS: if (canvas_) canvas_->SetShowRulers(!canvas_->GetShowRulers()); break;
		case ID_VIEW_GRID: if (canvas_) canvas_->SetShowGrid(!canvas_->GetShowGrid()); break;
		case ID_VIEW_HOME: SwitchToHome(!showing_home_ || !Doc()); break;

		case ID_BRUSH_SETTINGS:
			if (d && ShowBrushSettings(this, opts_.brush, to_wx(request_.user_dir))) {
				RebuildOptionsBar();
				canvas_->Refresh(false);
			}
			canvas_->SetFocus();
			break;
		case ID_WIN_HISTORY: top_right_tab_ = 0; UpdateRightTabs(); break;
		case ID_WIN_PROPS: top_right_tab_ = 1; UpdateRightTabs(); break;
		case ID_WIN_COLOR: top_right_tab_ = 2; UpdateRightTabs(); break;
		case ID_WIN_NAVIGATOR: case ID_WIN_HISTOGRAM: case ID_WIN_INFO: case ID_WIN_SWATCHES:
			top_right_tab_ = 3 + id - ID_WIN_NAVIGATOR;
			UpdateRightTabs();
			break;
		case ID_WIN_LAYERS: bot_right_tab_ = 0; UpdateRightTabs(); break;
		case ID_WIN_CHANNELS: bot_right_tab_ = 1; UpdateRightTabs(); break;
		case ID_WIN_PATHS: bot_right_tab_ = 2; UpdateRightTabs(); break;

		case ID_HELP_SEARCH: if (d && !showing_home_) SearchCommands(); break;
		case ID_HELP_SHORTCUTS: EditShortcuts(); break;
		}
	}

	// ========================================================================
	// Build Top Menu Bar
	// ========================================================================
	wxPanel *BuildMenuBar() {
		auto *bar = new wxPanel(this, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(-1, 26)));
		bar->SetBackgroundColour(kMenuBarBg);
		auto *row = new wxBoxSizer(wxHORIZONTAL);
		auto *badge = new wxPanel(bar, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(28, 24)));
		badge->SetBackgroundStyle(wxBG_STYLE_PAINT);
		badge->Bind(wxEVT_PAINT, [badge](wxPaintEvent&) {
			wxAutoBufferedPaintDC dc(badge);
			ClearPanel(dc, kMenuBarBg);
			DrawBadge(dc, wxRect(badge->FromDIP(wxPoint(7, 5)), badge->FromDIP(wxSize(14, 14))));
		});
		row->Add(badge, 0, wxALIGN_CENTER_VERTICAL);
		menu_names_ = {_("File(F)"), _("Edit(E)"), _("Image(I)"), _("Layer(L)"), _("Type(T)"),
			_("Select(S)"), _("Filter(T)"), _("View(V)"), _("Plugins"), _("Window(W)"), _("Help(H)")};
		for (int i = 0; i < static_cast<int>(menu_names_.size()); ++i) {
			auto *button = new EditorButton(bar, wxID_ANY, menu_names_[i], ButtonStyle::Flat);
			button->SetMinSize(wxSize(button->GetTextExtent(menu_names_[i]).x + FromDIP(10), FromDIP(26)));
			menu_buttons_.push_back(button);
			auto open = [this, i](wxEvent&) {
				TrackEditorMenu(this, menu_buttons_, i, [this](int index, wxPoint screen) {
					PopupMenuFor(index, menu_bar_panel_->ScreenToClient(screen));
				});
			};
#ifdef __WXMSW__
			button->Bind(wxEVT_LEFT_DOWN, open);
			button->Bind(wxEVT_LEFT_DCLICK, open);
#endif
			button->Bind(wxEVT_BUTTON, open);
			row->Add(button, 0, wxALIGN_CENTER_VERTICAL);
		}
		auto *caption = new wxPanel(bar);
		caption->SetBackgroundColour(kMenuBarBg);
		row->Add(caption, 1, wxEXPAND);
#ifdef __WXMSW__
		caption->Bind(wxEVT_LEFT_DOWN, [this](wxMouseEvent&) {
			::SendMessageW(static_cast<HWND>(GetHandle()), WM_NCLBUTTONDOWN, HTCAPTION, GetMessagePos());
		});
		caption->Bind(wxEVT_LEFT_DCLICK, [this](wxMouseEvent&) { Maximize(!IsMaximized()); });
		auto window_button = [&](char const *path, wxString const& tip, ButtonStyle style = ButtonStyle::Flat) {
			auto *button = IconButton(bar, MakeSvgIcon(path, FromDIP(16)), tip, wxSize(44, 26), style);
			row->Add(button, 0, wxALIGN_CENTER_VERTICAL);
			return button;
		};
		auto *minimize = window_button(R"(<path d="M4 12h16" stroke="#cccccc" stroke-width="1.5"/>)", _("Minimize"));
		minimize->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { Iconize(); });
		auto *maximize = window_button(R"(<rect x="5" y="5" width="14" height="14" fill="none" stroke="#cccccc" stroke-width="1.4"/>)", _("Maximize"));
		maximize->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { Maximize(!IsMaximized()); });
		Bind(wxEVT_SIZE, [this, maximize, maximized = false](wxSizeEvent& e) mutable {
			e.Skip();
			if (IsIconized() || IsMaximized() == maximized) return;
			maximized = IsMaximized();
			maximize->SetToolTip(maximized ? _("Restore") : _("Maximize"));
			maximize->SetBitmap(MakeSvgIcon(maximized
				? R"(<path d="M5 8h11v11H5zM8 8V5h11v11h-3" fill="none" stroke="#cccccc" stroke-width="1.4"/>)"
				: R"(<rect x="5" y="5" width="14" height="14" fill="none" stroke="#cccccc" stroke-width="1.4"/>)", FromDIP(16)));
		});
		auto *close = window_button(R"(<path d="M5 5l14 14M5 19 19 5" stroke="#cccccc" stroke-width="1.6"/>)", _("Close"), ButtonStyle::Close);
		close->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { Close(); });
#endif
		bar->SetSizer(row);
		return bar;
	}

	wxPanel *BuildHomeScreen() {
		auto *home = new wxPanel(this);
		home->SetBackgroundColour(kHomeBg);
		auto *root = new wxBoxSizer(wxVERTICAL);
		auto *header = new wxPanel(home, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(-1, 50)));
		header->SetBackgroundColour(kHomeHeaderBg);
		auto *tools = new wxBoxSizer(wxHORIZONTAL);
		auto *logo = new wxPanel(header, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(30, 30)));
		logo->SetBackgroundStyle(wxBG_STYLE_PAINT);
		logo->Bind(wxEVT_PAINT, [logo](wxPaintEvent&) {
			wxAutoBufferedPaintDC dc(logo);
			ClearPanel(dc, kHomeHeaderBg);
			DrawBadge(dc, wxRect(logo->GetClientSize()));
		});
		tools->Add(logo, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(16));
		home_back_btn_ = new EditorButton(header, wxID_ANY, _("Back to Editor"), ButtonStyle::Flat);
		home_back_btn_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { SwitchToHome(false); });
		tools->Add(home_back_btn_, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(14));
		tools->AddStretchSpacer();
		auto *search = new wxTextCtrl(header, wxID_ANY, {}, wxDefaultPosition, FromDIP(wxSize(180, 21)), wxBORDER_NONE);
		search->SetBackgroundColour(kModalBg);
		search->SetForegroundColour(kTextPrimary);
		search->SetHint(wxGETTEXT_IN_CONTEXT("image_editor", "Recent"));
		search->Hide();
		tools->Add(search, 0, wxALIGN_CENTER_VERTICAL);
		auto header_tool = [&](wxBitmap icon, wxString const& tip) {
			auto *button = IconButton(header, icon, tip, wxSize(35, 34));
			tools->Add(button, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(13));
			return button;
		};
		auto *find = header_tool(MakeToolIcon(ToolId::Zoom, FromDIP(22)), _("Search Recent Files"));
		find->Bind(wxEVT_BUTTON, [search, header](wxCommandEvent&) {
			search->Show(!search->IsShown());
			if (search->IsShown()) search->SetFocus();
			else search->Clear();
			header->Layout();
		});
		auto *paste = header_tool(MakeSvgIcon(R"(<path d="M8 5H4v17h16V5h-4M9 3h6v4H9zM8 12h8m-8 4h6" fill="none" stroke="#ccc" stroke-width="1.8"/>)", FromDIP(21)), _("Paste from Clipboard") + " (Ctrl+V)");
		paste->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { PasteFromClipboard(true); });
		if (has_video_frame_) {
			auto *video = header_tool(MakeThumb(video_frame_img_, FromDIP(32), FromDIP(32)), _("Use Current Video Frame"));
			video->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { CreateFromVideoFrame(); });
		}
		header->SetSizer(tools);
		root->Add(header, 0, wxEXPAND);

		auto *body = new wxBoxSizer(wxHORIZONTAL);
		auto *sidebar = new wxPanel(home, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(188, -1)));
		sidebar->SetBackgroundColour(kHomeBg);
		auto *actions = new wxBoxSizer(wxVERTICAL);
		actions->AddSpacer(FromDIP(26));
		auto *create = new EditorButton(sidebar, wxID_ANY, wxGETTEXT_IN_CONTEXT("image_editor", "New File"), ButtonStyle::Primary, wxSize(66, 26));
		create->SetFont(GetFont().Bold());
		create->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { CreateNewDocInteractive(); });
		actions->Add(create, 0, wxLEFT, FromDIP(16));
		auto *open = new EditorButton(sidebar, wxID_ANY, _("Open"), ButtonStyle::Flat, wxSize(66, 32));
		open->SetFont(GetFont().Bold());
		open->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { OpenFileDialogInteractive(false); });
		actions->Add(open, 0, wxLEFT, FromDIP(16));
#ifdef __WXMSW__
		auto *capture = new EditorButton(sidebar, wxID_ANY, _("Open from Photoshop"), ButtonStyle::Flat, wxSize(165, 29));
		capture->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { FromPhotoshop(ID_FILE_GET_PHOTOSHOP); });
		actions->Add(capture, 0, wxLEFT, FromDIP(10));
#endif
		auto *line = new wxPanel(sidebar, wxID_ANY, wxDefaultPosition, wxSize(-1, 1));
		line->SetBackgroundColour(kPanelBorder);
		actions->Add(line, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, FromDIP(10));
		actions->AddSpacer(FromDIP(12));
		auto nav = [&](wxBitmap const& icon, wxString const& text, bool active) {
			auto *row = new wxBoxSizer(wxHORIZONTAL);
			auto *bar = new wxPanel(sidebar, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(3, 18)));
			bar->SetBackgroundColour(active ? kTextPrimary : kHomeBg);
			row->Add(bar, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(16));
			auto *button = IconButton(sidebar, icon, text, wxSize(28, 28));
			row->Add(button, 0, wxALIGN_CENTER_VERTICAL);
			auto *label = new EditorButton(sidebar, wxID_ANY, text, ButtonStyle::Flat);
			label->SetFont(active ? GetFont().Bold() : GetFont());
			label->SetForegroundColour(active ? kTextPrimary : kTextMuted);
			row->Add(label, 0, wxALIGN_CENTER_VERTICAL);
			for (auto *item : {label, button}) {
				item->Bind(wxEVT_BUTTON, [this, active, search, header](wxCommandEvent&) {
					if (active) { search->Clear(); search->Hide(); header->Layout(); }
					else { wxCommandEvent help(wxEVT_MENU, ID_HELP_SHORTCUTS); OnMenuCommand(help); }
				});
			}
			actions->Add(row, 0, wxEXPAND);
		};
		nav(MakeHomeIcon(FromDIP(17)), _("Home Screen"), true);
		nav(MakeSvgIcon(R"(<path d="M9 17c0-4-3-4-3-8a6 6 0 1 1 12 0c0 4-3 4-3 8zM10 20h4m-3 2h2M1 9h2m18 0h2M3 2l2 2m14 0 2-2" fill="none" stroke="#bcbcbc" stroke-width="1.6"/>)", FromDIP(17)), _("Learn"), false);
		sidebar->SetSizer(actions);
		body->Add(sidebar, 0, wxEXPAND);

		home_cards_panel_ = new wxPanel(home);
		home_cards_panel_->SetBackgroundStyle(wxBG_STYLE_PAINT);
		home_cards_panel_->SetToolTip(_("Drag & drop an image file here, click to browse, or press Ctrl+V to paste"));
		home_cards_panel_->SetDropTarget(new WindowDropTarget([this](auto const& files) { OnFilesDropped(files); }));
		struct HomeCard { wxRect rect, remove; std::optional<RecentKind> kind; wxString path; };
		auto cards = std::make_shared<std::vector<HomeCard>>();
		auto list_view = std::make_shared<bool>(false);
		auto scroll = std::make_shared<int>(0);
		search->Bind(wxEVT_TEXT, [this, scroll](wxCommandEvent&) {
			*scroll = 0;
			home_cards_panel_->Refresh(false);
		});
		home_cards_panel_->Bind(wxEVT_SIZE, [this, cards](wxSizeEvent& event) {
			// Every card is recentered when the column count or client width changes.
			cards->clear();
			hovered_card_ = {};
			home_cards_panel_->Refresh(false);
			event.Skip();
		});
		auto open_card = [this, list_view, scroll](HomeCard const& card) {
			if (!card.kind) {
				*list_view = !*list_view;
				*scroll = 0;
				home_cards_panel_->Refresh(false);
				return;
			}
			switch (*card.kind) {
			case RecentKind::File: OpenFilePath(card.path, false); break;
			case RecentKind::Clipboard: PasteFromClipboard(true); break;
			case RecentKind::Video: CreateFromVideoFrame(); break;
			case RecentKind::Canvas: {
				auto title = from_wx(wxString::Format(_("Untitled-%d"), untitled_counter_++));
				OpenDocumentTab(Document::CreateBlank(title, script_w_, script_h_, 72, std::nullopt, from_wx(_("Layer 1"))));
				break;
			}
			}
		};
		auto remove_card = [this](HomeCard const& card) {
			if (!card.kind) return;
			recent_.Remove(*card.kind, card.path);
			hovered_card_ = {};
			home_cards_panel_->Refresh(false);
		};
		home_cards_panel_->Bind(wxEVT_PAINT, [this, search, cards, list_view, scroll](wxPaintEvent&) {
			wxAutoBufferedPaintDC dc(home_cards_panel_);
			ClearPanel(dc, kHomeBg);
			cards->clear();
			auto size = home_cards_panel_->GetClientSize();
			if (size.x <= FromDIP(56) || size.y <= 0) return;
			int width = std::min(FromDIP(1112), size.x - FromDIP(56));
			int left = (size.x - width) / 2;
			dc.SetTextForeground(kTextMuted);
			dc.SetFont(EditorFont(this, 20));
			dc.DrawLabel(_("Welcome to Photoshop"), wxRect(0, FromDIP(41), size.x, FromDIP(36)), wxALIGN_CENTER);
			dc.SetFont(EditorFont(this, 14).Bold());
			dc.SetTextForeground(kTextPrimary);
			dc.DrawText(wxGETTEXT_IN_CONTEXT("image_editor", "Recent"), left, FromDIP(95));
			wxRect toggle(left + width - FromDIP(25), FromDIP(89), FromDIP(26), FromDIP(25));
			cards->push_back({toggle, {}, {}, {}});
			for (int i = 0; i < 3; ++i) {
				dc.SetBrush(wxBrush(kTextMuted));
				for (int col = 0; col < 3; ++col) {
					int len = !*list_view && col == 1 ? 10 : 3;
					dc.DrawRectangle(toggle.x + FromDIP(5+col*5), toggle.y + FromDIP(6+i*5), FromDIP(len), FromDIP(3));
				}
			}
			int gap = FromDIP(10);
			int cols = *list_view ? 1 : std::max(1, (width + gap) / FromDIP(164));
			int cw = (width + gap) / cols - gap;
			int ch = FromDIP(*list_view ? 54 : 215);
			int top = FromDIP(121);
			struct Entry {
				wxString title;
				int width, height;
				wxBitmap thumb;
				RecentKind kind;
				wxString path;
			};
			std::vector<Entry> entries;
			auto query = search->GetValue().Lower();
			auto add = [&](wxString const& title, int w, int h, wxBitmap const& thumb, RecentKind kind, wxString const& path = {}) {
				if (recent_.Visible(kind) && title.Lower().Contains(query)) entries.push_back({title, w, h, thumb, kind, path});
			};
			for (auto const& file : recent_.Entries()) add(file.name, file.width, file.height, file.thumb, RecentKind::File, file.path);
			if (home_clip_img_) add(_("Clipboard Image"), home_clip_img_->GetWidth(), home_clip_img_->GetHeight(), home_clip_thumb_, RecentKind::Clipboard);
			if (has_video_frame_) add(_("Current Video Frame"), video_frame_img_.GetWidth(), video_frame_img_.GetHeight(), home_video_thumb_, RecentKind::Video);
			add(wxString::Format(_("Script Canvas (%dx%d)"), script_w_, script_h_), script_w_, script_h_, {}, RecentKind::Canvas);
			int rows = (static_cast<int>(entries.size()) + cols - 1) / cols;
			*scroll = std::min(*scroll, std::max(0, top + rows * (ch + gap) - size.y));
			dc.SetClippingRegion(0, top, size.x, size.y);
			auto mouse = home_cards_panel_->ScreenToClient(wxGetMousePosition());
			hovered_card_ = toggle.Contains(mouse) ? toggle : wxRect();
			int i = 0;
			for (auto const& [title, w, h, thumb, kind, path] : entries) {
				wxRect r(left + i%cols*(cw+gap), top + i/cols*(ch+gap) - *scroll, cw, ch);
				++i;
				if (r.GetBottom() < top || r.y > size.y) continue;
				wxRect hit = r;
				hit.Intersect(wxRect(0, top, size.x, std::max(0, size.y - top)));
				bool hover = hit.Contains(mouse);
				int button_size = FromDIP(21);
				wxRect remove(r.GetRight() - button_size - FromDIP(4),
					*list_view ? r.y + (ch - button_size) / 2 : r.y + FromDIP(4), button_size, button_size);
				cards->push_back({hit, remove, kind, path});
				dc.SetBrush(wxBrush(hover ? kHomeHeaderBg : kModalBg));
				dc.SetPen(*wxTRANSPARENT_PEN);
				dc.DrawRoundedRectangle(r, FromDIP(5));
				wxRect preview = *list_view ? wxRect(r.x, r.y, FromDIP(65), ch) : wxRect(r.x, r.y, cw, ch-FromDIP(50));
				if (thumb.IsOk()) {
					wxBitmap bmp = thumb;
					if (thumb.GetWidth() > preview.width || thumb.GetHeight() > preview.height)
						bmp = MakeThumb(thumb.ConvertToImage(), preview.width, preview.height);
					dc.DrawBitmap(bmp, preview.x + (preview.width - bmp.GetWidth())/2, preview.y + (preview.height - bmp.GetHeight())/2, true);
				}
				else {
					int side = std::min(preview.height - 6, FromDIP(54));
					auto page = MakeSvgIcon(R"(<path d="M1 6h3m2-5v3m0 2h11l5 5v8H6zM17 6v5h5" fill="none" stroke="#aaa" stroke-width="0.7"/>)", side);
					dc.DrawBitmap(page, preview.x + (preview.width-side)/2, preview.y + (preview.height-side)/2, true);
				}
				int x = (*list_view ? preview.GetRight() : r.x) + FromDIP(10);
				int y = r.GetBottom() - FromDIP(42);
				dc.SetFont(GetFont().Bold());
				dc.SetTextForeground(kTextPrimary);
				dc.DrawText(wxControl::Ellipsize(title, dc, wxELLIPSIZE_MIDDLE, r.GetRight()-x-FromDIP(*list_view ? 34 : 7)), x, y);
				dc.SetFont(GetFont());
				dc.SetTextForeground(kTextMuted);
				dc.DrawText(wxString::Format("%d x %d px", w, h), x, y + FromDIP(19));
				if (hover) {
					hovered_card_ = hit;
					dc.SetPen(*wxTRANSPARENT_PEN);
					dc.SetBrush(wxBrush(kPanelHeaderBg));
					auto center = remove.GetPosition() + wxPoint(button_size / 2, button_size / 2);
					dc.DrawCircle(center, button_size / 2);
					dc.SetPen(wxPen(kTextPrimary, FromDIP(1)));
					int radius = FromDIP(4);
					dc.DrawLine(center.x - radius, center.y - radius, center.x + radius + 1, center.y + radius + 1);
					dc.DrawLine(center.x + radius, center.y - radius, center.x - radius - 1, center.y + radius + 1);
				}
			}
		});
		home_cards_panel_->Bind(wxEVT_MOUSEWHEEL, [this, scroll](wxMouseEvent& e) {
			*scroll = std::max(0, *scroll + FromDIP(e.GetWheelRotation() > 0 ? -68 : 68));
			home_cards_panel_->Refresh(false);
		});
		home_cards_panel_->Bind(wxEVT_MOTION, [this, cards](wxMouseEvent& e) {
			auto hit = std::find_if(cards->begin(), cards->end(), [&](auto const& c) { return c.rect.Contains(e.GetPosition()); });
			auto next = hit == cards->end() ? wxRect() : hit->rect;
			if (hovered_card_ == next) return;
			home_cards_panel_->SetCursor(next.IsEmpty() ? wxCURSOR_ARROW : wxCURSOR_HAND);
			if (!hovered_card_.IsEmpty()) home_cards_panel_->RefreshRect(hovered_card_, false);
			if (!next.IsEmpty()) home_cards_panel_->RefreshRect(next, false);
			hovered_card_ = next;
		});
		home_cards_panel_->Bind(wxEVT_LEAVE_WINDOW, [this](wxMouseEvent&) {
			if (!hovered_card_.IsEmpty()) home_cards_panel_->RefreshRect(hovered_card_, false);
			hovered_card_ = {};
		});
		home_cards_panel_->Bind(wxEVT_RIGHT_UP, [this, cards, open_card, remove_card](wxMouseEvent& e) {
			std::optional<HomeCard> hit;
			for (auto const& card : *cards) {
				if (card.kind && card.rect.Contains(e.GetPosition())) { hit = card; break; }
			}
			EditorMenu menu;
			if (hit) {
				menu.Append(1, _("Open"));
				menu.Append(2, _("Remove from Recent"));
				menu.AppendSeparator();
			}
			menu.Append(3, _("Clear Recent File List"))->Enable(!recent_.Empty());
			if (recent_.HasHiddenItems()) menu.Append(4, _("Restore Hidden Quick Items"));
			int action = home_cards_panel_->GetPopupMenuSelectionFromUser(menu, e.GetPosition());
			if (action == 1 && hit) open_card(*hit);
			else if (action == 2 && hit) remove_card(*hit);
			else if (action == 3 || action == 4) {
				if (action == 3) recent_.Clear();
				else recent_.RestoreQuickItems();
				home_cards_panel_->Refresh(false);
			}
		});
		home_cards_panel_->Bind(wxEVT_LEFT_DOWN, [this, cards, open_card, remove_card](wxMouseEvent& e) {
			for (auto const& card : *cards) {
				if (!card.rect.Contains(e.GetPosition())) continue;
				if (card.kind && card.remove.Contains(e.GetPosition())) remove_card(card);
				else open_card(card);
				return;
			}
			if (e.GetY() >= FromDIP(124)) OpenFileDialogInteractive(false);
		});
		body->Add(home_cards_panel_, 1, wxEXPAND);
		root->Add(body, 1, wxEXPAND);
		home->SetSizer(root);
		return home;
	}

	// Context-Sensitive Tool Options Bar (Top strip of Editor Workspace)
	// ========================================================================
	void QueueOptionsRefresh() {
		if (options_refresh_pending_) return;
		options_refresh_pending_ = true;
		CallAfter([this] {
			if (!options_refresh_pending_ || IsBeingDeleted()) return;
			RebuildOptionsBar();
			canvas_->Refresh(false);
		});
	}

	void RebuildOptionsBar() {
		options_refresh_pending_ = false;
		if (!options_bar_ || !options_dynamic_sizer_) return;
		options_bar_->Freeze();
		transform_bar_ = nullptr;
		options_dynamic_sizer_->Clear(true);

		auto add_lbl = [&](wxString const& txt) {
			auto *l = new wxStaticText(options_bar_, wxID_ANY, txt);
			l->SetForegroundColour(kTextPrimary);
			options_dynamic_sizer_->Add(l, 0, wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, 4);
		};
		auto add_spin = [&](int mn, int mx, int val, std::function<void(int)> cb) {
			auto *sp = new EditorNumber(options_bar_, mn, mx, val, wxSize(58, 22));
			sp->SetBackgroundColour(kInputBg);
			sp->SetForegroundColour(kTextPrimary);
			sp->Bind(wxEVT_SPINCTRL, [sp, cb](wxSpinEvent&) { cb(sp->GetValue()); });
			options_dynamic_sizer_->Add(sp, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 6);
		};
		auto add_cb = [&](wxString const& lbl, bool val, std::function<void(bool)> cb) {
			auto *c = new EditorCheck(options_bar_, wxID_ANY, lbl);
			c->SetForegroundColour(kTextPrimary);
			c->SetValue(val);
			c->Bind(wxEVT_CHECKBOX, [c, cb](wxCommandEvent&) { cb(c->GetValue()); });
			options_dynamic_sizer_->Add(c, 0, wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, 5);
			return c;
		};
		auto add_btn = [&](wxString const& lbl, bool primary, std::function<void()> cb) {
			auto *b = new EditorButton(options_bar_, wxID_ANY, lbl, primary ? ButtonStyle::Primary : ButtonStyle::Tool, wxSize(-1, 22));
			b->Bind(wxEVT_BUTTON, [cb](wxCommandEvent&) { cb(); });
			options_dynamic_sizer_->Add(b, 0, wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, 3);
		};

		// Free Transform mode overrides Options Bar
		if (opts_.editing_gradient_fill) {
			options_dynamic_sizer_->AddStretchSpacer();
			add_lbl(_("Click and drag to reposition the gradient."));
			options_dynamic_sizer_->AddStretchSpacer();
		}
		else if (canvas_ && canvas_->IsFreeTransformActive()) {
			transform_bar_ = new image_editor::ui::TransformBar(options_bar_, canvas_);
			options_dynamic_sizer_->Add(transform_bar_, 1, wxALIGN_CENTER_VERTICAL);
		}
		else {
			ToolId t = opts_.active_tool;
			auto *tool = IconButton(options_bar_, MakeToolIcon(t, FromDIP(18)), shortcuts_.ToolLabel(t), wxSize(25, 22));
			tool->Bind(wxEVT_BUTTON, [this, tool](wxCommandEvent&) {
				EditorMenu menu;
				int id = 1;
				for (auto const& slot : tool_slots_) {
					for (auto item : slot.tools) {
						menu.Append(id, shortcuts_.ToolLabel(item));
						menu.Bind(wxEVT_MENU, [this, item](wxCommandEvent&) {
							CallAfter([this, item] { SelectTool(item); });
						}, id++);
					}
				}
				tool->PopupMenu(&menu, 0, tool->GetSize().y);
			});
			options_dynamic_sizer_->Add(tool, 0, wxALIGN_CENTER_VERTICAL);
			auto divider = [&]() {
				auto *line = new wxPanel(options_bar_, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(1, 19)));
				line->SetBackgroundColour(kDocTabBarBg);
				options_dynamic_sizer_->Add(line, 0, wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, FromDIP(6));
			};
			divider();
			auto add_sel_modes = [&]() {
				wxString labels[] = {wxGETTEXT_IN_CONTEXT("image_editor", "New"), _("Add"), _("Subtract"), _("Intersect")};
				char const *icons[] = {
					R"(<rect x="5" y="5" width="14" height="14" fill="#ededed"/>)",
					R"(<path d="M3 3h12v6h6v12H9v-6H3z" fill="#ededed"/>)",
					R"(<path d="M3 3h12v5H8v7H3z" fill="#ededed"/><rect x="10" y="10" width="10" height="10" stroke="#ededed" stroke-width="2" fill="none"/>)",
					R"(<path d="M3 3h12v12H3zM9 9h12v12H9z" stroke="#ededed" stroke-width="1.7" fill="none"/><rect x="9" y="9" width="6" height="6" fill="#ededed"/>)"
				};
				for (int i = 0; i < 4; ++i) {
					bool selected = i == static_cast<int>(opts_.sel_op);
					wxString svg = wxString::FromAscii(icons[i]);
					if (selected) svg.Replace("#ededed", "#474747");
					auto *button = IconButton(options_bar_, MakeSvgIcon(svg.utf8_str(), FromDIP(17)), labels[i], wxSize(22, 22));
					if (selected) button->SetBackgroundColour(wxColour(216, 216, 216));
					button->Bind(wxEVT_BUTTON, [this, i](wxCommandEvent&) {
						opts_.sel_op = static_cast<SelectionOp>(i);
						QueueOptionsRefresh();
					});
					options_dynamic_sizer_->Add(button, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(6));
				}
				divider();
			};

			if (t == ToolId::Move) {
				add_cb(_("Auto-Select"), opts_.auto_select_layer, [this](bool v) { opts_.auto_select_layer = v; });
				auto *target = new EditorChoice(options_bar_, {_("Layer"), _("Group")}, FromDIP(wxSize(71, 22)));
				target->SetSelection(opts_.auto_select_group ? 1 : 0);
				target->Bind(wxEVT_COMBOBOX, [this, target](wxCommandEvent&) {
					opts_.auto_select_group = target->GetSelection() == 1;
					canvas_->SetFocus();
				});
				options_dynamic_sizer_->Add(target, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(7));
				add_cb(_("Show Transform Controls"), opts_.show_transform_controls, [this](bool v) {
					opts_.show_transform_controls = v; if (canvas_) canvas_->Refresh(false);
				});
				AddAlignmentTools(options_bar_, options_dynamic_sizer_, [this] { return Doc(); },
					[this] { return selected_layer_ids_; }, [this] { canvas_->RebuildComposite(); SyncAllPanels(); });
				add_btn(_("Free Transform (Ctrl+T)"), false, [this]() { if (canvas_) canvas_->BeginFreeTransform(); });
			}
			else if (t == ToolId::MarqueeRect || t == ToolId::MarqueeEllipse || t == ToolId::MarqueeRow ||
				t == ToolId::MarqueeColumn || t == ToolId::Lasso || t == ToolId::LassoPolygon || t == ToolId::MagneticLasso) {
				add_sel_modes();
				add_lbl(_("Feather:"));
				auto *feather = new EditorNumber(options_bar_, 0, 100, opts_.sel_feather, wxSize(73, 22), " " + _("Pixels"));
				feather->Bind(wxEVT_SPINCTRL, [this](wxSpinEvent& e) { opts_.sel_feather = e.GetPosition(); });
				options_dynamic_sizer_->Add(feather, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 5);
				bool smooth = t != ToolId::MarqueeRect && t != ToolId::MarqueeRow && t != ToolId::MarqueeColumn;
				auto *aa = add_cb(_("Anti-alias"), smooth && opts_.sel_antialias, [this](bool v) { opts_.sel_antialias = v; });
				aa->Enable(smooth);
				if (t == ToolId::MarqueeRect || t == ToolId::MarqueeEllipse) {
					divider();
					add_lbl(_("Style"));
					wxArrayString styles;
					styles.Add(wxGETTEXT_IN_CONTEXT("image_editor", "Normal"));
					styles.Add(_("Fixed Ratio"));
					styles.Add(_("Fixed Size"));
					auto *style = new EditorChoice(options_bar_, styles, FromDIP(wxSize(86, 22)));
					style->SetSelection(opts_.marquee_style);
					style->Bind(wxEVT_COMBOBOX, [this, style](wxCommandEvent&) {
						opts_.marquee_style = style->GetSelection();
						QueueOptionsRefresh();
					});
					options_dynamic_sizer_->Add(style, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(7));
					auto dimension = [&](wxString const& label, int& value) {
						add_lbl(label);
						auto *box = new EditorNumber(options_bar_, 1, 8192, value, wxSize(70, 22));
						if (opts_.marquee_style == 0) box->SetInactive();
						box->Bind(wxEVT_SPINCTRL, [&value](wxSpinEvent& e) { value = e.GetPosition(); });
						options_dynamic_sizer_->Add(box, 0, wxALIGN_CENTER_VERTICAL);
					};
					dimension(_("Width"), opts_.marquee_width);
					auto *swap = IconButton(options_bar_, MakeSvgIcon(R"(<path d="M3 8h18l-5-5M21 16H3l5 5" fill="none" stroke="#ddd" stroke-width="2"/>)", FromDIP(13)), _("Swap Width and Height"));
					swap->Enable(opts_.marquee_style != 0);
					swap->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
						std::swap(opts_.marquee_width, opts_.marquee_height);
						QueueOptionsRefresh();
					});
					options_dynamic_sizer_->Add(swap, 0, wxALIGN_CENTER_VERTICAL);
					dimension(_("Height"), opts_.marquee_height);
				}
				divider();
				if (t == ToolId::MagneticLasso)
					options_dynamic_sizer_->Add(canvas_->BuildMagneticOptions(options_bar_), 1, wxALIGN_CENTER_VERTICAL);
				else add_btn(_("Select and Mask..."), false, [this] { RunCommand(SelectAndMaskCommand); });
			}
			else if (t == ToolId::MagicWand) {
				add_sel_modes();
				add_lbl(_("Tolerance:"));
				add_spin(0, 255, opts_.wand_tolerance, [this](int v) { opts_.wand_tolerance = v; });
				add_cb(_("Anti-alias"), opts_.sel_antialias, [this](bool v) { opts_.sel_antialias = v; });
				add_cb(_("Contiguous"), opts_.wand_contiguous, [this](bool v) { opts_.wand_contiguous = v; });
				add_cb(_("Sample All Layers"), opts_.wand_all_layers, [this](bool v) { opts_.wand_all_layers = v; });
			}
			else if (t == ToolId::QuickSelection || t == ToolId::SelectionBrush) {
				options_dynamic_sizer_->Add(canvas_->BuildQuickSelectOptions(options_bar_), 1, wxALIGN_CENTER_VERTICAL);
			}
			else if (t == ToolId::ObjectSelection) {
				add_sel_modes();
				options_dynamic_sizer_->Add(canvas_->BuildObjectSelectOptions(options_bar_), 1, wxALIGN_CENTER_VERTICAL);
			}
			else if (t == ToolId::Patch || t == ToolId::RedEye) {
				if (t == ToolId::Patch) add_sel_modes();
				options_dynamic_sizer_->Add(canvas_->BuildPatchOptions(options_bar_), 1, wxALIGN_CENTER_VERTICAL);
			}
			else if (IsMeasureTool(t)) {
				options_dynamic_sizer_->Add(canvas_->BuildMeasureOptions(options_bar_), 1, wxALIGN_CENTER_VERTICAL);
			}
			else if (t == ToolId::Crop) {
				options_dynamic_sizer_->Add(canvas_->BuildCropOptions(options_bar_), 1, wxALIGN_CENTER_VERTICAL);
			}
			else if (t == ToolId::Frame) {
				options_dynamic_sizer_->Add(canvas_->BuildFrameOptions(options_bar_), 1, wxALIGN_CENTER_VERTICAL);
			}
			else if (t == ToolId::Eyedropper) {
				wxArrayString s; s.Add(_("Point Sample")); s.Add("3x3"); s.Add("5x5");
				auto *ch = new EditorChoice(options_bar_, s, FromDIP(wxSize(96, 22)));
				ch->SetSelection(opts_.eyedropper_radius);
				ch->Bind(wxEVT_COMBOBOX, [this, ch](wxCommandEvent&) { opts_.eyedropper_radius = ch->GetSelection(); });
				options_dynamic_sizer_->Add(ch, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 6);
				add_cb(_("All Layers"), opts_.eyedropper_all_layers, [this](bool v) { opts_.eyedropper_all_layers = v; });
			}
			else if (t == ToolId::Brush || t == ToolId::Pencil || t == ToolId::Eraser ||
				t == ToolId::CloneStamp || t == ToolId::SpotHeal || t == ToolId::HistoryBrush) {
				options_dynamic_sizer_->Add(canvas_->BuildBrushOptions(options_bar_), 1, wxALIGN_CENTER_VERTICAL);
			}
			else if (IsPaintTool(t)) {
				options_dynamic_sizer_->Add(canvas_->BuildPaintOptions(options_bar_), 1, wxALIGN_CENTER_VERTICAL);
			}
			else if (t == ToolId::MagicEraser || t == ToolId::PaintBucket) {
				add_lbl(_("Tolerance:"));
				add_spin(0, 255, opts_.fill_tolerance, [this](int v) { opts_.fill_tolerance = v; });
				add_cb(_("Anti-alias"), opts_.fill_antialias, [this](bool v) { opts_.fill_antialias = v; });
				add_cb(_("Contiguous"), opts_.fill_contiguous, [this](bool v) { opts_.fill_contiguous = v; });
				if (t == ToolId::PaintBucket)
					add_cb(_("All Layers"), opts_.fill_all_layers, [this](bool v) { opts_.fill_all_layers = v; });
				add_lbl(_("Opacity:"));
				add_spin(1, 100, opts_.fill_opacity, [this](int v) { opts_.fill_opacity = v; });
			}
			else if (t == ToolId::Gradient) {
				options_dynamic_sizer_->Add(canvas_->BuildGradientOptions(options_bar_), 1, wxALIGN_CENTER_VERTICAL);
			}
			else if (t == ToolId::Blur || t == ToolId::Sharpen || t == ToolId::Smudge ||
				t == ToolId::AdjustmentBrush || t == ToolId::Dodge || t == ToolId::Burn || t == ToolId::Sponge) {
				if (t == ToolId::AdjustmentBrush) {
					static constexpr RetouchKind adjustments[] = { RetouchKind::BlackAndWhite, RetouchKind::Lighten,
						RetouchKind::Darken, RetouchKind::Contrast };
					wxArrayString names;
					names.Add(_("Black & White"));
					names.Add(_("Lighten"));
					names.Add(_("Darken"));
					names.Add(_("Increase Contrast"));
					auto *choice = new EditorChoice(options_bar_, names, FromDIP(wxSize(126, 22)));
					for (int i = 0; i < static_cast<int>(std::size(adjustments)); ++i)
						if (opts_.adjustment == adjustments[i]) choice->SetSelection(i);
					choice->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent& e) {
						opts_.adjustment = adjustments[e.GetSelection()];
					});
					options_dynamic_sizer_->Add(choice, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(5));
				}
				add_lbl(_("Size:"));
				add_spin(1, 300, opts_.brush.size, [this](int v) { opts_.brush.size = v; });
				add_lbl(_("Strength:"));
				add_spin(1, 100, opts_.retouch_strength, [this](int v) { opts_.retouch_strength = v; });
				if (t == ToolId::Dodge || t == ToolId::Burn) {
					wxArrayString rg; rg.Add(_("Shadows")); rg.Add(_("Midtones")); rg.Add(_("Highlights"));
					auto *ch = new EditorChoice(options_bar_, rg, FromDIP(wxSize(88, 22)));
					ch->SetSelection(static_cast<int>(opts_.tone_range));
					ch->Bind(wxEVT_COMBOBOX, [this, ch](wxCommandEvent&) { opts_.tone_range = static_cast<ToneRange>(ch->GetSelection()); });
					options_dynamic_sizer_->Add(ch, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, 4);
				}
			}
			else if (t == ToolId::TypeHorizontal || t == ToolId::TypeVertical) {
				shown_type_ = ActiveType();
				auto *bar = TypeOptionsBar(options_bar_, &opts_, [this](TypePanel panel) {
					CallAfter([this, panel] { OpenTypePanel(panel); });
				}, [this] { SyncColorPanel(); toolbar_panel_->Refresh(false); }, [this] { return Doc(); },
				[this] { shown_type_ = ActiveType(); canvas_->RebuildComposite(); SyncAllPanels(); });
				options_dynamic_sizer_->Add(bar, 1, wxALIGN_CENTER_VERTICAL);
			}
			else if (t == ToolId::Pen || t == ToolId::PathSelect || IsPenSubtool(t)) {
				add_btn(wxGETTEXT_IN_CONTEXT("image_editor", "Selection"), false, [this]() {
					if (auto *d = Doc(); d && d->active_path >= 0) {
						d->LoadPathAsSelection(d->active_path, SelectionOp::Replace, 0);
						canvas_->RebuildSelectionOutline(); SyncAllPanels(); canvas_->Refresh(false);
					}
				});
				add_btn(_("Fill Path"), false, [this]() {
					if (auto *d = Doc(); d && d->active_path >= 0 && CanFill(*d)) {
						d->FillPath(d->active_path, opts_.fg, 100);
						canvas_->RebuildComposite(); SyncAllPanels();
					}
				});
				add_btn(_("Stroke Path"), false, [this]() {
					if (auto *d = Doc(); d && d->active_path >= 0) {
						d->StrokePath(d->active_path, opts_.fg, opts_.brush);
						canvas_->RebuildComposite(); SyncAllPanels();
					}
				});
				add_btn(_("Clear Path"), false, [this]() {
					if (auto *d = Doc(); d && d->active_path >= 0) {
						d->paths.erase(d->paths.begin() + d->active_path);
						d->active_path = d->paths.empty() ? -1 : 0;
						d->PushHistory("Clear Path");
						SyncAllPanels(); canvas_->Refresh(false);
					}
				});
			}
			else if (t == ToolId::ShapeRect || t == ToolId::ShapeRoundedRect ||
				t == ToolId::ShapeEllipse || t == ToolId::ShapePolygon || t == ToolId::ShapeLine) {
				options_dynamic_sizer_->Add(canvas_->BuildShapeOptions(options_bar_), 1, wxALIGN_CENTER_VERTICAL);
			}
			else if (t == ToolId::Zoom || t == ToolId::Hand) {
				add_btn(_("100%"), false, [this]() { if (canvas_) canvas_->Zoom100(); });
				add_btn(_("Fit Screen"), false, [this]() { if (canvas_) canvas_->FitToWindow(); });
			}
		}

		options_bar_->Layout();
		options_bar_->Thaw();
	}

	// ========================================================================
	// Build Left Vertical Photoshop Tool Palette (with flyout menus & FG/BG)
	// ========================================================================
	wxPanel *BuildToolbar() {
		auto *tb = new wxPanel(editor_panel_, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(37, -1)));
		tb->SetBackgroundStyle(wxBG_STYLE_PAINT);

		int cell = FromDIP(26);
		auto slot_rect = [this, tb, cell](int i) {
			int columns = double_toolbar_ ? 2 : 1;
			int rows = (static_cast<int>(tool_slots_.size()) + columns - 1) / columns;
			int available = tb->GetClientSize().y - FromDIP(84) - 3 * cell;
			int step = std::clamp(available / rows, FromDIP(13), FromDIP(29));
			int left = (tb->GetClientSize().x - columns * cell) / 2;
			return wxRect(left + (i % columns) * cell, FromDIP(15) + (i / columns) * step, cell, std::min(cell, step));
		};
		auto bottom = [this, slot_rect]() {
			return slot_rect(static_cast<int>(tool_slots_.size()) - 1).GetBottom() + FromDIP(3);
		};
		auto hit_test = [this, slot_rect](wxPoint pt) {
			for (int i = 0; i < static_cast<int>(tool_slots_.size()); ++i)
				if (slot_rect(i).Contains(pt)) return i;
			return -1;
		};
		auto extras = [this, tb, cell, bottom](int index) {
			return wxRect((tb->GetClientSize().x - cell) / 2, bottom() + FromDIP(64) + index * cell, cell, cell);
		};
		std::vector<wxBitmap> icons{MakeLayerMaskIcon(FromDIP(16)),
			MakeSvgIcon(R"(<path d="M4 5h6v14H4zM14 5h6v14h-6z" stroke="#ddd" fill="none" stroke-width="1.7"/><rect x="13" y="4" width="8" height="7" fill="#2689ff"/>)", FromDIP(16)),
			MakeSvgIcon(R"(<path d="M9 6h12v9H9zM6 10H3v9h12v-2" stroke="#ddd" fill="none" stroke-width="1.9"/>)", FromDIP(16))};
		using PaletteIcons = std::map<std::pair<ToolId, bool>, wxBitmap>;
		tb->Bind(wxEVT_PAINT, [this, tb, cell, slot_rect, bottom, icons, extras, palette = PaletteIcons{}](wxPaintEvent&) mutable {
			wxAutoBufferedPaintDC dc(tb);
			wxSize sz = tb->GetClientSize();
			dc.SetBrush(wxBrush(kToolbarBg));
			dc.SetPen(*wxTRANSPARENT_PEN);
			dc.DrawRectangle(0, 0, sz.x, sz.y);
			dc.SetPen(wxPen(kPanelBorder, 1));
			dc.DrawLine(sz.x - 1, 0, sz.x - 1, sz.y);

			dc.SetFont(EditorFont(this, 9));
			dc.SetTextForeground(kTextMuted);
			dc.DrawText(wxString::FromUTF8(double_toolbar_ ? "«" : "»"), FromDIP(4), 0);
			dc.DrawLine(0, FromDIP(11), sz.x, FromDIP(11));
			int y = bottom();
			int x = (sz.x - cell) / 2;
			for (size_t i = 0; i < tool_slots_.size(); ++i) {
				auto const& slot = tool_slots_[i];
				bool active = (slot.Current() == opts_.active_tool);
				bool hover = (static_cast<int>(i) == hover_tool_slot_);
				wxRect rc = slot_rect(static_cast<int>(i));
				if (active || hover) {
					dc.SetBrush(wxBrush(active ? wxColour(210, 210, 210) : kToolHoverBg));
					dc.SetPen(*wxTRANSPARENT_PEN);
					dc.DrawRoundedRectangle(rc, 3);
				}
				auto& ico = palette[{slot.Current(), active}];
				int pixels = std::min(FromDIP(20), rc.height - 1);
				if (!ico.IsOk() || ico.GetWidth() != pixels) {
					wxString svg = wxString::FromAscii(ToolSvgPaths(slot.Current()));
					if (active) svg.Replace("#e6e6e6", "#484848");
					ico = MakeSvgIcon(svg.utf8_str(), pixels);
				}
				dc.DrawBitmap(ico, rc.x + (rc.width - ico.GetWidth()) / 2,
					rc.y + (rc.height - ico.GetHeight()) / 2, true);

				// Tiny Photoshop sub-tool corner triangle
				if (slot.tools.size() > 1) {
					wxPoint tri[3] = {
						{rc.GetRight() - 2, rc.GetBottom() - 2},
						{rc.GetRight() - 6, rc.GetBottom() - 2},
						{rc.GetRight() - 2, rc.GetBottom() - 6}
					};
					dc.SetBrush(wxBrush(kTextMuted));
					dc.SetPen(*wxTRANSPARENT_PEN);
					dc.DrawPolygon(3, tri);
				}
			}
			for (int i = 0; i < 3; ++i) {
				auto box = extras(i);
				if (i == 0 && canvas_ && canvas_->IsQuickMask()) {
					dc.SetBrush(wxBrush(kToolActiveBg));
					dc.SetPen(wxPen(kTextMuted));
					dc.DrawRoundedRectangle(box, FromDIP(2));
				}
				dc.DrawBitmap(icons[i], box.x + (cell-icons[i].GetWidth())/2, box.y + (cell-icons[i].GetHeight())/2, true);
			}

			dc.SetPen(wxPen(kPanelBorder));
			dc.DrawLine(FromDIP(4), y + FromDIP(13), sz.x-FromDIP(4), y + FromDIP(13));
			dc.SetTextForeground(kTextPrimary);
			dc.DrawLabel("...", wxRect(x, y-FromDIP(6), cell, FromDIP(16)), wxALIGN_CENTER);
			int sw_y = y + FromDIP(38);
			int sw = FromDIP(14);
			// Background swatch (bottom-right)
			dc.SetBrush(wxBrush(ToWx(opts_.bg)));
			dc.SetPen(wxPen(wxColour(0x22, 0x22, 0x22), 1));
			dc.DrawRoundedRectangle(x + FromDIP(8), sw_y + FromDIP(8), sw, sw, 2);
			// Foreground swatch (top-left)
			dc.SetBrush(wxBrush(ToWx(opts_.fg)));
			dc.SetPen(wxPen(*wxWHITE, 1));
			dc.DrawRoundedRectangle(x, sw_y, sw, sw, 2);

			// Tiny Reset (D) & Swap (X) vector indicators
			dc.SetBrush(*wxBLACK_BRUSH); dc.SetPen(wxPen(*wxWHITE, 1));
			dc.DrawRectangle(x + 2, sw_y - FromDIP(15), 7, 7);
			dc.SetBrush(*wxWHITE_BRUSH);
			dc.DrawRectangle(x + 6, sw_y - FromDIP(12), 7, 7);
			dc.SetPen(wxPen(kTextMuted, 1));
			int ax = x + FromDIP(14), ay = sw_y - FromDIP(14);
			dc.DrawLine(ax, ay, ax + FromDIP(6), ay);
			dc.DrawLine(ax + FromDIP(6), ay, ax + FromDIP(6), ay + FromDIP(6));
			dc.DrawLine(ax + FromDIP(2), ay - FromDIP(2), ax, ay);
			dc.DrawLine(ax + FromDIP(2), ay + FromDIP(2), ax, ay);
			dc.DrawLine(ax + FromDIP(4), ay + FromDIP(4), ax + FromDIP(6), ay + FromDIP(6));
			dc.DrawLine(ax + FromDIP(8), ay + FromDIP(4), ax + FromDIP(6), ay + FromDIP(6));
		});

		auto open_subtools = [this, tb](size_t slot_idx, wxPoint pos) {
			auto const& slot = tool_slots_[slot_idx];
			if (slot.tools.size() <= 1) return;
			EditorMenu m;
			for (size_t k = 0; k < slot.tools.size(); ++k) {
				auto *it = m.AppendRadioItem(30000 + static_cast<int>(k), shortcuts_.ToolLabel(slot.tools[k]));
				if (k == slot.selected) it->Check(true);
			}
			m.Bind(wxEVT_MENU, [this, slot_idx](wxCommandEvent& ev) {
				int k = ev.GetId() - 30000;
				if (k >= 0 && k < static_cast<int>(tool_slots_[slot_idx].tools.size())) {
					tool_slots_[slot_idx].selected = static_cast<size_t>(k);
					SelectTool(tool_slots_[slot_idx].Current());
				}
			});
			tb->PopupMenu(&m, pos);
		};

		tb->Bind(wxEVT_MOTION, [this, tb, slot_rect, hit_test, extras](wxMouseEvent& ev) {
			int hit = hit_test(ev.GetPosition());
			if (hit != hover_tool_slot_) {
				if (hover_tool_slot_ >= 0) tb->RefreshRect(slot_rect(hover_tool_slot_), false);
				if (hit >= 0) tb->RefreshRect(slot_rect(hit), false);
				hover_tool_slot_ = hit;
			}
			wxString tip;
			if (hit >= 0) tip = shortcuts_.ToolLabel(tool_slots_[hit].Current());
			else if (extras(0).Contains(ev.GetPosition())) tip = _("Quick Mask Mode") + " (Q)";
			else if (extras(1).Contains(ev.GetPosition())) tip = _("Channels");
			else if (extras(2).Contains(ev.GetPosition())) tip = _("Toggle Panels");
			if (tb->GetToolTipText() != tip) tb->SetToolTip(tip);
		});
		tb->Bind(wxEVT_LEAVE_WINDOW, [this, tb](wxMouseEvent&) {
			hover_tool_slot_ = -1;
			tb->Refresh(false);
		});
		tb->Bind(wxEVT_LEFT_DCLICK, [this, extras](wxMouseEvent& ev) {
			if (extras(0).Contains(ev.GetPosition())) RunCommand(ViewMaskOptions);
			else ev.Skip();
		});
		tb->Bind(wxEVT_LEFT_DOWN, [this, tb, cell, hit_test, bottom, extras, open_subtools](wxMouseEvent& ev) {
			wxSize sz = tb->GetClientSize();
			int x = (sz.x - cell) / 2;
			if (ev.GetY() < FromDIP(13)) {
				double_toolbar_ = !double_toolbar_;
				tb->SetMinSize(FromDIP(wxSize(double_toolbar_ ? 63 : 37, -1)));
				editor_panel_->Layout();
				tb->Refresh(false);
				return;
			}
			int hit = hit_test(ev.GetPosition());
			if (hit >= 0) {
				auto const& slot = tool_slots_[hit];
				if (slot.Current() == opts_.active_tool && slot.tools.size() > 1)
					open_subtools(hit, wxPoint(sz.x, ev.GetY()));
				else SelectTool(slot.Current());
				return;
			}
			if (extras(0).Contains(ev.GetPosition())) {
				if (FinishTransform()) RunCommand(ViewQuickMask);
				return;
			}
			if (extras(1).Contains(ev.GetPosition())) {
				wxCommandEvent e(wxEVT_MENU, ID_WIN_CHANNELS);
				OnMenuCommand(e);
				return;
			}
			if (extras(2).Contains(ev.GetPosition())) { ToggleDock(); return; }
			int y = bottom();
			if (ev.GetY() >= y && ev.GetY() <= y + FromDIP(14)) {
				EditorMenu menu;
				for (auto const& slot : tool_slots_) {
					for (auto item : slot.tools) {
						int id = static_cast<int>(item) + 1;
						menu.Append(id, shortcuts_.ToolLabel(item));
						menu.Bind(wxEVT_MENU, [this, item](wxCommandEvent&) { SelectTool(item); }, id);
					}
				}
				tb->PopupMenu(&menu, ev.GetPosition());
				return;
			}
			int sw_y = y + FromDIP(38);
			int sw = FromDIP(14);
			wxRect fg_rc(x, sw_y, sw, sw);
			wxRect bg_rc(x + FromDIP(8), sw_y + FromDIP(8), sw, sw);
			wxRect reset_rc(x, sw_y - FromDIP(18), FromDIP(16), FromDIP(14));
			wxRect swap_rc(x + FromDIP(13), sw_y - FromDIP(18), FromDIP(18), FromDIP(14));
			if (fg_rc.Contains(ev.GetPosition())) {
				if (auto c = ShowPsColorPicker(this, _("Color Picker (Foreground Color)"), opts_.fg)) {
					opts_.fg = *c; SyncColorPanel(); tb->Refresh(false);
				}
			}
			else if (bg_rc.Contains(ev.GetPosition())) {
				if (auto c = ShowPsColorPicker(this, _("Color Picker (Background Color)"), opts_.bg)) {
					opts_.bg = *c; SyncColorPanel(); tb->Refresh(false);
				}
			}
			else if (reset_rc.Contains(ev.GetPosition())) {
				opts_.fg = {0, 0, 0, 255}; opts_.bg = {255, 255, 255, 255};
				SyncColorPanel(); tb->Refresh(false);
			}
			else if (swap_rc.Contains(ev.GetPosition())) {
				std::swap(opts_.fg, opts_.bg);
				SyncColorPanel(); tb->Refresh(false);
			}
		});
		tb->Bind(wxEVT_RIGHT_DOWN, [hit_test, open_subtools](wxMouseEvent& ev) {
			int hit = hit_test(ev.GetPosition());
			if (hit >= 0) open_subtools(hit, ev.GetPosition());
		});
		return tb;
	}

	// ========================================================================
	// Build Right Docked Panels (Top: History/Properties/Color, Bottom: Layers/Channels/Paths)
	// ========================================================================
	wxPanel *MakeDarkTabStrip(wxWindow *parent, std::vector<wxString> const& labels,
		int *active_var, std::function<void()> on_switch) {
		auto *strip = new wxPanel(parent, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(-1, 26)));
		strip->SetBackgroundStyle(wxBG_STYLE_PAINT);
		strip->Bind(wxEVT_PAINT, [this, strip, labels, active_var](wxPaintEvent&) {
			wxAutoBufferedPaintDC dc(strip);
			wxSize sz = strip->GetClientSize();
			dc.SetBrush(wxBrush(kPanelHeaderBg));
			dc.SetPen(*wxTRANSPARENT_PEN);
			dc.DrawRectangle(0, 0, sz.x, sz.y);
			dc.SetPen(wxPen(kPanelBorder, 1));
			dc.DrawLine(0, sz.y - 1, sz.x, sz.y - 1);
			dc.SetPen(wxPen(kTextMuted));
			for (int i = -1; i <= 1; ++i) {
				int y = sz.y / 2 + i * FromDIP(2);
				dc.DrawLine(sz.x-FromDIP(12), y, sz.x-FromDIP(5), y);
			}
			dc.SetFont(EditorFont(this, 11));
			int x = FromDIP(4);
			for (size_t i = 0; i < labels.size(); ++i) {
				if (i >= 3 && int(i) != *active_var) continue;
				wxSize ts = dc.GetTextExtent(labels[i]);
				int w = ts.x + FromDIP(16);
				bool act = static_cast<int>(i) == *active_var;
				if (act) {
					dc.SetBrush(wxBrush(kPanelBodyBg));
					dc.SetPen(*wxTRANSPARENT_PEN);
					dc.DrawRectangle(x, 2, w, sz.y - 2);
				}
				dc.SetTextForeground(act ? kTextPrimary : kTextMuted);
				dc.DrawText(labels[i], x + FromDIP(8), (sz.y - ts.y) / 2);
				x += w + 2;
			}
		});
		strip->Bind(wxEVT_LEFT_DOWN, [this, strip, labels, active_var, on_switch](wxMouseEvent& ev) {
			if (ev.GetX() > strip->GetClientSize().x - FromDIP(20)) {
				PopupMenuFor(9, ScreenToClient(strip->ClientToScreen(ev.GetPosition())));
				return;
			}
			wxClientDC dc(strip);
			dc.SetFont(EditorFont(this, 11));
			int x = FromDIP(4);
			for (size_t i = 0; i < labels.size(); ++i) {
				if (i >= 3 && int(i) != *active_var) continue;
				int w = dc.GetTextExtent(labels[i]).x + FromDIP(16);
				if (ev.GetX() >= x && ev.GetX() < x + w) {
					*active_var = static_cast<int>(i);
					on_switch();
					return;
				}
				x += w + 2;
			}
		});
		return strip;
	}

	void UpdateRightTabs() {
		if (!history_panel_) return;
		history_panel_->Show(top_right_tab_ == 0);
		props_panel_->Show(top_right_tab_ == 1);
		color_panel_->Show(top_right_tab_ == 2);
		inspector_->ShowMode(top_right_tab_ - 3);
		swatches_panel_->Show(top_right_tab_ == 6);
		layers_panel_->Show(bot_right_tab_ == 0);
		channels_panel_->Show(bot_right_tab_ == 1);
		paths_panel_->Show(bot_right_tab_ == 2);
		top_right_tabs_->Refresh(false);
		bot_right_tabs_->Refresh(false);
		history_panel_->GetParent()->Layout();
		editor_panel_->Layout();
	}

	// Sample directly into the thumbnail. Repainting the dock must not copy a full
	// canvas-sized layer just to scale it back down to a few dozen pixels.
	void DrawThumbnail(wxDC& dc, Layer const& layer, wxRect box, bool mask = false) {
		if (layer.is_group) {
			dc.DrawBitmap(MakeLayerGroupIcon(FromDIP(18)), box.x, box.y, true);
			return;
		}
		if (!mask && (layer.IsAdjustment() || layer.text_meta.active)) {
			dc.SetBrush(wxBrush(kInputBg));
			dc.SetPen(*wxTRANSPARENT_PEN);
			dc.DrawRectangle(box);
			if (layer.text_meta.active) {
				auto font = dc.GetFont();
				dc.SetFont(EditorFont(this, 20).Bold());
				dc.SetTextForeground(kTextPrimary);
				dc.DrawLabel("T", box, wxALIGN_CENTER);
				dc.SetFont(font);
			}
			else {
				auto center = box.GetTopLeft() + wxPoint(box.width / 2, box.height / 2);
				dc.SetPen(*wxWHITE_PEN);
				dc.DrawCircle(center, FromDIP(8));
				dc.SetBrush(*wxWHITE_BRUSH);
				dc.DrawEllipticArc(center.x - FromDIP(8), center.y - FromDIP(8), FromDIP(16), FromDIP(16), 90, 270);
			}
			return;
		}
		if (layer.IsEmpty()) return;
		wxImage preview(box.width, box.height);
		auto *out = preview.GetData();
		int cell = FromDIP(2);
		for (int y = 0; y < box.height; ++y) {
			for (int x = 0; x < box.width; ++x) {
				int sx = x * layer.width / box.width;
				int sy = y * layer.height / box.height;
				size_t index = static_cast<size_t>(sy) * layer.width + sx;
				if (mask) {
					std::fill_n(out, 3, layer.mask[index]);
					out += 3;
					continue;
				}
				int bg = ((x / cell + y / cell) & 1) ? 204 : 255;
				auto *px = layer.rgba.data() + index * 4;
				for (int channel = 0; channel < 3; ++channel)
					*out++ = static_cast<uint8_t>((px[channel] * px[3] + bg * (255 - px[3])) / 255);
			}
		}
		dc.DrawBitmap(wxBitmap(preview), box.GetPosition(), false);
	}

	struct LayerRow {
		int index;
		int indent;
	};

	std::vector<LayerRow> DisplayedLayers() {
		std::vector<LayerRow> result;
		auto *d = Doc();
		if (!d) return result;
		std::vector<int> parents;
		for (int i = static_cast<int>(d->layers.size()) - 1; i >= 0; --i) {
			auto const& l = d->layers[i];
			while (!parents.empty() && parents.back() != l.parent_group_id) parents.pop_back();
			int indent = FromDIP(std::min(6, static_cast<int>(parents.size())) * 14);
			if (l.is_group) parents.push_back(l.id);
			if (layer_filter_ == 1 && (l.text_meta.active || l.IsParametric() || l.is_group || l.is_reference)) continue;
			if (layer_filter_ == 2 && !l.effects.HasAnyActive()) continue;
			if (layer_filter_ == 3 && !l.text_meta.active) continue;
			if (layer_filter_ == 4 && !l.has_mask) continue;
			if (layer_filter_ == 5 && !l.is_group) continue;
			result.push_back({i, indent + (l.clipped ? FromDIP(10) : 0)});
			if (!layer_filter_ && l.is_group && !l.group_expanded) i = d->LayerRangeStart(i);
		}
		return result;
	}

	bool LayerSelected(int id) const {
		return std::find(selected_layer_ids_.begin(), selected_layer_ids_.end(), id) != selected_layer_ids_.end();
	}

	template<typename Value>
	void SetLayerProperty(Value Layer::*property, Value value, std::string const& action) {
		auto *doc = Doc();
		if (!doc || !doc->ActiveLayer()) return;
		auto indices = doc->LayerSelectionIndices(selected_layer_ids_);
		for (int i : indices) {
			auto const& layer = doc->layers[i];
			if (layer.is_group) return;
			if constexpr (std::is_same_v<Value, bool>) {
				if (layer.lock_all && property != &Layer::lock_all) return;
			}
			else if (layer.lock_all) return;
		}
		bool changed = false;
		for (int i : indices) {
			auto& layer = doc->layers[i];
			if (layer.*property == value) continue;
			layer.*property = value;
			changed = true;
		}
		if (!changed) return;
		doc->PushHistory(action);
		canvas_->RebuildComposite();
		SyncAllPanels();
	}

	void ShowActiveLayer(Document& doc, Layer const& layer) {
		int parent = layer.parent_group_id;
		for (size_t i = doc.active_layer + 1; parent && i < doc.layers.size(); ++i) {
			auto& group = doc.layers[i];
			if (group.id != parent) continue;
			group.group_expanded = true;
			parent = group.parent_group_id;
		}
		if (layer_drag_.id) return;
		auto rows = DisplayedLayers();
		auto row = std::find_if(rows.begin(), rows.end(), [&](LayerRow const& r) { return r.index == doc.active_layer; });
		if (row == rows.end()) return;
		int h = FromDIP(50);
		int top = static_cast<int>(row - rows.begin()) * h;
		int view = std::max(h, layers_list_canvas_->GetClientSize().y);
		layers_scroll_y_ = std::clamp(layers_scroll_y_, top + h - view, top);
	}

	void SelectLayerRow(Document& doc, int index, bool extend, bool toggle) {
		auto const& layer = doc.layers[index];
		auto *anchor = doc.ActiveLayer();
		if (!anchor || anchor->is_reference || layer.is_reference || anchor->parent_group_id != layer.parent_group_id)
			extend = toggle = false;
		if (extend) {
			selected_layer_ids_.clear();
			for (auto row : DisplayedLayers()) {
				auto const& sibling = doc.layers[row.index];
				if (row.index >= std::min(index, doc.active_layer) && row.index <= std::max(index, doc.active_layer) &&
					sibling.parent_group_id == layer.parent_group_id && !sibling.is_reference)
					selected_layer_ids_.push_back(sibling.id);
			}
		}
		else if (toggle) {
			if (selected_layer_ids_.empty()) selected_layer_ids_.push_back(anchor->id);
			auto it = std::find(selected_layer_ids_.begin(), selected_layer_ids_.end(), layer.id);
			if (it == selected_layer_ids_.end()) selected_layer_ids_.push_back(layer.id);
			else if (selected_layer_ids_.size() > 1) {
				selected_layer_ids_.erase(it);
				for (int i = 0; i < static_cast<int>(doc.layers.size()); ++i)
					if (doc.layers[i].id == selected_layer_ids_.back()) index = i;
			}
		}
		else selected_layer_ids_.clear();
		doc.active_layer = index;
		doc.editing_mask = false;
	}

	void UpdateLayerDrag(wxPoint pt, int row_h) {
		auto *d = Doc();
		layer_drag_.target = -1;
		layers_list_canvas_->Refresh(false);
		if (!layer_drag_.id || !d || !d->ActiveLayer() || d->ActiveLayer()->id != layer_drag_.id) return;
		auto size = layers_list_canvas_->GetClientSize();
		if (!wxRect(size).Contains(pt)) return;
		if (std::abs(pt.y - layer_drag_.start.y) < FromDIP(4) && std::abs(pt.x - layer_drag_.start.x) < FromDIP(4)) return;
		layer_drag_.select_on_click = false;
		auto rows = DisplayedLayers();
		if (rows.empty()) return;
		int count = static_cast<int>(rows.size());
		int edge = FromDIP(12);
		if (pt.y < edge) layers_scroll_y_ = std::max(0, layers_scroll_y_ - edge);
		else if (pt.y >= size.y - edge) layers_scroll_y_ = std::min(std::max(0, count * row_h - size.y), layers_scroll_y_ + edge);
		int disp = (pt.y + layers_scroll_y_) / row_h;
		// Drop in the empty area to take the bottom child out of its folder.
		// The video reference always stays below the last top-level layer.
		if (!layer_filter_ && (disp >= count || d->layers[rows[disp].index].is_reference)) {
			disp = count - 1;
			while (disp >= 0 && (rows[disp].indent || d->layers[rows[disp].index].is_reference)) --disp;
			if (disp < 0) return;
			pt.y = (disp + 1) * row_h - layers_scroll_y_;
		}
		if (disp >= count) return;
		int y = disp * row_h - layers_scroll_y_;
		auto row = rows[disp];
		auto const& target = d->layers[row.index];
		if (target.is_reference || (row.index <= d->active_layer && row.index >= d->LayerRangeStart(d->active_layer))) return;
		if (selected_layer_ids_.size() > 1) {
			auto selected = d->LayerSelectionIndices(selected_layer_ids_);
			if (std::binary_search(selected.begin(), selected.end(), row.index)) return;
		}
		int x = FromDIP(26) + row.indent;
		layer_drag_.target = row.index;
		if (target.is_group && pt.y >= y + row_h / 4 && pt.y < y + row_h * 3 / 4) {
			layer_drag_.placement = LayerDrop::Inside;
			layer_drag_.marker = wxRect(x, y + 1, size.x - x - 2, row_h - 2);
		}
		else {
			bool above = pt.y < y + row_h / 2;
			layer_drag_.placement = above ? LayerDrop::Above : LayerDrop::Below;
			if (!above) {
				y += row_h;
				while (disp + 1 < count && rows[disp + 1].indent > row.indent) {
					y += row_h;
					++disp;
				}
			}
			layer_drag_.marker = wxRect(x, std::clamp(y, 1, std::max(1, size.y - 2)), size.x - x, 1);
		}
	}

	void ToggleLayerMask(Document& doc, Layer& layer) {
		if (!layer.has_mask || layer.lock_all) return;
		layer.mask_enabled = !layer.mask_enabled;
		doc.PushHistory(layer.mask_enabled ? "Enable Layer Mask" : "Disable Layer Mask");
		canvas_->RebuildComposite();
		SyncAllPanels();
	}

	void ToggleDock() {
		right_dock_->Show(!right_dock_->IsShown());
		editor_panel_->Layout();
		dock_rail_->Refresh(false);
	}

	wxPanel *DockHandle(wxWindow *parent) {
		auto *handle = new wxPanel(parent, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(-1, 11)));
		handle->SetBackgroundStyle(wxBG_STYLE_PAINT);
		handle->Bind(wxEVT_PAINT, [this, handle](wxPaintEvent&) {
			wxAutoBufferedPaintDC dc(handle);
			ClearPanel(dc, kPanelHeaderBg);
			dc.SetFont(EditorFont(this, 10));
			dc.SetTextForeground(kTextMuted);
			bool open = right_dock_ && right_dock_->IsShown();
			dc.DrawText(wxString::FromUTF8(open ? "»" : "«"), handle->GetClientSize().x - FromDIP(13), 0);
		});
		handle->Bind(wxEVT_LEFT_DOWN, [this](wxMouseEvent&) { ToggleDock(); });
		return handle;
	}

	void OpenTypePanel(TypePanel panel) {
		auto *doc = Doc();
		if (!doc) return;
		if (!FinishTransform()) return;
		auto defaults = opts_.text_defaults;
		defaults.color = opts_.fg;
		if (opts_.active_tool == ToolId::TypeHorizontal || opts_.active_tool == ToolId::TypeVertical)
			defaults.vertical = opts_.active_tool == ToolId::TypeVertical;
		if (!ShowTypeSettings(this, *doc, panel, defaults)) return;
		opts_.text_defaults = defaults;
		opts_.fg = defaults.color;
		SelectTool(defaults.vertical ? ToolId::TypeVertical : ToolId::TypeHorizontal);
		canvas_->RebuildComposite();
		SyncAllPanels();
	}

	wxPanel *BuildDockRail() {
		auto *rail = new wxPanel(editor_panel_, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(34, -1)));
		rail->SetBackgroundColour(kToolbarBg);
		auto *stack = new wxBoxSizer(wxVERTICAL);
		stack->Add(DockHandle(rail), 0, wxEXPAND | wxBOTTOM, FromDIP(3));
		auto *character = IconButton(rail, MakeSvgIcon(R"(<path d="M3 19 9 5l6 14M5 14h8M19 3v19" stroke="#ddd" stroke-width="1.9" fill="none"/>)", FromDIP(15)), _("Character"), wxSize(24, 22));
		character->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { OpenTypePanel(TypePanel::Character); });
		stack->Add(character, 0, wxALIGN_CENTER_HORIZONTAL);
		auto *paragraph = new EditorButton(rail, wxID_ANY, wxString::FromUTF8("¶"), ButtonStyle::Flat, wxSize(24, 22));
		paragraph->SetFont(EditorFont(this, 15).Bold());
		paragraph->SetToolTip(_("Paragraph"));
		paragraph->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { OpenTypePanel(TypePanel::Paragraph); });
		stack->Add(paragraph, 0, wxALIGN_CENTER_HORIZONTAL);
		auto *line = new wxPanel(rail, wxID_ANY, wxDefaultPosition, wxSize(-1, 1));
		line->SetBackgroundColour(kPanelBorder);
		stack->Add(line, 0, wxEXPAND | wxTOP, FromDIP(3));
		rail->SetSizer(stack);
		return rail;
	}

	wxPanel *BuildRightDock() {
		auto *dock = new wxPanel(editor_panel_, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(310, -1)));
		dock->SetBackgroundColour(kPanelBodyBg);
		auto *ds = new wxBoxSizer(wxVERTICAL);
		ds->Add(DockHandle(dock), 0, wxEXPAND);

		// ---------- TOP GROUP: History | Properties | Color ----------
		top_right_tabs_ = MakeDarkTabStrip(dock, {_("History"), wxGETTEXT_IN_CONTEXT("image_editor", "Properties"), _("Color"),
			_("Navigator"), _("Histogram"), _("Info"), _("Swatches")},
			&top_right_tab_, [this]() { UpdateRightTabs(); });
		ds->Add(top_right_tabs_, 0, wxEXPAND);

		auto *top_stack = new wxBoxSizer(wxVERTICAL);

		// History Panel
		history_panel_ = new wxPanel(dock);
		history_panel_->SetBackgroundColour(kPanelBodyBg);
		auto *hs = new wxBoxSizer(wxVERTICAL);
		history_list_canvas_ = new wxPanel(history_panel_);
		history_list_canvas_->SetBackgroundStyle(wxBG_STYLE_PAINT);
		history_list_canvas_->Bind(wxEVT_PAINT, [this](wxPaintEvent&) {
			wxAutoBufferedPaintDC dc(history_list_canvas_);
			ClearPanel(dc, kPanelBodyBg);
			auto *d = Doc();
			if (!d) return;
			wxSize sz = history_list_canvas_->GetClientSize();
			int head = FromDIP(26), rh = FromDIP(20);
			dc.SetFont(EditorFont(this, 11));
			dc.SetTextForeground(kTextMuted);
			dc.SetBrush(wxBrush(kToolbarBg));
			dc.DrawRectangle(0, 0, sz.x, head);
			DrawThumbnail(dc, *d->history.front().layers.back(), wxRect(FromDIP(20), FromDIP(5), FromDIP(23), FromDIP(14)));
			wxRect title(FromDIP(48), 0, std::max(1, sz.x - FromDIP(56)), head);
			dc.DrawLabel(wxControl::Ellipsize(to_wx(d->name), dc, wxELLIPSIZE_MIDDLE, title.width), title, wxALIGN_CENTER_VERTICAL);
			int visible = std::max(1, (sz.y - head) / rh);
			int count = static_cast<int>(d->history.size());
			history_scroll_ = std::clamp(history_scroll_, 0, std::max(0, count-visible));
			auto brush = MakeToolIcon(ToolId::HistoryBrush, FromDIP(15));
			auto step = MakeSvgIcon(R"(<rect x="4" y="3" width="16" height="18" rx="1" stroke="#ccc" fill="none" stroke-width="2"/><path d="M6 7h12M6 11h12M6 15h12" stroke="#ccc" stroke-width="2"/>)", FromDIP(14));
			if (d->history_brush_index == 0) dc.DrawBitmap(brush, FromDIP(3), (head-brush.GetHeight())/2, true);
			for (int i = history_scroll_; i < count; ++i) {
				int y = head + (i-history_scroll_) * rh;
				if (y > sz.y) break;
				dc.SetBrush(wxBrush(i == d->history_index ? kPanelRowSel : kPanelBodyBg));
				dc.SetPen(*wxTRANSPARENT_PEN);
				dc.DrawRectangle(0, y, sz.x - FromDIP(12), rh);
				if (i > 0 && i == d->history_brush_index) dc.DrawBitmap(brush, FromDIP(3), y + 1, true);
				dc.DrawBitmap(step, FromDIP(24), y + (rh-step.GetHeight())/2, true);
				dc.SetTextForeground(i > d->history_index ? kTextDim : kTextPrimary);
				auto const& action = d->history[i].action_name;
				wxString name = action == "New" ? wxGETTEXT_IN_CONTEXT("image_editor", "New") : wxGetTranslation(to_wx(action));
				dc.DrawLabel(name, wxRect(FromDIP(45), y, sz.x-FromDIP(57), rh), wxALIGN_CENTER_VERTICAL);
			}
		});
		history_list_canvas_->Bind(wxEVT_MOUSEWHEEL, [this](wxMouseEvent& e) {
			history_scroll_ += e.GetWheelRotation() > 0 ? -3 : 3;
			history_list_canvas_->Refresh(false);
		});
		history_list_canvas_->Bind(wxEVT_LEFT_DOWN, [this](wxMouseEvent& ev) {
			auto *d = Doc();
			if (!d) return;
			int y = ev.GetY() - FromDIP(26);
			int idx = y < 0 ? 0 : history_scroll_ + y / FromDIP(20);
			if (idx < 0 || idx >= static_cast<int>(d->history.size())) return;
			if (ev.GetX() < FromDIP(20)) {
				d->history_brush_index = idx;
				history_list_canvas_->Refresh(false);
			}
			else if (d->JumpToHistory(idx)) {
				canvas_->CancelFreeTransform();
				canvas_->CancelCrop();
				canvas_->RebuildComposite();
				canvas_->RebuildSelectionOutline();
				SyncAllPanels();
			}
		});
		hs->Add(history_list_canvas_, 1, wxEXPAND);
		auto *history_tools = new wxBoxSizer(wxHORIZONTAL);
		history_tools->AddStretchSpacer();
		auto *copy = IconButton(history_panel_, MakeLayerAddIcon(FromDIP(15)), _("New Document from Current State"));
		copy->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
			auto *d = Doc();
			if (d && FinishTransform()) OpenDocumentTab(Document::CreateFromImage(from_wx(wxString::Format(_("%s copy"), to_wx(d->name))), d->width, d->height,
				d->Composite(false), from_wx(_("Layer 1")), d->dpi));
		});
		auto *snapshot = IconButton(history_panel_, MakeSvgIcon(R"(<path d="M2 7h5l2-3h6l2 3h5v13H2z" fill="#ccc"/><circle cx="12" cy="13" r="4" fill="#555"/>)", FromDIP(15)), _("Snapshot"));
		snapshot->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
			if (auto *d = Doc(); d && FinishTransform()) { d->PushHistory("Snapshot"); d->history_brush_index = d->history_index; SyncAllPanels(); }
		});
		auto *discard = IconButton(history_panel_, MakeLayerTrashIcon(FromDIP(15)), _("Delete Current State"));
		discard->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
			auto *d = Doc();
			if (!d || !FinishTransform() || !d->Undo()) return;
			d->history.resize(d->history_index + 1);
			d->history_brush_index = std::min(d->history_index, d->history_brush_index);
			canvas_->RebuildComposite();
			canvas_->RebuildSelectionOutline();
			SyncAllPanels();
		});
		for (auto *button : {copy, snapshot, discard}) history_tools->Add(button, 0, wxRIGHT, FromDIP(3));
		hs->Add(history_tools, 0, wxEXPAND | wxRIGHT, FromDIP(13));
		history_panel_->SetSizer(hs);

		// Properties Panel (Layer Geometry + ASS Embed Quality & Folding)
		props_panel_ = new wxPanel(dock);
		props_panel_->SetBackgroundColour(kPanelBodyBg);
		auto *ps = new wxBoxSizer(wxVERTICAL);
		prop_layer_info_ = new wxStaticText(props_panel_, wxID_ANY, "");
		prop_layer_info_->SetForegroundColour(kTextMuted);
		ps->Add(prop_layer_info_, 0, wxALL, 8);

		auto *qrow = new wxBoxSizer(wxHORIZONTAL);
		auto *b_fh = new EditorButton(props_panel_, wxID_ANY, _("Flip H"), ButtonStyle::Tool);
		auto *b_fv = new EditorButton(props_panel_, wxID_ANY, _("Flip V"), ButtonStyle::Tool);
		auto *b_tr = new EditorButton(props_panel_, wxID_ANY, _("Trim"), ButtonStyle::Tool);
		for (auto *b : {b_fh, b_fv, b_tr}) { b->SetBackgroundColour(kInputBg); b->SetForegroundColour(kTextPrimary); }
		b_fh->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { wxCommandEvent e(wxEVT_MENU, ID_EDIT_FLIP_H); OnMenuCommand(e); });
		b_fv->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { wxCommandEvent e(wxEVT_MENU, ID_EDIT_FLIP_V); OnMenuCommand(e); });
		b_tr->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { wxCommandEvent e(wxEVT_MENU, ID_IMG_TRIM); OnMenuCommand(e); });
		qrow->Add(b_fh, 1, wxRIGHT, 4); qrow->Add(b_fv, 1, wxRIGHT, 4); qrow->Add(b_tr, 1);
		ps->Add(qrow, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 8);

		auto *hdr_ass = new wxStaticText(props_panel_, wxID_ANY, _("ASS Embed Settings"));
		hdr_ass->SetForegroundColour(kTextPrimary); hdr_ass->SetFont(hdr_ass->GetFont().Bold());
		ps->Add(hdr_ass, 0, wxLEFT | wxRIGHT | wxTOP, 8);

		auto *crow = new wxBoxSizer(wxHORIZONTAL);
		auto *clbl = new wxStaticText(props_panel_, wxID_ANY, _("Color Compression:"));
		clbl->SetForegroundColour(kTextPrimary);
		prop_comp_spin_ = new EditorNumber(props_panel_, 1, 100, settings_.compression, wxSize(64, 22));
		prop_comp_spin_->SetBackgroundColour(kInputBg); prop_comp_spin_->SetForegroundColour(kTextPrimary);
		prop_comp_spin_->SetToolTip(_("1 = pixel-exact lossless; 15-40 reduces ASS line length smoothly."));
		prop_comp_spin_->Bind(wxEVT_SPINCTRL, [this](wxSpinEvent&) { settings_.compression = prop_comp_spin_->GetValue(); });
		crow->Add(clbl, 1, wxALIGN_CENTER_VERTICAL);
		crow->Add(prop_comp_spin_, 0);
		ps->Add(crow, 0, wxEXPAND | wxALL, 8);

		auto *frow = new wxBoxSizer(wxHORIZONTAL);
		auto *flbl = new wxStaticText(props_panel_, wxID_ANY, _("Fold Name:"));
		flbl->SetForegroundColour(kTextPrimary);
		prop_fold_name_ = new wxTextCtrl(props_panel_, wxID_ANY, {}, wxDefaultPosition, FromDIP(wxSize(100, 21)), wxBORDER_NONE);
		prop_fold_name_->SetMargins(FromDIP(4), FromDIP(3));
		prop_fold_name_->SetBackgroundColour(kInputBg); prop_fold_name_->SetForegroundColour(kTextPrimary);
		prop_fold_name_->Bind(wxEVT_TEXT, [this](wxCommandEvent&) { fold_name_override_ = prop_fold_name_->GetValue(); });
		frow->Add(flbl, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 6);
		frow->Add(prop_fold_name_, 1);
		ps->Add(frow, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 8);

		prop_fit_script_cb_ = new EditorCheck(props_panel_, wxID_ANY, _("Fit to Script Resolution"));
		prop_fit_script_cb_->SetForegroundColour(kTextPrimary);
		prop_fit_script_cb_->SetValue(settings_.fit);
		prop_fit_script_cb_->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) { settings_.fit = prop_fit_script_cb_->GetValue(); });
		ps->Add(prop_fit_script_cb_, 0, wxLEFT | wxRIGHT | wxBOTTOM, 6);
		auto *retain = new EditorCheck(props_panel_, wxID_ANY, _("Keep editable layers on this computer"));
		retain->SetValue(settings_.retain);
		retain->SetToolTip(_("Save a layered revision locally when embedding. Use Save Image Project to take it to another computer."));
		retain->Bind(wxEVT_CHECKBOX, [this, retain](wxCommandEvent&) { settings_.retain = retain->GetValue(); });
		ps->Add(retain, 0, wxLEFT | wxRIGHT | wxBOTTOM, 6);

		prop_ref_frame_cb_ = new EditorCheck(props_panel_, wxID_ANY, _("Show Video Frame Reference"));
		prop_ref_frame_cb_->SetForegroundColour(kTextPrimary);
		prop_ref_frame_cb_->Enable(has_video_frame_);
		prop_ref_frame_cb_->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) {
			wxCommandEvent e(wxEVT_MENU, ID_LAYER_TOGGLE_REF); OnMenuCommand(e);
		});
		ps->Add(prop_ref_frame_cb_, 0, wxLEFT | wxRIGHT | wxBOTTOM, 6);
		props_panel_->SetSizer(ps);

		// Color Panel
		color_panel_ = new wxPanel(dock);
		color_panel_->SetBackgroundColour(kPanelBodyBg);
		auto *cs = new wxBoxSizer(wxVERTICAL);
		auto *c_top = new wxBoxSizer(wxHORIZONTAL);
		col_preview_ = new wxPanel(color_panel_, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(36, 26)), wxBORDER_SIMPLE);
		col_preview_->SetBackgroundColour(ToWx(opts_.fg));
		col_preview_->Bind(wxEVT_LEFT_DOWN, [this](wxMouseEvent&) {
			if (auto c = ShowPsColorPicker(this, _("Color Picker (Foreground Color)"), opts_.fg)) {
				opts_.fg = *c; SyncColorPanel(); toolbar_panel_->Refresh(false);
			}
		});
		col_hex_lbl_ = new wxStaticText(color_panel_, wxID_ANY, "#000000");
		col_hex_lbl_->SetForegroundColour(kTextPrimary);
		auto *pick_btn = new EditorButton(color_panel_, wxID_ANY, _("Color Picker..."), ButtonStyle::Tool);
		pick_btn->SetBackgroundColour(kInputBg); pick_btn->SetForegroundColour(kTextPrimary);
		pick_btn->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
			if (auto c = ShowPsColorPicker(this, _("Color Picker (Foreground Color)"), opts_.fg)) {
				opts_.fg = *c; SyncColorPanel(); toolbar_panel_->Refresh(false);
			}
		});
		c_top->Add(col_preview_, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
		c_top->Add(col_hex_lbl_, 1, wxALIGN_CENTER_VERTICAL);
		c_top->Add(pick_btn, 0);
		cs->Add(c_top, 0, wxEXPAND | wxALL, 8);

		auto make_col_sl = [&](char const *lbl, EditorSlider *&sl) {
			auto *r = new wxBoxSizer(wxHORIZONTAL);
			auto *l = new wxStaticText(color_panel_, wxID_ANY, lbl); l->SetForegroundColour(kTextPrimary);
			sl = new EditorSlider(color_panel_, 0, 0, 255);
			sl->Bind(wxEVT_SLIDER, [this](wxCommandEvent&) {
				if (syncing_ui_) return;
				opts_.fg = {
					static_cast<uint8_t>(col_r_sl_->GetValue()),
					static_cast<uint8_t>(col_g_sl_->GetValue()),
					static_cast<uint8_t>(col_b_sl_->GetValue()), 255
				};
				SyncColorPanel();
				toolbar_panel_->Refresh(false);
			});
			r->Add(l, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 6);
			r->Add(sl, 1, wxALIGN_CENTER_VERTICAL);
			cs->Add(r, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, 4);
		};
		make_col_sl("R", col_r_sl_);
		make_col_sl("G", col_g_sl_);
		make_col_sl("B", col_b_sl_);

		// Quick Photoshop Swatches grid
		auto *sw_grid = new wxGridSizer(2, 8, 2, 2);
		static constexpr RGBA kSwatches[16] = {
			{0,0,0,255}, {255,255,255,255}, {230,35,35,255}, {255,140,0,255},
			{255,230,0,255}, {40,190,60,255}, {0,185,240,255}, {30,90,235,255},
			{145,50,220,255}, {240,60,160,255}, {128,128,128,255}, {192,192,192,255},
			{130,65,25,255}, {255,205,175,255}, {20,60,120,255}, {20,100,60,255}
		};
		for (auto const& sw : kSwatches) {
			auto *p = new wxPanel(color_panel_, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(24, 18)), wxBORDER_SIMPLE);
			p->SetBackgroundColour(ToWx(sw));
			p->Bind(wxEVT_LEFT_DOWN, [this, sw](wxMouseEvent&) {
				opts_.fg = sw; SyncColorPanel(); toolbar_panel_->Refresh(false);
			});
			sw_grid->Add(p, 0);
		}
		cs->Add(sw_grid, 0, wxALIGN_CENTER_HORIZONTAL | wxALL, 6);
		color_panel_->SetSizer(cs);

		top_stack->Add(history_panel_, 1, wxEXPAND);
		top_stack->Add(props_panel_, 1, wxEXPAND);
		top_stack->Add(color_panel_, 1, wxEXPAND);
		inspector_ = new InspectorPanel(dock, *canvas_, [this] { SyncColorPanel(); toolbar_panel_->Refresh(false); });
		top_stack->Add(inspector_, 1, wxEXPAND);
		swatches_panel_ = BuildSwatchesPanel(dock, opts_, to_wx(request_.user_dir), [this] {
			SyncColorPanel();
			toolbar_panel_->Refresh(false);
		});
		top_stack->Add(swatches_panel_, 1, wxEXPAND);
		ds->Add(top_stack, 46, wxEXPAND);

		auto *div = new wxPanel(dock, wxID_ANY, wxDefaultPosition, wxSize(-1, 3));
		div->SetBackgroundColour(kPanelBorder);
		ds->Add(div, 0, wxEXPAND);

		// ---------- BOTTOM GROUP: Layers | Channels | Paths ----------
		bot_right_tabs_ = MakeDarkTabStrip(dock, {_("Layers"), _("Channels"), _("Paths")},
			&bot_right_tab_, [this]() { UpdateRightTabs(); });
		ds->Add(bot_right_tabs_, 0, wxEXPAND);

		auto *bot_stack = new wxBoxSizer(wxVERTICAL);

		// Layers Panel
		layers_panel_ = new wxPanel(dock);
		layers_panel_->SetBackgroundColour(kPanelBodyBg);
		auto *ls = new wxBoxSizer(wxVERTICAL);

		auto *filters = new wxBoxSizer(wxHORIZONTAL);
		wxArrayString kinds;
		kinds.Add(_("Kind"));
		kinds.Add(_("Pixels"));
		kinds.Add(_("Layer Style"));
		kinds.Add(_("Type"));
		kinds.Add(_("Layer Mask"));
		kinds.Add(_("Layer Groups"));
		auto *kind = new EditorChoice(layers_panel_, kinds, FromDIP(wxSize(76, 20)));
		filters->Add(kind, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));
		wxBitmap icons[] = {
			MakeSvgIcon(R"(<rect x="2" y="4" width="20" height="16" fill="none" stroke="#ccc" stroke-width="2"/><path d="M4 17l6-7 5 5 2-2 4 4z" fill="#ccc"/><circle cx="17" cy="9" r="2" fill="#ccc"/>)", FromDIP(13)),
			MakeSvgIcon(R"(<circle cx="12" cy="12" r="9" fill="none" stroke="#ddd" stroke-width="2"/><path d="M5 19L19 5A9 9 0 0 1 5 19" fill="#ddd"/>)", FromDIP(13)),
			MakeToolIcon(ToolId::TypeHorizontal, FromDIP(14)), MakeLayerMaskIcon(FromDIP(14)), MakeLayerGroupIcon(FromDIP(14))
		};
		for (int i = 1; i <= 5; ++i) {
			auto *filter = IconButton(layers_panel_, icons[i-1], kinds[i], wxSize(21, 20));
			filter->Bind(wxEVT_BUTTON, [this, kind, i](wxCommandEvent&) {
				layer_filter_ = layer_filter_ == i ? 0 : i;
				kind->SetSelection(layer_filter_);
				selected_layer_ids_.clear();
				canvas_->SetSelectedLayerIds(selected_layer_ids_);
				layers_scroll_y_ = 0;
				layers_list_canvas_->Refresh(false);
			});
			filters->Add(filter, 0, wxALIGN_CENTER_VERTICAL);
		}
		kind->Bind(wxEVT_COMBOBOX, [this, kind](wxCommandEvent&) {
			layer_filter_ = kind->GetSelection();
			selected_layer_ids_.clear();
			canvas_->SetSelectedLayerIds(selected_layer_ids_);
			layers_scroll_y_ = 0;
			layers_list_canvas_->Refresh(false);
		});
		ls->Add(filters, 0, wxEXPAND | wxLEFT | wxTOP, FromDIP(4));

		auto *l_row1 = new wxBoxSizer(wxHORIZONTAL);
		wxArrayString bm_names;
		for (int i = 0; i < static_cast<int>(BlendMode::Count); ++i)
			bm_names.Add(BlendModeName(static_cast<BlendMode>(i)));
		blend_choice_ = new EditorChoice(layers_panel_, bm_names, FromDIP(wxSize(116, 22)));
		blend_choice_->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) {
			if (syncing_ui_ || !Doc() || !Doc()->ActiveLayer()) return;
			auto mode = static_cast<BlendMode>(blend_choice_->GetSelection());
			if (!FinishTransform()) return;
			SetLayerProperty(&Layer::blend_mode, mode, "Blend Mode");
		});
		auto percentage = [&](wxBoxSizer *row, wxString const& label, int Layer::*property, std::string const& action) {
			auto *title = new wxStaticText(layers_panel_, wxID_ANY, label);
			title->SetForegroundColour(kTextMuted);
			auto *field = new EditorNumber(layers_panel_, 0, 100, 100, wxSize(62, 22), "%");
			field->Bind(wxEVT_SPINCTRL, [this, property, action](wxSpinEvent& e) {
				auto *d = Doc();
				if (syncing_ui_ || !d || !d->ActiveLayer() || !FinishTransform()) return;
				SetLayerProperty(property, e.GetPosition(), action);
			});
			row->Add(title, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(3));
			row->Add(field, 0, wxALIGN_CENTER_VERTICAL);
			return field;
		};
		l_row1->Add(blend_choice_, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(5));
		opacity_spin_ = percentage(l_row1, _("Opacity:"), &Layer::opacity, "Opacity");
		ls->Add(l_row1, 0, wxEXPAND | wxLEFT | wxTOP, FromDIP(4));
		auto *l_row2 = new wxBoxSizer(wxHORIZONTAL);
		auto *lk_lbl = new wxStaticText(layers_panel_, wxID_ANY, _("Lock:"));
		lk_lbl->SetForegroundColour(kTextMuted);
		l_row2->Add(lk_lbl, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 4);
		auto lock = [&](wxString const& tip, wxBitmap const& icon, bool Layer::*property) {
			auto *b = IconButton(layers_panel_, icon, tip, wxSize(23, 22));
			b->Bind(wxEVT_BUTTON, [this, property](wxCommandEvent&) {
				if (!FinishTransform()) return;
				auto *d = Doc();
				auto *l = d ? d->ActiveLayer() : nullptr;
				if (!l || l->is_reference) return;
				SetLayerProperty(property, !(l->*property), "Lock Layer");
			});
			l_row2->Add(b, 0, wxALIGN_CENTER_VERTICAL);
			return b;
		};
		lock_trans_btn_ = lock(_("Lock Transparent Pixels"), MakeLockTransparentIcon(FromDIP(13)), &Layer::lock_transparent);
		lock_px_btn_ = lock(_("Lock Image Pixels"), MakeLockPixelsIcon(FromDIP(14)), &Layer::lock_pixels);
		lock_pos_btn_ = lock(_("Lock Position"), MakeLockPositionIcon(FromDIP(13)), &Layer::lock_position);
		lock_all_btn_ = lock(_("Lock All"), MakeLockIcon(true, FromDIP(13)), &Layer::lock_all);
		l_row2->AddSpacer(FromDIP(7));
		fill_spin_ = percentage(l_row2, _("Fill:"), &Layer::fill_opacity, "Fill Opacity");
		ls->Add(l_row2, 0, wxEXPAND | wxALL, FromDIP(4));

		// Custom-drawn Photoshop Layer List (top layer first)
		layers_list_canvas_ = new wxPanel(layers_panel_);
		layers_list_canvas_->SetBackgroundStyle(wxBG_STYLE_PAINT);
		int row_h = FromDIP(50);
		auto eye = MakeEyeIcon(true, FromDIP(14));
		auto folder = MakeLayerGroupIcon(FromDIP(20));
		auto lock_icon = MakeLockIcon(true, FromDIP(13));
		layers_list_canvas_->Bind(wxEVT_PAINT, [this, row_h, eye, folder, lock_icon](wxPaintEvent&) {
			wxAutoBufferedPaintDC dc(layers_list_canvas_);
			wxSize sz = layers_list_canvas_->GetClientSize();
			dc.SetBrush(wxBrush(kPanelBodyBg));
			dc.SetPen(*wxTRANSPARENT_PEN);
			dc.DrawRectangle(0, 0, sz.x, sz.y);
			auto *d = Doc();
			if (!d) return;

			dc.SetFont(EditorFont(this, 11));
			auto displayed = DisplayedLayers();
			int n = static_cast<int>(displayed.size());
			layers_scroll_y_ = std::clamp(layers_scroll_y_, 0, std::max(0, n * row_h - sz.y));
			for (int disp = 0; disp < n; ++disp) {
				int idx = displayed[disp].index;
				int y = disp * row_h - layers_scroll_y_;
				if (y + row_h < 0 || y > sz.y) continue;
				auto const& l = d->layers[static_cast<size_t>(idx)];
				bool active = (idx == d->active_layer);

				dc.SetBrush(wxBrush(active || LayerSelected(l.id) ? kPanelRowSel : kPanelBodyBg));
				dc.SetPen(*wxTRANSPARENT_PEN);
				dc.DrawRectangle(FromDIP(25), y, sz.x - FromDIP(38), row_h);
				dc.SetPen(wxPen(kPanelBorder, 1));
				dc.DrawLine(0, y + row_h - 1, sz.x, y + row_h - 1);

				// Eye column
				wxRect eye_rc(0, y, FromDIP(26), row_h);
				dc.DrawLine(eye_rc.GetRight(), y, eye_rc.GetRight(), y + row_h);
				if (l.visible) {
					dc.DrawBitmap(eye, eye_rc.x + (eye_rc.width - eye.GetWidth()) / 2,
						y + (row_h - eye.GetHeight()) / 2, true);
				}

				int tx = FromDIP(27) + displayed[disp].indent, ty = y + FromDIP(12), tw = FromDIP(44), th = FromDIP(26);
				if (l.clipped) {
					dc.SetPen(wxPen(kTextPrimary, FromDIP(1)));
					int cx = tx - FromDIP(7), cy = y + row_h / 2;
					dc.DrawLine(cx, cy - FromDIP(4), cx, cy + FromDIP(3));
					dc.DrawLine(cx, cy + FromDIP(3), cx + FromDIP(5), cy + FromDIP(3));
					dc.DrawLine(cx + FromDIP(2), cy, cx + FromDIP(5), cy + FromDIP(3));
				}
				if (l.is_group) {
					int x = tx + FromDIP(8), cy = y + row_h / 2, side = FromDIP(4);
					dc.SetPen(wxPen(kTextPrimary, FromDIP(1)));
					if (l.group_expanded) {
						dc.DrawLine(x - side, cy - side / 2, x, cy + side / 2);
						dc.DrawLine(x, cy + side / 2, x + side, cy - side / 2);
					}
					else {
						dc.DrawLine(x - side / 2, cy - side, x + side / 2, cy);
						dc.DrawLine(x + side / 2, cy, x - side / 2, cy + side);
					}
					dc.DrawBitmap(folder, tx + FromDIP(19), cy - folder.GetHeight() / 2, true);
				}
				else {
					DrawThumbnail(dc, l, wxRect(tx, ty, tw, th));
					dc.SetBrush(*wxTRANSPARENT_BRUSH);
					dc.SetPen(wxPen((active && !d->editing_mask) ? *wxWHITE : kPanelBorder, 1));
					dc.DrawRectangle(tx-1, ty-1, tw+2, th+2);
				}
				int name_x = tx + tw + FromDIP(8);
				if (l.has_mask) {
					int mw = FromDIP(32);
					DrawThumbnail(dc, l, wxRect(name_x, ty, mw, th), true);
					dc.SetPen(wxPen((active && d->editing_mask) ? *wxWHITE : kPanelBorder, 1));
					dc.DrawRectangle(name_x-1, ty-1, mw+2, th+2);
					if (!l.mask_enabled) {
						dc.SetPen(wxPen(wxColour(231, 56, 48), FromDIP(2)));
						dc.DrawLine(name_x, ty, name_x + mw, ty + th);
						dc.DrawLine(name_x + mw, ty, name_x, ty + th);
					}
					name_x += mw + FromDIP(8);
				}
				dc.SetTextForeground(l.is_reference ? wxColour(0x9A, 0xC8, 0xFF) :
					(d->IsLayerVisibleInHierarchy(idx) ? kTextPrimary : kTextMuted));
				dc.DrawText(wxControl::Ellipsize(to_wx(l.name), dc, wxELLIPSIZE_END, std::max(0, sz.x-name_x-FromDIP(40))), name_x, y + (row_h - dc.GetCharHeight()) / 2);

				// Right-side badges: fx / lock
				int rx = sz.x - FromDIP(22);
				if (l.lock_all || l.lock_pixels || l.lock_position || l.lock_transparent) {
					dc.DrawBitmap(lock_icon, rx, y + (row_h - lock_icon.GetHeight()) / 2, true);
					rx -= FromDIP(20);
				}
				if (l.effects.HasAnyActive()) {
					dc.SetTextForeground(kTextMuted);
					dc.DrawText("fx", rx, y + (row_h - dc.GetCharHeight()) / 2);
				}
			}
			if (layer_drag_.target >= 0) {
				dc.SetBrush(*wxTRANSPARENT_BRUSH);
				dc.SetPen(wxPen(kAccentBlueHover, FromDIP(2)));
				auto const& marker = layer_drag_.marker;
				if (layer_drag_.placement == LayerDrop::Inside) dc.DrawRectangle(marker);
				else dc.DrawLine(marker.x, marker.y, marker.GetRight(), marker.y);
			}
		});
		layers_list_canvas_->Bind(wxEVT_LEFT_DOWN, [this, row_h](wxMouseEvent& ev) {
			if (!FinishTransform()) return;
			auto *d = Doc();
			if (!d) return;
			canvas_->SetFocus();
			auto displayed = DisplayedLayers();
			int n = static_cast<int>(displayed.size());
			int disp = (ev.GetY() + layers_scroll_y_) / row_h;
			if (disp < 0 || disp >= n) return;
			int idx = displayed[disp].index;
			auto& l = d->layers[static_cast<size_t>(idx)];
			if (ev.GetX() < FromDIP(26)) {
				l.visible = !l.visible;
				d->PushHistory("Layer Visibility");
				canvas_->RebuildComposite();
				SyncAllPanels();
				return;
			}
			int tx = FromDIP(27) + displayed[disp].indent;
			int ty = disp * row_h - layers_scroll_y_ + FromDIP(12);
			bool mask_hit = l.has_mask && wxRect(tx + FromDIP(52), ty, FromDIP(32), FromDIP(26)).Contains(ev.GetPosition());
			bool image_hit = !l.is_group && wxRect(tx, ty, FromDIP(44), FromDIP(26)).Contains(ev.GetPosition());
			if (ev.CmdDown() && (image_hit || mask_hit)) {
				SelectionOp op = ev.ShiftDown() ? SelectionOp::Add : SelectionOp::Replace;
				if (ev.AltDown()) op = ev.ShiftDown() ? SelectionOp::Intersect : SelectionOp::Subtract;
				LoadLayerSelection(*d, l, mask_hit, op);
				canvas_->RebuildSelectionOutline();
				canvas_->Refresh(false);
				SyncAllPanels();
				return;
			}
			if (mask_hit && ev.ShiftDown()) { ToggleLayerMask(*d, l); return; }
			if (l.is_group && ev.GetX() >= tx && ev.GetX() < tx + FromDIP(18)) {
				l.group_expanded = !l.group_expanded;
				selected_layer_ids_.clear();
				if (!l.group_expanded && d->active_layer >= d->LayerRangeStart(idx) && d->active_layer < idx)
					SelectLayerRow(*d, idx, false, false);
			}
			else {
				bool keep = !ev.ShiftDown() && !ev.ControlDown() && !mask_hit &&
					selected_layer_ids_.size() > 1 && LayerSelected(l.id);
				if (keep) d->active_layer = idx;
				else SelectLayerRow(*d, idx, ev.ShiftDown(), ev.ControlDown());
				d->editing_mask = d->active_layer == idx && mask_hit;
				if (!l.is_reference && !ev.ShiftDown() && !ev.ControlDown() && !layers_list_canvas_->HasCapture()) {
					layer_drag_.id = l.id;
					layer_drag_.start = ev.GetPosition();
					layer_drag_.select_on_click = keep;
					layers_list_canvas_->CaptureMouse();
				}
			}
			canvas_->Refresh(false);
			SyncAllPanels();
		});
		layers_list_canvas_->Bind(wxEVT_MOTION, [this, row_h](wxMouseEvent& ev) {
			if (layers_list_canvas_->HasCapture() && ev.LeftIsDown()) UpdateLayerDrag(ev.GetPosition(), row_h);
		});
		layers_list_canvas_->Bind(wxEVT_MOUSE_CAPTURE_LOST, [this](wxMouseCaptureLostEvent&) {
			layer_drag_ = {};
			layers_list_canvas_->Refresh(false);
		});
		layers_list_canvas_->Bind(wxEVT_LEFT_UP, [this, row_h](wxMouseEvent& ev) {
			if (!layers_list_canvas_->HasCapture()) return;
			UpdateLayerDrag(ev.GetPosition(), row_h);
			auto drag = layer_drag_;
			layer_drag_ = {};
			layers_list_canvas_->ReleaseMouse();
			auto *d = Doc();
			if (!d || !d->ActiveLayer() || d->ActiveLayer()->id != drag.id) return;
			if (drag.select_on_click) {
				SelectLayerRow(*d, d->active_layer, false, false);
				SyncAllPanels();
				canvas_->Refresh(false);
			}
			else if (drag.target >= 0 && d->MoveLayers(selected_layer_ids_, drag.target, drag.placement)) {
				canvas_->RebuildComposite();
				SyncAllPanels();
			}
		});
		layers_list_canvas_->Bind(wxEVT_LEFT_DCLICK, [this, row_h](wxMouseEvent& ev) {
			if (ev.GetX() < FromDIP(26) || !FinishTransform()) return;
			auto rows = DisplayedLayers();
			int disp = (ev.GetY() + layers_scroll_y_) / row_h;
			if (disp < 0 || disp >= static_cast<int>(rows.size())) return;
			auto row = rows[disp];
			if (Doc()->active_layer != row.index) return;
			if (Doc()->layers[row.index].is_group && ev.GetX() < FromDIP(45) + row.indent) return;
			auto const& layer = Doc()->layers[row.index];
			if (ev.GetX() < FromDIP(71) + row.indent) {
				if (layer.IsParametric()) { RunCommand(ID_EDIT_ADJUSTMENT_LAYER); return; }
				if (layer.text_meta.active) { RunCommand(EditTypeCommand); return; }
			}
			if (ev.GetX() > layers_list_canvas_->GetClientSize().x - FromDIP(46) && !layer.is_group)
				RunCommand(ID_LAYER_STYLE);
			else RunCommand(ID_LAYER_RENAME);
		});
		layers_list_canvas_->Bind(wxEVT_RIGHT_DOWN, [this, row_h](wxMouseEvent& ev) {
			if (layer_drag_.id || !FinishTransform()) return;
			auto *d = Doc();
			if (!d) return;
			canvas_->SetFocus();
			auto displayed = DisplayedLayers();
			int n = static_cast<int>(displayed.size());
			int disp = (ev.GetY() + layers_scroll_y_) / row_h;
			if (disp < 0 || disp >= n) return;
			int idx = displayed[disp].index;
			auto const& layer = d->layers[idx];
			if (!LayerSelected(layer.id)) SelectLayerRow(*d, idx, false, false);
			else {
				d->active_layer = idx;
				d->editing_mask = false;
			}
			canvas_->Refresh(false);
			SyncAllPanels();
			EditorMenu m;
			m.Append(ID_LAYER_GROUP, _("Group Layers") + "\tCtrl+G")->Enable(!layer.is_reference);
			if (layer.is_group) m.Append(ID_LAYER_UNGROUP, _("Ungroup Layers") + "\tShift+Ctrl+G");
			m.Append(ID_LAYER_DUP, selected_layer_ids_.size() > 1 ? _("Duplicate Layers") : _("Duplicate Layer"));
			m.Append(ID_LAYER_DELETE, selected_layer_ids_.size() > 1 ? _("Delete Selected Layers") : _("Delete Layer"))
				->Enable(!layer.lock_all && d->layers.size() > 1);
			m.Append(ID_LAYER_RENAME, _("Rename Layer..."));
			if (!layer.is_group && !layer.is_reference) {
				m.AppendSeparator();
				if (layer.IsParametric()) m.Append(ID_EDIT_ADJUSTMENT_LAYER, _("Edit Contents..."));
				if (layer.text_meta.active) m.Append(EditTypeCommand, _("Edit Text..."));
				if (d->CanToggleClippingMask(idx)) m.Append(ID_TOGGLE_CLIPPING_MASK,
					layer.clipped ? _("Release Clipping Mask") : _("Create Clipping Mask"));
				if (!layer.IsAdjustment()) AppendStyleMenu(m, &layer);
				if (!layer.has_mask) m.Append(ID_LAYER_MASK_REVEAL, _("Add Layer Mask"));
				else {
					m.Append(ID_LAYER_MASK_TOGGLE, layer.mask_enabled ? _("Disable Layer Mask") : _("Enable Layer Mask"))->Enable(!layer.lock_all);
					if (!layer.IsParametric()) m.Append(ID_LAYER_MASK_APPLY, _("Apply Layer Mask"));
					m.Append(ID_LAYER_MASK_DELETE, _("Delete Layer Mask"));
				}
			}
			m.AppendSeparator();
			AppendArrangeCommands(m, d, selected_layer_ids_);
			AppendLayerUtilities(m, d, selected_layer_ids_);
			AppendMergeCommand(m, d, selected_layer_ids_);
			m.Append(ID_LAYER_FLATTEN, _("Flatten Image"));
			shortcuts_.Apply(m);
			layers_list_canvas_->PopupMenu(&m, ev.GetPosition());
		});
		layers_list_canvas_->Bind(wxEVT_MOUSEWHEEL, [this, row_h](wxMouseEvent& ev) {
			auto *d = Doc();
			if (!d) return;
			int max_s = std::max(0, static_cast<int>(DisplayedLayers().size()) * row_h - layers_list_canvas_->GetClientSize().y);
			layers_scroll_y_ = std::clamp(layers_scroll_y_ - (ev.GetWheelRotation() > 0 ? row_h : -row_h), 0, max_s);
			layers_list_canvas_->Refresh(false);
		});
		ls->Add(layers_list_canvas_, 1, wxEXPAND);

		auto *l_foot = new wxPanel(layers_panel_, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(-1, 21)));
		l_foot->SetBackgroundColour(kPanelBodyBg);
		auto *lfs = new wxBoxSizer(wxHORIZONTAL);
		auto add_action = [&](wxBitmap const& icon, wxString const& tip, int cmd_id) {
			auto *b = IconButton(l_foot, icon, tip, wxSize(21, 19));
			b->Bind(wxEVT_BUTTON, [this, cmd_id](wxCommandEvent&) {
				wxCommandEvent e(wxEVT_MENU, cmd_id);
				OnMenuCommand(e);
			});
			lfs->Add(b, 0, wxALIGN_CENTER_VERTICAL);
		};
		lfs->AddStretchSpacer();
		add_action(MakeLayerUpIcon(FromDIP(13)), _("Bring layer forward"), ID_LAYER_MOVE_UP);
		add_action(MakeLayerDownIcon(FromDIP(13)), _("Send layer backward"), ID_LAYER_MOVE_DOWN);
		auto *fx = new EditorButton(l_foot, wxID_ANY, "fx", ButtonStyle::Flat, wxSize(21, 19));
		fx->SetToolTip(_("Add a layer style"));
		fx->SetFont(GetFont().Italic().Bold());
		fx->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { wxCommandEvent e(wxEVT_MENU, ID_LAYER_STYLE); OnMenuCommand(e); });
		lfs->Add(fx, 0, wxALIGN_CENTER_VERTICAL);
		add_action(MakeLayerMaskIcon(FromDIP(14)), _("Add layer mask"), ID_LAYER_MASK_REVEAL);
		auto *adjust = IconButton(l_foot, icons[1], _("Adjustments"), wxSize(21, 19));
		adjust->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
			EditorMenu menu;
			AppendNewAdjustmentCommands(menu, Doc());
			PopupMenu(&menu);
		});
		lfs->Add(adjust, 0, wxALIGN_CENTER_VERTICAL);
		add_action(MakeLayerGroupIcon(FromDIP(14)), _("Create a new group"), ID_LAYER_NEW_GROUP);
		add_action(MakeLayerAddIcon(FromDIP(14)), _("Create a new layer"), ID_LAYER_NEW);
		add_action(MakeLayerTrashIcon(FromDIP(14)), _("Delete layer"), ID_LAYER_DELETE);
		lfs->AddSpacer(FromDIP(13));
		l_foot->SetSizer(lfs);
		ls->Add(l_foot, 0, wxEXPAND);
		layers_panel_->SetSizer(ls);

		auto document = [this] { return Doc(); };
		auto finish = [this] { return FinishTransform(); };
		auto refresh = [this] {
			canvas_->RebuildComposite();
			canvas_->RebuildSelectionOutline();
			SyncAllPanels();
		};
		channels_panel_ = BuildChannelsPanel(dock, document, finish, refresh);
		paths_panel_ = BuildPathsPanel(dock, document, opts_, finish, refresh);

		bot_stack->Add(layers_panel_, 1, wxEXPAND);
		bot_stack->Add(channels_panel_, 1, wxEXPAND);
		bot_stack->Add(paths_panel_, 1, wxEXPAND);
		ds->Add(bot_stack, 54, wxEXPAND);

		dock->SetSizer(ds);
		UpdateRightTabs();
		return dock;
	}

	// ========================================================================
	// Build editor workspace
	// ========================================================================
	wxPanel *BuildEditorWorkspace() {
		editor_panel_ = new wxPanel(this);
		editor_panel_->SetBackgroundColour(kPasteboardBg);
		auto *root = new wxBoxSizer(wxVERTICAL);

		// 1. Options Bar (Home icon + dynamic tool options + Save & Embed button)
		options_bar_ = new wxPanel(editor_panel_, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(-1, 35)));
		options_bar_->SetBackgroundColour(kOptionsBarBg);
		auto *obs = new wxBoxSizer(wxHORIZONTAL);

		auto *home_btn = IconButton(options_bar_, MakeHomeIcon(FromDIP(20)), _("Home Screen"), wxSize(34, 25));
		home_btn->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { SwitchToHome(true); });
		obs->Add(home_btn, 0, wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, FromDIP(5));
		options_dynamic_sizer_ = new wxBoxSizer(wxHORIZONTAL);
		obs->Add(options_dynamic_sizer_, 1, wxALIGN_CENTER_VERTICAL);
		auto action = [&](char const *svg, wxString const& tip, int command) {
			auto *button = IconButton(options_bar_, MakeSvgIcon(svg, FromDIP(19)), tip, wxSize(27, 25));
			button->Bind(wxEVT_BUTTON, [this, command](wxCommandEvent&) {
				wxCommandEvent event(wxEVT_MENU, command);
				OnMenuCommand(event);
			});
			obs->Add(button, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(3));
		};
		action(R"(<path d="M3 10l6-6v4c8 0 11 4 12 11-4-5-8-6-12-6v4z" fill="#dcdcdc"/>)", _("Undo") + " (Ctrl+Z)", ID_EDIT_UNDO);
		action(ToolSvgPaths(ToolId::Zoom), _("Discover") + " (Ctrl+F)", ID_HELP_SEARCH);
		action(R"(<path d="M9 3h6l1 3 4 1 2 5-3 3v4l-5 3-3-2-4 1-4-4 1-4-2-3 3-5z" fill="none" stroke="#ddd" stroke-width="1.6"/><circle cx="12" cy="12" r="3.5" fill="#ddd"/>)", _("ASS Embed Settings"), ID_WIN_PROPS);
		action(R"(<path d="M4 3h13l4 4v14H3V3zM7 3v7h9V3M7 21v-7h10v7" stroke="#ddd" stroke-width="1.8" fill="none"/>)", _("Save & Embed (Ctrl+S)"), ID_FILE_SAVE_EMBED);
		obs->AddSpacer(FromDIP(8));
		options_bar_->SetSizer(obs);
		root->Add(options_bar_, 0, wxEXPAND);

		// 2. Main Middle Area: Left Toolbar | Center (Doc Tabs + Canvas + Status) | Right Dock
		auto *mid = new wxBoxSizer(wxHORIZONTAL);
		toolbar_panel_ = BuildToolbar();
		mid->Add(toolbar_panel_, 0, wxEXPAND);

		auto *center = new wxBoxSizer(wxVERTICAL);

		// Document Tab Strip
		doc_tabs_panel_ = new wxPanel(editor_panel_, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(-1, 27)));
		doc_tabs_panel_->SetBackgroundStyle(wxBG_STYLE_PAINT);
		struct TabHit { wxRect rect; wxRect close_rc; int idx; };
		auto tab_hits = std::make_shared<std::vector<TabHit>>();
		doc_tabs_panel_->Bind(wxEVT_PAINT, [this, tab_hits](wxPaintEvent&) {
			wxAutoBufferedPaintDC dc(doc_tabs_panel_);
			wxSize sz = doc_tabs_panel_->GetClientSize();
			dc.SetBrush(wxBrush(kDocTabBarBg)); dc.SetPen(*wxTRANSPARENT_PEN);
			dc.DrawRectangle(0, 0, sz.x, sz.y);
			tab_hits->clear();
			dc.SetFont(EditorFont(this, 11));
			if (docs_.empty() || active_doc_ < 0 || sz.x < FromDIP(42)) return;
			int max_width = std::min(FromDIP(264), sz.x);
			auto label = [&](int index) {
				auto const& d = docs_[index];
				double zoom = index == active_doc_ ? canvas_->GetZoom() : (d.viewport ? d.viewport->zoom : 1.0);
				auto layer = d.ActiveLayer() ? to_wx(d.ActiveLayer()->name) : wxString();
				auto scale = wxString::Format(" @ %d%%", wxRound(zoom * 100));
				int room = max_width - FromDIP(34) - dc.GetTextExtent(scale).x;
				auto info = wxString::Format(" (%s, RGB/8)", layer);
				if (dc.GetTextExtent(info).x > room / 2) info = " (RGB/8)";
				if (dc.GetTextExtent(info).x > room / 2) info.clear();
				int available = std::max(1, room - dc.GetTextExtent(info).x);
				return wxControl::Ellipsize(to_wx(d.name), dc, wxELLIPSIZE_MIDDLE, available) + scale + info;
			};
			auto width = [&](wxString const& text) { return dc.GetTextExtent(text).x + FromDIP(34); };
			int first_tab = active_doc_;
			int remaining = sz.x - width(label(active_doc_));
			for (int i = active_doc_ - 1; i >= 0; --i) {
				remaining -= width(label(i));
				if (remaining < 0) break;
				first_tab = i;
			}
			int x = 0;
			for (int i = first_tab; i < static_cast<int>(docs_.size()) && x < sz.x; ++i) {
				auto lbl = label(i);
				int w = width(lbl);
				wxRect rc(x, 0, w, sz.y);
				wxRect close_rc(rc.GetRight() - FromDIP(20), FromDIP(4), FromDIP(16), sz.y - FromDIP(8));
				tab_hits->push_back({rc, close_rc, i});
				bool act = i == active_doc_;
				dc.SetBrush(wxBrush(act ? kDocTabActiveBg : kDocTabBarBg));
				dc.SetPen(wxPen(kPanelBorder, 1));
				dc.DrawRectangle(rc);
				dc.SetTextForeground(act ? kTextPrimary : kTextMuted);
				dc.DrawText(lbl, rc.x + FromDIP(8), (sz.y - dc.GetCharHeight()) / 2);
				dc.DrawText(wxString::FromUTF8("\xC3\x97"), close_rc.x + FromDIP(3), (sz.y - dc.GetCharHeight()) / 2);
				x += w;
			}
		});
		doc_tabs_panel_->Bind(wxEVT_LEFT_DOWN, [this, tab_hits](wxMouseEvent& ev) {
			for (auto const& th : *tab_hits) {
				if (th.close_rc.Contains(ev.GetPosition())) { CloseDoc(th.idx); return; }
				if (th.rect.Contains(ev.GetPosition()) && th.idx != active_doc_) { ActivateDoc(th.idx); return; }
			}
		});
		doc_tabs_panel_->Bind(wxEVT_MOUSEWHEEL, [this](wxMouseEvent& ev) {
			CycleDoc(ev.GetWheelRotation() > 0);
		});
		doc_tabs_panel_->Bind(wxEVT_MIDDLE_UP, [this, tab_hits](wxMouseEvent& ev) {
			for (auto const& th : *tab_hits) {
				if (th.rect.Contains(ev.GetPosition())) { CloseDoc(th.idx); return; }
			}
		});
		doc_tabs_panel_->Bind(wxEVT_RIGHT_UP, [this](wxMouseEvent& ev) {
			EditorMenu menu;
			for (int i = 0; i < static_cast<int>(docs_.size()); ++i) {
				wxString name = to_wx(docs_[i].name);
				name.Replace("&", "&&");
				menu.AppendCheckItem(i + 1, name)->Check(i == active_doc_);
			}
			int id = doc_tabs_panel_->GetPopupMenuSelectionFromUser(menu, ev.GetPosition());
			if (id > 0 && id - 1 != active_doc_) ActivateDoc(id - 1);
		});
		center->Add(doc_tabs_panel_, 0, wxEXPAND);

		// Canvas Viewport
		PsCanvasPanel::Callbacks cbs;
		cbs.on_document_changed = [this]() {
			SyncAllPanels();
		};
		cbs.on_view_tool = [this](ToolId tool) { SelectTool(tool); };
		cbs.on_brush_picker = [this](wxPoint position) {
			if (Doc() && ShowBrushPicker(this, position, opts_.brush, to_wx(request_.user_dir))) QueueOptionsRefresh();
			canvas_->SetFocus();
		};
		cbs.on_command = [this](int id) { RunCommand(id); };
		cbs.on_select_layer = [this](int index, bool toggle) {
			auto *d = Doc();
			if (!d || index < 0 || index >= static_cast<int>(d->layers.size())) return;
			SelectLayerRow(*d, index, false, toggle);
			SyncAllPanels();
		};
		cbs.on_options_changed = [this] { QueueOptionsRefresh(); };
		cbs.on_gradient_committed = [this](bool create) {
			if (Doc()) actions_.RecordGradient(*Doc(), create);
		};
		cbs.on_viewport_changed = [this] { if (inspector_) inspector_->RefreshViewport(); };
		cbs.on_color_changed = [this]() { SyncColorPanel(); toolbar_panel_->Refresh(false); };
		cbs.on_cursor_moved = [this](int cx, int cy) {
			if (inspector_) inspector_->UpdatePointer(cx, cy);
			if (status_dim_lbl_ && show_coordinates_)
				status_dim_lbl_->SetLabel(wxString::Format("X: %d  Y: %d", cx, cy));
		};
		cbs.on_zoom_changed = [this](double z) {
			if (inspector_) inspector_->RefreshViewport();
			if (status_zoom_lbl_)
				status_zoom_lbl_->SetLabel(wxString::Format("%d%%", static_cast<int>(std::lround(z * 100.0))));
			if (doc_tabs_panel_) doc_tabs_panel_->Refresh(false);
		};
		cbs.on_transform_state_changed = [this] {
			if (transform_bar_ && canvas_->IsFreeTransformActive()) transform_bar_->Sync();
			else CallAfter([this] {
				if (canvas_->IsFreeTransformActive() != (transform_bar_ != nullptr)) RebuildOptionsBar();
			});
		};
		cbs.on_files_dropped = [this](std::vector<wxString> const& f) { OnFilesDropped(f); };
		canvas_ = new PsCanvasPanel(editor_panel_, &opts_, std::move(cbs));
		actions_.SetCanvas(canvas_);
		// Handle messages sent directly to the focused canvas as well as char hooks.
		canvas_->Bind(wxEVT_KEY_DOWN, &PsImageEmbedDialog::OnCharHook, this);
		canvas_->Bind(wxEVT_KEY_UP, [this](wxKeyEvent& e) { canvas_->HandleKeyUp(e); e.Skip(); });
		auto *viewport = new wxBoxSizer(wxHORIZONTAL);
		viewport->Add(canvas_, 1, wxEXPAND);
		viewport->Add(canvas_->CreateScrollBar(editor_panel_, true), 0, wxEXPAND);
		center->Add(viewport, 1, wxEXPAND);

		// Bottom Status Bar
		status_bar_ = new wxPanel(editor_panel_, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(-1, 19)));
		status_bar_->SetBackgroundColour(kStatusBarBg);
		auto *sbs = new wxBoxSizer(wxHORIZONTAL);
		status_zoom_lbl_ = new wxStaticText(status_bar_, wxID_ANY, "100%", wxDefaultPosition, FromDIP(wxSize(40, -1)));
		status_zoom_lbl_->SetForegroundColour(kTextPrimary);
		status_zoom_lbl_->SetToolTip(_("Click to fit on screen"));
		status_zoom_lbl_->Bind(wxEVT_LEFT_DOWN, [this](wxMouseEvent&) { if (canvas_) canvas_->FitToWindow(); });
		status_dim_lbl_ = new wxStaticText(status_bar_, wxID_ANY, "", wxDefaultPosition, FromDIP(wxSize(201, -1)), wxST_NO_AUTORESIZE);
		status_dim_lbl_->SetForegroundColour(kTextMuted);
		status_dim_lbl_->Bind(wxEVT_LEFT_DOWN, [this](wxMouseEvent&) {
			show_coordinates_ = !show_coordinates_;
			status_dim_lbl_->SetLabel(show_coordinates_ ? wxString("X: 0  Y: 0") : document_size_);
		});
		for (auto *label : {status_zoom_lbl_, status_dim_lbl_})
			label->SetFont(EditorFont(this, 11));
		sbs->Add(status_zoom_lbl_, 0, wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, 8);
		sbs->Add(status_dim_lbl_, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 16);
		sbs->Add(canvas_->CreateScrollBar(status_bar_, false), 1, wxEXPAND);
		sbs->AddSpacer(FromDIP(13));
		status_bar_->SetSizer(sbs);
		center->Add(status_bar_, 0, wxEXPAND);

		mid->Add(center, 1, wxEXPAND);
		right_dock_ = BuildRightDock();
		dock_rail_ = BuildDockRail();
		mid->Add(dock_rail_, 0, wxEXPAND);
		mid->Add(right_dock_, 0, wxEXPAND);
		root->Add(mid, 1, wxEXPAND);

		editor_panel_->SetSizer(root);
		RebuildOptionsBar();
		return editor_panel_;
	}

	// ========================================================================
	// UI Sync Helpers
	// ========================================================================
	void SyncColorPanel() {
		if (!col_r_sl_) return;
		if (opts_.active_tool == ToolId::Gradient && !opts_.gradient_custom && !opts_.editing_gradient_fill &&
			!transform_bar_ && canvas_ && !canvas_->EditableGradient()) QueueOptionsRefresh();
		syncing_ui_ = true;
		col_r_sl_->SetValue(opts_.fg.r);
		col_g_sl_->SetValue(opts_.fg.g);
		col_b_sl_->SetValue(opts_.fg.b);
		col_hex_lbl_->SetLabel(wxString::Format("#%02X%02X%02X", opts_.fg.r, opts_.fg.g, opts_.fg.b));
		col_preview_->SetBackgroundColour(ToWx(opts_.fg));
		col_preview_->Refresh();
		if (swatches_panel_ && swatches_panel_->IsShownOnScreen()) swatches_panel_->Refresh(false);
		syncing_ui_ = false;
	}

	std::optional<TextMetadata> ActiveType() {
		auto *d = Doc();
		auto *layer = d ? d->ActiveLayer() : nullptr;
		if (!layer || !layer->text_meta.active || layer->IsLockedForPaint() || layer->lock_transparent || d->editing_mask)
			return {};
		return layer->text_meta;
	}

	void SyncLayerControls() {
		auto *d = Doc();
		auto *l = d ? d->ActiveLayer() : nullptr;
		syncing_ui_ = true;
		if (!transform_bar_ && opts_.active_tool == ToolId::Gradient && !opts_.editing_gradient_fill) QueueOptionsRefresh();
		if (!transform_bar_ && (opts_.active_tool == ToolId::TypeHorizontal || opts_.active_tool == ToolId::TypeVertical)
			&& shown_type_ != ActiveType())
			QueueOptionsRefresh();
		if (l) {
			if (shown_layer_id_ != l->id && layers_list_canvas_) {
				ShowActiveLayer(*d, *l);
				shown_layer_id_ = l->id;
			}
			bool editable = !l->is_reference && !l->is_group;
			bool locked = l->lock_all;
			if (selected_layer_ids_.size() == 1) selected_layer_ids_.clear();
			if (!selected_layer_ids_.empty()) {
				auto indices = d->LayerSelectionIndices(selected_layer_ids_);
				if (indices.size() < 2) selected_layer_ids_.clear();
				for (int i : indices) {
					editable &= !d->layers[i].is_group;
					locked |= d->layers[i].lock_all;
				}
			}
			blend_choice_->SetSelection(static_cast<int>(l->blend_mode));
			opacity_spin_->SetValue(l->opacity);
			fill_spin_->SetValue(l->fill_opacity);
			lock_trans_btn_->SetSelected(l->lock_transparent);
			lock_px_btn_->SetSelected(l->lock_pixels);
			lock_pos_btn_->SetSelected(l->lock_position);
			lock_all_btn_->SetSelected(l->lock_all);
			lock_all_btn_->Enable(editable);
			bool unlocked = editable && !locked;
			for (auto *b : {lock_trans_btn_, lock_px_btn_, lock_pos_btn_}) b->Enable(unlocked);
			blend_choice_->Enable(unlocked);
			opacity_spin_->Enable(unlocked);
			fill_spin_->Enable(unlocked);
		}
		if (canvas_) canvas_->SetSelectedLayerIds(selected_layer_ids_);
		syncing_ui_ = false;
		if (layers_list_canvas_) layers_list_canvas_->Refresh(false);
	}

	void SyncPropertiesPanel() {
		auto *d = Doc();
		if (!d) return;
		if (auto *l = d->ActiveLayer()) {
			prop_layer_info_->SetLabel(wxString::Format(_("Layer: %s\nPos: (%d, %d)   Size: %d x %d px"),
				to_wx(l->name), l->x, l->y, l->width, l->height));
		}
		if (prop_ref_frame_cb_ && has_video_frame_) {
			int ridx = d->FindReferenceLayer();
			prop_ref_frame_cb_->SetValue(ridx >= 0 && d->layers[static_cast<size_t>(ridx)].visible);
		}
		if (status_dim_lbl_) {
			document_size_ = wxString::Format(_("%d px x %d px (%d ppi)"), d->width, d->height, d->dpi);
			if (!show_coordinates_) status_dim_lbl_->SetLabel(document_size_);
			if (status_bar_) status_bar_->Layout();
		}
	}

	void SyncAllPanels() {
		SyncColorPanel();
		SyncLayerControls();
		SyncPropertiesPanel();
		if (canvas_) canvas_->SyncMeasureOptions();
		if (inspector_) inspector_->RefreshDocument();
		if (doc_tabs_panel_) doc_tabs_panel_->Refresh(false);
		if (history_list_canvas_ && Doc()) {
			int rows = std::max(1, (history_list_canvas_->GetSize().y - FromDIP(26)) / FromDIP(20));
			int index = Doc()->history_index;
			history_scroll_ = std::clamp(history_scroll_, std::max(0, index - rows + 1), std::max(0, index));
			history_list_canvas_->Refresh(false);
		}
		if (channels_panel_) channels_panel_->Refresh(false);
		if (paths_panel_) paths_panel_->Refresh(false);
	}

	// ========================================================================
	// Global Photoshop Keyboard Shortcuts
	// ========================================================================
	void SetPercentage(int digit, bool alternate) {
		auto *doc = Doc();
		auto *layer = doc ? doc->ActiveLayer() : nullptr;
		int *target = nullptr;
		switch (opts_.active_tool) {
			case ToolId::Brush: case ToolId::Pencil: case ToolId::Eraser:
			case ToolId::HistoryBrush: case ToolId::CloneStamp: case ToolId::SpotHeal:
			case ToolId::HealingBrush: case ToolId::ColorReplacement:
			case ToolId::MixerBrush: case ToolId::BackgroundEraser:
				target = alternate ? &opts_.brush.flow : &opts_.brush.opacity;
				break;
			case ToolId::PaintBucket: case ToolId::MagicEraser: target = &opts_.fill_opacity; break;
			case ToolId::Gradient:
				target = canvas_->EditableGradient() ? &layer->opacity : &opts_.grad_opacity;
				break;
			case ToolId::Blur: case ToolId::Sharpen: case ToolId::Smudge:
			case ToolId::AdjustmentBrush: case ToolId::Dodge: case ToolId::Burn: case ToolId::Sponge:
				target = &opts_.retouch_strength;
				break;
			default:
				if (!layer || layer->is_group || layer->is_reference || layer->lock_all) return;
				target = alternate ? &layer->fill_opacity : &layer->opacity;
		}
		auto now = std::chrono::steady_clock::now();
		int layer_id = layer ? layer->id : 0;
		bool pair = percentage_digit_ >= 0 && layer_id == percentage_layer_ && alternate == percentage_alternate_ &&
			now - percentage_time_ < std::chrono::milliseconds(900);
		int value = pair ? percentage_digit_ * 10 + digit : (digit ? 10 * digit : 100);
		percentage_digit_ = pair ? -1 : digit;
		percentage_time_ = now;
		percentage_layer_ = layer_id;
		percentage_alternate_ = alternate;
		bool layer_value = layer && (target == &layer->opacity || target == &layer->fill_opacity);
		if (layer_value && selected_layer_ids_.size() > 1 && opts_.active_tool != ToolId::Gradient) {
			if (opacity_spin_->IsEnabled()) SetLayerProperty(alternate ? &Layer::fill_opacity : &Layer::opacity,
				value, alternate ? "Fill Opacity" : "Opacity");
			return;
		}
		if (!layer_value) value = std::max(value, 1);
		if (*target == value) return;
		*target = value;
		if (layer_value) {
			doc->PushHistory(target == &layer->fill_opacity ? "Fill Opacity" : "Opacity");
			if (opts_.active_tool == ToolId::Gradient) actions_.RecordGradient(*doc, false);
			canvas_->RebuildComposite();
			SyncAllPanels();
		}
		else RebuildOptionsBar();
	}

	void RebuildAccelerators() {
		// Native edit controls can consume key messages before the dialog hook.
		// Scope accelerators to the editor so that Home and modal dialogs keep their keys.
		std::vector<wxAcceleratorEntry> shortcuts = {
			{wxACCEL_CMD, 'T', ID_EDIT_FREE_TRANSFORM},
			{wxACCEL_CMD | wxACCEL_ALT, 'T', ID_TRANSFORM_COPY},
			{wxACCEL_CMD | wxACCEL_SHIFT, 'T', ID_TRANSFORM_AGAIN},
			{wxACCEL_CMD | wxACCEL_SHIFT | wxACCEL_ALT, 'T', ID_TRANSFORM_AGAIN_COPY},
			{wxACCEL_CMD, 'G', ID_LAYER_GROUP},
			{wxACCEL_CMD | wxACCEL_SHIFT, 'G', ID_LAYER_UNGROUP},
			{wxACCEL_CMD | wxACCEL_SHIFT | wxACCEL_ALT, 'C', ID_TRANSFORM_CONTENT},
			{wxACCEL_CMD | wxACCEL_ALT, 'G', ID_TOGGLE_CLIPPING_MASK},
			{wxACCEL_CMD | wxACCEL_SHIFT, 'S', ID_FILE_SAVE_PROJECT},
			{wxACCEL_CMD | wxACCEL_SHIFT, 'X', LiquifyCommand},
			{wxACCEL_CMD | wxACCEL_ALT, 'R', SelectAndMaskCommand},
			{wxACCEL_CMD, 'S', ID_FILE_SAVE_EMBED}
		};
		std::erase_if(shortcuts, [this](auto const& entry) { return shortcuts_.Modified(entry.GetCommand()); });
		editor_panel_->SetAcceleratorTable(shortcuts.empty() ? wxAcceleratorTable()
			: wxAcceleratorTable(static_cast<int>(shortcuts.size()), shortcuts.data()));
	}

	void EditShortcuts() {
		for (size_t i = 0; i < menu_names_.size(); ++i) {
			EditorMenu menu;
			BuildMenu(menu, static_cast<int>(i), true);
			shortcuts_.AddMenu(menu, menu_names_[i].BeforeFirst('('));
		}
		for (auto const& slot : tool_slots_) {
			for (auto tool : slot.tools) {
				int key = tool == slot.tools.front() ? slot.key : 0;
				if (tool == ToolId::AddAnchor) key = '+';
				if (tool == ToolId::DeleteAnchor) key = '-';
				shortcuts_.AddTool(tool, key);
			}
		}
		if (shortcuts_.Edit(this)) {
			RebuildAccelerators();
			QueueOptionsRefresh();
			toolbar_panel_->Refresh(false);
		}
		if (!showing_home_) canvas_->SetFocus();
	}

	void RunShortcut(int command) {
		for (size_t i = 0; i < menu_names_.size(); ++i) {
			EditorMenu menu;
			BuildMenu(menu, static_cast<int>(i), true);
			if (shortcuts_.IsEnabled(menu, command)) {
				RunCommand(command);
				return;
			}
		}
	}

	void OnCharHook(wxKeyEvent& ev) {
		int key = ev.GetKeyCode();
		bool ctrl = ev.CmdDown();
		bool shift = ev.ShiftDown();
		bool alt = ev.AltDown();
		auto *choice = dynamic_cast<EditorChoice *>(wxWindow::FindFocus());
		if (choice && choice->IsPopupShown()) { ev.Skip(); return; }
		bool transforming = canvas_ && canvas_->IsFreeTransformActive();
		if (transforming && key == WXK_ESCAPE) {
			canvas_->CancelFreeTransform();
			canvas_->SetFocus();
			return;
		}
		if (auto *capture = wxWindow::GetCapture()) {
			if (capture != canvas_ || !canvas_->HandleKeyDown(ev)) ev.Skip();
			return;
		}
		wxWindow *focused = wxWindow::FindFocus();
		bool typing = dynamic_cast<wxTextCtrl *>(focused) != nullptr;
		if (!typing && !transforming && shortcuts_.Handle(ev, [this](int id) { RunShortcut(id); },
			[this](ToolId tool) { if (Doc() && !showing_home_) SelectTool(tool); })) return;
		if (ctrl && shift && alt && key == 'K') { EditShortcuts(); return; }
		if (showing_home_ && !(ctrl && ((key == 'N' && !shift) || key == 'O' || key == 'V' || key == 'Q' || (shift && key == 'P')))) {
			ev.Skip();
			return;
		}
		if (transforming && (key == WXK_RETURN || key == WXK_NUMPAD_ENTER) && (ctrl || !typing)) {
			FinishTransform();
			return;
		}
		if (ctrl && key == WXK_TAB && Doc()) {
			CycleDoc(shift);
			return;
		}
		if (!typing && ctrl && (key == 'A' || key == 'D') && IsPenSubtool(opts_.active_tool) && canvas_->HandleKeyDown(ev)) return;
		if (!typing && !showing_home_ && canvas_ && canvas_->HandleViewKey(ev)) {
			toolbar_panel_->Refresh(false);
			return;
		}
		if (!ctrl && !alt && !shift && Doc()) {
			if (key == WXK_F5) { RunCommand(ID_BRUSH_SETTINGS); return; }
			if (key == WXK_F6) { RunCommand(ID_WIN_COLOR); return; }
			if (key == WXK_F7) { RunCommand(ID_WIN_LAYERS); return; }
			if (key == WXK_F8) { RunCommand(ID_WIN_INFO); return; }
#ifdef __WXMSW__
			if (key == WXK_F12) { RunCommand(ID_PHOTOSHOP_SESSION); return; }
#endif
		}
		if (ctrl && !alt && !typing && Doc() && ((key >= '2' && key <= '9') || key == '`' || key == '~')) {
			int channel = key >= '2' && key <= '9' ? key - '2' : 0;
			if (FinishTransform() && ShowChannel(*Doc(), channel)) {
				canvas_->RebuildComposite();
				SyncAllPanels();
			}
			return;
		}
		if (alt && !ctrl && key == WXK_F9) { RunCommand(ActionsCommand); return; }
		if ((dynamic_cast<EditorChoice *>(focused) || dynamic_cast<EditorSlider *>(focused)) && !ctrl && !transforming) {
			ev.Skip();
			return;
		}

		// Ctrl combinations work everywhere
		if (ctrl) {
			int cmd = 0;
			if (key == 'N' && !shift) cmd = ID_FILE_NEW;
			else if (key == 'N' && shift) cmd = alt ? ID_LAYER_NEW : ID_LAYER_NEW_DIALOG;
			else if (key == 'O') cmd = ID_FILE_OPEN;
			else if (key == 'S' && !showing_home_) cmd = shift ? ID_FILE_SAVE_PROJECT : ID_FILE_SAVE_EMBED;
#ifdef __WXMSW__
			else if (key == 'P' && alt && !showing_home_) cmd = shift ? ID_FILE_UPDATE_PHOTOSHOP : ID_FILE_SEND_PHOTOSHOP;
			else if (key == 'P' && shift) cmd = ID_FILE_GET_PHOTOSHOP;
#endif
			else if (key == 'W' && alt && !showing_home_) cmd = shift ? ID_FILE_EXPORT_AS : ID_FILE_CLOSE_ALL;
			else if (key == 'X' && shift) cmd = LiquifyCommand;
			else if (key == 'R' && alt) cmd = SelectAndMaskCommand;
			else if (key == 'R' && shift) cmd = LensCorrectionCommand;
			else if (key == 'F' && alt) cmd = RepeatFilterCommand;
			else if (key == 'F') cmd = shift ? ID_EDIT_FADE : ID_HELP_SEARCH;
			else if (key == 'L' && shift) cmd = alt ? ID_IMG_AUTO_CONTRAST : ID_IMG_AUTO_TONE;
			else if (key == 'B' && shift) cmd = alt ? ID_IMG_BW : ID_IMG_AUTO_COLOR;
			else if (key == 'G' && alt) cmd = ID_TOGGLE_CLIPPING_MASK;
			else if (key == 'E' && shift && alt) cmd = ID_STAMP_VISIBLE;
			else if (alt && key >= '2' && key <= '5') cmd = LoadCompositeCommand + key - '2';
			else if (key == 'W' && !showing_home_) cmd = ID_FILE_CLOSE_DOC;
			else if (key == 'Q') cmd = ID_FILE_EXIT;
			else if (key == 'Z' && !shift && !typing) cmd = ID_EDIT_UNDO;
			else if ((key == 'Z' && shift && !typing) || (key == 'Y' && !typing)) cmd = ID_EDIT_REDO;
			else if (key == 'C' && alt && shift) cmd = ID_TRANSFORM_CONTENT;
			else if (key == 'C' && alt) cmd = ID_IMG_CANVAS_SIZE;
			else if (key == 'C' && !shift && !typing) cmd = ID_EDIT_COPY;
			else if (key == 'C' && shift && !typing) cmd = ID_EDIT_COPY_MERGED;
			else if (key == 'X' && !typing) cmd = ID_EDIT_CUT;
			else if (key == 'V' && !typing) cmd = shift ? ID_PASTE_IN_PLACE : ID_EDIT_PASTE;
			else if (key == 'A' && !typing) cmd = ID_SEL_ALL;
			else if (key == 'D' && !shift && !typing) cmd = ID_SEL_DESELECT;
			else if (key == 'D' && shift && !typing) cmd = ID_SEL_RESELECT;
			else if (key == 'I' && shift && !alt) cmd = ID_SEL_INVERSE;
			else if (key == 'I' && alt) cmd = ID_IMG_SIZE;
			else if (key == 'I' && !shift && !alt && !typing) cmd = ID_IMG_INVERT;
			else if (key == 'L' && !typing) cmd = ID_IMG_LEVELS;
			else if (key == 'M' && !typing) cmd = ID_IMG_CURVES;
			else if (key == 'U' && !shift && !typing) cmd = ID_IMG_HUESAT;
			else if (key == 'U' && shift && !typing) cmd = ID_IMG_DESATURATE;
			else if (key == 'B' && !typing) cmd = ID_IMG_COLORBAL;
			else if (key == 'T' && shift) cmd = alt ? ID_TRANSFORM_AGAIN_COPY : ID_TRANSFORM_AGAIN;
			else if (key == 'T') cmd = alt ? ID_TRANSFORM_COPY : ID_EDIT_FREE_TRANSFORM;
			else if (key == 'G') cmd = shift ? ID_LAYER_UNGROUP : ID_LAYER_GROUP;
			else if (key == '[' || key == '{') cmd = shift ? ID_LAYER_BACK : ID_LAYER_MOVE_DOWN;
			else if (key == ']' || key == '}') cmd = shift ? ID_LAYER_FRONT : ID_LAYER_MOVE_UP;
			else if (key == '\'') cmd = ID_VIEW_GRID;
			else if (key == 'J' && !shift && !typing) cmd = ID_LAYER_VIA_COPY;
			else if (key == 'J' && shift && !typing) cmd = ID_LAYER_VIA_CUT;
			else if (key == 'E' && !shift && !typing) cmd = ID_LAYER_MERGE_DOWN;
			else if (key == 'E' && shift && !typing) cmd = ID_LAYER_MERGE_VISIBLE;
			else if (key == 'R' && !typing) cmd = ID_VIEW_RULERS;
			else if (key == '0' && !typing) cmd = ID_VIEW_FIT;
			else if (key == '1' && !typing) cmd = ID_VIEW_100;
			else if ((key == '=' || key == '+' || key == WXK_NUMPAD_ADD) && !typing) cmd = ID_VIEW_ZOOM_IN;
			else if ((key == '-' || key == WXK_NUMPAD_SUBTRACT) && !typing) cmd = ID_VIEW_ZOOM_OUT;

			if (cmd != 0) {
				if (typing && !showing_home_) canvas_->SetFocus();
				wxCommandEvent ce(wxEVT_MENU, cmd);
				OnMenuCommand(ce);
				return;
			}
		}

		if (ctrl != alt && key == WXK_BACK && !typing && Doc() && FinishTransform()) {
			auto recording = actions_.Record(ID_EDIT_FILL, Doc());
			if (QuickFill(*Doc(), ctrl ? opts_.bg : opts_.fg, shift)) {
				canvas_->RebuildComposite();
				SyncAllPanels();
			}
			return;
		}

		if (shift && !ctrl && key == WXK_F5 && Doc()) {
			wxCommandEvent ce(wxEVT_MENU, ID_EDIT_FILL); OnMenuCommand(ce); return;
		}
		if (shift && !ctrl && key == WXK_F6 && Doc()) {
			wxCommandEvent ce(wxEVT_MENU, ID_SEL_FEATHER); OnMenuCommand(ce); return;
		}

		if (!typing && !showing_home_ && canvas_) {
			if (canvas_->HandleKeyDown(ev)) return;
			if (transforming && (key == WXK_DELETE || key == WXK_BACK || key == '[' || key == ']')) return;

			if (key == WXK_DELETE || key == WXK_BACK) {
				if (shift && key == WXK_DELETE && !ctrl && !alt) RunCommand(DeleteAndFillSelectionCommand);
				else if (!shift && !ctrl && !alt && opts_.active_tool == ToolId::Move && Doc() &&
					!Doc()->selection.active && !Doc()->editing_mask) RunCommand(ID_LAYER_DELETE);
				else RunCommand(ID_EDIT_CLEAR);
				return;
			}
			if (!ctrl && !alt) {
				if (key >= WXK_NUMPAD0 && key <= WXK_NUMPAD9) key = '0' + key - WXK_NUMPAD0;
				if (!transforming && key >= '0' && key <= '9') { SetPercentage(key - '0', shift); return; }
				if (key != WXK_SHIFT) percentage_digit_ = -1;
				if (shift && (key == '[' || key == ']' || key == '{' || key == '}')) {
					int change = key == '[' || key == '{' ? -25 : 25;
					opts_.brush.hardness = std::clamp(opts_.brush.hardness + change, 0, 100);
					RebuildOptionsBar();
					return;
				}
				if (key == '[') {
					opts_.brush.size = std::max(1, opts_.brush.size - (opts_.brush.size > 20 ? 5 : 1));
					RebuildOptionsBar(); canvas_->Refresh(false); return;
				}
				if (key == ']') {
					opts_.brush.size = std::min(500, opts_.brush.size + (opts_.brush.size >= 20 ? 5 : 1));
					RebuildOptionsBar(); canvas_->Refresh(false); return;
				}
				if (key == WXK_TAB) { ToggleDock(); return; }
				if (key == 'D') { opts_.fg = {0,0,0,255}; opts_.bg = {255,255,255,255}; SyncColorPanel(); toolbar_panel_->Refresh(false); return; }
				if (key == 'X') { std::swap(opts_.fg, opts_.bg); SyncColorPanel(); toolbar_panel_->Refresh(false); return; }

				if (key == '+' || key == '=' || key == WXK_NUMPAD_ADD) { SelectTool(ToolId::AddAnchor); return; }
				if (key == '-' || key == WXK_NUMPAD_SUBTRACT) { SelectTool(ToolId::DeleteAnchor); return; }
				for (auto& slot : tool_slots_) {
					if (!slot.key || slot.key != key) continue;
					if (shift && slot.Current() == opts_.active_tool)
						slot.selected = (slot.selected + 1) % slot.tools.size();
					SelectTool(slot.Current());
					return;
				}
			}
		}

		ev.Skip();
	}

public:
	PsImageEmbedDialog(image_embed::Request& request, std::filesystem::path exchange)
	: wxDialog(nullptr, wxID_ANY, _("Image Embed - Photoshop Editor"),
		wxDefaultPosition, wxDefaultSize,
#ifdef __WXMSW__
		wxRESIZE_BORDER | wxBORDER_NONE)
#else
		wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER | wxMAXIMIZE_BOX | wxMINIMIZE_BOX)
#endif
	, script_w_(std::min(request.width, 8192))
	, script_h_(std::min(request.height, 8192))
	, request_(request)
	, exchange_(std::move(exchange))
	, recent_(to_wx(request.user_dir)) {
		SetBackgroundColour(kHomeBg);
		SetForegroundColour(kTextPrimary);
		SetFont(EditorFont(this, 12));
		ApplyDarkTitleBar(this, kMenuBarBg);
		actions_.SetDirectory(to_wx(request.user_dir));
		shortcuts_.Load(to_wx(request.user_dir));
		SetGradientPresetDirectory(to_wx(request.user_dir));
		SetPatternDirectory(to_wx(request.user_dir));
		if (!request.frame.empty()) {
			video_frame_img_ = wxImage(request.frame_width, request.frame_height, request.frame.data(), true);
			has_video_frame_ = true;
		}
		auto project = RestoreProject(request, settings_);
		InitToolSlots();
		recent_.SetCanvas(script_w_, script_h_);
		if (has_video_frame_) {
			recent_.SetQuickItem(RecentKind::Video, video_frame_img_);
			home_video_thumb_ = MakeThumb(video_frame_img_, FromDIP(158), FromDIP(134));
		}

		auto *root = new wxBoxSizer(wxVERTICAL);
		menu_bar_panel_ = BuildMenuBar();
		root->Add(menu_bar_panel_, 0, wxEXPAND);

		home_panel_ = BuildHomeScreen();
		editor_panel_ = BuildEditorWorkspace();
		root->Add(home_panel_, 1, wxEXPAND);
		root->Add(editor_panel_, 1, wxEXPAND);
		SetSizer(root);

		SetDropTarget(new WindowDropTarget([this](std::vector<wxString> const& f) { OnFilesDropped(f); }));

		Bind(wxEVT_MENU, &PsImageEmbedDialog::OnMenuCommand, this);
		Bind(wxEVT_CHAR_HOOK, &PsImageEmbedDialog::OnCharHook, this);
		RebuildAccelerators();
		Bind(wxEVT_KEY_UP, [this](wxKeyEvent& ev) {
			if (canvas_) canvas_->HandleKeyUp(ev);
			ev.Skip();
		});

		// Size cleanly to fit user's display (Photoshop-like large workspace)
		int disp = request.display;
		if (disp < 0 || disp >= static_cast<int>(wxDisplay::GetCount())) disp = 0;
		wxRect area = wxDisplay(disp).GetClientArea();
		wxSize desired(std::min(FromDIP(1600), area.width - FromDIP(40)),
			std::min(FromDIP(859), area.height - FromDIP(40)));
		SetMinSize(FromDIP(wxSize(840, 540)));
		SetSize(desired);
		Move(area.x + (area.width - desired.x) / 2, area.y + (area.height - desired.y) / 2);

		if (project) {
			fold_name_override_ = to_wx(request.name);
			prop_fold_name_->ChangeValue(fold_name_override_);
			has_original_tab_ = true;
			OpenDocumentTab(std::move(*project));
			return;
		}
		auto const& existing_name = request.name;
		auto existing_embed = imagemask::DecodeTexts(request.drawings);
		if (existing_embed && existing_embed->IsOk() && existing_embed->x >= 0 && existing_embed->y >= 0 &&
			existing_embed->x <= script_w_ - existing_embed->width && existing_embed->y <= script_h_ - existing_embed->height) {
			// Editing an existing embedded image fold -> open straight into editor at full script canvas
			auto doc = Document::CreateBlank(
				existing_name.empty() ? from_wx(_("Embedded Image")) : existing_name,
				script_w_, script_h_, 72, std::nullopt, from_wx(_("Background")));
			doc.layers.clear();
			doc.AddImageLayer(existing_name.empty() ? from_wx(_("Embedded Image")) : existing_name,
				existing_embed->width, existing_embed->height, std::move(existing_embed->rgba),
				existing_embed->x, existing_embed->y, false);
			doc.history.clear();
			doc.PushHistory("Open Embedded Image");
			has_original_tab_ = true;
			OpenDocumentTab(std::move(doc));
		}
		else {
			SwitchToHome(true);
		}
	}
};

} // namespace
} // namespace typesetting

class ImageEditorApp final : public wxApp {
public:
	bool OnInit() override {
		if (argc != 3 || wxString(argv[1]) != "--embed") return false;
		SetAppName("aegisub-image-editor");
		SetExitOnFrameDelete(false);
		agi::util::InitLocale();
		wxInitAllImageHandlers();
		return true;
	}
	int OnRun() override {
		try {
			auto path = agi::fs::path(from_wx(argv[2]));
			auto request = image_embed::Reader(path).ReadRequest();
			auto *translations = new wxTranslations;
			wxTranslations::Set(translations);
			wxFileTranslationsLoader::AddCatalogLookupPathPrefix(to_wx(request.locale_dir));
			auto dir = wxFileName(wxStandardPaths::Get().GetExecutablePath()).GetPath();
			wxFileTranslationsLoader::AddCatalogLookupPathPrefix(wxFileName(dir, "locale").GetFullPath());
#if !defined(_WIN32) && !defined(__APPLE__) && !defined(APPIMAGE_BUILD)
			wxFileTranslationsLoader::AddCatalogLookupPathPrefix(P_LOCALE);
#endif
			translations->SetLanguage(to_wx(request.language));
			translations->AddStdCatalog();
			translations->AddCatalog("aegisub");
			translations->AddCatalog("aegisub-image-editor");
			setlocale(LC_NUMERIC, "C");
			typesetting::PsImageEmbedDialog dialog(request, path);
			request.drawings.clear();
			SetTopWindow(&dialog);
			if (dialog.ShowModal() == wxID_OK) return 0;
			if (!wxProcess::Exists(request.parent_pid)) {
				std::error_code ignored;
				std::filesystem::remove(path, ignored);
			}
			return 2;
		}
		catch (std::exception const&) { return 1; }
	}
};

wxIMPLEMENT_APP(ImageEditorApp);
