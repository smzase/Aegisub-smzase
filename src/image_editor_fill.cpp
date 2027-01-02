// Copyright (c) 2026, Aegisub-smzase contributors
//
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.

#include "image_editor_fill.h"

#include "image_editor_actions.h"
#include "image_editor_controls.h"
#include "image_editor_dialogs.h"
#include "image_editor_inpaint.h"
#include "image_editor_more_filters.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <future>
#include <numbers>
#include <random>
#include <wx/dialog.h>
#include <wx/dir.h>
#include <wx/display.h>
#include <wx/filename.h>
#include <wx/log.h>
#include <wx/msgdlg.h>
#include <wx/statbmp.h>
#include <wx/stattext.h>
#include <wx/stdpaths.h>
#include <wx/timer.h>
#include <wx/wfstream.h>

namespace image_editor::ui {
namespace {

using Tile = Document::CutCopyBuffer;
using Pattern = LayerEffects::Pattern;
constexpr int builtins = static_cast<int>(Pattern::Noise) + 1;
wxString pattern_directory;
uint32_t selected_pattern = 0;

struct Preset {
	uint32_t id;
	wxString name;
	wxString Path() const {
		return wxFileName(pattern_directory, wxString::Format("P%08X-", id) + name + ".png").GetFullPath();
	}
};

// Keep the stable action ID in the filename. The chooser reads names without
// decoding every user's full-resolution tile on startup or opening Fill.
std::vector<Preset> ReadPresets() {
	wxLogNull quiet;
	std::vector<Preset> list;
	if (pattern_directory.empty() || !wxDirExists(pattern_directory)) return list;
	wxDir dir(pattern_directory);
	wxString file;
	if (!dir.IsOpened() || !dir.GetFirst(&file, "P????????-*.png", wxDIR_FILES)) return list;
	do {
		unsigned long id = 0;
		if (file.size() <= 14 || !file.Mid(1, 8).ToULong(&id, 16) || !id) continue;
		Preset p{static_cast<uint32_t>(id), file.Mid(10, file.size() - 14)};
		if (wxFileName(p.Path()).GetFullName() == file) list.push_back(std::move(p));
	} while (dir.GetNext(&file));
	std::sort(list.begin(), list.end(), [](auto const& a, auto const& b) { return a.name.CmpNoCase(b.name) < 0; });
	return list;
}

bool WriteTile(Preset const& preset, Tile const& tile) {
	wxLogNull quiet;
	wxFileName file(preset.Path());
	if (pattern_directory.empty() || file.FileExists() || (!file.DirExists() && !file.Mkdir(0700, wxPATH_MKDIR_FULL))) return false;
	wxTempFileOutputStream output(file.GetFullPath());
	if (!output.IsOk()) return false;
	auto image = RGBAToWxImage(tile.rgba, tile.width, tile.height);
	return image.IsOk() && image.SaveFile(output, wxBITMAP_TYPE_PNG) && output.IsOk() && output.Commit();
}

Tile LoadTile(Preset const& preset) {
	wxLogNull quiet;
	wxFileInputStream input(preset.Path());
	// Validate IHDR before wxImage allocates a buffer for an external PNG.
	constexpr uint8_t signature[] = {137, 80, 78, 71, 13, 10, 26, 10, 0, 0, 0, 13, 'I', 'H', 'D', 'R'};
	uint8_t header[24];
	if (!input.IsOk() || input.GetLength() > 300 * 1024 * 1024 ||
		input.Read(header, sizeof(header)).LastRead() != sizeof(header) || std::memcmp(header, signature, sizeof(signature))) return {};
	auto dimension = [](uint8_t const *p) { return p[0] || p[1] ? 0 : int(p[2]) * 256 + p[3]; };
	int width = dimension(header + 16), height = dimension(header + 20);
	if (!width || width > 8192 || !height || height > 8192 || input.SeekI(0) != 0) return {};
	wxImage image;
	if (!image.LoadFile(input, wxBITMAP_TYPE_PNG) || !image.IsOk() ||
		image.GetWidth() != width || image.GetHeight() != height) return {};
	return {0, 0, width, height, WxImageToRGBA(image)};
}

void StyleDialog(wxDialog& dialog) {
	dialog.SetFont(EditorFont(&dialog, 12));
	dialog.SetBackgroundColour(kPanelBodyBg);
	dialog.SetForegroundColour(kTextPrimary);
	ApplyDarkTitleBar(&dialog, kPanelHeaderBg);
}

wxStaticText *Label(wxWindow *parent, wxString const& name) {
	auto *text = new wxStaticText(parent, wxID_ANY, name);
	text->SetForegroundColour(kTextPrimary);
	return text;
}

wxBitmap TilePreview(Tile const& tile, int side) {
	double ratio = double(side) / std::max(tile.width, tile.height);
	int w = std::max(1, wxRound(tile.width * ratio)), h = std::max(1, wxRound(tile.height * ratio));
	auto pixels = ResampleRGBA(tile.rgba, tile.width, tile.height, w, h, ResampleMethod::Bilinear);
	wxBitmap preview(side, side);
	wxMemoryDC dc(preview);
	ClearPanel(dc, kInputBg);
	int cell = std::max(1, side / 10);
	int x0 = (side - w) / 2, y0 = (side - h) / 2;
	for (int y = 0; y < h; y += cell) {
		for (int x = 0; x < w; x += cell) {
			int value = (x / cell + y / cell) % 2 ? 166 : 215;
			dc.SetBrush(wxBrush(wxColour(value, value, value)));
			dc.DrawRectangle(x0 + x, y0 + y, std::min(cell, w - x), std::min(cell, h - y));
		}
	}
	dc.DrawBitmap(wxBitmap(RGBAToWxImage(pixels, w, h)), x0, y0, true);
	dc.SelectObject(wxNullBitmap);
	return preview;
}

std::optional<wxString> AskName(wxWindow *parent, wxString const& title, Tile const& tile,
	Preset const& preset, std::vector<Preset> const& list) {
	wxDialog dialog(parent, wxID_ANY, title);
	StyleDialog(dialog);
	auto *root = new wxBoxSizer(wxHORIZONTAL);
	int pad = dialog.FromDIP(12);
	auto *info = new wxBoxSizer(wxVERTICAL);
	info->Add(new wxStaticBitmap(&dialog, wxID_ANY, TilePreview(tile, dialog.FromDIP(78))), 0, wxALIGN_CENTER_HORIZONTAL);
	info->Add(Label(&dialog, wxString::Format(wxString::FromUTF8("%d × %d px"), tile.width, tile.height)), 0, wxALIGN_CENTER_HORIZONTAL | wxTOP, pad / 2);
	root->Add(info, 0, wxALL, pad);
	auto *form = new wxBoxSizer(wxVERTICAL);
	form->Add(Label(&dialog, _("Name")), 0, wxBOTTOM, pad / 2);
	auto *input = new wxTextCtrl(&dialog, wxID_ANY, preset.name, wxDefaultPosition, dialog.FromDIP(wxSize(228, 24)), wxBORDER_NONE);
	input->SetBackgroundColour(kInputBg);
	input->SetForegroundColour(kTextPrimary);
	input->SetMaxLength(80);
	input->SetMargins(dialog.FromDIP(4), dialog.FromDIP(3));
	form->Add(input, 0, wxEXPAND | wxBOTTOM, pad);
	auto *buttons = new wxBoxSizer(wxHORIZONTAL);
	buttons->AddStretchSpacer();
	auto *ok = new EditorButton(&dialog, wxID_OK, _("OK"), ButtonStyle::Primary, wxSize(78, 26));
	ok->SetDefault();
	buttons->Add(ok, 0, wxRIGHT, pad / 2);
	buttons->Add(new EditorButton(&dialog, wxID_CANCEL, _("Cancel"), ButtonStyle::Outline, wxSize(78, 26)));
	form->AddStretchSpacer();
	form->Add(buttons, 0, wxEXPAND);
	root->Add(form, 1, wxEXPAND | wxTOP | wxBOTTOM | wxRIGHT, pad);
	dialog.SetSizerAndFit(root);
	dialog.CentreOnParent();
	input->SetFocus();
	input->SelectAll();
	while (dialog.ShowModal() == wxID_OK) {
		auto name = input->GetValue().Trim().Trim(false);
		bool valid = !name.empty() && name != "." && name != "..";
		for (auto ch : wxFileName::GetForbiddenChars(wxPATH_DOS)) if (name.Contains(wxString(ch))) valid = false;
		if (!valid) wxMessageBox(_("Enter a valid pattern name without file path characters."), title, wxOK | wxICON_INFORMATION, parent);
		else if (std::any_of(list.begin(), list.end(), [&](auto const& other) { return preset.id != other.id && name.CmpNoCase(other.name) == 0; }))
			wxMessageBox(_("A pattern with that name already exists."), title, wxOK | wxICON_INFORMATION, parent);
		else return name;
		input->SetFocus();
		input->SelectAll();
	}
	return {};
}

enum class Source { Solid, Procedural, Custom, History };
struct Settings {
	RGBA color, background;
	int opacity = 100;
	BlendMode mode = BlendMode::Normal;
	bool preserve = false;
	Source source = Source::Solid;
	Pattern builtin = Pattern::Checkerboard;
	int scale = 100, angle = 0;
	uint32_t pattern_id = 0;
	bool operator==(Settings const&) const = default;
};

std::vector<int> Encode(Settings const& s) {
	return {s.color.r, s.color.g, s.color.b, s.color.a, s.opacity, int(s.mode), s.preserve, int(s.source),
		int(s.builtin), s.scale, s.angle, s.background.r, s.background.g, s.background.b, s.background.a,
		int(s.pattern_id >> 16), int(s.pattern_id & 65535)};
}

std::optional<Settings> Decode(std::span<int const> v) {
	if (v.size() != 5 && v.size() != 17) return {};
	auto byte = [](int i) { return i >= 0 && i <= 255; };
	if (!std::all_of(v.begin(), v.begin() + 4, byte) || v[4] < 1 || v[4] > 100) return {};
	Settings s;
	s.color = {uint8_t(v[0]), uint8_t(v[1]), uint8_t(v[2]), uint8_t(v[3])};
	s.opacity = v[4];
	if (v.size() == 5) return s;
	if (v[5] < 0 || v[5] >= int(BlendMode::Count) || v[6] < 0 || v[6] > 1 || v[7] < 0 || v[7] > int(Source::History) ||
		v[8] < 0 || v[8] >= builtins || v[9] < 1 || v[9] > 1000 || v[10] < -180 || v[10] > 180 ||
		!std::all_of(v.begin() + 11, v.begin() + 15, byte) || v[15] < 0 || v[15] > 65535 || v[16] < 0 || v[16] > 65535) return {};
	s.mode = static_cast<BlendMode>(v[5]);
	s.preserve = v[6] != 0;
	s.source = static_cast<Source>(v[7]);
	s.builtin = static_cast<Pattern>(v[8]);
	s.scale = v[9];
	s.angle = v[10];
	s.background = {uint8_t(v[11]), uint8_t(v[12]), uint8_t(v[13]), uint8_t(v[14])};
	s.pattern_id = (uint32_t(v[15]) << 16) | uint32_t(v[16]);
	if ((s.source == Source::Custom) != (s.pattern_id != 0)) return {};
	return s;
}

bool ValidPixels(Layer const& layer, bool mask) {
	if (layer.IsEmpty()) return false;
	size_t count = static_cast<size_t>(layer.width) * layer.height;
	return layer.rgba.size() == count * 4 && (!mask || layer.has_mask) && (!layer.has_mask || layer.mask.size() == count);
}

Layer const *HistorySource(Document const& doc) {
	if (doc.history_brush_index < 0 || doc.history_brush_index >= static_cast<int>(doc.history.size())) return nullptr;
	auto const& snapshot = doc.history[doc.history_brush_index];
	if (snapshot.width != doc.width || snapshot.height != doc.height) return nullptr;
	for (auto const& old : snapshot.layers) {
		if (old->id == doc.ActiveLayer()->id && ValidPixels(*old, doc.editing_mask)) return old.get();
	}
	return nullptr;
}

RGBA ReadPixel(Layer const& layer, int x, int y, bool mask) {
	x -= layer.x;
	y -= layer.y;
	if (x < 0 || y < 0 || x >= layer.width || y >= layer.height) return mask ? RGBA{255, 255, 255} : RGBA{0, 0, 0, 0};
	size_t i = static_cast<size_t>(y) * layer.width + x;
	if (mask) return {layer.mask[i], layer.mask[i], layer.mask[i]};
	auto *p = layer.rgba.data() + i * 4;
	return {p[0], p[1], p[2], p[3]};
}

LayerEffects PatternSettings(Settings const& s) {
	LayerEffects fx;
	fx.pattern = s.builtin;
	fx.pattern_scale = s.scale;
	fx.pattern_angle = s.angle;
	fx.pattern_fg = s.color;
	fx.pattern_bg = s.background;
	return fx;
}

// Wrap both neighbours when filtering across a tile boundary. Interpolation
// in premultiplied colour avoids dark fringes around transparent artwork.
struct TileSampler {
	Tile const& tile;
	double dx, dy;
	TileSampler(Tile const& image, Settings const& s) : tile(image) {
		double angle = s.angle * std::numbers::pi / 180.;
		dx = std::cos(angle) * 100. / s.scale;
		dy = -std::sin(angle) * 100. / s.scale;
	}

	RGBA Sample(int x, int y) const {
		auto pixel = [&](int u, int v) { return tile.rgba.data() + (static_cast<size_t>(v) * tile.width + u) * 4; };
		if (dx == 1 && dy == 0) {
			auto p = pixel(x % tile.width, y % tile.height);
			return {p[0], p[1], p[2], p[3]};
		}
		double u = (x + .5) * dx + (y + .5) * dy - .5;
		double v = (y + .5) * dx - (x + .5) * dy - .5;
		int ix = static_cast<int>(std::floor(u)), iy = static_cast<int>(std::floor(v));
		double tx = u - ix, ty = v - iy;
		int left = ix % tile.width, top = iy % tile.height;
		if (left < 0) left += tile.width;
		if (top < 0) top += tile.height;
		int right = (left + 1) % tile.width, bottom = (top + 1) % tile.height;
		double r = 0, g = 0, b = 0, alpha = 0;
		auto add = [&](uint8_t const *p, double weight) {
			weight *= p[3];
			r += p[0] * weight;
			g += p[1] * weight;
			b += p[2] * weight;
			alpha += weight;
		};
		add(pixel(left, top), (1 - tx) * (1 - ty));
		add(pixel(right, top), tx * (1 - ty));
		add(pixel(left, bottom), (1 - tx) * ty);
		add(pixel(right, bottom), tx * ty);
		if (alpha < .5) return {0, 0, 0, 0};
		return {uint8_t(r / alpha + .5), uint8_t(g / alpha + .5), uint8_t(b / alpha + .5), uint8_t(alpha + .5)};
	}
};

RGBA BlendFill(RGBA old, RGBA ink, Settings const& s, int coverage, bool preserve, int x, int y) {
	// Restoring history interpolates both alpha and colour. A transparent
	// history pixel can erase a later stroke unless alpha is protected.
	if (s.source == Source::History && !preserve)
		return filters::MixEffect(old, ink, (coverage * s.opacity + 127) / 255, s.mode, x, y);
	if (!ink.a) return old;
	RGBA result;
	if (s.mode == BlendMode::Dissolve) {
		int percent = (coverage * s.opacity * ink.a + 32512) / 65025;
		ink.a = 255;
		result = filters::MixEffect(old, ink, percent, s.mode, x, y);
	}
	else if (s.mode == BlendMode::Normal && s.opacity == 100 && coverage == 255 && ink.a == 255) result = ink;
	else {
		auto dst = old;
		if (preserve) dst.a = 255;
		result = BlendPixel(dst, ink, s.mode, coverage * s.opacity / 25500.f);
	}
	if (preserve) result.a = old.a;
	return result;
}

bool FitsCanvas(Document const& doc, Layer const& layer) {
	int64_t w = std::max<int64_t>(doc.width, int64_t(layer.x) + layer.width) - std::min(0, layer.x);
	int64_t h = std::max<int64_t>(doc.height, int64_t(layer.y) + layer.height) - std::min(0, layer.y);
	return w <= 16384 && h <= 16384 && w * h <= 8192 * 8192;
}

class FillEdit {
	Document& doc;
	Layer& live;
	SelectionMask const& region;
	RectI box;
	bool mask;
	bool extends, fits;
	std::optional<Layer> saved;

	bool Preserve(Settings const& s) const { return !mask && (s.preserve || live.lock_transparent); }

public:
	Layer const *const history;
	explicit FillEdit(Document& target, SelectionMask const *path = nullptr)
	: doc(target), live(*doc.ActiveLayer())
	, region(path ? *path : doc.selection)
	, box(region.active ? region.Bounds() : RectI{0, 0, doc.width, doc.height})
	, mask(doc.editing_mask)
	, extends(box.x < live.x || box.y < live.y || box.Right() > live.x + live.width || box.Bottom() > live.y + live.height)
	, fits(FitsCanvas(doc, live)), history(HistorySource(doc)) {}

	~FillEdit() { Restore(); }
	SelectionMask const& Region() const { return region; }
	bool Large() const {
		return int64_t(box.w) * box.h > 256 * 1024 || live.rgba.size() > 16 * 1024 * 1024 ||
			(extends && int64_t(doc.width) * doc.height > 4 * 1024 * 1024);
	}
	bool Fits(Settings const& s) const { return !extends || Preserve(s) || fits; }

	// Preview workers own their result and never mutate the live layer. Keep
	// the entire original only when there is a preview to roll back, including
	// geometry, masks, gradient pixels and placement metadata.
	std::unique_ptr<Layer> Render(Settings const& s, Tile const& tile, std::atomic<bool> const& stop) const {
		if (box.Empty() || stop || !Fits(s) || (s.source == Source::Custom && !tile.IsOk()) ||
			(s.source == Source::History && !history)) return {};
		bool preserve = Preserve(s);
		auto result = std::make_unique<Layer>(saved ? *saved : live);
		Document canvas;
		canvas.width = doc.width;
		canvas.height = doc.height;
		if (extends && !preserve) canvas.EnsureLayerCoversCanvas(*result);
		auto fx = PatternSettings(s);
		LayerEffects::Paint paint(fx, {0, 0, doc.width, doc.height}, doc.width, doc.height);
		TileSampler sample(tile, s);
		int left = std::max(box.x, result->x), right = std::min(box.Right(), result->x + result->width);
		int top = std::max(box.y, result->y), bottom = std::min(box.Bottom(), result->y + result->height);
		bool changed = false;
		for (int y = top; y < bottom; ++y) {
			if (stop) return {};
			for (int x = left; x < right; ++x) {
				int coverage = region.Sample(x, y);
				if (!coverage) continue;
				auto old = ReadPixel(*result, x, y, mask);
				if (preserve && !old.a) continue;
				RGBA ink = s.color;
				switch (s.source) {
				case Source::Solid: break;
				case Source::Procedural: ink = paint.Texture(x, y); break;
				case Source::Custom: ink = sample.Sample(x, y); break;
				case Source::History: ink = ReadPixel(*history, x, y, mask); break;
				}
				if (mask) ink.r = ink.g = ink.b = uint8_t((299 * ink.r + 587 * ink.g + 114 * ink.b + 500) / 1000);
				auto next = BlendFill(old, ink, s, coverage, preserve, x, y);
				if (mask ? old.r == next.r : old == next) continue;
				changed = true;
				size_t i = static_cast<size_t>(y - result->y) * result->width + x - result->x;
				if (mask) result->mask[i] = next.r;
				else std::memcpy(result->rgba.data() + i * 4, &next, 4);
			}
		}
		if (!changed || stop) return {};
		if (mask && result->adjustment.kind == AdjustmentKind::Gradient) canvas.UpdateFillLayer(*result);
		return result;
	}

	bool Restore() {
		if (!saved) return false;
		live = std::move(*saved);
		saved.reset();
		return true;
	}

	bool Display(std::unique_ptr<Layer> result) {
		if (!result) return Restore();
		if (!saved) saved.emplace(std::move(live));
		live = std::move(*result);
		return true;
	}

	bool Commit() {
		if (!saved) return false;
		doc.PushHistory("Fill");
		saved.reset();
		return true;
	}
};

enum class Contents { Foreground, Background, Color, ContentAware, Pattern, History, Black, Gray, White };

class FillDialog final : public wxDialog {
	Document& doc;
	FillEdit& edit;
	std::function<void()> refresh;
	RGBA foreground, background, color, pattern_fg, pattern_bg;
	std::vector<Contents> choices;
	int contents_index = 0;
	std::vector<Preset> presets;
	bool loaded = false;
	std::shared_ptr<Tile const> tile = std::make_shared<Tile>();
	wxBoxSizer *form = new wxBoxSizer(wxVERTICAL);
	wxBoxSizer *pattern_options = new wxBoxSizer(wxVERTICAL);
	wxBoxSizer *blend_options = new wxBoxSizer(wxVERTICAL);
	wxBoxSizer *colors;
	EditorChoice *contents, *pattern, *mode;
	EditorNumber *scale, *angle, *opacity;
	EditorButton *swatch, *thumb, *rename, *remove, *ok;
	EditorCheck *preserve, *preview;
	wxStaticText *notice;
	wxTimer timer{this};
	std::atomic<bool> stop{false};
	std::optional<Settings> displayed;
	Settings rendering;
	std::future<std::unique_ptr<Layer>> job;

	Contents Type() const { return choices[contents_index]; }
	int CustomIndex() const { return pattern->GetSelection() - builtins; }
	Settings Values() const {
		Settings s;
		s.mode = static_cast<BlendMode>(mode->GetSelection());
		s.opacity = opacity->GetValue();
		s.preserve = preserve->GetValue();
		switch (Type()) {
		case Contents::Foreground: s.color = foreground; break;
		case Contents::Background: s.color = background; break;
		case Contents::Color: s.color = color; break;
		case Contents::Black: s.color = {0, 0, 0}; break;
		case Contents::Gray: s.color = {128, 128, 128}; break;
		case Contents::White: s.color = {255, 255, 255}; break;
		case Contents::History: s.source = Source::History; break;
		case Contents::ContentAware: break;
		case Contents::Pattern:
			s.scale = scale->GetValue();
			s.angle = angle->GetValue();
			if (CustomIndex() < 0) {
				s.source = Source::Procedural;
				s.builtin = static_cast<Pattern>(pattern->GetSelection());
				s.color = pattern_fg;
				s.background = pattern_bg;
			}
			else {
				s.source = Source::Custom;
				s.pattern_id = presets[CustomIndex()].id;
			}
			break;
		}
		return s;
	}

	void ClearPreview() {
		displayed.reset();
		if (edit.Restore() && refresh) refresh();
	}

	bool Previewing() const { return preview->GetValue() && preview->IsThisEnabled() && ok->IsThisEnabled(); }
	void Schedule() {
		stop = true;
		if (!Previewing() && !job.valid()) {
			timer.Stop();
			ClearPreview();
		}
		else timer.StartOnce(job.valid() ? 15 : 48);
	}

	void Present(std::unique_ptr<Layer> result) {
		displayed = rendering;
		if (edit.Display(std::move(result)) && refresh) refresh();
	}

	void Tick() {
		if (job.valid()) {
			if (job.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) {
				timer.StartOnce(15);
				return;
			}
			auto result = job.get();
			if (!stop && Previewing() && rendering == Values()) Present(std::move(result));
		}
		if (!Previewing()) { ClearPreview(); return; }
		rendering = Values();
		if (displayed == rendering) return;
		stop = false;
		if (!edit.Large()) Present(edit.Render(rendering, *tile, stop));
		else {
			job = std::async(std::launch::async, [this, settings = rendering, image = tile] {
				return edit.Render(settings, *image, stop);
			});
			timer.StartOnce(15);
		}
	}

	wxBoxSizer *Row(wxBoxSizer *parent, wxString const& name) {
		auto *row = new wxBoxSizer(wxHORIZONTAL);
		auto *label = Label(this, name);
		label->SetMinSize(FromDIP(wxSize(100, -1)));
		row->Add(label, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(6));
		parent->Add(row, 0, wxEXPAND | wxBOTTOM, FromDIP(7));
		return row;
	}

	void PatternPreview() {
		if (CustomIndex() >= 0) {
			thumb->SetBitmap(tile->IsOk() ? TilePreview(*tile, FromDIP(42)) : wxNullBitmap);
			return;
		}
		auto fx = PatternSettings(Values());
		LayerEffects::Paint paint(fx, {0, 0, 42, 42}, 42, 42);
		Tile sample{0, 0, 42, 42, std::vector<uint8_t>(42 * 42 * 4)};
		for (int y = 0; y < 42; ++y) {
			for (int x = 0; x < 42; ++x) {
				auto pixel = paint.Texture(x, y);
				std::memcpy(sample.rgba.data() + (y * 42 + x) * 4, &pixel, 4);
			}
		}
		thumb->SetBitmap(TilePreview(sample, FromDIP(42)));
	}

	void UpdateOptions() {
		bool aware = Type() == Contents::ContentAware;
		bool patterns = Type() == Contents::Pattern;
		bool custom = patterns && CustomIndex() >= 0;
		pattern_options->ShowItems(patterns);
		colors->ShowItems(patterns && !custom);
		blend_options->ShowItems(!aware);
		preview->Enable(!aware);
		rename->Enable(custom && tile->IsOk());
		remove->Enable(custom);
		auto s = Values();
		swatch->Show(!aware && s.source == Source::Solid);
		swatch->SetBackgroundColour(ToWx(s.color));
		swatch->Refresh(false);
		if (patterns) PatternPreview();
		wxString error;
		if (custom && !tile->IsOk()) error = _("Could not load the selected pattern.");
		else if (!aware && !edit.Fits(s)) error = _("The fill would exceed the maximum layer size.");
		ok->Enable(error.empty());
		notice->SetLabel(error);
		notice->Show(!error.empty());
		Fit();
		Layout();
		Schedule();
	}

	void SelectPattern() {
		if (CustomIndex() >= 0) {
			auto const& preset = presets[CustomIndex()];
			selected_pattern = preset.id;
			tile = std::make_shared<Tile>(LoadTile(preset));
		}
		else {
			selected_pattern = 0;
			tile = std::make_shared<Tile>();
		}
		UpdateOptions();
	}

	void SelectContents() {
		int next = contents->GetSelection();
		if (next < 0) return;
		if (choices[next] == Contents::Color) {
			auto picked = ShowPsColorPicker(this, _("Select Fill Color"), color);
			if (!picked) { contents->SetSelection(contents_index); return; }
			color = *picked;
		}
		contents_index = next;
		if (Type() == Contents::Pattern && !loaded) {
			loaded = true;
			presets = ReadPresets();
			int desired = 0;
			for (auto const& p : presets) {
				int index = pattern->Append(p.name);
				if (p.id == selected_pattern) desired = index;
			}
			pattern->SetSelection(desired);
			SelectPattern();
		}
		else UpdateOptions();
	}

	void RenamePattern() {
		if (CustomIndex() < 0 || !tile->IsOk()) return;
		auto& preset = presets[CustomIndex()];
		auto next = AskName(this, _("Rename Pattern"), *tile, preset, presets);
		if (!next || *next == preset.name) return;
		Preset updated{preset.id, *next};
		bool renamed;
		{
			wxLogNull quiet;
			renamed = wxRenameFile(preset.Path(), updated.Path(), false);
		}
		if (!renamed) {
			wxMessageBox(_("Could not rename the pattern."), GetTitle(), wxOK | wxICON_ERROR, this);
			return;
		}
		preset = std::move(updated);
		int index = pattern->GetSelection();
		pattern->SetString(index, preset.name);
		pattern->SetSelection(index);
	}

	void DeletePattern() {
		int index = CustomIndex();
		if (index < 0) return;
		auto const& preset = presets[index];
		if (wxMessageBox(wxString::Format(_("Delete pattern “%s”?"), preset.name), _("Delete Pattern"),
			wxYES_NO | wxNO_DEFAULT | wxICON_QUESTION, this) != wxYES) return;
		bool deleted;
		{
			wxLogNull quiet;
			deleted = wxRemoveFile(preset.Path());
		}
		if (!deleted) {
			wxMessageBox(_("Could not delete the pattern."), GetTitle(), wxOK | wxICON_ERROR, this);
			return;
		}
		presets.erase(presets.begin() + index);
		pattern->Delete(index + builtins);
		pattern->SetSelection(presets.empty() ? 0 : builtins + std::min(index, int(presets.size()) - 1));
		SelectPattern();
	}

	void AddContents() {
		wxArrayString names;
		auto add = [&](Contents source, wxString const& name) {
			choices.push_back(source);
			names.Add(name);
		};
		add(Contents::Foreground, _("Foreground Color"));
		add(Contents::Background, _("Background Color"));
		add(Contents::Color, _("Color..."));
		if (edit.Region().active) add(Contents::ContentAware, _("Content-Aware"));
		add(Contents::Pattern, _("Pattern"));
		if (edit.history) add(Contents::History, _("History"));
		add(Contents::Black, _("Black"));
		add(Contents::Gray, _("50% Gray"));
		add(Contents::White, _("White"));
		auto *row = Row(form, _("Contents:"));
		contents = new EditorChoice(this, names, FromDIP(wxSize(160, 23)));
		contents->SetName(_("Contents:"));
		contents->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) { SelectContents(); });
		row->Add(contents, 1, wxALIGN_CENTER_VERTICAL);
		swatch = new EditorButton(this, wxID_ANY, {}, ButtonStyle::Swatch, wxSize(36, 23));
		swatch->SetName(_("Select Fill Color"));
		swatch->SetToolTip(_("Select Fill Color"));
		swatch->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
			if (auto picked = ShowPsColorPicker(this, _("Select Fill Color"), Values().color)) {
				color = *picked;
				contents_index = static_cast<int>(Contents::Color);
				contents->SetSelection(contents_index);
				UpdateOptions();
			}
		});
		row->Add(swatch, 0, wxLEFT | wxALIGN_CENTER_VERTICAL, FromDIP(6));
	}

	void AddPatternOptions() {
		auto *row = Row(pattern_options, _("Custom Pattern"));
		thumb = new EditorButton(this, wxID_ANY, {}, ButtonStyle::Tool, wxSize(48, 48));
		thumb->SetName(_("Choose Pattern"));
		thumb->SetToolTip(_("Choose Pattern"));
		thumb->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { pattern->Popup(); });
		row->Add(thumb, 0, wxRIGHT | wxALIGN_CENTER_VERTICAL, FromDIP(6));
		auto *chooser = new wxBoxSizer(wxVERTICAL);
		wxArrayString names;
		for (auto name : {_("Checkerboard"), _("Stripes"), _("Dots"), _("Grid"), _("Weave"), _("Noise")}) names.Add(name);
		pattern = new EditorChoice(this, names, FromDIP(wxSize(148, 23)));
		pattern->SetName(_("Custom Pattern"));
		pattern->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) { SelectPattern(); });
		chooser->Add(pattern, 0, wxEXPAND);
		auto *tools = new wxBoxSizer(wxHORIZONTAL);
		rename = IconButton(this, MakeToolIcon(ToolId::Pencil, FromDIP(16)), _("Rename Pattern"));
		remove = IconButton(this, MakeLayerTrashIcon(FromDIP(16)), _("Delete Pattern"));
		rename->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { RenamePattern(); });
		remove->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { DeletePattern(); });
		tools->Add(rename, 0, wxRIGHT, FromDIP(4));
		tools->Add(remove);
		chooser->Add(tools, 0, wxTOP, FromDIP(3));
		row->Add(chooser, 1, wxALIGN_CENTER_VERTICAL);
		colors = Row(pattern_options, _("Colors"));
		auto add_color = [&](RGBA& value, wxString const& name) {
			auto *button = new EditorButton(this, wxID_ANY, {}, ButtonStyle::Swatch, wxSize(55, 23));
			button->SetBackgroundColour(ToWx(value));
			button->SetName(name);
			button->SetToolTip(name);
			button->Bind(wxEVT_BUTTON, [this, button, name, &value](wxCommandEvent&) {
				if (auto picked = ShowPsColorPicker(this, name, value)) {
					value = *picked;
					button->SetBackgroundColour(ToWx(value));
					button->Refresh(false);
					PatternPreview();
					Schedule();
				}
			});
			colors->Add(button, 0, wxRIGHT, FromDIP(6));
		};
		add_color(pattern_fg, _("Foreground Color"));
		add_color(pattern_bg, _("Background Color"));
		auto *geometry = Row(pattern_options, _("Scale"));
		scale = new EditorNumber(this, 1, 1000, 100, wxSize(76, 23), "%");
		scale->SetName(_("Scale"));
		geometry->Add(scale, 0, wxALIGN_CENTER_VERTICAL);
		geometry->AddStretchSpacer();
		geometry->Add(Label(this, _("Angle")), 0, wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, FromDIP(7));
		angle = new EditorNumber(this, -180, 180, 0, wxSize(68, 23), wxString::FromUTF8("°"));
		angle->SetName(_("Angle"));
		geometry->Add(angle, 0, wxALIGN_CENTER_VERTICAL);
		for (auto *field : {scale, angle}) field->Bind(wxEVT_SPINCTRL, [this](wxSpinEvent&) { PatternPreview(); Schedule(); });
		form->Add(pattern_options, 0, wxEXPAND);
	}

	void AddBlending() {
		auto *title = Label(this, _("Blending"));
		title->SetFont(GetFont().Bold());
		blend_options->Add(title, 0, wxTOP | wxBOTTOM, FromDIP(8));
		wxArrayString modes;
		for (int i = 0; i < int(BlendMode::Count); ++i) modes.Add(BlendModeName(static_cast<BlendMode>(i)));
		mode = new EditorChoice(this, modes, FromDIP(wxSize(202, 23)));
		mode->SetName(_("Mode"));
		mode->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) { Schedule(); });
		Row(blend_options, _("Mode"))->Add(mode, 1, wxALIGN_CENTER_VERTICAL);
		opacity = new EditorNumber(this, 1, 100, 100, wxSize(76, 23), "%");
		opacity->SetName(_("Opacity"));
		auto *row = Row(blend_options, _("Opacity"));
		row->Add(opacity, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));
		auto *slider = new EditorSlider(this, 100, 1, 100);
		slider->SetName(_("Opacity"));
		row->Add(slider, 1, wxALIGN_CENTER_VERTICAL);
		opacity->Bind(wxEVT_SPINCTRL, [this, slider](wxSpinEvent&) {
			slider->SetValue(opacity->GetValue());
			Schedule();
		});
		slider->Bind(wxEVT_SLIDER, [this, slider](wxCommandEvent&) {
			opacity->SetValue(slider->GetValue());
			Schedule();
		});
		preserve = new EditorCheck(this, wxID_ANY, _("Preserve Transparency"));
		preserve->SetValue(!doc.editing_mask && doc.ActiveLayer()->lock_transparent);
		preserve->Enable(!doc.editing_mask && !preserve->GetValue());
		preserve->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) { UpdateOptions(); });
		blend_options->Add(preserve, 0, wxTOP, FromDIP(3));
		form->Add(blend_options, 0, wxEXPAND);
	}

public:
	FillDialog(wxWindow *parent, Document& target, FillEdit& session, RGBA fg, RGBA bg, std::function<void()> update)
	: wxDialog(parent, wxID_ANY, _("Fill")), doc(target), edit(session), refresh(std::move(update))
	, foreground(fg), background(bg), color(fg), pattern_fg(fg), pattern_bg(bg) {
		StyleDialog(*this);
		AddContents();
		AddPatternOptions();
		AddBlending();
		notice = Label(this, {});
		form->Add(notice, 0, wxTOP, FromDIP(8));
		auto *buttons = new wxBoxSizer(wxVERTICAL);
		ok = new EditorButton(this, wxID_OK, _("OK"), ButtonStyle::Primary, wxSize(86, 26));
		ok->SetDefault();
		buttons->Add(ok, 0, wxEXPAND | wxBOTTOM, FromDIP(7));
		buttons->Add(new EditorButton(this, wxID_CANCEL, _("Cancel"), ButtonStyle::Outline, wxSize(86, 26)),
			0, wxEXPAND | wxBOTTOM, FromDIP(10));
		preview = new EditorCheck(this, wxID_ANY, _("Preview"));
		preview->SetValue(true);
		preview->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) { Schedule(); });
		buttons->Add(preview, 0, wxALIGN_CENTER_HORIZONTAL);
		auto *root = new wxBoxSizer(wxHORIZONTAL);
		root->Add(form, 1, wxEXPAND | wxALL, FromDIP(15));
		root->Add(buttons, 0, wxALL, FromDIP(12));
		SetSizer(root);
		Bind(wxEVT_TIMER, [this](wxTimerEvent&) {
			try { Tick(); }
			catch (std::exception const&) {
				preview->SetValue(false);
				ClearPreview();
				wxMessageBox(_("Unable to compute the fill. Try a smaller selection."), GetTitle(), wxOK | wxICON_ERROR, this);
			}
		}, timer.GetId());
		UpdateOptions();
		auto screen = wxDisplay(parent).GetClientArea();
		auto area = parent->GetScreenRect().Intersect(screen);
		Move(std::max(screen.x, area.GetRight() - GetSize().x - FromDIP(20)),
			std::max(screen.y, area.y + (area.height - GetSize().y - FromDIP(120)) / 2));
	}

	bool Run() {
		bool accepted = ShowModal() == wxID_OK && ok->IsEnabled();
		timer.Stop();
		auto s = Values();
		bool aware = Type() == Contents::ContentAware;
		if (!accepted || aware) {
			stop = true;
			if (job.valid()) job.wait();
			ClearPreview();
			return accepted && ContentAwareFill(GetParent(), doc, edit.Region());
		}
		try {
			if (job.valid()) {
				if (s != rendering) stop = true;
				auto result = job.get();
				if (!stop) Present(std::move(result));
			}
			if (displayed != s) {
				stop = false;
				edit.Display(edit.Render(s, *tile, stop));
			}
		}
		catch (std::exception const&) {
			ClearPreview();
			wxMessageBox(_("Unable to compute the fill. Try a smaller selection."), GetTitle(), wxOK | wxICON_ERROR, GetParent());
			return false;
		}
		if (!edit.Commit()) {
			if (refresh) refresh();
			return false;
		}
		CaptureActionParameters(Encode(s));
		return true;
	}
};

} // namespace

void SetPatternDirectory(wxString const& directory) {
	const auto base = directory.empty() ? wxStandardPaths::Get().GetUserDataDir() : directory;
	pattern_directory = wxFileName(base, "image-editor-patterns").GetFullPath();
	selected_pattern = 0;
}

void DefinePattern(wxWindow *parent, Document const& doc) {
	auto tile = doc.CopySelection(!doc.editing_mask);
	bool visible = false;
	for (size_t i = 3; i < tile.rgba.size(); i += 4) {
		if (tile.rgba[i]) { visible = true; break; }
	}
	if (!tile.IsOk() || !visible) {
		wxMessageBox(_("Select an area with visible pixels to define a pattern."), _("Define Pattern"), wxOK | wxICON_INFORMATION, parent);
		return;
	}
	auto list = ReadPresets();
	Preset preset{};
	int n = 1;
	do preset.name = wxString::Format(_("Pattern %d"), n++);
	while (std::any_of(list.begin(), list.end(), [&](auto const& other) { return other.name.CmpNoCase(preset.name) == 0; }));
	auto name = AskName(parent, _("Pattern Name"), tile, preset, list);
	if (!name) return;
	preset.name = *name;
	std::random_device random;
	do preset.id = random();
	while (!preset.id || std::any_of(list.begin(), list.end(), [&](auto const& other) { return other.id == preset.id; }));
	if (WriteTile(preset, tile)) selected_pattern = preset.id;
	else wxMessageBox(_("Could not save the pattern."), _("Define Pattern"), wxOK | wxICON_ERROR, parent);
}

bool CanFill(Document const& doc) {
	auto *layer = doc.ActiveLayer();
	if (!layer || doc.stroke.active || doc.previewing_filter || layer->IsLockedForPaint(doc.editing_mask) ||
		!ValidPixels(*layer, doc.editing_mask) || (!doc.editing_mask && layer->text_meta.active)) return false;
	return !doc.selection.active || (doc.selection.width == doc.width && doc.selection.height == doc.height &&
		doc.selection.alpha.size() == static_cast<size_t>(doc.width) * doc.height);
}

bool QuickFill(Document& doc, RGBA color, bool preserve, SelectionMask const *path) {
	if (!CanFill(doc)) return false;
	Settings s;
	s.color = color;
	s.preserve = !doc.editing_mask && (preserve || doc.ActiveLayer()->lock_transparent);
	FillEdit edit(doc, path);
	edit.Display(edit.Render(s, {}, std::atomic<bool>{false}));
	if (!edit.Commit()) return false;
	CaptureActionParameters(Encode(s));
	return true;
}

bool ShowFillDialog(wxWindow *parent, Document& doc, RGBA foreground, RGBA background,
	std::function<void()> const& refresh, SelectionMask const *path) {
	if (!CanFill(doc)) return false;
	FillEdit edit(doc, path);
	return FillDialog(parent, doc, edit, foreground, background, refresh).Run();
}

bool ReplayFill(Document& doc, std::span<int const> values) {
	auto settings = Decode(values);
	if (!settings || !CanFill(doc)) return false;
	if (values.size() == 5) {
		// Legacy actions used the original selection-fill alpha and mask rules.
		if (!FitsCanvas(doc, *doc.ActiveLayer())) return false;
		doc.FillSelection(settings->color, settings->opacity);
		return true;
	}
	FillEdit edit(doc);
	if (!edit.Fits(*settings) || (settings->source == Source::History && !edit.history)) return false;
	Tile tile;
	if (settings->source == Source::Custom) {
		for (auto const& preset : ReadPresets()) {
			if (preset.id == settings->pattern_id) { tile = LoadTile(preset); break; }
		}
		if (!tile.IsOk()) return false;
	}
	edit.Display(edit.Render(*settings, tile, std::atomic<bool>{false}));
	edit.Commit();
	return true;
}

} // namespace image_editor::ui
