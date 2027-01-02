// Copyright (c) 2026, Aegisub-smzase contributors
//
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.

#include <main.h>

#include "../../src/image_editor_doc.h"
#include "../../src/image_editor_gradient.h"

using namespace image_editor;

TEST(lagi_image_editor, layer_via_copy_duplicates_the_entire_layer_without_a_selection) {
	auto doc = Document::CreateBlank("Copy", 8, 8, 72);
	doc.AddImageLayer("Type", 2, 2, std::vector<uint8_t>(16, 255), -1, 3);
	auto& source = *doc.ActiveLayer();
	source.text_meta.active = true;
	source.text_meta.text = "Title";
	source.has_mask = true;
	source.mask = {0, 32, 128, 255};
	source.effects.enabled = source.effects.stroke = true;
	source.opacity = 67;
	source.blend_mode = BlendMode::Multiply;
	doc.PushHistory("Style");
	EXPECT_EQ(doc.LayerViaCopy(true), -1);
	ASSERT_EQ(doc.LayerViaCopy(), 2);
	auto const& copy = *doc.ActiveLayer();
	EXPECT_NE(copy.id, doc.layers[1].id);
	EXPECT_EQ(copy.x, -1);
	EXPECT_EQ(copy.y, 3);
	EXPECT_EQ(copy.width, 2);
	EXPECT_EQ(copy.height, 2);
	EXPECT_EQ(copy.text_meta.text, "Title");
	EXPECT_EQ(copy.mask, doc.layers[1].mask);
	EXPECT_TRUE(copy.effects.stroke);
	EXPECT_EQ(copy.opacity, 67);
	EXPECT_EQ(copy.blend_mode, BlendMode::Multiply);
	ASSERT_TRUE(doc.Undo());
	EXPECT_EQ(doc.layers.size(), 2u);
}

TEST(lagi_image_editor, layer_via_cut_keeps_selection_position_and_undoes_in_one_step) {
	auto doc = Document::CreateBlank("Cut", 8, 8, 72, RGBA{200, 80, 20, 255});
	doc.selection.SetRect({0, 0, 2, 3}, SelectionOp::Replace);
	doc.PushHistory("Select");
	ASSERT_EQ(doc.LayerViaCopy(true), 1);
	EXPECT_EQ(doc.ActiveLayer()->x, 0);
	EXPECT_EQ(doc.ActiveLayer()->y, 0);
	EXPECT_EQ(doc.ActiveLayer()->width, 2);
	EXPECT_EQ(doc.ActiveLayer()->height, 3);
	EXPECT_EQ(doc.ActiveLayer()->rgba[3], 255);
	EXPECT_EQ(doc.layers.front().rgba[3], 0);
	EXPECT_EQ(doc.layers.front().rgba[11], 255);
	EXPECT_FALSE(doc.selection.active);
	ASSERT_TRUE(doc.Undo());
	ASSERT_EQ(doc.layers.size(), 1u);
	EXPECT_EQ(doc.layers.front().rgba[3], 255);
	EXPECT_TRUE(doc.selection.active);
	ASSERT_TRUE(doc.Redo());
	ASSERT_EQ(doc.layers.size(), 2u);
	EXPECT_EQ(doc.layers.front().rgba[3], 0);
	EXPECT_FALSE(doc.selection.active);
	doc.Reselect();
	doc.active_layer = 0;
	EXPECT_EQ(doc.LayerViaCopy(), -1);
	EXPECT_TRUE(doc.selection.active);
}

TEST(lagi_image_editor, paste_in_place_preserves_original_offset_and_clears_selection_in_one_step) {
	auto doc = Document::CreateBlank("Paste", 12, 12, 72, RGBA{9, 30, 75, 128});
	doc.selection.SetRect({0, 3, 4, 2}, SelectionOp::Replace);
	doc.PushHistory("Select");
	auto pixels = doc.CopySelection();
	ASSERT_EQ(doc.PasteBuffer(pixels, "In place", true), 1);
	EXPECT_EQ(doc.ActiveLayer()->x, 0);
	EXPECT_EQ(doc.ActiveLayer()->y, 3);
	EXPECT_EQ(doc.ActiveLayer()->rgba, pixels.rgba);
	EXPECT_FALSE(doc.selection.active);
	ASSERT_TRUE(doc.Undo());
	EXPECT_TRUE(doc.selection.active);
	ASSERT_EQ(doc.PasteBuffer(pixels), 1);
	EXPECT_EQ(doc.ActiveLayer()->x, 4);
	EXPECT_EQ(doc.ActiveLayer()->y, 5);
	EXPECT_FALSE(doc.CanRedo());
}

TEST(lagi_image_editor, locked_transparency_protects_pixels_but_allows_copying) {
	auto doc = Document::CreateBlank("Lock", 8, 8, 72, RGBA{25, 50, 75, 160});
	doc.ActiveLayer()->lock_transparent = true;
	doc.selection.SetRect({0, 0, 2, 2}, SelectionOp::Replace);
	auto original = doc.ActiveLayer()->rgba;
	doc.ClearSelection();
	EXPECT_FALSE(doc.CutSelection().IsOk());
	EXPECT_EQ(doc.LayerViaCopy(true), -1);
	doc.BeginBrushStroke({0.5f, 0.5f}, {}, BrushSettings{}, true);
	EXPECT_FALSE(doc.stroke.active);
	doc.EndStroke("Eraser");
	doc.MagicEraser(0, 0, 0, true, false, 100);
	EXPECT_EQ(doc.ActiveLayer()->rgba, original);
	EXPECT_FALSE(doc.CanUndo());
	ASSERT_EQ(doc.LayerViaCopy(), 1);
	EXPECT_EQ(doc.ActiveLayer()->x, 0);
	EXPECT_EQ(doc.ActiveLayer()->rgba[3], 160);
	EXPECT_EQ(doc.layers.front().rgba, original);
}

TEST(lagi_image_editor, erasing_a_mask_does_not_change_locked_layer_pixels) {
	auto doc = Document::CreateBlank("Mask", 4, 4, 72, RGBA{25, 50, 75, 160});
	doc.ActiveLayer()->lock_transparent = true;
	doc.AddLayerMask(0, true);
	doc.ActiveLayer()->mask[0] = 96;
	auto original = doc.ActiveLayer()->rgba;
	doc.MagicEraser(1, 0, 0, true, false, 100);
	EXPECT_EQ(doc.ActiveLayer()->mask[0], 96);
	EXPECT_EQ(doc.ActiveLayer()->mask[1], 0);
	doc.selection.SetRect({0, 0, 1, 1}, SelectionOp::Replace);
	auto buf = doc.CutSelection();
	ASSERT_TRUE(buf.IsOk());
	EXPECT_EQ(buf.rgba, (std::vector<uint8_t>{96, 96, 96, 255}));
	EXPECT_EQ(doc.ActiveLayer()->mask[0], 0);
	EXPECT_EQ(doc.ActiveLayer()->rgba, original);
}

TEST(lagi_image_editor, blend_modes_and_compositing) {
	// Multiply: 50% gray * 50% gray ~= 25% gray
	RGBA dst{128, 128, 128, 255};
	RGBA src{128, 128, 128, 255};
	RGBA mul = BlendPixel(dst, src, BlendMode::Multiply, 1.0f);
	EXPECT_NEAR(mul.r, 64, 2);
	EXPECT_EQ(mul.a, 255);

	// Screen: 50% gray screen 50% gray ~= 75% gray
	RGBA scr = BlendPixel(dst, src, BlendMode::Screen, 1.0f);
	EXPECT_NEAR(scr.r, 192, 2);
	EXPECT_EQ(scr.a, 255);

	// Difference: identical colors -> black
	RGBA diff = BlendPixel(dst, src, BlendMode::Difference, 1.0f);
	EXPECT_EQ(diff.r, 0);
	EXPECT_EQ(diff.g, 0);
	EXPECT_EQ(diff.b, 0);
}

TEST(lagi_image_editor, wide_image_preserves_aspect_and_row_stride) {
	std::vector<uint8_t> rgba(16384 * 4 * 4);
	for (int pixel = 0; pixel < 16384 * 4; ++pixel) {
		rgba[pixel * 4 + (pixel < 16384 * 2 ? 0 : 2)] = 255;
		rgba[pixel * 4 + 3] = 255;
	}
	auto doc = Document::CreateFromImage("Wide", 16384, 4, std::move(rgba));
	ASSERT_EQ(doc.width, 8192);
	ASSERT_EQ(doc.height, 2);
	auto const& pixels = doc.layers.front().rgba;
	EXPECT_EQ(pixels[0], 255);
	EXPECT_EQ(pixels[8192 * 4], 0);
	EXPECT_EQ(pixels[8192 * 4 + 2], 255);
}

TEST(lagi_image_editor, adjustment_brush_caps_strength_and_preserves_alpha) {
	auto doc = Document::CreateBlank("Brush", 16, 16, 72, RGBA{200, 50, 30, 140});
	BrushSettings brush;
	brush.size = 10;
	doc.BeginRetouchStroke({6.5f, 6.5f}, RetouchKind::Darken, ToneRange::Midtones, 50, brush);
	doc.ContinueStroke({10.5f, 6.5f});
	doc.EndStroke("Adjust");
	size_t offset = (6 * 16 + 7) * 4;
	EXPECT_EQ(doc.layers.front().rgba[offset], 100);
	EXPECT_EQ(doc.layers.front().rgba[offset + 3], 140);
	EXPECT_EQ(doc.layers.front().rgba.front(), 200);
	ASSERT_TRUE(doc.Undo());
	EXPECT_EQ(doc.layers.front().rgba[offset], 200);
}

TEST(lagi_image_editor, redo_restores_type_metadata) {
	auto doc = Document::CreateBlank("Text", 64, 64, 72);
	TextMetadata text;
	text.active = true;
	text.text = "Title\nSubtitle";
	text.align = 2;
	text.line_gap = 12;
	doc.AddImageLayer("Title", 1, 1, {255, 255, 255, 255}, 0, 0, false, text);
	ASSERT_TRUE(doc.Undo());
	ASSERT_TRUE(doc.Redo());
	auto const& restored = doc.ActiveLayer()->text_meta;
	EXPECT_TRUE(restored.active);
	EXPECT_EQ(restored.text, text.text);
	EXPECT_EQ(restored.align, 2);
	EXPECT_EQ(restored.line_gap, 12);
}

TEST(lagi_image_editor, layers_masks_effects_and_history) {
	auto doc = Document::CreateBlank("Test", 64, 64, 72, RGBA{255, 255, 255, 255});
	ASSERT_EQ(doc.layers.size(), 1u);
	EXPECT_FALSE(doc.CanUndo());

	// Add second layer and paint a red square in center
	doc.AddEmptyLayer("Red");
	EXPECT_TRUE(doc.CanUndo());
	doc.selection.SetRect({16, 16, 32, 32}, SelectionOp::Replace);
	doc.FillSelection(RGBA{255, 0, 0, 255}, 100);
	doc.Deselect();

	auto comp = doc.Composite(true, false);
	// Center pixel is pure red
	size_t c = (32 * 64 + 32) * 4;
	EXPECT_EQ(comp[c], 255);
	EXPECT_EQ(comp[c + 1], 0);
	EXPECT_EQ(comp[c + 2], 0);
	EXPECT_EQ(comp[c + 3], 255);
	// Corner pixel is white from layer 0
	EXPECT_EQ(comp[0], 255);
	EXPECT_EQ(comp[1], 255);
	EXPECT_EQ(comp[2], 255);

	// Layer mask hiding everything makes center white again
	doc.AddLayerMask(doc.active_layer, false);
	auto masked = doc.Composite(true, false);
	EXPECT_EQ(masked[c], 255);
	EXPECT_EQ(masked[c + 1], 255);
	EXPECT_EQ(masked[c + 2], 255);

	// Invert mask restores red
	doc.InvertLayerMask(doc.active_layer);
	auto unmasked = doc.Composite(true, false);
	EXPECT_EQ(unmasked[c], 255);
	EXPECT_EQ(unmasked[c + 1], 0);

	// Add Drop Shadow fx & Color Overlay
	auto *l = doc.ActiveLayer();
	l->effects.enabled = true;
	l->effects.color_overlay = true;
	l->effects.overlay_color = {0, 0, 255, 255};
	l->effects.overlay_opacity = 100;
	auto fx_comp = doc.Composite(true, false);
	EXPECT_EQ(fx_comp[c], 0);
	EXPECT_EQ(fx_comp[c + 2], 255);

	// Undo/Redo restores cleanly
	ASSERT_TRUE(doc.Undo());
	auto after_undo = doc.Composite(true, false);
	EXPECT_EQ(after_undo[c + 1], 255);
	ASSERT_TRUE(doc.Redo());
	auto after_redo = doc.Composite(true, false);
	EXPECT_EQ(after_redo[c + 1], 0);
}

TEST(lagi_image_editor, brush_magic_wand_magic_eraser_filters_and_transforms) {
	auto doc = Document::CreateBlank("Tools", 64, 64, 72, RGBA{240, 240, 240, 255});

	// Brush stroke in blue
	BrushSettings bs;
	bs.size = 12;
	bs.hardness = 100;
	bs.opacity = 100;
	bs.flow = 100;
	doc.BeginBrushStroke({20.f, 20.f}, RGBA{0, 80, 255, 255}, bs, false);
	doc.ContinueStroke({44.f, 20.f});
	doc.EndStroke("Brush");

	auto mid = doc.SampleColor(32, 20);
	EXPECT_EQ(mid.r, 0);
	EXPECT_EQ(mid.g, 80);
	EXPECT_EQ(mid.b, 255);

	// Magic Eraser on the white background leaves only the blue stroke!
	doc.MagicEraser(2, 2, 10, true, false, 100);
	auto corner = doc.SampleColor(2, 2);
	EXPECT_EQ(corner.a, 0);
	auto stroke_px = doc.SampleColor(32, 20);
	EXPECT_EQ(stroke_px.a, 255);
	EXPECT_EQ(stroke_px.b, 255);

	// Adjustments & Filters
	doc.AdjustInvert();
	auto inv = doc.SampleColor(32, 20);
	EXPECT_EQ(inv.r, 255);
	EXPECT_EQ(inv.b, 0);

	doc.FilterGaussianBlur(2.0f);
	doc.RotateCanvas90CW();
	EXPECT_EQ(doc.width, 64);
	EXPECT_EQ(doc.height, 64);

	doc.ResizeImage(32, 32, ResampleMethod::Bicubic);
	EXPECT_EQ(doc.width, 32);
	EXPECT_EQ(doc.height, 32);

	// Reference layer is excluded when exporting for ASS embedding
	std::vector<uint8_t> ref(32 * 32 * 4, 128);
	doc.SetReferenceLayer(32, 32, ref, "Video Frame", true);
	auto with_ref = doc.Composite(true, false);
	auto without_ref = doc.Composite(false, false);
	EXPECT_EQ(with_ref[3], 128);
	EXPECT_EQ(without_ref[3], 0);
}

TEST(lagi_image_editor, resize_scales_both_selections_named_channels_guides_and_styles_in_one_step) {
	auto doc = Document::CreateBlank("Mask", 3, 2, 72);
	doc.selection.SetRect({0, 1, 1, 1}, SelectionOp::Replace);
	doc.selection.Clear();
	doc.selection.SetRect({2, 0, 1, 1}, SelectionOp::Replace);
	doc.saved_selections["Matte"] = std::make_shared<SelectionMask>(doc.selection);
	doc.guides_x = {1};
	doc.guides_y = {2};
	auto& fx = doc.ActiveLayer()->effects;
	fx.stroke = true;
	fx.stroke_size = 3;
	doc.PushHistory("Setup");
	auto original = doc.selection;
	int index = doc.history_index;
	ASSERT_TRUE(doc.ResizeImage(6, 4, ResampleMethod::Nearest, 300, true));
	EXPECT_EQ(doc.history_index, index + 1);
	EXPECT_EQ(doc.dpi, 300);
	EXPECT_EQ(doc.ActiveLayer()->effects.stroke_size, 6);
	EXPECT_EQ(doc.guides_x.at(0), 2);
	EXPECT_EQ(doc.guides_y.at(0), 4);
	EXPECT_EQ(doc.selection.Sample(4, 1), 255);
	EXPECT_EQ(doc.selection.Sample(3, 1), 0);
	EXPECT_EQ(doc.selection, *doc.saved_selections.at("Matte"));
	doc.selection.Reselect();
	EXPECT_EQ(doc.selection.Sample(1, 3), 255);
	EXPECT_EQ(doc.selection.Sample(4, 1), 0);
	ASSERT_TRUE(doc.Undo());
	EXPECT_EQ(doc.dpi, 72);
	EXPECT_EQ(doc.selection, original);
	EXPECT_EQ(*doc.saved_selections.at("Matte"), original);
	EXPECT_EQ(doc.ActiveLayer()->effects.stroke_size, 3);
	ASSERT_TRUE(doc.Redo());
	EXPECT_EQ(doc.dpi, 300);
	EXPECT_EQ(doc.selection.Sample(5, 0), 255);
}

TEST(lagi_image_editor, resolution_only_reuses_pixels_and_invalid_retained_layers_abort_a_resize) {
	auto doc = Document::CreateFromImage("Tiny", 1, 1, {1, 2, 3, 4}, "Image", 96);
	auto pixels = doc.history.back().layers[0];
	ASSERT_TRUE(doc.ResizeImage(1, 1, ResampleMethod::Bicubic, 240));
	EXPECT_EQ(doc.dpi, 240);
	EXPECT_EQ(doc.history.back().layers[0], pixels);
	ASSERT_TRUE(doc.Undo());
	EXPECT_EQ(doc.dpi, 96);
	doc.AddImageLayer("Hidden", 4, 1, std::vector<uint8_t>(16, 255), -2, 0);
	doc.ActiveLayer()->visible = false;
	auto layers = doc.layers;
	int index = doc.history_index;
	EXPECT_FALSE(doc.ResizeImage(8192, 1, ResampleMethod::Bilinear, 72));
	EXPECT_FALSE(doc.ResizeImage(1, 1, ResampleMethod::Bicubic, 1201));
	EXPECT_EQ(doc.width, 1);
	EXPECT_EQ(doc.dpi, 96);
	EXPECT_EQ(doc.history_index, index);
	EXPECT_EQ(doc.layers, layers);
}

TEST(lagi_image_editor, canvas_extension_is_a_separate_border_and_reveal_all_recovers_hidden_content) {
	auto doc = Document::CreateBlank("Art", 2, 2, 72);
	doc.SetReferenceLayer(2, 2, std::vector<uint8_t>(16, 255), "Reference");
	doc.selection.SetRect({0, 0, 1, 1}, SelectionOp::Replace);
	doc.PushHistory("Setup");
	auto artwork = *doc.ActiveLayer();
	ASSERT_TRUE(doc.ResizeCanvas(4, 3, 1, 1, RGBA{10, 30, 50, 255}, "Border"));
	ASSERT_EQ(doc.layers.size(), 3u);
	EXPECT_TRUE(doc.layers.front().is_reference);
	EXPECT_EQ(doc.layers[1].name, "Border");
	EXPECT_EQ(doc.ActiveLayer()->id, artwork.id);
	EXPECT_EQ(doc.ActiveLayer()->rgba, artwork.rgba);
	EXPECT_EQ(doc.selection.Sample(2, 1), 255);
	auto rgba = doc.Composite(false, false);
	EXPECT_EQ(rgba[0], 10);
	EXPECT_EQ(rgba[3], 255);
	EXPECT_EQ(rgba[(4 + 2) * 4 + 3], 0);
	ASSERT_TRUE(doc.Undo());
	EXPECT_EQ(*doc.ActiveLayer(), artwork);
	doc.AddImageLayer("Outside", 4, 3, std::vector<uint8_t>(48, 144), -1, -1);
	ASSERT_TRUE(doc.RevealAll());
	EXPECT_EQ(doc.width, 4);
	EXPECT_EQ(doc.height, 3);
	EXPECT_EQ(doc.ActiveLayer()->x, 0);
	EXPECT_EQ(doc.ActiveLayer()->y, 0);
	EXPECT_EQ(doc.selection.Sample(1, 1), 255);
	int index = doc.history_index;
	ASSERT_TRUE(doc.RevealAll());
	EXPECT_EQ(doc.history_index, index);
}

TEST(lagi_image_editor, trim_uses_the_selected_corner_and_only_the_requested_edges) {
	auto doc = Document::CreateBlank("Trim", 5, 3, 72, RGBA{255, 255, 255});
	doc.AddImageLayer("Mark", 1, 1, {32, 64, 128, 255}, 2, 1);
	ASSERT_TRUE(doc.TrimTransparent());
	EXPECT_EQ(doc.width, 5);
	ASSERT_TRUE(doc.Trim(Document::TrimSource::TopLeft, true, false, false, true));
	EXPECT_EQ(doc.width, 3);
	EXPECT_EQ(doc.height, 2);
	EXPECT_EQ(doc.Composite(false, false)[2 * 4], 32);
	ASSERT_TRUE(doc.Undo());
	EXPECT_EQ(doc.width, 5);
	ASSERT_TRUE(doc.Trim(Document::TrimSource::BottomRight, true, true, true, true));
	EXPECT_EQ(doc.width, 1);
	EXPECT_EQ(doc.height, 1);
	EXPECT_EQ(doc.Composite(false, false), (std::vector<uint8_t>{32, 64, 128, 255}));
}

TEST(lagi_image_editor, quarter_turns_and_flips_are_lossless_even_with_hidden_color_and_masks) {
	std::vector<uint8_t> rgba{1,2,3,0, 4,5,6,10, 7,8,9,255, 10,11,12,33, 13,14,15,70, 16,17,18,255};
	auto doc = Document::CreateFromImage("Grid", 3, 2, rgba);
	doc.AddLayerMask(doc.active_layer, true);
	doc.ActiveLayer()->mask = {1, 2, 3, 4, 5, 6};
	doc.selection.alpha = doc.ActiveLayer()->mask;
	doc.selection.UpdateActiveFlag();
	doc.guides_x = {1};
	doc.guides_y = {2};
	doc.PushHistory("Mask");
	auto old = doc.layers;
	ASSERT_TRUE(doc.RotateCanvas90CW());
	EXPECT_EQ(doc.width, 2);
	EXPECT_EQ(doc.height, 3);
	EXPECT_EQ(doc.selection.alpha, (std::vector<uint8_t>{4, 1, 5, 2, 6, 3}));
	EXPECT_EQ(doc.ActiveLayer()->mask, doc.selection.alpha);
	EXPECT_EQ(doc.guides_x.at(0), 0);
	EXPECT_EQ(doc.guides_y.at(0), 1);
	ASSERT_TRUE(doc.RotateCanvas90CCW());
	EXPECT_EQ(doc.layers, old);
	ASSERT_TRUE(doc.FlipCanvasVertical());
	ASSERT_TRUE(doc.FlipCanvasHorizontal());
	ASSERT_TRUE(doc.RotateCanvas180());
	EXPECT_EQ(doc.layers, old);
	EXPECT_EQ(doc.selection.alpha, old.front().mask);
}

TEST(lagi_image_editor, gradient_geometry_follows_canvas_edits_and_retains_matching_pixels) {
	auto doc = Document::CreateBlank("Gradient", 100, 50, 72);
	auto gradient = GradientFromDrag({20, 10}, {80, 10}, doc.width, doc.height, {});
	doc.AddAdjustmentLayer("Fill", gradient);
	auto check = [&](PointF from, PointF to) {
		auto layer = *doc.ActiveLayer();
		ASSERT_EQ(layer.adjustment.kind, AdjustmentKind::Gradient);
		auto bounds = GradientBounds(layer, doc.width, doc.height);
		auto endpoints = GradientEndpoints(layer.adjustment, bounds);
		EXPECT_NEAR(endpoints.first.x, from.x, .04);
		EXPECT_NEAR(endpoints.first.y, from.y, .04);
		EXPECT_NEAR(endpoints.second.x, to.x, .04);
		EXPECT_NEAR(endpoints.second.y, to.y, .04);
		doc.UpdateFillLayer(layer);
		EXPECT_EQ(layer.rgba, doc.ActiveLayer()->rgba);
	};
	doc.Crop({10, 5, 80, 40});
	check({10, 5}, {70, 5});
	doc.ResizeCanvas(100, 60, 1, 1);
	check({30, 25}, {90, 25});
	doc.ResizeImage(200, 120);
	check({60, 50}, {180, 50});
	doc.RotateCanvas90CW();
	check({69, 60}, {69, 180});
	doc.RotateCanvas90CCW();
	check({60, 50}, {180, 50});
	doc.RotateCanvas180();
	check({139, 69}, {19, 69});
	doc.FlipCanvasHorizontal();
	check({60, 69}, {180, 69});
	doc.FlipCanvasVertical();
	check({60, 50}, {180, 50});
}

TEST(lagi_image_editor, gradient_mask_alignment_updates_once_on_stroke_commit_and_undo) {
	auto doc = Document::CreateBlank("Mask", 32, 16, 72);
	doc.selection.SetRect({0, 0, 16, 16}, SelectionOp::Replace);
	LayerAdjustment gradient{AdjustmentKind::Gradient, {0, 0, 100, 0, 0, 0, 0, 0, 0, 0, 0, 1}};
	doc.AddAdjustmentLayer("Fill", gradient);
	EXPECT_EQ(doc.ActiveLayer()->rgba[8 * 4], 128);
	doc.InvertLayerMask(doc.active_layer);
	EXPECT_EQ(doc.ActiveLayer()->rgba[8 * 4], 0);
	EXPECT_EQ(doc.ActiveLayer()->rgba[24 * 4], 128);
	doc.editing_mask = true;
	auto before = doc.ActiveLayer()->rgba;
	BrushSettings brush;
	brush.size = 4;
	brush.hardness = 100;
	doc.BeginBrushStroke({4, 8}, {255, 255, 255}, brush, false);
	doc.ContinueStroke({10, 8});
	EXPECT_EQ(doc.ActiveLayer()->rgba, before);
	doc.EndStroke("Brush");
	auto committed = *doc.ActiveLayer();
	EXPECT_NE(committed.rgba, before);
	doc.UpdateFillLayer(committed);
	EXPECT_EQ(committed.rgba, doc.ActiveLayer()->rgba);
	ASSERT_TRUE(doc.Undo());
	EXPECT_EQ(doc.ActiveLayer()->rgba, before);
	ASSERT_TRUE(doc.Redo());
	EXPECT_EQ(doc.ActiveLayer()->rgba, committed.rgba);
	doc.ActiveLayer()->mask_enabled = false;
	doc.PushHistory("Disable Layer Mask");
	EXPECT_EQ(doc.ActiveLayer()->rgba[16 * 4], 128);
}

TEST(lagi_image_editor, clipped_normal_composite_matches_single_pixel_blending) {
	for (int alpha : {0, 173, 255}) {
		RGBA base{48, 80, 213, static_cast<uint8_t>(alpha)};
		auto doc = Document::CreateBlank("Blend", 8, 2, 72, base);
		doc.AddImageLayer("Top", 3, 1, {181, 77, 9, 172, 94, 37, 243, 255, 4, 65, 66, 51}, 3, 1);
		auto& layer = *doc.ActiveLayer();
		layer.has_mask = true;
		layer.mask = {57, 255, 0};
		for (int opacity : {1, 71, 100}) {
			layer.opacity = opacity;
			auto pixels = doc.CompositeRegion({3, 1, 3, 1});
			ASSERT_EQ(pixels.size(), 12u);
			for (size_t i = 0; i < layer.mask.size(); ++i) {
				auto *p = layer.rgba.data() + 4 * i;
				RGBA src{p[0], p[1], p[2], static_cast<uint8_t>((p[3] * layer.mask[i] + 127) / 255)};
				auto *out = pixels.data() + 4 * i;
				RGBA dst = alpha ? base : RGBA{0, 0, 0, 0};
				EXPECT_EQ((RGBA{out[0], out[1], out[2], out[3]}), BlendPixel(dst, src, BlendMode::Normal, opacity / 100.f));
			}
		}
	}
}

TEST(lagi_image_editor, partial_redraw_includes_distant_shadows_and_masked_strokes) {
	auto doc = Document::CreateBlank("Effects", 180, 40, 72, RGBA{241, 11, 31, 255});
	doc.AddLayerMask(0, false);
	auto *layer = doc.ActiveLayer();
	for (int y = 10; y < 25; ++y)
		for (int x = 21; x < 32; ++x) layer->mask[y * doc.width + x] = 175;
	auto& fx = layer->effects;
	fx.enabled = fx.drop_shadow = fx.outer_glow = fx.stroke = true;
	fx.shadow_angle = 180;
	fx.shadow_distance = 120;
	fx.shadow_size = 2;
	fx.stroke_pos = StrokePosition::Center;
	auto full = doc.Composite();
	ASSERT_GT(full[(17 * doc.width + 146) * 4 + 3], 0);
	for (int x : {8, 25, 100, 140}) {
		auto region = doc.CompositeRegion({x, 17, 15, 1});
		auto start = full.begin() + (17 * doc.width + x) * 4;
		EXPECT_EQ(region, std::vector<uint8_t>(start, start + 15 * 4));
	}
}

TEST(lagi_image_editor, overlapping_clone_and_mask_strokes_keep_original_pixels_across_tiles) {
	auto doc = Document::CreateBlank("Clone", 137, 67, 72, RGBA{0, 0, 0, 255});
	for (int x = 0; x < doc.width; ++x) doc.ActiveLayer()->rgba[(65 * doc.width + x) * 4] = static_cast<uint8_t>(x);
	doc.PushHistory("Gradient");
	BrushSettings brush;
	brush.size = 8;
	brush.hardness = 100;
	brush.spacing = 0.125f;
	doc.BeginCloneStroke({50.5f, 65.5f}, {42.5f, 65.5f}, brush, false);
	doc.ContinueStroke({135.5f, 65.5f});
	doc.EndStroke("Clone");
	EXPECT_EQ(doc.SampleColor(130, 65).r, 122);
	ASSERT_TRUE(doc.Undo());
	EXPECT_EQ(doc.SampleColor(130, 65).r, 130);
	ASSERT_TRUE(doc.Redo());
	EXPECT_EQ(doc.SampleColor(130, 65).r, 122);
	auto rgba = doc.ActiveLayer()->rgba;
	doc.AddLayerMask(0, true);
	brush.opacity = 50;
	doc.BeginBrushStroke({60.5f, 65.5f}, {0, 0, 0, 255}, brush, false);
	doc.ContinueStroke({70.5f, 65.5f});
	doc.EndStroke("Mask");
	EXPECT_EQ(doc.ActiveLayer()->mask[65 * doc.width + 64], 128);
	EXPECT_EQ(doc.ActiveLayer()->rgba, rgba);
	ASSERT_TRUE(doc.Undo());
	EXPECT_EQ(doc.ActiveLayer()->mask[65 * doc.width + 64], 255);
	brush.opacity = 100;
	doc.ActiveLayer()->mask[65 * doc.width + 8] = 73;
	doc.BeginCloneStroke({64.5f, 65.5f}, {8.5f, 65.5f}, brush, false);
	doc.EndStroke("Clone Mask");
	EXPECT_EQ(doc.ActiveLayer()->mask[65 * doc.width + 64], 73);
	doc.AddEmptyLayer("Retouch");
	doc.BeginCloneStroke({64.5f, 65.5f}, {8.5f, 65.5f}, brush, true);
	doc.EndStroke("Clone Merged");
	auto offset = (65 * doc.width + 64) * 4;
	EXPECT_EQ(doc.ActiveLayer()->rgba[offset], 8);
	EXPECT_EQ(doc.ActiveLayer()->rgba[offset + 3], 73);
}

TEST(lagi_image_editor, blur_samples_clamped_edges_before_painting_the_dab) {
	auto doc = Document::CreateBlank("Blur", 3, 3, 72, RGBA{0, 0, 0, 200});
	doc.ActiveLayer()->rgba[0] = 180;
	BrushSettings brush;
	brush.size = 8;
	brush.hardness = 100;
	doc.BeginRetouchStroke({0.5f, 0.5f}, RetouchKind::Blur, ToneRange::Midtones, 100, brush);
	doc.EndStroke("Blur");
	auto const& pixels = doc.ActiveLayer()->rgba;
	EXPECT_EQ(pixels[0], 130);
	EXPECT_EQ(pixels[3], 200);
	EXPECT_EQ(pixels[4], 20);
	EXPECT_EQ(pixels[16], 10);
}

TEST(lagi_image_editor, gaussian_blur_uses_premultiplied_color_and_matching_mask_alpha) {
	std::vector<uint8_t> pixels(48 * 4, 0), mask(48, 0);
	for (int y = 0; y < 48; ++y) pixels[4 * y + 1] = 255;
	for (int y : {0, 20, 47}) {
		pixels[4 * y] = 192;
		pixels[4 * y + 1] = 0;
		pixels[4 * y + 3] = mask[y] = 255;
	}
	auto blur = GaussianBlurRGBA(pixels, 1, 48, 2.f);
	auto alpha = GaussianBlurAlpha(mask, 1, 48, 2.f);
	EXPECT_EQ(alpha.front(), alpha.back());
	EXPECT_GT(alpha[20], alpha[21]);
	EXPECT_EQ(alpha[19], alpha[21]);
	EXPECT_EQ(alpha[35], 0);
	for (int y = 0; y < 48; ++y) {
		EXPECT_EQ(blur[4 * y + 3], alpha[y]);
		EXPECT_EQ(blur[4 * y], alpha[y] ? 192 : 0);
		EXPECT_EQ(blur[4 * y + 1], 0);
	}
}

TEST(lagi_image_editor, history_brush_tracks_eviction_and_discards_abandoned_redo_states) {
	auto doc = Document::CreateBlank("History", 4, 4, 72, RGBA{0, 0, 0, 255});
	doc.AddEmptyLayer("Paint");
	for (int n = 1; n <= static_cast<int>(Document::kMaxHistory); ++n) {
		doc.ActiveLayer()->rgba[0] = static_cast<uint8_t>(n);
		doc.PushHistory("Paint");
		if (n == 7) doc.history_brush_index = doc.history_index;
	}
	ASSERT_EQ(doc.history.size(), Document::kMaxHistory);
	EXPECT_EQ(doc.history.front().layers.front(), doc.history.back().layers.front());
	EXPECT_EQ(doc.history.front().selection, doc.history.back().selection);
	doc.BeginHistoryStroke({0.5f, 0.5f}, BrushSettings{});
	doc.EndStroke("Restore");
	EXPECT_EQ(doc.ActiveLayer()->rgba[0], 7);
	doc.history_brush_index = doc.history_index;
	ASSERT_TRUE(doc.Undo());
	EXPECT_EQ(doc.ActiveLayer()->rgba[0], Document::kMaxHistory);
	doc.layers.front().rgba[0] = 100;
	doc.SelectAll();
	EXPECT_FALSE(doc.CanRedo());
	EXPECT_EQ(doc.history_brush_index, 0);
	ASSERT_TRUE(doc.Undo());
	EXPECT_EQ(doc.layers.front().rgba[0], 0);
	EXPECT_FALSE(doc.selection.active);
}

TEST(lagi_image_editor, photoshop_update_replaces_transparent_areas_and_preserves_the_source_tree) {
	auto doc = Document::CreateBlank("Logo", 2, 1, 72, RGBA{200, 80, 20, 255});
	doc.SetReferenceLayer(2, 1, std::vector<uint8_t>(8, 255), "Reference");
	doc.AddGroup("Original", {doc.ActiveLayer()->id});
	auto previous = doc.layers;
	std::vector<uint8_t> pixels{0, 0, 0, 0, 12, 13, 14, 128, 0, 0, 0, 0};
	doc.UpdateFromComposite("Photoshop", 3, 1, pixels, "Before");
	EXPECT_EQ(doc.Composite(false, false), pixels);
	EXPECT_TRUE(doc.IsLayerVisibleInHierarchy(0));
	EXPECT_FALSE(doc.IsLayerVisibleInHierarchy(1));
	ASSERT_TRUE(doc.Undo());
	EXPECT_EQ(doc.width, 2);
	EXPECT_EQ(doc.layers, previous);
	ASSERT_TRUE(doc.Redo());
	EXPECT_EQ(doc.Composite(false, false), pixels);
}

TEST(lagi_image_editor, alpha_channel_preview_obeys_dirty_bounds_and_never_changes_export) {
	auto doc = Document::CreateBlank("Channels", 3, 2, 72, RGBA{40, 50, 60, 255});
	auto image = doc.Composite(false);
	auto channel = std::make_shared<SelectionMask>();
	channel->Reset(3, 2);
	channel->alpha = {0, 1, 2, 3, 70, 255};
	channel->UpdateActiveFlag();
	doc.saved_selections["Alpha 1"] = channel;
	doc.visible_alpha_channel = "Alpha 1";
	RectI patch{1, 1, 2, 1};
	std::vector<uint8_t> expected{70, 70, 70, 255, 255, 255, 255, 255};
	EXPECT_EQ(doc.CompositeRegion(patch, true, true), expected);
	doc.alpha_overlay = true;
	auto overlay = doc.CompositeRegion(patch, true, true);
	EXPECT_GT(overlay[0], 40);
	EXPECT_EQ(overlay[4], 40);
	EXPECT_EQ(doc.Composite(false), image);
}
