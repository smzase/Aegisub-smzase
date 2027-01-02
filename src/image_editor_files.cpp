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
#include "image_editor_dialogs.h"
#include "image_editor_photoshop.h"
#include "image_editor_project.h"
#include "image_editor_psd.h"

#include <libaegisub/fs.h>
#include <algorithm>
#include <cmath>
#include <random>
#include <wx/file.h>
#include <wx/fileconf.h>
#include <wx/filedlg.h>
#include <wx/filename.h>
#include <wx/image.h>
#include <wx/intl.h>
#include <wx/log.h>
#include <wx/mstream.h>
#include <wx/msgdlg.h>
#include <wx/wfstream.h>
#include <zlib.h>

namespace image_editor::ui {
namespace {

int ImageResolution(wxImage const& image) {
	int unit = image.GetOptionInt(wxIMAGE_OPTION_RESOLUTIONUNIT);
	if (unit == wxIMAGE_RESOLUTION_NONE) return 72;
	// PNG stores pixels per metre. wxWidgets exposes a fractional value per centimetre.
	auto key = image.HasOption(wxIMAGE_OPTION_RESOLUTIONX) ? wxIMAGE_OPTION_RESOLUTIONX : wxIMAGE_OPTION_RESOLUTION;
	double value = 0;
	if (!image.GetOption(key).ToCDouble(&value) || !std::isfinite(value) || value <= 0) return 72;
	if (unit == wxIMAGE_RESOLUTION_CM) value *= 2.54;
	return int(std::lround(std::clamp(value, 1., 1200.)));
}

wxString BaseName(Document const& doc) {
	wxString name = to_wx(doc.name);
	for (auto ch : wxFileName::GetForbiddenChars(wxPATH_DOS)) name.Replace(wxString(ch), "_");
	return name.empty() ? _("Embedded Image") : name;
}

std::optional<Document> ReadProject(wxString const& path) {
	wxLogNull quiet;
	wxFile file(path);
	if (!file.IsOpened()) return {};
	auto length = file.Length();
	if (length <= 0 || length > static_cast<wxFileOffset>(kMaxProjectBytes)) return {};
	std::vector<uint8_t> bytes(static_cast<size_t>(length));
	if (file.Read(bytes.data(), bytes.size()) != length) return {};
	return DeserializeProject(bytes);
}

bool WriteProject(wxString const& path, Document const& doc) {
	wxLogNull quiet;
	auto bytes = SerializeProject(doc);
	if (bytes.empty()) return false;
	wxTempFile file(path);
	return file.IsOpened() && file.Write(bytes.data(), bytes.size()) && file.Commit();
}

void PsdMessage(wxWindow *parent, std::string const& message, bool success) {
	if (!message.empty()) wxMessageBox(wxGetTranslation(to_wx(message)), "PSD",
		wxOK | (success ? wxICON_INFORMATION : wxICON_ERROR), parent);
}

wxString RevisionPath(std::string const& directory, std::string const& key) {
	auto dir = agi::fs::path(directory) / "image-projects";
	return to_wx((dir / (key + ".aegiimg")).string());
}

} // namespace

RecentImages::RecentImages(wxString const& directory)
: profile(wxFileName(directory, "image-editor-recent.ini").GetFullPath()) {
	Read();
}

namespace {
constexpr int recent_limit = 12;
constexpr char const *hidden_keys[] = {"/Hidden/Clipboard", "/Hidden/Video", "/Hidden/Canvas"};

size_t QuickIndex(RecentKind kind) {
	return static_cast<size_t>(kind) - static_cast<size_t>(RecentKind::Clipboard);
}

wxSize ThumbnailSize(int width, int height) {
	double scale = std::min(140. / width, 84. / height);
	return {std::max(1, wxRound(width * scale)), std::max(1, wxRound(height * scale))};
}
}

// Use bounded local thumbnails so Home never probes previous image paths.
void RecentImages::Read() {
	wxLogNull quiet;
	files.clear();
	hidden = {};
	wxFileName file(profile);
	if (!file.FileExists() || file.GetSize() > 2 * 1024 * 1024) return;
	wxFileConfig config({}, {}, profile, {}, wxCONFIG_USE_LOCAL_FILE, wxConvUTF8);
	config.SetExpandEnvVars(false);
	for (size_t i = 0; i < hidden.size(); ++i) config.Read(hidden_keys[i], &hidden[i]);
	for (int i = 0; i < recent_limit; ++i) {
		auto key = wxString::Format("/Recent/%d/", i);
		RecentFileEntry entry;
		if (!config.Read(key + "Path", &entry.path) || entry.path.empty() ||
			!config.Read(key + "Width", &entry.width) || !config.Read(key + "Height", &entry.height) ||
			entry.width < 1 || entry.height < 1 || entry.width > 8192 || entry.height > 8192) continue;
		entry.name = wxFileName(entry.path).GetFullName();
		auto size = ThumbnailSize(entry.width, entry.height);
		wxMemoryBuffer data;
		if (config.Read(key + "Thumbnail", &data) && data.GetDataLen() == size_t(size.x * size.y * 4)) {
			auto *bytes = static_cast<uint8_t const *>(data.GetData());
			std::vector<uint8_t> pixels(bytes, bytes + data.GetDataLen());
			entry.thumb = wxBitmap(RGBAToWxImage(pixels, size.x, size.y));
		}
		files.push_back(std::move(entry));
	}
}

void RecentImages::Save() {
	wxLogNull quiet;
	wxMemoryInputStream empty("", 0);
	wxFileConfig config(empty, wxConvUTF8);
	config.DisableAutoSave();
	for (size_t i = 0; i < hidden.size(); ++i) {
		if (!hidden[i].empty()) config.Write(hidden_keys[i], hidden[i]);
	}
	int index = 0;
	for (auto const& file : files) {
		auto key = wxString::Format("/Recent/%d/", index++);
		config.Write(key + "Path", file.path);
		config.Write(key + "Width", file.width);
		config.Write(key + "Height", file.height);
		if (file.thumb.IsOk()) {
			auto bytes = WxImageToRGBA(file.thumb.ConvertToImage());
			wxMemoryBuffer data;
			data.AppendData(bytes.data(), bytes.size());
			config.Write(key + "Thumbnail", data);
		}
	}
	wxTempFileOutputStream out(profile);
	if (out.IsOk() && config.Save(out, wxConvUTF8)) out.Commit();
}

void RecentImages::SetQuickItem(RecentKind kind, wxImage const& image) {
	if (kind != RecentKind::Clipboard && kind != RecentKind::Video) return;
	auto& key = current[QuickIndex(kind)];
	key.clear();
	if (!image.IsOk()) return;
	// Store only a content identifier for a dismissed image. A different
	// clipboard image or video frame should appear automatically.
	auto pixels = static_cast<uInt>(image.GetWidth()) * image.GetHeight();
	auto crc = crc32(0, image.GetData(), pixels * 3);
	if (image.HasAlpha()) crc = crc32(crc, image.GetAlpha(), pixels);
	key = wxString::Format("%dx%d-%08lx", image.GetWidth(), image.GetHeight(), static_cast<unsigned long>(crc));
}

void RecentImages::SetCanvas(int width, int height) {
	current[QuickIndex(RecentKind::Canvas)] = wxString::Format("%dx%d", width, height);
}

bool RecentImages::Visible(RecentKind kind) const {
	if (kind == RecentKind::File) return !files.empty();
	auto i = QuickIndex(kind);
	return !current[i].empty() && current[i] != hidden[i];
}

bool RecentImages::HasHiddenItems() const {
	return std::any_of(hidden.begin(), hidden.end(), [](auto const& key) { return !key.empty(); });
}

bool RecentImages::Empty() const {
	return files.empty() && !Visible(RecentKind::Clipboard) && !Visible(RecentKind::Video) && !Visible(RecentKind::Canvas);
}

void RecentImages::Remove(RecentKind kind, wxString path) {
	Read();
	if (kind == RecentKind::File) std::erase_if(files, [&](auto const& entry) { return entry.path == path; });
	else hidden[QuickIndex(kind)] = current[QuickIndex(kind)];
	Save();
}

void RecentImages::Clear() {
	Read();
	files.clear();
	for (size_t i = 0; i < hidden.size(); ++i) if (!current[i].empty()) hidden[i] = current[i];
	Save();
}

void RecentImages::RestoreQuickItems() {
	Read();
	hidden = {};
	Save();
}

void RecentImages::Remember(wxString const& path, int width, int height, std::vector<uint8_t> const& pixels) {
	Read();
	std::erase_if(files, [&](auto const& entry) { return entry.path == path; });
	auto size = ThumbnailSize(width, height);
	auto thumb = ResampleRGBA(pixels, width, height, size.x, size.y, ResampleMethod::Bilinear);
	files.insert(files.begin(), RecentFileEntry{path, wxFileName(path).GetFullName(), width, height,
		wxBitmap(RGBAToWxImage(thumb, size.x, size.y))});
	if (files.size() > recent_limit) files.resize(recent_limit);
	Save();
}

wxString ImageFileWildcard() {
	wxString patterns = "*.aegiimg;*.psd;*.png;*.bmp;*.ico;*.tga;*.pcx;*.pnm;*.xpm";
#if wxUSE_LIBJPEG
	patterns += ";*.jpg;*.jpeg";
#endif
#if wxUSE_GIF
	patterns += ";*.gif";
#endif
#if wxUSE_LIBWEBP
	patterns += ";*.webp";
#endif
#if wxUSE_LIBTIFF
	patterns += ";*.tif;*.tiff";
#endif
	return _("Images and layered documents") + "|" + patterns + "|Photoshop (*.psd)|*.psd|" +
		_("Image project") + " (*.aegiimg)|*.aegiimg|" + _("All files (*.*)|*.*");
}

std::optional<Document> LoadImageFile(wxWindow *parent, wxString const& path, bool composite) {
	wxFileName file(path);
	wxString ext = file.GetExt().Lower();
	std::optional<Document> doc;
	if (ext == "psd") {
		std::string message;
		doc = ReadPsd(agi::fs::path(from_wx(path)), composite, message);
		if (parent) PsdMessage(parent, message, doc.has_value());
		if (!doc && !message.empty()) return {};
	}
	else if (ext == "aegiimg") doc = ReadProject(path);
	else {
		wxLogNull quiet;
		wxImage image;
		if (image.LoadFile(path) && image.IsOk() && image.GetWidth() <= 8192 && image.GetHeight() <= 8192)
			doc = Document::CreateFromImage(from_wx(file.GetName()), image.GetWidth(), image.GetHeight(),
				WxImageToRGBA(image), from_wx(_("Layer 1")), ImageResolution(image));
	}
	if (!doc) {
		if (parent) wxMessageBox(wxString::Format(_("Failed to load image: %s"), path), _("Image Embed"), wxOK | wxICON_WARNING, parent);
		return {};
	}
	doc->source_path = from_wx(path);
	return doc;
}

bool SaveLayeredFile(wxWindow *parent, Document const& doc, bool psd, bool send) {
	auto title = send ? _("Save a copy and edit in Photoshop") : psd ? _("Save as PSD") : _("Save Image Project");
	wxString suffix = psd ? ".psd" : ".aegiimg";
	wxString filter = psd ? wxString("Photoshop (*.psd)|*.psd") : _("Image project") + " (*.aegiimg)|*.aegiimg";
	wxFileDialog dialog(parent, title, {}, BaseName(doc) + (send ? " - Photoshop" : "") + suffix,
		filter, wxFD_SAVE | wxFD_OVERWRITE_PROMPT);
	if (dialog.ShowModal() != wxID_OK) return false;
	auto path = dialog.GetPath();
	if (!path.Lower().EndsWith(suffix)) {
		wxMessageBox(wxString::Format(_("Use the %s file extension for this format."), suffix), title, wxOK, parent);
		return false;
	}
	if (psd) {
		std::string message;
		bool saved = WritePsd(agi::fs::path(from_wx(path)), doc, message);
		PsdMessage(parent, message, saved);
		if (saved) return !send || OpenInPhotoshop(parent, path);
		if (!message.empty()) return false;
	}
	else if (WriteProject(path, doc)) return true;
	wxMessageBox(wxString::Format(_("Could not save %s."), path), title, wxOK | wxICON_ERROR, parent);
	return false;
}

void SavePhotoshopSource(wxWindow *parent, Document const& doc, bool open) {
	if (!doc.photoshop_source) return;
	auto title = open ? _("Save and open a copy of the embedded Photoshop source") : _("Export Embedded Photoshop Source");
	wxFileDialog dialog(parent, title, {}, BaseName(doc) + " - Source.psd", "Photoshop (*.psd)|*.psd",
		wxFD_SAVE | wxFD_OVERWRITE_PROMPT);
	if (dialog.ShowModal() != wxID_OK) return;
	auto path = dialog.GetPath();
	if (!path.Lower().EndsWith(".psd")) {
		wxMessageBox(wxString::Format(_("Use the %s file extension for this format."), ".psd"), title, wxOK, parent);
		return;
	}
	auto const& bytes = *doc.photoshop_source;
	wxTempFile file(path);
	if (!file.IsOpened() || !file.Write(bytes.data(), bytes.size()) || !file.Commit()) {
		wxMessageBox(wxString::Format(_("Could not save %s."), path), title, wxOK | wxICON_ERROR, parent);
		return;
	}
	if (open) OpenInPhotoshop(parent, path);
}

std::optional<Document> RestoreProject(image_embed::Request const& request, ProjectSettings& settings) {
	if (!image_embed::Matches(request.project, request.drawings)) return {};
	auto doc = ReadProject(RevisionPath(request.user_dir, request.project));
	if (doc) {
		// First byte stores the fit flag and compression used on this revision.
		auto flags = std::stoi(request.project.substr(0, 2), nullptr, 16);
		settings.fit = (flags & 128) != 0;
		settings.compression = std::clamp(flags & 127, 1, 100);
	}
	return doc;
}

bool SaveRevision(wxWindow *parent, Document const& doc, std::string const& directory,
	ProjectSettings settings, image_embed::Result& result) {
	if (!settings.retain) return true;
	std::random_device rng;
	std::string key(32, '0');
	constexpr char hex[] = "0123456789abcdef";
	for (size_t i = 0; i < key.size(); i += 2) {
		unsigned byte = i == 0 ? settings.compression | (settings.fit ? 128 : 0) : rng() & 255;
		key[i] = hex[byte >> 4];
		key[i+1] = hex[byte & 15];
	}
	key += "-" + image_embed::DrawingId(result.drawings);
	wxString path = RevisionPath(directory, key);
	if ((wxFileName(path).DirExists() || wxFileName(path).Mkdir(0700, wxPATH_MKDIR_FULL)) && WriteProject(path, doc)) {
		result.project = key;
		return true;
	}
	return wxMessageBox(_("Could not store the editable layers on this computer. Embed only the merged image?"),
		_("Image Embed"), wxYES_NO | wxNO_DEFAULT | wxICON_WARNING, parent) == wxYES;
}

} // namespace image_editor::ui
