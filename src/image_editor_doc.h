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

#include "image_editor_measure.h"

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace image_editor {

struct RGBA {
	uint8_t r = 0;
	uint8_t g = 0;
	uint8_t b = 0;
	uint8_t a = 255;

	bool operator==(RGBA const& o) const { return r == o.r && g == o.g && b == o.b && a == o.a; }
	bool operator!=(RGBA const& o) const { return !(*this == o); }
};

struct PointF {
	float x = 0.f;
	float y = 0.f;
};

struct RectI {
	int x = 0;
	int y = 0;
	int w = 0;
	int h = 0;

	bool Empty() const { return w <= 0 || h <= 0; }
	int Right() const { return x + w; }
	int Bottom() const { return y + h; }
};

enum class BlendMode {
	Normal = 0,
	Dissolve,
	Darken,
	Multiply,
	ColorBurn,
	LinearBurn,
	DarkerColor,
	Lighten,
	Screen,
	ColorDodge,
	LinearDodge,
	LighterColor,
	Overlay,
	SoftLight,
	HardLight,
	VividLight,
	LinearLight,
	PinLight,
	HardMix,
	Difference,
	Exclusion,
	Subtract,
	Divide,
	Hue,
	Saturation,
	Color,
	Luminosity,
	Count
};

enum class SelectionOp {
	Replace = 0,
	Add,
	Subtract,
	Intersect
};

enum class LayerDrop { Above, Below, Inside };

enum class GradientStyle {
	Linear = 0,
	Radial,
	Angle,
	Reflected,
	Diamond
};

enum class GradientType {
	FgToBg = 0,
	FgToTransparent,
	BlackToWhite
};

enum class ShapeKind {
	Rectangle = 0,
	RoundedRect,
	Ellipse,
	Polygon,
	Line
};

enum class StrokePosition {
	Outside = 0,
	Inside,
	Center
};

enum class ResampleMethod {
	Nearest = 0,
	Bilinear,
	Bicubic
};

enum class RetouchKind {
	Blur = 0,
	Sharpen,
	Smudge,
	Dodge,
	Burn,
	SpongeSaturate,
	SpongeDesaturate,
	BlackAndWhite,
	Lighten,
	Darken,
	Contrast
};

enum class ToneRange {
	Shadows = 0,
	Midtones,
	Highlights
};

struct LayerEffects {
	enum class BevelStyle { Outer, Inner, Emboss, Pillow, Stroke };
	enum class Pattern { Checkerboard, Stripes, Dots, Grid, Weave, Noise };

	bool enabled = false;

	bool drop_shadow = false;
	RGBA shadow_color{0, 0, 0, 255};
	int shadow_opacity = 50;
	float shadow_angle = 120.f;
	int shadow_distance = 5;
	int shadow_size = 6;

	bool stroke = false;
	RGBA stroke_color{0, 0, 0, 255};
	int stroke_opacity = 100;
	int stroke_size = 3;
	StrokePosition stroke_pos = StrokePosition::Outside;

	bool color_overlay = false;
	RGBA overlay_color{255, 0, 0, 255};
	int overlay_opacity = 100;

	bool outer_glow = false;
	RGBA glow_color{255, 255, 190, 255};
	int glow_opacity = 75;
	int glow_size = 10;

	BlendMode shadow_mode = BlendMode::Multiply;
	int shadow_spread = 0;
	BlendMode stroke_mode = BlendMode::Normal;
	BlendMode overlay_mode = BlendMode::Normal;
	BlendMode glow_mode = BlendMode::Screen;
	int glow_spread = 0;

	bool bevel = false;
	BevelStyle bevel_style = BevelStyle::Inner;
	int bevel_depth = 100;
	bool bevel_down = false;
	int bevel_size = 5;
	int bevel_soften = 0;
	int bevel_angle = 120;
	int bevel_altitude = 30;
	BlendMode highlight_mode = BlendMode::Screen;
	RGBA highlight_color{255, 255, 255, 255};
	int highlight_opacity = 75;
	BlendMode shade_mode = BlendMode::Multiply;
	RGBA shade_color{0, 0, 0, 255};
	int shade_opacity = 75;

	bool inner_shadow = false;
	BlendMode inner_shadow_mode = BlendMode::Multiply;
	RGBA inner_shadow_color{0, 0, 0, 255};
	int inner_shadow_opacity = 50;
	int inner_shadow_angle = 120;
	int inner_shadow_distance = 5;
	int inner_shadow_choke = 0;
	int inner_shadow_size = 5;

	bool inner_glow = false;
	BlendMode inner_glow_mode = BlendMode::Screen;
	RGBA inner_glow_color{255, 255, 190, 255};
	int inner_glow_opacity = 75;
	bool inner_glow_center = false;
	int inner_glow_choke = 0;
	int inner_glow_size = 5;

	bool satin = false;
	BlendMode satin_mode = BlendMode::Multiply;
	RGBA satin_color{0, 0, 0, 255};
	int satin_opacity = 50;
	int satin_angle = 19;
	int satin_distance = 11;
	int satin_size = 14;
	bool satin_invert = true;

	bool gradient_overlay = false;
	BlendMode gradient_mode = BlendMode::Normal;
	RGBA gradient_start{0, 0, 0, 255};
	RGBA gradient_end{255, 255, 255, 255};
	GradientStyle gradient_style = GradientStyle::Linear;
	int gradient_opacity = 100;
	int gradient_angle = 90;
	int gradient_scale = 100;
	bool gradient_reverse = false;
	bool gradient_align = true;

	bool pattern_overlay = false;
	BlendMode pattern_mode = BlendMode::Normal;
	Pattern pattern = Pattern::Checkerboard;
	RGBA pattern_fg{65, 65, 65, 255};
	RGBA pattern_bg{215, 215, 215, 255};
	int pattern_opacity = 100;
	int pattern_scale = 100;
	int pattern_angle = 0;
	bool pattern_link = true;

	// Precompute the coordinate systems once for the whole layer or fill.
	struct Paint {
		LayerEffects const& fx;
		PointF gradient_center, gradient_direction, pattern_origin, pattern_direction;
		float gradient_length;
		Paint(LayerEffects const& fx, RectI bounds, int canvas_width, int canvas_height);
		RGBA Gradient(int x, int y) const;
		RGBA Texture(int x, int y) const;
	};

	bool HasEffects() const {
		return drop_shadow || stroke || color_overlay || outer_glow || bevel || inner_shadow ||
			inner_glow || satin || gradient_overlay || pattern_overlay;
	}
	bool HasAnyActive() const { return enabled && HasEffects(); }
	void Scale(double factor);
	int Padding() const;
	bool operator==(LayerEffects const&) const = default;
};

struct TextMetadata {
	bool active = false;
	std::string text;
	std::string font_family = "Microsoft YaHei";
	int font_size = 48;
	bool bold = false;
	bool italic = false;
	int align = 0; // 0 left, 1 center, 2 right, 3..5 justify last left/center/right, 6 justify all
	int line_gap = 0;
	bool vertical = false;
	RGBA color{255, 255, 255, 255};
	bool underline = false, strike = false;
	bool all_caps = false, small_caps = false;
	int script = 0; // -1 subscript, 0 normal, 1 superscript
	int tracking = 0; // 1/1000 em
	int leading = 0; // Baseline spacing in pixels, zero for automatic
	int baseline_shift = 0;
	int width_scale = 100, height_scale = 100;
	int indent_left = 0, indent_right = 0, indent_first = 0;
	int space_before = 0, space_after = 0;
	int box_width = 0; // Zero for point text, otherwise wrap in pixels
	int antialias = 2; // None, sharp, smooth
	int warp = 0; // None, arc, arch, bulge, flag, wave, fish, rise, twist
	int bend = 0, distort_x = 0, distort_y = 0;
	int origin_x = 0, origin_y = 0; // Text insertion point relative to the raster
	uint32_t raster_checksum = 0; // Detect pixel edits made after typesetting
	int rotation = 0; // Clockwise hundredths of a degree, after mirroring.
	bool mirrored = false;
	bool operator==(TextMetadata const&) const = default;
};

enum class AdjustmentKind {
	None = 0,
	SolidColor, Gradient, Pattern,
	BrightnessContrast, Levels, Curves, Exposure, Vibrance, HueSaturation,
	ColorBalance, BlackWhite, PhotoFilter, ChannelMixer, Invert, Posterize,
	Threshold, GradientMap, SelectiveColor,
	Count
};

struct GradientStop {
	int position = 0; // Photoshop gradient locations run from 0 to 4096.
	int midpoint = 50;
	RGBA color{};
	bool operator==(GradientStop const&) const = default;
};

struct LayerAdjustment {
	AdjustmentKind kind = AdjustmentKind::None;
	std::array<int, 12> values{};
	RGBA color{0, 0, 0, 255};
	RGBA color2{255, 255, 255, 255};
	std::vector<GradientStop> gradient_colors, gradient_opacity;
	static constexpr std::array<int, 5> curve_inputs{0, 64, 128, 192, 255};
	std::array<uint8_t, 256> CurveTable() const;
	bool operator==(LayerAdjustment const&) const = default;
};

enum class FrameShape { Rectangle, Ellipse, Selection };

struct FrameContent {
	FrameShape shape = FrameShape::Rectangle;
	int source_width = 0, source_height = 0;
	std::shared_ptr<std::vector<uint8_t> const> source;
	RectI image; // Scaled image bounds relative to the layer mask.
	bool flip_horizontal = false, flip_vertical = false;
	int rotation = 0;
	float offset_x = 0, offset_y = 0; // Subpixel remainder of the transformed centre.
	bool SetCenter(double x, double y);
};

struct Layer {
	int id = 0;
	std::string name;
	int x = 0;
	int y = 0;
	int width = 0;
	int height = 0;
	std::vector<uint8_t> rgba; // Straight RGBA (width * height * 4)

	bool has_mask = false;
	bool mask_enabled = true;
	std::vector<uint8_t> mask; // Grayscale (width * height), 255=visible, 0=hidden

	bool visible = true;
	bool is_group = false;
	bool group_expanded = true;
	int parent_group_id = 0; // 0 == top-level
	bool is_reference = false; // Video frame reference (excluded on ASS embed save)
	bool clipped = false; // Clip to the first unclipped sibling below this layer
	LayerAdjustment adjustment;

	BlendMode blend_mode = BlendMode::Normal;
	int opacity = 100;      // 0..100
	int fill_opacity = 100; // 0..100

	bool lock_transparent = false;
	bool lock_pixels = false;
	bool lock_position = false;
	bool lock_all = false;

	LayerEffects effects;
	TextMetadata text_meta;
	std::shared_ptr<FrameContent const> frame;

	bool IsParametric() const { return adjustment.kind != AdjustmentKind::None; }
	bool IsFill() const { return IsParametric() && adjustment.kind <= AdjustmentKind::Pattern; }
	bool IsAdjustment() const { return IsParametric() && !IsFill(); }
	bool IsLockedForPaint(bool editing_mask = false) const {
		return lock_all || lock_pixels || is_reference || is_group || (IsParametric() && !(editing_mask && has_mask));
	}
	bool IsLockedForErase(bool editing_mask) const {
		return IsLockedForPaint(editing_mask) || (lock_transparent && !(editing_mask && has_mask));
	}
	bool IsLockedForMove(bool editing_mask = false) const {
		return lock_all || lock_position || is_reference || is_group || (IsParametric() && !(editing_mask && has_mask));
	}
	bool IsEmpty() const { return width <= 0 || height <= 0 || rgba.empty(); }
	bool operator==(Layer const&) const = default;
};

struct PathAnchor {
	PointF pt;
	PointF in_ctrl;  // Absolute canvas coordinates
	PointF out_ctrl; // Absolute canvas coordinates
	bool has_in = false;
	bool has_out = false;
};

struct VectorPath {
	std::string name = "Work Path";
	std::vector<PathAnchor> anchors;
	bool closed = false;

	std::vector<PointF> Flatten(int subdivisions = 16) const;
};

struct SelectionMask {
	int width = 0;
	int height = 0;
	bool active = false;
	std::vector<uint8_t> alpha; // Canvas-sized grayscale (0..255)
	std::vector<uint8_t> last_alpha; // For Reselect (Shift+Ctrl+D)

	void Reset(int w, int h);
	void Clear();
	void SelectAll();
	void Reselect();
	void Invert();
	void CombineMask(std::vector<uint8_t> const& incoming, SelectionOp op);
	void SetRect(RectI rect, SelectionOp op, int feather = 0);
	void SetEllipse(RectI rect, SelectionOp op, int feather = 0, bool antialias = true);
	void SetPolygon(std::vector<PointF> const& pts, SelectionOp op, int feather = 0, bool antialias = true);
	void Feather(int radius);
	void Expand(int px);
	void Contract(int px);
	void UpdateActiveFlag();
	RectI Bounds() const;
	uint8_t Sample(int x, int y) const;
	bool operator==(SelectionMask const&) const = default;
};

enum class BrushSymmetry { Off, Vertical, Horizontal, Dual, Diagonal };

struct BrushSettings {
	int size = 20;
	int hardness = 85; // 0..100
	int opacity = 100; // 1..100
	int flow = 100;    // 1..100
	float spacing = 0.15f;
	BlendMode mode = BlendMode::Normal;
	bool pencil = false;
	int angle = 0;
	int roundness = 100;
	BrushSymmetry symmetry = BrushSymmetry::Off;
};

struct StrokeState {
	bool active = false;
	int layer_index = -1;
	bool on_mask = false;
	bool is_eraser = false;
	bool is_clone = false;
	bool is_heal = false;
	bool is_history = false;
	bool is_retouch = false;
	RetouchKind retouch_kind = RetouchKind::Blur;
	ToneRange tone_range = ToneRange::Midtones;
	int retouch_strength = 50;
	RGBA color{0, 0, 0, 255};
	BrushSettings brush;
	PointF last_pos{};
	float carry_dist = 0.f;
	PointF clone_offset{};
	std::vector<uint8_t> clone_composite;
	struct Tile {
		std::vector<uint8_t> original;
		std::vector<float> coverage; // Accumulated opacity, including sub-byte flow
	};
	std::vector<Tile> tiles; // Pre-stroke pixels and accumulated flow for touched areas only
	std::vector<uint8_t> kernel_patch; // Per-dab source for Blur and Sharpen
	std::vector<uint8_t> smudge_pickup; // RGBA brush buffer for Smudge
	int smudge_size = 0;
	RectI dirty_rect{};
	// Latest input event only: original, X/diagonal, Y, and XY reflections.
	std::array<RectI, 4> frame_dirty{};
};

// Immutable native PSD captured by Photoshop. Share it across the undo stack.
using PhotoshopSource = std::shared_ptr<std::vector<uint8_t> const>;
inline constexpr size_t kMaxPhotoshopSourceBytes = 512 * 1024 * 1024;

using SavedSelections = std::map<std::string, std::shared_ptr<SelectionMask const>>;

struct DocumentSnapshot {
	PhotoshopSource photoshop_source;
	std::string action_name;
	int width = 0;
	int height = 0;
	int dpi = 72;
	std::vector<std::shared_ptr<Layer const>> layers;
	int active_layer = 0;
	bool editing_mask = false;
	std::shared_ptr<SelectionMask const> selection;
	SavedSelections saved_selections;
	std::vector<int> guides_x, guides_y;
	std::vector<VectorPath> paths;
	int active_path = -1;
};

struct ColorBalanceParams {
	std::array<int, 3> shadows{0, 0, 0};    // Cyan-Red, Magenta-Green, Yellow-Blue (-100..100)
	std::array<int, 3> midtones{0, 0, 0};
	std::array<int, 3> highlights{0, 0, 0};
	bool preserve_luminosity = true;
};

struct BlackWhiteParams {
	int reds = 40;
	int yellows = 60;
	int greens = 40;
	int cyans = 60;
	int blues = 20;
	int magentas = 80;
};

struct CurvesParams {
	std::array<uint8_t, 256> rgb;
	std::array<uint8_t, 256> r;
	std::array<uint8_t, 256> g;
	std::array<uint8_t, 256> b;
	CurvesParams();
};

class Document {
public:
	std::string name = "Untitled-1";
	std::string source_path;
	PhotoshopSource photoshop_source;
	int width = 1920;
	int height = 1080;
	int dpi = 72;
	int next_layer_id = 1;

	std::vector<Layer> layers; // Bottom-to-top
	int active_layer = 0;
	bool editing_mask = false;

	bool channel_r = true;
	bool channel_g = true;
	bool channel_b = true;
	std::string visible_alpha_channel;
	bool alpha_overlay = false;

	SelectionMask selection;
	SavedSelections saved_selections;
	std::vector<int> guides_x, guides_y;
	std::vector<VectorPath> paths;
	int active_path = -1;

	std::vector<DocumentSnapshot> history;
	int history_index = -1;
	bool previewing_filter = false;
	int history_brush_index = 0;
	static constexpr size_t kMaxHistory = 40;

	StrokeState stroke;
	// View state belongs to the tab, independent of undo and exported files.
	struct Viewport { double zoom, center_x, center_y; };
	std::optional<Viewport> viewport;
	MeasureData measurements;

	Document() = default;
	static Document CreateBlank(std::string title, int w, int h, int dpi_val,
		std::optional<RGBA> bg_fill = std::nullopt, std::string layer_name = "Layer 1");
	static Document CreateFromImage(std::string title, int w, int h,
		std::vector<uint8_t> rgba, std::string layer_name = "Layer 1", int dpi = 72);

	// History
	void PushHistory(std::string const& action);
	bool CanUndo() const { return history_index > 0; }
	bool CanRedo() const { return history_index >= 0 && history_index + 1 < static_cast<int>(history.size()); }
	bool Undo();
	bool Redo();
	bool JumpToHistory(int index);

	// Layer management
	Layer *ActiveLayer();
	Layer const *ActiveLayer() const;
	bool IsLayerVisibleInHierarchy(int index) const;
	int AddEmptyLayer(std::string const& layer_name = "", int insert_after = -1);
	int AddAdjustmentLayer(std::string const& name, LayerAdjustment const& adjustment, int opacity = 100);
	bool CanToggleClippingMask(int index) const;
	bool ToggleClippingMask(int index);
	void UpdateFillLayer(Layer& layer) const;
	int AddImageLayer(std::string const& layer_name, int w, int h,
		std::vector<uint8_t> rgba, int x = 0, int y = 0, bool is_reference = false, TextMetadata text = {});
	bool UpdateFromComposite(std::string title, int w, int h, std::vector<uint8_t> pixels, std::string previous_layers,
		PhotoshopSource source = {});
	int AddGroup(std::string const& group_name = "", std::vector<int> const& member_ids = {});
	int LayerRangeStart(int index) const;
	std::vector<int> LayerSelectionIndices(std::span<int const> selected_ids) const;
	bool UngroupLayer(int index);
	int DuplicateActiveLayer(std::string const& copy_name = {});
	std::vector<int> DuplicateLayers(std::span<int const> selected_ids,
		std::function<std::string(std::string const&)> const& copy_name = {});
	bool DeleteLayer(int index);
	bool MoveLayer(int from_index, int to_index);
	bool MoveLayer(int from_index, int target, LayerDrop placement);
	bool MoveLayers(std::span<int const> selected_ids, int target, LayerDrop placement);
	bool CanMergeLayers(std::span<int const> selected_ids) const;
	bool MergeLayers(std::span<int const> selected_ids);
	bool MergeDown(int index);
	void MergeVisible();
	void FlattenImage();
	void AddLayerMask(int index, bool reveal_all = true);
	void DeleteLayerMask(int index, bool apply_first = false);
	void InvertLayerMask(int index);
	void EnsureLayerCoversCanvas(Layer& layer);
	void SetReferenceLayer(int w, int h, std::vector<uint8_t> rgba, std::string const& label, bool visible = true);
	int FindReferenceLayer() const;

	// Compositing
	std::vector<uint8_t> CompositeLayers(std::span<Layer const> stack, RectI region,
		bool include_reference, bool apply_channels, bool force_visible = false) const;
	std::vector<uint8_t> Composite(bool include_reference = true, bool apply_channels = false) const;
	std::vector<uint8_t> CompositeRegion(RectI region, bool include_reference = true, bool apply_channels = false) const;
	RGBA SampleColor(int cx, int cy, int sample_radius = 0, bool all_layers = true) const;
	std::array<int, 256> ComputeHistogram(int channel = 0) const; // 0=RGB, 1=R, 2=G, 3=B

	// Selection helpers
	void MagicWandSelect(int cx, int cy, int tolerance, bool contiguous, bool antialias,
		bool sample_all_layers, SelectionOp op);
	void SelectAll();
	void Deselect();
	void Reselect();
	void InverseSelection();
	void FeatherSelection(int radius);
	void ExpandSelection(int px);
	void ContractSelection(int px);

	// Clipboard / Edit operations on active layer + selection
	struct CutCopyBuffer {
		int x = 0, y = 0, width = 0, height = 0;
		std::vector<uint8_t> rgba;
		bool IsOk() const { return width > 0 && height > 0 && rgba.size() == static_cast<size_t>(width) * height * 4; }
	};
	CutCopyBuffer CopySelection(bool merged = false) const;
	CutCopyBuffer CutSelection();
	int PasteBuffer(CutCopyBuffer buf, std::string const& layer_name = "Layer", bool in_place = false);
	void ClearSelection();
	void FillSelection(RGBA color, int opacity = 100);
	int LayerViaCopy(bool cut = false, std::string const& layer_name = {});

	// Painting / Retouching strokes
	void BeginBrushStroke(PointF pos, RGBA color, BrushSettings const& settings, bool eraser);
	void BeginCloneStroke(PointF pos, PointF src_pos, BrushSettings const& settings, bool sample_all_layers);
	void BeginHealStroke(PointF pos, BrushSettings const& settings);
	void BeginHistoryStroke(PointF pos, BrushSettings const& settings);
	void BeginRetouchStroke(PointF pos, RetouchKind kind, ToneRange range, int strength, BrushSettings const& settings);
	RectI ContinueStroke(PointF pos);
	RectI RepeatDab();
	void EndStroke(std::string const& history_label);

	// One-shot painting tools
	void PaintBucket(int cx, int cy, RGBA color, int tolerance, bool contiguous,
		bool antialias, bool sample_all_layers, int opacity);
	void MagicEraser(int cx, int cy, int tolerance, bool contiguous, bool antialias, int opacity);
	void ApplyGradient(LayerAdjustment const& gradient, int opacity, BlendMode mode);
	void DrawShape(ShapeKind kind, RectI bounds, PointF line_p0, PointF line_p1,
		bool fill_enabled, RGBA fill_color,
		bool stroke_enabled, RGBA stroke_color, int stroke_width,
		int corner_radius, int polygon_sides, bool antialias);

	// Vector Path actions
	void LoadPathAsSelection(int path_idx, SelectionOp op, int feather = 0);
	void FillPath(int path_idx, RGBA color, int opacity = 100);
	void StrokePath(int path_idx, RGBA color, BrushSettings const& settings);

	// Transform & Geometry
	bool ResizeImage(int new_w, int new_h, ResampleMethod method = ResampleMethod::Bicubic,
		int resolution = 0, bool scale_styles = false);
	bool ResizeCanvas(int new_w, int new_h, int anchor_x, int anchor_y,
		std::optional<RGBA> fill = std::nullopt, std::string extension_name = "Canvas Extension");
	bool RevealAll();
	bool Crop(RectI rect, bool delete_cropped = true);
	enum class TrimSource { Transparent, TopLeft, BottomRight };
	bool Trim(TrimSource source, bool top, bool bottom, bool left, bool right);
	bool TrimTransparent() { return Trim(TrimSource::Transparent, true, true, true, true); }
	bool RotateCanvas(double radians, bool expand = true);
	bool RotateCanvas90CW();
	bool RotateCanvas90CCW();
	bool RotateCanvas180();
	bool FlipCanvasHorizontal();
	bool FlipCanvasVertical();
	void AlignLayerToCanvas(int index, int align_h, int align_v); // -1, 0, +1 (or -2 to ignore axis)

	// Image Adjustments (all respect active selection & lock_transparent!)
	void AdjustBrightnessContrast(int brightness, int contrast); // -100..100
	void AdjustLevels(int in_black, float gamma, int in_white, int out_black, int out_white, int channel = 0);
	void AdjustCurves(CurvesParams const& params);
	void AdjustExposure(float exposure, float offset, float gamma);
	void AdjustHueSaturation(int hue, int saturation, int lightness, bool colorize = false);
	void AdjustColorBalance(ColorBalanceParams const& params);
	void AdjustBlackAndWhite(BlackWhiteParams const& params);
	void AdjustInvert();
	void AdjustThreshold(int level);
	void AdjustPosterize(int levels);
	void AdjustDesaturate();
	void AutoTone();
	void AutoContrast();
	void AutoColor();

	// Filters (all respect active selection!)
	void FilterGaussianBlur(float radius);
	void FilterBoxBlur(int radius);
	void FilterMotionBlur(float angle_deg, int distance);
	void FilterRadialBlur(int amount, bool spin);
	void FilterUnsharpMask(int amount_pct, float radius, int threshold);
	void FilterSharpenMore();
	void FilterAddNoise(int amount_pct, bool monochrome);
	void FilterMedian(int radius);
	void FilterMosaic(int cell_size);
	void FilterFindEdges();
	void FilterEmboss(float angle_deg, int height, int amount_pct);
	void FilterHighPass(float radius);
	void FilterOffset(int dx, int dy, bool wrap = true);
	void FilterMinMax(int radius, bool is_max);

	// Helper for live preview without pushing history
	void ApplyPixelTransformPreview(Layer& target,
		std::vector<uint8_t> const& original_rgba,
		std::function<void(uint8_t *rgba, int w, int h)> const& fn) const;
};

// Free image helpers
inline int CanvasOffset(int delta, int anchor) {
	return anchor < 0 ? 0 : anchor > 0 ? delta : delta / 2;
}
bool CanResizeImage(Document const& doc, RectI rect, int w, int h, bool trim);
uint32_t RasterChecksum(int width, int height, std::vector<uint8_t> const& pixels);
std::vector<uint8_t> RenderFrame(FrameContent const& frame, RectI image, int width, int height,
	ResampleMethod method = ResampleMethod::Bicubic);
bool CanClipTo(Layer const& layer, Layer const& below);
void ApplyColorAdjustment(uint8_t *rgba, int w, int h, LayerAdjustment const& adjustment);
std::vector<uint8_t> ResampleRGBA(std::vector<uint8_t> const& src, int sw, int sh,
	int dw, int dh, ResampleMethod method, RectI region = {});
std::vector<uint8_t> ResizeMask(std::vector<uint8_t> const& mask, int w, int h, int nw, int nh,
	ResampleMethod method);
std::vector<uint8_t> GaussianBlurAlpha(std::vector<uint8_t> const& src, int w, int h, float radius);
std::vector<uint8_t> GaussianBlurRGBA(std::vector<uint8_t> const& src, int w, int h, float radius);
RGBA BlendPixel(RGBA dst, RGBA src, BlendMode mode, float opacity);
void RgbToHsl(float r, float g, float b, float& h, float& s, float& l);
void HslToRgb(float h, float s, float l, float& r, float& g, float& b);
void RgbToHsv(float r, float g, float b, float& h, float& s, float& v);
void HsvToRgb(float h, float s, float v, float& r, float& g, float& b);

} // namespace image_editor
