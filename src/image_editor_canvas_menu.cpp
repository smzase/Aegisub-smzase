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

#include "image_editor_canvas.h"
#include "image_editor_adjustments.h"
#include "image_editor_commands.h"
#include "image_editor_controls.h"
#include "image_editor_more_filters.h"
#include "image_editor_layer_commands.h"
#include "image_editor_paths.h"
#include "image_editor_pen.h"
#include "image_editor_selection.h"
#include "image_editor_type.h"

#include <algorithm>
#include <cmath>
#include <unordered_set>
#include <wx/clipbrd.h>
#include <wx/dataobj.h>
#include <wx/msgdlg.h>

namespace image_editor::ui {
namespace {

// Local choices stay below the editor's shared command IDs. Only a command
// picked from the completed popup is dispatched, never an update UI event.
enum CanvasChoice {
	AutoSelect = 1, TransformControls, SamplePoint, Sample3, Sample5, CurrentLayer, AllLayers,
	SampleForeground, SampleBackground, CopyHex, CopyHtml, CopyRgb, CreateType,
	SetForeground, SetBackground, SwapColors, ToggleFill, ToggleStroke, StrokeWidth, CornerRadius, PolygonSides,
	Tolerance, Opacity, Antialias, Contiguous, FillAllLayers, PickLayer = 100
};

bool HasPixel(Layer const& layer, int x, int y) {
	if (layer.is_reference || layer.IsAdjustment() || layer.IsEmpty() || !layer.opacity || !layer.fill_opacity) return false;
	x -= layer.x;
	y -= layer.y;
	if (x < 0 || y < 0 || x >= layer.width || y >= layer.height) return false;
	size_t i = static_cast<size_t>(y) * layer.width + x;
	int mask = layer.has_mask && layer.mask_enabled ? layer.mask[i] : 255;
	return layer.rgba[i * 4 + 3] * mask > 10 * 255;
}

// Track a clipping chain's base and propagate each hit to its enclosing
// folders in the same bottom-to-top pass. List the results front to back.
std::vector<int> LayersAt(Document const& doc, int x, int y) {
	std::vector<int> hits;
	if (x < 0 || y < 0 || x >= doc.width || y >= doc.height) return hits;
	std::unordered_set<int> groups;
	bool base_visible = false;
	for (int i = 0; i < static_cast<int>(doc.layers.size()); ++i) {
		auto const& layer = doc.layers[i];
		bool hit = layer.is_group ? groups.contains(layer.id) : HasPixel(layer, x, y) && doc.IsLayerVisibleInHierarchy(i);
		if (!layer.clipped) base_visible = hit;
		if (!hit || !base_visible) continue;
		hits.push_back(i);
		if (layer.parent_group_id) groups.insert(layer.parent_group_id);
	}
	std::reverse(hits.begin(), hits.end());
	return hits;
}

void AppendMoveMenu(EditorMenu& menu, Document const& doc, ToolOptionsState const& opts,
	std::vector<int> const& hits, std::vector<int> const& selected) {
	int id = PickLayer;
	for (int i : hits) {
		auto const& layer = doc.layers[i];
		auto name = wxString::FromUTF8(layer.name);
		name.Replace("&", "&&");
		name.Replace("\t", " ");
		name.Replace("\n", " ");
		name.Replace("\r", " ");
		if (name.empty()) name = wxString::Format(_("Layer %d"), layer.id);
		menu.AppendCheckItem(id++, layer.is_group ? wxString::Format(_("Group: %s"), name) : name)->Check(
			i == doc.active_layer || std::find(selected.begin(), selected.end(), layer.id) != selected.end());
	}
	if (!hits.empty()) menu.AppendSeparator();
	menu.AppendCheckItem(AutoSelect, _("Auto-Select"))->Check(opts.auto_select_layer);
	menu.AppendCheckItem(TransformControls, _("Show Transform Controls"))->Check(opts.show_transform_controls);
	menu.AppendSeparator();
	menu.Append(ID_LAYER_NEW_DIALOG, _("New Layer..."));
	auto const *layer = doc.ActiveLayer();
	if (!layer || layer->is_reference) return;
	menu.Append(ID_LAYER_DUP, selected.size() > 1 ? _("Duplicate Layers") : _("Duplicate Layer"));
	menu.Append(ID_LAYER_RENAME, _("Rename Layer..."));
	if (layer->is_group) menu.Append(ID_LAYER_UNGROUP, _("Ungroup Layers"))->Enable(doc.layers.size() > 1);
	else {
		menu.Append(ID_LAYER_GROUP, _("Group Layers"));
		if (layer->IsParametric()) menu.Append(ID_EDIT_ADJUSTMENT_LAYER, _("Edit Contents..."))->Enable(!layer->lock_all);
		if (layer->text_meta.active)
			menu.Append(EditTypeCommand, _("Edit Text..."))->Enable(!layer->IsLockedForPaint() && !layer->lock_transparent && !doc.editing_mask);
		if (doc.CanToggleClippingMask(doc.active_layer))
			menu.Append(ID_TOGGLE_CLIPPING_MASK, layer->clipped ? _("Release Clipping Mask") : _("Create Clipping Mask"));
		if (!layer->IsAdjustment()) menu.Append(ID_LAYER_STYLE, _("Blending Options..."))->Enable(!layer->lock_all);
		menu.Append(ID_LAYER_DELETE, selected.size() > 1 ? _("Delete Selected Layers") : _("Delete Layer"))
			->Enable(doc.layers.size() > 1 && !layer->lock_all);
	}
	menu.AppendSeparator();
	int index = doc.active_layer;
	int first = doc.LayerRangeStart(index);
	bool transform = doc.IsLayerVisibleInHierarchy(index) && !layer->lock_all && !layer->lock_pixels && !layer->lock_position;
	if (layer->is_group) transform = transform && !doc.selection.active && first < index;
	else transform = transform && !layer->IsLockedForMove(doc.editing_mask) &&
		(!doc.selection.active || !layer->IsLockedForErase(doc.editing_mask));
	menu.Append(ID_EDIT_FREE_TRANSFORM, _("Free Transform") + "\tCtrl+T")->Enable(transform);
	if (selected.size() > 1) AppendMergeCommand(menu, &doc, selected);
	AppendArrangeCommands(menu, &doc, selected);
}

void AppendEyedropperMenu(EditorMenu& menu, ToolOptionsState const& opts, bool sampled) {
	menu.AppendRadioItem(SamplePoint, _("Point Sample"));
	menu.AppendRadioItem(Sample3, _("3 by 3 Average"));
	menu.AppendRadioItem(Sample5, _("5 by 5 Average"));
	menu.Check(SamplePoint + std::clamp(opts.eyedropper_radius, 0, 2), true);
	menu.AppendSeparator();
	menu.AppendRadioItem(CurrentLayer, _("Current Layer"));
	menu.AppendRadioItem(AllLayers, _("All Layers"));
	menu.Check(opts.eyedropper_all_layers ? AllLayers : CurrentLayer, true);
	menu.AppendSeparator();
	menu.Append(SampleForeground, _("Set Foreground Color"))->Enable(sampled);
	menu.Append(SampleBackground, _("Set Background Color"))->Enable(sampled);
	menu.AppendSeparator();
	menu.Append(CopyHex, _("Copy Color's Hex Code"))->Enable(sampled);
	menu.Append(CopyHtml, _("Copy Color as HTML"))->Enable(sampled);
	menu.Append(CopyRgb, _("Copy Color as RGB"))->Enable(sampled);
}

bool CopyColor(int id, RGBA color) {
	auto text = wxString::Format("%02X%02X%02X", color.r, color.g, color.b);
	if (id == CopyHtml) text = "#" + text;
	if (id == CopyRgb) text = wxString::Format("rgb(%d, %d, %d)", color.r, color.g, color.b);
	if (!wxTheClipboard) return false;
	wxClipboardLocker clipboard;
	if (!clipboard) return false;
	return wxTheClipboard->SetData(new wxTextDataObject(text));
}

void AppendPaintMenu(EditorMenu& menu, ToolOptionsState const& opts, bool editable) {
	bool shape = opts.active_tool >= ToolId::ShapeRect && opts.active_tool <= ToolId::ShapeLine;
	bool bucket = opts.active_tool == ToolId::PaintBucket;
	if (shape || bucket) {
		menu.Append(SetForeground, _("Foreground Color..."));
		menu.Append(SetBackground, _("Background Color..."));
		menu.Append(SwapColors, _("Swap Foreground and Background Colors") + "\tX");
		menu.AppendSeparator();
	}
	if (shape) {
		if (opts.active_tool != ToolId::ShapeLine) menu.AppendCheckItem(ToggleFill, _("Fill (FG)"))->Check(opts.shape_fill);
		menu.AppendCheckItem(ToggleStroke, _("Stroke (BG)"))->Check(opts.shape_stroke);
		menu.Append(StrokeWidth, _("Stroke Width..."));
		if (opts.active_tool == ToolId::ShapeRoundedRect) menu.Append(CornerRadius, _("Corner Radius..."));
		if (opts.active_tool == ToolId::ShapePolygon) menu.Append(PolygonSides, _("Number of Sides..."));
	}
	else {
		menu.Append(Tolerance, _("Tolerance..."));
		menu.Append(Opacity, _("Opacity..."));
		menu.AppendCheckItem(Antialias, _("Anti-alias"))->Check(opts.fill_antialias);
		menu.AppendCheckItem(Contiguous, _("Contiguous"))->Check(opts.fill_contiguous);
		if (bucket) menu.AppendCheckItem(FillAllLayers, _("All Layers"))->Check(opts.fill_all_layers);
	}
	menu.AppendSeparator();
	menu.Append(ID_LAYER_NEW_DIALOG, _("New Layer..."));
	menu.Append(ID_EDIT_FILL, _("Fill..."))->Enable(editable);
	menu.Append(StrokeSelectionCommand, _("Stroke..."))->Enable(editable);
}

} // namespace

void PsCanvasPanel::PickMoveLayer(wxMouseEvent const& ev) {
	move_toggle_index_ = -1;
	if (opts_->auto_select_layer == ev.CmdDown() || !cb_.on_select_layer) return;
	auto hits = LayersAt(*doc_, int(std::floor(mouse_doc_.x)), int(std::floor(mouse_doc_.y)));
	if (hits.empty()) return;
	int index = hits.front();
	if (!opts_->auto_select_group) {
		auto hit = std::find_if(hits.begin(), hits.end(), [this](int i) { return !doc_->layers[i].is_group; });
		if (hit == hits.end()) return;
		index = *hit;
	}
	// Clicking a child of a selected folder starts a drag of that folder.
	// Defer Shift-deselect until mouse up so Shift-drag can still constrain movement.
	if (doc_->ActiveLayer()) {
		for (int i : hits) {
			auto const& layer = doc_->layers[i];
			if (i != index && (!layer.is_group || i < index || doc_->LayerRangeStart(i) > index)) continue;
			if (i != doc_->active_layer && std::find(selected_layer_ids_.begin(), selected_layer_ids_.end(), layer.id) == selected_layer_ids_.end()) continue;
			if (ev.ShiftDown() && selected_layer_ids_.size() > 1) move_toggle_index_ = i;
			return;
		}
	}
	cb_.on_select_layer(index, ev.ShiftDown());
	Refresh(false);
}

void PsCanvasPanel::ShowToolContextMenu(wxPoint position) {
	if (!doc_ || !opts_ || HasCapture()) return;
	auto tool = opts_->active_tool;
	if (tool == ToolId::Crop) { ShowCropMenu(position); return; }
	if (tool == ToolId::Gradient) { ShowGradientMenu(position); return; }
	if (tool == ToolId::Frame) { ShowFrameMenu(position); return; }
	auto at = ScreenToDoc(position);
	auto sync_document = [this] {
		RebuildComposite();
		RebuildSelectionOutline();
		if (cb_.on_document_changed) cb_.on_document_changed();
	};
	if (tool == ToolId::Pen || tool == ToolId::PathSelect || IsPenSubtool(tool)) {
		if (ShowPathCanvasMenu(this, position, *doc_, *opts_, at, zoom_, [this] { RebuildComposite(); })) {
			pen_ = {};
			sync_document();
		}
		return;
	}

	auto *document = doc_;
	auto const *layer = doc_->ActiveLayer();
	int x = static_cast<int>(std::floor(at.x)), y = static_cast<int>(std::floor(at.y));
	bool inside = x >= 0 && y >= 0 && x < doc_->width && y < doc_->height;
	EditorMenu menu;
	std::vector<int> hits;
	RGBA color{0, 0, 0, 0};
	switch (tool) {
	case ToolId::Move:
		hits = LayersAt(*doc_, x, y);
		AppendMoveMenu(menu, *doc_, *opts_, hits, selected_layer_ids_);
		break;
	case ToolId::Eyedropper:
		if (inside) color = doc_->SampleColor(x, y, opts_->eyedropper_radius, opts_->eyedropper_all_layers);
		AppendEyedropperMenu(menu, *opts_, color.a != 0);
		break;
	case ToolId::TypeHorizontal: case ToolId::TypeVertical:
		menu.Append(CreateType, _("New Type Layer Here..."))->Enable(inside);
		menu.AppendCheckItem(ID_TYPE_HORIZ, _("Horizontal Type Tool"))->Check(tool == ToolId::TypeHorizontal);
		menu.AppendCheckItem(ID_TYPE_VERT, _("Vertical Type Tool"))->Check(tool == ToolId::TypeVertical);
		AppendTypeCommands(menu, doc_);
		break;
	case ToolId::ShapeRect: case ToolId::ShapeRoundedRect: case ToolId::ShapeEllipse:
	case ToolId::ShapePolygon: case ToolId::ShapeLine: case ToolId::PaintBucket: case ToolId::MagicEraser: {
		bool editable = layer && !layer->IsEmpty() && !layer->IsLockedForPaint(doc_->editing_mask) &&
			(doc_->editing_mask ? layer->has_mask : !layer->text_meta.active);
		AppendPaintMenu(menu, *opts_, editable);
		break;
	}
	default:
		// Selection tools and Shift+right-click on all brush tools share the
		// same commands, including the active-selection and empty-selection cases.
		AppendSelectionContextMenu(menu, *doc_, CanRepeatFilter(*doc_), CanFade(*doc_));
		break;
	}

	int id = GetPopupMenuSelectionFromUser(menu, position);
	if (id == wxID_NONE || document != doc_ || HasCapture() || tool != opts_->active_tool) return;
	if (id >= PickLayer && id - PickLayer < static_cast<int>(hits.size())) {
		if (cb_.on_select_layer) cb_.on_select_layer(hits[id - PickLayer], false);
		Refresh(false);
		return;
	}
	auto number = [this](wxString const& label, int& value, int minimum, int maximum) {
		if (auto next = ShowPixelAmountDialog(this, ToolDisplayName(opts_->active_tool), label, value, minimum, maximum))
			value = *next;
	};
	switch (id) {
	case AutoSelect: opts_->auto_select_layer = !opts_->auto_select_layer; break;
	case TransformControls:
		opts_->show_transform_controls = !opts_->show_transform_controls;
		if (opts_->show_transform_controls) view_.extras = true;
		break;
	case SamplePoint: case Sample3: case Sample5:
		opts_->eyedropper_radius = id - SamplePoint;
		break;
	case AllLayers: case CurrentLayer: opts_->eyedropper_all_layers = id == AllLayers; break;
	case CopyHex: case CopyHtml: case CopyRgb:
		if (!CopyColor(id, color)) wxMessageBox(_("Could not copy the sampled color to the clipboard."),
			ToolDisplayName(tool), wxOK | wxICON_ERROR, this);
		return;
	case CreateType:
		if (PlaceType(this, *doc_, *opts_, at, {}, true)) {
			if (cb_.on_color_changed) cb_.on_color_changed();
			sync_document();
		}
		return;
	case SampleForeground: case SampleBackground:
		color.a = 255;
		if (id == SampleForeground) opts_->fg = color;
		else opts_->bg = color;
		if (cb_.on_color_changed) cb_.on_color_changed();
		return;
	case SetForeground: case SetBackground: case SwapColors:
		if (id == SwapColors) std::swap(opts_->fg, opts_->bg);
		else {
			auto& target = id == SetForeground ? opts_->fg : opts_->bg;
			auto title = id == SetForeground ? _("Color Picker (Foreground Color)") : _("Color Picker (Background Color)");
			auto chosen = ShowPsColorPicker(this, title, target);
			if (!chosen) return;
			target = *chosen;
		}
		if (cb_.on_color_changed) cb_.on_color_changed();
		break;
	case ToggleFill:
		opts_->shape_fill = !opts_->shape_fill;
		if (!opts_->shape_fill) opts_->shape_stroke = true;
		break;
	case ToggleStroke:
		opts_->shape_stroke = !opts_->shape_stroke;
		if (!opts_->shape_stroke) opts_->shape_fill = true;
		break;
	case StrokeWidth: number(_("Stroke:"), opts_->shape_stroke_width, 1, 60); break;
	case CornerRadius: number(_("Radius:"), opts_->shape_corner_radius, 0, 200); break;
	case PolygonSides: number(_("Sides:"), opts_->shape_polygon_sides, 3, 24); break;
	case Tolerance: number(_("Tolerance:"), opts_->fill_tolerance, 0, 255); break;
	case Opacity: number(_("Opacity:"), opts_->fill_opacity, 1, 100); break;
	case Antialias: opts_->fill_antialias = !opts_->fill_antialias; break;
	case Contiguous: opts_->fill_contiguous = !opts_->fill_contiguous; break;
	case FillAllLayers: opts_->fill_all_layers = !opts_->fill_all_layers; break;
	default:
		if (cb_.on_command) cb_.on_command(id);
		return;
	}
	if (cb_.on_options_changed) cb_.on_options_changed();
	Refresh(false);
}

} // namespace image_editor::ui
