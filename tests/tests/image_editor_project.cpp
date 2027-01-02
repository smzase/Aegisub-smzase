// Copyright (c) 2026, Aegisub-smzase contributors
//
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.

#include <main.h>

#include "../../src/image_editor_project.h"
#include "../../src/image_editor_gradient.h"

#include <numbers>

using namespace image_editor;

TEST(lagi_image_editor, editable_project_round_trip_excludes_video_and_previous_history) {
	// Cross a compression block boundary inside the bottom layer's pixels.
	auto doc = Document::CreateBlank("原稿", 513, 512, 300, RGBA{54, 99, 213, 160});
	doc.AddGroup("组");
	TextMetadata text;
	text.active = text.italic = text.underline = true;
	text.text = "字幕\nCaption";
	text.raster_checksum = 0xabcdefff;
	text.origin_x = -20;
	text.tracking = -200;
	doc.AddImageLayer("标题", 1, 1, {21, 42, 77, 160}, -2, 5, false, text);
	auto& title = *doc.ActiveLayer();
	title.effects.enabled = title.effects.bevel = title.effects.inner_shadow = true;
	title.effects.gradient_style = GradientStyle::Diamond;
	title.effects.pattern = LayerEffects::Pattern::Weave;
	title.effects.shadow_angle = -13.75f;
	title.blend_mode = BlendMode::HardMix;
	title.lock_position = true;
	title.opacity = 43;
	doc.selection.SetRect({2, 2, 4, 5}, SelectionOp::Replace);
	doc.saved_selections["选区"] = std::make_shared<SelectionMask>(doc.selection);
	LayerAdjustment adjust;
	adjust.kind = AdjustmentKind::GradientMap;
	adjust.values[0] = 3;
	adjust.color = {7, 96, 23, 55};
	doc.AddAdjustmentLayer("渐变映射", adjust);
	doc.ActiveLayer()->clipped = true;
	doc.ActiveLayer()->mask_enabled = false;
	doc.editing_mask = true;
	doc.layers.back().visible = false;
	doc.layers.back().group_expanded = false;
	doc.paths.push_back({"路径", {{{1.25f, 6}, {}, {2, 3}, false, true}}, false});
	doc.active_path = 0;
	doc.guides_x = {3, 77};
	doc.guides_y = {23};
	doc.channel_b = false;
	doc.SetReferenceLayer(1, 1, {1, 2, 3, 255}, "Video");
	auto encoded = SerializeProject(doc);
	ASSERT_GT(encoded.size(), kProjectMagic.size());
	EXPECT_EQ(encoded[kProjectMagic.size()], 1);
	auto restored = DeserializeProject(encoded);
	ASSERT_TRUE(restored);
	EXPECT_EQ(restored->name, doc.name);
	EXPECT_EQ(restored->dpi, doc.dpi);
	EXPECT_EQ(restored->active_layer, doc.active_layer - 1);
	EXPECT_TRUE(restored->editing_mask);
	EXPECT_FALSE(restored->channel_b);
	EXPECT_EQ(restored->layers, std::vector<Layer>(doc.layers.begin() + 1, doc.layers.end()));
	EXPECT_EQ(restored->selection, doc.selection);
	EXPECT_EQ(*restored->saved_selections.at("选区"), *doc.saved_selections.at("选区"));
	EXPECT_EQ(restored->guides_x, doc.guides_x);
	EXPECT_EQ(restored->guides_y, doc.guides_y);
	EXPECT_EQ(restored->active_path, 0);
	EXPECT_EQ(restored->paths.at(0).anchors.at(0).pt.x, 1.25f);
	EXPECT_FALSE(restored->CanUndo());
	EXPECT_EQ(SerializeProject(*restored), encoded);
}

TEST(lagi_image_editor, photoshop_source_belongs_to_project_revision_and_undo_state) {
	auto doc = Document::CreateBlank("Source", 2, 1, 72);
	std::vector<uint8_t> bytes{'8', 'B', 'P', 'S', 0, 1};
	bytes.resize(128, 27);
	auto source = std::make_shared<std::vector<uint8_t> const>(bytes);
	doc.UpdateFromComposite("Render", 2, 1, std::vector<uint8_t>(8, 125), "Original", source);
	ASSERT_TRUE(doc.Undo());
	EXPECT_FALSE(doc.photoshop_source);
	ASSERT_TRUE(doc.Redo());
	EXPECT_EQ(doc.photoshop_source, source);
	auto encoded = SerializeProject(doc);
	ASSERT_GT(encoded.size(), kProjectMagic.size());
	EXPECT_EQ(encoded[kProjectMagic.size()], 2);
	auto project = DeserializeProject(encoded);
	ASSERT_TRUE(project && project->photoshop_source);
	EXPECT_EQ(*project->photoshop_source, bytes);
	doc.photoshop_source = std::make_shared<std::vector<uint8_t> const>(128, uint8_t{27});
	EXPECT_TRUE(SerializeProject(doc).empty());
}

TEST(lagi_image_editor, project_keeps_independent_gradient_tracks_with_or_without_photoshop_source) {
	auto doc = Document::CreateBlank("Gradients", 12, 8, 72);
	LayerAdjustment fill;
	fill.kind = AdjustmentKind::Gradient;
	fill.values = {0, 45, 100};
	doc.AddAdjustmentLayer("Legacy", fill);
	auto legacy = SerializeProject(doc);
	ASSERT_GT(legacy.size(), kProjectMagic.size());
	EXPECT_EQ(legacy[kProjectMagic.size()], 1);
	auto old = DeserializeProject(legacy);
	ASSERT_TRUE(old);
	EXPECT_EQ(old->layers, doc.layers);

	fill.gradient_colors = {{0, 1, {23, 10, 41, 80}}, {2210, 43, {10, 30, 20}},
		{2210, 49, {254, 180, 11}}, {4096, 99, {4, 10, 21, 40}}};
	doc.AddAdjustmentLayer("Hard cut", fill);
	fill.values = {3, -31, 83, 1, -75, -1000000, 1000000, 1, 1, 1, 50, 7751};
	fill.gradient_opacity = {{0, 25, {9, 10, 11, 0}}, {1234, 71, {1, 2, 3, 128}}, {4096, 50, {0, 0, 0, 255}}};
	doc.AddAdjustmentLayer("Both tracks", fill);
	fill.gradient_colors.clear();
	doc.AddAdjustmentLayer("Opacity", fill);
	for (bool with_source : {false, true}) {
		if (with_source) {
			std::vector<uint8_t> psd{'8', 'B', 'P', 'S', 0, 1};
			psd.resize(64, 42);
			doc.photoshop_source = std::make_shared<std::vector<uint8_t> const>(psd);
		}
		auto encoded = SerializeProject(doc);
		ASSERT_GT(encoded.size(), kProjectMagic.size());
		EXPECT_EQ(encoded[kProjectMagic.size()], 3);
		auto restored = DeserializeProject(encoded);
		ASSERT_TRUE(restored);
		ASSERT_EQ(bool(restored->photoshop_source), with_source);
		if (with_source) EXPECT_EQ(*restored->photoshop_source, *doc.photoshop_source);
		EXPECT_EQ(restored->layers, doc.layers);
		EXPECT_EQ(SerializeProject(*restored), encoded);
	}
}

TEST(lagi_image_editor, project_checks_gradient_limits_before_saving) {
	auto doc = Document::CreateBlank("Bounds", 2, 1, 72);
	doc.AddAdjustmentLayer("Gradient", {AdjustmentKind::Gradient, {0, 45, 100}});
	auto& fill = doc.ActiveLayer()->adjustment;
	fill.values[5] = -1000000;
	auto restored = DeserializeProject(SerializeProject(doc));
	ASSERT_TRUE(restored);
	EXPECT_EQ(restored->ActiveLayer()->adjustment, fill);
	fill.values[5] = -1000001;
	EXPECT_TRUE(SerializeProject(doc).empty());
	fill.values[5] = 0;
	fill.gradient_opacity.resize(MaxGradientStops);
	EXPECT_FALSE(SerializeProject(doc).empty());
	fill.gradient_opacity.emplace_back();
	EXPECT_TRUE(SerializeProject(doc).empty());
	fill.gradient_opacity.resize(1);
	EXPECT_TRUE(SerializeProject(doc).empty());
	fill.gradient_opacity = {{2, 50}, {1, 50}};
	EXPECT_TRUE(SerializeProject(doc).empty());
	fill.gradient_opacity = {{0, 50}, {4096, 100}};
	EXPECT_TRUE(SerializeProject(doc).empty());
	fill.gradient_opacity = {{0, 50}, {4097, 50}};
	EXPECT_TRUE(SerializeProject(doc).empty());
	fill.gradient_opacity.back().position = 4096;
	doc.AddAdjustmentLayer("Gradient Map", {AdjustmentKind::GradientMap});
	doc.ActiveLayer()->adjustment.values[5] = 65537;
	EXPECT_TRUE(SerializeProject(doc).empty());
}

TEST(lagi_image_editor, project_preserves_selected_alpha_channel_and_overlay) {
	auto doc = Document::CreateBlank("Alpha", 3, 2, 72, RGBA{40, 50, 60, 255});
	doc.selection.SetRect({1, 0, 2, 1}, SelectionOp::Replace);
	doc.saved_selections["蒙版"] = std::make_shared<SelectionMask>(doc.selection);
	doc.visible_alpha_channel = "蒙版";
	for (bool overlay : {false, true}) {
		doc.alpha_overlay = overlay;
		auto restored = DeserializeProject(SerializeProject(doc));
		ASSERT_TRUE(restored);
		EXPECT_EQ(restored->visible_alpha_channel, doc.visible_alpha_channel);
		EXPECT_EQ(restored->alpha_overlay, overlay);
		EXPECT_EQ(restored->Composite(false, true), doc.Composite(false, true));
	}
	doc.saved_selections.clear();
	auto restored = DeserializeProject(SerializeProject(doc));
	ASSERT_TRUE(restored);
	EXPECT_TRUE(restored->visible_alpha_channel.empty());
	EXPECT_FALSE(restored->alpha_overlay);
}

TEST(lagi_image_editor, frame_keeps_its_source_until_pixels_are_edited) {
	auto doc = Document::CreateBlank("Frame", 3, 2, 72);
	doc.AddLayerMask(doc.active_layer, true);
	auto frame = std::make_shared<FrameContent>();
	frame->shape = FrameShape::Ellipse;
	frame->image = {-2, 0, 6, 2};
	frame->source_width = 3;
	frame->source_height = 1;
	frame->source = std::make_shared<std::vector<uint8_t> const>(std::vector<uint8_t>{
		24, 55, 80, 0, 188, 230, 12, 180, 14, 16, 20, 255});
	auto render = [&](RectI region) {
		return ResampleRGBA(*frame->source, 3, 1, 6, 2, ResampleMethod::Bicubic, region);
	};
	auto full = render({});
	doc.ActiveLayer()->frame = frame;
	doc.ActiveLayer()->rgba = render({2, 0, 3, 2});
	doc.PushHistory("Place in Frame");
	auto project = SerializeProject(doc);
	auto opened = DeserializeProject(project);
	ASSERT_TRUE(opened);
	ASSERT_TRUE(opened->ActiveLayer()->frame);
	EXPECT_EQ(*opened->ActiveLayer()->frame->source, *frame->source);
	EXPECT_EQ(SerializeProject(*opened), project);
	for (int y = 0; y < 2; ++y) {
		auto line = full.begin() + (6 * y + 2) * 4;
		EXPECT_TRUE(std::equal(line, line + 12, opened->ActiveLayer()->rgba.begin() + y * 12));
	}
	opened->ActiveLayer()->rgba[0] ^= 1;
	opened->PushHistory("Brush");
	EXPECT_FALSE(opened->ActiveLayer()->frame);
	ASSERT_TRUE(opened->Undo());
	EXPECT_TRUE(opened->ActiveLayer()->frame);
	frame->source_height = 2;
	EXPECT_TRUE(SerializeProject(doc).empty());
}

TEST(lagi_image_editor, rotated_frame_and_type_keep_editable_sources_through_save_and_reopen) {
	std::vector<uint8_t> colors{255,0,0,255, 0,255,0,255, 0,0,255,255, 4,5,6,255, 8,9,10,255, 16,18,20,255};
	auto doc = Document::CreateFromImage("Orientation", 3, 2, colors);
	doc.AddLayerMask(0, true);
	auto frame = std::make_shared<FrameContent>();
	frame->source_width = frame->image.w = 3;
	frame->source_height = frame->image.h = 2;
	frame->source = std::make_shared<std::vector<uint8_t> const>(colors);
	doc.layers[0].frame = frame;
	TextMetadata text;
	text.active = true;
	text.text = "Caption";
	text.raster_checksum = RasterChecksum(3, 2, colors);
	doc.AddImageLayer("Text", 3, 2, colors, 0, 0, false, text);
	auto unturned = SerializeProject(doc);
	ASSERT_GT(unturned.size(), kProjectMagic.size());
	EXPECT_EQ(unturned[kProjectMagic.size()], 4);
	ASSERT_TRUE(doc.RotateCanvas90CW());
	auto const& turned = doc.layers.front();
	ASSERT_TRUE(turned.frame);
	EXPECT_EQ(turned.frame->source, frame->source);
	EXPECT_EQ(turned.frame->rotation, 9000);
	EXPECT_EQ(RenderFrame(*turned.frame, turned.frame->image, 2, 3), turned.rgba);
	EXPECT_EQ(doc.ActiveLayer()->text_meta.rotation, 9000);
	ASSERT_TRUE(doc.FlipCanvasHorizontal());
	ASSERT_TRUE(doc.ResizeImage(4, 6, ResampleMethod::Nearest, 144));
	ASSERT_TRUE(doc.layers.front().frame);
	EXPECT_EQ(doc.layers.front().frame->source, frame->source);
	EXPECT_EQ(doc.ActiveLayer()->text_meta.font_size, text.font_size * 2);
	ASSERT_TRUE(doc.RotateCanvas(std::numbers::pi / 6));
	EXPECT_EQ(doc.width, 7);
	EXPECT_EQ(doc.height, 8);
	auto bytes = SerializeProject(doc);
	ASSERT_GT(bytes.size(), kProjectMagic.size());
	EXPECT_EQ(bytes[kProjectMagic.size()], 5);
	auto restored = DeserializeProject(bytes);
	ASSERT_TRUE(restored);
	EXPECT_EQ(restored->dpi, 144);
	ASSERT_TRUE(restored->layers.front().frame);
	auto const& placed = *restored->layers.front().frame;
	EXPECT_EQ(placed.rotation, -6000);
	EXPECT_TRUE(placed.flip_horizontal);
	EXPECT_EQ(*placed.source, colors);
	EXPECT_EQ(RenderFrame(placed, placed.image, 7, 8), restored->layers.front().rgba);
	auto const& caption = *restored->ActiveLayer();
	EXPECT_TRUE(caption.text_meta.mirrored);
	EXPECT_EQ(caption.text_meta.rotation, -6000);
	EXPECT_EQ(caption.text_meta.raster_checksum, RasterChecksum(caption.width, caption.height, caption.rgba));
	EXPECT_EQ(SerializeProject(*restored), bytes);
}

TEST(lagi_image_editor, editable_project_rejects_corruption_and_broken_layers) {
	auto doc = Document::CreateBlank("Test", 2, 3, 72);
	auto data = SerializeProject(doc);
	ASSERT_GT(data.size(), 20u);
	EXPECT_FALSE(DeserializeProject(std::span(data).first(data.size() - 1)));
	data[data.size() / 2] ^= 0x10;
	EXPECT_FALSE(DeserializeProject(data));
	doc.AddEmptyLayer("Top");
	doc.layers[0].parent_group_id = doc.layers[1].id;
	EXPECT_TRUE(SerializeProject(doc).empty());
	doc.layers[0].parent_group_id = 0;
	doc.layers[1].rgba.pop_back();
	EXPECT_TRUE(SerializeProject(doc).empty());
}
