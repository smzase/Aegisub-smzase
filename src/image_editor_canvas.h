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

#pragma once

#include "image_editor_brush_tools.h"
#include "image_editor_crop.h"
#include "image_editor_doc.h"
#include "image_editor_frame.h"
#include "image_editor_magnetic.h"
#include "image_editor_object_select.h"
#include "image_editor_paint.h"
#include "image_editor_patch.h"
#include "image_editor_pen.h"
#include "image_editor_quick_select.h"
#include "image_editor_shape.h"
#include "image_editor_transform_target.h"
#include "image_editor_puppet.h"
#include "image_editor_ui_theme.h"
#include "image_editor_view.h"

#include <functional>
#include <vector>

#include <wx/bitmap.h>
#include <wx/panel.h>
#include <wx/timer.h>
#include <wx/weakref.h>

namespace image_editor::ui {

struct ToolOptionsState {
	ToolId active_tool = ToolId::Move;
	RGBA fg{0, 0, 0, 255};
	RGBA bg{255, 255, 255, 255};

	// Move
	bool auto_select_layer = true;
	bool auto_select_group = false;
	bool show_transform_controls = false;

	// Selection (Marquee / Lasso / Magic Wand)
	SelectionOp sel_op = SelectionOp::Replace;
	int sel_feather = 0;
	int marquee_style = 0; // Normal, fixed ratio, fixed size
	int marquee_width = 1;
	int marquee_height = 1;
	bool sel_antialias = true;
	int wand_tolerance = 32;
	bool wand_contiguous = true;
	bool wand_all_layers = false;

	// Brush / Eraser / Clone / Heal / History / Retouch
	BrushSettings brush;
	bool clone_aligned = true;
	bool clone_all_layers = false;
	int retouch_strength = 50;
	RetouchKind adjustment = RetouchKind::BlackAndWhite;
	ToneRange tone_range = ToneRange::Midtones;

	// Bucket / Magic Eraser
	int fill_tolerance = 32;
	bool fill_contiguous = true;
	bool fill_antialias = true;
	bool fill_all_layers = false;
	int fill_opacity = 100;

	// Gradient
	bool gradient_layer = true;
	bool gradient_custom = false;
	bool editing_gradient_fill = false;
	GradientType grad_type = GradientType::FgToBg;
	LayerAdjustment gradient{AdjustmentKind::Gradient, {0, 90, 100, 0, 0, 0, 0, 3, 1, 0, 0, 1}};
	int grad_opacity = 100;
	BlendMode gradient_mode = BlendMode::Normal;

	// Shape
	bool shape_fill = true;
	bool shape_stroke = true;
	int shape_stroke_width = 3;
	int shape_corner_radius = 12;
	int shape_polygon_sides = 5;

	// Crop
	bool crop_delete_pixels = true;

	// Eyedropper
	int eyedropper_radius = 0; // 0=point, 1=3x3, 2=5x5
	bool eyedropper_all_layers = true;

	// Type
	TextMetadata text_defaults;
};

enum class TransformMode { Free, Scale, Rotate, Skew, Distort, Perspective, Warp };
enum class TransformField { X, Y, Width, Height, Angle, SkewX, SkewY };

struct FreeTransformSession {
	bool active = false;
	TransformMode mode = TransformMode::Free;
	TransformGeometry geometry;
	PointF pivot;
	int anchor = 4; // Row-major reference point, -1 for a custom pivot
	bool show_pivot = true;
	bool linked = true;
	bool guides = true;
	bool content_aware = false;
	bool puppet = false;
	TransformGeometry pin_base;
	std::vector<TransformPin> pins;
	float scale_x = 1.f, scale_y = 1.f;
	float angle_deg = 0.f;
	float skew_x = 0.f, skew_y = 0.f;
	ResampleMethod method = ResampleMethod::Bicubic;
};

class PsCanvasPanel final : public wxPanel {
public:
	struct Callbacks {
		std::function<void()> on_document_changed;
		std::function<void()> on_viewport_changed;
		std::function<void()> on_color_changed;
		std::function<void(wxPoint)> on_brush_picker;
		std::function<void(int)> on_command;
		std::function<void(int, bool toggle)> on_select_layer;
		std::function<void()> on_options_changed;
		std::function<void(bool)> on_gradient_committed;
		std::function<void(int cx, int cy)> on_cursor_moved;
		std::function<void(double zoom)> on_zoom_changed;
		std::function<void()> on_transform_state_changed;
		std::function<void(ToolId)> on_view_tool;
		std::function<void(std::vector<wxString> const&)> on_files_dropped;
	};

	PsCanvasPanel(wxWindow *parent, ToolOptionsState *opts, Callbacks cb);

	void SetDocument(Document *doc);
	void SetSelectedLayerIds(std::vector<int> const& ids);
	void SetCloneAligned(bool enabled);
	Document *GetDocument() const { return doc_; }
	wxImage const& DisplayImage() const { return display_img_; }

	void RebuildComposite();
	void UpdateDirtyComposite(RectI region);
	void RebuildSelectionOutline();

	void SetShowRulers(bool show);
	bool GetShowRulers() const { return show_rulers_; }
	void SetShowGrid(bool show);
	bool GetShowGrid() const { return show_grid_; }
	CanvasView const& GetView() const { return view_; }
	bool IsQuickMask() const { return view_.quick_mask; }
	bool IsQuickMaskTool(ToolId tool) const;
	void SetQuickMask(bool enabled, bool restore_tool = true);
	bool HandleViewKey(wxKeyEvent& ev);

	double GetZoom() const { return zoom_; }
	void SetZoom(double new_zoom, wxPoint *anchor_screen = nullptr);
	void FitToWindow();
	void Zoom100();
	wxPanel *CreateScrollBar(wxWindow *parent, bool vertical);

	// Interactive Crop & Free Transform controls
	bool IsCropActive() const { return crop_active_; }
	void BeginCrop();
	void CommitCrop();
	void CancelCrop();
	wxWindow *BuildCropOptions(wxWindow *parent);
	void ShowCropMenu(wxPoint pos);
	bool CanStepCrop(int delta) const;
	void StepCrop(int delta);
	bool HandleCropKey(wxKeyEvent& ev);
	wxWindow *BuildQuickSelectOptions(wxWindow *parent);
	wxWindow *BuildObjectSelectOptions(wxWindow *parent);
	void SelectSubject();
	wxWindow *BuildPatchOptions(wxWindow *parent);
	wxWindow *BuildMeasureOptions(wxWindow *parent);
	void SyncMeasureOptions();
	wxWindow *BuildBrushOptions(wxWindow *parent);
	wxWindow *BuildPaintOptions(wxWindow *parent);
	wxWindow *BuildGradientOptions(wxWindow *parent);
	Layer const *EditableGradient() const;
	LayerAdjustment GradientSettings() const;
	int GradientOpacity() const;
	wxWindow *BuildFrameOptions(wxWindow *parent);
	bool CanFramePlace() const;
	void FramePlace(std::vector<uint8_t> pixels, int width, int height);
	wxWindow *BuildShapeOptions(wxWindow *parent);
	wxWindow *BuildMagneticOptions(wxWindow *parent);
	void ToolChanging();

	bool IsFreeTransformActive() const { return xform_.active; }
	FreeTransformSession const& GetFreeTransform() const { return xform_; }
	bool BeginFreeTransform(bool copy = false);
	bool CanRepeatTransform() const { return last_transform_.has_value() && !xform_.active; }
	void RepeatTransform(bool copy);
	bool ApplyRecordedTransform(FreeTransformSession next, RectI previous_bounds, bool copy);
	using TransformRecorder = std::function<void(FreeTransformSession const&, RectI, bool)>;
	void SetTransformRecorder(TransformRecorder recorder) { transform_recorder_ = std::move(recorder); }
	bool CommitFreeTransform();
	void SetTransformField(TransformField field, float value, bool record = true);
	void SetTransformAnchor(int anchor);
	void ShowTransformPivot(bool show);
	void LinkTransformAxes(bool linked);
	void SetTransformMethod(ResampleMethod method);
	void SetTransformMode(TransformMode mode);
	void ResetTransform();
	void TogglePuppet();
	void ToggleContentAware();
	void RecordTransformStep();
	bool CanStepTransform(int delta) const;
	void StepTransform(int delta);
	void ShowTransformMenu(wxPoint pos);
	void CancelFreeTransform();
	void FlipTransform(bool horizontal);
	void RotateTransform90(bool cw);

	// Called when user presses Space, Enter, Escape, Arrow keys
	bool HandleKeyDown(wxKeyEvent& ev);
	void HandleKeyUp(wxKeyEvent& ev);

private:
	friend class InspectorPanel;
	friend bool HandleViewCommand(int, wxWindow *, PsCanvasPanel&, Document&, std::function<void()> const&);
	Document *doc_ = nullptr;
	ToolOptionsState *opts_ = nullptr;
	Callbacks cb_;

	double zoom_ = 1.0;
	double pan_x_ = 0.0; // Canvas pixel (0,0) offset in viewport pixels
	double pan_y_ = 0.0;
	wxSize last_viewport_;
	wxPanel *scroll_x_ = nullptr;
	wxPanel *scroll_y_ = nullptr;
	bool show_rulers_ = true;
	bool show_grid_ = false;
	int ruler_size_ = 20;
	CanvasView view_;
	enum class ViewDrag { None, Guide, Zoom };
	ViewDrag view_drag_ = ViewDrag::None;
	wxPoint view_start_;
	double zoom_start_ = 1.0;
	bool zoom_out_ = false;
	bool zoom_moved_ = false;
	bool guide_from_x_ = false, guide_x_ = false;
	int guide_index_ = -1, guide_value_ = 0;
	bool guide_cursor_ = false;
	std::vector<int> snap_x_, snap_y_;
	std::optional<int> smart_x_, smart_y_;
	ToolId before_mask_tool_ = ToolId::Move;
	RGBA before_mask_fg_, before_mask_bg_;
	RGBA mask_color_{255, 0, 0, 255};
	std::optional<Document> mask_paint_;
	std::shared_ptr<SelectionMask> painting_channel_;
	bool EditingChannel() const;
	void WriteChannel(std::shared_ptr<SelectionMask> mask);
	bool mask_empty_ = false;
	void ZoomToBounds(RectI bounds);
	int GridStep() const;
	void PaintGrid(wxDC& dc, wxRect const& vp, wxPoint origin, wxSize scaled);
	void PaintViewOverlay(wxDC& dc);
	int HitGuide(wxPoint at, bool& vertical, bool ctrl, bool context = false) const;
	bool EditGuideAt(wxPoint pos, bool ctrl);
	void RefreshGuideCursor(bool ctrl);
	bool BeginViewDrag(wxMouseEvent& ev);
	void MoveViewDrag(wxMouseEvent& ev);
	void EndViewDrag(wxMouseEvent& ev);
	void CancelViewDrag();
	bool ShowViewMenu(wxPoint pos);
	void PrepareSnap();
	void SnapLayer(int& dx, int& dy, bool bypass);
	void ClearSmartGuides();
	void PaintQuickMask(wxRect const& area);
	void PrepareMask(Document& target);
	void MaskStroke(PointF at, bool start, bool repeat = false, BrushSettings const *brush = nullptr);
	void FinishMaskStroke();
	void ApplyMaskFill(LayerAdjustment const *gradient = nullptr);
	void FillQuickMask(RGBA color, bool invert = false);
	void CommitMaskChange(bool rebuild = true);

	// Original-size RGB over the checkerboard, then a viewport-sized blit cache.
	wxImage display_img_;
	wxBitmap display_bmp_;
	std::vector<wxRect> pending_composite_; // separated patches in document pixels
	wxRect cached_area_;       // scaled pixels relative to the document origin
	wxSize scaled_size_;
	wxBitmap horizontal_ruler_, vertical_ruler_;

	// Marching ants precomputed edge segments in canvas pixel coordinates
	struct EdgeSeg { int x0, y0, x1, y1; };
	std::vector<EdgeSeg> ants_edges_;
	int ants_phase_ = 0;
	wxTimer ants_timer_;

	// Interaction state
	bool space_down_ = false;
	bool panning_ = false;
	wxPoint pan_start_mouse_{};
	double pan_start_x_ = 0.0, pan_start_y_ = 0.0;

	bool dragging_ = false;
	PointF drag_start_doc_{};
	PointF drag_cur_doc_{};
	PointF mouse_doc_{};
	wxPoint mouse_screen_{};
	bool mouse_inside_ = false;

	// Move tool state
	std::vector<int> selected_layer_ids_;
	LayerMoveTarget move_target_;
	bool moving_layer_ = false;
	wxPoint move_offset_;
	int move_toggle_index_ = -1;
	void PickMoveLayer(wxMouseEvent const& ev);
	void MoveLayers(int dx, int dy);
	void EndLayerMove(bool cancel, bool nudge = false);

	PaintState paint_;
	void BeginPaint(wxMouseEvent& ev);
	void DragPaint(wxMouseEvent& ev);
	void EndPaint(bool cancel);
	void PaintSource(wxDC& dc);
	BrushInteraction brush_input_;
	struct StrokeEndpoint {
		PointF point;
		int layer_id;
		int history;
		ToolId tool;
		bool mask;
	};
	std::optional<StrokeEndpoint> brush_endpoint_;
	void BeginBrushResize(wxMouseEvent& ev);
	void DragBrushResize(wxMouseEvent& ev);
	void EndBrushResize(bool cancel);
	void PaintBrushResize(wxDC& dc);
	PointF SmoothBrushPoint(PointF value, bool finish);
	BrushSettings BrushForPointer(wxMouseEvent& ev);
	void BeginBrushDynamics(wxMouseEvent& ev);
	void UpdateBrushDynamics(wxMouseEvent& ev);
	void EndBrushDynamics();
	void UpdateStrokeDisplay(RectI dirty);
	void PaintBrushSymmetry(wxDC& dc);
#ifdef __WXMSW__
	WXLRESULT MSWWindowProc(WXUINT msg, WXWPARAM wParam, WXLPARAM lParam) override;
#endif

	struct GradientDrag {
		enum class Handle { New, Start, End, Move, Stop, Midpoint } handle = Handle::New;
		PointF down, start, end;
		size_t stop = 0;
		LayerAdjustment settings;
		bool moved = false;
		bool raster = false;
		bool background_cached = false;
	};
	std::optional<GradientDrag> gradient_drag_;
	std::optional<RectI> gradient_bounds_;
	int gradient_layer_id_ = -1;
	std::pair<PointF, PointF> ActiveGradientLine(Layer const& layer);
	void CommitGradientSettings(LayerAdjustment const& settings);
	void ApplyGradientSettings(LayerAdjustment settings, int preset = -1);
	void EditGradientStops();
	void StartGradient(wxMouseEvent& ev);
	void DragGradient(wxMouseEvent& ev);
	void EndGradient(bool cancel);
	void PaintGradient(wxDC& dc);
	void ShowGradientMenu(wxPoint position);
	void ShowToolContextMenu(wxPoint position);

	FrameState frame_;
	void StartFrame(wxMouseEvent& ev);
	void DragFrame(wxMouseEvent& ev);
	void EndFrame(bool cancel);
	void PaintFrame(wxDC& dc);
	bool FrameKey(wxKeyEvent& ev);
	void ShowFrameMenu(wxPoint position);
	void FrameCommand(int command);

	ShapeOptions shape_options_;
	void PaintShapePreview(wxDC& dc);
	void CommitShape(wxMouseEvent& ev);

	// Lasso / Polygonal lasso state
	std::vector<PointF> lasso_pts_;
	bool poly_lasso_active_ = false;
	SelectionOp drag_selection_op_ = SelectionOp::Replace;
	bool moving_selection_ = false;
	bool selection_from_center_ = false;
	wxPoint selection_offset_;
	void MoveSelection(int dx, int dy);
	MagneticState magnetic_;
	void MagneticDown(wxMouseEvent& ev);
	void MagneticMove(wxMouseEvent& ev);
	void EndMagnetic(bool cancel);
	bool MagneticKey(wxKeyEvent& ev);
	void PaintMagnetic(wxDC& dc);
	void MagneticBack();
	QuickSelectState quick_select_;
	void StartQuickSelect(wxMouseEvent& ev);
	void DragQuickSelect(wxMouseEvent& ev);
	void EndQuickSelect(bool cancel);
	void PaintQuickSelect(wxDC& dc);
	ObjectSelectState object_select_;
	void StartObjectSelect(wxMouseEvent& ev);
	void DragObjectSelect(wxMouseEvent& ev);
	void EndObjectSelect(bool cancel);
	void PaintObjectSelect(wxDC& dc);
	PatchState patch_;
	void StartPatch(wxMouseEvent& ev);
	void DragPatch(wxMouseEvent& ev);
	void EndPatch(bool cancel);
	void PaintPatch(wxDC& dc);

	// Pen tool state
	bool pen_dragging_handle_ = false;
	PenState pen_;
	void PenDown(wxMouseEvent& ev);
	void PenMove(wxMouseEvent& ev);
	void EndPen(bool cancel);
	bool PenKey(wxKeyEvent& ev);
	void PaintPenSelection(wxDC& dc);

	// Crop state
	bool crop_active_ = false;
	RectI crop_rect_{};
	int crop_handle_ = -1; // -1 none, 0..7 handles, 8 move whole box, 9 draw new box, 10 straighten
	RectI crop_orig_rect_{};
	CropOptions crop_options_;
	void StartCropDrag(wxMouseEvent& ev);
	void DragCrop(wxMouseEvent& ev);
	void CropCommand(int id);
	void RecordCropStep();
	void SyncCropOptions();
	void StraightenCrop(double radians);

	// Free Transform state
	FreeTransformSession xform_;
	std::optional<FreeTransformSession> last_transform_;
	RectI last_source_bounds_;
	TransformRecorder transform_recorder_;
	std::string transform_copy_name_;
	std::optional<TransformTarget> xform_target_;
	FreeTransformSession xform_drag_start_;
	std::vector<FreeTransformSession> xform_history_;
	int xform_step_ = -1;
	int xform_handle_ = -1;
	PointF warp_uv_;
	wxBitmap xform_preview_;
	RectI xform_preview_bounds_;
	bool preview_dirty_ = false;
	bool preview_exact_ = false;
	bool preview_direct_ = false;
	wxTimer preview_timer_{this};
	std::optional<TransformedPixels> RenderTransformResult() const;
	void PreviewComposite(Layer& replacement);
	void RefineTransformPreview();
	int move_bounds_layer_ = -1;

	void ChangeTransform(FreeTransformSession next, bool record);
	void UpdateTransformPreview();
	void TransformPointerDown(wxMouseEvent& ev);
	void TransformMotion(wxMouseEvent& ev);
	void EndTransformDrag();
	int TransformHit(wxPoint point) const;
	RectI MoveControlBounds();
	void PaintMoveControls(wxDC& dc);
	void CaptureLost(wxMouseCaptureLostEvent& ev);

	MeasureDrag measure_drag_;
	wxWeakRef<wxPanel> measure_bar_;
	void BeginMeasure(wxMouseEvent& ev);
	void MoveMeasure(wxMouseEvent& ev);
	void EndMeasure(bool cancel);
	void PaintMeasure(wxDC& dc);
	void MeasureMenu(wxPoint position);
	bool MeasureKey(wxKeyEvent& ev);
	void MeasureCommand(int id);

	// Eyedropper live loupe
	bool eyedropper_active_ = false;
	RGBA eyedropper_sample_{0, 0, 0, 255};

	// Coordinate helpers
	wxRect ViewportRect() const;
	PointF ScreenToDoc(wxPoint pt) const;
	wxPoint DocToScreen(PointF pt) const;
	void ClampPan();
	RectI DragBounds(bool square) const;

	void CompositeToDisplay(wxRect const& area);
	void UpdateDisplayBitmap(wxRect viewport, wxPoint origin, wxSize scaled);
	std::optional<PointF> clone_src_, clone_offset_;
	PointF CloneSample() const;
	void InvalidateCursor(wxPoint at);
	void PaintRulers(wxDC& dc, wxSize sz);
	void PaintMarchingAnts(wxDC& dc, wxPoint offset = {});
	void PaintCropOverlay(wxDC& dc);
	void PaintTransformOverlay(wxDC& dc);
	void PaintPenOverlay(wxDC& dc);
	void PaintToolCursor(wxDC& dc);

	void OnPaint(wxPaintEvent& ev);
	void OnSize(wxSizeEvent& ev);
	void OnMouseDown(wxMouseEvent& ev);
	void OnMouseMove(wxMouseEvent& ev);
	void OnMouseUp(wxMouseEvent& ev);
	void OnMouseDClick(wxMouseEvent& ev);
	void OnRightDown(wxMouseEvent& ev);
	void OnMouseWheel(wxMouseEvent& ev);
	void OnMouseLeave(wxMouseEvent& ev);
	void OnMiddleDown(wxMouseEvent& ev);
	void OnMiddleUp(wxMouseEvent& ev);

	int HitTestRectHandles(RectI rc, wxPoint screen_pt, int& out_cursor) const;
};

} // namespace image_editor::ui
