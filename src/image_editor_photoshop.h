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
#include <wx/image.h>
#include <wx/string.h>

class wxMenu;
class wxWindow;

namespace image_editor::ui {

bool OpenInPhotoshop(wxWindow *parent, wxString const& input_psd);
void AppendPhotoshopTools(wxMenu& menu, Document const *doc);
bool IsPhotoshopTool(int id);
bool EditInPhotoshop(wxWindow *parent, Document& doc, bool use_embedded_source,
	std::function<void()> const& refresh, int command = 0);
std::optional<Document> CapturePhotoshopLayers(wxWindow *parent);
wxImage CapturePhotoshop(wxWindow *parent, wxString& title, PhotoshopSource *source = nullptr);

} // namespace image_editor::ui
