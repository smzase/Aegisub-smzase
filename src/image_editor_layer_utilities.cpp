// Copyright (c) 2026, Aegisub-smzase contributors
//
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.

#include "image_editor_layer_utilities.h"

#include "image_editor_commands.h"
#include "image_editor_controls.h"

#include <algorithm>
#include <optional>
#include <unordered_set>
#include <wx/msgdlg.h>

namespace image_editor::ui {
namespace {

enum Command {
	SelectSiblings = 26100, SelectVisible, SelectClippingSet, SelectActive, SelectParent, SelectChildren,
	GroupClippingSet, ExpandGroups, CollapseGroups,
	ShowSelected, HideSelected, IsolateSelected, ShowSiblings, HideSiblings, IsolateSiblings, ShowAll, HideAll,
	LockTransparency, LockPixels, LockPosition, LockSelected, UnlockSelected, UnlockAll,
	DeleteSelected, DeleteHidden, DeleteEmpty, MaskFromTransparency
};

bool Locked(Layer const& layer) {
	return layer.lock_all || layer.lock_pixels || layer.lock_position || layer.lock_transparent;
}

struct Row {
	int parent = -1;
	int base = -1;
	bool sibling = false;
	bool selected = false;
	bool clipping_set = false;
	bool required_base = false;
	bool ancestor = false;
	bool in_selection = false;
	bool hidden = false;
	bool locked = false;
};

// The layer panel stores sibling IDs, with an empty list for a single active
// layer. Build the folder and clipping relationships from metadata only.
struct Stack {
	Document const& doc;
	std::vector<Row> rows;
	std::vector<int> selection;

	Stack(Document const& doc, std::vector<int> const& ids) : doc(doc), rows(doc.layers.size()) {
		auto const& active = *doc.ActiveLayer();
		std::unordered_set<int> selected(ids.begin(), ids.end());
		if (!selected.contains(active.id)) selected = {active.id};
		std::vector<int> groups;
		for (int i = int(rows.size()) - 1; i >= 0; --i) {
			auto const& layer = doc.layers[i];
			auto& row = rows[i];
			while (!groups.empty() && doc.layers[groups.back()].id != layer.parent_group_id) groups.pop_back();
			if (!groups.empty()) row.parent = groups.back();
			if (layer.is_group) groups.push_back(i);
			row.sibling = !layer.is_reference && !active.is_reference && layer.parent_group_id == active.parent_group_id;
			row.selected = row.sibling && selected.contains(layer.id);
			row.in_selection = row.selected || (row.parent >= 0 && rows[row.parent].in_selection);
			row.hidden = !layer.visible || (row.parent >= 0 && rows[row.parent].hidden);
			row.locked = Locked(layer) || (row.parent >= 0 && rows[row.parent].locked);
		}
		for (int i = rows[doc.active_layer].parent; i >= 0; i = rows[i].parent) rows[i].ancestor = true;
		for (int i = 0; i < int(rows.size()); ++i) {
			auto& row = rows[i];
			row.base = i && doc.layers[i].clipped && CanClipTo(doc.layers[i], doc.layers[i-1]) ? rows[i-1].base : i;
			if (row.selected) {
				selection.push_back(i);
				rows[row.base].required_base = true;
			}
		}
		for (auto& row : rows) row.clipping_set = rows[row.base].required_base;
	}

	std::vector<int> Select(int id) const {
		std::vector<int> result;
		for (int i = 0; i < int(rows.size()); ++i) {
			auto const& row = rows[i];
			if (doc.layers[i].is_reference) continue;
			switch (id) {
				case SelectSiblings: if (row.sibling) result.push_back(i); break;
				case SelectVisible:
					if (row.sibling && !row.hidden && !rows[row.base].hidden) result.push_back(i);
					break;
				case SelectClippingSet: if (row.clipping_set) result.push_back(i); break;
				case SelectActive: if (i == doc.active_layer) result.push_back(i); break;
				case SelectParent: if (i == rows[doc.active_layer].parent) result.push_back(i); break;
				case SelectChildren: if (row.parent == doc.active_layer) result.push_back(i); break;
			}
		}
		return result;
	}

	bool Visible(int id, int i) const {
		auto const& layer = doc.layers[i];
		auto const& row = rows[i];
		if (layer.is_reference) return layer.visible;
		switch (id) {
			case ShowAll: return true;
			case HideAll: return false;
			case ShowSelected: return layer.visible || row.selected || row.required_base || row.ancestor;
			case HideSelected: return layer.visible && !row.selected;
			case ShowSiblings: return layer.visible || row.sibling || row.ancestor;
			case HideSiblings: return layer.visible && !row.sibling;
			case IsolateSelected:
			case IsolateSiblings:
				if (row.selected || row.required_base || row.ancestor) return true;
				// Hide unrelated branches at the folder root. Preserve their
				// internal eye settings, including those of selected folders.
				if (row.sibling || (id == IsolateSelected && (row.parent < 0 || rows[row.parent].ancestor))) return false;
				return layer.visible;
			default: return layer.visible;
		}
	}

	bool CanShow(int id) const {
		if (selection.empty() && id != ShowAll && id != HideAll) return false;
		for (int i = 0; i < int(rows.size()); ++i)
			if (doc.layers[i].visible != Visible(id, i)) return true;
		return false;
	}

	bool CanGroupClippingSet() const {
		bool has_clip = false;
		for (size_t i = 0; i < rows.size(); ++i) {
			if (rows[i].locked && (rows[i].clipping_set || rows[i].in_selection)) return false;
			if (rows[i].clipping_set && doc.layers[i].clipped) has_clip = true;
		}
		return has_clip;
	}
};

bool SetSelection(Document& doc, std::vector<int>& selected, std::vector<int> const& indices) {
	if (indices.empty()) return false;
	if (!std::binary_search(indices.begin(), indices.end(), doc.active_layer)) doc.active_layer = indices.back();
	selected.clear();
	if (indices.size() > 1) {
		for (int i : indices) selected.push_back(doc.layers[i].id);
	}
	doc.editing_mask = false;
	return true;
}

bool SetExpanded(Document& doc, std::vector<int>& selected, Stack const& stack, bool expand) {
	bool changed = false;
	for (auto& layer : doc.layers) {
		if (!layer.is_group || layer.group_expanded == expand) continue;
		layer.group_expanded = expand;
		changed = true;
	}
	if (changed && !expand && stack.rows[doc.active_layer].parent >= 0) {
		while (stack.rows[doc.active_layer].parent >= 0) doc.active_layer = stack.rows[doc.active_layer].parent;
		selected.clear();
		doc.editing_mask = false;
	}
	return changed;
}

bool CanMakeMask(Layer const& layer) {
	return !layer.has_mask && !layer.IsEmpty() && !layer.IsLockedForErase(false) && !layer.text_meta.active;
}

void MakeMask(Document& doc) {
	auto& layer = *doc.ActiveLayer();
	// Transfer the straight alpha so fractional edges are applied exactly once.
	// Keep the original raster extent, including off-canvas pixels.
	layer.mask.resize(layer.rgba.size() / 4);
	for (size_t i = 0; i < layer.mask.size(); ++i) {
		layer.mask[i] = layer.rgba[i * 4 + 3];
		layer.rgba[i * 4 + 3] = 255;
	}
	layer.has_mask = layer.mask_enabled = doc.editing_mask = true;
	doc.PushHistory(wxTRANSLATE("Layer Mask from Transparency"));
}

struct Locks {
	bool Layer::*field = nullptr;
	bool checked = true;
	bool enabled = false;

	Locks(Stack const& stack, int id) {
		switch (id) {
			case LockTransparency: field = &Layer::lock_transparent; break;
			case LockPixels: field = &Layer::lock_pixels; break;
			case LockPosition: field = &Layer::lock_position; break;
			case LockSelected: field = &Layer::lock_all; break;
		}
		for (size_t i = 0; i < stack.rows.size(); ++i) {
			if (!Target(stack, i, id)) continue;
			auto const& layer = stack.doc.layers[i];
			if (field) {
				enabled = true;
				checked &= layer.*field;
			}
			else enabled |= Locked(layer);
		}
	}

	bool Target(Stack const& stack, size_t i, int id) const {
		auto const& layer = stack.doc.layers[i];
		if (layer.is_reference || (id != UnlockAll && !stack.rows[i].in_selection)) return false;
		if (id == LockTransparency && layer.IsParametric()) return false;
		return !field || id == LockSelected || (!layer.lock_all && !layer.is_group);
	}

	bool Apply(Document& doc, Stack const& stack, int id) const {
		if (!enabled) return false;
		for (size_t i = 0; i < stack.rows.size(); ++i) {
			if (!Target(stack, i, id)) continue;
			auto& layer = doc.layers[i];
			if (field) layer.*field = !checked;
			else layer.lock_all = layer.lock_pixels = layer.lock_position = layer.lock_transparent = false;
		}
		doc.PushHistory(field && !checked ? wxTRANSLATE("Lock Layers") : wxTRANSLATE("Unlock Layers"));
		return true;
	}
};

bool EmptyCandidate(Layer const& layer) {
	return !layer.is_group && !layer.IsParametric() && !layer.text_meta.active && !layer.has_mask && !layer.effects.HasEffects();
}

bool Transparent(Layer const& layer) {
	for (size_t i = 3; i < layer.rgba.size(); i += 4)
		if (layer.rgba[i]) return false;
	return true;
}

// Protect every surviving layer's ancestors and clipping base. A hidden
// group can contain locked artwork and a transparent base can still support
// a fully painted clipping layer. Neither may be orphaned by cleanup.
std::vector<int> Deletion(Stack const& stack, int id, bool scan_pixels) {
	auto const& layers = stack.doc.layers;
	std::vector<bool> remove(layers.size());
	int remaining = 0;
	for (int i = 0; i < int(layers.size()); ++i) {
		auto const& layer = layers[i];
		auto const& row = stack.rows[i];
		if (layer.is_reference) continue;
		if (!row.locked) {
			if (id == DeleteSelected) remove[i] = row.in_selection;
			if (id == DeleteHidden) remove[i] = row.hidden;
			if (id == DeleteEmpty) remove[i] = EmptyCandidate(layer) && (!scan_pixels || Transparent(layer));
		}
		if (!layer.is_group && !remove[i]) ++remaining;
	}
	// Keep one working layer even when a video reference is present. The
	// reference is excluded from project files and from the exported image.
	if (!remaining && (id != DeleteEmpty || scan_pixels)) {
		int keep = stack.doc.active_layer;
		if (layers[keep].is_group || layers[keep].is_reference) {
			for (int i = 0; i < int(layers.size()); ++i) {
				if (layers[i].is_reference) continue;
				keep = i;
				if (!layers[i].is_group) break;
			}
		}
		remove[stack.rows[keep].base] = false;
	}
	for (int i = 0; i < int(layers.size()); ++i) {
		if (remove[i]) continue;
		auto const& row = stack.rows[i];
		remove[row.base] = false;
		if (row.parent >= 0) remove[row.parent] = false;
	}
	std::vector<int> indices;
	int artwork = 0;
	for (int i = 0; i < int(layers.size()); ++i) {
		if (!layers[i].is_reference && !layers[i].is_group) ++artwork;
		if (id == DeleteSelected && stack.rows[i].in_selection && !remove[i]) return {};
		if (remove[i]) indices.push_back(i);
	}
	if (id == DeleteEmpty && artwork < 2) return {};
	return indices;
}

bool DeleteLayers(wxWindow *parent, Document& doc, Stack const& stack, int id, std::vector<int>& selected) {
	auto indices = Deletion(stack, id, true);
	auto action = id == DeleteSelected ? wxTRANSLATE("Delete Selected Layers") :
		id == DeleteHidden ? wxTRANSLATE("Delete Hidden Layers") : wxTRANSLATE("Delete Empty Layers");
	auto title = wxGetTranslation(action);
	if (indices.empty()) {
		if (id == DeleteEmpty) wxMessageBox(_("No empty layers can be deleted."), title, wxOK | wxICON_INFORMATION, parent);
		return false;
	}
	auto message = wxString::Format(_("Delete the following layers and groups (%d)?"), int(indices.size()));
	for (size_t i = 0; i < std::min<size_t>(indices.size(), 6); ++i) {
		auto const& layer = doc.layers[indices[indices.size() - 1 - i]];
		message += "\n" + wxString::FromUTF8(layer.name).Left(80);
	}
	if (indices.size() > 6) message += wxString::Format(_("\n... and %d more"), int(indices.size()) - 6);
	if (wxMessageBox(message, title, wxYES_NO | wxNO_DEFAULT | wxICON_QUESTION, parent) != wxYES) return false;

	// Compact once. When the active row goes away, prefer a surviving
	// selected sibling, then the adjacent row below the selection.
	std::vector<int> surviving_selection;
	surviving_selection.reserve(stack.selection.size());
	int active = -1, sibling = -1, fallback = -1;
	size_t next = 0;
	for (int i = 0; i < int(doc.layers.size()); ++i) {
		if (next < indices.size() && indices[next] == i) { ++next; continue; }
		int dest = i - int(next);
		if (i == doc.active_layer) active = dest;
		if (stack.rows[i].selected) {
			sibling = dest;
			surviving_selection.push_back(doc.layers[i].id);
		}
		if (!doc.layers[i].is_reference && (fallback < 0 || i < doc.active_layer)) fallback = dest;
		if (dest != i) doc.layers[dest] = std::move(doc.layers[i]);
	}
	doc.layers.resize(doc.layers.size() - next);
	if (active < 0) {
		active = sibling >= 0 ? sibling : fallback;
		doc.editing_mask = false;
	}
	doc.active_layer = active;
	if (surviving_selection.size() < 2) selected.clear();
	else selected = std::move(surviving_selection);
	doc.PushHistory(action);
	return true;
}

} // namespace

void AppendLayerUtilities(wxMenu& menu, Document const *doc, std::vector<int> const& selected) {
	auto const *active = doc ? doc->ActiveLayer() : nullptr;
	std::optional<Stack> stack;
	if (active) stack.emplace(*doc, selected);
	wxMenu *mask_menu = nullptr;
	menu.FindItem(ID_LAYER_MASK_REVEAL, &mask_menu);
	if (!mask_menu) mask_menu = &menu;
	mask_menu->Append(MaskFromTransparency, _("Layer Mask from Transparency"))->Enable(
		active && stack->selection.size() == 1 && CanMakeMask(*active));

	auto select = new EditorMenu;
	bool selectable = false;
	auto choice = [&](int id, wxString const& label) {
		auto indices = stack ? stack->Select(id) : std::vector<int>{};
		bool enabled = !indices.empty() && indices != stack->selection;
		select->Append(id, label)->Enable(enabled);
		selectable |= enabled;
	};
	choice(SelectSiblings, _("Select All Layers at This Level"));
	choice(SelectVisible, _("Select Visible Layers at This Level"));
	choice(SelectClippingSet, _("Select Clipping Group"));
	choice(SelectActive, _("Select Active Layer Only"));
	select->AppendSeparator();
	choice(SelectParent, _("Select Parent Group"));
	choice(SelectChildren, _("Select Group Contents"));
	bool group_clipped = stack && stack->CanGroupClippingSet();
	select->Append(GroupClippingSet, _("Group with Clipping Masks"))->Enable(group_clipped);
	select->AppendSeparator();
	bool expand = false, collapse = false;
	if (stack) {
		for (auto const& layer : doc->layers) {
			if (!layer.is_group) continue;
			if (layer.group_expanded) collapse = true;
			else expand = true;
		}
	}
	select->Append(ExpandGroups, _("Expand All Groups"))->Enable(expand);
	select->Append(CollapseGroups, _("Collapse All Groups"))->Enable(collapse);
	menu.AppendSubMenu(select, _("Layer Selection and Groups"))->Enable(selectable || expand || collapse || group_clipped);

	auto visibility = new EditorMenu;
	bool can_show = false;
	auto show = [&](int id, wxString const& label) {
		bool enabled = stack && stack->CanShow(id);
		visibility->Append(id, label)->Enable(enabled);
		can_show |= enabled;
	};
	show(ShowSelected, _("Show Selected Layers"));
	show(HideSelected, _("Hide Selected Layers"));
	show(IsolateSelected, _("Show Only Selected Layers"));
	visibility->AppendSeparator();
	show(ShowSiblings, _("Show All Layers at This Level"));
	show(HideSiblings, _("Hide All Layers at This Level"));
	show(IsolateSiblings, _("Show Only Selected Layers at This Level"));
	visibility->AppendSeparator();
	show(ShowAll, _("Show All Layers"));
	show(HideAll, _("Hide All Layers"));
	menu.AppendSubMenu(visibility, _("Layer Visibility"))->Enable(can_show);

	auto locks = new EditorMenu;
	bool can_lock = false;
	auto lock = [&](int id, wxString const& label) {
		auto *item = id <= LockSelected ? locks->AppendCheckItem(id, label) : locks->Append(id, label);
		if (!stack) { item->Enable(false); return; }
		Locks state(*stack, id);
		if (state.field) item->Check(state.enabled && state.checked);
		item->Enable(state.enabled);
		can_lock |= state.enabled;
	};
	lock(LockTransparency, _("Lock Transparent Pixels"));
	lock(LockPixels, _("Lock Image Pixels"));
	lock(LockPosition, _("Lock Position"));
	lock(LockSelected, _("Lock All"));
	locks->AppendSeparator();
	lock(UnlockSelected, _("Unlock Selected Layers"));
	lock(UnlockAll, _("Unlock All Layers"));
	menu.AppendSubMenu(locks, _("Lock Layers"))->Enable(can_lock);

	auto cleanup = new EditorMenu;
	bool can_delete = false;
	auto remove = [&](int id, wxString const& label) {
		bool enabled = stack && !Deletion(*stack, id, false).empty();
		cleanup->Append(id, label + "...")->Enable(enabled);
		can_delete |= enabled;
	};
	remove(DeleteSelected, _("Delete Selected Layers"));
	remove(DeleteHidden, _("Delete Hidden Layers"));
	remove(DeleteEmpty, _("Delete Empty Layers"));
	menu.AppendSubMenu(cleanup, _("Delete Layers"))->Enable(can_delete);
}

bool HandleLayerUtility(int id, wxWindow *parent, Document& doc, std::vector<int>& selected) {
	if (id == ID_LAYER_DELETE && doc.ActiveLayer() && (selected.size() > 1 || doc.ActiveLayer()->is_group)) {
		DeleteLayers(parent, doc, Stack(doc, selected), DeleteSelected, selected);
		return true;
	}
	if (id < SelectSiblings || id > MaskFromTransparency || !doc.ActiveLayer()) return false;
	Stack stack(doc, selected);
	if (id <= SelectChildren) {
		auto indices = stack.Select(id);
		return indices != stack.selection && SetSelection(doc, selected, indices);
	}
	if (id == GroupClippingSet) {
		if (!stack.CanGroupClippingSet()) return false;
		std::vector<int> members;
		for (int i : stack.Select(SelectClippingSet)) members.push_back(doc.layers[i].id);
		int number = 1 + int(std::count_if(doc.layers.begin(), doc.layers.end(), [](auto const& l) { return l.is_group; }));
		if (doc.AddGroup(wxString::Format(_("Group %d"), number).utf8_string(), members) < 0) return false;
		selected.clear();
		return true;
	}
	if (id == ExpandGroups || id == CollapseGroups) return SetExpanded(doc, selected, stack, id == ExpandGroups);
	if (id <= HideAll) {
		if (!stack.CanShow(id)) return false;
		for (int i = 0; i < int(doc.layers.size()); ++i) doc.layers[i].visible = stack.Visible(id, i);
		doc.PushHistory(wxTRANSLATE("Layer Visibility"));
		return true;
	}
	if (id <= UnlockAll) return Locks(stack, id).Apply(doc, stack, id);
	if (id <= DeleteEmpty) return DeleteLayers(parent, doc, stack, id, selected);
	if (stack.selection.size() != 1 || !CanMakeMask(*doc.ActiveLayer())) return false;
	MakeMask(doc);
	return true;
}

} // namespace image_editor::ui
