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
#include "compat.h"
#include "image_editor_content_scale.h"
#include "image_editor_dialogs.h"

#include <algorithm>
#include <cmath>
#include <numbers>

#include <wx/dc.h>
#include <wx/dcmemory.h>
#include <wx/menu.h>
#include <wx/msgdlg.h>

namespace image_editor::ui {
namespace {

constexpr float radians = std::numbers::pi_v<float> / 180;
constexpr int move_box = 8, rotate_box = 9, move_pivot = 10, warp_surface = 11, first_node = 12;
constexpr PointF handles[] = {
	{0, 0}, {.5f, 0}, {1, 0}, {1, .5f}, {1, 1}, {.5f, 1}, {0, 1}, {0, .5f}
};

PointF operator+(PointF a, PointF b) { return {a.x + b.x, a.y + b.y}; }
PointF operator-(PointF a, PointF b) { return {a.x - b.x, a.y - b.y}; }
PointF operator*(PointF a, float factor) { return {a.x * factor, a.y * factor}; }
float Dot(PointF a, PointF b) { return a.x * b.x + a.y * b.y; }
bool Near(PointF a, PointF b) { return std::abs(a.x - b.x) < .0005f && std::abs(a.y - b.y) < .0005f; }

PointF Rotate(PointF p, float degrees) {
	float c = std::cos(degrees * radians), s = std::sin(degrees * radians);
	if (std::abs(c) < 1e-6f) c = 0;
	if (std::abs(s) < 1e-6f) s = 0;
	return {p.x * c - p.y * s, p.x * s + p.y * c};
}

TransformGeometry RectangleGeometry(RectI r) {
	TransformGeometry result;
	result.corners = {{{float(r.x), float(r.y)}, {float(r.Right()), float(r.y)},
		{float(r.Right()), float(r.Bottom())}, {float(r.x), float(r.Bottom())}}};
	return result;
}

bool SameGeometry(TransformGeometry const& a, TransformGeometry const& b) {
	return a.grid_x == b.grid_x && a.grid_y == b.grid_y && a.sharp == b.sharp &&
		std::equal(a.corners.begin(), a.corners.end(), b.corners.begin(), Near) &&
		std::equal(a.grid.begin(), a.grid.end(), b.grid.begin(), b.grid.end(), Near);
}

bool Unchanged(TransformGeometry const& g, TransformGeometry const& original) {
	if (!std::equal(g.corners.begin(), g.corners.end(), original.corners.begin(), Near)) return false;
	size_t i = 0;
	for (float v : g.grid_y)
		for (float u : g.grid_x)
			if (!Near(g.grid[i++], MapTransformPoint(original, u, v))) return false;
	return true;
}

PointF HandlePosition(TransformGeometry const& g, int index) {
	return MapTransformPoint(g, handles[index].x, handles[index].y);
}

void UpdatePivot(FreeTransformSession& state) {
	if (state.anchor >= 0)
		state.pivot = MapTransformPoint(state.geometry, .5f * (state.anchor % 3), .5f * (state.anchor / 3));
}

// All edits refer to the original pixels. Even after a warp, applying an affine
// edit to the base projection and the control points keeps the mesh editable.
template<class F>
void MapSession(FreeTransformSession& state, F map) {
	auto apply = [&](TransformGeometry& g) {
		for (auto& p : g.corners) p = map(p);
		for (auto& p : g.grid) p = map(p);
	};
	apply(state.geometry);
	if (state.puppet) {
		apply(state.pin_base);
		for (auto& pin : state.pins) pin.position = map(pin.position);
	}
	state.pivot = map(state.pivot);
}

void Resize(FreeTransformSession& state, PointF origin, float sx, float sy) {
	MapSession(state, [&](PointF p) {
		PointF local = Rotate(p - origin, -state.angle_deg);
		return origin + Rotate({local.x * sx, local.y * sy}, state.angle_deg);
	});
	state.scale_x *= sx;
	state.scale_y *= sy;
}

void Turn(FreeTransformSession& state, float degrees) {
	PointF origin = state.pivot;
	MapSession(state, [&](PointF p) { return origin + Rotate(p - origin, degrees); });
	state.angle_deg = std::remainder(state.angle_deg + degrees, 360.f);
}

void Shear(FreeTransformSession& state, PointF origin, bool horizontal, float amount) {
	MapSession(state, [&](PointF p) {
		PointF local = Rotate(p - origin, -state.angle_deg);
		if (horizontal) local.x += local.y * amount;
		else local.y += local.x * amount;
		return origin + Rotate(local, state.angle_deg);
	});
	auto& angle = horizontal ? state.skew_x : state.skew_y;
	angle = std::atan(std::tan(angle * radians) + amount) / radians;
}

void ExitPinMode(FreeTransformSession& state) {
	state.puppet = false;
	state.pin_base = {};
	state.pins.clear();
}

} // namespace

bool PsCanvasPanel::BeginFreeTransform(bool copy) {
	if (!doc_ || HasCapture()) return false;
	if (IsQuickMask()) SetQuickMask(false, false);
	SetFocus();
	if (xform_.active) return true;
	xform_target_ = MakeTransformTarget(*doc_, selected_layer_ids_);
	if (!xform_target_) {
		wxMessageBox(_("Select an unlocked layer or a selection containing pixels to transform."),
			_("Free Transform"), wxOK | wxICON_INFORMATION, this);
		return false;
	}
	if (copy && (xform_target_->mask_only || !xform_target_->group_layers.empty())) {
		xform_target_.reset();
		return false;
	}
	CancelCrop();
	if (copy) {
		transform_copy_name_ = from_wx(wxString::Format(_("%s copy"), to_wx(doc_->ActiveLayer()->name)));
		if (xform_target_->selected) {
			xform_target_->source.opacity = xform_target_->source.fill_opacity = 100;
			xform_target_->background.mask_enabled = false;
		}
	}
	auto const& src = xform_target_->source;
	xform_ = {};
	xform_.active = true;
	xform_.geometry = RectangleGeometry({src.x, src.y, src.width, src.height});
	UpdatePivot(xform_);
	preview_exact_ = true;
	xform_history_ = {xform_};
	xform_step_ = 0;
	if (cb_.on_transform_state_changed) cb_.on_transform_state_changed();
	Refresh(false);
	return true;
}

void PsCanvasPanel::RepeatTransform(bool copy) {
	if (CanRepeatTransform()) ApplyRecordedTransform(*last_transform_, last_source_bounds_, copy);
}

bool PsCanvasPanel::ApplyRecordedTransform(FreeTransformSession next, RectI prev, bool copy) {
	if (xform_.active || prev.Empty() || !BeginFreeTransform(copy)) return false;
	auto const& src = xform_target_->source;
	ExitPinMode(next);
	if (!xform_target_->group_layers.empty()) next.content_aware = false;
	// Reapply the previous displacement and local axes around the new content
	// centre, including when the last transform changed the layer bounds.
	auto& g = next.geometry;
	auto saved = g.corners;
	PointF centre{prev.x + prev.w * .5f, prev.y + prev.h * .5f};
	PointF shift = xform_.pivot - centre;
	PointF dx = (saved[1] - saved[0] + (saved[2] - saved[3])) * (.5f * (float(src.width) / prev.w - 1));
	PointF dy = (saved[3] - saved[0] + (saved[2] - saved[1])) * (.5f * (float(src.height) / prev.h - 1));
	auto adjust = [&](PointF p, float u, float v) {
		return p + shift + dx * (u - .5f) + dy * (v - .5f);
	};
	for (int i = 0; i < 4; ++i) g.corners[i] = adjust(saved[i], handles[2*i].x, handles[2*i].y);
	size_t i = 0;
	for (float v : g.grid_y) {
		for (float u : g.grid_x) {
			g.grid[i] = adjust(g.grid[i], u, v);
			++i;
		}
	}
	if (!IsValidTransform(g)) {
		CancelFreeTransform();
		return false;
	}
	next.pivot = next.pivot + shift;
	UpdatePivot(next);
	ChangeTransform(std::move(next), false);
	return CommitFreeTransform();
}

std::optional<TransformedPixels> PsCanvasPanel::RenderTransformResult() const {
	auto const& src = xform_target_->source;
	if (xform_.content_aware) {
		int width = std::max(1, int(std::lround(src.width * std::abs(xform_.scale_x))));
		int height = std::max(1, int(std::lround(src.height * std::abs(xform_.scale_y))));
		if (width != src.width || height != src.height) {
			auto scaled = ContentAwareScale(src, width, height);
			if (!scaled) return std::nullopt;
			return RenderTransformed(*scaled, xform_.geometry, xform_.method);
		}
	}
	return RenderTransformed(src, xform_.geometry, xform_.method);
}

bool PsCanvasPanel::CommitFreeTransform() {
	if (!xform_.active) return true;
	auto const& src = xform_target_->source;
	auto original = RectangleGeometry({src.x, src.y, src.width, src.height});
	bool changed = !transform_copy_name_.empty() || !Unchanged(xform_.geometry, original);
	if (changed) {
		preview_timer_.Stop();
		bool applied;
		if (xform_target_->group_layers.empty()) {
			auto pixels = RenderTransformResult();
			applied = pixels && ApplyTransformTarget(*doc_, *xform_target_, std::move(*pixels), transform_copy_name_);
		}
		else applied = ApplyGroupTransform(*doc_, *xform_target_, xform_.geometry, xform_.method);
		if (!applied) {
			wxMessageBox(_("Unable to apply the transform. Check the layer and transformation bounds."),
				_("Free Transform"), wxOK | wxICON_WARNING, this);
			return false;
		}
		last_transform_ = xform_;
		last_source_bounds_ = {src.x, src.y, src.width, src.height};
		if (transform_recorder_) transform_recorder_(xform_, last_source_bounds_, !transform_copy_name_.empty());
		RebuildSelectionOutline();
	}
	CancelFreeTransform();
	if (changed && cb_.on_document_changed) cb_.on_document_changed();
	return true;
}

void PsCanvasPanel::CancelFreeTransform() {
	if (!xform_.active) return;
	preview_timer_.Stop();
	if (HasCapture()) ReleaseMouse();
	panning_ = false;
	xform_handle_ = -1;
	xform_ = {};
	xform_drag_start_ = {};
	xform_target_.reset();
	transform_copy_name_.clear();
	xform_preview_ = wxBitmap();
	xform_history_.clear();
	xform_step_ = -1;
	preview_dirty_ = preview_exact_ = preview_direct_ = false;
	SetCursor(wxNullCursor);
	RebuildComposite();
	if (cb_.on_transform_state_changed) cb_.on_transform_state_changed();
}

void PsCanvasPanel::ChangeTransform(FreeTransformSession next, bool record) {
	if (!xform_.active || !IsValidTransform(next.geometry) || !std::isfinite(next.scale_x) ||
		!std::isfinite(next.scale_y) || next.scale_x == 0 || next.scale_y == 0) return;
	bool changed = !SameGeometry(next.geometry, xform_.geometry) || next.method != xform_.method ||
		next.content_aware != xform_.content_aware;
	xform_ = std::move(next);
	if (changed) {
		if (preview_exact_ && transform_copy_name_.empty()) PreviewComposite(xform_target_->background);
		preview_exact_ = false;
		preview_dirty_ = true;
		if (xform_handle_ < 0) preview_timer_.StartOnce(130);
	}
	if (record) RecordTransformStep();
	if (cb_.on_transform_state_changed) cb_.on_transform_state_changed();
	Refresh(false);
}

void PsCanvasPanel::RecordTransformStep() {
	if (!xform_.active) return;
	auto const& last = xform_history_[xform_step_];
	if (SameGeometry(last.geometry, xform_.geometry) && Near(last.pivot, xform_.pivot) &&
		last.anchor == xform_.anchor && last.method == xform_.method && last.puppet == xform_.puppet &&
		last.content_aware == xform_.content_aware && last.pins.size() == xform_.pins.size()) return;
	xform_history_.resize(xform_step_ + 1);
	if (xform_history_.size() >= 60) xform_history_.erase(xform_history_.begin());
	xform_history_.push_back(xform_);
	xform_step_ = int(xform_history_.size()) - 1;
}

bool PsCanvasPanel::CanStepTransform(int delta) const {
	int step = xform_step_ + delta;
	return xform_.active && step >= 0 && step < int(xform_history_.size());
}

void PsCanvasPanel::StepTransform(int delta) {
	if (!CanStepTransform(delta)) return;
	xform_step_ += delta;
	ChangeTransform(xform_history_[xform_step_], false);
}

void PsCanvasPanel::ResetTransform() {
	if (!xform_target_) return;
	auto const& src = xform_target_->source;
	FreeTransformSession reset;
	reset.active = true;
	reset.geometry = RectangleGeometry({src.x, src.y, src.width, src.height});
	UpdatePivot(reset);
	ChangeTransform(std::move(reset), true);
}

void PsCanvasPanel::SetTransformField(TransformField field, float value, bool record) {
	if (!xform_.active || !std::isfinite(value)) return;
	auto next = xform_;
	switch (field) {
	case TransformField::X: case TransformField::Y: {
		PointF delta = field == TransformField::X ? PointF{value - next.pivot.x, 0} : PointF{0, value - next.pivot.y};
		MapSession(next, [&](PointF p) { return p + delta; });
		break;
	}
	case TransformField::Width: case TransformField::Height: {
		if (value == 0) return;
		bool width = field == TransformField::Width;
		float factor = value / (width ? next.scale_x : next.scale_y);
		Resize(next, next.pivot, width ? factor : next.linked ? std::abs(factor) : 1.f,
			width ? (next.linked ? std::abs(factor) : 1.f) : factor);
		break;
	}
	case TransformField::Angle: Turn(next, value - next.angle_deg); break;
	case TransformField::SkewX: case TransformField::SkewY: {
		bool horizontal = field == TransformField::SkewX;
		float old = horizontal ? next.skew_x : next.skew_y;
		Shear(next, next.pivot, horizontal, std::tan(std::clamp(value, -89.9f, 89.9f) * radians) - std::tan(old * radians));
		break;
	}
	}
	ChangeTransform(std::move(next), record);
}

void PsCanvasPanel::SetTransformAnchor(int anchor) {
	if (anchor < 0 || anchor > 8) return;
	auto next = xform_;
	next.anchor = anchor;
	UpdatePivot(next);
	ChangeTransform(std::move(next), true);
}

void PsCanvasPanel::ShowTransformPivot(bool show) {
	xform_.show_pivot = show;
	Refresh(false);
	if (cb_.on_transform_state_changed) cb_.on_transform_state_changed();
}

void PsCanvasPanel::LinkTransformAxes(bool linked) {
	xform_.linked = linked;
	if (cb_.on_transform_state_changed) cb_.on_transform_state_changed();
}

void PsCanvasPanel::SetTransformMethod(ResampleMethod method) {
	auto next = xform_;
	next.method = method;
	ChangeTransform(std::move(next), true);
}

void PsCanvasPanel::SetTransformMode(TransformMode mode) {
	auto next = xform_;
	ExitPinMode(next);
	next.mode = mode;
	if (mode == TransformMode::Warp && next.geometry.grid.empty()) InitTransformGrid(next.geometry);
	ChangeTransform(std::move(next), true);
}

void PsCanvasPanel::TogglePuppet() {
	auto next = xform_;
	if (next.puppet) ExitPinMode(next);
	else {
		next.content_aware = false;
		next.puppet = true;
		next.pin_base = next.geometry;
		next.mode = TransformMode::Free;
	}
	ChangeTransform(std::move(next), true);
}

void PsCanvasPanel::ToggleContentAware() {
	if (!xform_target_ || !xform_target_->group_layers.empty()) return;
	auto next = xform_;
	ExitPinMode(next);
	next.content_aware = !next.content_aware;
	next.mode = next.content_aware ? TransformMode::Scale : TransformMode::Free;
	next.linked = !next.content_aware;
	ChangeTransform(std::move(next), true);
}

void PsCanvasPanel::FlipTransform(bool horizontal) {
	auto next = xform_;
	Resize(next, next.pivot, horizontal ? -1.f : 1.f, horizontal ? 1.f : -1.f);
	ChangeTransform(std::move(next), true);
}

void PsCanvasPanel::RotateTransform90(bool cw) {
	SetTransformField(TransformField::Angle, xform_.angle_deg + (cw ? 90 : -90));
}

// Only the cached display changes. Other editor panels, history and exports
// keep seeing the untouched document until the user confirms the operation.
void PsCanvasPanel::PreviewComposite(Layer& replacement) {
	auto *layer = doc_->ActiveLayer();
	if (!layer || layer->id != xform_target_->source.id) return;
	if (replacement.IsEmpty()) replacement.visible = false;
	std::vector<Layer *> hidden;
	if (!xform_target_->group_layers.empty()) {
		for (int index : doc_->LayerSelectionIndices(xform_target_->group_roots)) {
			auto& member = doc_->layers[index];
			if (&member != layer && member.visible) hidden.push_back(&member);
		}
		for (auto *member : hidden) member->visible = false;
	}
	struct ScopedReplacement {
		Layer& layer;
		Layer& original;
		std::vector<Layer *> const& hidden;
		~ScopedReplacement() {
			std::swap(layer, original);
			for (auto *child : hidden) child->visible = true;
		}
	} restore{*layer, replacement, hidden};
	std::swap(*layer, replacement);
	RebuildComposite();
}

void PsCanvasPanel::RefineTransformPreview() {
	if (!xform_.active || xform_handle_ >= 0 || preview_exact_) return;
	auto *layer = doc_->ActiveLayer();
	if (!layer || layer->id != xform_target_->source.id) return;
	if (!xform_target_->group_layers.empty()) {
		preview_exact_ = ApplyGroupTransform(*doc_, *xform_target_, xform_.geometry, xform_.method,
			[this] { RebuildComposite(); });
		return;
	}
	// A simple translation already displays every source pixel. Defer the
	// high-quality pass for scaled, warped and composited layers until idle.
	if (!preview_dirty_ && preview_direct_ && !xform_.content_aware && !xform_target_->selected &&
		!xform_target_->mask_only && layer == &doc_->layers.back() &&
		layer->blend_mode == BlendMode::Normal && !layer->effects.HasAnyActive() &&
		xform_.scale_x == 1.f && xform_.scale_y == 1.f && zoom_ == 1.0) return;
	auto pixels = RenderTransformResult();
	if (!pixels) return;
	if (!transform_copy_name_.empty()) {
		PrepareTransformPreview(*xform_target_, *pixels);
		xform_preview_ = wxBitmap(RGBAToWxImage(pixels->rgba, pixels->width, pixels->height));
		xform_preview_bounds_ = pixels->bounds;
		preview_direct_ = preview_dirty_ = false;
		Refresh(false);
		return;
	}
	Layer preview;
	preview.id = layer->id;
	preview.visible = layer->visible;
	preview.parent_group_id = layer->parent_group_id;
	if (!layer->is_group) {
		preview.opacity = layer->opacity;
		preview.fill_opacity = layer->fill_opacity;
		preview.mask_enabled = layer->mask_enabled;
		preview.effects = layer->effects;
		preview.blend_mode = layer->blend_mode;
	}
	if (!PrepareTransformLayer(preview, *xform_target_, std::move(*pixels))) return;
	PreviewComposite(preview);
	preview_exact_ = true;
}

void PsCanvasPanel::UpdateTransformPreview() {
	preview_dirty_ = false;
	auto const& target = *xform_target_;
	auto const& src = target.source;
	auto const& g = xform_.geometry;
	auto const& c = g.corners;
	bool direct = !target.mask_only && !target.background.has_mask && g.grid.empty() &&
		c[1].x > c[0].x && c[3].y > c[0].y && std::abs(c[0].y - c[1].y) < .0005f &&
		std::abs(c[0].x - c[3].x) < .0005f && Near(c[0] + c[2], c[1] + c[3]);
	if (direct && preview_direct_ && xform_preview_.IsOk()) return;
	preview_direct_ = direct;
	TransformedPixels preview;
	if (direct) {
		preview = {{src.x, src.y, src.width, src.height}, src.width, src.height, src.rgba, src.mask};
	}
	else {
		auto method = xform_.method == ResampleMethod::Nearest ? ResampleMethod::Nearest : ResampleMethod::Bilinear;
		auto result = RenderTransformed(src, g, method, 640);
		if (!result) {
			xform_preview_ = wxBitmap();
			return;
		}
		preview = std::move(*result);
	}
	PrepareTransformPreview(target, preview);
	xform_preview_bounds_ = preview.bounds;
	auto image = RGBAToWxImage(preview.rgba, preview.width, preview.height);
	xform_preview_ = wxBitmap(image);
}

RectI PsCanvasPanel::MoveControlBounds() {
	auto *layer = doc_ ? doc_->ActiveLayer() : nullptr;
	if (!layer) {
		move_target_ = {};
		move_bounds_layer_ = -1;
		return {};
	}
	if (move_bounds_layer_ != layer->id) {
		move_target_ = MakeLayerMoveTarget(*doc_, selected_layer_ids_);
		move_bounds_layer_ = layer->id;
	}
	return move_target_.bounds;
}

namespace {
wxColour const outline(53, 151, 255);
void DrawHandle(wxDC& dc, wxPoint p, int half) {
	dc.DrawRectangle(p.x - half, p.y - half, half * 2 + 1, half * 2 + 1);
}
} // namespace

void PsCanvasPanel::PaintMoveControls(wxDC& dc) {
	if (!opts_ || opts_->active_tool != ToolId::Move || !opts_->show_transform_controls ||
		!doc_->ActiveLayer() || !doc_->IsLayerVisibleInHierarchy(doc_->active_layer)) return;
	auto bounds = MoveControlBounds();
	if (bounds.Empty()) return;
	auto g = RectangleGeometry(bounds);
	dc.SetPen(wxPen(outline));
	dc.SetBrush(*wxTRANSPARENT_BRUSH);
	dc.DrawRectangle(wxRect(DocToScreen(g.corners[0]), DocToScreen(g.corners[2])));
	dc.SetBrush(*wxWHITE_BRUSH);
	for (int i = 0; i < 8; ++i) DrawHandle(dc, DocToScreen(HandlePosition(g, i)), FromDIP(3));
}

void PsCanvasPanel::PaintTransformOverlay(wxDC& dc) {
	auto const& g = xform_.geometry;
	if (!preview_exact_) {
		if (preview_dirty_) UpdateTransformPreview();
		if (xform_preview_.IsOk()) {
			// Blit a cached alpha bitmap instead of transforming a full-size image
			// through a graphics context on every mouse move.
			wxPoint origin = DocToScreen({});
			wxDCClipper clip(dc, wxRect(origin, wxSize(std::max(1, int(std::lround(doc_->width * zoom_))),
				std::max(1, int(std::lround(doc_->height * zoom_))))));
			auto r = xform_preview_bounds_;
			auto tl = DocToScreen(preview_direct_ ? g.corners[0] : PointF{float(r.x), float(r.y)});
			auto br = DocToScreen(preview_direct_ ? g.corners[2] : PointF{float(r.Right()), float(r.Bottom())});
			wxMemoryDC source(xform_preview_);
			dc.StretchBlit(tl.x, tl.y, std::max(1, br.x - tl.x), std::max(1, br.y - tl.y),
				&source, 0, 0, xform_preview_.GetWidth(), xform_preview_.GetHeight());
		}
	}
	dc.SetBrush(*wxWHITE_BRUSH);
	dc.SetPen(wxPen(outline));
	if (xform_.puppet) {
		for (auto const& pin : xform_.pins) {
			auto p = DocToScreen(pin.position);
			dc.SetPen(*wxBLACK_PEN);
			dc.SetBrush(*wxWHITE_BRUSH);
			dc.DrawCircle(p, FromDIP(6));
			dc.SetBrush(wxBrush(outline));
			dc.DrawCircle(p, FromDIP(3));
		}
		return;
	}
	if (xform_.mode == TransformMode::Warp) {
		if (xform_.guides) {
			for (auto const& line : TransformGridLines(g)) {
				std::vector<wxPoint> points;
				points.reserve(line.size());
				for (auto pt : line) points.push_back(DocToScreen(pt));
				dc.DrawLines(int(points.size()), points.data());
			}
		}
		for (size_t i = 0; i < g.grid.size(); ++i) {
			wxPoint p = DocToScreen(g.grid[i]);
			if (!g.sharp.empty() && g.sharp[i]) DrawHandle(dc, p, FromDIP(4));
			else dc.DrawCircle(p, FromDIP(4));
		}
		return;
	}
	wxPoint points[9];
	for (int i = 0; i < 8; ++i) points[i] = DocToScreen(HandlePosition(g, i));
	points[8] = points[0];
	dc.DrawLines(9, points);
	for (int i = 0; i < 8; ++i) DrawHandle(dc, points[i], FromDIP(4));
	if (xform_.show_pivot) {
		auto p = DocToScreen(xform_.pivot);
		int arm = FromDIP(10);
		dc.SetBrush(*wxTRANSPARENT_BRUSH);
		for (int width : {3, 1}) {
			dc.SetPen(wxPen(width == 1 ? *wxBLACK : *wxWHITE, width));
			dc.DrawLine(p.x - arm, p.y, p.x + arm + 1, p.y);
			dc.DrawLine(p.x, p.y - arm, p.x, p.y + arm + 1);
			dc.DrawCircle(p, FromDIP(6));
		}
	}
}

int PsCanvasPanel::TransformHit(wxPoint point) const {
	auto hit = [&](PointF p) {
		auto d = point - DocToScreen(p);
		return std::max(std::abs(d.x), std::abs(d.y)) <= FromDIP(6);
	};
	if (xform_.puppet) {
		for (size_t i = 0; i < xform_.pins.size(); ++i)
			if (hit(xform_.pins[i].position)) return first_node + int(i);
		return warp_surface;
	}
	auto const& g = xform_.geometry;
	if (xform_.mode == TransformMode::Warp) {
		for (size_t i = 0; i < g.grid.size(); ++i)
			if (hit(g.grid[i])) return first_node + int(i);
		return warp_surface;
	}
	for (int i = 0; i < 8; ++i)
		if (hit(HandlePosition(g, i))) return i;
	if (xform_.show_pivot && hit(xform_.pivot)) return move_pivot;
	return UnmapTransformPoint(g, ScreenToDoc(point)) ? move_box : rotate_box;
}

void PsCanvasPanel::TransformPointerDown(wxMouseEvent& ev) {
	int hit = TransformHit(ev.GetPosition());
	xform_drag_start_ = xform_;
	if (hit == warp_surface) {
		auto uv = UnmapTransformPoint(xform_.geometry, mouse_doc_);
		if (!uv) return;
		warp_uv_ = *uv;
		if (xform_.puppet) {
			if (xform_.pins.size() >= 12 || ev.AltDown()) return;
			hit = first_node + int(xform_.pins.size());
			xform_drag_start_.pins.push_back({*uv, mouse_doc_});
			xform_.pins = xform_drag_start_.pins;
			Refresh(false);
		}
	}
	else if (xform_.puppet && ev.AltDown()) {
		auto next = xform_;
		next.pins.erase(next.pins.begin() + (hit - first_node));
		if (auto mesh = PinTransform(next.pin_base, next.pins)) {
			next.geometry = std::move(*mesh);
			UpdatePivot(next);
			ChangeTransform(std::move(next), true);
		}
		return;
	}
	xform_handle_ = hit;
	drag_start_doc_ = mouse_doc_;
	CaptureMouse();
}

namespace {

void DragCorners(FreeTransformSession& next, int handle, PointF delta, bool perspective, bool centered) {
	auto& g = next.geometry;
	auto before = g.corners;
	int a = handle / 2;
	int b = (a + 1) % 4;
	if (handle % 2) {
		g.corners[a] = g.corners[a] + delta;
		g.corners[b] = g.corners[b] + delta;
		if (centered || perspective) {
			g.corners[(a + 2) % 4] = before[(a + 2) % 4] - delta;
			g.corners[(b + 2) % 4] = before[(b + 2) % 4] - delta;
		}
	}
	else if (perspective) {
		PointF local = Rotate(delta, -next.angle_deg);
		bool horizontal = std::abs(local.x) >= std::abs(local.y);
		if (horizontal) local.y = 0;
		else local.x = 0;
		delta = Rotate(local, next.angle_deg);
		b = horizontal ? (a ^ 1) : (3 - a);
		g.corners[a] = before[a] + delta;
		g.corners[b] = before[b] - delta;
	}
	else {
		g.corners[a] = before[a] + delta;
		if (centered) g.corners[(a + 2) % 4] = before[(a + 2) % 4] - delta;
	}
	if (!g.grid.empty()) {
		size_t i = 0;
		for (float y : g.grid_y) {
			for (float x : g.grid_x) {
				float weights[] = {(1-x)*(1-y), x*(1-y), x*y, (1-x)*y};
				for (int k = 0; k < 4; ++k)
					g.grid[i] = g.grid[i] + (g.corners[k] - before[k]) * weights[k];
				++i;
			}
		}
	}
	UpdatePivot(next);
}

void DragHandle(FreeTransformSession& next, int handle, PointF delta, wxMouseEvent const& ev) {
	TransformMode mode = next.mode;
	if (ev.CmdDown()) {
		if (ev.ShiftDown() && ev.AltDown()) mode = TransformMode::Perspective;
		else if (ev.ShiftDown() || handle % 2) mode = TransformMode::Skew;
		else mode = TransformMode::Distort;
	}
	if (mode == TransformMode::Perspective || mode == TransformMode::Distort) {
		DragCorners(next, handle, delta, mode == TransformMode::Perspective, ev.AltDown());
		return;
	}
	PointF origin = ev.AltDown() ? next.pivot : HandlePosition(next.geometry, (handle + 4) % 8);
	PointF vector = Rotate(HandlePosition(next.geometry, handle) - origin, -next.angle_deg);
	PointF motion = Rotate(delta, -next.angle_deg);
	if (mode == TransformMode::Skew) {
		bool horizontal = handle % 2 == 0 ? std::abs(motion.x) >= std::abs(motion.y) : handle % 4 == 1;
		float extent = horizontal ? vector.y : vector.x;
		if (std::abs(extent) > 1e-5f) Shear(next, origin, horizontal, (horizontal ? motion.x : motion.y) / extent);
		return;
	}
	bool x = handles[handle].x != .5f && std::abs(vector.x) > 1e-5f;
	bool y = handles[handle].y != .5f && std::abs(vector.y) > 1e-5f;
	float sx = x ? 1 + motion.x / vector.x : 1.f;
	float sy = y ? 1 + motion.y / vector.y : 1.f;
	if (next.linked != ev.ShiftDown()) {
		if (x && y) sx = sy = 1 + Dot(motion, vector) / Dot(vector, vector);
		else if (x) sy = std::abs(sx);
		else sx = std::abs(sy);
	}
	Resize(next, origin, sx, sy);
}

} // namespace

void PsCanvasPanel::TransformMotion(wxMouseEvent& ev) {
	int handle = xform_handle_;
	if (handle < 0) {
		int hover = TransformHit(ev.GetPosition());
		static constexpr wxStockCursor sizes[] = {wxCURSOR_SIZENWSE, wxCURSOR_SIZENS, wxCURSOR_SIZENESW, wxCURSOR_SIZEWE};
		wxStockCursor cursor = wxCURSOR_CROSS;
		if (hover == move_box || hover == move_pivot || hover >= first_node) cursor = wxCURSOR_SIZING;
		else if (hover < 8 && xform_.mode != TransformMode::Rotate) cursor = sizes[hover % 4];
		else if (hover == rotate_box || xform_.mode == TransformMode::Rotate) cursor = wxCURSOR_HAND;
		SetCursor(wxCursor(cursor));
		return;
	}
	auto next = xform_drag_start_;
	PointF delta = mouse_doc_ - drag_start_doc_;
	if (handle == move_pivot) {
		next.anchor = -1;
		next.pivot = next.pivot + delta;
	}
	else if (next.puppet) {
		auto& pin = next.pins[handle - first_node];
		pin.position = pin.position + delta;
		auto mesh = PinTransform(next.pin_base, next.pins);
		if (!mesh) return;
		next.geometry = std::move(*mesh);
		UpdatePivot(next);
	}
	else if (next.mode == TransformMode::Warp) {
		auto& g = next.geometry;
		if (handle >= first_node) {
			auto& point = g.grid[handle - first_node];
			point = point + delta;
		}
		else {
			size_t i = 0;
			for (float v : g.grid_y) {
				for (float u : g.grid_x) {
					auto offset = PointF{u, v} - warp_uv_;
					float weight = std::exp(-6 * Dot(offset, offset));
					g.grid[i] = g.grid[i] + delta * weight;
					++i;
				}
			}
		}
		UpdatePivot(next);
	}
	else if (handle == move_box) {
		if (ev.ShiftDown()) {
			if (std::abs(delta.x) >= std::abs(delta.y)) delta.y = 0;
			else delta.x = 0;
		}
		delta = {std::round(delta.x), std::round(delta.y)};
		MapSession(next, [&](PointF p) { return p + delta; });
	}
	else if (handle == rotate_box || next.mode == TransformMode::Rotate) {
		auto a = drag_start_doc_ - next.pivot, b = mouse_doc_ - next.pivot;
		float angle = std::atan2(a.x * b.y - a.y * b.x, Dot(a, b)) / radians;
		if (ev.ShiftDown()) angle = std::round((next.angle_deg + angle) / 15) * 15 - next.angle_deg;
		Turn(next, angle);
	}
	else DragHandle(next, handle, delta, ev);
	ChangeTransform(std::move(next), false);
}

void PsCanvasPanel::EndTransformDrag() {
	xform_handle_ = -1;
	RecordTransformStep();
	if (!preview_exact_) preview_timer_.StartOnce(80);
}

void PsCanvasPanel::CaptureLost(wxMouseCaptureLostEvent&) {
	CancelViewDrag();
	EndLayerMove(true);
	EndGradient(true);
	EndFrame(true);
	EndPaint(true);
	EndQuickSelect(true);
	EndObjectSelect(true);
	EndPatch(true);
	EndMeasure(true);
	EndPen(true);
	EndBrushResize(true);
	EndBrushDynamics();
	moving_selection_ = false;
	if (crop_handle_ >= 0) {
		crop_rect_ = crop_orig_rect_;
		ClearSmartGuides();
	}
	FinishMaskStroke();
	if (xform_handle_ >= 0) {
		xform_handle_ = -1;
		if (xform_drag_start_.pins.size() > xform_history_[xform_step_].pins.size())
			xform_drag_start_.pins.pop_back();
		ChangeTransform(xform_drag_start_, false);
	}
	if (pen_dragging_handle_ || (doc_ && doc_->stroke.active)) {
		wxMouseEvent up(wxEVT_LEFT_UP);
		up.SetPosition(mouse_screen_);
		OnMouseUp(up);
	}
	panning_ = eyedropper_active_ = dragging_ = space_down_ = false;
	crop_handle_ = -1;
	Refresh(false);
}

void PsCanvasPanel::ShowTransformMenu(wxPoint pos) {
	if (!xform_.active) return;
	enum {
		Free = wxID_HIGHEST + 1, Scale, RotateObject, Skew, Distort, Perspective, Warp,
		SplitH, SplitV, SplitBoth, RemoveSplit, ConvertPoint, Guides, ContentAware, Puppet,
		RotateItem, TurnAround, Clockwise, CounterClockwise, FlipH, FlipV, Reset
	};
	wxMenu menu;
	menu.Append(Free, _("Free Transform"));
	menu.AppendSeparator();
	menu.Append(Scale, _("Scale"));
	menu.Append(RotateObject, _("Rotate"));
	menu.Append(Skew, _("Skew"));
	menu.Append(Distort, _("Distort"));
	menu.Append(Perspective, _("Perspective"));
	menu.AppendSeparator();
	menu.Append(Warp, _("Warp"));
	bool warp = xform_.mode == TransformMode::Warp;
	auto uv = warp ? UnmapTransformPoint(xform_.geometry, ScreenToDoc(pos)) : std::nullopt;
	int node = warp ? TransformHit(pos) - first_node : -1;
	int xi = -1, yi = -1;
	auto const& g = xform_.geometry;
	if (warp) {
		auto lines = TransformGridLines(g);
		for (size_t i = 0; i < lines.size(); ++i) {
			bool vertical = i < g.grid_x.size();
			int index = int(vertical ? i : i - g.grid_x.size());
			if (!index || index + 1 == int(vertical ? g.grid_x.size() : g.grid_y.size())) continue;
			for (size_t j = 1; j < lines[i].size(); ++j) {
				auto edge = lines[i][j] - lines[i][j - 1];
				auto rel = ScreenToDoc(pos) - lines[i][j - 1];
				float t = std::clamp(Dot(rel, edge) / std::max(.000001f, Dot(edge, edge)), 0.f, 1.f);
				auto distance = rel - edge * t;
				if (Dot(distance, distance) * zoom_ * zoom_ <= FromDIP(6) * FromDIP(6)) {
					(vertical ? xi : yi) = index;
					break;
				}
			}
		}
	}
	menu.Append(SplitH, _("Split Warp Horizontally"))->Enable(uv.has_value());
	menu.Append(SplitV, _("Split Warp Vertically"))->Enable(uv.has_value());
	menu.Append(SplitBoth, _("Split Warp Crosswise"))->Enable(uv.has_value());
	menu.Append(RemoveSplit, _("Remove Warp Split"))->Enable(xi >= 0 || yi >= 0);
	menu.AppendSeparator();
	menu.Append(ConvertPoint, _("Convert Warp Point"))->Enable(node >= 0);
	menu.AppendSeparator();
	menu.Append(Guides, _("Toggle Guides"))->Enable(warp);
	menu.AppendSeparator();
	menu.Append(ContentAware, _("Content-Aware Scale"))->Enable(xform_target_->group_layers.empty());
	menu.Append(Puppet, _("Puppet Warp"));
	menu.AppendSeparator();
	menu.Append(RotateItem, _("Rotate Object"));
	menu.AppendSeparator();
	menu.Append(TurnAround, _("Rotate 180 deg"));
	menu.Append(Clockwise, _("Rotate 90 Clockwise"));
	menu.Append(CounterClockwise, _("Rotate 90 Counter Clockwise"));
	menu.AppendSeparator();
	menu.Append(FlipH, _("Flip Horizontal"));
	menu.Append(FlipV, _("Flip Vertical"));
	menu.AppendSeparator();
	menu.Append(Reset, _("Reset Transform"));
	int id = GetPopupMenuSelectionFromUser(menu, pos);
	SetFocus();
	if (!xform_.active) return;
	if (id >= Free && id <= Warp) {
		static_assert(Warp - Free == int(TransformMode::Warp));
		SetTransformMode(static_cast<TransformMode>(id - Free));
		return;
	}
	auto next = xform_;
	switch (id) {
	case SplitH: case SplitV: case SplitBoth:
		if (uv && SplitTransformGrid(next.geometry, id == SplitH ? -1 : uv->x, id == SplitV ? -1 : uv->y))
			ChangeTransform(std::move(next), true);
		break;
	case RemoveSplit: {
		auto x = g.grid_x, y = g.grid_y;
		if (xi >= 0) x.erase(x.begin() + xi);
		if (yi >= 0) y.erase(y.begin() + yi);
		if (SetTransformGrid(next.geometry, std::move(x), std::move(y))) {
			UpdatePivot(next);
			ChangeTransform(std::move(next), true);
		}
		break;
	}
	case ConvertPoint:
		next.geometry.sharp.resize(g.grid.size());
		next.geometry.sharp[node] ^= 1;
		UpdatePivot(next);
		ChangeTransform(std::move(next), true);
		break;
	case Guides: xform_.guides = !xform_.guides; Refresh(false); break;
	case ContentAware: ToggleContentAware(); break;
	case Puppet: TogglePuppet(); break;
	case RotateItem: SetTransformMode(TransformMode::Rotate); break;
	case TurnAround: SetTransformField(TransformField::Angle, xform_.angle_deg + 180); break;
	case Clockwise: case CounterClockwise: RotateTransform90(id == Clockwise); break;
	case FlipH: case FlipV: FlipTransform(id == FlipH); break;
	case Reset: ResetTransform(); break;
	}
}

} // namespace image_editor::ui
