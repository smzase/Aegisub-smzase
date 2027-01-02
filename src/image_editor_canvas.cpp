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
#include "image_editor_dialogs.h"
#include "image_editor_adjustments.h"
#include "image_editor_commands.h"
#include "image_editor_controls.h"
#include "image_editor_type.h"
#include "compat.h"

#include <algorithm>
#include <cmath>
#include <numbers>

#include <wx/dcbuffer.h>
#include <wx/dnd.h>
#include <wx/graphics.h>
#include <wx/rawbmp.h>

namespace image_editor::ui {
namespace {

class CanvasFileDropTarget final : public wxFileDropTarget {
	std::function<void(std::vector<wxString> const&)> cb_;
public:
	explicit CanvasFileDropTarget(std::function<void(std::vector<wxString> const&)> cb)
	: cb_(std::move(cb)) {}

	bool OnDropFiles(wxCoord, wxCoord, wxArrayString const& filenames) override {
		if (!cb_ || filenames.empty()) return false;
		std::vector<wxString> out;
		out.reserve(filenames.size());
		for (auto const& f : filenames) out.push_back(f);
		cb_(out);
		return true;
	}
};

bool IsMarquee(ToolId tool) {
	return tool == ToolId::MarqueeRect || tool == ToolId::MarqueeEllipse ||
		tool == ToolId::MarqueeRow || tool == ToolId::MarqueeColumn;
}

SelectionOp SelectionModifier(wxMouseEvent const& ev, SelectionOp normal) {
	if (ev.ShiftDown() && ev.AltDown()) return SelectionOp::Intersect;
	if (ev.ShiftDown()) return SelectionOp::Add;
	if (ev.AltDown()) return SelectionOp::Subtract;
	return normal;
}

inline RectI NormalizeRect(PointF a, PointF b, bool constrain_square) {
	float dx = b.x - a.x;
	float dy = b.y - a.y;
	if (constrain_square) {
		float m = std::max(std::fabs(dx), std::fabs(dy));
		dx = dx >= 0 ? m : -m;
		dy = dy >= 0 ? m : -m;
	}
	int x0 = static_cast<int>(std::floor(std::min(a.x, a.x + dx)));
	int y0 = static_cast<int>(std::floor(std::min(a.y, a.y + dy)));
	int x1 = static_cast<int>(std::ceil(std::max(a.x, a.x + dx)));
	int y1 = static_cast<int>(std::ceil(std::max(a.y, a.y + dy)));
	return {x0, y0, std::max(0, x1 - x0), std::max(0, y1 - y0)};
}

} // namespace

PsCanvasPanel::PsCanvasPanel(wxWindow *parent, ToolOptionsState *opts, Callbacks cb)
: wxPanel(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxWANTS_CHARS | wxNO_FULL_REPAINT_ON_RESIZE)
, opts_(opts)
, cb_(std::move(cb))
, ants_timer_(this) {
	// Tool shortcuts belong to this canvas even while a Chinese IME is active.
	// Text fields have their own native input contexts.
#if wxCHECK_VERSION(3, 3, 4)
	EnableInputMethod(false);
#elif defined(__WXMSW__)
	if (auto imm = ::GetModuleHandleW(L"imm32.dll")) {
		using Associate = BOOL (WINAPI *)(HWND, HIMC, DWORD);
		auto associate = reinterpret_cast<Associate>(::GetProcAddress(imm, "ImmAssociateContextEx"));
		if (associate) associate(static_cast<HWND>(GetHandle()), nullptr, 0);
	}
#endif
	SetBackgroundStyle(wxBG_STYLE_PAINT);
	ruler_size_ = FromDIP(18);

	if (cb_.on_files_dropped)
		SetDropTarget(new CanvasFileDropTarget(cb_.on_files_dropped));

	Bind(wxEVT_PAINT, &PsCanvasPanel::OnPaint, this);
	Bind(wxEVT_SIZE, &PsCanvasPanel::OnSize, this);
	Bind(wxEVT_LEFT_DOWN, &PsCanvasPanel::OnMouseDown, this);
	Bind(wxEVT_MOTION, &PsCanvasPanel::OnMouseMove, this);
	Bind(wxEVT_LEFT_UP, &PsCanvasPanel::OnMouseUp, this);
	Bind(wxEVT_LEFT_DCLICK, &PsCanvasPanel::OnMouseDClick, this);
	Bind(wxEVT_SET_CURSOR, [this](wxSetCursorEvent& ev) {
		if (opts_ && !space_down_ && !xform_.active && !panning_ && !guide_cursor_ &&
			view_drag_ == ViewDrag::None && ViewportRect().Contains(ev.GetX(), ev.GetY()) &&
			(opts_->active_tool == ToolId::TypeHorizontal || opts_->active_tool == ToolId::TypeVertical))
			ev.SetCursor(wxCursor(wxCURSOR_IBEAM));
		else ev.Skip();
	});
	Bind(wxEVT_RIGHT_DOWN, &PsCanvasPanel::OnRightDown, this);
	Bind(wxEVT_RIGHT_UP, [this](wxMouseEvent& ev) {
		if (!brush_input_.resizing) return;
		DragBrushResize(ev);
		EndBrushResize(false);
	});
	Bind(wxEVT_MOUSE_CAPTURE_LOST, &PsCanvasPanel::CaptureLost, this);
	Bind(wxEVT_KILL_FOCUS, [this](wxFocusEvent& event) {
		space_down_ = guide_cursor_ = false;
		SetCursor(wxNullCursor);
		event.Skip();
	});
	Bind(wxEVT_MIDDLE_DOWN, &PsCanvasPanel::OnMiddleDown, this);
	Bind(wxEVT_MIDDLE_UP, &PsCanvasPanel::OnMiddleUp, this);
	Bind(wxEVT_MOUSEWHEEL, &PsCanvasPanel::OnMouseWheel, this);
	Bind(wxEVT_LEAVE_WINDOW, &PsCanvasPanel::OnMouseLeave, this);
	Bind(wxEVT_TIMER, [this](wxTimerEvent&) { RefineTransformPreview(); }, preview_timer_.GetId());
	Bind(wxEVT_TIMER, [this](wxTimerEvent&) {
		if (!doc_ || !view_.extras || !view_.selection_edges || IsQuickMask() || !doc_->selection.active ||
			ants_edges_.empty() || xform_.active || quick_select_.active || !IsShownOnScreen() ||
			(opts_ && opts_->active_tool == ToolId::SelectionBrush)) return;
		ants_phase_ = (ants_phase_ + 1) % 8;
		if (ants_edges_.size() > 16) {
			RefreshRect(ViewportRect(), false);
			return;
		}
		for (auto const& edge : ants_edges_) {
			auto start = DocToScreen({float(edge.x0), float(edge.y0)});
			auto end = DocToScreen({float(edge.x1), float(edge.y1)});
			RefreshRect(wxRect(start, end).Inflate(1), false);
		}
	}, ants_timer_.GetId());
}

void PsCanvasPanel::ToolChanging() {
	CancelViewDrag();
	EndLayerMove(true);
	EndQuickSelect(true);
	EndObjectSelect(true);
	EndPatch(true);
	EndMeasure(true);
	EndPaint(true);
	EndMagnetic(true);
	EndPen(true);
	EndGradient(true);
	EndFrame(true);
	EndBrushResize(true);
	EndBrushDynamics();
	brush_endpoint_.reset();
	poly_lasso_active_ = false;
	lasso_pts_.clear();
	guide_cursor_ = false;
	SetCursor(wxNullCursor);
}

void PsCanvasPanel::SetDocument(Document *doc) {
	ToolChanging();
	selected_layer_ids_.clear();
	move_target_ = {};
	move_bounds_layer_ = -1;
	pen_ = {};
	paint_.source.reset();
	paint_.offset.reset();
	FinishMaskStroke();
	SetQuickMask(false, false);
	CancelFreeTransform();
	CancelCrop();
	clone_src_.reset();
	clone_offset_.reset();
	auto vp = ViewportRect();
	if (doc_) doc_->viewport = Document::Viewport{zoom_, (vp.width * .5 - pan_x_) / zoom_, (vp.height * .5 - pan_y_) / zoom_};
	doc_ = doc;
	if (doc_) {
		RebuildComposite();
		RebuildSelectionOutline();
		if (auto view = doc_->viewport) {
			zoom_ = view->zoom;
			pan_x_ = vp.width * .5 - view->center_x * zoom_;
			pan_y_ = vp.height * .5 - view->center_y * zoom_;
			ClampPan();
			if (cb_.on_zoom_changed) cb_.on_zoom_changed(zoom_);
			Refresh(false);
		}
		else FitToWindow();
		if (opts_ && opts_->active_tool == ToolId::Crop) BeginCrop();
	}
	else {
		pending_composite_ = {};
		cached_area_ = {};
		display_img_ = wxImage();
		display_bmp_ = wxBitmap();
		horizontal_ruler_ = vertical_ruler_ = wxBitmap();
		RebuildSelectionOutline();
		Refresh(false);
	}
}

// Store the checkerboard with the composite, in document pixels. Rebuilding a
// brush dab only needs the new RGBA patch, never a second full-size RGBA copy.
void PsCanvasPanel::CompositeToDisplay(wxRect const& area) {
	auto rgba = doc_->CompositeRegion({area.x, area.y, area.width, area.height}, true, true);
	auto *src = rgba.data();
	for (int y = area.y; y < area.y + area.height; ++y) {
		auto *dst = display_img_.GetData() + (static_cast<size_t>(y) * doc_->width + area.x) * 3;
		for (int x = area.x; x < area.x + area.width; ++x, src += 4, dst += 3) {
			int a = src[3];
			int bg = (x ^ y) & 8 ? 204 : 255;
			if (a == 255) {
				dst[0] = src[0];
				dst[1] = src[1];
				dst[2] = src[2];
			}
			else if (!a) {
				dst[0] = dst[1] = dst[2] = static_cast<unsigned char>(bg);
			}
			else {
				int background = bg * (255 - a) + 127;
				for (int channel = 0; channel < 3; ++channel)
					dst[channel] = static_cast<unsigned char>((src[channel] * a + background) / 255);
			}
		}
	}
	if (IsQuickMask()) PaintQuickMask(area);
}

void PsCanvasPanel::RebuildComposite() {
	if (!doc_) return;
	if (crop_active_) {
		crop_options_.preview = {};
		if (doc_->width != crop_options_.canvas_width || doc_->height != crop_options_.canvas_height) CancelCrop();
	}
	move_bounds_layer_ = -1;
	gradient_bounds_.reset();
	pending_composite_ = {};
	cached_area_ = {};
	wxSize size(doc_->width, doc_->height);
	if (!display_img_.IsOk() || display_img_.GetSize() != size)
		display_img_.Create(size, false);
	if (display_img_.IsOk()) CompositeToDisplay(wxRect(size));
	Refresh(false);
}

// Include the neighbouring samples used by bilinear interpolation and allow for
// rounding the scaled document dimensions to integer screen pixels.
static wxRect ScaledPatch(wxRect area, double zoom) {
	area.Inflate(1);
	int x = static_cast<int>(std::floor(area.x * zoom));
	int y = static_cast<int>(std::floor(area.y * zoom));
	int width = static_cast<int>(std::ceil(area.width * zoom)) + 1;
	int height = static_cast<int>(std::ceil(area.height * zoom)) + 1;
	return wxRect(x, y, width, height).Inflate(1);
}

void PsCanvasPanel::UpdateDirtyComposite(RectI region) {
	if (!doc_ || region.Empty()) return;
	if (crop_active_) crop_options_.preview = {};
	wxSize size(doc_->width, doc_->height);
	if (!display_img_.IsOk() || display_img_.GetSize() != size) {
		RebuildComposite();
		return;
	}
	if (doc_->stroke.active) move_bounds_layer_ = -1;
	wxRect changed(region.x, region.y, region.w, region.h);
	if (auto const *layer = doc_->ActiveLayer(); layer && !IsQuickMask()) {
		auto const& fx = layer->effects;
		if (fx.enabled && fx.gradient_overlay && fx.gradient_align) changed = wxRect(size);
		else changed.Inflate(fx.Padding());
	}
	changed.Intersect(wxRect(size));
	if (changed.IsEmpty()) return;

	// Coalesce nearby dabs while keeping distant mirrored strokes separate.
	auto area = [](wxRect const& r) { return int64_t(r.width) * r.height; };
	auto best = pending_composite_.end();
	int64_t extra = INT64_MAX;
	for (auto it = pending_composite_.begin(); it != pending_composite_.end(); ++it) {
		int64_t added = area(*it + changed) - area(*it);
		if (added < extra) { best = it; extra = added; }
	}
	if (best != pending_composite_.end() && (extra <= area(changed) * 2 || pending_composite_.size() >= 8))
		best->Union(changed);
	else pending_composite_.push_back(changed);
	wxRect damage = ScaledPatch(changed, zoom_);
	damage.Offset(DocToScreen({0.f, 0.f}));
	damage.Intersect(ViewportRect());
	if (!damage.IsEmpty()) RefreshRect(damage, false);
}

void PsCanvasPanel::SetSelectedLayerIds(std::vector<int> const& ids) {
	if (selected_layer_ids_ == ids) return;
	selected_layer_ids_ = ids;
	move_bounds_layer_ = -1;
	if (opts_->show_transform_controls) Refresh(false);
}

void PsCanvasPanel::MoveLayers(int dx, int dy) {
	dx -= move_offset_.x;
	dy -= move_offset_.y;
	if (!dx && !dy) return;
	for (int index : move_target_.indices) {
		auto const& layer = doc_->layers[index];
		if (std::abs(layer.x + dx) > 1000000 || std::abs(layer.y + dy) > 1000000) return;
	}
	for (int index : move_target_.indices) {
		auto& layer = doc_->layers[index];
		layer.x += dx;
		layer.y += dy;
	}
	move_toggle_index_ = -1;
	move_offset_ += wxPoint(dx, dy);
	RectI dirty = move_target_.bounds;
	move_target_.bounds.x += dx;
	move_target_.bounds.y += dy;
	if (dirty.Empty()) return;
	if (move_target_.indices.size() > 1 || doc_->ActiveLayer()->is_group) {
		dirty.x -= move_target_.padding;
		dirty.y -= move_target_.padding;
		dirty.w += move_target_.padding * 2;
		dirty.h += move_target_.padding * 2;
	}
	dirty.x += std::min(0, dx);
	dirty.y += std::min(0, dy);
	dirty.w += std::abs(dx);
	dirty.h += std::abs(dy);
	UpdateDirtyComposite(dirty);
	if (opts_ && opts_->show_transform_controls) {
		wxRect handles = ScaledPatch({dirty.x, dirty.y, dirty.w, dirty.h}, zoom_);
		handles.Offset(DocToScreen({0.f, 0.f}));
		RefreshRect(handles.Inflate(FromDIP(8)), false);
	}
}

void PsCanvasPanel::EndLayerMove(bool cancel, bool nudge) {
	if (!moving_layer_) return;
	moving_layer_ = false;
	ClearSmartGuides();
	if (HasCapture()) ReleaseMouse();
	if (cancel) MoveLayers(0, 0);
	else if (move_offset_ != wxPoint()) {
		doc_->PushHistory(nudge ? "Nudge Layer" : "Move Layer");
		// Document-aligned fill caches are regenerated at history commit.
		if (std::any_of(move_target_.indices.begin(), move_target_.indices.end(), [this](int i) {
			return doc_->layers[i].adjustment.kind == AdjustmentKind::Gradient;
		})) RebuildComposite();
		if (cb_.on_document_changed) cb_.on_document_changed();
	}
	else if (move_toggle_index_ >= 0 && cb_.on_select_layer) cb_.on_select_layer(move_toggle_index_, true);
	move_offset_ = {};
	move_toggle_index_ = -1;
}

void PsCanvasPanel::UpdateDisplayBitmap(wxRect viewport, wxPoint origin, wxSize scaled) {
	for (auto& patch : pending_composite_) {
		CompositeToDisplay(patch);
		patch = ScaledPatch(patch, zoom_);
	}
	viewport.Offset(-origin.x, -origin.y);
	viewport.Intersect(wxRect(scaled));
	if (scaled != scaled_size_ || !cached_area_.Contains(viewport)) {
		// Leave a short margin for panning. A 3200% zoom must never allocate
		// a bitmap the size of the entire zoomed document.
		cached_area_ = viewport.Inflate(128).Intersect(wxRect(scaled));
		scaled_size_ = scaled;
		pending_composite_.assign(1, cached_area_);
		if (!display_bmp_.IsOk() || display_bmp_.GetSize() != cached_area_.GetSize())
			display_bmp_ = wxBitmap(cached_area_.GetSize(), wxNativePixelFormat::BitsPerPixel);
	}
	if (pending_composite_.empty()) return;
	if (!display_bmp_.IsOk()) { pending_composite_.clear(); return; }

	// Sample from absolute pixel centres so a patch has exactly the same
	// colours as a full repaint at a fractional zoom. Use nearest at 200%+.
	struct Sample { int first, second, weight; };
	bool nearest = zoom_ >= 2.0 || display_img_.GetSize() == scaled;
	auto sample = [nearest](int pos, int input, int output) -> Sample {
		double centre = (pos + 0.5) * input / output;
		if (nearest) return {int(centre), int(centre), 0};
		double value = std::clamp(centre - 0.5, 0.0, double(input - 1));
		int first = int(value);
		return {first, std::min(first + 1, input - 1), int((value - first) * 256 + 0.5)};
	};
	wxNativePixelData pixels(display_bmp_);
	if (!pixels) {
		pending_composite_.clear();
		wxBitmap source(display_img_);
		wxMemoryDC from(source), to(display_bmp_);
		to.StretchBlit(-cached_area_.x, -cached_area_.y, scaled.x, scaled.y,
			&from, 0, 0, doc_->width, doc_->height);
		return;
	}
	std::vector<Sample> columns;
	auto dst = pixels.GetPixels();
	for (auto dirty : pending_composite_) {
		dirty.Intersect(cached_area_);
		if (dirty.IsEmpty()) continue;
		columns.resize(dirty.width);
		for (int i = 0; i < dirty.width; ++i)
			columns[i] = sample(dirty.x + i, doc_->width, scaled.x);
		for (int y = dirty.y; y < dirty.y + dirty.height; ++y) {
			auto row = sample(y, doc_->height, scaled.y);
			auto const *top = display_img_.GetData() + row.first * doc_->width * 3;
			auto const *bottom = display_img_.GetData() + row.second * doc_->width * 3;
			dst.MoveTo(pixels, dirty.x - cached_area_.x, y - cached_area_.y);
			for (auto const& col : columns) {
				auto channel = [&](int c) -> uint8_t {
					int left = col.first * 3 + c;
					if (nearest) return top[left];
					int right = col.second * 3 + c;
					int a = top[left] * (256 - col.weight) + top[right] * col.weight;
					int b = bottom[left] * (256 - col.weight) + bottom[right] * col.weight;
					return static_cast<uint8_t>((a * (256 - row.weight) + b * row.weight + 32768) >> 16);
				};
				dst.Red() = channel(0);
				dst.Green() = channel(1);
				dst.Blue() = channel(2);
				++dst;
			}
		}
	}
	pending_composite_.clear();
}

void PsCanvasPanel::RebuildSelectionOutline() {
	ants_timer_.Stop();
	ants_edges_.clear();
	if (IsQuickMask()) {
		if (doc_ && doc_->history_index >= 0 && doc_->history_index < int(doc_->history.size()))
			mask_empty_ = !doc_->selection.active && doc_->history[doc_->history_index].action_name == "Quick Mask";
		RebuildComposite();
		return;
	}
	if (!doc_ || !doc_->selection.active) return;
	auto const& selection = doc_->selection;
	int w = selection.width, h = selection.height;
	// Merge horizontal and vertical runs in a single scanline pass. A
	// column-wise second pass strided across the entire mask on every pixel.
	std::vector<int> vertical_start(w + 1, -1);
	for (int y = 0; y <= h; ++y) {
		auto const *row = selection.alpha.data() + static_cast<size_t>(y) * w;
		int horizontal_start = -1;
		bool left = false;
		for (int x = 0; x <= w; ++x) {
			bool inside = x < w && y < h && row[x] >= 128;
			bool above = x < w && y > 0 && row[x - w] >= 128;
			if (inside != above) {
				if (horizontal_start < 0) horizontal_start = x;
			}
			else if (horizontal_start >= 0) {
				ants_edges_.push_back({horizontal_start, y, x, y});
				horizontal_start = -1;
			}
			auto& start = vertical_start[x];
			if (inside != left) {
				if (start < 0) start = y;
			}
			else if (start >= 0) {
				ants_edges_.push_back({x, start, x, y});
				start = -1;
			}
			left = inside;
		}
	}
	if (!ants_edges_.empty()) ants_timer_.Start(120);
}

void PsCanvasPanel::SetShowRulers(bool show) {
	show_rulers_ = show;
	ClampPan();
	Refresh(false);
}

void PsCanvasPanel::SetShowGrid(bool show) {
	show_grid_ = show;
	if (show) view_.extras = true;
	Refresh(false);
}

wxRect PsCanvasPanel::ViewportRect() const {
	wxSize sz = GetClientSize();
	int r = show_rulers_ ? ruler_size_ : 0;
	return wxRect(r, r, std::max(1, sz.x - r), std::max(1, sz.y - r));
}

PointF PsCanvasPanel::ScreenToDoc(wxPoint pt) const {
	wxRect vp = ViewportRect();
	return {
		static_cast<float>((pt.x - vp.x - pan_x_) / zoom_),
		static_cast<float>((pt.y - vp.y - pan_y_) / zoom_)
	};
}

wxPoint PsCanvasPanel::DocToScreen(PointF pt) const {
	wxRect vp = ViewportRect();
	return wxPoint(
		vp.x + static_cast<int>(std::lround(pan_x_ + pt.x * zoom_)),
		vp.y + static_cast<int>(std::lround(pan_y_ + pt.y * zoom_))
	);
}

RectI PsCanvasPanel::DragBounds(bool square) const {
	ToolId tool = opts_->active_tool;
	if (tool == ToolId::MarqueeRow) return {0, int(std::floor(drag_cur_doc_.y)), doc_->width, 1};
	if (tool == ToolId::MarqueeColumn) return {int(std::floor(drag_cur_doc_.x)), 0, 1, doc_->height};
	if (!IsMarquee(tool)) return NormalizeRect(drag_start_doc_, drag_cur_doc_, square);
	float dx = drag_cur_doc_.x - drag_start_doc_.x;
	float dy = drag_cur_doc_.y - drag_start_doc_.y;
	int w = opts_->marquee_width, h = opts_->marquee_height;
	if (!opts_->marquee_style) {
		if (!selection_from_center_) return NormalizeRect(drag_start_doc_, drag_cur_doc_, square);
		if (square) dx = dy = std::max(std::abs(dx), std::abs(dy));
		return NormalizeRect({drag_start_doc_.x - dx, drag_start_doc_.y - dy},
			{drag_start_doc_.x + dx, drag_start_doc_.y + dy}, false);
	}
	if (opts_->marquee_style == 1) {
		float scale = std::max(std::abs(dx) / w, std::abs(dy) / h);
		w = static_cast<int>(std::lround(w * scale));
		h = static_cast<int>(std::lround(h * scale));
	}
	int x = static_cast<int>(std::floor(drag_start_doc_.x));
	int y = static_cast<int>(std::floor(drag_start_doc_.y));
	return {dx < 0 ? x - w : x, dy < 0 ? y - h : y, w, h};
}

// Keep part of the image reachable while allowing the hand tool to move a
// fitted document into the surrounding pasteboard.
static double PanLimit(int page, double image) {
	return page - std::min(page * 0.08, image * 0.5);
}

void PsCanvasPanel::ClampPan() {
	horizontal_ruler_ = vertical_ruler_ = wxBitmap();
	if (!doc_) return;
	auto vp = ViewportRect();
	auto clamp_axis = [](double offset, int page, double image) {
		double limit = PanLimit(page, image);
		return std::clamp(offset, page - image - limit, limit);
	};
	pan_x_ = clamp_axis(pan_x_, vp.width, doc_->width * zoom_);
	pan_y_ = clamp_axis(pan_y_, vp.height, doc_->height * zoom_);
	if (scroll_x_) scroll_x_->Refresh(false);
	if (scroll_y_) scroll_y_->Refresh(false);
	if (cb_.on_viewport_changed) cb_.on_viewport_changed();
}

wxPanel *PsCanvasPanel::CreateScrollBar(wxWindow *parent, bool vertical) {
	int edge = FromDIP(13);
	auto *bar = new wxPanel(parent, wxID_ANY, wxDefaultPosition, vertical ? wxSize(edge, -1) : wxSize(-1, edge));
	(vertical ? scroll_y_ : scroll_x_) = bar;
	bar->SetBackgroundStyle(wxBG_STYLE_PAINT);
	struct Track {
		int length, start, thumb;
		double max_pan, per_pixel;
	};
	auto track = [this, bar, vertical, edge]() {
		int length = vertical ? bar->GetClientSize().y : bar->GetClientSize().x;
		int space = std::max(2, length - 2 * edge);
		int page = vertical ? ViewportRect().height : ViewportRect().width;
		double image = doc_ ? (vertical ? doc_->height : doc_->width) * zoom_ : 0;
		double limit = PanLimit(page, image);
		double range = 2 * limit + image - page;
		int thumb = std::min(space - 1, std::max(edge, static_cast<int>(space * page / (page + range))));
		double step = range / (space - thumb);
		int start = edge + static_cast<int>(std::lround((limit - (vertical ? pan_y_ : pan_x_)) / step));
		return Track{length, start, thumb, limit, step};
	};
	bar->Bind(wxEVT_PAINT, [bar, track, vertical, edge](wxPaintEvent&) {
		wxAutoBufferedPaintDC dc(bar);
		ClearPanel(dc, kStatusBarBg);
		auto t = track();
		dc.SetBrush(wxBrush(bar->HasCapture() ? wxColour(133, 133, 133) : wxColour(105, 105, 105)));
		if (vertical) dc.DrawRectangle(2, t.start, edge - 4, t.thumb);
		else dc.DrawRectangle(t.start, 2, t.thumb, edge - 4);
		dc.SetPen(wxPen(kTextMuted));
		for (int dir : {-1, 1}) {
			int centre = edge/2;
			int pos = dir < 0 ? centre : t.length - centre;
			for (int side : {-1, 1}) {
				if (vertical) dc.DrawLine(centre, pos+dir, centre+side*3, pos-dir*2);
				else dc.DrawLine(pos+dir, centre, pos-dir*2, centre+side*3);
			}
		}
	});
	auto scroll = [this, bar, track, vertical, edge, grab = std::make_shared<int>()](wxMouseEvent& e) {
		if (!doc_ || (!e.LeftDown() && !bar->HasCapture())) return;
		auto t = track();
		int pos = vertical ? e.GetY() : e.GetX();
		double& offset = vertical ? pan_y_ : pan_x_;
		if (e.LeftDown() && (pos < edge || pos >= t.length-edge))
			offset += pos < edge ? FromDIP(24) : -FromDIP(24);
		else {
			if (e.LeftDown()) {
				*grab = pos >= t.start && pos < t.start+t.thumb ? pos - t.start : t.thumb/2;
				bar->CaptureMouse();
			}
			offset = t.max_pan - (pos - edge - *grab) * t.per_pixel;
		}
		ClampPan();
		Refresh(false);
	};
	bar->Bind(wxEVT_LEFT_DOWN, scroll);
	bar->Bind(wxEVT_MOTION, scroll);
	bar->Bind(wxEVT_LEFT_UP, [bar](wxMouseEvent&) {
		if (bar->HasCapture()) bar->ReleaseMouse();
		bar->Refresh(false);
	});
	bar->Bind(wxEVT_MOUSE_CAPTURE_LOST, [bar](wxMouseCaptureLostEvent&) { bar->Refresh(false); });
	return bar;
}

void PsCanvasPanel::SetZoom(double new_zoom, wxPoint *anchor_screen) {
	if (!doc_) return;
	new_zoom = std::clamp(new_zoom, 0.05, 32.0);
	if (new_zoom == zoom_) return;
	wxRect vp = ViewportRect();
	wxPoint anchor = anchor_screen ? *anchor_screen : wxPoint(vp.x + vp.width / 2, vp.y + vp.height / 2);
	PointF doc_pt = ScreenToDoc(anchor);
	cached_area_ = {};
	zoom_ = new_zoom;
	pan_x_ = (anchor.x - vp.x) - doc_pt.x * zoom_;
	pan_y_ = (anchor.y - vp.y) - doc_pt.y * zoom_;
	ClampPan();
	if (cb_.on_zoom_changed) cb_.on_zoom_changed(zoom_);
	Refresh(false);
}

void PsCanvasPanel::FitToWindow() {
	if (!doc_) return;
	wxRect vp = ViewportRect();
	int pad = FromDIP(29);
	double zx = static_cast<double>(std::max(1, vp.width - pad * 2)) / std::max(1, doc_->width);
	double zy = static_cast<double>(std::max(1, vp.height - pad * 2)) / std::max(1, doc_->height);
	cached_area_ = {};
	zoom_ = std::clamp(std::min(zx, zy), 0.05, 4.0);
	pan_x_ = (vp.width - doc_->width * zoom_) * 0.5;
	pan_y_ = (vp.height - doc_->height * zoom_) * 0.5;
	ClampPan();
	if (cb_.on_zoom_changed) cb_.on_zoom_changed(zoom_);
	Refresh(false);
}

void PsCanvasPanel::Zoom100() {
	if (!doc_) return;
	zoom_ = 1.0;
	wxRect vp = ViewportRect();
	pan_x_ = (vp.width - doc_->width) * 0.5;
	pan_y_ = (vp.height - doc_->height) * 0.5;
	ClampPan();
	if (cb_.on_zoom_changed) cb_.on_zoom_changed(zoom_);
	Refresh(false);
}

void PsCanvasPanel::PaintMarchingAnts(wxDC& dc, wxPoint offset) {
	if (ants_edges_.empty()) return;
	wxRect clip;
	dc.GetClippingBox(clip);
	auto vp = ViewportRect();
	if (moving_selection_) offset += selection_offset_;
	vp.Offset(wxRound(offset.x * zoom_), wxRound(offset.y * zoom_));
	for (auto const& edge : ants_edges_) {
		// Edges are horizontal or vertical runs, ordered from left to right
		// or top to bottom. Skip offscreen runs and clip before dashing.
		bool horizontal = edge.y0 == edge.y1;
		int x = vp.x + static_cast<int>(std::lround(pan_x_ + edge.x0 * zoom_));
		int y = vp.y + static_cast<int>(std::lround(pan_y_ + edge.y0 * zoom_));
		if (x > clip.GetRight() || y > clip.GetBottom()) continue;
		if (horizontal ? y < clip.y : x < clip.x) continue;
		int start = horizontal ? x : y;
		int end = horizontal ? vp.x + static_cast<int>(std::lround(pan_x_ + edge.x1 * zoom_))
		                     : vp.y + static_cast<int>(std::lround(pan_y_ + edge.y1 * zoom_));
		int first = std::max(start, horizontal ? clip.x : clip.y);
		int last = std::min(end, horizontal ? clip.GetRight() + 1 : clip.GetBottom() + 1);
		auto line = [&](int a, int b) {
			if (horizontal) dc.DrawLine(a, y, b, y);
			else dc.DrawLine(x, a, x, b);
		};
		for (int pos = first; pos < last;) {
			int phase = (pos - start + ants_phase_) % 8;
			int next = std::min(last, pos + 4 - phase % 4);
			dc.SetPen(phase < 4 ? *wxBLACK_PEN : *wxWHITE_PEN);
			line(pos, next);
			pos = next;
		}
	}
}

void PsCanvasPanel::PaintPenOverlay(wxDC& dc) {
	if (!doc_ || doc_->active_path < 0 || doc_->active_path >= static_cast<int>(doc_->paths.size()))
		return;
	auto const& path = doc_->paths[static_cast<size_t>(doc_->active_path)];
	if (path.anchors.empty()) return;

	auto pts = path.Flatten(16);
	dc.SetPen(wxPen(kAccentBlue, 1));
	for (size_t i = 1; i < pts.size(); ++i)
		dc.DrawLine(DocToScreen(pts[i - 1]), DocToScreen(pts[i]));
	if (path.closed && pts.size() >= 2)
		dc.DrawLine(DocToScreen(pts.back()), DocToScreen(pts.front()));

	for (auto const& a : path.anchors) {
		wxPoint sp = DocToScreen(a.pt);
		if (a.has_in) {
			wxPoint ip = DocToScreen(a.in_ctrl);
			dc.SetPen(wxPen(kAccentBlue, 1));
			dc.DrawLine(sp, ip);
			dc.SetBrush(wxBrush(kAccentBlue));
			dc.DrawCircle(ip, 3);
		}
		if (a.has_out) {
			wxPoint op = DocToScreen(a.out_ctrl);
			dc.SetPen(wxPen(kAccentBlue, 1));
			dc.DrawLine(sp, op);
			dc.SetBrush(wxBrush(kAccentBlue));
			dc.DrawCircle(op, 3);
		}
		dc.SetBrush(*wxWHITE_BRUSH);
		dc.SetPen(wxPen(kAccentBlue, 1));
		dc.DrawRectangle(sp.x - 3, sp.y - 3, 6, 6);
	}
}

static bool HasBrushCursor(ToolId t) {
	return IsPaintTool(t) || t == ToolId::QuickSelection || t == ToolId::SelectionBrush ||
		t == ToolId::Brush || t == ToolId::Pencil || t == ToolId::Eraser ||
		t == ToolId::CloneStamp || t == ToolId::SpotHeal || t == ToolId::HistoryBrush ||
		t == ToolId::Blur || t == ToolId::Sharpen || t == ToolId::Smudge || t == ToolId::AdjustmentBrush ||
		t == ToolId::Dodge || t == ToolId::Burn || t == ToolId::Sponge;
}

void PsCanvasPanel::SetCloneAligned(bool enabled) {
	opts_->clone_aligned = enabled;
	clone_offset_.reset();
	Refresh(false);
}

PointF PsCanvasPanel::CloneSample() const {
	if (!clone_offset_) return *clone_src_;
	return {mouse_doc_.x + clone_offset_->x, mouse_doc_.y + clone_offset_->y};
}

void PsCanvasPanel::InvalidateCursor(wxPoint at) {
	if (!doc_ || !opts_) return;
	if (show_rulers_) {
		if (at.x >= ruler_size_) RefreshRect(wxRect(at.x - 1, 0, 3, ruler_size_), false);
		if (at.y >= ruler_size_) RefreshRect(wxRect(0, at.y - 1, ruler_size_, 3), false);
	}
	if (xform_.active) return;
	int radius = eyedropper_active_ ? 40 : 0;
	if (HasBrushCursor(opts_->active_tool))
		radius = std::max(radius, static_cast<int>(std::ceil(opts_->brush.size * 0.5 * zoom_)) + 5);
	if (radius) RefreshRect(wxRect(at, at).Inflate(radius), false);
	if (opts_->active_tool == ToolId::CloneStamp && clone_src_)
		RefreshRect(wxRect(DocToScreen(CloneSample()), wxSize(1, 1)).Inflate(10), false);
}

void PsCanvasPanel::PaintToolCursor(wxDC& dc) {
	if (brush_input_.resizing) { PaintBrushResize(dc); return; }
	if (!mouse_inside_ || !opts_ || !doc_ || guide_cursor_ || view_drag_ != ViewDrag::None) return;
	ToolId t = opts_->active_tool;
	if (HasBrushCursor(t) && !space_down_) {
		int r = std::max(2, static_cast<int>(std::lround(opts_->brush.size * 0.5 * zoom_)));
		dc.SetBrush(*wxTRANSPARENT_BRUSH);
		if (opts_->brush.roundness == 100) {
			dc.SetPen(wxPen(*wxBLACK, 1));
			dc.DrawCircle(mouse_screen_, r + 1);
			dc.SetPen(wxPen(*wxWHITE, 1));
			dc.DrawCircle(mouse_screen_, r);
		}
		else {
			double angle = -opts_->brush.angle * std::numbers::pi / 180;
			double radius_y = std::max(1., r * opts_->brush.roundness / 100.);
			wxPoint points[65];
			for (int i = 0; i <= 64; ++i) {
				double theta = i * std::numbers::pi / 32;
				double x = r * std::cos(theta), y = radius_y * std::sin(theta);
				points[i] = mouse_screen_ + wxPoint(wxRound(x * std::cos(angle) - y * std::sin(angle)),
					wxRound(x * std::sin(angle) + y * std::cos(angle)));
			}
			dc.SetPen(wxPen(*wxBLACK, 3));
			dc.DrawLines(65, points);
			dc.SetPen(wxPen(*wxWHITE, 1));
			dc.DrawLines(65, points);
		}
		if (t == ToolId::CloneStamp && clone_src_) {
			wxPoint sp = DocToScreen(CloneSample());
			dc.SetPen(wxPen(kAccentBlue, 1));
			dc.DrawCircle(sp, 6);
			dc.DrawLine(sp.x - 8, sp.y, sp.x + 8, sp.y);
			dc.DrawLine(sp.x, sp.y - 8, sp.x, sp.y + 8);
		}
	}

	// Eyedropper Photoshop color loupe ring
	if (eyedropper_active_) {
		int r = 34;
		dc.SetBrush(*wxTRANSPARENT_BRUSH);
		dc.SetPen(wxPen(ToWx(eyedropper_sample_), 7));
		dc.DrawArc(mouse_screen_.x + r, mouse_screen_.y, mouse_screen_.x - r, mouse_screen_.y,
			mouse_screen_.x, mouse_screen_.y);
		dc.SetPen(wxPen(ToWx(opts_->fg), 7));
		dc.DrawArc(mouse_screen_.x - r, mouse_screen_.y, mouse_screen_.x + r, mouse_screen_.y,
			mouse_screen_.x, mouse_screen_.y);
		dc.SetPen(wxPen(wxColour(180, 180, 180), 1));
		dc.DrawCircle(mouse_screen_, r + 4);
		dc.DrawCircle(mouse_screen_, r - 4);
	}
}

void PsCanvasPanel::OnPaint(wxPaintEvent&) {
	wxAutoBufferedPaintDC dc(this);
	wxSize sz = GetClientSize();
	// A buffered DC can be larger than the invalidated region. Keep blits
	// clipped even when only the brush cursor or ruler markers have moved.
	auto const& damage = GetUpdateRegion();
	if (!damage.IsEmpty()) dc.SetDeviceClippingRegion(damage);
	dc.SetBrush(wxBrush(kPasteboardBg));
	dc.SetPen(*wxTRANSPARENT_PEN);
	dc.DrawRectangle(0, 0, sz.x, sz.y);

	wxRect vp = ViewportRect();
	if (show_rulers_) PaintRulers(dc, sz);
	if (!damage.IsEmpty() && damage.Contains(vp) == wxOutRegion) return;
	if (doc_ && display_img_.IsOk()) {
		dc.SetClippingRegion(vp);
		wxPoint tl = DocToScreen({0.f, 0.f});
		int dw = std::max(1, static_cast<int>(std::lround(doc_->width * zoom_)));
		int dh = std::max(1, static_cast<int>(std::lround(doc_->height * zoom_)));
		UpdateDisplayBitmap(vp, tl, wxSize(dw, dh));
		dc.SetBrush(wxBrush(wxColour(0x18, 0x18, 0x18)));
		dc.SetPen(*wxTRANSPARENT_PEN);
		dc.DrawRectangle(tl.x + 3, tl.y + 3, dw, dh);
		if (display_bmp_.IsOk()) dc.DrawBitmap(display_bmp_, tl + cached_area_.GetPosition(), false);

		if (xform_.active) {
			PaintTransformOverlay(dc);
			PaintGrid(dc, vp, tl, wxSize(dw, dh));
			PaintViewOverlay(dc);
			return;
		}
		if (opts_ && opts_->active_tool == ToolId::Gradient) PaintGradient(dc);
		if (opts_ && opts_->active_tool == ToolId::Frame) PaintFrame(dc);
		if (opts_ && (opts_->active_tool == ToolId::QuickSelection || opts_->active_tool == ToolId::SelectionBrush))
			PaintQuickSelect(dc);
		if (object_select_.active) PaintObjectSelect(dc);
		if (patch_.active) PaintPatch(dc);
		PaintMagnetic(dc);
		PaintGrid(dc, vp, tl, wxSize(dw, dh));
		if (view_.extras) {
			PaintMoveControls(dc);
			if (view_.selection_edges && !IsQuickMask() && !quick_select_.active &&
				opts_->active_tool != ToolId::SelectionBrush) PaintMarchingAnts(dc);
		}

		if (dragging_ && opts_) {
			ToolId t = opts_->active_tool;
			if (t == ToolId::MarqueeRect || t == ToolId::MarqueeEllipse ||
				t == ToolId::MarqueeRow || t == ToolId::MarqueeColumn ||
				t == ToolId::TypeHorizontal || t == ToolId::TypeVertical) {
				RectI rc = DragBounds(wxGetKeyState(WXK_SHIFT));
				wxPoint p0 = DocToScreen({static_cast<float>(rc.x), static_cast<float>(rc.y)});
				wxPoint p1 = DocToScreen({static_cast<float>(rc.Right()), static_cast<float>(rc.Bottom())});
				dc.SetBrush(*wxTRANSPARENT_BRUSH);
				dc.SetPen(wxPen(*wxWHITE, 1, wxPENSTYLE_SHORT_DASH));
				if (t == ToolId::MarqueeEllipse)
					dc.DrawEllipse(wxRect(p0, p1));
				else
					dc.DrawRectangle(wxRect(p0, p1));
			}
			else if (t >= ToolId::ShapeRect && t <= ToolId::ShapeLine) PaintShapePreview(dc);
			else if (t == ToolId::Lasso && lasso_pts_.size() >= 2) {
				dc.SetPen(wxPen(*wxWHITE, 1, wxPENSTYLE_SHORT_DASH));
				for (size_t i = 1; i < lasso_pts_.size(); ++i)
					dc.DrawLine(DocToScreen(lasso_pts_[i - 1]), DocToScreen(lasso_pts_[i]));
			}
		}

		if (poly_lasso_active_ && !lasso_pts_.empty()) {
			dc.SetPen(wxPen(*wxWHITE, 1, wxPENSTYLE_SHORT_DASH));
			for (size_t i = 1; i < lasso_pts_.size(); ++i)
				dc.DrawLine(DocToScreen(lasso_pts_[i - 1]), DocToScreen(lasso_pts_[i]));
			dc.DrawLine(DocToScreen(lasso_pts_.back()), DocToScreen(mouse_doc_));
		}

		if (view_.extras && view_.target_path) {
			PaintPenOverlay(dc);
			PaintPenSelection(dc);
		}
		PaintCropOverlay(dc);
		PaintViewOverlay(dc);
		PaintMeasure(dc);
		PaintBrushSymmetry(dc);
		PaintToolCursor(dc);
		if (!guide_cursor_ && !brush_input_.resizing) PaintSource(dc);
	}
}

void PsCanvasPanel::OnSize(wxSizeEvent& ev) {
	auto size = ViewportRect().GetSize();
	if (doc_ && last_viewport_.IsFullySpecified()) {
		pan_x_ += (size.x - last_viewport_.x) * 0.5;
		pan_y_ += (size.y - last_viewport_.y) * 0.5;
	}
	last_viewport_ = size;
	ClampPan();
	Refresh(false);
	ev.Skip();
}

int PsCanvasPanel::HitTestRectHandles(RectI rc, wxPoint screen_pt, int&) const {
	wxPoint tl = DocToScreen({static_cast<float>(rc.x), static_cast<float>(rc.y)});
	wxPoint br = DocToScreen({static_cast<float>(rc.Right()), static_cast<float>(rc.Bottom())});
	wxRect sr(tl, br);
	wxPoint handles[8] = {
		{sr.x, sr.y}, {sr.x + sr.width / 2, sr.y}, {sr.GetRight(), sr.y},
		{sr.GetRight(), sr.y + sr.height / 2}, {sr.GetRight(), sr.GetBottom()},
		{sr.x + sr.width / 2, sr.GetBottom()}, {sr.x, sr.GetBottom()}, {sr.x, sr.y + sr.height / 2}
	};
	for (int i = 0; i < 8; ++i) {
		if (std::abs(screen_pt.x - handles[i].x) <= 7 && std::abs(screen_pt.y - handles[i].y) <= 7)
			return i;
	}
	if (sr.Contains(screen_pt)) return 8;
	return -1;
}

void PsCanvasPanel::OnMouseDown(wxMouseEvent& ev) {
	if (HasCapture()) return;
	SetFocus();
	if (!doc_ || !opts_) return;
	if (mouse_inside_) InvalidateCursor(mouse_screen_);
	mouse_inside_ = true;
	mouse_screen_ = ev.GetPosition();
	mouse_doc_ = ScreenToDoc(mouse_screen_);
	InvalidateCursor(mouse_screen_);

	// Space+drag or Hand tool => Pan
	if (BeginViewDrag(ev)) return;
	if (space_down_ || (!xform_.active && opts_->active_tool == ToolId::Hand)) {
		panning_ = true;
		pan_start_mouse_ = mouse_screen_;
		pan_start_x_ = pan_x_;
		pan_start_y_ = pan_y_;
		CaptureMouse();
		return;
	}

	if (!xform_.active && view_.extras && opts_->active_tool == ToolId::Move && opts_->show_transform_controls) {
		auto bounds = MoveControlBounds();
		int cursor = 0;
		int handle = bounds.Empty() ? -1 : HitTestRectHandles(bounds, mouse_screen_, cursor);
		if (handle >= 0 && handle < 8 && !BeginFreeTransform()) return;
	}
	if (xform_.active) {
		TransformPointerDown(ev);
		return;
	}

	// Crop interaction
	if (opts_->active_tool == ToolId::Crop) {
		StartCropDrag(ev);
		return;
	}

	ToolId t = opts_->active_tool;
	if (IsQuickMask() && !IsQuickMaskTool(t)) SetQuickMask(false, false);
	if (IsPenSubtool(t)) { PenDown(ev); return; }
	if (t == ToolId::MagneticLasso) { MagneticDown(ev); return; }
	if (t == ToolId::QuickSelection || t == ToolId::SelectionBrush) { StartQuickSelect(ev); return; }
	if (t == ToolId::ObjectSelection) { StartObjectSelect(ev); return; }
	if (IsMeasureTool(t) || (t == ToolId::Eyedropper && ev.ShiftDown())) { BeginMeasure(ev); return; }
	if (t == ToolId::Gradient) { StartGradient(ev); return; }
	if (t == ToolId::Frame) { StartFrame(ev); return; }
	if (IsPaintTool(t)) { BeginPaint(ev); return; }

	// A modifier pressed during the drag changes the geometry, not the operation.
	if (!poly_lasso_active_) drag_selection_op_ = SelectionModifier(ev, opts_->sel_op);
	if (t == ToolId::Patch || t == ToolId::RedEye) { StartPatch(ev); return; }
	selection_from_center_ = false;
	if ((IsMarquee(t) || t == ToolId::Lasso) && doc_->selection.active &&
		drag_selection_op_ == SelectionOp::Replace && !ev.CmdDown() && !IsQuickMask() &&
		doc_->selection.Sample(int(std::floor(mouse_doc_.x)), int(std::floor(mouse_doc_.y))) >= 128) {
		moving_selection_ = true;
		selection_offset_ = {};
		drag_start_doc_ = mouse_doc_;
		CaptureMouse();
		return;
	}

	// Eyedropper
	if (t == ToolId::Eyedropper || (ev.AltDown() && (t == ToolId::Brush || t == ToolId::Pencil || t == ToolId::PaintBucket))) {
		eyedropper_active_ = true;
		eyedropper_sample_ = doc_->SampleColor(static_cast<int>(mouse_doc_.x), static_cast<int>(mouse_doc_.y),
			opts_->eyedropper_radius, opts_->eyedropper_all_layers);
		if (!eyedropper_sample_.a) {
			if (ev.LeftDown()) eyedropper_active_ = false;
			return;
		}
		eyedropper_sample_.a = 255;
		if (ev.AltDown() && t == ToolId::Eyedropper) opts_->bg = eyedropper_sample_;
		else opts_->fg = eyedropper_sample_;
		if (cb_.on_color_changed) cb_.on_color_changed();
		CaptureMouse();
		Refresh(false);
		return;
	}

	bool basic_brush = t == ToolId::Brush || t == ToolId::Pencil || t == ToolId::Eraser;
	bool painting_mask = IsQuickMask() || EditingChannel();
	PointF start = mouse_doc_;
	bool straight = basic_brush && ev.ShiftDown() && brush_endpoint_ && brush_endpoint_->tool == t &&
		brush_endpoint_->mask == (painting_mask || doc_->editing_mask) && doc_->ActiveLayer() &&
		brush_endpoint_->layer_id == doc_->ActiveLayer()->id && brush_endpoint_->history == doc_->history_index;
	if (straight) start = brush_endpoint_->point;
	if (painting_mask && basic_brush) {
		auto brush = BrushForPointer(ev);
		MaskStroke(start, true, false, &brush);
		if (straight) MaskStroke(mouse_doc_, false);
		BeginBrushDynamics(ev);
		CaptureMouse();
		return;
	}

	// Move tool
	if (t == ToolId::Move) {
		PickMoveLayer(ev);
		MoveControlBounds();
		if (!move_target_.indices.empty() || move_toggle_index_ >= 0) {
			moving_layer_ = true;
			PrepareSnap();
			drag_start_doc_ = mouse_doc_;
			CaptureMouse();
		}
		return;
	}

	// Magic Wand
	if (t == ToolId::MagicWand) {
		doc_->MagicWandSelect(static_cast<int>(mouse_doc_.x), static_cast<int>(mouse_doc_.y),
			opts_->wand_tolerance, opts_->wand_contiguous, opts_->sel_antialias,
			opts_->wand_all_layers, drag_selection_op_);
		RebuildSelectionOutline();
		if (cb_.on_document_changed) cb_.on_document_changed();
		Refresh(false);
		return;
	}

	// Paint Bucket
	if (t == ToolId::PaintBucket) {
		if (IsQuickMask() || EditingChannel()) { ApplyMaskFill(); return; }
		doc_->PaintBucket(static_cast<int>(mouse_doc_.x), static_cast<int>(mouse_doc_.y),
			opts_->fg, opts_->fill_tolerance, opts_->fill_contiguous, opts_->fill_antialias,
			opts_->fill_all_layers, opts_->fill_opacity);
		RebuildComposite();
		if (cb_.on_document_changed) cb_.on_document_changed();
		return;
	}

	// Magic Eraser
	if (t == ToolId::MagicEraser) {
		doc_->MagicEraser(static_cast<int>(mouse_doc_.x), static_cast<int>(mouse_doc_.y),
			opts_->fill_tolerance, opts_->fill_contiguous, opts_->fill_antialias, opts_->fill_opacity);
		RebuildComposite();
		if (cb_.on_document_changed) cb_.on_document_changed();
		return;
	}

	// Polygonal Lasso
	if (t == ToolId::LassoPolygon) {
		if (!poly_lasso_active_) {
			poly_lasso_active_ = true;
			lasso_pts_.clear();
			lasso_pts_.push_back(mouse_doc_);
		}
		else {
			wxPoint first_scr = DocToScreen(lasso_pts_.front());
			if (lasso_pts_.size() >= 3 && std::hypot(mouse_screen_.x - first_scr.x, mouse_screen_.y - first_scr.y) < 10.0) {
				doc_->selection.SetPolygon(lasso_pts_, drag_selection_op_, opts_->sel_feather, opts_->sel_antialias);
				doc_->PushHistory("Polygonal Lasso");
				poly_lasso_active_ = false;
				lasso_pts_.clear();
				RebuildSelectionOutline();
				if (cb_.on_document_changed) cb_.on_document_changed();
			}
			else {
				lasso_pts_.push_back(mouse_doc_);
			}
		}
		Refresh(false);
		return;
	}

	if (t == ToolId::PathSelect) {
		// Pick the nearest point on a flattened segment in screen coordinates.
		double best = FromDIP(7);
		int hit = -1;
		for (size_t i = 0; i < doc_->paths.size(); ++i) {
			auto const& path = doc_->paths[i];
			auto points = path.Flatten(16);
			if (path.closed && !points.empty()) points.push_back(points.front());
			for (size_t j = 0; j < points.size(); ++j) {
				auto a = DocToScreen(points[j ? j - 1 : j]);
				auto delta = DocToScreen(points[j]) - a;
				auto p = mouse_screen_ - a;
				double dx = delta.x, dy = delta.y;
				double f = std::clamp((p.x * dx + p.y * dy) / std::max(1.0, dx*dx + dy*dy), 0.0, 1.0);
				double distance = std::hypot(p.x - f*dx, p.y - f*dy);
				if (distance < best) { hit = static_cast<int>(i); best = distance; }
			}
		}
		doc_->active_path = hit;
		if (cb_.on_document_changed) cb_.on_document_changed();
		Refresh(false);
		if (hit < 0) return;
	}

	// Pen Tool
	if (t == ToolId::Pen) {
		if (doc_->active_path < 0 || doc_->active_path >= static_cast<int>(doc_->paths.size()) ||
			doc_->paths[doc_->active_path].closed) {
			std::string name = from_wx(_("Work Path"));
			if (!doc_->paths.empty()) name += " " + std::to_string(doc_->paths.size() + 1);
			doc_->paths.push_back(VectorPath{name, {}, false});
			doc_->active_path = static_cast<int>(doc_->paths.size()) - 1;
		}
		auto& path = doc_->paths[static_cast<size_t>(doc_->active_path)];
		if (path.anchors.size() >= 2) {
			wxPoint first_scr = DocToScreen(path.anchors.front().pt);
			if (std::hypot(mouse_screen_.x - first_scr.x, mouse_screen_.y - first_scr.y) < 10.0) {
				path.closed = true;
				doc_->PushHistory("Close Path");
				if (cb_.on_document_changed) cb_.on_document_changed();
				Refresh(false);
				return;
			}
		}
		PathAnchor a;
		a.pt = mouse_doc_;
		path.anchors.push_back(a);
		pen_dragging_handle_ = true;
		CaptureMouse();
		Refresh(false);
		return;
	}

	// Clone Stamp Alt+Click sets source
	if (t == ToolId::CloneStamp && ev.AltDown()) {
		clone_src_ = mouse_doc_;
		clone_offset_.reset();
		Refresh(false);
		return;
	}

	if (HasBrushCursor(t)) {
		auto brush = BrushForPointer(ev);
		if (basic_brush) {
			doc_->BeginBrushStroke(start, opts_->fg, brush, t == ToolId::Eraser);
		}
		else if (t == ToolId::CloneStamp) {
			if (!clone_src_) return;
			doc_->BeginCloneStroke(mouse_doc_, CloneSample(), brush, opts_->clone_all_layers);
			if (doc_->stroke.active) clone_offset_ = doc_->stroke.clone_offset;
		}
		else if (t == ToolId::SpotHeal) doc_->BeginHealStroke(mouse_doc_, brush);
		else if (t == ToolId::HistoryBrush) doc_->BeginHistoryStroke(mouse_doc_, brush);
		else {
			RetouchKind kind = RetouchKind::Blur;
			if (t == ToolId::Sharpen) kind = RetouchKind::Sharpen;
			else if (t == ToolId::Smudge) kind = RetouchKind::Smudge;
			else if (t == ToolId::AdjustmentBrush) kind = opts_->adjustment;
			else if (t == ToolId::Dodge) kind = RetouchKind::Dodge;
			else if (t == ToolId::Burn) kind = RetouchKind::Burn;
			else if (t == ToolId::Sponge) kind = ev.AltDown() ? RetouchKind::SpongeSaturate : RetouchKind::SpongeDesaturate;
			doc_->BeginRetouchStroke(mouse_doc_, kind, opts_->tone_range, opts_->retouch_strength, brush);
		}
		if (!doc_->stroke.active) return;
		UpdateStrokeDisplay(doc_->stroke.dirty_rect);
		if (straight) UpdateStrokeDisplay(doc_->ContinueStroke(mouse_doc_));
		BeginBrushDynamics(ev);
		dragging_ = true;
		CaptureMouse();
		return;
	}

	// Marquee / Lasso / Shape / Paragraph type drag start
	dragging_ = true;
	drag_start_doc_ = mouse_doc_;
	drag_cur_doc_ = mouse_doc_;
	if (t == ToolId::Lasso) {
		lasso_pts_.clear();
		lasso_pts_.push_back(mouse_doc_);
	}
	CaptureMouse();
	Refresh(false);
}

void PsCanvasPanel::RefreshGuideCursor(bool ctrl) {
	if (HasCapture() || space_down_ || xform_.active || !mouse_inside_) return;
	bool vertical = false;
	if (HitGuide(mouse_screen_, vertical, ctrl) >= 0) {
		SetCursor(wxCursor(vertical ? wxCURSOR_SIZEWE : wxCURSOR_SIZENS));
		guide_cursor_ = true;
	}
	else if (guide_cursor_) {
		SetCursor(wxNullCursor);
		guide_cursor_ = false;
	}
}

void PsCanvasPanel::OnMouseMove(wxMouseEvent& ev) {
	if (brush_input_.resizing) { DragBrushResize(ev); return; }
	// Capture can produce a final hover at the physical mouse position with
	// no button down. Only stroke or drag while the initiating button is down.
	if ((dragging_ || moving_layer_ || moving_selection_ || xform_handle_ >= 0 || pen_dragging_handle_ ||
		mask_paint_ || pen_.active || paint_.active || quick_select_.active || object_select_.active || patch_.active ||
		measure_drag_.active || gradient_drag_ || frame_.active || view_drag_ != ViewDrag::None) &&
		!ev.LeftIsDown() && !ev.LeftUp()) return;
	if (mouse_inside_) InvalidateCursor(mouse_screen_);
	mouse_inside_ = true;
	mouse_screen_ = ev.GetPosition();
	mouse_doc_ = ScreenToDoc(mouse_screen_);
	InvalidateCursor(mouse_screen_);

	if (cb_.on_cursor_moved && doc_)
		cb_.on_cursor_moved(static_cast<int>(std::floor(mouse_doc_.x)), static_cast<int>(std::floor(mouse_doc_.y)));

	if (view_drag_ != ViewDrag::None) {
		MoveViewDrag(ev);
		return;
	}
	if (paint_.active) { DragPaint(ev); return; }
	if (pen_.active) { PenMove(ev); return; }
	if (quick_select_.active) { DragQuickSelect(ev); return; }
	if (object_select_.active) { DragObjectSelect(ev); return; }
	if (patch_.active) { DragPatch(ev); return; }
	if (measure_drag_.active) { MoveMeasure(ev); return; }
	if (gradient_drag_) { DragGradient(ev); return; }
	if (frame_.active) { DragFrame(ev); return; }
	if (moving_selection_) {
		selection_offset_ = {wxRound(mouse_doc_.x - drag_start_doc_.x), wxRound(mouse_doc_.y - drag_start_doc_.y)};
		if (ev.ShiftDown()) {
			if (std::abs(selection_offset_.x) > std::abs(selection_offset_.y)) selection_offset_.y = 0;
			else selection_offset_.x = 0;
		}
		Refresh(false);
		return;
	}
	if (mask_paint_) {
		UpdateBrushDynamics(ev);
		MaskStroke(SmoothBrushPoint(mouse_doc_, ev.LeftUp()), false);
		return;
	}
	RefreshGuideCursor(ev.CmdDown());

	if (panning_) {
		pan_x_ = pan_start_x_ + (mouse_screen_.x - pan_start_mouse_.x);
		pan_y_ = pan_start_y_ + (mouse_screen_.y - pan_start_mouse_.y);
		ClampPan();
		Refresh(false);
		return;
	}

	if (eyedropper_active_ && doc_) {
		eyedropper_sample_ = doc_->SampleColor(static_cast<int>(mouse_doc_.x), static_cast<int>(mouse_doc_.y),
			opts_->eyedropper_radius, opts_->eyedropper_all_layers);
		if (!eyedropper_sample_.a) {
			if (ev.LeftDown()) eyedropper_active_ = false;
			return;
		}
		eyedropper_sample_.a = 255;
		if (ev.AltDown() && opts_->active_tool == ToolId::Eyedropper) opts_->bg = eyedropper_sample_;
		else opts_->fg = eyedropper_sample_;
		if (cb_.on_color_changed) cb_.on_color_changed();
		return;
	}

	if (xform_.active) {
		TransformMotion(ev);
		return;
	}

	if (doc_ && opts_ && opts_->active_tool == ToolId::Frame && !guide_cursor_ && !space_down_) {
		DragFrame(ev);
		return;
	}
	if (doc_ && opts_ && IsMeasureTool(opts_->active_tool) && !guide_cursor_ && !space_down_) {
		MoveMeasure(ev);
		return;
	}
	if (doc_ && opts_ && opts_->active_tool == ToolId::Crop && !guide_cursor_) {
		DragCrop(ev);
		return;
	}

	if (moving_layer_ && doc_ && !move_target_.indices.empty()) {
		int dx = static_cast<int>(std::lround(mouse_doc_.x - drag_start_doc_.x));
		int dy = static_cast<int>(std::lround(mouse_doc_.y - drag_start_doc_.y));
		if (ev.ShiftDown()) {
			if (std::abs(dx) >= std::abs(dy)) dy = 0;
			else dx = 0;
		}
		SnapLayer(dx, dy, ev.ControlDown());
		MoveLayers(dx, dy);
		return;
	}

	if (pen_dragging_handle_ && doc_ && doc_->active_path >= 0 && doc_->active_path < static_cast<int>(doc_->paths.size())) {
		auto& path = doc_->paths[static_cast<size_t>(doc_->active_path)];
		if (!path.anchors.empty()) {
			auto& a = path.anchors.back();
			float dx = mouse_doc_.x - a.pt.x;
			float dy = mouse_doc_.y - a.pt.y;
			if (std::hypot(dx, dy) > 2.f) {
				a.has_out = a.has_in = true;
				a.out_ctrl = mouse_doc_;
				a.in_ctrl = {a.pt.x - dx, a.pt.y - dy};
			}
			Refresh(false);
		}
		return;
	}

	if (dragging_ && doc_) {
		if (doc_->stroke.active) {
			UpdateBrushDynamics(ev);
			auto dirty = doc_->ContinueStroke(SmoothBrushPoint(mouse_doc_, ev.LeftUp()));
			if (!dirty.Empty()) UpdateStrokeDisplay(dirty);
			return;
		}
		if (opts_ && opts_->active_tool == ToolId::PathSelect && doc_->active_path >= 0 &&
			doc_->active_path < static_cast<int>(doc_->paths.size())) {
			auto move = [&](PointF& p) {
				p.x += mouse_doc_.x - drag_cur_doc_.x;
				p.y += mouse_doc_.y - drag_cur_doc_.y;
			};
			for (auto& anchor : doc_->paths[doc_->active_path].anchors) {
				move(anchor.pt);
				if (anchor.has_in) move(anchor.in_ctrl);
				if (anchor.has_out) move(anchor.out_ctrl);
			}
		}
		if (opts_ && (IsMarquee(opts_->active_tool) || (opts_->active_tool >= ToolId::ShapeRect && opts_->active_tool <= ToolId::ShapeLine))) {
			selection_from_center_ = ev.AltDown() && drag_selection_op_ != SelectionOp::Subtract &&
				drag_selection_op_ != SelectionOp::Intersect;
			if (space_down_) {
				drag_start_doc_.x += mouse_doc_.x - drag_cur_doc_.x;
				drag_start_doc_.y += mouse_doc_.y - drag_cur_doc_.y;
			}
		}
		drag_cur_doc_ = mouse_doc_;
		if (opts_ && opts_->active_tool == ToolId::Lasso) {
			if (lasso_pts_.empty() || std::hypot(mouse_doc_.x - lasso_pts_.back().x, mouse_doc_.y - lasso_pts_.back().y) > 2.f)
				lasso_pts_.push_back(mouse_doc_);
		}
		Refresh(false);
		return;
	}

	if (poly_lasso_active_) Refresh(false);
	if (magnetic_.active) MagneticMove(ev);
}

void PsCanvasPanel::OnMouseUp(wxMouseEvent& ev) {
	if (view_drag_ != ViewDrag::None) {
		EndViewDrag(ev);
		return;
	}
	if (brush_input_.resizing) return;
	if (paint_.active) { DragPaint(ev); EndPaint(false); return; }
	if (pen_.active) { PenMove(ev); EndPen(false); return; }
	if (quick_select_.active) { DragQuickSelect(ev); EndQuickSelect(false); return; }
	if (object_select_.active) { DragObjectSelect(ev); EndObjectSelect(false); return; }
	if (patch_.active) { DragPatch(ev); EndPatch(false); return; }
	if (measure_drag_.active) { MoveMeasure(ev); EndMeasure(false); return; }
	if (gradient_drag_) { DragGradient(ev); EndGradient(false); return; }
	if (frame_.active) { DragFrame(ev); EndFrame(false); return; }
	if (crop_active_ && crop_handle_ >= 0) { DragCrop(ev); return; }
	bool brush = doc_ && (doc_->stroke.active || mask_paint_);
	if (brush || moving_selection_ || (ev.GetPosition() != mouse_screen_ && (dragging_ || moving_layer_ || pen_dragging_handle_)))
		OnMouseMove(ev);
	if (brush) EndBrushDynamics();
	if (HasCapture()) ReleaseMouse();
	if (moving_selection_) {
		moving_selection_ = false;
		MoveSelection(selection_offset_.x, selection_offset_.y);
		Refresh(false);
		return;
	}
	if (mask_paint_) {
		auto end = mask_paint_->stroke.last_pos;
		FinishMaskStroke();
		if (auto *layer = doc_->ActiveLayer())
			brush_endpoint_ = StrokeEndpoint{end, layer->id, doc_->history_index, opts_->active_tool, true};
		return;
	}
	if (panning_) { panning_ = false; return; }
	if (eyedropper_active_) { eyedropper_active_ = false; Refresh(false); return; }
	if (xform_.active && xform_handle_ >= 0) {
		if (ev.GetPosition() != mouse_screen_) {
			mouse_screen_ = ev.GetPosition();
			mouse_doc_ = ScreenToDoc(mouse_screen_);
			TransformMotion(ev);
		}
		EndTransformDrag();
		return;
	}

	if (pen_dragging_handle_) {
		pen_dragging_handle_ = false;
		if (doc_) doc_->PushHistory("Pen Anchor");
		if (cb_.on_document_changed) cb_.on_document_changed();
		Refresh(false);
		return;
	}

	if (moving_layer_) { EndLayerMove(false); return; }

	if (!dragging_ || !doc_ || !opts_) return;
	dragging_ = false;

	ToolId t = opts_->active_tool;
	if (doc_->stroke.active) {
		if (doc_->stroke.is_clone && !opts_->clone_aligned) {
			InvalidateCursor(mouse_screen_);
			clone_offset_.reset();
			InvalidateCursor(mouse_screen_);
		}
		doc_->EndStroke(from_wx(ToolDisplayName(t)));
		if (auto *layer = doc_->ActiveLayer()) {
			brush_endpoint_ = StrokeEndpoint{doc_->stroke.last_pos, layer->id, doc_->history_index, t, doc_->editing_mask};
			if (doc_->stroke.on_mask && layer->adjustment.kind == AdjustmentKind::Gradient &&
				layer->adjustment.values[11] && !layer->adjustment.values[9]) RebuildComposite();
		}
		if (cb_.on_document_changed) cb_.on_document_changed();
		return;
	}
	if (t == ToolId::TypeHorizontal || t == ToolId::TypeVertical) {
		drag_cur_doc_ = ScreenToDoc(ev.GetPosition());
		auto rect = DragBounds(ev.ShiftDown());
		if ((t == ToolId::TypeVertical ? rect.h : rect.w) * zoom_ < FromDIP(5)) rect = {};
		else {
			rect.w = std::max(1, rect.w);
			rect.h = std::max(1, rect.h);
		}
		Refresh(false);
		if (PlaceType(this, *doc_, *opts_, drag_start_doc_, rect, ev.ShiftDown())) {
			if (cb_.on_color_changed) cb_.on_color_changed();
			RebuildComposite();
			if (cb_.on_document_changed) cb_.on_document_changed();
		}
		return;
	}

	SelectionOp op = drag_selection_op_;
	if (t == ToolId::PathSelect) {
		if (drag_start_doc_.x != drag_cur_doc_.x || drag_start_doc_.y != drag_cur_doc_.y) {
			doc_->PushHistory("Move Path");
			if (cb_.on_document_changed) cb_.on_document_changed();
		}
	}
	else if (IsMarquee(t)) {
		RectI rc = DragBounds(ev.ShiftDown());
		if (rc.Empty() || ((t == ToolId::MarqueeRect || t == ToolId::MarqueeEllipse) && opts_->marquee_style != 2 && rc.w < 2 && rc.h < 2)) {
			doc_->Deselect();
		}
		else {
			if (t == ToolId::MarqueeEllipse) doc_->selection.SetEllipse(rc, op, opts_->sel_feather, opts_->sel_antialias);
			else doc_->selection.SetRect(rc, op, opts_->sel_feather);
			if (t == ToolId::MarqueeRow) doc_->PushHistory("Single Row Marquee");
			else if (t == ToolId::MarqueeColumn) doc_->PushHistory("Single Column Marquee");
			else doc_->PushHistory(t == ToolId::MarqueeRect ? "Rectangular Marquee" : "Elliptical Marquee");
		}
		RebuildSelectionOutline();
		if (cb_.on_document_changed) cb_.on_document_changed();
	}
	else if (t == ToolId::Lasso) {
		if (lasso_pts_.size() >= 3) {
			doc_->selection.SetPolygon(lasso_pts_, op, opts_->sel_feather, opts_->sel_antialias);
			doc_->PushHistory("Lasso");
			RebuildSelectionOutline();
			if (cb_.on_document_changed) cb_.on_document_changed();
		}
		lasso_pts_.clear();
	}
	else if (t >= ToolId::ShapeRect && t <= ToolId::ShapeLine) CommitShape(ev);
	Refresh(false);
}

void PsCanvasPanel::OnMouseDClick(wxMouseEvent& ev) {
	if (!doc_) return;
	if (show_rulers_ && !ViewportRect().Contains(ev.GetPosition())) {
		if (!view_.locked) HandleViewCommand(ViewNewGuide, this, *this, *doc_, cb_.on_document_changed);
		return;
	}
	if (EditGuideAt(ev.GetPosition(), ev.CmdDown())) return;
	if (crop_active_) { CommitCrop(); return; }
	if (xform_.active) { CommitFreeTransform(); return; }
	if (CanFramePlace() && cb_.on_command) { cb_.on_command(ID_FILE_PLACE); return; }
	if (opts_->active_tool == ToolId::MagneticLasso) { MagneticDown(ev); return; }
	if (opts_->active_tool == ToolId::Gradient && EditableGradient() && cb_.on_command) {
		cb_.on_command(ID_EDIT_ADJUSTMENT_LAYER);
		return;
	}
	if (opts_->active_tool == ToolId::Hand) { FitToWindow(); return; }
	if (opts_->active_tool == ToolId::Zoom) { Zoom100(); return; }
	if (poly_lasso_active_ && lasso_pts_.size() >= 3) {
		doc_->selection.SetPolygon(lasso_pts_, drag_selection_op_, opts_->sel_feather, opts_->sel_antialias);
		doc_->PushHistory("Polygonal Lasso");
		poly_lasso_active_ = false;
		lasso_pts_.clear();
		RebuildSelectionOutline();
		if (cb_.on_document_changed) cb_.on_document_changed();
		Refresh(false);
	}
}

void PsCanvasPanel::OnRightDown(wxMouseEvent& ev) {
	if (view_drag_ != ViewDrag::None) { CancelViewDrag(); return; }
	if (object_select_.active) { EndObjectSelect(true); return; }
	if (patch_.active) { EndPatch(true); return; }
	if (measure_drag_.active) { EndMeasure(true); return; }
	if (moving_layer_) { EndLayerMove(true); return; }
	if (xform_.active) {
		if (!HasCapture()) ShowTransformMenu(ev.GetPosition());
		return;
	}
	if (!doc_ || !opts_ || HasCapture()) return;
	SetFocus();
	if (poly_lasso_active_) {
		poly_lasso_active_ = false;
		lasso_pts_.clear();
		Refresh(false);
		return;
	}
	if (magnetic_.active) { MagneticBack(); return; }
	if (ShowViewMenu(ev.GetPosition())) return;
	if (IsMeasureTool(opts_->active_tool)) { MeasureMenu(ev.GetPosition()); return; }
	if (HasBrushCursor(opts_->active_tool) && !ev.ShiftDown()) {
		if (ev.AltDown()) BeginBrushResize(ev);
		else if (cb_.on_brush_picker) cb_.on_brush_picker(ClientToScreen(ev.GetPosition()));
		return;
	}
	ShowToolContextMenu(ev.GetPosition());
}

void PsCanvasPanel::OnMiddleDown(wxMouseEvent& ev) {
	if (HasCapture()) return;
	SetFocus();
	panning_ = true;
	pan_start_mouse_ = ev.GetPosition();
	pan_start_x_ = pan_x_;
	pan_start_y_ = pan_y_;
	CaptureMouse();
}

void PsCanvasPanel::OnMiddleUp(wxMouseEvent&) {
	if (panning_) {
		panning_ = false;
		if (HasCapture()) ReleaseMouse();
	}
}

void PsCanvasPanel::OnMouseWheel(wxMouseEvent& ev) {
	if (!doc_ || HasCapture() || view_drag_ != ViewDrag::None) return;
	int rot = ev.GetWheelRotation();
	if (rot == 0) return;
	double steps = double(rot) / std::max(1, ev.GetWheelDelta());
	wxPoint pos = ev.GetPosition();
	if (ev.AltDown() || ev.ControlDown()) {
		SetZoom(zoom_ * std::pow(1.15, steps), &pos);
	}
	else {
		if (ev.GetWheelAxis() == wxMOUSE_WHEEL_HORIZONTAL) pan_x_ -= steps * 60.0;
		else if (ev.ShiftDown()) pan_x_ += steps * 60.0;
		else pan_y_ += steps * 60.0;
		ClampPan();
		Refresh(false);
	}
	mouse_doc_ = ScreenToDoc(pos);
}

void PsCanvasPanel::OnMouseLeave(wxMouseEvent&) {
	InvalidateCursor(mouse_screen_);
	mouse_inside_ = false;
	if (guide_cursor_ && !HasCapture()) {
		guide_cursor_ = false;
		SetCursor(wxNullCursor);
	}
}

bool PsCanvasPanel::HandleKeyDown(wxKeyEvent& ev) {
	int key = ev.GetKeyCode();
	if (HandleViewKey(ev) || PenKey(ev) || MagneticKey(ev) || FrameKey(ev) || HandleCropKey(ev)) return true;
	if (!xform_.active && MeasureKey(ev)) return true;
	if (key == WXK_CONTROL) {
		RefreshGuideCursor(true);
		InvalidateCursor(mouse_screen_);
	}
	if ((key == WXK_SHIFT || key == WXK_ALT) && dragging_ && !doc_->stroke.active) {
		if (key == WXK_ALT && IsMarquee(opts_->active_tool)) selection_from_center_ = true;
		Refresh(false);
	}
	if (HasCapture()) {
		if (key == WXK_ESCAPE || (ev.CmdDown() && key == 'Z')) {
			if (gradient_drag_) EndGradient(true);
			else if (paint_.active) EndPaint(true);
			else if (brush_input_.resizing) EndBrushResize(true);
			else if (quick_select_.active) EndQuickSelect(true);
			else if (object_select_.active) EndObjectSelect(true);
			else if (patch_.active) EndPatch(true);
			else if (measure_drag_.active) EndMeasure(true);
			else if (moving_layer_) EndLayerMove(true);
			else if (crop_handle_ >= 0) {
				crop_rect_ = crop_orig_rect_;
				crop_handle_ = -1;
				ClearSmartGuides();
				ReleaseMouse();
				Refresh(false);
			}
			else if (moving_selection_ || (dragging_ && !doc_->stroke.active && opts_->active_tool != ToolId::PathSelect)) {
				moving_selection_ = dragging_ = false;
				lasso_pts_.clear();
				ReleaseMouse();
				Refresh(false);
			}
			return true;
		}
		bool shape = opts_->active_tool >= ToolId::ShapeRect && opts_->active_tool <= ToolId::ShapeLine;
		if (key != WXK_SPACE || !dragging_ || (!shape && !IsMarquee(opts_->active_tool))) return false;
	}
	if (key == WXK_SPACE) {
		SetFocus();
		space_down_ = true;
		SetCursor(wxCursor(wxCURSOR_HAND));
		return true;
	}
	if (key == WXK_RETURN || key == WXK_NUMPAD_ENTER) {
		if (xform_.active) { CommitFreeTransform(); return true; }
		if (crop_active_) { CommitCrop(); return true; }
		if (ev.ControlDown() && doc_ && doc_->active_path >= 0) {
			doc_->LoadPathAsSelection(doc_->active_path, SelectionOp::Replace, 0);
			RebuildSelectionOutline();
			if (cb_.on_document_changed) cb_.on_document_changed();
			Refresh(false);
			return true;
		}
	}
	if (key == WXK_ESCAPE) {
		if (xform_.active) { CancelFreeTransform(); return true; }
		if (crop_active_) { CancelCrop(); return true; }
		if (poly_lasso_active_) { poly_lasso_active_ = false; lasso_pts_.clear(); Refresh(false); return true; }
	}
	if (poly_lasso_active_ && (key == WXK_DELETE || key == WXK_BACK)) {
		if (!lasso_pts_.empty()) lasso_pts_.pop_back();
		poly_lasso_active_ = !lasso_pts_.empty();
		Refresh(false);
		return true;
	}
	// Nudge by one pixel, or ten with Shift.
	if (doc_ && (key == WXK_LEFT || key == WXK_RIGHT || key == WXK_UP || key == WXK_DOWN)) {
		int step = ev.ShiftDown() ? 10 : 1;
		if (xform_.active) {
			if (key == WXK_LEFT || key == WXK_RIGHT)
				SetTransformField(TransformField::X, xform_.pivot.x + (key == WXK_LEFT ? -step : step));
			else
				SetTransformField(TransformField::Y, xform_.pivot.y + (key == WXK_UP ? -step : step));
			return true;
		}
		ToolId t = opts_->active_tool;
		if (doc_->selection.active && !ev.CmdDown() && (IsMarquee(t) || t == ToolId::Lasso ||
			t == ToolId::LassoPolygon || t == ToolId::MagneticLasso || t == ToolId::MagicWand || t == ToolId::QuickSelection ||
			t == ToolId::SelectionBrush || t == ToolId::ObjectSelection || t == ToolId::Patch)) {
			int dx = key == WXK_LEFT ? -step : key == WXK_RIGHT ? step : 0;
			int dy = key == WXK_UP ? -step : key == WXK_DOWN ? step : 0;
			MoveSelection(dx, dy);
			return true;
		}
		MoveControlBounds();
		if (!move_target_.indices.empty()) {
			moving_layer_ = true;
			MoveLayers((int(key == WXK_RIGHT) - int(key == WXK_LEFT)) * step,
				(int(key == WXK_DOWN) - int(key == WXK_UP)) * step);
			EndLayerMove(false, true);
			return true;
		}
	}
	return false;
}

void PsCanvasPanel::HandleKeyUp(wxKeyEvent& ev) {
	if (ev.GetKeyCode() == WXK_CONTROL) {
		RefreshGuideCursor(false);
		InvalidateCursor(mouse_screen_);
	}
	if ((ev.GetKeyCode() == WXK_SHIFT || ev.GetKeyCode() == WXK_ALT) && dragging_ && !doc_->stroke.active) {
		if (ev.GetKeyCode() == WXK_ALT) selection_from_center_ = false;
		Refresh(false);
	}
	if (ev.GetKeyCode() == WXK_SPACE) {
		space_down_ = false;
		SetCursor(wxNullCursor);
	}
}

} // namespace image_editor::ui
