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

#include "image_editor_frame.h"

#include "image_editor_canvas.h"
#include "image_editor_commands.h"
#include "image_editor_controls.h"
#include "image_editor_dialogs.h"

#include <algorithm>
#include <boost/scope_exit.hpp>
#include <cmath>
#include <numbers>
#include <utility>

#include <wx/msgdlg.h>
#include <wx/weakref.h>

namespace image_editor::ui {
namespace {

enum FrameAction {
	RectangleTool = 1, EllipseTool, FromSelection, ConvertLayer, DrawFrame,
	MoveFrame, ResizeFrame, PanImage, FitImage, FillFrame, CenterImage, ActualSize,
	FlipImageX, FlipImageY, ClearImage
};

// Handles 0 through 7 have the same orientation as HitTestRectHandles.
constexpr int move_handle = 8, draw_handle = 9, pan_handle = 10;

RectI Box(Layer const& layer) {
	return {layer.x, layer.y, layer.width, layer.height};
}

bool Same(RectI a, RectI b) {
	return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h;
}

bool Editable(Layer const *layer) {
	return layer && !layer->IsEmpty() && !layer->IsLockedForErase(false) && !layer->IsLockedForMove() &&
		!layer->text_meta.active && (!layer->has_mask || layer->mask_enabled);
}

bool CanConvert(Layer const *layer) {
	return Editable(layer) && !layer->frame && layer->width <= 32768 && layer->height <= 32768;
}

bool IsFrame(Layer const *layer) {
	return layer && layer->frame && layer->has_mask && layer->mask_enabled;
}

bool HasPixelsIn(Layer const& layer, RectI box) {
	int left = std::max(0, box.x - layer.x);
	int top = std::max(0, box.y - layer.y);
	int right = std::min(layer.width, box.Right() - layer.x);
	int bottom = std::min(layer.height, box.Bottom() - layer.y);
	for (int y = top; y < bottom; ++y) {
		for (int x = left; x < right; ++x) {
			if (layer.rgba[(size_t(y) * layer.width + x) * 4 + 3]) return true;
		}
	}
	return false;
}

void CenterInFrame(RectI& image, RectI box) {
	image.x = (box.w - image.w) / 2;
	image.y = (box.h - image.h) / 2;
}

RectI FitToFrame(FrameContent const& content, RectI box, bool fill) {
	if (!content.source) return {};
	double angle = content.rotation * std::numbers::pi / 18000;
	double c = std::abs(std::cos(angle)), s = std::abs(std::sin(angle));
	double sx = fill ? (box.w * c + box.h * s) / content.source_width :
		box.w / (content.source_width * c + content.source_height * s);
	double sy = fill ? (box.h * c + box.w * s) / content.source_height :
		box.h / (content.source_height * c + content.source_width * s);
	double scale = fill ? std::max(sx, sy) : std::min(sx, sy);
	RectI image{0, 0, std::max(1, wxRound(content.source_width * scale)),
		std::max(1, wxRound(content.source_height * scale))};
	CenterInFrame(image, box);
	return image;
}

std::vector<uint8_t> ShapeMask(FrameShape shape, int width, int height) {
	if (shape == FrameShape::Rectangle) return std::vector<uint8_t>(size_t(width) * height, 255);
	SelectionMask ellipse;
	ellipse.Reset(width, height);
	ellipse.SetEllipse({0, 0, width, height}, SelectionOp::Replace);
	return std::move(ellipse.alpha);
}

std::vector<uint8_t> CropMask(std::vector<uint8_t> const& mask, int stride, RectI rect) {
	std::vector<uint8_t> result(size_t(rect.w) * rect.h);
	for (int y = 0; y < rect.h; ++y)
		std::copy_n(mask.data() + size_t(y + rect.y) * stride + rect.x, rect.w, result.data() + size_t(y) * rect.w);
	return result;
}

void SetFrame(Layer& layer, RectI box, FrameContent content, std::vector<uint8_t> pixels,
	std::vector<uint8_t> mask = {}) {
	if (!mask.empty()) layer.mask = std::move(mask);
	layer.has_mask = layer.mask_enabled = true;
	layer.x = box.x;
	layer.y = box.y;
	layer.width = box.w;
	layer.height = box.h;
	layer.frame = std::make_shared<FrameContent const>(std::move(content));
	layer.rgba = std::move(pixels);
}

// A normal layer mask only becomes a frame via explicit conversion. A drawn
// frame over an existing unmasked image keeps the original image in place.
bool CreateFrame(wxWindow *parent, Document& doc, FrameState const& state, int action) {
	auto *layer = doc.ActiveLayer();
	bool convert = action == ConvertLayer;
	bool use_layer = CanConvert(layer) && (convert ||
		(state.use_layer && !layer->has_mask && doc.IsLayerVisibleInHierarchy(doc.active_layer)));
	if (convert && !use_layer) return false;
	RectI box = state.box;
	FrameContent frame;
	frame.shape = state.shape;
	std::vector<uint8_t> mask;
	if (action == FromSelection) {
		box = doc.selection.Bounds();
		if (box.Empty()) return false;
		frame.shape = FrameShape::Selection;
		mask = CropMask(doc.selection.alpha, doc.width, box);
	}
	else if (convert) {
		if (layer->has_mask) {
			SelectionMask area;
			area.width = layer->width;
			area.height = layer->height;
			area.active = true;
			area.alpha = layer->mask;
			box = area.Bounds();
			if (box.Empty()) {
				wxMessageBox(_("The layer mask is completely black. Reveal part of the mask to create a frame."),
					ToolDisplayName(ToolId::Frame), wxOK | wxICON_INFORMATION, parent);
				return false;
			}
			mask = CropMask(area.alpha, layer->width, box);
			frame.shape = FrameShape::Selection;
			box.x += layer->x;
			box.y += layer->y;
		}
		else {
			box = TransformContentBounds(*layer);
			if (box.Empty()) box = Box(*layer);
		}
	}
	if (box.Empty()) return false;
	if (use_layer) {
		if (HasPixelsIn(*layer, convert ? Box(*layer) : box)) {
			frame.source = std::make_shared<std::vector<uint8_t> const>(layer->rgba);
			frame.source_width = layer->width;
			frame.source_height = layer->height;
			frame.image = {layer->x - box.x, layer->y - box.y, layer->width, layer->height};
		}
		else if (!convert) use_layer = false;
	}
	if (!use_layer && std::count_if(doc.layers.begin(), doc.layers.end(),
		[](Layer const& item) { return !item.is_reference; }) >= 4096) {
		wxMessageBox(_("The layer limit has been reached."), ToolDisplayName(ToolId::Frame), wxOK | wxICON_INFORMATION, parent);
		return false;
	}
	if (mask.empty()) mask = ShapeMask(frame.shape, box.w, box.h);
	auto pixels = RenderFrame(frame, frame.image, box.w, box.h);
	if (pixels.empty()) return false;
	if (!use_layer) {
		bool prior = std::exchange(doc.previewing_filter, true);
		BOOST_SCOPE_EXIT_ALL(&) { doc.previewing_filter = prior; };
		auto name = wxString::Format(_("Frame %d"), doc.next_layer_id);
		int index = doc.AddImageLayer(name.utf8_string(), box.w, box.h, std::move(pixels), box.x, box.y);
		layer = doc.ActiveLayer();
		if (index + 1 < int(doc.layers.size()) && doc.layers[index + 1].clipped) layer->clipped = true;
		pixels = std::move(layer->rgba);
	}
	SetFrame(*layer, box, std::move(frame), std::move(pixels), std::move(mask));
	if (action == FromSelection) doc.selection.Clear();
	return true;
}

} // namespace

bool PsCanvasPanel::CanFramePlace() const {
	if (!doc_ || !opts_ || opts_->active_tool != ToolId::Frame || xform_.active || IsQuickMask() || HasCapture()) return false;
	auto const *layer = doc_->ActiveLayer();
	return IsFrame(layer) && Editable(layer) && doc_->IsLayerVisibleInHierarchy(doc_->active_layer);
}

void PsCanvasPanel::FramePlace(std::vector<uint8_t> pixels, int width, int height) {
	if (!CanFramePlace() || width < 1 || height < 1 || width > 32768 || height > 32768 ||
		pixels.size() != size_t(width) * height * 4) return;
	auto& layer = *doc_->ActiveLayer();
	bool replace = bool(layer.frame->source);
	FrameContent frame;
	frame.shape = layer.frame->shape;
	frame.source_width = width;
	frame.source_height = height;
	frame.source = std::make_shared<std::vector<uint8_t> const>(std::move(pixels));
	frame.image = FitToFrame(frame, Box(layer), frame_.fill);
	auto result = RenderFrame(frame, frame.image, layer.width, layer.height);
	if (result.empty()) return;
	SetFrame(layer, Box(layer), std::move(frame), std::move(result));
	doc_->editing_mask = false;
	doc_->visible_alpha_channel.clear();
	doc_->alpha_overlay = false;
	doc_->PushHistory(replace ? "Replace Frame Contents" : "Place in Frame");
	RebuildComposite();
	if (cb_.on_document_changed) cb_.on_document_changed();
}

void PsCanvasPanel::FrameCommand(int command) {
	if (!doc_ || !opts_ || opts_->active_tool != ToolId::Frame || xform_.active || HasCapture()) return;
	if (command >= ID_FILE_NEW) {
		if (cb_.on_command) cb_.on_command(command);
		return;
	}
	if (command == RectangleTool || command == EllipseTool) {
		frame_.shape = command == RectangleTool ? FrameShape::Rectangle : FrameShape::Ellipse;
		return;
	}
	if (command == FitImage || command == FillFrame) frame_.fill = command == FillFrame;
	char const *history = nullptr;
	if (command == DrawFrame || command == FromSelection || command == ConvertLayer) {
		if (!CreateFrame(this, *doc_, frame_, command)) return;
		history = command == DrawFrame ? "New Frame" : command == FromSelection ? "Frame from Selection" : "Convert to Frame";
		if (command == FromSelection) RebuildSelectionOutline();
	}
	else {
		if (!CanFramePlace()) return;
		auto& layer = *doc_->ActiveLayer();
		auto frame = *layer.frame;
		auto box = Box(layer);
		auto& image = frame.image;
		if (command == MoveFrame) {
			if (Same(box, frame_.box)) return;
			layer.x = frame_.box.x;
			layer.y = frame_.box.y;
			history = "Move Frame";
		}
		else {
			if (!frame.source && command != ResizeFrame) return;
			std::vector<uint8_t> mask;
			switch (command) {
			case ResizeFrame:
				if (Same(box, frame_.box)) return;
				box = frame_.box;
				image = frame_.image;
				mask = frame.shape == FrameShape::Selection ?
					ResizeMask(layer.mask, layer.width, layer.height, box.w, box.h, ResampleMethod::Bicubic) :
					ShapeMask(frame.shape, box.w, box.h);
				history = "Resize Frame";
				break;
			case PanImage:
				image = frame_.image;
				history = "Move Frame Contents";
				break;
			case FitImage: case FillFrame:
				image = FitToFrame(frame, box, frame_.fill);
				history = frame_.fill ? "Fill Frame Proportionally" : "Fit Content Proportionally";
				break;
			case CenterImage:
				CenterInFrame(image, box);
				history = "Center Frame Contents";
				break;
			case ActualSize:
				image = {0, 0, frame.source_width, frame.source_height};
				CenterInFrame(image, box);
				history = "Actual Size";
				break;
			case FlipImageX:
				frame.flip_horizontal = !frame.flip_horizontal;
				history = "Flip Frame Contents Horizontal";
				break;
			case FlipImageY:
				frame.flip_vertical = !frame.flip_vertical;
				history = "Flip Frame Contents Vertical";
				break;
			case ClearImage:
				frame = {};
				frame.shape = layer.frame->shape;
				history = "Clear Frame Contents";
				break;
			default: return;
			}
			if (command == CenterImage || command == FitImage || command == FillFrame || command == ActualSize || command == ResizeFrame)
				frame.offset_x = frame.offset_y = 0;
			if (Same(box, Box(layer)) && Same(image, layer.frame->image) &&
				frame.offset_x == layer.frame->offset_x && frame.offset_y == layer.frame->offset_y &&
				frame.flip_horizontal == layer.frame->flip_horizontal && frame.flip_vertical == layer.frame->flip_vertical) return;
			auto result = RenderFrame(frame, image, box.w, box.h);
			if (result.empty()) return;
			SetFrame(layer, box, std::move(frame), std::move(result), std::move(mask));
		}
	}
	doc_->editing_mask = false;
	doc_->visible_alpha_channel.clear();
	doc_->alpha_overlay = false;
	doc_->PushHistory(history);
	RebuildComposite();
	if (cb_.on_document_changed) cb_.on_document_changed();
}

wxWindow *PsCanvasPanel::BuildFrameOptions(wxWindow *parent) {
	auto *panel = new wxPanel(parent);
	panel->SetBackgroundColour(kOptionsBarBg);
	panel->SetForegroundColour(kTextPrimary);
	panel->SetFont(EditorFont(parent, 11));
	auto *row = new wxBoxSizer(wxHORIZONTAL);
	auto divider = [&] {
		auto *line = new wxPanel(panel, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(1, 18)));
		line->SetBackgroundColour(kDocTabBarBg);
		row->Add(line, 0, wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, FromDIP(6));
	};
	auto add = [&](EditorButton *button, int action) {
		row->Add(button, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(2));
		button->Bind(wxEVT_BUTTON, [this, action](wxCommandEvent&) {
			SetFocus();
			FrameCommand(action);
		});
		button->Bind(wxEVT_UPDATE_UI, [canvas = wxWeakRef<PsCanvasPanel>(this), button, action](wxUpdateUIEvent& event) {
			if (!canvas || !canvas->doc_) { event.Enable(false); return; }
			auto const& state = canvas->frame_;
			auto const *layer = canvas->doc_->ActiveLayer();
			bool target = canvas->CanFramePlace();
			bool image = target && layer->frame->source;
			event.Enable(true);
			switch (action) {
			case RectangleTool: button->SetSelected(state.shape == FrameShape::Rectangle); break;
			case EllipseTool: button->SetSelected(state.shape == FrameShape::Ellipse); break;
			case ConvertLayer: event.Enable(CanConvert(layer)); break;
			case FromSelection: event.Enable(canvas->doc_->selection.active); break;
			case ID_FILE_PLACE:
				event.Enable(target);
				event.SetText(image ? _("Replace...") : _("Place..."));
				break;
			case FitImage: case FillFrame:
				button->SetSelected(state.fill == (action == FillFrame));
				break;
			default: event.Enable(image); break;
			}
		});
	};
	auto text = [&](wxString const& title, int action, wxString const& tip) {
		auto *button = new EditorButton(panel, wxID_ANY, title, ButtonStyle::Tool, wxSize(-1, 21));
		button->SetToolTip(tip);
		add(button, action);
		return button;
	};
	auto icon = [&](char const *svg, int action, wxString const& tip) {
		add(IconButton(panel, MakeSvgIcon(svg, FromDIP(18)), tip, wxSize(24, 22)), action);
	};
	icon(ToolSvgPaths(ToolId::Frame), RectangleTool, _("Rectangular Frame"));
	icon(R"(<ellipse cx="12" cy="12" rx="10" ry="8" fill="none" stroke="#eee" stroke-width="1.6"/><path d="M5 6.5l14 11M5 17.5l14-11" stroke="#eee" stroke-width="1.4"/>)",
		EllipseTool, _("Elliptical Frame"));
	divider();
	auto *use_layer = new EditorCheck(panel, wxID_ANY, _("Use Current Layer"));
	use_layer->SetValue(frame_.use_layer);
	use_layer->SetToolTip(_("Draw over an unlocked image to frame it. Clear this to create an empty frame."));
	use_layer->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent& event) {
		frame_.use_layer = event.IsChecked();
		SetFocus();
	});
	row->Add(use_layer, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(5));
	text(_("From Layer"), ConvertLayer, _("Convert to Frame"));
	text(_("From Selection"), FromSelection, _("Frame from Selection"));
	divider();
	text(_("Replace..."), ID_FILE_PLACE, _("Place or Replace Frame Contents"));
	text(_("Fit"), FitImage, _("Fit Content Proportionally"));
	text(_("Fill"), FillFrame, _("Fill Frame Proportionally"));
	divider();
	icon(R"(<path d="M12 1v22M1 12h22" stroke="#eee" stroke-width="1.4"/><rect x="6" y="7" width="12" height="10" fill="none" stroke="#eee" stroke-width="1.7"/>)",
		CenterImage, _("Center Frame Contents"));
	icon(R"(<path d="M12 2v20M9 5L2 19h7zM15 5l7 14h-7z" fill="none" stroke="#eee" stroke-width="1.6"/>)",
		FlipImageX, _("Flip Frame Contents Horizontal"));
	icon(R"(<path d="M2 12h20M5 9l14-7v7zM5 15l14 7v-7z" fill="none" stroke="#eee" stroke-width="1.6"/>)",
		FlipImageY, _("Flip Frame Contents Vertical"));
	add(IconButton(panel, MakeLayerTrashIcon(FromDIP(17)), _("Clear Frame Contents")), ClearImage);
	panel->SetSizer(row);
	panel->SetMinSize(FromDIP(wxSize(1, 26)));
	panel->UpdateWindowUI(wxUPDATE_UI_RECURSE);
	return panel;
}

void PsCanvasPanel::ShowFrameMenu(wxPoint position) {
	if (!doc_ || HasCapture()) return;
	auto const *layer = doc_->ActiveLayer();
	bool image = CanFramePlace() && layer->frame->source;
	EditorMenu menu;
	menu.AppendRadioItem(RectangleTool, _("Rectangular Frame"));
	menu.AppendRadioItem(EllipseTool, _("Elliptical Frame"));
	menu.Check(frame_.shape == FrameShape::Ellipse ? EllipseTool : RectangleTool, true);
	menu.AppendSeparator();
	menu.Append(FromSelection, _("Frame from Selection"))->Enable(doc_->selection.active);
	menu.Append(ConvertLayer, _("Convert to Frame"))->Enable(CanConvert(layer));
	if (IsFrame(layer))
		menu.Append(ID_FILE_PLACE, image ? _("Replace Frame Contents...") : _("Place in Frame..."))->Enable(CanFramePlace());
	else menu.Append(ID_FILE_PLACE, _("Place Embedded..."));
	menu.AppendSeparator();
	menu.Append(FitImage, _("Fit Content Proportionally"))->Enable(image);
	menu.Append(FillFrame, _("Fill Frame Proportionally"))->Enable(image);
	menu.Append(CenterImage, _("Center Frame Contents"))->Enable(image);
	menu.Append(ActualSize, _("Actual Size"))->Enable(image);
	menu.Append(FlipImageX, _("Flip Frame Contents Horizontal"))->Enable(image);
	menu.Append(FlipImageY, _("Flip Frame Contents Vertical"))->Enable(image);
	menu.Append(ClearImage, _("Clear Frame Contents"))->Enable(image);
	menu.AppendSeparator();
	menu.Append(ID_LAYER_NEW_DIALOG, _("New Layer..."));
	bool editable = layer && !layer->is_group && !layer->is_reference && !layer->lock_all;
	if (layer && layer->has_mask) {
		menu.Append(ID_LAYER_MASK_TOGGLE, layer->mask_enabled ? _("Disable Layer Mask") : _("Enable Layer Mask"))->Enable(editable);
		menu.Append(ID_LAYER_MASK_INVERT, _("Invert Mask"))->Enable(editable);
		menu.Append(ID_LAYER_MASK_APPLY, _("Apply Layer Mask"))->Enable(editable && !layer->IsParametric());
		menu.Append(ID_LAYER_MASK_DELETE, _("Delete Layer Mask"))->Enable(editable);
	}
	else {
		menu.Append(ID_LAYER_MASK_REVEAL, doc_->selection.active ? _("Reveal Selection") : _("Reveal All"))->Enable(editable);
		menu.Append(ID_LAYER_MASK_HIDE, doc_->selection.active ? _("Hide Selection") : _("Hide All"))->Enable(editable);
	}
	auto *document = doc_;
	int id = GetPopupMenuSelectionFromUser(menu, position);
	if (id != wxID_NONE && doc_ == document) FrameCommand(id);
}

namespace {

bool Inside(Layer const& layer, PointF position) {
	int x = int(std::floor(position.x)) - layer.x;
	int y = int(std::floor(position.y)) - layer.y;
	return x >= 0 && y >= 0 && x < layer.width && y < layer.height && layer.mask[size_t(y) * layer.width + x];
}

void Offset(RectI& image, int dx, int dy, RectI bounds) {
	image.x = std::clamp(image.x + dx, 1 - image.w, bounds.w - 1);
	image.y = std::clamp(image.y + dy, 1 - image.h, bounds.h - 1);
}

RectI DrawBox(Document const& doc, PointF start, PointF end, bool square, bool centered) {
	int x = std::clamp(wxRound(start.x), 0, doc.width);
	int y = std::clamp(wxRound(start.y), 0, doc.height);
	int dx = wxRound(end.x) - x, dy = wxRound(end.y) - y;
	int max_w = centered ? std::min(x, doc.width - x) : dx < 0 ? x : doc.width - x;
	int max_h = centered ? std::min(y, doc.height - y) : dy < 0 ? y : doc.height - y;
	int w = std::min(std::abs(dx), max_w), h = std::min(std::abs(dy), max_h);
	if (square) w = h = std::min({std::max(w, h), max_w, max_h});
	if (centered) return {x - w, y - h, w * 2, h * 2};
	return {dx < 0 ? x - w : x, dy < 0 ? y - h : y, w, h};
}

RectI ResizeBox(RectI original, int handle, int dx, int dy, bool proportional, bool centered) {
	static constexpr int horizontal[] = {-1, 0, 1, 1, 1, 0, -1, -1};
	static constexpr int vertical[] = {-1, -1, -1, 0, 1, 1, 1, 0};
	int sx = horizontal[handle], sy = vertical[handle];
	int factor = centered ? 2 : 1;
	int w = std::clamp(original.w + sx * dx * factor, 1, 8192);
	int h = std::clamp(original.h + sy * dy * factor, 1, 8192);
	if (proportional) {
		double scale = !sx || (sy && std::abs(dy) > std::abs(dx)) ? double(h) / original.h : double(w) / original.w;
		scale = std::min(scale, 8192. / std::max(original.w, original.h));
		w = std::max(1, wxRound(original.w * scale));
		h = std::max(1, wxRound(original.h * scale));
	}
	int x = original.x + (original.w - w) * (centered ? 1 : 1 - sx) / 2;
	int y = original.y + (original.h - h) * (centered ? 1 : 1 - sy) / 2;
	return {x, y, w, h};
}

// Reduce both the frame and its source coordinates together. Preview cost
// stays bounded while even the final zoomed-in image uses the original data.
wxBitmap Preview(Layer const& layer, RectI box, RectI image) {
	double scale = std::min(1., 768. / std::max(box.w, box.h));
	int w = std::max(1, wxRound(box.w * scale)), h = std::max(1, wxRound(box.h * scale));
	RectI reduced{wxRound(image.x * scale), wxRound(image.y * scale),
		std::max(1, wxRound(image.w * scale)), std::max(1, wxRound(image.h * scale))};
	auto pixels = RenderFrame(*layer.frame, reduced, w, h, ResampleMethod::Bilinear);
	if (pixels.empty()) return {};
	for (int y = 0; y < h; ++y) {
		size_t row = size_t((y + .5) * layer.height / h) * layer.width;
		for (int x = 0; x < w; ++x) {
			int coverage = layer.mask[row + size_t((x + .5) * layer.width / w)];
			auto& alpha = pixels[(size_t(y) * w + x) * 4 + 3];
			alpha = static_cast<uint8_t>((alpha * coverage * layer.opacity * layer.fill_opacity + 1275000) / 2550000);
		}
	}
	return wxBitmap(RGBAToWxImage(pixels, w, h));
}

} // namespace

void PsCanvasPanel::StartFrame(wxMouseEvent& ev) {
	if (!doc_ || HasCapture()) return;
	auto point = ScreenToDoc(ev.GetPosition());
	auto *layer = doc_->ActiveLayer();
	int cursor = 0;
	int hit = !ev.AltDown() && view_.extras && CanFramePlace() ? HitTestRectHandles(Box(*layer), ev.GetPosition(), cursor) : -1;
	if (hit == move_handle && !Inside(*layer, point)) hit = -1;
	if (hit < 0 && !ev.AltDown() && cb_.on_select_layer) {
		for (int i = int(doc_->layers.size()) - 1; i >= 0; --i) {
			auto const& item = doc_->layers[i];
			if (!IsFrame(&item) || !doc_->IsLayerVisibleInHierarchy(i) || !Inside(item, point)) continue;
			if (i != doc_->active_layer) cb_.on_select_layer(i, false);
			if (!CanFramePlace()) return;
			layer = doc_->ActiveLayer();
			hit = move_handle;
			break;
		}
	}
	if (hit == move_handle && layer->frame->source && !ev.CmdDown()) hit = pan_handle;
	frame_.active = true;
	frame_.handle = hit < 0 ? draw_handle : hit;
	frame_.start = point;
	frame_.layer_id = layer ? layer->id : -1;
	frame_.history = doc_->history_index;
	frame_.box = hit < 0 ? RectI{} : Box(*layer);
	frame_.image = hit < 0 ? RectI{} : layer->frame->image;
	CaptureMouse();
	Refresh(false);
}

void PsCanvasPanel::DragFrame(wxMouseEvent& ev) {
	if (!doc_) return;
	auto *layer = doc_->ActiveLayer();
	if (!frame_.active) {
		int cursor = 0;
		int hit = !ev.AltDown() && view_.extras && CanFramePlace() ? HitTestRectHandles(Box(*layer), ev.GetPosition(), cursor) : -1;
		static constexpr wxStockCursor sizes[] = {wxCURSOR_SIZENWSE, wxCURSOR_SIZENS, wxCURSOR_SIZENESW, wxCURSOR_SIZEWE};
		if (hit >= 0 && hit < 8) SetCursor(wxCursor(sizes[hit % 4]));
		else if (hit == move_handle && Inside(*layer, mouse_doc_))
			SetCursor(wxCursor(layer->frame->source && !ev.CmdDown() ? wxCURSOR_HAND : wxCURSOR_SIZING));
		else SetCursor(wxCursor(wxCURSOR_CROSS));
		return;
	}
	if (!ev.LeftIsDown() && !ev.LeftUp()) return;
	if (doc_->history_index != frame_.history || (layer ? layer->id : -1) != frame_.layer_id) {
		EndFrame(true);
		return;
	}
	auto position = ScreenToDoc(ev.GetPosition());
	int dx = wxRound(position.x - frame_.start.x), dy = wxRound(position.y - frame_.start.y);
	if (frame_.handle == draw_handle) {
		frame_.box = DrawBox(*doc_, frame_.start, position, ev.ShiftDown(), ev.AltDown());
		Refresh(false);
		return;
	}
	if (!IsFrame(layer)) { EndFrame(true); return; }
	auto box = Box(*layer);
	auto image = layer->frame->image;
	// A click, including the first half of a double-click, must leave even
	// a large or off-canvas frame at its original position.
	if ((dx || dy) && frame_.handle < 8) {
		box = ResizeBox(box, frame_.handle, dx, dy, ev.ShiftDown(), ev.AltDown());
		if (!Same(box, Box(*layer))) image = FitToFrame(*layer->frame, box, frame_.fill);
	}
	else if (dx || dy) {
		if (ev.ShiftDown()) {
			if (std::abs(dx) >= std::abs(dy)) dy = 0;
			else dx = 0;
		}
		if (frame_.handle == pan_handle) Offset(image, dx, dy, box);
		else Offset(box, dx, dy, {0, 0, doc_->width, doc_->height});
	}
	if (Same(frame_.box, box) && Same(frame_.image, image)) return;
	if (layer->frame->source) {
		if (!frame_.background_cached) {
			bool visible = std::exchange(layer->visible, false);
			BOOST_SCOPE_EXIT_ALL(&) { layer->visible = visible; };
			RebuildComposite();
			frame_.background_cached = true;
		}
		if (frame_.handle != move_handle || !frame_.preview.IsOk()) frame_.preview = Preview(*layer, box, image);
	}
	frame_.box = box;
	frame_.image = image;
	Refresh(false);
}

void PsCanvasPanel::EndFrame(bool cancel) {
	if (!frame_.active) return;
	frame_.active = false;
	if (HasCapture()) ReleaseMouse();
	frame_.preview = wxBitmap();
	bool preview = std::exchange(frame_.background_cached, false);
	auto const *layer = doc_ ? doc_->ActiveLayer() : nullptr;
	bool current = doc_ && doc_->history_index == frame_.history && (layer ? layer->id : -1) == frame_.layer_id;
	if (!cancel && current && !frame_.box.Empty()) {
		int command = ResizeFrame;
		if (frame_.handle == draw_handle) command = DrawFrame;
		else if (frame_.handle == move_handle) command = MoveFrame;
		else if (frame_.handle == pan_handle) command = PanImage;
		FrameCommand(command);
	}
	if (preview && doc_ && (cancel || !current || doc_->history_index == frame_.history)) RebuildComposite();
	Refresh(false);
}

bool PsCanvasPanel::FrameKey(wxKeyEvent& ev) {
	if (!doc_ || !opts_ || opts_->active_tool != ToolId::Frame || xform_.active) return false;
	int key = ev.GetKeyCode();
	if (frame_.active) {
		if (key == WXK_ESCAPE || (ev.CmdDown() && key == 'Z')) EndFrame(true);
		return true;
	}
	if (!CanFramePlace() || ev.CmdDown() || ev.AltDown()) return false;
	if (key == WXK_RETURN || key == WXK_NUMPAD_ENTER) { FrameCommand(ID_FILE_PLACE); return true; }
	if (!doc_->ActiveLayer()->frame->source) return false;
	if ((key == WXK_DELETE || key == WXK_BACK) && !doc_->selection.active) { FrameCommand(ClearImage); return true; }
	if (key != WXK_LEFT && key != WXK_RIGHT && key != WXK_UP && key != WXK_DOWN) return false;
	int step = ev.ShiftDown() ? 10 : 1;
	int dx = key == WXK_LEFT ? -step : key == WXK_RIGHT ? step : 0;
	int dy = key == WXK_UP ? -step : key == WXK_DOWN ? step : 0;
	frame_.image = doc_->ActiveLayer()->frame->image;
	Offset(frame_.image, dx, dy, Box(*doc_->ActiveLayer()));
	FrameCommand(PanImage);
	return true;
}

void PsCanvasPanel::PaintFrame(wxDC& dc) {
	if (!doc_ || (!view_.extras && !frame_.active)) return;
	auto const *layer = doc_->ActiveLayer();
	bool drawing = frame_.active && frame_.handle == draw_handle;
	if (!drawing && (!IsFrame(layer) || !doc_->IsLayerVisibleInHierarchy(doc_->active_layer))) return;
	auto box = frame_.active ? frame_.box : Box(*layer);
	if (box.Empty()) return;
	auto shape = drawing ? frame_.shape : layer->frame->shape;
	auto tl = DocToScreen({float(box.x), float(box.y)});
	auto br = DocToScreen({float(box.Right()), float(box.Bottom())});
	wxRect rect(tl, br);
	if (frame_.preview.IsOk()) {
		auto origin = DocToScreen({0, 0});
		wxDCClipper clip(dc, wxRect(origin, DocToScreen({float(doc_->width), float(doc_->height)})));
		if (auto gc = std::unique_ptr<wxGraphicsContext>(wxGraphicsContext::CreateFromUnknownDC(dc)))
			gc->DrawBitmap(frame_.preview, tl.x, tl.y, rect.width - 1, rect.height - 1);
	}
	const wxColour outline(53, 151, 255);
	dc.SetPen(wxPen(outline, 1));
	dc.SetBrush(*wxTRANSPARENT_BRUSH);
	if (shape == FrameShape::Ellipse) dc.DrawEllipse(rect);
	else dc.DrawRectangle(rect);
	if (drawing || !layer->frame->source) {
		int padx = shape == FrameShape::Ellipse ? wxRound(rect.width * .14645) : 0;
		int pady = shape == FrameShape::Ellipse ? wxRound(rect.height * .14645) : 0;
		dc.DrawLine(tl.x + padx, tl.y + pady, br.x - padx, br.y - pady);
		dc.DrawLine(tl.x + padx, br.y - pady, br.x - padx, tl.y + pady);
	}
	if (!drawing && Editable(layer)) {
		if (shape == FrameShape::Ellipse) {
			dc.SetPen(wxPen(outline, 1, wxPENSTYLE_SHORT_DASH));
			dc.DrawRectangle(rect);
			dc.SetPen(wxPen(outline));
		}
		dc.SetBrush(*wxWHITE_BRUSH);
		int half = FromDIP(3);
		for (int i = 0; i < 9; ++i) {
			if (i == 4) continue;
			int x = tl.x + rect.width * (i % 3) / 2;
			int y = tl.y + rect.height * (i / 3) / 2;
			dc.DrawRectangle(x - half, y - half, 2 * half + 1, 2 * half + 1);
		}
	}
	if (!frame_.active) return;
	wxString value = wxString::Format(wxString::FromUTF8("%d × %d px"), box.w, box.h);
	if (frame_.handle == pan_handle) value = wxString::Format("X: %d  Y: %d", frame_.image.x, frame_.image.y);
	if (frame_.handle == move_handle) value = wxString::Format("X: %d  Y: %d", box.x, box.y);
	dc.SetFont(EditorFont(this, 11));
	auto size = dc.GetTextExtent(value);
	auto vp = ViewportRect();
	int pad = FromDIP(6);
	int x = std::max(vp.x, std::min(mouse_screen_.x + 3 * pad, vp.GetRight() - size.x - 2 * pad));
	int y = std::max(vp.y, std::min(mouse_screen_.y + 3 * pad, vp.GetBottom() - size.y - pad));
	dc.SetPen(*wxTRANSPARENT_PEN);
	dc.SetBrush(wxBrush(kInputBg));
	dc.DrawRoundedRectangle(x, y, size.x + 2 * pad, size.y + pad, FromDIP(3));
	dc.SetTextForeground(kTextPrimary);
	dc.DrawText(value, x + pad, y + pad / 2);
}

} // namespace image_editor::ui
