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

#include "image_editor_more_filters.h"

#include "image_editor_controls.h"

#include <wx/dialog.h>
#include <wx/display.h>
#include <wx/stattext.h>
#include <wx/timer.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <future>
#include <optional>
#include <string_view>
#include <utility>

namespace image_editor::ui {
namespace {

struct FadeSettings {
	int opacity = 100;
	BlendMode mode = BlendMode::Normal;
	bool operator==(FadeSettings const&) const = default;
};

std::optional<FadeSettings> last_fade;

bool FadeableAction(std::string const& action) {
	if (filters::IsFilterHistory(action)) return true;
	constexpr std::string_view operations[] = {
		"Clear", "Fill", "Content-Aware Fill", "Delete and Fill Selection", "Paint Bucket", "Magic Eraser", "Gradient", "Shape",
		"Fill Path", "Stroke Path", "Invert Layer Mask", "Brightness/Contrast", "Levels", "Curves",
		"Exposure", "Hue/Saturation", "Color Balance", "Black & White", "Invert", "Posterize", "Threshold",
		"Desaturate", "Auto Tone", "Auto Contrast", "Auto Color", "Brush", "Pencil", "Eraser", "Smudge",
		"Clone", "Clone Stamp", "Clone Mask", "Clone Merged", "Mask", "Heal", "History Brush", "Restore",
		"Blur", "Sharpen", "Adjust", "Dodge", "Burn", "Sponge", "Patch Tool", "Red Eye Tool"
	};
	for (auto name : operations) if (action == name) return true;
	// Canvas strokes are named with the translated tool label, including its key.
	auto label = wxString::FromUTF8(action);
	for (auto tool : {ToolId::Brush, ToolId::Pencil, ToolId::Eraser, ToolId::CloneStamp, ToolId::SpotHeal,
		ToolId::HistoryBrush, ToolId::Blur, ToolId::Sharpen, ToolId::Smudge, ToolId::AdjustmentBrush,
		ToolId::Dodge, ToolId::Burn, ToolId::Sponge}) {
		if (ToolDisplayName(tool) == label) return true;
	}
	return false;
}

bool SameProperties(Layer const& a, Layer const& b) {
	return a.id == b.id && a.name == b.name && a.visible == b.visible && a.parent_group_id == b.parent_group_id &&
		a.is_group == b.is_group && a.is_reference == b.is_reference && a.clipped == b.clipped &&
		a.has_mask == b.has_mask && a.mask_enabled == b.mask_enabled && a.blend_mode == b.blend_mode &&
		a.opacity == b.opacity && a.fill_opacity == b.fill_opacity && a.lock_all == b.lock_all &&
		a.lock_pixels == b.lock_pixels && a.lock_position == b.lock_position && a.lock_transparent == b.lock_transparent &&
		a.adjustment == b.adjustment && a.effects == b.effects && a.text_meta == b.text_meta;
}

bool SameBounds(Layer const& a, Layer const& b) {
	return a.width == b.width && a.height == b.height && a.x == b.x && a.y == b.y;
}

bool ValidPixels(Layer const& layer, bool mask) {
	if (layer.width <= 0 || layer.height <= 0 || layer.IsLockedForPaint(mask)) return false;
	size_t count = static_cast<size_t>(layer.width) * layer.height;
	if (mask) return layer.has_mask && layer.mask.size() == count;
	return layer.rgba.size() == count * 4;
}

struct Sources {
	Layer const& before;
	Layer const& after;
	bool mask;
};

// PushHistory shares identical layers, so the menu can reject unchanged,
// structural, and multi-layer commands without comparing any pixel buffers.
std::optional<Sources> FadeSources(Document const& doc) {
	if (doc.history_index < 1 || doc.history_index >= static_cast<int>(doc.history.size()) ||
		doc.stroke.active || doc.previewing_filter) return {};
	auto const& after = doc.history[doc.history_index];
	auto const& before = doc.history[doc.history_index - 1];
	auto *live = doc.ActiveLayer();
	if (!live || after.active_layer < 0 || after.active_layer >= static_cast<int>(after.layers.size()) ||
		after.width != doc.width || after.height != doc.height || before.width != after.width || before.height != after.height ||
		after.editing_mask != doc.editing_mask || !ValidPixels(*live, doc.editing_mask)) return {};
	auto const& current = after.layers[after.active_layer];
	if (!current || current->id != live->id || !SameBounds(*live, *current) || !SameProperties(*live, *current)) return {};
	// Video reference frames can be inserted independently of the image history.
	Layer const *original = nullptr;
	size_t previous = 0;
	for (auto const& layer : after.layers) {
		if (layer->is_reference) continue;
		while (previous < before.layers.size() && before.layers[previous]->is_reference) ++previous;
		if (previous == before.layers.size()) return {};
		auto const& old = before.layers[previous++];
		if (layer == old) continue;
		if (layer != current || old->id != current->id) return {};
		original = old.get();
	}
	while (previous < before.layers.size() && before.layers[previous]->is_reference) ++previous;
	if (!original || previous != before.layers.size() || !SameProperties(*original, *current) ||
		!ValidPixels(*original, doc.editing_mask) || !ValidPixels(*current, doc.editing_mask)) return {};
	if (!SameBounds(*original, *current)) {
		// Brushes and fills pad placed layers to the canvas on their first stroke.
		if (current->x != std::min(0, original->x) || current->y != std::min(0, original->y) ||
			current->x + current->width != std::max(doc.width, original->x + original->width) ||
			current->y + current->height != std::max(doc.height, original->y + original->height)) return {};
	}
	if (!FadeableAction(after.action_name)) return {};
	if ((after.action_name == "Shape" && doc.editing_mask) || (after.action_name == "Invert Layer Mask" && !doc.editing_mask)) return {};
	return Sources{*original, *current, doc.editing_mask};
}

// A fixed noise field makes the Dissolve pattern stable as opacity changes.
bool Dissolve(int x, int y, int opacity) {
	uint32_t h = static_cast<uint32_t>(x) * 374761393u + static_cast<uint32_t>(y) * 668265263u;
	h = (h ^ (h >> 13)) * 1274126177u;
	return ((h ^ (h >> 16)) & 65535u) * 100u < static_cast<uint32_t>(opacity) * 65536u;
}

RGBA FadePixel(RGBA a, RGBA b, FadeSettings options) {
	// Both snapshots already include selection feathering and brush coverage.
	// Blend the colour first, then interpolate the premultiplied endpoints.
	// Source-over compositing the snapshots would increase translucent alpha.
	if (options.mode != BlendMode::Normal && a.a && b.a) {
		uint8_t alpha = b.a;
		b.a = 255;
		b = BlendPixel(a, b, options.mode, 1.f);
		b.a = alpha;
	}
	int left = a.a * (100 - options.opacity), right = b.a * options.opacity;
	int total = left + right;
	if (!total) return b;
	auto channel = [&](int start, int end) {
		return static_cast<uint8_t>((start * left + end * right + total / 2) / total);
	};
	return {channel(a.r, b.r), channel(a.g, b.g), channel(a.b, b.b), static_cast<uint8_t>((total + 50) / 100)};
}

struct Span { size_t begin, end; };

class FadeEdit {
	Document& doc;
	Layer& layer;
	Sources sources;
	int channels;
	std::vector<uint8_t> expanded;
	std::vector<Span> spans;
	size_t changed_bytes = 0;
	FadeSettings displayed;

	auto const& Original() const { return sources.mask ? sources.before.mask : sources.before.rgba; }
	auto const& Before() const { return expanded.empty() ? Original() : expanded; }
	auto const& After() const { return sources.mask ? sources.after.mask : sources.after.rgba; }
	auto& Destination() { return sources.mask ? layer.mask : layer.rgba; }

	void AlignOriginal() {
		auto const& old = sources.before;
		expanded.assign(After().size(), sources.mask ? 255 : 0);
		size_t stride = static_cast<size_t>(old.width) * channels;
		for (int y = 0; y < old.height; ++y) {
			size_t target = static_cast<size_t>(y + old.y - layer.y) * layer.width + (old.x - layer.x);
			std::memcpy(expanded.data() + target * channels, Original().data() + y * stride, stride);
		}
	}

	void FindChanges() {
		auto const& before = Before();
		auto const& after = After();
		// Build sparse runs once on opening Fade. Small retouches only visit
		// these runs during drag previews, including on a large 8K canvas.
		for (size_t i = 0; i < after.size(); i += 1024) {
			size_t end = std::min(after.size(), i + 1024);
			if (!std::memcmp(before.data() + i, after.data() + i, end - i)) continue;
			if (!spans.empty() && spans.back().end == i) spans.back().end = end;
			else spans.push_back({i, end});
			changed_bytes += end - i;
		}
	}

public:
	FadeEdit(Document& document, Sources pair)
	: doc(document), layer(*doc.ActiveLayer()), sources(pair), channels(pair.mask ? 1 : 4) {
		if (Destination() != After()) return;
		if (!SameBounds(sources.before, layer)) AlignOriginal();
		FindChanges();
	}

	bool Empty() const { return spans.empty(); }
	bool Large() const { return changed_bytes > 512 * 1024; }
	bool Showing(FadeSettings options) const { return displayed == options; }

	std::vector<uint8_t> Render(FadeSettings options, std::atomic<bool> const& stop) const {
		// The two endpoints can be copied directly without a temporary buffer.
		if (!options.opacity || options == FadeSettings{}) return {};
		std::vector<uint8_t> result(changed_bytes);
		auto const& before = Before();
		auto const& after = After();
		auto *out = result.data();
		for (auto span : spans) {
			for (size_t i = span.begin; i < span.end; i += channels, out += channels) {
				if (!(i % 1024) && stop) return {};
				auto *a = before.data() + i;
				auto *b = after.data() + i;
				if (std::memcmp(a, b, channels) == 0) {
					std::memcpy(out, b, channels);
					continue;
				}
				if (options.mode == BlendMode::Dissolve) {
					size_t pixel = i / channels;
					int x = layer.x + static_cast<int>(pixel % layer.width);
					int y = layer.y + static_cast<int>(pixel / layer.width);
					std::memcpy(out, Dissolve(x, y, options.opacity) ? b : a, channels);
				}
				else if (sources.mask) {
					*out = FadePixel({*a, *a, *a}, {*b, *b, *b}, options).r;
				}
				else {
					auto pixel = FadePixel({a[0], a[1], a[2], a[3]}, {b[0], b[1], b[2], b[3]}, options);
					std::memcpy(out, &pixel, 4);
				}
			}
		}
		return result;
	}

	void Display(FadeSettings options, std::vector<uint8_t> const& result) {
		if (Showing(options)) return;
		size_t offset = 0;
		auto& pixels = Destination();
		for (auto span : spans) {
			auto *src = result.empty() ? (options.opacity ? After() : Before()).data() + span.begin : result.data() + offset;
			std::memcpy(pixels.data() + span.begin, src, span.end - span.begin);
			offset += span.end - span.begin;
		}
		displayed = options;
	}

	void Commit(FadeSettings options) {
		if (!Showing(options)) Display(options, Render(options, std::atomic<bool>{false}));
		if (!options.opacity && !expanded.empty()) layer = sources.before;
		else if (Destination() == After()) return;
		doc.PushHistory("Fade");
		last_fade = options;
	}
};

class FadeDialog final : public wxDialog {
	FadeEdit& edit;
	std::function<void()> refresh;
	EditorNumber *opacity;
	EditorChoice *mode;
	EditorCheck *preview;
	wxTimer timer{this};
	std::atomic<bool> stop{false};
	std::future<std::vector<uint8_t>> job;
	FadeSettings rendering;

	FadeSettings Settings() const {
		return {opacity->GetValue(), static_cast<BlendMode>(std::max(0, mode->GetSelection()))};
	}

	void Present(FadeSettings next, std::vector<uint8_t> const& result) {
		if (edit.Showing(next)) return;
		edit.Display(next, result);
		if (refresh) refresh();
	}

	void Schedule() {
		stop = true;
		if (!preview->GetValue()) {
			if (job.valid()) timer.StartOnce(15);
			else timer.Stop();
			Present({}, {});
		}
		else if (!timer.IsRunning()) timer.StartOnce(edit.Large() ? 32 : 15);
	}

	void Tick() {
		if (job.valid()) {
			if (job.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
				timer.StartOnce(15);
				return;
			}
			auto pixels = job.get();
			if (!stop && rendering == Settings()) Present(rendering, pixels);
		}
		if (!preview->GetValue() || edit.Showing(Settings())) return;
		stop = false;
		rendering = Settings();
		if (!edit.Large() || !rendering.opacity || rendering == FadeSettings{}) {
			Present(rendering, edit.Render(rendering, stop));
			return;
		}
		job = std::async(std::launch::async, [this, next = rendering] { return edit.Render(next, stop); });
		timer.StartOnce(15);
	}

	wxStaticText *Label(wxString const& name) {
		auto label = new wxStaticText(this, wxID_ANY, name);
		label->SetForegroundColour(kTextPrimary);
		return label;
	}

public:
	FadeDialog(wxWindow *parent, FadeEdit& session, wxString const& action, std::function<void()> update)
	: wxDialog(parent, wxID_ANY, wxString::Format(_("Fade %s"), action))
	, edit(session), refresh(std::move(update)) {
		SetFont(EditorFont(parent, 12));
		SetBackgroundColour(kPanelBodyBg);
		SetForegroundColour(kTextPrimary);
		ApplyDarkTitleBar(this, kPanelHeaderBg);

		auto body = new wxBoxSizer(wxHORIZONTAL);
		auto controls = new wxBoxSizer(wxVERTICAL);
		auto top = new wxBoxSizer(wxHORIZONTAL);
		top->Add(Label(_("Opacity")), 0, wxALIGN_CENTER_VERTICAL);
		top->AddStretchSpacer();
		opacity = new EditorNumber(this, 0, 100, 100, wxSize(66, 22), "%");
		opacity->SetName(_("Opacity"));
		top->Add(opacity, 0, wxALIGN_CENTER_VERTICAL);
		controls->Add(top, 0, wxEXPAND);
		auto slider = new EditorSlider(this, 100, 0, 100);
		slider->SetName(_("Opacity"));
		slider->SetMinSize(FromDIP(wxSize(246, 22)));
		controls->Add(slider, 0, wxEXPAND | wxBOTTOM, FromDIP(10));

		auto row = new wxBoxSizer(wxHORIZONTAL);
		row->Add(Label(_("Mode")), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(10));
		wxArrayString names;
		for (int i = 0; i < int(BlendMode::Count); ++i) names.Add(BlendModeName(static_cast<BlendMode>(i)));
		mode = new EditorChoice(this, names, FromDIP(wxSize(174, 22)));
		mode->SetName(_("Mode"));
		row->Add(mode, 1, wxALIGN_CENTER_VERTICAL);
		controls->Add(row, 0, wxEXPAND);
		body->Add(controls, 1, wxALL, FromDIP(15));

		auto actions = new wxBoxSizer(wxVERTICAL);
		auto ok = new EditorButton(this, wxID_OK, _("OK"), ButtonStyle::Primary, wxSize(86, 26));
		ok->SetDefault();
		actions->Add(ok, 0, wxEXPAND | wxBOTTOM, FromDIP(8));
		actions->Add(new EditorButton(this, wxID_CANCEL, _("Cancel"), ButtonStyle::Outline, wxSize(86, 26)),
			0, wxEXPAND | wxBOTTOM, FromDIP(10));
		preview = new EditorCheck(this, wxID_ANY, _("Preview"));
		preview->SetValue(true);
		actions->Add(preview, 0, wxALIGN_CENTER_HORIZONTAL);
		body->Add(actions, 0, wxALL, FromDIP(12));

		slider->Bind(wxEVT_SLIDER, [this, slider](wxCommandEvent&) {
			opacity->SetValue(slider->GetValue());
			Schedule();
		});
		opacity->Bind(wxEVT_SPINCTRL, [this, slider](wxSpinEvent&) {
			slider->SetValue(opacity->GetValue());
			Schedule();
		});
		mode->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) { Schedule(); });
		preview->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) { Schedule(); });
		Bind(wxEVT_TIMER, [this](wxTimerEvent&) { Tick(); });
		SetSizerAndFit(body);
		auto screen = wxDisplay(parent).GetClientArea();
		auto area = parent->GetScreenRect().Intersect(screen);
		Move(std::max(screen.x, area.GetRight() - GetSize().x - FromDIP(20)),
			std::max(screen.y, area.y + (area.height - GetSize().y) / 2));
	}

	bool Run() {
		bool accepted = ShowModal() == wxID_OK;
		timer.Stop();
		if (!accepted || Settings() != rendering) stop = true;
		if (job.valid()) {
			auto pixels = job.get();
			if (!stop) edit.Display(rendering, pixels);
		}
		if (!accepted) {
			Present({}, {});
			return false;
		}
		edit.Commit(Settings());
		if (refresh) refresh();
		return true;
	}
};

} // namespace

RGBA filters::MixEffect(RGBA before, RGBA after, int opacity, BlendMode mode, int x, int y) {
	if (before == after || opacity == 0) return before;
	if (mode == BlendMode::Dissolve) return Dissolve(x, y, opacity) ? after : before;
	return FadePixel(before, after, {opacity, mode});
}

bool CanFade(Document const& doc) {
	return FadeSources(doc).has_value();
}

bool ShowFade(wxWindow *parent, Document& doc, std::function<void()> const& refresh) {
	auto pair = FadeSources(doc);
	if (!pair) return false;
	FadeEdit edit(doc, *pair);
	if (edit.Empty()) return false;
	auto title = wxGetTranslation(wxString::FromUTF8(doc.history[doc.history_index].action_name));
	return FadeDialog(parent, edit, title, refresh).Run();
}

std::vector<int> LastFadeParameters() {
	if (!last_fade) return {};
	return {last_fade->opacity, static_cast<int>(last_fade->mode)};
}

bool ApplyFade(Document& doc, int opacity, BlendMode mode) {
	if (opacity < 0 || opacity > 100 || mode < BlendMode::Normal || mode >= BlendMode::Count) return false;
	auto pair = FadeSources(doc);
	if (!pair) return false;
	FadeEdit edit(doc, *pair);
	if (edit.Empty()) return false;
	edit.Commit({opacity, mode});
	return true;
}

} // namespace image_editor::ui
