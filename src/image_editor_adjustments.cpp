// Copyright (c) 2026, Aegisub-smzase contributors
//
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.

#include "image_editor_adjustments.h"
#include "image_editor_canvas.h"
#include "image_editor_controls.h"
#include "image_editor_dialogs.h"
#include "image_editor_gradient.h"

#include <algorithm>
#include <cmath>
#include <utility>
#include <wx/dialog.h>
#include <wx/display.h>
#include <wx/menu.h>
#include <wx/stattext.h>
#include <wx/timer.h>

namespace image_editor::ui {
namespace {

using Kind = AdjustmentKind;

wxString Title(Kind kind) {
	switch (kind) {
	case Kind::SolidColor: return _("Solid Color");
	case Kind::Gradient: return _("Gradient");
	case Kind::Pattern: return _("Pattern");
	case Kind::BrightnessContrast: return _("Brightness/Contrast");
	case Kind::Levels: return _("Levels");
	case Kind::Curves: return _("Curves");
	case Kind::Exposure: return _("Exposure");
	case Kind::Vibrance: return _("Vibrance");
	case Kind::HueSaturation: return _("Hue/Saturation");
	case Kind::ColorBalance: return _("Color Balance");
	case Kind::BlackWhite: return _("Black & White");
	case Kind::PhotoFilter: return _("Photo Filter");
	case Kind::ChannelMixer: return _("Channel Mixer");
	case Kind::Invert: return _("Invert");
	case Kind::Posterize: return _("Posterize");
	case Kind::Threshold: return _("Threshold");
	case Kind::GradientMap: return _("Gradient Map");
	case Kind::SelectiveColor: return _("Selective Color");
	default: return {};
	}
}

LayerAdjustment Defaults(Kind kind) {
	LayerAdjustment settings;
	settings.kind = kind;
	auto& v = settings.values;
	switch (kind) {
	case Kind::Gradient: v = {0, 90, 100, 0, 0, 0, 0, 3, 1, 0, 0, 1}; break;
	case Kind::Pattern:
		v = {0, 0, 100};
		settings.color = {65, 65, 65, 255};
		settings.color2 = {215, 215, 215, 255};
		break;
	case Kind::Levels: v = {0, 100, 255, 0, 255}; break;
	case Kind::Curves: v = {0, 64, 128, 192, 255}; break;
	case Kind::Exposure: v[2] = 100; break;
	case Kind::ColorBalance: v[9] = 1; break;
	case Kind::BlackWhite: v = {40, 60, 40, 60, 20, 80}; break;
	case Kind::PhotoFilter:
		settings.color = {236, 138, 0, 255};
		v = {25, 1};
		break;
	case Kind::ChannelMixer: v = {100, 0, 0, 0, 0, 100, 0, 0, 0, 0, 100, 0}; break;
	case Kind::Posterize: v[0] = 4; break;
	case Kind::Threshold: v[0] = 128; break;
	default: break;
	}
	return settings;
}

void AppendKinds(wxMenu& menu, Kind first, Kind end, bool enabled) {
	for (int i = static_cast<int>(first); i < static_cast<int>(end); ++i) {
		auto kind = static_cast<Kind>(i);
		auto name = Title(kind);
		name.Replace("&", "&&");
		if (kind != Kind::Invert) name += "...";
		menu.Append(ID_NEW_ADJUSTMENT_LAYER + i, name)->Enable(enabled);
	}
}

class AdjustmentDialog final : public wxDialog {
	Document& doc;
	Layer& layer;
	bool creating;
	std::function<void()> refresh;
	LayerAdjustment original, settings;
	int original_opacity, opacity;
	bool original_clip, clipped, original_visible;
	std::vector<uint8_t> original_pixels;
	int channel = 0;
	wxTimer timer{this};
	wxBoxSizer *controls = nullptr;
	EditorCheck *preview = nullptr;
	wxPanel *graph = nullptr;
	std::array<std::array<int, 256>, 4> histograms{};
	std::vector<std::function<void()>> sync;

	void Apply(bool show) {
		auto const& params = show ? settings : original;
		if (layer.adjustment != params) {
			layer.adjustment = params;
			if (layer.IsFill()) {
				if (!creating && params == original) layer.rgba = original_pixels;
				else doc.UpdateFillLayer(layer);
			}
		}
		layer.opacity = show ? opacity : original_opacity;
		layer.clipped = show ? clipped : original_clip;
		layer.visible = original_visible && (!creating || show);
		if (refresh) refresh();
	}

	void Schedule() {
		if (graph) graph->Refresh(false);
		if (preview->GetValue() && !timer.IsRunning()) timer.StartOnce(40);
	}

	void Sync() {
		for (auto const& update : sync) update();
	}

	wxBoxSizer *Row(wxString const& title) {
		auto *row = new wxBoxSizer(wxHORIZONTAL);
		auto *label = new wxStaticText(this, wxID_ANY, title);
		label->SetForegroundColour(kTextPrimary);
		label->SetMinSize(FromDIP(wxSize(116, -1)));
		row->Add(label, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(7));
		controls->Add(row, 0, wxEXPAND | wxBOTTOM, FromDIP(8));
		return row;
	}

	int& Value(int slot) {
		if (slot < 0) return opacity;
		if (settings.kind == Kind::ChannelMixer) slot += channel * 4;
		if (settings.kind == Kind::ColorBalance && slot < 3) slot += channel * 3;
		return settings.values[slot];
	}

	void Slider(wxString const& title, int slot, int low, int high, int decimals = 0) {
		auto *row = Row(title);
		auto *slider = new EditorSlider(this, std::clamp(Value(slot), low, high), low, high);
		slider->SetMinSize(FromDIP(wxSize(142, 22)));
		row->Add(slider, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(9));
		auto *field = new wxTextCtrl(this, wxID_ANY, {}, wxDefaultPosition, FromDIP(wxSize(62, 22)),
			wxTE_RIGHT | wxTE_PROCESS_ENTER | wxBORDER_SIMPLE);
		field->SetName(title);
		field->SetBackgroundColour(kInputBg);
		field->SetForegroundColour(kTextPrimary);
		row->Add(field, 0, wxALIGN_CENTER_VERTICAL);
		double scale = std::pow(10., decimals);
		auto update = [=, this] {
			int value = Value(slot);
			slider->SetValue(value);
			field->ChangeValue(wxString::FromDouble(value / scale, decimals));
		};
		sync.push_back(update);
		auto set = [=, this](int value) {
			Value(slot) = std::clamp(value, low, high);
			if (settings.kind == Kind::Levels) {
				if (slot == 0) Value(0) = std::min(Value(0), Value(2) - 1);
				if (slot == 2) Value(2) = std::max(Value(2), Value(0) + 1);
			}
			update();
			Schedule();
		};
		auto commit = [=] {
			double parsed;
			if (field->GetValue().ToDouble(&parsed) && std::isfinite(parsed))
				set(static_cast<int>(std::lround(std::clamp(parsed * scale, double(low), double(high)))));
			else update();
		};
		slider->Bind(wxEVT_SLIDER, [=](wxCommandEvent&) { set(slider->GetValue()); });
		field->Bind(wxEVT_TEXT_ENTER, [=](wxCommandEvent&) { commit(); field->SelectAll(); });
		field->Bind(wxEVT_KILL_FOCUS, [=, this](wxFocusEvent& e) {
			if (IsModal()) commit();
			e.Skip();
		});
		field->Bind(wxEVT_KEY_DOWN, [=, this](wxKeyEvent& e) {
			int key = e.GetKeyCode();
			if (key == WXK_UP || key == WXK_DOWN) {
				set(Value(slot) + (key == WXK_UP ? 1 : -1) * (e.ShiftDown() ? 10 : 1));
				field->SelectAll();
			}
			else e.Skip();
		});
	}

	void Choice(wxString const& title, int slot, std::initializer_list<wxString> options) {
		wxArrayString names;
		for (auto const& name : options) names.Add(name);
		auto *choice = new EditorChoice(this, names, FromDIP(wxSize(175, 22)));
		Row(title)->Add(choice, 1, wxALIGN_CENTER_VERTICAL);
		sync.emplace_back([=, this] {
			int index = slot < 0 ? channel : settings.values[slot];
			choice->SetSelection(std::clamp(index, 0, static_cast<int>(choice->GetCount()) - 1));
		});
		choice->Bind(wxEVT_COMBOBOX, [=, this](wxCommandEvent&) {
			int index = std::max(0, choice->GetSelection());
			if (slot < 0) {
				channel = index;
				Sync();
			}
			else {
				settings.values[slot] = index;
				Schedule();
			}
		});
	}

	void Check(wxString const& title, int slot) {
		auto *checkbox = new EditorCheck(this, wxID_ANY, title);
		controls->Add(checkbox, 0, wxBOTTOM, FromDIP(7));
		sync.emplace_back([=, this] { checkbox->SetValue(slot < 0 ? clipped : settings.values[slot] != 0); });
		checkbox->Bind(wxEVT_CHECKBOX, [=, this](wxCommandEvent&) {
			if (slot < 0) clipped = checkbox->GetValue();
			else settings.values[slot] = checkbox->GetValue();
			Schedule();
		});
	}

	void Colors(bool two) {
		auto *row = Row(two ? _("Colors") : _("Color"));
		for (int i = 0; i < (two ? 2 : 1); ++i) {
			auto *button = new EditorButton(this, wxID_ANY, {}, ButtonStyle::Swatch, wxSize(72, 26));
			row->Add(button, 1, i ? wxLEFT : 0, FromDIP(6));
			auto title = two ? (i ? _("End Color") : _("Start Color")) : _("Color");
			button->SetToolTip(title);
			button->SetName(title);
			sync.emplace_back([=, this] {
				auto c = i ? settings.color2 : settings.color;
				button->SetBackgroundColour(wxColour(c.r, c.g, c.b));
				button->Refresh(false);
			});
			button->Bind(wxEVT_BUTTON, [=, this](wxCommandEvent&) {
				auto& color = i ? settings.color2 : settings.color;
				if (auto result = ShowPsColorPicker(this, title, color)) {
					color = *result;
					Sync();
					Schedule();
				}
			});
		}
	}

	void ToneGraph() {
		// Measure the input once. Slider previews must not feed the result back
		// into the histogram, or hide the original tonal distribution.
		int base = doc.active_layer;
		while (base > 0 && doc.layers[base].clipped) --base;
		if (base == doc.active_layer) base = 0;
		auto source = std::span(doc.layers).subspan(base, doc.active_layer - base);
		auto rgba = doc.CompositeLayers(source, {0, 0, doc.width, doc.height}, false, false);
		for (size_t i = 0; i < rgba.size(); i += 4) {
			if (!rgba[i + 3]) continue;
			int gray = (299 * rgba[i] + 587 * rgba[i + 1] + 114 * rgba[i + 2] + 500) / 1000;
			++histograms[0][gray];
			for (int c = 0; c < 3; ++c) ++histograms[c + 1][rgba[i + c]];
		}
		bool curves = settings.kind == Kind::Curves;
		graph = new wxPanel(this, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(260, curves ? 190 : 105)));
		graph->SetBackgroundStyle(wxBG_STYLE_PAINT);
		controls->Add(graph, 0, wxEXPAND | wxBOTTOM, FromDIP(9));
		auto plot = [this] { return graph->GetClientRect().Deflate(graph->FromDIP(6)); };
		graph->Bind(wxEVT_PAINT, [=, this](wxPaintEvent&) {
			wxAutoBufferedPaintDC dc(graph);
			ClearPanel(dc, kInputBg);
			auto r = plot();
			auto const& hist = histograms[std::clamp(Value(5), 0, 3)];
			double peak = std::log1p(std::max(1, *std::max_element(hist.begin(), hist.end())));
			dc.SetPen(wxPen(curves ? kPanelBodyBg : kTextMuted));
			for (int x = 0; x < r.width; ++x) {
				int h = int(std::log1p(hist[x * 256 / r.width]) * r.height / peak);
				dc.DrawLine(r.x + x, r.GetBottom(), r.x + x, r.GetBottom() - h);
			}
			if (!curves) {
				dc.SetPen(wxPen(kAccentBlue, FromDIP(1)));
				for (int i : {0, 2}) {
					int x = r.x + std::clamp(Value(i), 0, 255) * r.width / 255;
					dc.DrawLine(x, r.y, x, r.GetBottom());
				}
				return;
			}
			dc.SetPen(wxPen(kPanelRowSel));
			for (int i = 0; i <= 4; ++i) {
				int x = r.x + i * r.width / 4, y = r.y + i * r.height / 4;
				dc.DrawLine(x, r.y, x, r.GetBottom());
				dc.DrawLine(r.x, y, r.GetRight(), y);
			}
			dc.DrawLine(r.GetBottomLeft(), r.GetTopRight());
			dc.SetPen(wxPen(kTextPrimary, FromDIP(1)));
			dc.SetBrush(wxBrush(kAccentBlue));
			auto table = settings.CurveTable();
			std::array<wxPoint, 256> points;
			for (int i = 0; i < 256; ++i) {
				points[i] = wxPoint(r.x + i * r.width / 255, r.GetBottom() - table[i] * r.height / 255);
			}
			dc.DrawLines(static_cast<int>(points.size()), points.data());
			for (int x : LayerAdjustment::curve_inputs) dc.DrawCircle(points[x], FromDIP(4));
		});
		if (!curves) return;
		auto drag = [=, this](wxMouseEvent& ev) {
			auto r = plot();
			if (ev.LeftDown()) {
				graph->CaptureMouse();
				channel = std::clamp(int(std::lround((ev.GetX() - r.x) * 4. / r.width)), 0, 4);
			}
			if (!graph->HasCapture()) return;
			Value(channel) = std::clamp((r.GetBottom() - ev.GetY()) * 255 / r.height, 0, 255);
			if (ev.LeftUp()) graph->ReleaseMouse();
			Schedule();
		};
		graph->Bind(wxEVT_LEFT_DOWN, drag);
		graph->Bind(wxEVT_MOTION, drag);
		graph->Bind(wxEVT_LEFT_UP, drag);
		graph->Bind(wxEVT_MOUSE_CAPTURE_LOST, [](wxMouseCaptureLostEvent&) {});
	}

	void BuildControls() {
		switch (settings.kind) {
		case Kind::SolidColor: Colors(false); break;
		case Kind::Pattern:
			Colors(true);
			Choice(_("Pattern"), 0, {_("Checkerboard"), _("Stripes"), _("Dots"), _("Grid"), _("Weave"), _("Noise")});
			Slider(_("Angle"), 1, -180, 180);
			Slider(_("Scale"), 2, 1, 1000);
			break;
		case Kind::BrightnessContrast:
			Slider(_("Brightness"), 0, -100, 100);
			Slider(_("Contrast"), 1, -100, 100);
			break;
		case Kind::Levels:
		case Kind::Curves:
			Choice(_("Channel"), 5, {"RGB", _("Red"), _("Green"), _("Blue")});
			ToneGraph();
			if (settings.kind == Kind::Levels) {
				Slider(_("Input Black"), 0, 0, 253);
				Slider(_("Gamma"), 1, 10, 999, 2);
				Slider(_("Input White"), 2, 1, 255);
				Slider(_("Output Black"), 3, 0, 255);
				Slider(_("Output White"), 4, 0, 255);
			}
			break;
		case Kind::Exposure:
			Slider(_("Exposure"), 0, -2000, 2000, 2);
			Slider(_("Offset"), 1, -500, 500, 3);
			Slider(_("Gamma Correction"), 2, 1, 999, 2);
			break;
		case Kind::Vibrance:
			Slider(_("Vibrance"), 0, -100, 100);
			Slider(_("Saturation"), 1, -100, 100);
			break;
		case Kind::HueSaturation:
			Slider(_("Hue"), 0, -180, 180);
			Slider(_("Saturation"), 1, -100, 100);
			Slider(_("Lightness"), 2, -100, 100);
			Check(_("Colorize"), 3);
			break;
		case Kind::ColorBalance:
			channel = 1;
			Choice(_("Tone"), -1, {_("Shadows"), _("Midtones"), _("Highlights")});
			Slider(_("Cyan / Red"), 0, -100, 100);
			Slider(_("Magenta / Green"), 1, -100, 100);
			Slider(_("Yellow / Blue"), 2, -100, 100);
			Check(_("Preserve Luminosity"), 9);
			break;
		case Kind::BlackWhite:
			Slider(_("Reds"), 0, -200, 300);
			Slider(_("Yellows"), 1, -200, 300);
			Slider(_("Greens"), 2, -200, 300);
			Slider(_("Cyans"), 3, -200, 300);
			Slider(_("Blues"), 4, -200, 300);
			Slider(_("Magentas"), 5, -200, 300);
			break;
		case Kind::PhotoFilter:
			Colors(false);
			Slider(_("Density"), 0, 0, 100);
			Check(_("Preserve Luminosity"), 1);
			break;
		case Kind::ChannelMixer:
			Choice(_("Output Channel"), -1, {_("Red"), _("Green"), _("Blue")});
			Slider(_("Red"), 0, -200, 200);
			Slider(_("Green"), 1, -200, 200);
			Slider(_("Blue"), 2, -200, 200);
			Slider(_("Constant"), 3, -200, 200);
			break;
		case Kind::Posterize: Slider(_("Levels"), 0, 2, 255); break;
		case Kind::Threshold: Slider(_("Threshold Level"), 0, 1, 255); break;
		case Kind::GradientMap:
			Colors(true);
			Check(_("Reverse"), 0);
			break;
		case Kind::SelectiveColor:
			Choice(_("Colors"), 0, {_("Reds"), _("Yellows"), _("Greens"), _("Cyans"), _("Blues"),
				_("Magentas"), _("Whites"), _("Neutrals"), _("Blacks")});
			Slider(_("Cyan"), 1, -100, 100);
			Slider(_("Magenta"), 2, -100, 100);
			Slider(_("Yellow"), 3, -100, 100);
			Slider(_("Black"), 4, -100, 100);
			Check(_("Absolute"), 5);
			break;
		default: break;
		}
		Slider(_("Opacity"), -1, 0, 100);
		if (doc.CanToggleClippingMask(doc.active_layer)) Check(_("Use Previous Layer to Create Clipping Mask"), -1);
	}

public:
	AdjustmentDialog(wxWindow *parent, Document& d, bool create, std::function<void()> const& on_refresh)
	: wxDialog(parent, wxID_ANY, Title(d.ActiveLayer()->adjustment.kind))
	, doc(d), layer(*doc.ActiveLayer()), creating(create), refresh(on_refresh)
	, original(layer.adjustment), settings(original), original_opacity(layer.opacity), opacity(original_opacity)
	, original_clip(layer.clipped), clipped(original_clip), original_visible(layer.visible) {
		if (!creating && layer.IsFill()) original_pixels = layer.rgba;
		SetBackgroundColour(kPanelBodyBg);
		SetForegroundColour(kTextPrimary);
		SetFont(EditorFont(this, 12));
		ApplyDarkTitleBar(this, kPanelBodyBg);
		auto *layout = new wxBoxSizer(wxHORIZONTAL);
		controls = new wxBoxSizer(wxVERTICAL);
		BuildControls();
		layout->Add(controls, 1, wxEXPAND | wxALL, FromDIP(16));
		auto *buttons = new wxBoxSizer(wxVERTICAL);
		auto button = [&](int id, wxString const& name) {
			auto *b = new EditorButton(this, id, name, id == wxID_OK ? ButtonStyle::Primary : ButtonStyle::Outline, wxSize(82, 26));
			buttons->Add(b, 0, wxEXPAND | wxBOTTOM, FromDIP(8));
			return b;
		};
		button(wxID_OK, _("OK"))->SetDefault();
		button(wxID_CANCEL, _("Cancel"));
		button(wxID_ANY, _("Reset"))->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
			settings = Defaults(settings.kind);
			opacity = 100;
			clipped = original_clip;
			Sync();
			Schedule();
		});
		preview = new EditorCheck(this, wxID_ANY, _("Preview"));
		preview->SetValue(true);
		preview->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) {
			timer.Stop();
			Apply(preview->GetValue());
		});
		buttons->Add(preview, 0, wxALIGN_CENTER_HORIZONTAL);
		layout->Add(buttons, 0, wxALL, FromDIP(12));
		SetSizerAndFit(layout);
		auto bounds = wxDisplay(parent).GetClientArea();
		auto area = parent->GetScreenRect().Intersect(bounds);
		Move(std::max(bounds.x, area.GetRight() - GetSize().x - FromDIP(16)),
			std::max(bounds.y, area.y + (area.height - GetSize().y) / 2));
		Bind(wxEVT_TIMER, [this](wxTimerEvent&) {
			if (preview->GetValue()) Apply(true);
		}, timer.GetId());
		Sync();
	}

	bool Run() {
		if (creating && refresh) refresh();
		bool accept = ShowModal() == wxID_OK;
		timer.Stop();
		refresh = {};
		Apply(accept);
		return accept;
	}

	bool Changed() const {
		return original != settings || opacity != original_opacity || clipped != original_clip;
	}
};

void CreateLayer(wxWindow *parent, Document& doc, Kind kind, PsCanvasPanel& canvas,
	std::function<void()> const& refresh, std::function<void()> const& preview) {
	int previous_layer = doc.active_layer;
	bool previous_mask = doc.editing_mask;
	bool expanded = doc.ActiveLayer() && doc.ActiveLayer()->group_expanded;
	bool had_selection = doc.selection.active;
	auto previous_selection = had_selection ? doc.selection.last_alpha : std::vector<uint8_t>{};
	int count = 1;
	for (auto const& layer : doc.layers) {
		if (layer.adjustment.kind == kind) ++count;
	}
	auto name = (kind == Kind::Gradient ? _("Gradient Fill") : Title(kind)) + wxString::Format(" %d", count);
	// Keep the temporary layer outside history until the modal edit commits.
	bool was_previewing = std::exchange(doc.previewing_filter, true);
	int added = kind == Kind::Gradient
		? doc.AddAdjustmentLayer(name.utf8_string(), canvas.GradientSettings(), canvas.GradientOpacity())
		: doc.AddAdjustmentLayer(name.utf8_string(), Defaults(kind));
	doc.previewing_filter = was_previewing;
	if (added < 0) return;
	bool accept = kind == Kind::Invert;
	if (kind == Kind::Gradient) {
		if (refresh) refresh();
		accept = ShowGradientFillDialog(parent, doc, true, preview, &canvas, canvas.GetZoom());
	}
	else if (!accept) accept = AdjustmentDialog(parent, doc, true, refresh).Run();
	if (accept) {
		doc.PushHistory(doc.ActiveLayer()->IsFill() ? "New Fill Layer" : "New Adjustment Layer");
		return;
	}
	if (had_selection) {
		doc.selection.alpha = std::move(doc.layers[added].mask);
		doc.selection.last_alpha = std::move(previous_selection);
		doc.selection.active = true;
	}
	doc.layers.erase(doc.layers.begin() + added);
	--doc.next_layer_id;
	doc.active_layer = previous_layer;
	doc.editing_mask = previous_mask;
	if (doc.ActiveLayer()) doc.ActiveLayer()->group_expanded = expanded;
}

} // namespace

void AppendNewAdjustmentCommands(wxMenu& menu, Document const *doc) {
	AppendKinds(menu, Kind::SolidColor, Kind::BrightnessContrast, doc != nullptr);
	menu.AppendSeparator();
	AppendKinds(menu, Kind::BrightnessContrast, Kind::Count, doc != nullptr);
}

void AppendAdjustmentCommands(wxMenu& menu, Document const *doc) {
	auto *fills = new wxMenu;
	AppendKinds(*fills, Kind::SolidColor, Kind::BrightnessContrast, doc != nullptr);
	menu.AppendSubMenu(fills, _("New Fill Layer"))->Enable(doc != nullptr);
	auto *adjustments = new wxMenu;
	AppendKinds(*adjustments, Kind::BrightnessContrast, Kind::Count, doc != nullptr);
	menu.AppendSubMenu(adjustments, _("New Adjustment Layer"))->Enable(doc != nullptr);
	auto const *layer = doc ? doc->ActiveLayer() : nullptr;
	menu.Append(ID_EDIT_ADJUSTMENT_LAYER, _("Layer Content Options..."))->Enable(layer && layer->IsParametric() && !layer->lock_all);
	if (layer && layer->IsFill()) menu.Append(ID_RASTERIZE_FILL_LAYER, _("Rasterize Fill Layer"))->Enable(!layer->lock_all);
	auto clip = layer && layer->clipped ? _("Release Clipping Mask") : _("Create Clipping Mask");
	menu.Append(ID_TOGGLE_CLIPPING_MASK, clip + "\tCtrl+Alt+G")->Enable(doc && doc->CanToggleClippingMask(doc->active_layer));
}

bool HandleAdjustmentCommand(int id, wxWindow *parent, Document& doc, PsCanvasPanel& canvas,
	std::function<void()> const& refresh, std::function<void()> const& preview) {
	auto *layer = doc.ActiveLayer();
	if (id == ID_TOGGLE_CLIPPING_MASK) {
		doc.ToggleClippingMask(doc.active_layer);
	}
	else if (id == ID_EDIT_ADJUSTMENT_LAYER) {
		if (!layer || !layer->IsParametric() || layer->lock_all) return true;
		if (layer->adjustment.kind == Kind::Gradient) {
			auto original = layer->adjustment;
			if (ShowGradientFillDialog(parent, doc, false, preview, &canvas, canvas.GetZoom()) && layer->adjustment != original)
				doc.PushHistory("Edit Fill Layer");
		}
		else {
			AdjustmentDialog dialog(parent, doc, false, refresh);
			if (dialog.Run() && dialog.Changed()) doc.PushHistory(layer->IsFill() ? "Edit Fill Layer" : "Edit Adjustment Layer");
		}
	}
	else if (id == ID_RASTERIZE_FILL_LAYER) {
		if (!layer || !layer->IsFill() || layer->lock_all) return true;
		layer->adjustment = {};
		doc.editing_mask = false;
		doc.PushHistory("Rasterize Fill Layer");
	}
	else if (id > ID_NEW_ADJUSTMENT_LAYER && id < ID_NEW_ADJUSTMENT_LAYER + static_cast<int>(Kind::Count)) {
		CreateLayer(parent, doc, static_cast<Kind>(id - ID_NEW_ADJUSTMENT_LAYER), canvas, refresh, preview);
	}
	else return false;
	if (refresh) refresh();
	return true;
}

} // namespace image_editor::ui
