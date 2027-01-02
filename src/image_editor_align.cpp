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

#include "image_editor_align.h"

#include "image_editor_controls.h"
#include "image_editor_transform_target.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <unordered_set>
#include <utility>

namespace image_editor::ui {
namespace {

enum class Reference { Auto, Layers, Selection, Canvas };
enum class Operation { Start, Middle, End, Both, DistributeStart, DistributeMiddle, DistributeEnd, Spacing };

struct Item {
	RectI bounds;
	int first, last; // Inclusive layer span, including nested group members.
	bool fixed = false;
	int dx = 0, dy = 0;
};

void Extend(RectI& box, RectI part) {
	if (part.Empty()) return;
	if (box.Empty()) { box = part; return; }
	int left = std::min(box.x, part.x);
	int top = std::min(box.y, part.y);
	box = {left, top, std::max(box.Right(), part.Right()) - left, std::max(box.Bottom(), part.Bottom()) - top};
}

RectI Content(Layer const& layer) {
	if (!layer.has_mask || !layer.mask_enabled) return TransformContentBounds(layer);
	int left = layer.width, top = layer.height, right = 0, bottom = 0;
	for (int y = 0; y < layer.height; ++y) {
		auto visible = [&](int x) {
			size_t p = size_t(y) * layer.width + x;
			return layer.mask[p] * layer.rgba[4*p + 3] >= 128;
		};
		int start = 0, end = layer.width;
		while (start < end && !visible(start)) ++start;
		if (start == end) continue;
		while (end > right && !visible(end - 1)) --end;
		left = std::min(left, start);
		right = std::max(right, end);
		top = std::min(top, y);
		bottom = y + 1;
	}
	if (right <= left) return {};
	return {layer.x + left, layer.y + top, right - left, bottom - top};
}

std::vector<Item> Collect(Document const& doc, std::vector<int> const& selected) {
	std::unordered_set<int> ids(selected.begin(), selected.end());
	if (ids.empty() && doc.ActiveLayer()) ids.insert(doc.ActiveLayer()->id);
	std::vector<Item> items;
	// A folder follows its members in stacking order. Visit it first and skip
	// its entire span so overlapping selections can never move a child twice.
	for (int i = int(doc.layers.size()) - 1; i >= 0; --i) {
		auto const& root = doc.layers[i];
		if (!ids.count(root.id) || root.is_reference) continue;
		Item item{{}, doc.LayerRangeStart(i), i};
		for (int j = item.first; j <= item.last; ++j) {
			auto const& layer = doc.layers[j];
			if (layer.lock_all || layer.lock_position || layer.is_reference) item.fixed = true;
			if (layer.is_group || layer.is_reference || layer.IsEmpty()) continue;
			if (layer.IsAdjustment()) {
				// Global adjustments have no location. A local mask is fixed
				// in document space, so its folder must stay together.
				if (layer.has_mask && layer.mask_enabled && std::any_of(layer.mask.begin(), layer.mask.end(),
					[](uint8_t value) { return value != 255; })) item.fixed = true;
				continue;
			}
			if (layer.IsLockedForMove()) item.fixed = true;
			// Hidden siblings and clipped colour layers follow the group, but
			// only its visible bases determine the edges being aligned.
			if (root.is_group && (layer.clipped || !doc.IsLayerVisibleInHierarchy(j))) continue;
			Extend(item.bounds, Content(layer));
		}
		if (!item.bounds.Empty()) items.push_back(item);
		i = item.first;
	}
	return items;
}

Reference Resolve(Reference requested, Document const& doc, size_t count) {
	if (requested != Reference::Auto) return requested;
	if (doc.selection.active) return Reference::Selection;
	return count > 1 ? Reference::Layers : Reference::Canvas;
}

int Minimum(Reference target, bool distribute) {
	return (target == Reference::Layers ? 2 : 1) + int(distribute);
}

void Align(std::vector<Item>& items, RectI area, bool vertical, Operation mode) {
	for (auto& item : items) {
		auto delta = [mode](int start, int extent, int position, int size) {
			int room = extent - size;
			if (mode == Operation::Start) return start - position;
			if (mode == Operation::End) return start - position + room;
			return start - position + room / 2;
		};
		auto box = item.bounds;
		if (!vertical || mode == Operation::Both) item.dx = delta(area.x, area.w, box.x, box.w);
		if (vertical || mode == Operation::Both) item.dy = delta(area.y, area.h, box.y, box.h);
	}
}

void Distribute(std::vector<Item>& items, RectI area, bool vertical, Operation mode, bool within_layers) {
	auto start = [vertical](RectI b) { return vertical ? b.y : b.x; };
	auto size = [vertical](RectI b) { return vertical ? b.h : b.w; };
	double fraction = 0;
	if (mode == Operation::DistributeMiddle) fraction = .5;
	if (mode == Operation::DistributeEnd) fraction = 1;
	auto key = [&](Item const& item) { return start(item.bounds) + fraction * size(item.bounds); };
	std::stable_sort(items.begin(), items.end(), [&](auto const& a, auto const& b) { return key(a) < key(b); });

	// Locked items divide the row into independent spans. Outer items are
	// fixed for layer-relative distribution and flush to the reference edges
	// for marquee or canvas distribution.
	bool gaps = mode == Operation::Spacing;
	size_t first = 0;
	while (first + 1 < items.size()) {
		size_t last = first + 1;
		while (last + 1 < items.size() && !items[last].fixed) ++last;
		double low = key(items[first]), high = key(items[last]);
		if (!within_layers && !items[first].fixed)
			low = start(area) + fraction * size(items[first].bounds);
		if (!within_layers && !items[last].fixed)
			high = start(area) + size(area) - (1 - fraction) * size(items[last].bounds);
		double available = high - low;
		if (gaps) {
			for (size_t i = first; i < last; ++i) available -= size(items[i].bounds);
		}
		double step = available / double(last - first);
		// Round absolute destinations to keep fractional errors from accumulating.
		for (size_t i = first; i <= last; ++i) {
			auto& item = items[i];
			int position = int(std::lround(low + (i - first) * step - fraction * size(item.bounds)));
			(vertical ? item.dy : item.dx) = position - start(item.bounds);
			if (gaps) low += size(item.bounds);
		}
		first = last;
	}
}

bool Arrange(Document& doc, std::vector<int> const& ids, Reference requested, bool vertical, Operation mode) {
	auto items = Collect(doc, ids);
	auto target = Resolve(requested, doc, ids.size());
	bool distribute = mode >= Operation::DistributeStart;
	if (int(items.size()) < Minimum(target, distribute)) return false;
	RectI area;
	if (target == Reference::Selection) area = doc.selection.Bounds();
	else if (target == Reference::Canvas) area = {0, 0, doc.width, doc.height};
	else {
		// Position-locked layers can act as alignment references without
		// changing their position or moving only part of a group.
		if (!distribute) {
			for (auto const& item : items) if (item.fixed) Extend(area, item.bounds);
		}
		if (area.Empty()) {
			for (auto const& item : items) Extend(area, item.bounds);
		}
	}
	if (area.Empty()) return false;
	if (distribute) Distribute(items, area, vertical, mode, target == Reference::Layers);
	else Align(items, area, vertical, mode);

	// Validate every destination before modifying a nested stack.
	for (auto const& item : items) {
		if (item.fixed) continue;
		for (int j = item.first; j <= item.last; ++j) {
			auto const& layer = doc.layers[j];
			if (std::abs(layer.x + item.dx) > 1000000 || std::abs(layer.y + item.dy) > 1000000) return false;
		}
	}
	bool changed = false;
	for (auto const& item : items) {
		if (item.fixed || (!item.dx && !item.dy)) continue;
		for (int j = item.first; j <= item.last; ++j) {
			auto& layer = doc.layers[j];
			if (layer.IsLockedForMove() || layer.IsEmpty()) continue;
			layer.x += item.dx;
			layer.y += item.dy;
			changed = true;
		}
	}
	if (changed) doc.PushHistory(distribute ? wxTRANSLATE("Distribute Layers") : wxTRANSLATE("Align Layers"));
	return changed;
}

struct AlignmentTools {
	std::function<Document *()> doc;
	std::function<std::vector<int>()> selected_ids;
	std::function<void()> refresh;
	Reference reference = Reference::Auto;

	void Apply(bool vertical, Operation mode) const {
		auto *current = doc();
		if (current && Arrange(*current, selected_ids(), reference, vertical, mode)) refresh();
	}

	void More(wxWindow *button) {
		auto *current = doc();
		if (!current) return;
		auto ids = selected_ids();
		int count = ids.empty() ? 1 : int(ids.size());
		auto target = Resolve(reference, *current, ids.size());
		bool ready = target != Reference::Selection || current->selection.active;
		EditorMenu menu;
		enum { Auto = 1, Layers, Selection, Canvas, Center, FirstDistribution };
		auto choice = [&](int id, wxString const& text) {
			auto *entry = menu.AppendCheckItem(id, text);
			entry->Check(int(reference) == id - Auto);
			return entry;
		};
		choice(Auto, _("Automatic Alignment Reference"));
		choice(Layers, _("Align To Selected Layers"));
		choice(Selection, _("Align To Selection"))->Enable(current->selection.active);
		choice(Canvas, _("Align To Canvas"));
		menu.AppendSeparator();
		menu.Append(Center, _("Center on Both Axes"))->Enable(ready && count >= Minimum(target, false));
		std::array<wxString, 6> names = {
			_("Distribute Left Edges"), _("Distribute Horizontal Centers"), _("Distribute Right Edges"),
			_("Distribute Top Edges"), _("Distribute Vertical Centers"), _("Distribute Bottom Edges")
		};
		for (int i = 0; i < 6; ++i) {
			if (i % 3 == 0) menu.AppendSeparator();
			menu.Append(FirstDistribution + i, names[i])->Enable(ready && count >= Minimum(target, true));
		}
		int id = button->GetPopupMenuSelectionFromUser(menu, 0, button->GetSize().y);
		if (id >= Auto && id <= Canvas) reference = static_cast<Reference>(id - Auto);
		else if (id == Center) Apply(false, Operation::Both);
		else if (id >= FirstDistribution && id < FirstDistribution + 6) {
			int index = id - FirstDistribution;
			Apply(index >= 3, static_cast<Operation>(int(Operation::DistributeStart) + index % 3));
		}
	}
};

} // namespace

void AddAlignmentTools(wxWindow *bar, wxBoxSizer *sizer, std::function<Document *()> doc,
	std::function<std::vector<int>()> selected_ids, std::function<void()> refresh) {
	auto tools = std::make_shared<AlignmentTools>(AlignmentTools{std::move(doc), std::move(selected_ids), std::move(refresh)});
	auto divider = [&] {
		auto *line = new wxPanel(bar, wxID_ANY, wxDefaultPosition, bar->FromDIP(wxSize(1, 17)));
		line->SetBackgroundColour(kDocTabBarBg);
		sizer->Add(line, 0, wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, bar->FromDIP(4));
	};
	auto icon = [&](char const *path, wxString const& label) {
		std::string svg = std::string("<path fill=\"#dedede\" d=\"") + path + "\"/>";
		auto *button = IconButton(bar, MakeSvgIcon(svg.c_str(), bar->FromDIP(16)), label, wxSize(21, 21));
		sizer->Add(button, 0, wxALIGN_CENTER_VERTICAL);
		return button;
	};
	std::vector<EditorButton *> buttons;
	auto action = [&](char const *path, wxString const& label, bool vertical, Operation mode) {
		auto *button = icon(path, label);
		buttons.push_back(button);
		button->Bind(wxEVT_BUTTON, [tools, vertical, mode](wxCommandEvent&) { tools->Apply(vertical, mode); });
	};
	divider();
	action("M2 2h2v20H2zM6 5h15v5H6zM6 14h10v5H6z", _("Align Left Edges"), false, Operation::Start);
	action("M11 2h2v20h-2zM3 5h18v5H3zM6 14h12v5H6z", _("Align Horizontal Centers"), false, Operation::Middle);
	action("M20 2h2v20h-2zM3 5h15v5H3zM8 14h10v5H8z", _("Align Right Edges"), false, Operation::End);
	divider();
	action("M2 2h20v2H2zM5 6h5v15H5zM14 6h5v10h-5z", _("Align Top Edges"), true, Operation::Start);
	action("M2 11h20v2H2zM5 3h5v18H5zM14 6h5v12h-5z", _("Align Vertical Centers"), true, Operation::Middle);
	action("M2 20h20v2H2zM5 3h5v15H5zM14 8h5v10h-5z", _("Align Bottom Edges"), true, Operation::End);
	divider();
	action("M2 3h2v18H2zM20 3h2v18h-2zM9 6h6v12H9zM4 11h5v2H4zM15 11h5v2h-5z",
		_("Distribute Horizontal Spacing"), false, Operation::Spacing);
	action("M3 2h18v2H3zM3 20h18v2H3zM6 9h12v6H6zM11 4h2v5h-2zM11 15h2v5h-2z",
		_("Distribute Vertical Spacing"), true, Operation::Spacing);
	auto *more = icon("M2 10h4v4H2zM10 10h4v4h-4zM18 10h4v4h-4z", _("Alignment and Distribution Options"));
	more->Bind(wxEVT_BUTTON, [tools, more](wxCommandEvent&) { tools->More(more); });
	// One inexpensive state update for the entire strip. Only a click needs
	// exact pixel bounds, which may span a large stack.
	more->Bind(wxEVT_UPDATE_UI, [tools, buttons](wxUpdateUIEvent& e) {
		auto *current = tools->doc();
		auto *active = current ? current->ActiveLayer() : nullptr;
		e.Enable(active != nullptr);
		int count = active ? std::max(1, int(tools->selected_ids().size())) : 0;
		auto target = current ? Resolve(tools->reference, *current, count) : Reference::Auto;
		bool ready = active && !active->is_reference && (target != Reference::Selection || current->selection.active);
		if (ready && count == 1 && !active->is_group && active->IsLockedForMove()) ready = false;
		for (size_t i = 0; i < buttons.size(); ++i) {
			bool enabled = ready && count >= Minimum(target, i >= 6);
			if (buttons[i]->IsEnabled() != enabled) buttons[i]->Enable(enabled);
		}
	});
}

} // namespace image_editor::ui
