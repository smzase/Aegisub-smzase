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

#include "image_editor_channels.h"
#include "image_editor_controls.h"
#include "image_editor_selection.h"
#include "compat.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include <wx/dialog.h>
#include <wx/image.h>
#include <wx/msgdlg.h>
#include <wx/stattext.h>

namespace image_editor::ui {
namespace {

int RowCount(Document const& doc) {
	return 4 + static_cast<int>(doc.saved_selections.size());
}

auto AlphaAt(Document const& doc, int row) {
	return std::next(doc.saved_selections.begin(), row - 4);
}

wxString Label(Document const& doc, int row) {
	switch (row) {
		case 0: return "RGB";
		case 1: return _("Red");
		case 2: return _("Green");
		case 3: return _("Blue");
		default: return to_wx(AlphaAt(doc, row)->first);
	}
}

bool HasAlphaView(Document const& doc) {
	return !doc.visible_alpha_channel.empty() && doc.saved_selections.contains(doc.visible_alpha_channel);
}

int ActiveRow(Document const& doc) {
	auto it = doc.saved_selections.find(doc.visible_alpha_channel);
	if (it != doc.saved_selections.end()) return 4 + static_cast<int>(std::distance(doc.saved_selections.begin(), it));
	if (doc.channel_r + doc.channel_g + doc.channel_b != 1) return 0;
	return doc.channel_r ? 1 : doc.channel_g ? 2 : 3;
}

bool Visible(Document const& doc, int row) {
	if (row >= 4) return AlphaAt(doc, row)->first == doc.visible_alpha_channel;
	if (HasAlphaView(doc) && !doc.alpha_overlay) return false;
	if (row == 0) return doc.channel_r && doc.channel_g && doc.channel_b;
	return row == 1 ? doc.channel_r : row == 2 ? doc.channel_g : doc.channel_b;
}

void Toggle(Document& doc, int row) {
	if (row >= 4) {
		if (Visible(doc, row)) {
			doc.visible_alpha_channel.clear();
			doc.alpha_overlay = false;
		}
		else {
			doc.alpha_overlay = !HasAlphaView(doc) || doc.alpha_overlay;
			doc.visible_alpha_channel = AlphaAt(doc, row)->first;
		}
		return;
	}
	bool alpha = HasAlphaView(doc);
	if (row == 0) {
		if (alpha) doc.alpha_overlay = !Visible(doc, row);
		doc.channel_r = doc.channel_g = doc.channel_b = true;
		return;
	}
	if (alpha && !doc.alpha_overlay) doc.channel_r = doc.channel_g = doc.channel_b = false;
	bool& value = row == 1 ? doc.channel_r : row == 2 ? doc.channel_g : doc.channel_b;
	value = !value;
	bool any = doc.channel_r || doc.channel_g || doc.channel_b;
	doc.alpha_overlay = alpha && any;
	if (!any) doc.channel_r = doc.channel_g = doc.channel_b = true;
}

// Render the layer stack at thumbnail scale. Layers stay in their original
// order so clipping, adjustments and masks use the regular compositor.
std::vector<uint8_t> SmallComposite(Document const& doc, int w, int h) {
	Document thumbnail_doc;
	thumbnail_doc.width = w;
	thumbnail_doc.height = h;
	thumbnail_doc.layers.reserve(doc.layers.size());
	float scale = std::min({1.f, float(w) / doc.width, float(h) / doc.height});
	for (auto const& layer : doc.layers) {
		auto& tile = thumbnail_doc.layers.emplace_back();
		tile.id = layer.id;
		tile.parent_group_id = layer.parent_group_id;
		tile.visible = layer.visible;
		tile.is_group = layer.is_group;
		tile.is_reference = layer.is_reference;
		tile.clipped = layer.clipped;
		tile.blend_mode = layer.blend_mode;
		tile.opacity = layer.opacity;
		tile.fill_opacity = layer.fill_opacity;
		if (!layer.visible || layer.is_group || layer.IsEmpty()) continue;
		tile.adjustment = layer.adjustment;
		tile.effects = layer.effects;
		auto& fx = tile.effects;
		for (auto *amount : {&fx.shadow_distance, &fx.shadow_size, &fx.stroke_size, &fx.glow_size,
			&fx.bevel_size, &fx.bevel_soften, &fx.inner_shadow_distance, &fx.inner_shadow_size,
			&fx.inner_glow_size, &fx.satin_distance, &fx.satin_size, &fx.pattern_scale})
			*amount = static_cast<int>(std::lround(*amount * scale));
		tile.width = w;
		tile.height = h;
		tile.rgba.resize(w * h * 4);
		tile.has_mask = layer.has_mask && layer.mask_enabled;
		if (tile.has_mask) tile.mask.resize(w * h);
		for (int y = 0; y < h; ++y) {
			int sy = (2 * y + 1) * doc.height / (2 * h) - layer.y;
			if (sy < 0 || sy >= layer.height) continue;
			for (int x = 0; x < w; ++x) {
				int sx = (2 * x + 1) * doc.width / (2 * w) - layer.x;
				if (sx < 0 || sx >= layer.width) continue;
				int index = sy * layer.width + sx;
				std::copy_n(layer.rgba.data() + index * 4, 4, tile.rgba.data() + (y * w + x) * 4);
				if (tile.has_mask) tile.mask[y * w + x] = layer.mask[index];
			}
		}
	}
	return thumbnail_doc.Composite();
}

wxBitmap Thumbnail(Document const& doc, int row, wxSize size, std::vector<uint8_t> const& composite) {
	wxImage image(size.x, size.y, false);
	auto *out = image.GetData();
	auto const *mask = row >= 4 ? AlphaAt(doc, row)->second.get() : nullptr;
	for (int y = 0; y < size.y; ++y) {
		int sy = (2 * y + 1) * doc.height / (2 * size.y);
		for (int x = 0; x < size.x; ++x) {
			if (mask) {
				int sx = (2 * x + 1) * doc.width / (2 * size.x);
				std::fill_n(out, 3, mask->alpha[sy * doc.width + sx]);
				out += 3;
			}
			else {
				auto const *pixel = composite.data() + (y * size.x + x) * 4;
				int bg = ((x / 3 + y / 3) & 1) ? 200 : 255;
				for (int c = 0; c < 3; ++c)
					*out++ = static_cast<uint8_t>((pixel[row ? row - 1 : c] * pixel[3] + bg * (255 - pixel[3])) / 255);
			}
		}
	}
	return wxBitmap(image);
}

enum Action { Load = 1, Add, Subtract, Intersect, Save, New, Duplicate, Rename, DeleteAlpha, Replace, Invert };

std::optional<std::string> AskName(wxWindow *parent, Document const& doc, wxString const& title,
	wxString const& initial, std::string const& previous = {}) {
	wxDialog dlg(parent, wxID_ANY, title);
	dlg.SetBackgroundColour(kPanelBodyBg);
	dlg.SetForegroundColour(kTextPrimary);
	dlg.SetFont(EditorFont(&dlg, 12));
	ApplyDarkTitleBar(&dlg);
	auto *layout = new wxBoxSizer(wxVERTICAL);
	auto *row = new wxBoxSizer(wxHORIZONTAL);
	auto *label = new wxStaticText(&dlg, wxID_ANY, _("Name"));
	label->SetForegroundColour(kTextPrimary);
	row->Add(label, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, dlg.FromDIP(8));
	auto *input = new wxTextCtrl(&dlg, wxID_ANY, initial, wxDefaultPosition, dlg.FromDIP(wxSize(210, 23)), wxBORDER_NONE);
	input->SetBackgroundColour(kInputBg);
	input->SetForegroundColour(kTextPrimary);
	input->SetMargins(dlg.FromDIP(5), dlg.FromDIP(3));
	input->SetMaxLength(128);
	row->Add(input);
	layout->Add(row, 0, wxALL, dlg.FromDIP(14));
	auto *buttons = new wxBoxSizer(wxHORIZONTAL);
	auto *ok = new EditorButton(&dlg, wxID_OK, _("OK"), ButtonStyle::Primary, wxSize(70, 24));
	ok->SetDefault();
	buttons->Add(ok, 0, wxRIGHT, dlg.FromDIP(8));
	buttons->Add(new EditorButton(&dlg, wxID_CANCEL, _("Cancel"), ButtonStyle::Outline, wxSize(70, 24)));
	layout->Add(buttons, 0, wxALIGN_RIGHT | wxRIGHT | wxBOTTOM, dlg.FromDIP(14));
	dlg.SetSizerAndFit(layout);
	dlg.CentreOnParent();
	input->SetFocus();
	input->SelectAll();
	while (dlg.ShowModal() == wxID_OK) {
		auto name = from_wx(input->GetValue().Trim().Trim(false));
		if (!name.empty() && (name == previous || !doc.saved_selections.contains(name))) return name;
		wxMessageBox(_("Enter a unique channel name."), title, wxOK | wxICON_INFORMATION, parent);
	}
	return std::nullopt;
}

class ChannelsPanel final : public wxPanel {
	std::function<Document *()> get_doc;
	std::function<bool()> finish;
	std::function<void()> refresh_all;
	wxPanel *list = nullptr;
	EditorButton *save = nullptr, *remove = nullptr;
	int scroll = 0, scroll_grab = -1;
	wxBitmap eye;
	std::array<wxBitmap, 4> rgb;
	wxSize thumb_size;
	Document const *last_document = nullptr;
	int previous_row = -1;
	int reference_id = 0;
	std::vector<std::weak_ptr<Layer const>> layers;
	std::vector<uint8_t> composite;

	int RowHeight() const { return FromDIP(35); }
	int EyeWidth() const { return FromDIP(27); }
	int MaxScroll(Document const& doc) const {
		return std::max(0, RowCount(doc) * RowHeight() - list->GetClientSize().y);
	}
	wxRect ScrollThumb(Document const& doc) const {
		auto size = list->GetClientSize();
		int range = MaxScroll(doc);
		if (range == 0 || size.y <= 0) return {};
		int height = std::min(size.y, std::max(FromDIP(22), size.y * size.y / (range + size.y)));
		return {size.x - FromDIP(10), scroll * (size.y - height) / range, FromDIP(10), height};
	}
	void Reveal(Document const& doc, int row) {
		int bottom = (row + 1) * RowHeight();
		if (row * RowHeight() < scroll) scroll = row * RowHeight();
		else if (bottom > scroll + list->GetClientSize().y) scroll = bottom - list->GetClientSize().y;
		scroll = std::clamp(scroll, 0, MaxScroll(doc));
	}

	// Snapshot layers are shared across selection-only changes. Weak references
	// let the history budget evict old buffers even while this tab is hidden.
	void PreparePreview(Document const& doc) {
		auto box = FromDIP(wxSize(36, 25));
		float scale = std::min(float(box.x) / doc.width, float(box.y) / doc.height);
		wxSize size(std::max(1, static_cast<int>(std::lround(doc.width * scale))),
			std::max(1, static_cast<int>(std::lround(doc.height * scale))));
		// Video-frame visibility can change without creating an undo snapshot.
		int ref = doc.FindReferenceLayer();
		int visible_ref = ref >= 0 && doc.layers[ref].visible ? doc.layers[ref].id : 0;
		bool current = last_document == &doc && size == thumb_size && !composite.empty() && reference_id == visible_ref;
		if (doc.history_index >= 0 && doc.history_index < static_cast<int>(doc.history.size())) {
			auto const& snapshot = doc.history[doc.history_index].layers;
			current = current && std::equal(snapshot.begin(), snapshot.end(), layers.begin(), layers.end(),
				[](auto const& saved, auto const& cached) { return saved == cached.lock(); });
			if (!current) layers.assign(snapshot.begin(), snapshot.end());
		}
		else current = false;
		int active = ActiveRow(doc);
		if (last_document != &doc) scroll = 0;
		if (last_document != &doc || active != previous_row) Reveal(doc, active);
		previous_row = active;
		if (!current) {
			last_document = &doc;
			reference_id = visible_ref;
			thumb_size = size;
			composite.clear();
			rgb = {};
		}
	}

	wxBitmap GetThumb(Document const& doc, int row) {
		if (row >= 4) return Thumbnail(doc, row, thumb_size, composite);
		if (composite.empty()) composite = SmallComposite(doc, thumb_size.x, thumb_size.y);
		if (!rgb[row].IsOk()) rgb[row] = Thumbnail(doc, row, thumb_size, composite);
		return rgb[row];
	}

	void Paint(wxPaintEvent&) {
		wxAutoBufferedPaintDC dc(list);
		ClearPanel(dc, kPanelBodyBg);
		auto *doc = get_doc();
		if (!doc || !list->IsShownOnScreen()) return;
		PreparePreview(*doc);
		scroll = std::clamp(scroll, 0, MaxScroll(*doc));
		auto size = list->GetClientSize();
		int h = RowHeight(), active = ActiveRow(*doc);
		save->Enable(doc->selection.active);
		remove->Enable(active >= 4);
		int edge = size.x - (MaxScroll(*doc) ? FromDIP(11) : 0);
		if (!eye.IsOk() || eye.GetHeight() != FromDIP(14)) eye = MakeEyeIcon(true, FromDIP(14));
		dc.SetFont(EditorFont(this, 11));
		for (int row = scroll / h; row < RowCount(*doc); ++row) {
			int y = row * h - scroll;
			if (y >= size.y) break;
			bool visible = Visible(*doc, row);
			bool selected = row >= 4 ? active == row : active < 4 && visible;
			dc.SetPen(*wxTRANSPARENT_PEN);
			dc.SetBrush(wxBrush(selected ? kPanelRowSel : kPanelBodyBg));
			dc.DrawRectangle(0, y, edge, h);
			dc.SetPen(wxPen(kPanelBorder));
			dc.DrawLine(0, y + h - 1, edge, y + h - 1);
			dc.DrawLine(EyeWidth(), y, EyeWidth(), y + h);
			if (visible) dc.DrawBitmap(eye, (EyeWidth() - eye.GetWidth()) / 2, y + (h - eye.GetHeight()) / 2, true);
			wxRect frame(FromDIP(32), y + (h - thumb_size.y) / 2, thumb_size.x, thumb_size.y);
			frame.x += (FromDIP(36) - frame.width) / 2;
			dc.SetBrush(*wxTRANSPARENT_BRUSH);
			dc.SetPen(wxPen(row == active ? kTextPrimary : kPanelBorder));
			dc.DrawRectangle(wxRect(frame).Inflate(1));
			dc.DrawBitmap(GetThumb(*doc, row), frame.GetTopLeft(), false);
			int right = edge - FromDIP(9);
			if (row < 8 && edge > FromDIP(165)) {
				auto key = wxString::Format("Ctrl+%d", row + 2);
				right -= dc.GetTextExtent(key).x;
				dc.SetTextForeground(kTextMuted);
				dc.DrawText(key, right, y + (h - dc.GetCharHeight()) / 2);
				right -= FromDIP(7);
			}
			dc.SetTextForeground(kTextPrimary);
			int left = FromDIP(75);
			if (right > left) dc.DrawLabel(wxControl::Ellipsize(Label(*doc, row), dc, wxELLIPSIZE_END, right - left),
				wxRect(left, y, right - left, h), wxALIGN_CENTER_VERTICAL);
		}
		auto bar = ScrollThumb(*doc);
		if (!bar.IsEmpty()) {
			dc.SetPen(*wxTRANSPARENT_PEN);
			dc.SetBrush(wxBrush(kPanelBorder));
			dc.DrawRectangle(bar.x, 0, bar.width, size.y);
			dc.SetBrush(wxBrush(scroll_grab >= 0 ? kTextMuted : kTextDim));
			dc.DrawRoundedRectangle(bar.Deflate(FromDIP(2), 1), FromDIP(3));
		}
	}

	void LoadRow(Document& doc, int row, SelectionOp operation) {
		if (row < 4 && operation == SelectionOp::Replace) {
			HandleSelectionCommand(LoadCompositeCommand + row, this, doc, refresh_all);
			return;
		}
		if (!doc.selection.active && (operation == SelectionOp::Subtract || operation == SelectionOp::Intersect)) return;
		if (row >= 4) doc.selection.CombineMask(AlphaAt(doc, row)->second->alpha, operation);
		else doc.selection.CombineMask(CompositeChannel(doc, row), operation);
		doc.PushHistory("Load Selection");
		refresh_all();
	}

	bool CreateAlpha(Document& doc, Action action, int row) {
		if (doc.saved_selections.size() >= 512) {
			wxMessageBox(_("The document already has 512 selection channels."), _("Channels"), wxOK | wxICON_INFORMATION, this);
			return false;
		}
		int n = 1;
		while (doc.saved_selections.contains("Alpha " + std::to_string(n))) ++n;
		wxString initial = wxString::Format("Alpha %d", n);
		if (action == Duplicate) {
			auto stem = wxString::Format(_("%s copy"), Label(doc, row));
			initial = stem;
			for (int suffix = 2; doc.saved_selections.contains(from_wx(initial)); ++suffix)
				initial = stem + wxString::Format(" %d", suffix);
		}
		auto title = action == Duplicate ? _("Duplicate Channel") : action == Save ? _("Save Selection") : _("New Channel");
		auto key = AskName(this, doc, title, initial);
		if (!key) return false;
		if (action == Duplicate && row >= 4) doc.saved_selections.emplace(*key, AlphaAt(doc, row)->second);
		else {
			auto mask = std::make_shared<SelectionMask>();
			mask->width = doc.width;
			mask->height = doc.height;
			if (action == Save) mask->alpha = doc.selection.alpha;
			else if (action == Duplicate) mask->alpha = CompositeChannel(doc, row);
			else mask->alpha.resize(static_cast<size_t>(doc.width) * doc.height);
			mask->UpdateActiveFlag();
			doc.saved_selections.emplace(*key, std::move(mask));
		}
		if (action != Save) {
			doc.visible_alpha_channel = *key;
			doc.alpha_overlay = false;
		}
		int created = 4 + static_cast<int>(std::distance(doc.saved_selections.begin(), doc.saved_selections.find(*key)));
		Reveal(doc, created);
		doc.PushHistory(action == Duplicate ? "Duplicate Channel" : action == Save ? "Save Selection" : "New Channel");
		return true;
	}

	void Execute(Action action, int row = -1) {
		if (!get_doc() || !finish()) return;
		auto *doc = get_doc();
		if (!doc) return;
		if (row == -1) row = ActiveRow(*doc);
		if (row < 0 || row >= RowCount(*doc)) return;
		if (action >= Load && action <= Intersect) {
			LoadRow(*doc, row, static_cast<SelectionOp>(action - Load));
			return;
		}
		if ((action == Save || action == Replace) && !doc->selection.active) return;
		if (action == Save || action == New || action == Duplicate) {
			if (CreateAlpha(*doc, action, row)) refresh_all();
			return;
		}
		if (row < 4) return;
		auto key = AlphaAt(*doc, row)->first;
		if (action == DeleteAlpha) {
			doc->saved_selections.erase(key);
			if (doc->visible_alpha_channel == key) ShowChannel(*doc, 0);
			doc->PushHistory("Delete Selection Channel");
		}
		else if (action == Rename) {
			auto name = AskName(this, *doc, _("Rename Channel"), to_wx(key), key);
			if (!name || *name == key) return;
			doc->saved_selections.emplace(*name, doc->saved_selections.at(key));
			doc->saved_selections.erase(key);
			if (doc->visible_alpha_channel == key) doc->visible_alpha_channel = *name;
			Reveal(*doc, ActiveRow(*doc));
			doc->PushHistory("Rename Channel");
		}
		else if (action == Replace || action == Invert) {
			auto mask = std::make_shared<SelectionMask>();
			mask->width = doc->width;
			mask->height = doc->height;
			mask->alpha = action == Replace ? doc->selection.alpha : doc->saved_selections.at(key)->alpha;
			if (action == Invert) for (auto& value : mask->alpha) value = 255 - value;
			mask->UpdateActiveFlag();
			doc->saved_selections.at(key) = std::move(mask);
			doc->PushHistory(action == Replace ? "Save Selection" : "Invert Channel");
		}
		refresh_all();
	}

	void Context(wxMouseEvent& e) {
		auto *doc = get_doc();
		if (!doc) return;
		int row = (scroll + e.GetY()) / RowHeight();
		bool target = row >= 0 && row < RowCount(*doc);
		EditorMenu menu;
		menu.Append(New, _("New Channel..."));
		menu.Append(Save, _("Save Selection..."))->Enable(doc->selection.active);
		if (target) {
			menu.Append(Duplicate, _("Duplicate Channel..."));
			if (row >= 4) {
				menu.Append(Rename, _("Rename Channel..."));
				menu.Append(DeleteAlpha, _("Delete Channel"));
				menu.Append(Invert, _("Invert Channel"));
				menu.Append(Replace, _("Replace Channel with Selection"))->Enable(doc->selection.active);
			}
			menu.AppendSeparator();
			menu.Append(Load, _("Load Channel as Selection"));
			menu.Append(Add, _("Add to Selection"));
			menu.Append(Subtract, _("Subtract from Selection"))->Enable(doc->selection.active);
			menu.Append(Intersect, _("Intersect with Selection"))->Enable(doc->selection.active);
		}
		int choice = list->GetPopupMenuSelectionFromUser(menu, e.GetPosition());
		if (choice != wxID_NONE) Execute(static_cast<Action>(choice), target ? row : -1);
	}

	void Click(wxMouseEvent& e) {
		auto *doc = get_doc();
		if (!doc) return;
		auto bar = ScrollThumb(*doc);
		if (!bar.IsEmpty() && e.GetX() >= bar.x) {
			if (bar.Contains(e.GetPosition())) {
				scroll_grab = e.GetY() - bar.y;
				list->CaptureMouse();
			}
			else {
				int step = e.GetY() < bar.y ? -1 : 1;
				scroll = std::clamp(scroll + step * list->GetClientSize().y, 0, MaxScroll(*doc));
			}
			list->Refresh(false);
			return;
		}
		int row = (scroll + e.GetY()) / RowHeight();
		if (row < 0 || row >= RowCount(*doc)) return;
		if (e.LeftDClick()) {
			if (!e.CmdDown() && row >= 4 && e.GetX() >= EyeWidth()) Execute(Rename, row);
			return;
		}
		if (e.CmdDown()) {
			Execute(e.ShiftDown() ? (e.AltDown() ? Intersect : Add) : (e.AltDown() ? Subtract : Load), row);
			return;
		}
		if (!finish()) return;
		doc = get_doc();
		if (!doc || row >= RowCount(*doc)) return;
		if ((e.GetX() < EyeWidth() && !e.AltDown()) || e.ShiftDown()) Toggle(*doc, row);
		else ShowChannel(*doc, row);
		refresh_all();
	}

	void Motion(wxMouseEvent& e) {
		auto *doc = get_doc();
		if (!doc) return;
		if (scroll_grab >= 0) {
			int range = MaxScroll(*doc);
			int track = list->GetClientSize().y - ScrollThumb(*doc).height;
			if (track > 0) scroll = std::clamp(e.GetY() - scroll_grab, 0, track) * range / track;
			list->Refresh(false);
			return;
		}
		int row = (scroll + e.GetY()) / RowHeight();
		wxString tip;
		if (row >= 0 && row < RowCount(*doc)) {
			if (e.GetX() < EyeWidth()) tip = _("Toggle channel visibility");
			else tip = Label(*doc, row) + "\n" + _("Ctrl-click to load, Shift to add, Alt to subtract, Shift+Alt to intersect.");
		}
		if (list->GetToolTipText() != tip) list->SetToolTip(tip);
	}

public:
	ChannelsPanel(wxWindow *parent, std::function<Document *()> doc,
		std::function<bool()> finish_transform, std::function<void()> refresh)
	: wxPanel(parent), get_doc(std::move(doc)), finish(std::move(finish_transform)), refresh_all(std::move(refresh)) {
		SetBackgroundColour(kPanelBodyBg);
		auto *layout = new wxBoxSizer(wxVERTICAL);
		list = new wxPanel(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE);
		list->SetBackgroundStyle(wxBG_STYLE_PAINT);
		list->Bind(wxEVT_PAINT, &ChannelsPanel::Paint, this);
		list->Bind(wxEVT_LEFT_DOWN, &ChannelsPanel::Click, this);
		list->Bind(wxEVT_LEFT_DCLICK, &ChannelsPanel::Click, this);
		list->Bind(wxEVT_RIGHT_UP, &ChannelsPanel::Context, this);
		list->Bind(wxEVT_MOTION, &ChannelsPanel::Motion, this);
		list->Bind(wxEVT_MOUSEWHEEL, [this](wxMouseEvent& e) {
			auto *current = get_doc();
			if (!current || !e.GetWheelDelta()) return;
			int delta = e.GetWheelRotation() * 2 * RowHeight() / e.GetWheelDelta();
			scroll = std::clamp(scroll - delta, 0, MaxScroll(*current));
			list->Refresh(false);
		});
		list->Bind(wxEVT_LEFT_UP, [this](wxMouseEvent&) {
			if (list->HasCapture()) list->ReleaseMouse();
			scroll_grab = -1;
			list->Refresh(false);
		});
		list->Bind(wxEVT_MOUSE_CAPTURE_LOST, [this](wxMouseCaptureLostEvent&) { scroll_grab = -1; });
		list->Bind(wxEVT_SIZE, [this](wxSizeEvent& e) { list->Refresh(false); e.Skip(); });
		layout->Add(list, 1, wxEXPAND);
		auto *footer = new wxBoxSizer(wxHORIZONTAL);
		footer->AddStretchSpacer();
		auto button = [&](wxBitmap const& icon, wxString const& tip, Action action) {
			auto *control = IconButton(this, icon, tip, wxSize(23, 21));
			control->Bind(wxEVT_BUTTON, [this, action](wxCommandEvent&) { Execute(action); });
			footer->Add(control, 0, wxALIGN_CENTER_VERTICAL);
			return control;
		};
		button(MakeToolIcon(ToolId::MarqueeEllipse, FromDIP(16)), _("Load Channel as Selection"), Load);
		save = button(MakeLayerMaskIcon(FromDIP(15)), _("Save Selection as Channel"), Save);
		button(MakeLayerAddIcon(FromDIP(14)), _("Create a new channel"), New);
		remove = button(MakeLayerTrashIcon(FromDIP(14)), _("Delete Channel"), DeleteAlpha);
		footer->AddSpacer(FromDIP(13));
		layout->Add(footer, 0, wxEXPAND);
		SetSizer(layout);
	}

	void Refresh(bool erase = true, wxRect const *rect = nullptr) override {
		wxPanel::Refresh(erase, rect);
		if (list && IsShownOnScreen()) list->Refresh(false);
	}
};

} // namespace

bool ShowChannel(Document& doc, int index) {
	if (index < 0 || index >= RowCount(doc)) return false;
	doc.alpha_overlay = false;
	if (index < 4) {
		doc.visible_alpha_channel.clear();
		doc.channel_r = index == 0 || index == 1;
		doc.channel_g = index == 0 || index == 2;
		doc.channel_b = index == 0 || index == 3;
	}
	else doc.visible_alpha_channel = AlphaAt(doc, index)->first;
	return true;
}

wxPanel *BuildChannelsPanel(wxWindow *parent, std::function<Document *()> doc,
	std::function<bool()> finish, std::function<void()> refresh) {
	return new ChannelsPanel(parent, std::move(doc), std::move(finish), std::move(refresh));
}

} // namespace image_editor::ui
