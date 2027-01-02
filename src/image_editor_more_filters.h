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

class wxMenu;
class wxWindow;

namespace image_editor::ui {

constexpr int LiquifyCommand = 25400;
constexpr int RepeatFilterCommand = 25401;
constexpr int LensCorrectionCommand = 25410;
constexpr int FilterGalleryCommand = 25500;

void AppendFilterCommands(wxMenu& menu, Document const* doc);
void AppendImageCommands(wxMenu& menu, Document const* doc);
bool HandleFilterCommand(int id, wxWindow* parent, Document& doc, std::function<void()> const& refresh);
void ApplyQuickFilter(Document& doc, bool sharpen);
bool CanRepeatFilter(Document const& doc);
bool CanFade(Document const& doc);
bool ShowFade(wxWindow *parent, Document& doc, std::function<void()> const& refresh);
std::vector<int> LastFadeParameters();
bool ApplyFade(Document& doc, int opacity, BlendMode mode);

char const *FilterActionName(int id);
std::vector<int> LastFilterParameters();
bool ReplayFilter(Document& doc, std::vector<int> const& parameters);

namespace filters {

bool IsFilterHistory(std::string const& action);
RGBA MixEffect(RGBA before, RGBA after, int opacity, BlendMode mode, int x, int y);

// Immutable source shared by the filter previews and the Liquify workspace.
// A layer mask is exposed as opaque grayscale and converted back on write.
struct Target {
	Layer& layer;
	SelectionMask const& selection;
	bool mask;
	std::vector<uint8_t> source;

	explicit Target(Document& doc);
	Target(Target const& base, std::vector<uint8_t> pixels);
	RGBA Pixel(int x, int y) const;
	RGBA Sample(float x, float y) const;
	RGBA Blend(int x, int y, RGBA result, bool apply_selection = true) const;
	void Store(int x, int y, RGBA result);
	void Restore();
	bool Changed() const;
};

bool ShowLiquify(wxWindow *parent, Target& target);

} // namespace filters
} // namespace image_editor::ui
