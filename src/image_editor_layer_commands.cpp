// Copyright (c) 2026, Aegisub-smzase contributors
//
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.

#include "image_editor_layer_commands.h"

#include "image_editor_actions.h"
#include "image_editor_commands.h"
#include "image_editor_controls.h"

#include <algorithm>
#include <boost/scope_exit.hpp>
#include <unordered_set>
#include <wx/dialog.h>
#include <wx/stattext.h>

namespace image_editor::ui {
namespace {

int NeutralValue(BlendMode mode) {
	switch (mode) {
	case BlendMode::Darken: case BlendMode::Multiply: case BlendMode::ColorBurn:
	case BlendMode::LinearBurn: case BlendMode::DarkerColor: case BlendMode::Divide:
		return 255;
	case BlendMode::Lighten: case BlendMode::Screen: case BlendMode::ColorDodge:
	case BlendMode::LinearDodge: case BlendMode::LighterColor: case BlendMode::Difference:
	case BlendMode::Exclusion: case BlendMode::Subtract:
		return 0;
	case BlendMode::Overlay: case BlendMode::SoftLight: case BlendMode::HardLight:
	case BlendMode::VividLight: case BlendMode::LinearLight: case BlendMode::PinLight:
		return 128;
	default: return -1;
	}
}

wxString NeutralLabel(BlendMode mode) {
	auto name = BlendModeName(mode);
	switch (NeutralValue(mode)) {
	case 255: return wxString::Format(_("&Fill with %s-neutral color (white)"), name);
	case 0: return wxString::Format(_("&Fill with %s-neutral color (black)"), name);
	case 128: return wxString::Format(_("&Fill with %s-neutral color (50%% gray)"), name);
	default: return wxString::Format(_("(No neutral color exists for %s mode.)"), name);
	}
}

// AddEmptyLayer inserts above a normal layer or as the top child of a group.
bool CanClipNewLayer(Document const& doc) {
	auto *active = doc.ActiveLayer();
	if (!active) return false;
	int below = doc.active_layer - int(active->is_group);
	Layer candidate;
	candidate.parent_group_id = active->is_group ? active->id : active->parent_group_id;
	return below >= 0 && CanClipTo(candidate, doc.layers[below]);
}

wxString NextLayerName(Document const& doc) {
	return wxString::Format(_("Layer %d"), doc.next_layer_id);
}

bool CreateLayer(Document& doc, std::string const& name, BlendMode mode, int opacity, bool clip, bool fill) {
	int gray = NeutralValue(mode);
	if ((clip && !CanClipNewLayer(doc)) || (fill && gray < 0)) return false;
	{
		bool previous = std::exchange(doc.previewing_filter, true);
		BOOST_SCOPE_EXIT_ALL(&) { doc.previewing_filter = previous; };
		doc.AddEmptyLayer(name.empty() ? NextLayerName(doc).utf8_string() : name);
	}
	auto& layer = *doc.ActiveLayer();
	layer.blend_mode = mode;
	layer.opacity = opacity;
	layer.clipped = clip;
	if (fill) {
		auto& pixels = layer.rgba;
		if (gray != 0) std::fill(pixels.begin(), pixels.end(), static_cast<uint8_t>(gray));
		if (gray != 255)
			for (size_t i = 3; i < pixels.size(); i += 4) pixels[i] = 255;
	}
	doc.PushHistory("New Layer");
	return true;
}

bool ShowNewLayer(wxWindow *parent, Document& doc) {
	wxDialog dialog(parent, wxID_ANY, _("New Layer"));
	dialog.SetFont(EditorFont(&dialog, 12));
	dialog.SetBackgroundColour(kPanelBodyBg);
	dialog.SetForegroundColour(kTextPrimary);
	ApplyDarkTitleBar(&dialog, kPanelHeaderBg);
	auto body = new wxBoxSizer(wxHORIZONTAL);
	auto controls = new wxFlexGridSizer(2, dialog.FromDIP(8), dialog.FromDIP(7));
	controls->AddGrowableCol(1);
	auto label = [&](wxString const& text) {
		auto item = new wxStaticText(&dialog, wxID_ANY, text);
		item->SetForegroundColour(kTextPrimary);
		return item;
	};
	controls->Add(label(_("&Name:")), 0, wxALIGN_RIGHT | wxALIGN_CENTER_VERTICAL);
	auto suggested = NextLayerName(doc);
	auto name = new wxTextCtrl(&dialog, wxID_ANY, suggested, wxDefaultPosition, dialog.FromDIP(wxSize(270, 23)), wxBORDER_NONE);
	name->SetBackgroundColour(kInputBg);
	name->SetForegroundColour(kTextPrimary);
	name->SetMargins(dialog.FromDIP(5), dialog.FromDIP(3));
	name->SetMaxLength(65536);
	controls->Add(name, 1, wxEXPAND);
	controls->AddSpacer(0);
	auto clip = new EditorCheck(&dialog, wxID_ANY, _("Use &Previous Layer to Create Clipping Mask"));
	clip->Enable(CanClipNewLayer(doc));
	int above = doc.active_layer + 1;
	// Preserve the existing clipping base when inserting into a chain.
	clip->SetValue(clip->IsEnabled() && !doc.ActiveLayer()->is_group &&
		above < int(doc.layers.size()) && doc.layers[above].clipped);
	controls->Add(clip);

	controls->Add(label(_("&Mode:")), 0, wxALIGN_RIGHT | wxALIGN_CENTER_VERTICAL);
	auto row = new wxBoxSizer(wxHORIZONTAL);
	wxArrayString modes;
	int width = 0;
	for (int i = 0; i < int(BlendMode::Count); ++i) {
		auto mode = static_cast<BlendMode>(i);
		modes.Add(BlendModeName(mode));
		width = std::max(width, dialog.GetTextExtent(NeutralLabel(mode)).x);
	}
	auto mode = new EditorChoice(&dialog, modes, dialog.FromDIP(wxSize(140, 22)));
	row->Add(mode, 1, wxALIGN_CENTER_VERTICAL);
	row->Add(label(_("&Opacity:")), 0, wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, dialog.FromDIP(8));
	auto opacity = new EditorNumber(&dialog, 0, 100, 100, wxSize(64, 22), "%");
	row->Add(opacity, 0, wxALIGN_CENTER_VERTICAL);
	controls->Add(row, 1, wxEXPAND);
	controls->AddSpacer(0);
	auto fill = new EditorCheck(&dialog, wxID_ANY, NeutralLabel(BlendMode::Normal));
	fill->SetMinSize(wxSize(width + dialog.FromDIP(22), dialog.FromDIP(20)));
	fill->Disable();
	controls->Add(fill, 0, wxEXPAND);
	mode->Bind(wxEVT_COMBOBOX, [mode, fill](wxCommandEvent&) {
		auto value = static_cast<BlendMode>(mode->GetSelection());
		fill->SetLabel(NeutralLabel(value));
		fill->Enable(NeutralValue(value) >= 0);
		if (!fill->IsEnabled()) fill->SetValue(false);
		fill->Refresh(false);
	});
	body->Add(controls, 1, wxALL, dialog.FromDIP(14));

	auto buttons = new wxBoxSizer(wxVERTICAL);
	auto ok = new EditorButton(&dialog, wxID_OK, _("OK"), ButtonStyle::Outline, wxSize(78, 25));
	ok->SetDefault();
	buttons->Add(ok, 0, wxEXPAND | wxBOTTOM, dialog.FromDIP(8));
	buttons->Add(new EditorButton(&dialog, wxID_CANCEL, _("Cancel"), ButtonStyle::Outline, wxSize(78, 25)), 0, wxEXPAND);
	body->Add(buttons, 0, wxTOP | wxRIGHT, dialog.FromDIP(14));
	name->Bind(wxEVT_TEXT, [name, ok](wxCommandEvent&) {
		auto value = name->GetValue();
		ok->Enable(!value.empty() && value.utf8_string().size() <= 65536);
	});
	dialog.SetSizerAndFit(body);
	dialog.CenterOnParent();
	name->SetFocus();
	name->SelectAll();
	if (dialog.ShowModal() != wxID_OK) return false;
	// An unchanged default name should advance with each playback.
	auto custom = name->GetValue() == suggested ? std::string{} : name->GetValue().utf8_string();
	auto blend = static_cast<BlendMode>(mode->GetSelection());
	if (!CreateLayer(doc, custom, blend, opacity->GetValue(), clip->GetValue(), fill->GetValue())) return false;
	std::vector<int> parameters{int(blend), opacity->GetValue(), clip->GetValue(), fill->GetValue()};
	for (unsigned char c : custom) parameters.push_back(c);
	CaptureActionParameters(std::move(parameters));
	return true;
}

// A row owns its entire subtree, even when its group is expanded. Positions
// and action offsets count only editable direct siblings, bottom to top.
struct Row {
	int first, last;
	bool selected = false;
};

struct Arrangement {
	std::vector<Row> rows;
	int active = -1;
	int parent = -1;

	explicit Arrangement(Document const *doc) {
		auto layer = doc ? doc->ActiveLayer() : nullptr;
		if (!layer || layer->is_reference) return;
		for (int i = 0; i < int(doc->layers.size()); ++i) {
			auto const& sibling = doc->layers[i];
			if (layer->parent_group_id && sibling.id == layer->parent_group_id) {
				parent = i;
				break;
			}
			if (sibling.is_reference || sibling.parent_group_id != layer->parent_group_id) continue;
			if (i == doc->active_layer) active = int(rows.size());
			rows.push_back({doc->LayerRangeStart(i), i});
		}
	}

	bool Select(Document const& doc, std::vector<int> const& ids, bool allow_locked = false) {
		if (active < 0) return false;
		std::unordered_set<int> selection(ids.begin(), ids.end());
		if (selection.empty()) selection.insert(doc.ActiveLayer()->id);
		if (!selection.contains(doc.ActiveLayer()->id)) return false;
		for (auto& row : rows) {
			auto const& layer = doc.layers[row.last];
			row.selected = selection.erase(layer.id) != 0;
			if (row.selected && layer.lock_all && !allow_locked) return false;
		}
		return selection.empty();
	}

	bool CanShift(bool forward) const {
		for (size_t i = 1; i < rows.size(); ++i) {
			if (rows[i-1].selected == forward && rows[i].selected != forward) return true;
		}
		return false;
	}

	std::vector<int> Offsets() const {
		std::vector<int> offsets;
		for (int i = 0; i < int(rows.size()); ++i) {
			if (rows[i].selected) offsets.push_back(i - active);
		}
		return offsets;
	}

	bool Move(Document& doc, int id) {
		bool forward = id == ID_LAYER_FRONT || id == ID_LAYER_MOVE_UP;
		bool step = id == ID_LAYER_MOVE_UP || id == ID_LAYER_MOVE_DOWN;
		if (!step && id != ID_LAYER_FRONT && id != ID_LAYER_BACK) return false;
		bool leave_group = !CanShift(forward);
		if (leave_group && (!step || parent < 0)) return false;
		auto offsets = Offsets();
		if (offsets.size() == 1) {
			bool moved = step ? doc.MoveLayer(doc.active_layer, doc.active_layer + (forward ? 1 : -1))
				: doc.MoveLayer(doc.active_layer, forward ? rows.back().last : rows.front().last,
					forward ? LayerDrop::Above : LayerDrop::Below);
			if (!moved) return false;
		}
		else {
			MoveSelection(doc, forward, step, leave_group);
			doc.PushHistory("Reorder Layer");
		}
		CaptureActionParameters(std::move(offsets));
		return true;
	}

	void MoveSelection(Document& doc, bool forward, bool step, bool leave_group) {
		int active_id = doc.ActiveLayer()->id;
		int first = rows.front().first;
		auto begin = doc.layers.begin();
		if (leave_group) {
			// The selection is already a single run at an edge. At the bottom,
			// reparenting alone places it immediately below its old folder.
			for (auto row : rows) {
				if (row.selected) doc.layers[row.last].parent_group_id = doc.layers[parent].parent_group_id;
			}
			if (forward) {
				auto start = std::find_if(rows.begin(), rows.end(), [](Row r) { return r.selected; });
				std::rotate(begin + start->first, begin + parent, begin + parent + 1);
			}
		}
		else {
			if (!step) std::stable_partition(rows.begin(), rows.end(), [forward](Row r) { return r.selected != forward; });
			else if (forward) {
				for (size_t i = rows.size() - 1; i > 0; --i)
					if (rows[i-1].selected && !rows[i].selected) std::swap(rows[i-1], rows[i]);
			}
			else {
				for (size_t i = 1; i < rows.size(); ++i)
					if (rows[i].selected && !rows[i-1].selected) std::swap(rows[i-1], rows[i]);
			}
			std::vector<Layer> arranged;
			arranged.reserve((parent < 0 ? doc.layers.size() : size_t(parent)) - first);
			for (auto row : rows) {
				for (int i = row.first; i <= row.last; ++i) arranged.push_back(std::move(doc.layers[i]));
			}
			std::move(arranged.begin(), arranged.end(), begin + first);
		}
		for (int i = first; i < int(doc.layers.size()); ++i) {
			if (doc.layers[i].id == active_id) { doc.active_layer = i; break; }
		}
	}
};

bool CopyOrMerge(Document& doc, int id, std::vector<int>& selection) {
	if (selection.size() < 2) return false;
	if (id == ID_LAYER_MERGE_DOWN) {
		if (!doc.MergeLayers(selection)) return false;
		selection.clear();
		return true;
	}
	if (id != ID_LAYER_DUP && (id != ID_LAYER_VIA_COPY || doc.selection.active)) return false;
	auto copies = doc.DuplicateLayers(selection, [](std::string const& name) {
		return wxString::Format(_("%s copy"), wxString::FromUTF8(name)).utf8_string();
	});
	if (copies.empty()) return false;
	selection = std::move(copies);
	return true;
}

} // namespace

void AppendMergeCommand(wxMenu& menu, Document const *doc, std::vector<int> const& selected_layer_ids) {
	auto *layer = doc ? doc->ActiveLayer() : nullptr;
	bool multiple = selected_layer_ids.size() > 1;
	wxString title = multiple ? _("Merge Layers") : layer && layer->is_group ? _("Merge Group") : _("Merge Down");
	bool enabled = layer && !layer->is_reference && (!multiple || doc->CanMergeLayers(selected_layer_ids));
	menu.Append(ID_LAYER_MERGE_DOWN, title + "\tCtrl+E")->Enable(enabled);
}

void AppendArrangeCommands(wxMenu& menu, Document const *doc, std::vector<int> const& selected_layer_ids) {
	Arrangement order(doc);
	bool enabled = doc && order.Select(*doc, selected_layer_ids);
	bool front = enabled && order.CanShift(true);
	bool back = enabled && order.CanShift(false);
	bool grouped = enabled && order.parent >= 0;
	auto arrange = new EditorMenu;
	arrange->Append(ID_LAYER_FRONT, _("Bring to Front") + "\tShift+Ctrl+]")->Enable(front);
	arrange->Append(ID_LAYER_MOVE_UP, _("Bring Forward") + "\tCtrl+]")->Enable(front || grouped);
	arrange->Append(ID_LAYER_MOVE_DOWN, _("Send Backward") + "\tCtrl+[")->Enable(back || grouped);
	arrange->Append(ID_LAYER_BACK, _("Send to Back") + "\tShift+Ctrl+[")->Enable(back);
	menu.AppendSubMenu(arrange, _("Arrange"))->Enable(front || back || grouped);
}

bool HandleLayerCommand(int id, wxWindow *parent, Document& doc, std::vector<int>& selected_layer_ids) {
	if (id == ID_LAYER_NEW_DIALOG) return ShowNewLayer(parent, doc);
	Arrangement order(&doc);
	if (id == ID_LAYER_DUP || id == ID_LAYER_VIA_COPY || id == ID_LAYER_MERGE_DOWN) {
		if (!order.Select(doc, selected_layer_ids, id != ID_LAYER_MERGE_DOWN) || !CopyOrMerge(doc, id, selected_layer_ids)) return false;
		CaptureActionParameters(order.Offsets());
		return true;
	}
	return order.Select(doc, selected_layer_ids) && order.Move(doc, id);
}

bool ReplayLayerCommand(int id, Document& doc, std::span<int const> parameters) {
	if (id == ID_LAYER_NEW_DIALOG) {
		if (parameters.size() < 4 || parameters.size() > 65540 || parameters[0] < 0 || parameters[0] >= int(BlendMode::Count) ||
			parameters[1] < 0 || parameters[1] > 100 || parameters[2] < 0 || parameters[2] > 1 ||
			parameters[3] < 0 || parameters[3] > 1) return false;
		std::string name;
		for (int c : parameters.subspan(4)) {
			if (c <= 0 || c > 255) return false;
			name.push_back(static_cast<char>(c));
		}
		if (!name.empty() && wxString::FromUTF8(name).empty()) return false;
		return CreateLayer(doc, name, static_cast<BlendMode>(parameters[0]), parameters[1], parameters[2], parameters[3]);
	}
	Arrangement order(&doc);
	if (order.active < 0 || parameters.size() > order.rows.size()) return false;
	bool copying = id == ID_LAYER_DUP || id == ID_LAYER_VIA_COPY;
	// Legacy single-layer move actions used an empty parameter list.
	if (parameters.empty()) order.rows[order.active].selected = true;
	for (int offset : parameters) {
		if (offset < -order.active || offset >= int(order.rows.size()) - order.active) return false;
		auto& row = order.rows[order.active + offset];
		if (row.selected || (!copying && doc.layers[row.last].lock_all)) return false;
		row.selected = true;
	}
	if (!order.rows[order.active].selected || (!copying && doc.ActiveLayer()->lock_all)) return false;
	if (copying || id == ID_LAYER_MERGE_DOWN) {
		std::vector<int> ids;
		for (auto const& row : order.rows) if (row.selected) ids.push_back(doc.layers[row.last].id);
		return CopyOrMerge(doc, id, ids);
	}
	return order.Move(doc, id);
}

} // namespace image_editor::ui
