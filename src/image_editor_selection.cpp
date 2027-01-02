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

#include "image_editor_selection.h"
#include "image_editor_commands.h"
#include "image_editor_controls.h"
#include "image_editor_dialogs.h"
#include "image_editor_inpaint.h"
#include "image_editor_more_filters.h"
#include "compat.h"

#include <algorithm>
#include <bitset>
#include <cmath>
#include <deque>
#include <random>
#include <wx/dialog.h>
#include <wx/display.h>
#include <wx/menu.h>
#include <wx/msgdlg.h>
#include <wx/stattext.h>
#include <wx/timer.h>

namespace image_editor::ui {

std::vector<uint8_t> CompositeChannel(Document const& doc, int channel) {
	auto rgba = doc.Composite();
	std::vector<uint8_t> pixels(rgba.size() / 4);
	for (size_t i = 0; i < pixels.size(); ++i) {
		auto *p = rgba.data() + i * 4;
		int v = channel ? p[channel - 1] : (54 * p[0] + 183 * p[1] + 19 * p[2]) / 256;
		pixels[i] = static_cast<uint8_t>((v * p[3] + 127) / 255);
	}
	return pixels;
}

namespace {

enum Command {
	ColorRange = SelectAndMaskCommand + 1, Grow, Similar, Smooth, Border, Expand, Contract, Feather,
	TransformSelection, SaveSelection, LoadSelection, DeleteSelection,
	FromTransparency, FromMask, RevealSelection, HideSelection
};

using Pixels = std::vector<uint8_t>;

bool CanMask(Layer const *layer) {
	return layer && !layer->is_group && !layer->is_reference && !layer->lock_all && !layer->lock_pixels;
}

Pixels LayerChannel(Document const& doc, Layer const& layer, bool mask) {
	Pixels alpha(static_cast<size_t>(doc.width) * doc.height);
	for (int y = std::max(0, layer.y); y < std::min(doc.height, layer.y + layer.height); ++y) {
		for (int x = std::max(0, layer.x); x < std::min(doc.width, layer.x + layer.width); ++x) {
			int i = (y - layer.y) * layer.width + x - layer.x;
			alpha[y * doc.width + x] = mask ? layer.mask[i] : layer.rgba[i * 4 + 3];
		}
	}
	return alpha;
}

void SetSelection(Document& doc, Pixels pixels, std::string const& label) {
	if (doc.selection.alpha == pixels) return;
	doc.selection.alpha = std::move(pixels);
	doc.selection.UpdateActiveFlag();
	doc.PushHistory(label);
}

void SmoothMask(Pixels& mask, int w, int h, float radius) {
	if (radius <= 0) return;
	mask = GaussianBlurAlpha(mask, w, h, std::max(.5f, radius * .5f));
	// A soft threshold removes isolated islands and rounds sharp corners while
	// retaining an anti-aliased transition approximately one pixel wide.
	for (auto& v : mask) v = static_cast<uint8_t>(std::clamp((v - 127.5f) * (1 + radius) + 128.f, 0.f, 255.f));
}

void Modify(Document& doc, int command, int amount) {
	auto& sel = doc.selection;
	switch (command) {
		case Expand: doc.ExpandSelection(amount); break;
		case Contract: doc.ContractSelection(amount); break;
		case Feather: doc.FeatherSelection(amount); break;
		case Smooth:
			SmoothMask(sel.alpha, doc.width, doc.height, static_cast<float>(amount));
			sel.UpdateActiveFlag();
			doc.PushHistory("Smooth Selection");
			break;
		case Border: {
			SelectionMask inner{doc.width, doc.height, true, sel.alpha, {}};
			inner.Contract((amount + 1) / 2);
			sel.Expand(amount / 2);
			sel.CombineMask(inner.alpha, SelectionOp::Subtract);
			doc.PushHistory("Border Selection");
			break;
		}
	}
}

// One row holds every red value for a green/blue pair. Doubling the radius
// of each previous pass covers the full tolerance interval with at most eight
// passes per channel, using a compact 2 MiB palette even on large images.
void GrowSelection(Document& doc, int tolerance, bool contiguous) {
	auto image = doc.Composite();
	auto const& selected = doc.selection.alpha;
	using Reds = std::bitset<256>;
	std::vector<Reds> palette(256 * 256);
	bool transparent = false;
	auto row = [](uint8_t const *p) { return p[1] + (p[2] << 8); };
	for (size_t i = 0; i < selected.size(); ++i) {
		if (!selected[i]) continue;
		auto pixel = image.data() + i * 4;
		if (!pixel[3]) transparent = true;
		else palette[row(pixel)].set(pixel[0]);
	}
	if (tolerance) {
		std::vector<Reds> temp(palette.size());
		for (int reach = 0; reach < tolerance;) {
			int step = std::min(reach + 1, tolerance - reach);
			for (auto& reds : palette) reds |= (reds << step) | (reds >> step);
			for (int stride : {1, 256}) {
				for (int i = 0; i < 256 * 256; ++i) {
					int value = (i / stride) & 255;
					temp[i] = palette[i];
					if (value >= step) temp[i] |= palette[i - step * stride];
					if (value + step < 256) temp[i] |= palette[i + step * stride];
				}
				palette.swap(temp);
			}
			reach += step;
		}
	}
	Pixels result = selected;
	auto matches = [&](int i) {
		auto pixel = image.data() + i * 4;
		return pixel[3] ? palette[row(pixel)].test(pixel[0]) : transparent;
	};
	int count = doc.width * doc.height;
	if (!contiguous) {
		for (int i = 0; i < count; ++i) if (!selected[i] && matches(i)) result[i] = 255;
	}
	else {
		std::deque<int> pending;
		auto visit = [&](int i) {
			if (result[i] || !matches(i)) return;
			result[i] = 255;
			pending.push_back(i);
		};
		auto expand = [&](int i) {
			if (i >= doc.width) visit(i - doc.width);
			if (i + doc.width < count) visit(i + doc.width);
			if (i % doc.width) visit(i - 1);
			if (i % doc.width + 1 < doc.width) visit(i + 1);
		};
		for (int i = 0; i < count; ++i) if (selected[i]) expand(i);
		while (!pending.empty()) {
			expand(pending.front());
			pending.pop_front();
		}
	}
	SetSelection(doc, std::move(result), contiguous ? "Grow" : "Similar");
}

class SelectionDialog : public wxDialog {
protected:
	wxBoxSizer *panel = new wxBoxSizer(wxVERTICAL);
	wxBoxSizer *root = new wxBoxSizer(wxHORIZONTAL);
	EditorButton *ok;

	SelectionDialog(wxWindow *parent, wxString const& title)
	: wxDialog(parent, wxID_ANY, title) {
		SetFont(EditorFont(this, 12));
		SetBackgroundColour(kPanelBodyBg);
		SetForegroundColour(kTextPrimary);
		ApplyDarkTitleBar(this, kPanelBodyBg);
		ok = new EditorButton(this, wxID_OK, _("OK"), ButtonStyle::Primary, wxSize(78, 26));
		ok->SetDefault();
	}

	void Finish() {
		auto *buttons = new wxBoxSizer(wxHORIZONTAL);
		buttons->AddStretchSpacer();
		buttons->Add(ok, 0, wxRIGHT, FromDIP(8));
		buttons->Add(new EditorButton(this, wxID_CANCEL, _("Cancel"), ButtonStyle::Outline, wxSize(78, 26)));
		panel->AddStretchSpacer();
		panel->Add(buttons, 0, wxEXPAND | wxTOP, FromDIP(12));
		root->Add(panel, 0, wxEXPAND | wxALL, FromDIP(14));
		SetSizerAndFit(root);
		CentreOnParent();
	}

	wxBoxSizer *Row(wxString const& label) {
		auto *row = new wxBoxSizer(wxHORIZONTAL);
		auto *caption = new wxStaticText(this, wxID_ANY, label);
		caption->SetForegroundColour(kTextPrimary);
		caption->SetMinSize(FromDIP(wxSize(100, -1)));
		row->Add(caption, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(6));
		panel->Add(row, 0, wxEXPAND | wxBOTTOM, FromDIP(6));
		return row;
	}

	EditorChoice *Choice(wxString const& label, wxArrayString const& items) {
		auto *choice = new EditorChoice(this, items, FromDIP(wxSize(185, 23)));
		Row(label)->Add(choice, 1, wxALIGN_CENTER_VERTICAL);
		return choice;
	}

	EditorCheck *Check(wxString const& label) {
		auto *check = new EditorCheck(this, wxID_ANY, label);
		panel->Add(check, 0, wxBOTTOM, FromDIP(5));
		return check;
	}

	EditorChoice *Operation(bool active) {
		wxArrayString names;
		names.Add(_("New Selection"));
		if (active) {
			names.Add(_("Add to Selection"));
			names.Add(_("Subtract from Selection"));
			names.Add(_("Intersect with Selection"));
		}
		return Choice(_("Operation"), names);
	}
};

bool CanPaintSelection(Document const& doc) {
	auto *layer = doc.ActiveLayer();
	if (!layer || layer->IsEmpty() || layer->IsLockedForPaint(doc.editing_mask)) return false;
	return doc.editing_mask ? layer->has_mask : !layer->text_meta.active;
}

struct StrokeOptions {
	RGBA color;
	int width = 1;
	StrokePosition location = StrokePosition::Center;
	BlendMode mode = BlendMode::Normal;
	int opacity = 100;
	bool preserve = false;
};

class StrokeDialog final : public SelectionDialog {
	StrokeOptions options;
	EditorNumber *width, *opacity;
	EditorChoice *mode;
	EditorCheck *preserve;
	std::array<EditorButton *, 3> positions{};

	void Section(wxString const& title) {
		auto *label = new wxStaticText(this, wxID_ANY, title);
		label->SetForegroundColour(kTextPrimary);
		label->SetFont(GetFont().Bold());
		panel->Add(label, 0, wxTOP | wxBOTTOM, FromDIP(7));
	}

	void Position(StrokePosition value) {
		options.location = value;
		for (size_t i = 0; i < positions.size(); ++i)
			positions[i]->SetSelected(i == static_cast<size_t>(value));
	}

public:
	StrokeDialog(wxWindow *parent, RGBA foreground, bool mask, bool locked)
	: SelectionDialog(parent, _("Stroke")) {
		options.color = foreground;
		Section(_("Stroke"));
		width = new EditorNumber(this, 1, 250, 1, wxSize(76, 23), " px");
		Row(_("Width"))->Add(width);
		auto *color = new EditorButton(this, wxID_ANY, {}, ButtonStyle::Swatch, wxSize(76, 23));
		color->SetBackgroundColour(ToWx(options.color));
		color->SetToolTip(_("Select Stroke Color"));
		color->Bind(wxEVT_BUTTON, [this, color](wxCommandEvent&) {
			if (auto next = ShowPsColorPicker(this, _("Select Stroke Color"), options.color)) {
				options.color = *next;
				color->SetBackgroundColour(ToWx(options.color));
				color->Refresh(false);
			}
		});
		Row(_("Color"))->Add(color);
		Section(_("Location"));
		auto *row = new wxBoxSizer(wxHORIZONTAL);
		auto location = [&](StrokePosition value, wxString const& label) {
			auto *button = new EditorButton(this, wxID_ANY, label, ButtonStyle::Tool, wxSize(86, 24));
			button->Bind(wxEVT_BUTTON, [this, value](wxCommandEvent&) { Position(value); });
			positions[static_cast<size_t>(value)] = button;
			row->Add(button, 1, wxRIGHT, FromDIP(3));
		};
		location(StrokePosition::Inside, _("Inside"));
		location(StrokePosition::Center, _("Center"));
		location(StrokePosition::Outside, _("Outside"));
		Position(options.location);
		panel->Add(row, 0, wxEXPAND | wxBOTTOM, FromDIP(7));
		Section(_("Blending"));
		wxArrayString modes;
		for (int i = 0; i < static_cast<int>(BlendMode::Count); ++i) modes.Add(BlendModeName(static_cast<BlendMode>(i)));
		mode = Choice(_("Mode"), modes);
		opacity = new EditorNumber(this, 1, 100, 100, wxSize(76, 23), "%");
		Row(_("Opacity"))->Add(opacity);
		preserve = Check(_("Preserve Transparency"));
		preserve->SetValue(locked && !mask);
		preserve->Enable(!locked && !mask);
		Finish();
	}

	std::optional<StrokeOptions> Run() {
		if (ShowModal() != wxID_OK) return std::nullopt;
		options.width = width->GetValue();
		options.mode = static_cast<BlendMode>(mode->GetSelection());
		options.opacity = opacity->GetValue();
		options.preserve = preserve->GetValue();
		return options;
	}
};

// Work on the selected area plus the outside stroke, not a pair of full
// canvas buffers. Zero padding beyond the image is handled by Contract().
SelectionMask StrokeCoverage(SelectionMask const& source, RectI& box, StrokeOptions const& options) {
	int outside = options.location == StrokePosition::Outside ? options.width : 0;
	if (options.location == StrokePosition::Center) outside = options.width / 2;
	int inside = options.width - outside;
	int x0 = std::max(0, box.x - outside), y0 = std::max(0, box.y - outside);
	int x1 = std::min(source.width, box.Right() + outside), y1 = std::min(source.height, box.Bottom() + outside);
	box = {x0, y0, x1 - x0, y1 - y0};
	SelectionMask edge;
	edge.Reset(box.w, box.h);
	edge.active = true;
	for (int y = 0; y < box.h; ++y) {
		auto *start = source.alpha.data() + static_cast<size_t>(y + box.y) * source.width + box.x;
		std::copy_n(start, box.w, edge.alpha.data() + static_cast<size_t>(y) * box.w);
	}
	auto inner = edge;
	edge.Expand(outside);
	inner.Contract(inside);
	edge.CombineMask(inner.alpha, SelectionOp::Subtract);
	return edge;
}

bool StrokeSelection(wxWindow *parent, Document& doc, RGBA foreground) {
	if (!CanPaintSelection(doc)) return false;
	auto& layer = *doc.ActiveLayer();
	bool mask = doc.editing_mask && layer.has_mask;
	SelectionMask transparency;
	if (!doc.selection.active) {
		transparency = {doc.width, doc.height, true, LayerChannel(doc, layer, mask), {}};
	}
	auto const& source = doc.selection.active ? doc.selection : transparency;
	auto box = source.Bounds();
	if (box.Empty()) {
		wxMessageBox(_("Select the area you want to stroke first."), _("Stroke"), wxOK | wxICON_INFORMATION, parent);
		return false;
	}
	auto options = StrokeDialog(parent, foreground, mask, layer.lock_transparent).Run();
	if (!options) return false;
	auto edge = StrokeCoverage(source, box, *options);
	if (!edge.active) return false;
	bool keep_alpha = !mask && (options->preserve || layer.lock_transparent);
	bool expand = !keep_alpha && (box.x < layer.x || box.y < layer.y ||
		box.Right() > layer.x + layer.width || box.Bottom() > layer.y + layer.height);
	if (expand) {
		int w = std::max(doc.width, layer.x + layer.width) - std::min(0, layer.x);
		int h = std::max(doc.height, layer.y + layer.height) - std::min(0, layer.y);
		if (w > 16384 || h > 16384 || static_cast<int64_t>(w) * h > 8192 * 8192) {
			wxMessageBox(_("The stroke would exceed the maximum layer size."), _("Stroke"), wxOK | wxICON_INFORMATION, parent);
			return false;
		}
		doc.EnsureLayerCoversCanvas(layer);
	}
	bool changed = expand;
	std::minstd_rand dissolve(4591);
	auto color = options->color;
	if (mask) {
		auto gray = static_cast<uint8_t>((299 * color.r + 587 * color.g + 114 * color.b + 500) / 1000);
		color.r = color.g = color.b = gray;
	}
	for (int y = std::max(box.y, layer.y); y < std::min(box.Bottom(), layer.y + layer.height); ++y) {
		for (int x = std::max(box.x, layer.x); x < std::min(box.Right(), layer.x + layer.width); ++x) {
			uint8_t alpha = edge.alpha[(y - box.y) * box.w + x - box.x];
			if (!alpha) continue;
			float amount = alpha * options->opacity / 25500.f;
			if (options->mode == BlendMode::Dissolve) {
				if (std::generate_canonical<float, 24>(dissolve) >= amount) continue;
				amount = 1.f;
			}
			size_t i = static_cast<size_t>(y - layer.y) * layer.width + (x - layer.x);
			if (mask) {
				auto& value = layer.mask[i];
				auto out = BlendPixel({value, value, value, 255}, color, options->mode, amount);
				changed |= value != out.r;
				value = out.r;
			}
			else {
				auto *p = layer.rgba.data() + i * 4;
				if (keep_alpha && !p[3]) continue;
				RGBA old{p[0], p[1], p[2], p[3]};
				auto dst = old;
				if (keep_alpha) dst.a = 255;
				auto out = BlendPixel(dst, color, options->mode, amount);
				if (keep_alpha) out.a = old.a;
				changed |= out != old;
				p[0] = out.r; p[1] = out.g; p[2] = out.b; p[3] = out.a;
			}
		}
	}
	if (changed) doc.PushHistory("Stroke");
	return changed;
}

class ChannelDialog final : public SelectionDialog {
	EditorChoice *channels;
	EditorChoice *operation = nullptr;
	EditorCheck *invert = nullptr;
	wxTextCtrl *name = nullptr;
	int command;
	int saved_count;
public:
	ChannelDialog(wxWindow *parent, Document const& doc, int id)
	: SelectionDialog(parent, id == SaveSelection ? _("Save Selection") : id == LoadSelection ? _("Load Selection") : _("Delete Selection Channel"))
	, command(id), saved_count(static_cast<int>(doc.saved_selections.size())) {
		wxArrayString items;
		if (command == SaveSelection) items.Add(_("New Channel"));
		for (auto const& [key, channel] : doc.saved_selections) items.Add(to_wx(key));
		if (command == LoadSelection) {
			items.Add("RGB");
			items.Add(_("Red"));
			items.Add(_("Green"));
			items.Add(_("Blue"));
		}
		channels = Choice(_("Channel"), items);
		if (command == SaveSelection) {
			int n = 1;
			while (doc.saved_selections.count("Alpha " + std::to_string(n))) ++n;
			name = new wxTextCtrl(this, wxID_ANY, wxString::Format("Alpha %d", n), wxDefaultPosition, FromDIP(wxSize(185, 23)), wxBORDER_NONE);
			name->SetBackgroundColour(kInputBg);
			name->SetForegroundColour(kTextPrimary);
			name->SetMaxLength(128);
			Row(_("Name"))->Add(name, 1, wxALIGN_CENTER_VERTICAL);
			name->SetFocus();
			name->SelectAll();
			channels->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) {
				name->Enable(channels->GetSelection() == 0);
				operation->Enable(!name->IsEnabled());
			});
			operation = Operation(true);
			operation->Disable();
		}
		else if (command == LoadSelection) {
			operation = Operation(doc.selection.active);
			invert = Check(_("Invert"));
		}
		Finish();
	}

	bool Apply(Document& doc) {
		while (ShowModal() == wxID_OK) {
			auto key = from_wx(channels->GetString(channels->GetSelection()));
			if (command == DeleteSelection) {
				doc.saved_selections.erase(key);
				doc.PushHistory("Delete Selection Channel");
				return true;
			}
			auto op = static_cast<SelectionOp>(operation->GetSelection());
			if (command == LoadSelection) {
				int channel = channels->GetSelection() - saved_count;
				auto pixels = channel < 0 ? doc.saved_selections.at(key)->alpha : CompositeChannel(doc, channel);
				if (invert->GetValue()) for (auto& v : pixels) v = 255 - v;
				doc.selection.CombineMask(pixels, op);
				doc.PushHistory("Load Selection");
				return true;
			}
			if (channels->GetSelection() == 0) {
				if (saved_count >= 512) {
					wxMessageBox(_("The document already has 512 selection channels."), GetTitle(), wxOK | wxICON_INFORMATION, GetParent());
					continue;
				}
				key = from_wx(name->GetValue().Trim().Trim(false));
				if (key.empty() || doc.saved_selections.count(key)) {
					wxMessageBox(_("Enter a unique channel name."), GetTitle(), wxOK | wxICON_INFORMATION, GetParent());
					continue;
				}
				op = SelectionOp::Replace;
			}
			auto value = std::make_shared<SelectionMask>();
			value->width = doc.width;
			value->height = doc.height;
			if (op != SelectionOp::Replace) *value = *doc.saved_selections.at(key);
			value->CombineMask(doc.selection.alpha, op);
			doc.saved_selections[key] = std::move(value);
			doc.PushHistory("Save Selection");
			return true;
		}
		return false;
	}
};

struct Raster {
	int w, h;
	Pixels rgba;
	Pixels selection;
};

Raster Reduce(Raster const& source, int w, int h) {
	Raster result{w, h, Pixels(w * h * 4), Pixels(w * h)};
	for (int y = 0; y < h; ++y) {
		int sy = (2 * y + 1) * source.h / (2 * h);
		for (int x = 0; x < w; ++x) {
			int sx = (2 * x + 1) * source.w / (2 * w);
			int i = y * w + x;
			int j = sy * source.w + sx;
			std::copy_n(source.rgba.data() + 4 * j, 4, result.rgba.data() + 4 * i);
			result.selection[i] = source.selection[j];
		}
	}
	return result;
}

RGBA Sample(Raster const& image, int x, int y) {
	auto *p = image.rgba.data() + (y * image.w + x) * 4;
	return {p[0], p[1], p[2], p[3]};
}

Pixels TransformMask(Raster const& image, PointF origin, PointF offset, float sx, float sy, float angle) {
	Pixels mask(image.selection.size());
	float c = std::cos(angle), s = std::sin(angle);
	auto at = [&](int x, int y) {
		if (x < 0 || x >= image.w || y < 0 || y >= image.h) return 0.f;
		return static_cast<float>(image.selection[y * image.w + x]);
	};
	for (int y = 0; y < image.h; ++y) {
		float dy = y + .5f - offset.y - origin.y;
		for (int x = 0; x < image.w; ++x) {
			float dx = x + .5f - offset.x - origin.x;
			float u = (c * dx + s * dy) / sx + origin.x - .5f;
			float v = (c * dy - s * dx) / sy + origin.y - .5f;
			if (u <= -1 || u >= image.w || v <= -1 || v >= image.h) continue;
			int ix = static_cast<int>(std::floor(u)), iy = static_cast<int>(std::floor(v));
			float a = std::lerp(at(ix, iy), at(ix + 1, iy), u - ix);
			float b = std::lerp(at(ix, iy + 1), at(ix + 1, iy + 1), u - ix);
			mask[y * image.w + x] = static_cast<uint8_t>(std::lerp(a, b, v - iy) + .5f);
		}
	}
	return mask;
}

int ColorDistance(uint8_t const *p, RGBA sample) {
	if (sample.a == 0) return p[3];
	if (!p[3]) return 256;
	return std::max({std::abs(p[0] - sample.r), std::abs(p[1] - sample.g), std::abs(p[2] - sample.b)});
}

Pixels RangeMask(Raster const& image, int preset, int fuzz, int cutoff,
	std::vector<RGBA> const& samples, std::vector<RGBA> const& excluded) {
	Pixels mask(image.selection.size());
	auto falloff = [&](int delta) {
		return std::clamp(255 - delta * 255 / std::max(fuzz, 1), 0, 255);
	};
	for (size_t i = 0; i < mask.size(); ++i) {
		auto *p = image.rgba.data() + i * 4;
		int coverage = 0;
		if (preset == 0) {
			for (auto sample : samples) coverage = std::max(coverage, falloff(ColorDistance(p, sample)));
			for (auto sample : excluded) coverage = std::min(coverage, 255 - falloff(ColorDistance(p, sample)));
		}
		else if (p[3] && preset <= 3) {
			int luma = (54 * p[0] + 183 * p[1] + 19 * p[2]) / 256;
			if (preset == 1) coverage = falloff(luma - cutoff);
			if (preset == 2) coverage = falloff(std::abs(luma - 128) - cutoff);
			if (preset == 3) coverage = falloff(cutoff - luma);
		}
		else if (p[3]) {
			float hue, sat, value;
			RgbToHsv(p[0] / 255.f, p[1] / 255.f, p[2] / 255.f, hue, sat, value);
			int delta = std::abs(static_cast<int>(hue * 360.f) - (preset - 4) * 60);
			coverage = static_cast<int>(falloff(std::min(delta, 360 - delta) - 15) * std::min(1.f, sat * 3));
		}
		mask[i] = static_cast<uint8_t>(coverage);
	}
	return mask;
}

// Estimate foreground coverage using the local colour means on either side
// of the edge. Rolling sums keep the cost independent of the search radius.
void RefineEdge(Raster const& image, Pixels& mask, int radius) {
	if (radius < 1) return;
	struct Stats {
		int count[2]{};
		int rgb[2][3]{};
		void Add(Stats const& other, int sign) {
			for (int side : {0, 1}) {
				count[side] += sign * other.count[side];
				for (int c = 0; c < 3; ++c) rgb[side][c] += sign * other.rgb[side][c];
			}
		}
	};
	std::vector<Stats> columns(image.w);
	auto add_row = [&](int y, int sign) {
		if (y < 0 || y >= image.h) return;
		for (int x = 0; x < image.w; ++x) {
			int i = y * image.w + x;
			auto *p = image.rgba.data() + i * 4;
			if (!p[3]) continue;
			int side = image.selection[i] >= 128;
			columns[x].count[side] += sign;
			for (int c = 0; c < 3; ++c) columns[x].rgb[side][c] += sign * p[c];
		}
	};
	for (int y = 0; y < radius; ++y) add_row(y, 1);
	for (int y = 0; y < image.h; ++y) {
		add_row(y - radius - 1, -1);
		add_row(y + radius, 1);
		Stats window;
		for (int x = 0; x < std::min(image.w, radius); ++x) window.Add(columns[x], 1);
		for (int x = 0; x < image.w; ++x) {
			if (x > radius) window.Add(columns[x - radius - 1], -1);
			if (x + radius < image.w) window.Add(columns[x + radius], 1);
			if (!window.count[0] || !window.count[1]) continue;
			int i = y * image.w + x;
			if (!image.rgba[i * 4 + 3]) continue;
			float dot = 0, length = 0;
			for (int c = 0; c < 3; ++c) {
				float bg = static_cast<float>(window.rgb[0][c]) / window.count[0];
				float difference = static_cast<float>(window.rgb[1][c]) / window.count[1] - bg;
				dot += (image.rgba[i * 4 + c] - bg) * difference;
				length += difference * difference;
			}
			float alpha = (255 * dot + 625 * mask[i]) / (length + 625);
			mask[i] = static_cast<uint8_t>(std::clamp(alpha + .5f, 0.f, 255.f));
		}
	}
}

// Propagate nearby foreground colours through the partially selected fringe.
// Reads always come from the original raster, even when several pixels share
// the same nearest foreground point.
void Decontaminate(Raster const& image, Pixels const& mask, int amount, Pixels& rgba) {
	if (!amount) return;
	std::vector<int> nearest(mask.size(), -1);
	for (size_t i = 0; i < mask.size(); ++i) {
		if (mask[i] >= 245 && image.rgba[i * 4 + 3]) nearest[i] = static_cast<int>(i);
	}
	auto extend = [&](int x, int y, int dir) {
		int i = y * image.w + x;
		if (nearest[i] == i) return;
		auto distance = [&](int index) {
			if (index < 0) return 1000000000;
			int dx = index % image.w - x, dy = index / image.w - y;
			return dx * dx + dy * dy;
		};
		auto choose = [&](int next) {
			if (distance(nearest[next]) < distance(nearest[i])) nearest[i] = nearest[next];
		};
		if (x + dir >= 0 && x + dir < image.w) choose(i + dir);
		if (y + dir >= 0 && y + dir < image.h) choose(i + dir * image.w);
	};
	for (int y = 0; y < image.h; ++y)
		for (int x = 0; x < image.w; ++x) extend(x, y, -1);
	for (int y = image.h - 1; y >= 0; --y)
		for (int x = image.w - 1; x >= 0; --x) extend(x, y, 1);
	for (size_t i = 0; i < mask.size(); ++i) {
		if (!mask[i] || mask[i] >= 245 || nearest[i] < 0) continue;
		float mix = (255 - mask[i]) * amount / 25500.f;
		for (int c = 0; c < 3; ++c) {
			float color = std::lerp(float(rgba[4 * i + c]), float(image.rgba[4 * nearest[i] + c]), mix);
			rgba[4 * i + c] = static_cast<uint8_t>(color + .5f);
		}
	}
}

// Apply a mask or create a masked copy as one undo operation. Document::AddLayerMask
// can also use a selection implicitly, so an explicitly empty mask is written here.
void OutputMask(Document& doc, Pixels mask, bool copy, Pixels rgba = {}) {
	Layer duplicate;
	if (copy) duplicate = *doc.ActiveLayer();
	auto& layer = copy ? duplicate : *doc.ActiveLayer();
	doc.EnsureLayerCoversCanvas(layer);
	layer.has_mask = true;
	layer.mask_enabled = true;
	layer.mask.assign(static_cast<size_t>(layer.width) * layer.height, 0);
	for (int y = 0; y < doc.height; ++y) {
		int offset = (y - layer.y) * layer.width - layer.x;
		std::copy_n(mask.data() + y * doc.width, doc.width, layer.mask.data() + offset);
		if (!rgba.empty()) std::copy_n(rgba.data() + y * doc.width * 4, doc.width * 4, layer.rgba.data() + offset * 4);
	}
	if (copy) {
		// The duplicate has a new id, so the history diff cannot detect its
		// changed mask relative to the original gradient.
		if (duplicate.adjustment.kind == AdjustmentKind::Gradient && duplicate.adjustment.values[11] &&
			!duplicate.adjustment.values[9]) doc.UpdateFillLayer(duplicate);
		duplicate.name = from_wx(wxString::Format(_("%s copy"), to_wx(duplicate.name)));
		duplicate.id = doc.next_layer_id;
		duplicate.visible = true;
		doc.layers.insert(doc.layers.begin() + doc.active_layer + 1, std::move(duplicate));
		++doc.next_layer_id;
		doc.ActiveLayer()->visible = false;
		++doc.active_layer;
	}
	doc.selection.Clear();
	doc.editing_mask = true;
	doc.PushHistory("Select and Mask");
}

Raster Source(Document const& doc, int command) {
	Raster image{doc.width, doc.height, {}, doc.selection.alpha};
	auto *layer = doc.ActiveLayer();
	if (command == SelectAndMaskCommand && CanMask(layer) && !layer->IsAdjustment() && !layer->IsEmpty()) {
		image.rgba.resize(image.selection.size() * 4);
		int x = std::max(0, layer->x);
		int w = std::min(doc.width, layer->x + layer->width) - x;
		for (int y = std::max(0, layer->y); w > 0 && y < std::min(doc.height, layer->y + layer->height); ++y) {
			int src = (y - layer->y) * layer->width + x - layer->x;
			std::copy_n(layer->rgba.data() + src * 4, w * 4, image.rgba.data() + (y * doc.width + x) * 4);
		}
	}
	else image.rgba = doc.Composite();
	if (command == SelectAndMaskCommand && !doc.selection.active && layer && layer->has_mask)
		image.selection = LayerChannel(doc, *layer, true);
	return image;
}

class PreviewDialog final : public SelectionDialog {
	int command;
	Raster source;
	Raster preview_raster;
	RectI bounds;
	wxPanel *canvas;
	wxBitmap bitmap;
	wxSize draw_size;
	wxTimer timer{this};
	EditorChoice *view, *preset = nullptr, *operation = nullptr, *output = nullptr;
	EditorCheck *invert = nullptr, *link = nullptr, *flip_x = nullptr, *flip_y = nullptr;
	EditorButton *swatch = nullptr;
	std::vector<RGBA> samples, excluded;
	int fuzz = 40, cutoff = 65;
	int smooth = 0, feather = 0, radius = 0, shift = 0, contrast = 0, cleanup = 0;
	int offset_x = 0, offset_y = 0, width = 100, height = 100, angle = 0;
	int brush = 20;
	bool erase = false;
	int handle = -1;
	wxPoint grab, last;
	struct Field {
		EditorSlider *slider;
		EditorNumber *box;
		void Set(int v) const { slider->SetValue(v); box->SetValue(v); }
		void Enable(bool value) const { slider->Enable(value); box->Enable(value); }
	};
	Field x_field{}, y_field{}, width_field{}, height_field{}, angle_field{}, cutoff_field{}, cleanup_field{};

	void Schedule() {
		if (!timer.IsRunning()) timer.StartOnce(24);
	}

	Field Slider(wxString const& label, int min, int max, int& value, wxString const& unit = {}) {
		auto *row = Row(label);
		Field field{new EditorSlider(this, value, min, max), new EditorNumber(this, min, max, value, wxSize(72, 22), unit)};
		field.slider->SetMinSize(FromDIP(wxSize(118, 22)));
		row->Add(field.slider, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(6));
		row->Add(field.box, 0, wxALIGN_CENTER_VERTICAL);
		auto change = [this, field, &value](int next) {
			value = next;
			field.Set(value);
			if (link && link->GetValue()) {
				if (&value == &width) height_field.Set(height = width);
				if (&value == &height) width_field.Set(width = height);
			}
			Schedule();
		};
		field.slider->Bind(wxEVT_SLIDER, [field, change](wxCommandEvent&) { change(field.slider->GetValue()); });
		field.box->Bind(wxEVT_SPINCTRL, [field, change](wxSpinEvent&) { change(field.box->GetValue()); });
		return field;
	}

	void UpdateSwatch() {
		swatch->SetBackgroundColour(ToWx(samples.back()));
		swatch->SetToolTip(wxString::Format("#%02X%02X%02X", samples.back().r, samples.back().g, samples.back().b));
		swatch->Refresh(false);
		Schedule();
	}

	void RangeControls(bool active) {
		preset = Choice(_("Select"), {_("Sampled Colors"), _("Shadows"), _("Midtones"), _("Highlights"),
			_("Reds"), _("Yellows"), _("Greens"), _("Cyans"), _("Blues"), _("Magentas")});
		Slider(_("Fuzziness"), 0, 200, fuzz);
		cutoff_field = Slider(_("Range"), 0, 255, cutoff);
		cutoff_field.Enable(false);
		auto *row = Row(_("Sample"));
		swatch = new EditorButton(this, wxID_ANY, {}, ButtonStyle::Swatch, wxSize(54, 24));
		row->Add(swatch, 0, wxRIGHT, FromDIP(8));
		row->Add(new wxStaticText(this, wxID_ANY, _("Shift adds, Alt subtracts")), 0, wxALIGN_CENTER_VERTICAL);
		samples.push_back(Sample(source, source.w / 2, source.h / 2));
		UpdateSwatch();
		swatch->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
			if (auto color = ShowPsColorPicker(this, _("Sampled Colors"), samples.back())) {
				samples.assign(1, *color);
				excluded.clear();
				UpdateSwatch();
			}
		});
		preset->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) {
			int i = preset->GetSelection();
			cutoff_field.Enable(i >= 1 && i <= 3);
			cutoff_field.Set(cutoff = i == 3 ? 190 : 65);
			swatch->Enable(i == 0);
			Schedule();
		});
		operation = Operation(active);
		invert = Check(_("Invert"));
		canvas->SetCursor(wxCursor(wxCURSOR_CROSS));
	}

	void TransformControls() {
		x_field = Slider(_("Horizontal"), -source.w, source.w, offset_x, " px");
		y_field = Slider(_("Vertical"), -source.h, source.h, offset_y, " px");
		width_field = Slider(_("Width"), 1, 1000, width, "%");
		height_field = Slider(_("Height"), 1, 1000, height, "%");
		link = Check(_("Constrain Proportions"));
		link->SetValue(true);
		angle_field = Slider(_("Angle"), -180, 180, angle, wxString::FromUTF8("°"));
		flip_x = Check(_("Flip Horizontal"));
		flip_y = Check(_("Flip Vertical"));
		canvas->SetCursor(wxCursor(wxCURSOR_SIZING));
	}

	void RefineControls(Document const& doc) {
		Slider(_("Brush Size"), 1, 500, brush, " px");
		canvas->SetToolTip(_("Paint to select. Hold Alt to erase."));
		canvas->SetCursor(wxCursor(wxCURSOR_CROSS));
		Slider(_("Edge Radius"), 0, 100, radius, " px");
		Slider(_("Smooth"), 0, 100, smooth);
		Slider(_("Feather"), 0, 100, feather, " px");
		Slider(_("Contrast"), 0, 100, contrast, "%");
		Slider(_("Shift Edge"), -100, 100, shift, "%");
		invert = Check(_("Invert"));
		wxArrayString modes;
		modes.Add(_("Selection"));
		auto *layer = doc.ActiveLayer();
		if (CanMask(layer)) {
			modes.Add(_("Layer Mask"));
			modes.Add(_("New Layer with Layer Mask"));
		}
		output = Choice(_("Output To"), modes);
		if (CanMask(layer) && layer->has_mask && !doc.selection.active) output->SetSelection(1);
		if (CanMask(layer) && !layer->IsParametric() && !layer->text_meta.active) {
			cleanup_field = Slider(_("Decontaminate Colors"), 0, 100, cleanup, "%");
			cleanup_field.slider->Bind(wxEVT_SLIDER, [this](wxCommandEvent& event) {
				if (cleanup_field.slider->GetValue()) output->SetSelection(2);
				event.Skip();
			});
			cleanup_field.box->Bind(wxEVT_SPINCTRL, [this](wxSpinEvent& event) {
				if (cleanup_field.box->GetValue()) output->SetSelection(2);
				event.Skip();
			});
			output->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent& event) {
				if (output->GetSelection() != 2) cleanup_field.Set(cleanup = 0);
				event.Skip();
			});
		}
	}

	Pixels Calculate(Raster const& image) const {
		float scale_x = static_cast<float>(image.w) / source.w;
		float scale_y = static_cast<float>(image.h) / source.h;
		float scale = std::min(scale_x, scale_y);
		if (command == TransformSelection) {
			PointF origin{(bounds.x + bounds.w * .5f) * scale_x, (bounds.y + bounds.h * .5f) * scale_y};
			return TransformMask(image, origin, {offset_x * scale_x, offset_y * scale_y},
				width * (flip_x->GetValue() ? -.01f : .01f), height * (flip_y->GetValue() ? -.01f : .01f), angle * .01745329252f);
		}
		Pixels mask;
		if (command == ColorRange) {
			mask = RangeMask(image, preset->GetSelection(), fuzz, cutoff, samples, excluded);
			if (invert->GetValue()) for (auto& v : mask) v = 255 - v;
			auto op = static_cast<SelectionOp>(operation->GetSelection());
			if (op != SelectionOp::Replace) {
				SelectionMask current{image.w, image.h, true, image.selection, {}};
				current.CombineMask(mask, op);
				mask = std::move(current.alpha);
			}
			return mask;
		}
		mask = image.selection;
		RefineEdge(image, mask, static_cast<int>(std::lround(radius * scale)));
		SmoothMask(mask, image.w, image.h, smooth * scale);
		if (shift) {
			int amount = static_cast<int>(std::lround((2 + radius + feather + smooth * .5f) * std::abs(shift) * scale / 100));
			if (&image == &source) amount = std::max(1, amount);
			SelectionMask current{image.w, image.h, true, std::move(mask), {}};
			if (shift > 0) current.Expand(amount);
			else current.Contract(amount);
			mask = std::move(current.alpha);
		}
		if (feather) mask = GaussianBlurAlpha(mask, image.w, image.h, feather * scale);
		if (contrast) {
			float gain = 100.f / std::max(1, 100 - contrast);
			for (auto& v : mask) v = static_cast<uint8_t>(std::clamp((v - 127.5f) * gain + 128.f, 0.f, 255.f));
		}
		if (invert->GetValue()) for (auto& v : mask) v = 255 - v;
		return mask;
	}

	void Render() {
		int mode = view->GetSelection();
		auto mask = Calculate(preview_raster);
		auto rgba = preview_raster.rgba;
		if (cleanup && mode != 5) Decontaminate(preview_raster, mask, cleanup, rgba);
		wxImage image(preview_raster.w, preview_raster.h, false);
		auto *out = image.GetData();
		for (int y = 0; y < preview_raster.h; ++y) {
			for (int x = 0; x < preview_raster.w; ++x) {
				int i = y * preview_raster.w + x;
				int checker = ((x / 9) ^ (y / 9)) & 1 ? 200 : 235;
				int alpha = rgba[i * 4 + 3];
				int amount = mask[i];
				for (int c = 0; c < 3; ++c) {
					int pixel = rgba[i * 4 + c];
					int color = (alpha * pixel + checker * (255 - alpha) + 127) / 255;
					if (mode == 0) color = (color * (255 + amount) + (c ? 0 : 255) * (255 - amount)) / 510;
					if (mode == 1) color = amount;
					if (mode == 2 || mode == 3 || mode == 4) {
						int a = alpha * amount / 255;
						int bg = mode == 2 ? 0 : mode == 3 ? 255 : checker;
						color = (a * pixel + bg * (255 - a) + 127) / 255;
					}
					*out++ = static_cast<uint8_t>(color);
				}
			}
		}
		if (image.GetSize() != draw_size) image.Rescale(draw_size.x, draw_size.y, wxIMAGE_QUALITY_NEAREST);
		bitmap = wxBitmap(image);
		canvas->Refresh(false);
	}

	wxPoint TopLeft() const {
		auto size = canvas->GetClientSize();
		return {(size.x - draw_size.x) / 2, (size.y - draw_size.y) / 2};
	}

	wxPoint Location(wxMouseEvent const& e) const {
		auto p = e.GetPosition() - TopLeft();
		return {static_cast<int>(std::floor((p.x + .5) * source.w / draw_size.x)),
			static_cast<int>(std::floor((p.y + .5) * source.h / draw_size.y))};
	}

	PointF TransformCenter() const {
		return {bounds.x + bounds.w * .5f + offset_x, bounds.y + bounds.h * .5f + offset_y};
	}

	std::array<wxPoint, 9> Handles() const {
		auto origin = TransformCenter();
		float rad = angle * .01745329252f;
		float c = std::cos(rad), s = std::sin(rad);
		float scale_x = static_cast<float>(draw_size.x) / source.w, scale_y = static_cast<float>(draw_size.y) / source.h;
		float rx = bounds.w * width / 200.f, ry = bounds.h * height / 200.f;
		auto point = [&](float x, float y) {
			return TopLeft() + wxPoint(static_cast<int>(std::lround((origin.x + c * x - s * y) * scale_x)),
				static_cast<int>(std::lround((origin.y + s * x + c * y) * scale_y)));
		};
		return {point(-rx, -ry), point(0, -ry), point(rx, -ry), point(rx, 0),
			point(rx, ry), point(0, ry), point(-rx, ry), point(-rx, 0), point(0, -ry - FromDIP(18) / scale_y)};
	}

	void DrawHandles(wxDC& dc) const {
		auto points = Handles();
		dc.SetPen(wxPen(kAccentBlue, FromDIP(1)));
		dc.SetBrush(*wxWHITE_BRUSH);
		dc.DrawLine(points[1], points[8]);
		int radius_px = FromDIP(3);
		for (int i = 0; i < 8; ++i) dc.DrawLine(points[i], points[(i + 1) % 8]);
		for (int i = 0; i < 8; ++i)
			dc.DrawRectangle(points[i].x - radius_px, points[i].y - radius_px, 2 * radius_px + 1, 2 * radius_px + 1);
		dc.DrawCircle(points[8], radius_px + 1);
	}

	void DragTransform(wxPoint p) {
		if (handle == -1) {
			x_field.Set(offset_x = std::clamp(p.x - grab.x, -source.w, source.w));
			y_field.Set(offset_y = std::clamp(p.y - grab.y, -source.h, source.h));
		}
		else {
			auto origin = TransformCenter();
			float dx = p.x + .5f - origin.x, dy = p.y + .5f - origin.y;
			if (handle == 8) {
				angle = static_cast<int>(std::lround(std::atan2(dx, -dy) * 57.2957795f));
				angle_field.Set(angle);
			}
			else {
				float rad = angle * .01745329252f;
				float c = std::cos(rad), s = std::sin(rad);
				float scale_x = std::abs(c * dx + s * dy) * 200 / bounds.w;
				float scale_y = std::abs(c * dy - s * dx) * 200 / bounds.h;
				bool horizontal = handle % 4 != 1, vertical = handle % 4 != 3;
				if (link->GetValue()) {
					scale_x = scale_y = std::max(horizontal ? scale_x : 0.f, vertical ? scale_y : 0.f);
					horizontal = vertical = true;
				}
				if (horizontal) width_field.Set(width = std::clamp(static_cast<int>(std::lround(scale_x)), 1, 1000));
				if (vertical) height_field.Set(height = std::clamp(static_cast<int>(std::lround(scale_y)), 1, 1000));
			}
		}
		Schedule();
	}

	void Stroke(wxPoint pos) {
		pos.x = std::clamp(pos.x, -brush, source.w + brush);
		pos.y = std::clamp(pos.y, -brush, source.h + brush);
		int r = brush / 2;
		float dx = static_cast<float>(pos.x - last.x), dy = static_cast<float>(pos.y - last.y);
		float length = dx * dx + dy * dy;
		int x0 = std::max(0, std::min(last.x, pos.x) - r), x1 = std::min(source.w - 1, std::max(last.x, pos.x) + r);
		int y0 = std::max(0, std::min(last.y, pos.y) - r), y1 = std::min(source.h - 1, std::max(last.y, pos.y) + r);
		for (int y = y0; y <= y1; ++y) {
			for (int x = x0; x <= x1; ++x) {
				float t = length ? std::clamp(((x - last.x) * dx + (y - last.y) * dy) / length, 0.f, 1.f) : 0.f;
				float a = x - last.x - t * dx, b = y - last.y - t * dy;
				if (a * a + b * b <= brush * brush * .25f) source.selection[y * source.w + x] = erase ? 0 : 255;
			}
		}
		last = pos;
		for (int y = 0; y < preview_raster.h; ++y) {
			int sy = (2 * y + 1) * source.h / (2 * preview_raster.h);
			if (sy < y0 || sy > y1) continue;
			for (int x = 0; x < preview_raster.w; ++x) {
				int sx = (2 * x + 1) * source.w / (2 * preview_raster.w);
				if (sx >= x0 && sx <= x1) preview_raster.selection[y * preview_raster.w + x] = source.selection[sy * source.w + sx];
			}
		}
		Schedule();
	}

	void BeginDrag(wxMouseEvent& e) {
		auto p = Location(e);
		if (command == TransformSelection) {
			handle = -1;
			auto points = Handles();
			for (int i = 8; i >= 0; --i) {
				auto delta = e.GetPosition() - points[i];
				if (std::max(std::abs(delta.x), std::abs(delta.y)) > FromDIP(6)) continue;
				handle = i;
				break;
			}
			grab = p - wxPoint(offset_x, offset_y);
			canvas->CaptureMouse();
			return;
		}
		if (p.x < 0 || p.y < 0 || p.x >= source.w || p.y >= source.h) return;
		if (command == ColorRange) {
			auto sample = Sample(source, p.x, p.y);
			if (!e.AltDown() && !e.ShiftDown()) { samples.clear(); excluded.clear(); }
			auto& colors = e.AltDown() ? excluded : samples;
			if (std::find(colors.begin(), colors.end(), sample) == colors.end()) colors.push_back(sample);
			preset->SetSelection(0);
			cutoff_field.Enable(false);
			swatch->Enable();
			UpdateSwatch();
			return;
		}
		canvas->CaptureMouse();
		erase = e.AltDown();
		last = p;
		Stroke(p);
	}

	void Drag(wxMouseEvent& e) {
		if (!canvas->HasCapture()) return;
		auto p = Location(e);
		if (command == TransformSelection) DragTransform(p);
		else Stroke(p);
		if (e.LeftUp()) canvas->ReleaseMouse();
	}

public:
	PreviewDialog(wxWindow *parent, Document const& doc, int id)
	: SelectionDialog(parent, id == ColorRange ? _("Color Range") : id == TransformSelection ? _("Transform Selection") : _("Select and Mask"))
	, command(id), source(Source(doc, command)), bounds(doc.selection.Bounds()) {
		int display = wxDisplay::GetFromWindow(parent);
		auto screen = wxDisplay(display == wxNOT_FOUND ? 0 : display).GetClientArea();
		int preview_w = std::clamp(screen.width - FromDIP(415), FromDIP(200), FromDIP(560));
		int preview_h = std::clamp(screen.height - FromDIP(140), FromDIP(250), FromDIP(455));
		int inset = command == TransformSelection ? FromDIP(54) : 0;
		float scale = std::min(float(preview_w - inset) / source.w, float(preview_h - inset) / source.h);
		draw_size = wxSize(std::max(1, static_cast<int>(source.w * scale)), std::max(1, static_cast<int>(source.h * scale)));
		preview_raster = Reduce(source, std::min(source.w, draw_size.x), std::min(source.h, draw_size.y));
		canvas = new wxPanel(this, wxID_ANY, wxDefaultPosition, wxSize(preview_w, preview_h), wxBORDER_NONE);
		canvas->SetBackgroundStyle(wxBG_STYLE_PAINT);
		canvas->Bind(wxEVT_PAINT, [this](wxPaintEvent&) {
			wxAutoBufferedPaintDC dc(canvas);
			ClearPanel(dc, kPasteboardBg);
			if (bitmap.IsOk()) dc.DrawBitmap(bitmap, TopLeft(), false);
			if (command == TransformSelection) DrawHandles(dc);
		});
		canvas->Bind(wxEVT_LEFT_DOWN, &PreviewDialog::BeginDrag, this);
		canvas->Bind(wxEVT_MOTION, &PreviewDialog::Drag, this);
		canvas->Bind(wxEVT_LEFT_UP, &PreviewDialog::Drag, this);
		canvas->Bind(wxEVT_MOUSE_CAPTURE_LOST, [](wxMouseCaptureLostEvent&) {});
		root->Add(canvas, 1, wxEXPAND);
		view = Choice(_("View"), {_("Overlay"), _("Black and White"), _("On Black"), _("On White"), _("Transparency"), _("Original")});
		if (id == ColorRange) RangeControls(doc.selection.active);
		else if (id == TransformSelection) TransformControls();
		else RefineControls(doc);
		Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) { Schedule(); });
		Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) { Schedule(); });
		Bind(wxEVT_TIMER, [this](wxTimerEvent&) { Render(); });
		Finish();
		Render();
	}

	bool Apply(Document& doc) {
		if (ShowModal() != wxID_OK) return false;
		timer.Stop();
		auto mask = Calculate(source);
		if (output && output->GetSelection()) {
			Pixels rgba;
			if (cleanup) {
				rgba = source.rgba;
				Decontaminate(source, mask, cleanup, rgba);
			}
			OutputMask(doc, std::move(mask), output->GetSelection() == 2, std::move(rgba));
		}
		else SetSelection(doc, std::move(mask), command == ColorRange ? "Color Range" :
			command == TransformSelection ? "Transform Selection" : "Select and Mask");
		return true;
	}
};

} // namespace

void LoadLayerSelection(Document& doc, Layer const& layer, bool mask, SelectionOp op) {
	if (mask ? !layer.has_mask : layer.IsEmpty()) return;
	auto alpha = LayerChannel(doc, layer, mask);
	if (op == SelectionOp::Replace) SetSelection(doc, std::move(alpha), "Load Selection");
	else {
		doc.selection.CombineMask(alpha, op);
		doc.PushHistory("Load Selection");
	}
}

void AppendSelectionCommands(wxMenu& menu, Document const *doc) {
	auto *layer = doc ? doc->ActiveLayer() : nullptr;
	bool active = doc && doc->selection.active;
	bool saved = doc && !doc->saved_selections.empty();
	menu.Append(ColorRange, _("Color Range..."))->Enable(doc != nullptr);
	menu.Append(SelectAndMaskCommand, _("Select and Mask...") + "\tAlt+Ctrl+R")->Enable(doc != nullptr);
	auto *modify = new EditorMenu;
	modify->Append(Border, _("Border..."));
	modify->Append(Smooth, _("Smooth..."));
	modify->Append(Expand, _("Expand..."));
	modify->Append(Contract, _("Contract..."));
	modify->Append(Feather, _("Feather...\tShift+F6"));
	menu.AppendSubMenu(modify, _("Modify"))->Enable(active);
	menu.Append(Grow, _("Grow"))->Enable(active);
	menu.Append(Similar, _("Similar"))->Enable(active);
	menu.Append(TransformSelection, _("Transform Selection"))->Enable(active);
	menu.AppendSeparator();
	menu.Append(FromTransparency, _("Select Layer Transparency"))->Enable(layer && !layer->IsEmpty());
	menu.Append(FromMask, _("Load Layer Mask as Selection"))->Enable(layer && layer->has_mask);
	menu.Append(RevealSelection, _("Reveal Selection"))->Enable(active && CanMask(layer) && !layer->has_mask);
	menu.Append(HideSelection, _("Hide Selection"))->Enable(active && CanMask(layer) && !layer->has_mask);
	menu.AppendSeparator();
	menu.Append(LoadSelection, _("Load Selection..."))->Enable(doc != nullptr);
	menu.Append(SaveSelection, _("Save Selection..."))->Enable(active);
	menu.Append(DeleteSelection, _("Delete Selection Channel..."))->Enable(saved);
}

void AppendSelectionContextMenu(wxMenu& menu, Document const& doc, bool can_repeat, bool can_fade) {
	auto const *layer = doc.ActiveLayer();
	bool active = doc.selection.active;
	bool editable = CanPaintSelection(doc);
	bool copy = layer && !layer->is_reference && (!active || (!layer->is_group && (!layer->IsAdjustment() || doc.editing_mask)));
	bool transform = layer && doc.IsLayerVisibleInHierarchy(doc.active_layer) &&
		!layer->lock_all && !layer->lock_position && !layer->lock_pixels;
	if (transform && layer->is_group) transform = !active && doc.LayerRangeStart(doc.active_layer) < doc.active_layer;
	else if (transform) transform = !layer->IsLockedForMove(doc.editing_mask) && (!active || !layer->IsLockedForErase(doc.editing_mask));
	if (active) {
		menu.Append(ID_SEL_DESELECT, _("Deselect"));
		menu.Append(ID_SEL_INVERSE, _("Select Inverse"));
		menu.Append(Feather, _("Feather..."));
		menu.Append(SelectAndMaskCommand, _("Select and Mask..."));
		menu.AppendSeparator();
		menu.Append(SaveSelection, _("Save Selection..."));
		menu.Append(ID_MAKE_WORK_PATH, _("Make Work Path..."));
	}
	else {
		menu.Append(ID_SEL_ALL, _("Select All"));
		menu.Append(ID_SEL_RESELECT, _("Reselect"))->Enable(!doc.selection.last_alpha.empty());
		menu.Append(LoadSelection, _("Load Selection..."));
		menu.Append(ColorRange, _("Color Range..."));
		menu.Append(SelectAndMaskCommand, _("Select and Mask..."));
	}
	menu.AppendSeparator();
	menu.Append(ID_LAYER_VIA_COPY, _("Layer via Copy"))->Enable(copy);
	menu.Append(ID_LAYER_VIA_CUT, _("Layer via Cut"))->Enable(active && copy && editable && !layer->IsLockedForErase(doc.editing_mask));
	menu.Append(ID_LAYER_NEW_DIALOG, _("New Layer..."));
	menu.AppendSeparator();
	menu.Append(ID_EDIT_FREE_TRANSFORM, _("Free Transform"))->Enable(transform);
	if (active) menu.Append(TransformSelection, _("Transform Selection"));
	menu.AppendSeparator();
	menu.Append(ID_EDIT_FILL, _("Fill..."))->Enable(editable);
	menu.Append(StrokeSelectionCommand, _("Stroke..."))->Enable(editable);
	if (active) {
		menu.Append(ID_EDIT_CONTENT_FILL, _("Content-Aware Fill..."))->Enable(layer && (!doc.editing_mask || editable));
		menu.Append(DeleteAndFillSelectionCommand, _("Delete and Fill Selection"))->Enable(editable);
	}
	menu.AppendSeparator();
	menu.Append(RepeatFilterCommand, _("Last Filter Operation"))->Enable(can_repeat);
	menu.AppendSeparator();
	menu.Append(ID_EDIT_FADE, _("Fade..."))->Enable(can_fade);
}

bool HandleSelectionCommand(int id, wxWindow *parent, Document& doc, std::function<void()> const& refresh, RGBA foreground) {
	auto *layer = doc.ActiveLayer();
	switch (id) {
		case StrokeSelectionCommand:
			if (!StrokeSelection(parent, doc, foreground)) return true;
			break;
		case DeleteAndFillSelectionCommand:
			if (!DeleteAndFillSelection(parent, doc)) return true;
			break;
		case TransformSelection:
			if (!doc.selection.active) return true;
			[[fallthrough]];
		case SelectAndMaskCommand:
		case ColorRange:
			if (!PreviewDialog(parent, doc, id).Apply(doc)) return true;
			break;
		case SaveSelection:
		case LoadSelection:
		case DeleteSelection:
			if (id == SaveSelection && !doc.selection.active) return true;
			if (id == DeleteSelection && doc.saved_selections.empty()) return true;
			if (!ChannelDialog(parent, doc, id).Apply(doc)) return true;
			break;
		case FromTransparency:
		case FromMask:
			if (layer) LoadLayerSelection(doc, *layer, id == FromMask, SelectionOp::Replace);
			break;
		case LoadCompositeCommand:
		case LoadCompositeCommand + 1:
		case LoadCompositeCommand + 2:
		case LoadCompositeCommand + 3:
			SetSelection(doc, CompositeChannel(doc, id - LoadCompositeCommand), "Load Selection");
			break;
		case RevealSelection:
		case HideSelection:
			if (!doc.selection.active || !CanMask(layer) || layer->has_mask) return true;
			doc.AddLayerMask(doc.active_layer, id == RevealSelection);
			break;
		case Grow:
		case Similar: {
			if (!doc.selection.active) return true;
			auto tolerance = ShowPixelAmountDialog(parent, id == Grow ? _("Grow") : _("Similar"), _("Tolerance"), 32, 0, 255);
			if (!tolerance) return true;
			GrowSelection(doc, *tolerance, id == Grow);
			break;
		}
		case Border: case Smooth: case Expand: case Contract: case Feather: {
			if (!doc.selection.active) return true;
			wxString title, label;
			switch (id) {
				case Border: title = _("Border Selection"); label = _("Width (px)"); break;
				case Smooth: title = _("Smooth Selection"); label = _("Sample Radius (px)"); break;
				case Expand: title = _("Expand Selection"); label = _("Expand By (px):"); break;
				case Contract: title = _("Contract Selection"); label = _("Contract By (px):"); break;
				case Feather: title = _("Feather Selection"); label = _("Feather Radius (px):"); break;
			}
			auto amount = ShowPixelAmountDialog(parent, title, label, id == Feather ? 5 : 4, 1, 100);
			if (!amount) return true;
			Modify(doc, id, *amount);
			break;
		}
		default: return false;
	}
	if (refresh) refresh();
	return true;
}

} // namespace image_editor::ui
