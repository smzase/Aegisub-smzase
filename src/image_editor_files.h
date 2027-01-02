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
#include "image_embed_exchange.h"

#include <array>
#include <wx/bitmap.h>
#include <wx/string.h>

class wxWindow;
namespace image_editor::ui {

// Pass a null parent to collect batch failures without a dialog per file.
std::optional<Document> LoadImageFile(wxWindow *parent, wxString const& path, bool composite);
bool SaveLayeredFile(wxWindow *parent, Document const& doc, bool psd, bool send = false);
void SavePhotoshopSource(wxWindow *parent, Document const& doc, bool open);
void ExportImage(wxWindow *parent, Document const& doc, bool png_only);
void ExportLayers(wxWindow *parent, Document const& doc, std::vector<int> const& selected_layer_ids);
wxString ImageFileWildcard();

struct RecentFileEntry {
	wxString path;
	wxString name;
	int width = 0, height = 0;
	wxBitmap thumb;
};

enum class RecentKind { File, Clipboard, Video, Canvas };

class RecentImages {
	wxString profile;
	std::vector<RecentFileEntry> files;
	std::array<wxString, 3> current, hidden;
	void Read();
	void Save();
public:
	explicit RecentImages(wxString const& directory);
	auto const& Entries() const { return files; }
	void Remember(wxString const& path, int width, int height, std::vector<uint8_t> const& pixels);
	void SetQuickItem(RecentKind kind, wxImage const& image);
	void SetCanvas(int width, int height);
	bool Visible(RecentKind kind) const;
	bool HasHiddenItems() const;
	bool Empty() const;
	void Remove(RecentKind kind, wxString path);
	void Clear();
	void RestoreQuickItems();
};

struct ProjectSettings {
	int compression = 15;
	bool fit = true;
	bool retain = true;
};

std::optional<Document> RestoreProject(image_embed::Request const& request, ProjectSettings& settings);
bool SaveRevision(wxWindow *parent, Document const& doc, std::string const& directory,
	ProjectSettings settings, image_embed::Result& result);

} // namespace image_editor::ui
