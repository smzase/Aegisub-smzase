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

#include "image_editor_files.h"

#include "compat.h"
#include "image_editor_controls.h"
#include "image_editor_dialogs.h"
#include "image_editor_transform_target.h"

#include <algorithm>
#include <boost/scope_exit.hpp>
#include <cstring>
#include <unordered_set>
#include <wx/dialog.h>
#include <wx/dirdlg.h>
#include <wx/file.h>
#include <wx/filedlg.h>
#include <wx/filename.h>
#include <wx/imagpng.h>
#if wxUSE_LIBWEBP
#include <wx/imagwebp.h>
#endif
#include <wx/log.h>
#include <wx/msgdlg.h>
#include <wx/mstream.h>
#include <wx/progdlg.h>
#include <wx/stattext.h>
#include <wx/timer.h>
#include <wx/wfstream.h>

namespace image_editor::ui {
namespace {

struct Format {
	char const *name;
	char const *extension;
	wxBitmapType type;
	char const *alternative = nullptr;

	bool SupportsAlpha() const { return type != wxBITMAP_TYPE_JPEG && type != wxBITMAP_TYPE_BMP; }
	bool IsWebP() const {
#if wxUSE_LIBWEBP
		return type == wxBITMAP_TYPE_WEBP;
#else
		return false;
#endif
	}
	bool HasQuality() const { return type == wxBITMAP_TYPE_JPEG || IsWebP(); }
	wxString Filter() const {
		wxString pattern = "*." + wxString(extension);
		if (alternative) pattern += ";*." + wxString(alternative);
		return wxString(name) + " (" + pattern + ")|" + pattern;
	}
};

constexpr Format formats[] = {
	{"PNG", "png", wxBITMAP_TYPE_PNG},
#if wxUSE_LIBJPEG
	{"JPEG", "jpg", wxBITMAP_TYPE_JPEG, "jpeg"},
#endif
#if wxUSE_LIBWEBP
	{"WebP", "webp", wxBITMAP_TYPE_WEBP},
#endif
#if wxUSE_LIBTIFF
	{"TIFF", "tif", wxBITMAP_TYPE_TIF, "tiff"},
#endif
#if wxUSE_TGA
	{"Targa", "tga", wxBITMAP_TYPE_TGA},
#endif
	{"BMP", "bmp", wxBITMAP_TYPE_BMP}
};

struct ExportSettings {
	Format format = formats[0];
	int quality = 95;
	int compression = 6;
	bool lossless = false;
	bool transparent = true;
	RGBA background{255, 255, 255, 255};
	int scale = 100;
	ResampleMethod resample = ResampleMethod::Bicubic;

	wxSize Size(Layer const& source) const {
		return {std::max(1, (source.width * scale + 50) / 100), std::max(1, (source.height * scale + 50) / 100)};
	}
};

enum class Scope { All, Visible, Selected };

// A target is a half-open interval in compositing order. A group ends just
// before its folder, retaining all visibility flags inside that folder.
struct Target {
	int first = 0, end = 0;
	int name_index = -1; // Whole document when exporting a single image.
};

std::vector<Target> LayerTargets(Document const& doc, Scope scope, bool merge_groups,
	std::unordered_set<int> const& selected) {
	std::vector<Target> result;
	for (int i = static_cast<int>(doc.layers.size()) - 1; i >= 0;) {
		auto const& layer = doc.layers[i];
		if (layer.is_group) {
			if (scope == Scope::Selected ? selected.count(layer.id) != 0 : merge_groups) {
				int first = doc.LayerRangeStart(i);
				if (first < i && (scope != Scope::Visible || doc.IsLayerVisibleInHierarchy(i)))
					result.push_back({first, i, i});
				i = first;
			}
			--i;
			continue;
		}

		int end = i + 1;
		while (i > 0 && doc.layers[i].clipped && CanClipTo(doc.layers[i], doc.layers[i - 1])) --i;
		int base = i--;
		auto const& bottom = doc.layers[base];
		if (bottom.is_reference || bottom.IsAdjustment() || bottom.IsEmpty()) continue;
		if (scope == Scope::Visible && !doc.IsLayerVisibleInHierarchy(base)) continue;
		if (scope == Scope::Selected && std::none_of(doc.layers.begin() + base, doc.layers.begin() + end,
			[&](Layer const& member) { return selected.count(member.id); })) continue;
		result.push_back({base, end, base});
	}
	return result;
}

std::vector<uint8_t> RenderTarget(Document const& doc, Target target, Scope scope,
	std::unordered_set<int> const& selected, RectI canvas) {
	if (target.name_index < 0) return doc.Composite(false, false);
	auto stack = std::span(doc.layers).subspan(target.first, target.end - target.first);
	if (doc.layers[target.name_index].is_group || scope == Scope::Visible)
		return doc.CompositeLayers(stack, canvas, false, false);
	if (scope == Scope::All || stack.size() == 1)
		return doc.CompositeLayers(stack, canvas, false, false, true);

	// Selecting a hidden clipping layer reveals it and its base. Other
	// hidden siblings stay hidden. Copy only when flags actually change.
	auto reveal = [&](Layer const& layer) { return layer.id == stack.front().id || selected.count(layer.id); };
	if (std::none_of(stack.begin(), stack.end(), [&](Layer const& layer) { return !layer.visible && reveal(layer); }))
		return doc.CompositeLayers(stack, canvas, false, false);
	if (std::all_of(stack.begin(), stack.end(), [&](Layer const& layer) { return layer.visible || reveal(layer); }))
		return doc.CompositeLayers(stack, canvas, false, false, true);
	std::vector<Layer> copy;
	copy.reserve(stack.size());
	for (auto const& layer : stack) if (layer.visible || reveal(layer)) copy.push_back(layer);
	return doc.CompositeLayers(copy, canvas, false, false, true);
}

Layer PrepareSource(Document const& doc, Target target = {}, Scope scope = Scope::Visible,
	std::unordered_set<int> const& selected = {}, bool trim = false) {
	RectI canvas{0, 0, doc.width, doc.height};
	if (trim && target.name_index >= 0 && !doc.layers[target.name_index].is_group) {
		// Clipped siblings affect colour within the base, never its extent.
		// Avoid a canvas-sized allocation for each small layer in a large file.
		auto const& base = doc.layers[target.first];
		auto content = TransformContentBounds(base);
		// Imported layers may exceed the transform tool's dimension limits.
		// In that case use their storage bounds and trim the composite below.
		if (content.Empty()) content = {base.x, base.y, base.width, base.height};
		int pad = base.effects.Padding();
		canvas.x = std::max(0, content.x - pad);
		canvas.y = std::max(0, content.y - pad);
		canvas.w = std::min(doc.width, content.Right() + pad) - canvas.x;
		canvas.h = std::min(doc.height, content.Bottom() + pad) - canvas.y;
		if (canvas.Empty()) return {};
	}
	Layer source;
	source.width = canvas.w;
	source.height = canvas.h;
	source.rgba = RenderTarget(doc, target, scope, selected, canvas);
	if (!trim) return source;
	auto box = TransformContentBounds(source);
	if (box.Empty()) return {};
	if (box.w == source.width && box.h == source.height) return source;
	// Compact in place after masks, styles and clipping have affected alpha.
	auto *data = source.rgba.data();
	for (int y = 0; y < box.h; ++y) {
		size_t offset = (size_t(y + box.y) * source.width + box.x) * 4;
		std::memmove(data + size_t(y) * box.w * 4, data + offset, size_t(box.w) * 4);
	}
	source.width = box.w;
	source.height = box.h;
	source.rgba.resize(size_t(box.w) * box.h * 4);
	return source;
}

wxImage OutputImage(Layer const& source, ExportSettings const& options, int dpi, wxSize size = {}, RectI region = {}) {
	if (source.IsEmpty()) return {};
	if (size.x <= 0 || size.y <= 0) size = options.Size(source);
	if (region.Empty()) region = {0, 0, size.x, size.y};
	wxImage image;
	if (size.x == source.width && size.y == source.height && region.w == size.x && region.h == size.y)
		image = RGBAToWxImage(source.rgba, size.x, size.y);
	else {
		auto scaled = ResampleRGBA(source.rgba, source.width, source.height, size.x, size.y, options.resample, region);
		image = RGBAToWxImage(scaled, region.w, region.h);
	}
	if (!image.IsOk()) return {};
	if (!options.transparent || !options.format.SupportsAlpha()) {
		uint8_t bg[] = {options.background.r, options.background.g, options.background.b};
		auto *rgb = image.GetData();
		auto *alpha = image.GetAlpha();
		for (int i = 0; i < region.w * region.h; ++i, rgb += 3) {
			int a = alpha[i];
			for (int k = 0; k < 3; ++k) rgb[k] = (rgb[k] * a + bg[k] * (255 - a) + 127) / 255;
		}
		image.ClearAlpha();
	}
	image.SetOption(wxIMAGE_OPTION_RESOLUTIONUNIT, wxIMAGE_RESOLUTION_INCHES);
	image.SetOption(wxIMAGE_OPTION_RESOLUTION, dpi);
	if (options.format.type == wxBITMAP_TYPE_JPEG) image.SetOption(wxIMAGE_OPTION_QUALITY, options.quality);
	if (options.format.type == wxBITMAP_TYPE_PNG) image.SetOption(wxIMAGE_OPTION_PNG_COMPRESSION_LEVEL, options.compression);
#if wxUSE_LIBWEBP
	if (options.format.IsWebP()) {
		image.SetOption(wxIMAGE_OPTION_WEBP_FORMAT, options.lossless ? wxWebPImageFormat::Lossless : wxWebPImageFormat::Lossy);
		image.SetOption(wxIMAGE_OPTION_WEBP_QUALITY, options.quality);
	}
#endif
	return image;
}

// Keep room for numbering, file extensions and collision suffixes on both
// UTF-8 and UTF-16 filesystems. Never split a multibyte character.
wxString SafeName(wxString const& name, size_t limit) {
	auto bytes = from_wx(name);
	if (bytes.size() > limit) {
		while (limit && (bytes[limit] & 0xc0) == 0x80) --limit;
		bytes.resize(limit);
	}
	for (char& c : bytes)
		if (static_cast<unsigned char>(c) < 32 || std::strchr("\\/:*?\"<>|", c)) c = '_';
	wxString clean = to_wx(bytes).Trim(false).Trim();
	while (clean.EndsWith(".")) clean.RemoveLast().Trim();
	auto device = clean.BeforeFirst('.').Trim().Upper();
	bool port = device.length() == 4 && (device.StartsWith("COM") || device.StartsWith("LPT")) &&
		wxString::FromUTF8("0123456789¹²³").Find(device.Last()) != wxNOT_FOUND;
	if (port || device == "AUX" || device == "CON" || device == "PRN" || device == "NUL" ||
		device == "CONIN$" || device == "CONOUT$")
		clean.Prepend("_");
	return clean;
}

wxString DocumentName(Document const& doc) {
	auto name = SafeName(to_wx(doc.name), 184);
	return name.empty() ? _("Embedded Image") : name;
}

bool SaveSingle(wxWindow *parent, Document const& doc, wxString const& title, ExportSettings const& options,
	Layer const *source = nullptr) {
	auto const& format = options.format;
	wxFileDialog dialog(parent, title, {}, DocumentName(doc) + "." + format.extension, format.Filter(),
		wxFD_SAVE | wxFD_OVERWRITE_PROMPT);
	while (dialog.ShowModal() == wxID_OK) {
		wxFileName filename(dialog.GetPath());
		auto extension = filename.GetExt().Lower();
		if (extension != format.extension && (!format.alternative || extension != format.alternative)) {
			wxMessageBox(wxString::Format(_("Use the %s file extension for this format."), "." + wxString(format.extension)),
				title, wxOK | wxICON_INFORMATION, parent);
			// The overwrite prompt must apply to the corrected name as well.
			filename.SetExt(format.extension);
			dialog.SetPath(filename.GetFullPath());
			continue;
		}
		bool saved = false;
		{
			wxLogNull quiet;
			auto image = source ? OutputImage(*source, options, doc.dpi) : OutputImage(PrepareSource(doc), options, doc.dpi);
			wxTempFileOutputStream stream(dialog.GetPath());
			saved = image.IsOk() && stream.IsOk() && image.SaveFile(stream, format.type) && stream.IsOk() && stream.Commit();
		}
		if (!saved) wxMessageBox(wxString::Format(_("Could not save %s."), dialog.GetPath()), title, wxOK | wxICON_ERROR, parent);
		return saved;
	}
	return false;
}

bool SaveUnique(wxString const& directory, wxString const& stem, Format const& format, wxImage const& image) {
	wxLogNull quiet;
	if (!image.IsOk()) return false;
	for (int n = 1; n <= 9999; ++n) {
		wxString name = stem;
		if (n > 1) name += wxString::Format("_%d", n);
		wxString path = wxFileName(directory, name, format.extension).GetFullPath();
		wxFile file;
		if (!file.Create(path, false)) {
			if (wxFileExists(path) || wxDirExists(path)) continue;
			return false;
		}
		bool saved = false;
		BOOST_SCOPE_EXIT_ALL(&) {
			if (!saved) {
				file.Close();
				wxRemoveFile(path);
			}
		};
		wxFileOutputStream stream(file);
		saved = image.SaveFile(stream, format.type) && stream.IsOk() && file.Flush() && file.Close();
		return saved;
	}
	return false;
}

class ExportDialog final : public wxDialog {
	Document const& doc;
	bool batch;
	std::unordered_set<int> selected;
	std::vector<Target> targets;
	Layer source;
	wxBitmap bitmap;
	wxTimer preview_timer{this};
	wxPoint pan, grab;
	wxPanel *preview;
	wxStaticText *filename;
	wxStaticText *dimensions;
	EditorChoice *scope = nullptr;
	EditorCheck *merge = nullptr;
	EditorChoice *target = nullptr;
	wxTextCtrl *prefix = nullptr;
	wxTextCtrl *folder = nullptr;
	EditorChoice *format;
	EditorChoice *resample;
	EditorNumber *scale;
	EditorNumber *quality;
	EditorNumber *compression;
	wxBoxSizer *quality_row;
	wxBoxSizer *compression_row;
	EditorCheck *lossless;
	EditorCheck *transparent;
	EditorCheck *trim;
	EditorCheck *actual_pixels;
	EditorButton *swatch;
	EditorButton *run;
	RGBA background{255, 255, 255, 255};
	bool keep_alpha = true;

	Scope LayerScope() const { return batch ? static_cast<Scope>(scope->GetSelection()) : Scope::Visible; }
	int Current() const { return batch ? target->GetSelection() : 0; }

	ExportSettings Settings() const {
		ExportSettings options;
		options.format = formats[format->GetSelection()];
		options.quality = quality->GetValue();
		options.compression = compression->GetValue();
		options.lossless = options.format.IsWebP() && lossless->GetValue();
		options.transparent = transparent->GetValue();
		options.background = background;
		options.scale = scale->GetValue();
		options.resample = static_cast<ResampleMethod>(resample->GetSelection());
		return options;
	}

	wxString LayerName(int index) const {
		auto const& layer = doc.layers[targets[index].name_index];
		auto name = SafeName(to_wx(layer.name), 112);
		if (!name.empty()) return name;
		return wxString::Format(layer.is_group ? _("Group %d") : _("Layer %d"), layer.id);
	}

	wxString Stem(int index) const {
		if (!batch) return DocumentName(doc);
		wxString name = SafeName(prefix->GetValue(), 72);
		if (!name.empty()) name += "_";
		return name + wxString::Format("%04d_", index + 1) + LayerName(index);
	}

	void UpdateFilename() {
		int index = Current();
		wxString name;
		if (index >= 0) name = Stem(index) + "." + formats[format->GetSelection()].extension;
		filename->SetLabelText(name);
		filename->SetToolTip(name);
	}

	void PaintPreview() {
		wxAutoBufferedPaintDC dc(preview);
		ClearPanel(dc, kPasteboardBg);
		wxRect area(preview->GetClientSize());
		if (!bitmap.IsOk()) {
			dc.SetTextForeground(kTextMuted);
			dc.DrawLabel(targets.empty() ? _("No layers to export") : _("Empty after trimming"), area, wxALIGN_CENTER);
			return;
		}
		int left = (area.width - bitmap.GetWidth()) / 2;
		int top = (area.height - bitmap.GetHeight()) / 2;
		if (bitmap.HasAlpha()) {
			int step = FromDIP(8);
			dc.SetBrush(wxBrush(wxColour(217, 217, 217)));
			dc.DrawRectangle(left, top, bitmap.GetWidth(), bitmap.GetHeight());
			dc.SetBrush(wxBrush(wxColour(170, 170, 170)));
			for (int y = 0; y < bitmap.GetHeight(); y += step) {
				for (int x = (y / step % 2) * step; x < bitmap.GetWidth(); x += 2 * step)
					dc.DrawRectangle(left + x, top + y, std::min(step, bitmap.GetWidth() - x), std::min(step, bitmap.GetHeight() - y));
			}
		}
		dc.DrawBitmap(bitmap, left, top, true);
	}

	wxBitmap PreviewBitmap(ExportSettings const& options, wxSize size) {
		auto area = preview->GetClientSize() - FromDIP(wxSize(16, 16));
		if (area.x <= 0 || area.y <= 0) return {};
		bool actual = actual_pixels->GetValue();
		double fit = std::min(double(area.x) / size.x, double(area.y) / size.y);
		RectI region;
		if (actual) {
			region.w = std::min(area.x, size.x);
			region.h = std::min(area.y, size.y);
			int dx = size.x - region.w, dy = size.y - region.h;
			pan.x = std::clamp(pan.x, -dx / 2, dx - dx / 2);
			pan.y = std::clamp(pan.y, -dy / 2, dy - dy / 2);
			region.x = dx / 2 + pan.x;
			region.y = dy / 2 + pan.y;
		}
		else if (fit < 1.) {
			size.x = std::max(1, int(std::lround(size.x * fit)));
			size.y = std::max(1, int(std::lround(size.y * fit)));
		}
		auto image = OutputImage(source, options, doc.dpi, size, region);
		if (!image.IsOk()) return {};
		// Round-trip just the displayed area through the selected lossy codec.
		if (options.format.HasQuality() && !options.lossless) {
			wxLogNull quiet;
			wxMemoryOutputStream encoded;
			if (image.SaveFile(encoded, options.format.type) && encoded.IsOk()) {
				wxMemoryInputStream data(encoded);
				wxImage decoded(data, options.format.type);
				if (decoded.IsOk()) image = decoded;
			}
		}
		if (!actual && fit > 1.)
			image.Rescale(int(std::lround(size.x * fit)), int(std::lround(size.y * fit)), wxIMAGE_QUALITY_NEAREST);
		return wxBitmap(image);
	}

	void RefreshPreview() {
		preview_timer.Stop();
		bitmap = {};
		wxString status;
		if (!source.IsEmpty()) {
			auto options = Settings();
			auto size = options.Size(source);
			status = wxString::Format("%d x %d px", size.x, size.y);
			bitmap = PreviewBitmap(options, size);
		}
		if (batch && !targets.empty())
			status += wxString::Format("  %d / %d", Current() + 1, static_cast<int>(targets.size()));
		dimensions->SetLabelText(status);
		run->Enable(!source.IsEmpty() || targets.size() > 1);
		preview->Refresh(false);
	}

	Layer SourceFor(int index) const {
		return PrepareSource(doc, targets[index], LayerScope(), selected, trim->GetValue());
	}

	void LoadPreview() {
		pan = {};
		source = {};
		if (Current() >= 0) source = SourceFor(Current());
		UpdateFilename();
		RefreshPreview();
	}

	void UpdateTargets() {
		if (batch) {
			merge->Enable(LayerScope() != Scope::Selected);
			targets = LayerTargets(doc, LayerScope(), merge->GetValue(), selected);
			target->Clear();
			for (int i = 0; i < static_cast<int>(targets.size()); ++i)
				target->Append(wxString::Format("%04d  ", i + 1) + LayerName(i));
			if (!targets.empty()) target->SetSelection(0);
			target->Enable(targets.size() > 1);
		}
		else targets = {{}};
		LoadPreview();
	}

	void UpdateFormat() {
		auto const& selected_format = formats[format->GetSelection()];
		lossless->Show(selected_format.IsWebP());
		quality_row->ShowItems(selected_format.HasQuality());
		compression_row->ShowItems(selected_format.type == wxBITMAP_TYPE_PNG);
		bool lossy = !selected_format.IsWebP() || !lossless->GetValue();
		for (auto *item : quality_row->GetChildren()) item->GetWindow()->Enable(lossy);
		transparent->Enable(selected_format.SupportsAlpha());
		transparent->SetValue(keep_alpha && selected_format.SupportsAlpha());
		swatch->Enable(!transparent->GetValue());
		Layout();
		UpdateFilename();
		RefreshPreview();
	}

	bool PickDirectory() {
		auto path = folder->GetValue().Trim().Trim(false);
		if (path.empty() && !doc.source_path.empty()) path = wxFileName(to_wx(doc.source_path)).GetPath();
		wxDirDialog dialog(this, _("Choose an export folder"), path);
		if (dialog.ShowModal() != wxID_OK) return false;
		folder->ChangeValue(dialog.GetPath());
		return true;
	}

	void SaveLayers(ExportSettings const& options) {
		if (folder->GetValue().Trim().Trim(false).empty() && !PickDirectory()) return;
		auto directory = folder->GetValue().Trim().Trim(false);
		if (!wxFileName::DirName(directory).IsAbsolute() || !wxDirExists(directory)) {
			wxMessageBox(_("Choose an existing export folder."), GetTitle(), wxOK | wxICON_INFORMATION, this);
			folder->SetFocus();
			return;
		}
		int count = static_cast<int>(targets.size());
		int saved = 0, skipped = 0;
		bool cancelled = false;
		wxString failed;
		{
			wxProgressDialog progress(GetTitle(), Stem(0), count * 2, this, wxPD_CAN_ABORT | wxPD_AUTO_HIDE | wxPD_APP_MODAL);
			// A large canvas can use hundreds of megabytes. Retain at most one source.
			if (Current() != 0) source = {};
			for (int i = 0; i < count; ++i) {
				auto stem = Stem(i);
				auto name = stem + "." + options.format.extension;
				if (!progress.Update(i * 2, name)) { cancelled = true; break; }
				auto item = i == 0 && Current() == 0 ? std::move(source) : SourceFor(i);
				if (item.IsEmpty()) { ++skipped; continue; }
				auto image = OutputImage(item, options, doc.dpi);
				if (!progress.Update(i * 2 + 1, name)) { cancelled = true; break; }
				if (!SaveUnique(directory, stem, options.format, image)) {
					failed = name;
					break;
				}
				++saved;
			}
			if (!cancelled && failed.empty()) progress.Update(count * 2);
		}
		wxString result;
		if (cancelled) result = _("Export cancelled.") + "\n";
		if (!failed.empty()) result = wxString::Format(_("Could not save %s."), failed) + "\n";
		result += wxString::Format(_("Exported %d of %d files."), saved, count);
		if (skipped) result += "\n" + wxString::Format(_("Skipped %d empty images."), skipped);
		wxMessageBox(result + "\n\n" + directory, GetTitle(), wxOK | (failed.empty() ? wxICON_INFORMATION : wxICON_ERROR), this);
		EndModal(cancelled || !failed.empty() ? wxID_CANCEL : wxID_OK);
	}

	wxBoxSizer *Row(wxBoxSizer *column, wxString const& label) {
		auto *row = new wxBoxSizer(wxHORIZONTAL);
		auto *text = new wxStaticText(this, wxID_ANY, label);
		text->SetForegroundColour(kTextPrimary);
		text->SetMinSize(FromDIP(wxSize(108, -1)));
		row->Add(text, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(6));
		column->Add(row, 0, wxEXPAND | wxBOTTOM, FromDIP(8));
		return row;
	}

	EditorNumber *Slider(wxBoxSizer *row, int lo, int hi, int value) {
		auto *control = new EditorSlider(this, value, lo, hi);
		auto *number = new EditorNumber(this, lo, hi, value, wxSize(48, 22));
		row->Add(control, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(6));
		row->Add(number, 0, wxALIGN_CENTER_VERTICAL);
		control->Bind(wxEVT_SLIDER, [this, number](wxCommandEvent& event) {
			number->SetValue(event.GetInt());
			if (number == quality && !preview_timer.IsRunning()) preview_timer.StartOnce(50);
		});
		number->Bind(wxEVT_SPINCTRL, [this, number, control](wxSpinEvent& event) {
			control->SetValue(event.GetPosition());
			if (number == quality) RefreshPreview();
		});
		return number;
	}

	void AddBatchControls(wxBoxSizer *controls) {
		scope = new EditorChoice(this, {_("All Layers"), _("Visible Layers Only"), _("Selected Layers")}, FromDIP(wxSize(194, 22)));
		Row(controls, _("Layers"))->Add(scope, 1, wxALIGN_CENTER_VERTICAL);
		merge = new EditorCheck(this, wxID_ANY, _("Export each top-level group as one image"));
		controls->Add(merge, 0, wxBOTTOM, FromDIP(8));
		scope->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) { UpdateTargets(); });
		merge->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) { UpdateTargets(); });

		prefix = new wxTextCtrl(this, wxID_ANY, DocumentName(doc), wxDefaultPosition, FromDIP(wxSize(140, 22)), wxBORDER_SIMPLE);
		prefix->SetBackgroundColour(kInputBg);
		prefix->SetForegroundColour(kTextPrimary);
		prefix->Bind(wxEVT_TEXT, [this](wxCommandEvent&) { UpdateFilename(); });
		Row(controls, _("File name prefix"))->Add(prefix, 1, wxALIGN_CENTER_VERTICAL);
		folder = new wxTextCtrl(this, wxID_ANY, {}, wxDefaultPosition, FromDIP(wxSize(120, 22)), wxBORDER_SIMPLE);
		folder->SetBackgroundColour(kInputBg);
		folder->SetForegroundColour(kTextPrimary);
		folder->SetHint(_("Choose on export"));
		auto *browse = new EditorButton(this, wxID_ANY, _("Browse..."), ButtonStyle::Tool);
		browse->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { PickDirectory(); });
		auto *row = Row(controls, _("Destination Folder"));
		row->Add(folder, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(6));
		row->Add(browse, 0, wxALIGN_CENTER_VERTICAL);
		controls->AddSpacer(FromDIP(8));
	}

	void AddFormatControls(wxBoxSizer *controls) {
		wxArrayString labels;
		for (auto const& entry : formats) labels.Add(entry.name);
		format = new EditorChoice(this, labels, FromDIP(wxSize(100, 22)));
		lossless = new EditorCheck(this, wxID_ANY, _("Lossless"));
		auto *row = Row(controls, _("Format"));
		row->Add(format, 1, wxALIGN_CENTER_VERTICAL);
		row->Add(lossless, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(8));
		format->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) { UpdateFormat(); });
		lossless->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) { UpdateFormat(); });
		quality_row = Row(controls, _("Quality"));
		quality = Slider(quality_row, 1, 100, 95);
		compression_row = Row(controls, _("Compression"));
		compression = Slider(compression_row, 0, 9, 6);

		row = Row(controls, _("Background"));
		transparent = new EditorCheck(this, wxID_ANY, _("Transparency"));
		transparent->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) {
			keep_alpha = transparent->GetValue();
			UpdateFormat();
		});
		row->Add(transparent, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(10));
		swatch = new EditorButton(this, wxID_ANY, {}, ButtonStyle::Swatch, wxSize(50, 22));
		swatch->SetBackgroundColour(ToWx(background));
		swatch->SetToolTip(_("Background Color"));
		swatch->SetName(_("Background Color"));
		swatch->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
			if (auto color = ShowPsColorPicker(this, _("Background Color"), background)) {
				background = *color;
				swatch->SetBackgroundColour(ToWx(background));
				swatch->Refresh(false);
				RefreshPreview();
			}
		});
		row->Add(swatch, 0, wxALIGN_CENTER_VERTICAL);
		controls->AddSpacer(FromDIP(8));

		int max_scale = std::min(1600, 8192 * 100 / std::max(doc.width, doc.height));
		scale = new EditorNumber(this, 1, max_scale, 100, wxSize(76, 22), "%");
		scale->Bind(wxEVT_SPINCTRL, [this](wxSpinEvent&) { RefreshPreview(); });
		Row(controls, _("Scale"))->Add(scale, 0, wxALIGN_CENTER_VERTICAL);
		resample = new EditorChoice(this, {_("Nearest Neighbor"), _("Bilinear"), _("Bicubic")}, FromDIP(wxSize(194, 22)));
		resample->SetSelection(2);
		resample->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) { RefreshPreview(); });
		Row(controls, _("Resample:"))->Add(resample, 1, wxALIGN_CENTER_VERTICAL);
		trim = new EditorCheck(this, wxID_ANY, _("Trim Transparent Pixels"));
		trim->SetValue(batch);
		trim->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) { LoadPreview(); });
		controls->Add(trim, 0, wxBOTTOM, FromDIP(8));
	}

	wxBoxSizer *PreviewColumn() {
		auto *column = new wxBoxSizer(wxVERTICAL);
		if (batch) {
			target = new EditorChoice(this, {}, FromDIP(wxSize(340, 22)));
			target->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) { LoadPreview(); });
			column->Add(target, 0, wxEXPAND | wxBOTTOM, FromDIP(8));
		}
		preview = new wxPanel(this, wxID_ANY);
		preview->SetBackgroundStyle(wxBG_STYLE_PAINT);
		preview->SetMinSize(FromDIP(wxSize(340, 238)));
		preview->Bind(wxEVT_PAINT, [this](wxPaintEvent&) { PaintPreview(); });
		preview->Bind(wxEVT_LEFT_DOWN, [this](wxMouseEvent& e) {
			if (!actual_pixels->GetValue() || source.IsEmpty()) return;
			grab = e.GetPosition();
			preview->CaptureMouse();
		});
		preview->Bind(wxEVT_MOTION, [this](wxMouseEvent& e) {
			if (!preview->HasCapture()) return;
			pan += grab - e.GetPosition();
			grab = e.GetPosition();
			if (!preview_timer.IsRunning()) preview_timer.StartOnce(30);
		});
		preview->Bind(wxEVT_LEFT_UP, [this](wxMouseEvent&) {
			if (preview->HasCapture()) preview->ReleaseMouse();
		});
		preview->Bind(wxEVT_MOUSE_CAPTURE_LOST, [](wxMouseCaptureLostEvent&) {});
		column->Add(preview, 1, wxEXPAND);
		auto *bar = new wxBoxSizer(wxHORIZONTAL);
		dimensions = new wxStaticText(this, wxID_ANY, {}, wxDefaultPosition, FromDIP(wxSize(200, 18)), wxST_NO_AUTORESIZE);
		dimensions->SetForegroundColour(kTextPrimary);
		bar->Add(dimensions, 1, wxALIGN_CENTER_VERTICAL);
		actual_pixels = new EditorCheck(this, wxID_ANY, _("Actual pixels (100%)"));
		actual_pixels->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) {
			preview->SetCursor(wxCursor(actual_pixels->GetValue() ? wxCURSOR_HAND : wxCURSOR_ARROW));
			RefreshPreview();
		});
		bar->Add(actual_pixels, 0, wxALIGN_CENTER_VERTICAL);
		column->Add(bar, 0, wxEXPAND | wxTOP, FromDIP(6));
		filename = new wxStaticText(this, wxID_ANY, {}, wxDefaultPosition, FromDIP(wxSize(340, 18)), wxST_ELLIPSIZE_MIDDLE | wxST_NO_AUTORESIZE);
		filename->SetForegroundColour(kTextPrimary);
		column->Add(filename, 0, wxEXPAND | wxTOP, FromDIP(4));
		if (batch) {
			auto *hint = new wxStaticText(this, wxID_ANY, _("Clipped layers export with their base.\nGroups include visible layers and adjustments.\nTrimming skips empty images."));
			hint->SetForegroundColour(kTextMuted);
			hint->Wrap(FromDIP(340));
			column->Add(hint, 0, wxTOP, FromDIP(6));
		}
		return column;
	}

public:
	ExportDialog(wxWindow *parent, Document const& document, std::vector<int> const *selection)
	: wxDialog(parent, wxID_ANY, selection ? _("Layers to Files") : _("Export As"))
	, doc(document), batch(selection != nullptr) {
		SetFont(EditorFont(this, 11));
		SetBackgroundColour(kPanelBodyBg);
		SetForegroundColour(kTextPrimary);
		ApplyDarkTitleBar(this, kPanelHeaderBg);
		Bind(wxEVT_TIMER, [this](wxTimerEvent&) { RefreshPreview(); }, preview_timer.GetId());
		auto *root = new wxBoxSizer(wxHORIZONTAL);
		root->Add(PreviewColumn(), 1, wxEXPAND | wxALL, FromDIP(16));
		auto *controls = new wxBoxSizer(wxVERTICAL);
		if (selection) {
			selected.insert(selection->begin(), selection->end());
			if (selected.empty() && doc.ActiveLayer()) selected.insert(doc.ActiveLayer()->id);
			AddBatchControls(controls);
		}
		AddFormatControls(controls);
		controls->AddStretchSpacer();
		auto *buttons = new wxBoxSizer(wxHORIZONTAL);
		buttons->AddStretchSpacer();
		run = new EditorButton(this, wxID_OK, _("Export"), ButtonStyle::Primary, wxSize(88, 26));
		run->SetDefault();
		run->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
			if (targets.empty() || !run->IsEnabled()) return;
			preview_timer.Stop();
			if (batch) SaveLayers(Settings());
			else if (SaveSingle(this, doc, GetTitle(), Settings(), &source)) EndModal(wxID_OK);
		});
		buttons->Add(new EditorButton(this, wxID_CANCEL, _("Cancel"), ButtonStyle::Outline, wxSize(80, 26)), 0, wxRIGHT, FromDIP(8));
		buttons->Add(run);
		controls->Add(buttons, 0, wxEXPAND | wxTOP, FromDIP(10));
		root->Add(controls, 0, wxEXPAND | wxTOP | wxRIGHT | wxBOTTOM, FromDIP(16));
		SetSizerAndFit(root);
		CenterOnParent();
		UpdateFormat();
		UpdateTargets();
	}
};

} // namespace

void ExportImage(wxWindow *parent, Document const& doc, bool png_only) {
	if (png_only) SaveSingle(parent, doc, _("Export as PNG"), {});
	else ExportDialog(parent, doc, nullptr).ShowModal();
}

void ExportLayers(wxWindow *parent, Document const& doc, std::vector<int> const& selected_layer_ids) {
	ExportDialog(parent, doc, &selected_layer_ids).ShowModal();
}

} // namespace image_editor::ui
