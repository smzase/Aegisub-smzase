// Copyright (c) 2026, Aegisub-smzase contributors
//
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.

#include <main.h>

#include "../../src/image_editor_gradient.h"
#include "../../src/image_editor_psd.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <random>
#include <zlib.h>

using namespace image_editor;

namespace {
class lagi_image_editor_psd : public testing::Test {
protected:
	std::filesystem::path path = std::filesystem::temp_directory_path() /
		std::filesystem::path(u8"Aegisub-图层-").concat(std::to_string(std::random_device{}()) + ".psd");
	std::string message;

	std::string ReadBytes() const {
		std::ifstream input(path, std::ios::binary);
		return std::string(std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{});
	}

	void TearDown() override {
		std::error_code ignored;
		std::filesystem::remove(path, ignored);
	}
};
} // namespace

TEST_F(lagi_image_editor_psd, nested_groups_masks_and_nonascii_names_survive_roundtrip) {
	auto doc = Document::CreateBlank("PSD", 259, 3, 300, RGBA{13, 29, 57, 255});
	doc.AddGroup("外层");
	doc.AddGroup("内层");
	doc.AddImageLayer("色彩 🎨", 259, 2, {}, -2, 1);
	auto& layer = *doc.ActiveLayer();
	layer.has_mask = true;
	layer.mask_enabled = false;
	layer.mask.resize(518);
	layer.opacity = 67;
	layer.fill_opacity = 78;
	layer.blend_mode = BlendMode::SoftLight;
	layer.lock_position = layer.lock_transparent = true;
	for (size_t i = 0; i < layer.mask.size(); ++i) {
		layer.mask[i] = static_cast<uint8_t>(i);
		layer.rgba[4 * i] = static_cast<uint8_t>(i * 3);
		layer.rgba[4 * i + 3] = 218;
	}
	doc.layers[2].group_expanded = false;
	doc.SetReferenceLayer(259, 3, std::vector<uint8_t>(259 * 3 * 4, 255), "Video");
	ASSERT_TRUE(WritePsd(path, doc, message)) << message;
	EXPECT_TRUE(message.empty()) << message;
	auto opened = ReadPsd(path, false, message);
	ASSERT_TRUE(opened) << message;
	EXPECT_TRUE(message.empty()) << message;
	ASSERT_EQ(opened->layers.size(), 4u);
	EXPECT_EQ(opened->active_layer, 1);
	EXPECT_EQ(opened->dpi, 300);
	EXPECT_FALSE(opened->CanUndo());
	auto const& restored = opened->layers[1];
	EXPECT_EQ(restored.name, "色彩 🎨");
	EXPECT_EQ(restored.x, -2);
	EXPECT_EQ(restored.y, 1);
	EXPECT_EQ(restored.rgba, doc.layers[2].rgba);
	EXPECT_EQ(restored.mask, doc.layers[2].mask);
	EXPECT_FALSE(restored.mask_enabled);
	EXPECT_TRUE(restored.lock_position && restored.lock_transparent);
	EXPECT_EQ(restored.blend_mode, BlendMode::SoftLight);
	EXPECT_EQ(restored.opacity, 67);
	EXPECT_EQ(restored.fill_opacity, 78);
	EXPECT_TRUE(opened->layers[2].is_group && opened->layers[3].is_group);
	EXPECT_FALSE(opened->layers[2].group_expanded);
	EXPECT_EQ(restored.parent_group_id, opened->layers[2].id);
	EXPECT_EQ(opened->layers[2].parent_group_id, opened->layers[3].id);
	EXPECT_EQ(opened->Composite(), doc.Composite(false));
}

TEST_F(lagi_image_editor_psd, named_selection_channels_paths_and_guides_are_distinct_from_transparency) {
	auto doc = Document::CreateBlank("PSD", 4, 2, 72, RGBA{0, 0, 255, 128});
	doc.guides_x = {1, 3};
	doc.guides_y = {1};
	doc.paths.push_back({"Shape", {{{1.25f, 1}, {}, {2, .5f}, false, true}, {{3, 1}}}, false});
	auto selection = std::make_shared<SelectionMask>();
	selection->Reset(4, 2);
	selection->SetRect({1, 0, 2, 2}, SelectionOp::Replace);
	doc.saved_selections.emplace("选区", selection);
	ASSERT_TRUE(WritePsd(path, doc, message)) << message;
	auto opened = ReadPsd(path, false, message);
	ASSERT_TRUE(opened) << message;
	EXPECT_EQ(opened->guides_x, doc.guides_x);
	EXPECT_EQ(opened->guides_y, doc.guides_y);
	ASSERT_EQ(opened->paths.size(), 1u);
	ASSERT_EQ(opened->paths[0].anchors.size(), 2u);
	EXPECT_EQ(opened->paths[0].anchors[0].pt.x, 1.25f);
	EXPECT_EQ(opened->paths[0].anchors[0].out_ctrl.y, .5f);
	ASSERT_EQ(opened->saved_selections.size(), 1u);
	ASSERT_TRUE(opened->saved_selections.contains("选区"));
	EXPECT_EQ(opened->saved_selections.at("选区")->alpha, selection->alpha);
	auto preview = ReadPsd(path, true, message);
	ASSERT_TRUE(preview) << message;
	EXPECT_EQ(preview->layers[0].rgba, doc.layers[0].rgba);
}

TEST_F(lagi_image_editor_psd, merged_preview_removes_white_matte_and_ignores_reference) {
	auto doc = Document::CreateFromImage("PSD", 2, 1, {255, 0, 0, 128, 0, 0, 0, 0});
	doc.SetReferenceLayer(2, 1, std::vector<uint8_t>(8, 255), "Video");
	ASSERT_TRUE(WritePsd(path, doc, message)) << message;
	auto preview = ReadPsd(path, true, message);
	ASSERT_TRUE(preview) << message;
	ASSERT_EQ(preview->layers.size(), 1u);
	EXPECT_EQ(preview->layers[0].rgba, doc.layers[1].rgba);
	// An effect block unknown to the editor must select the same preview.
	auto file = ReadBytes();
	auto tag = file.find("8BIMlyid");
	ASSERT_NE(tag, std::string::npos);
	file.replace(tag + 4, 4, "lfx2");
	std::ofstream(path, std::ios::binary).write(file.data(), file.size());
	auto opened = ReadPsd(path, false, message);
	ASSERT_TRUE(opened) << message;
	EXPECT_FALSE(message.empty());
	EXPECT_EQ(opened->layers[0].rgba, preview->layers[0].rgba);
}

TEST_F(lagi_image_editor_psd, clipped_adjustments_keep_their_masks_and_parameters) {
	auto doc = Document::CreateBlank("PSD", 2, 1, 72, RGBA{85, 110, 137, 197});
	LayerAdjustment levels;
	levels.kind = AdjustmentKind::Levels;
	levels.values = {3, 112, 232, 11, 241, 2};
	doc.AddAdjustmentLayer("Levels", levels);
	doc.ActiveLayer()->mask[1] = 44;
	doc.ActiveLayer()->clipped = true;
	LayerAdjustment invert;
	invert.kind = AdjustmentKind::Invert;
	doc.AddAdjustmentLayer("Invert", invert);
	ASSERT_TRUE(WritePsd(path, doc, message)) << message;
	auto opened = ReadPsd(path, false, message);
	ASSERT_TRUE(opened) << message;
	ASSERT_EQ(opened->layers.size(), 3u) << message;
	EXPECT_EQ(opened->layers[1].adjustment, levels);
	EXPECT_EQ(opened->layers[2].adjustment, invert);
	EXPECT_TRUE(opened->layers[1].clipped);
	EXPECT_EQ(opened->layers[1].mask, doc.layers[1].mask);
	EXPECT_EQ(opened->Composite(), doc.Composite());
}

TEST_F(lagi_image_editor_psd, photoshop_adjustments_are_editable_after_reopening) {
	auto doc = Document::CreateBlank("PSD", 2, 1, 72, RGBA{53, 120, 224, 255});
	using Kind = AdjustmentKind;
	LayerAdjustment adjustments[] = {
		{Kind::SolidColor, {}, {10, 230, 46, 255}},
		{Kind::BrightnessContrast, {-12, 15}},
		{Kind::Curves, {0, 51, 160, 196, 235, 2}},
		{Kind::Exposure, {120, -21, 90}},
		{Kind::Vibrance, {-8, 15}},
		{Kind::HueSaturation, {-15, 50, 18, 1}},
		{Kind::ColorBalance, {12, -24, 16, 15, 0, 8, 9, 10, 21, 1}},
		{Kind::BlackWhite, {30, 50, 35, 92, 13, 67}},
		{Kind::PhotoFilter, {35, 1}, {239, 168, 71, 255}},
		{Kind::ChannelMixer, {90, 10, 0, 9, 0, 80, 20, -3, 11, 24, 65, 0}},
		{Kind::Posterize, {14}},
		{Kind::Threshold, {72}},
		{Kind::GradientMap, {1}, {13, 12, 42, 255}, {239, 168, 71, 255}},
		{Kind::SelectiveColor, {1, 20, -30, 45, 12, 1}}
	};
	for (auto const& settings : adjustments) doc.AddAdjustmentLayer("Adjustment", settings);
	ASSERT_TRUE(WritePsd(path, doc, message)) << message;
	ASSERT_TRUE(message.empty()) << message;
	auto opened = ReadPsd(path, false, message);
	ASSERT_TRUE(opened) << message;
	ASSERT_EQ(opened->layers.size(), doc.layers.size()) << message;
	for (size_t i = 0; i < std::size(adjustments); ++i)
		EXPECT_EQ(opened->layers[i + 1].adjustment, adjustments[i]) << i;
	EXPECT_EQ(opened->Composite(), doc.Composite());
}

TEST_F(lagi_image_editor_psd, gradient_fills_keep_geometry_methods_masks_and_independent_stops) {
	auto doc = Document::CreateBlank("PSD", 64, 32, 72);
	LayerAdjustment fill;
	fill.kind = AdjustmentKind::Gradient;
	fill.values = {3, -31, 83, 1, -75, -2525, 1450, 1, 1, 1, 50, 7751};
	fill.color = {0, 255, 0, 0};
	fill.color2 = {220, 55, 140, 255};
	fill.gradient_colors = {{0, 34, {0, 255, 0}}, {2048, 35, {110, 155, 70}},
		{2048, 40, {240, 15, 9}}, {4096, 36, {220, 55, 140}}};
	fill.gradient_opacity = {{0, 62, {0, 0, 0, 0}}, {1294, 63, {0, 0, 0, 128}}, {4096, 64, {0, 0, 0, 255}}};
	for (int style = 0; style < 5; ++style) {
		fill.values[0] = style;
		fill.values[7] = (style + 2) % 4;
		fill.values[9] = style % 2;
		doc.AddAdjustmentLayer("Gradient", fill);
		auto& layer = *doc.ActiveLayer();
		std::fill_n(layer.mask.begin(), doc.width, uint8_t{0});
		layer.mask[doc.width] = 42;
		doc.UpdateFillLayer(layer);
	}
	ASSERT_TRUE(WritePsd(path, doc, message)) << message;
	EXPECT_TRUE(message.empty()) << message;
	auto file = ReadBytes();
	for (auto code : {"8BIMGdFl", "gradientInterpolationMethodType", "Gcls", "Perc", "Smoo", "Rflc", "Dmnd"})
		EXPECT_NE(file.find(code), std::string::npos) << code;
	auto opened = ReadPsd(path, false, message);
	ASSERT_TRUE(opened) << message;
	ASSERT_TRUE(message.empty()) << message;
	ASSERT_EQ(opened->layers.size(), doc.layers.size());
	for (size_t i = 1; i < doc.layers.size(); ++i) {
		EXPECT_EQ(opened->layers[i].adjustment, doc.layers[i].adjustment) << i;
		EXPECT_EQ(opened->layers[i].mask, doc.layers[i].mask) << i;
		EXPECT_EQ(opened->layers[i].rgba, doc.layers[i].rgba) << i;
	}
	EXPECT_EQ(opened->Composite(), doc.Composite());
}

TEST(lagi_image_editor_grd, grouped_presets_keep_stops_independent_of_geometry) {
	LayerAdjustment fill;
	fill.kind = AdjustmentKind::Gradient;
	fill.values = {3, -31, 83, 1, -75, -2525, 1450, 1, 1, 1, 37, 7751};
	fill.gradient_colors = {{0, 34, {0, 255, 0}}, {2048, 35, {110, 155, 70}},
		{2048, 40, {240, 15, 9}}, {4096, 36, {220, 55, 140}}};
	fill.gradient_opacity = {{0, 62, {0, 0, 0, 0}}, {1294, 63, {0, 0, 0, 128}}, {4096, 64, {0, 0, 0, 255}}};
	std::vector<GradientPreset> items = {
		{"晚霞 🌅", {"天空", "暖色"}, fill}, {"A=B", {"天空", "冷色"}, fill}, {"Ungrouped", {}, fill}
	};
	auto bytes = WriteGrd(items);
	ASSERT_TRUE(bytes);
	EXPECT_EQ(bytes->substr(0, 4), "8BGR");
	EXPECT_NE(bytes->find("8BIMphry"), std::string::npos);
	auto reopened = ReadGrd(*bytes, {}, {});
	ASSERT_TRUE(reopened);
	ASSERT_EQ(reopened->presets.size(), items.size());
	EXPECT_EQ(reopened->skipped_noise, 0u);
	for (size_t i = 0; i < items.size(); ++i) {
		auto const& item = reopened->presets[i];
		EXPECT_EQ(item.name, items[i].name);
		EXPECT_EQ(item.groups, items[i].groups);
		EXPECT_EQ(item.gradient.gradient_colors, fill.gradient_colors);
		EXPECT_EQ(item.gradient.gradient_opacity, fill.gradient_opacity);
		EXPECT_EQ(item.gradient.values[10], 37);
		EXPECT_EQ(item.gradient.values[1], 0);
		EXPECT_EQ(item.gradient.values[2], 100);
		EXPECT_TRUE(ValidGradient(item.gradient));
	}
	bytes->pop_back();
	EXPECT_FALSE(ReadGrd(*bytes, {}, {}));
	items[0].gradient.gradient_opacity[1].midpoint = 0;
	EXPECT_FALSE(WriteGrd(items));
}

TEST_F(lagi_image_editor_psd, non_destructive_crop_preserves_gradient_and_off_canvas_mask) {
	auto doc = Document::CreateBlank("PSD", 128, 64, 72);
	doc.selection.SetRect({16, 8, 96, 48}, SelectionOp::Replace);
	doc.AddAdjustmentLayer("Fill", {AdjustmentKind::Gradient, {0, 0, 100, 0, 0, 0, 0, 3, 1, 1, 0, 1}});
	doc.Crop({60, 28, 8, 8}, false);
	auto const& layer = *doc.ActiveLayer();
	ASSERT_EQ(layer.adjustment.values[2], 1600);
	ASSERT_TRUE(WritePsd(path, doc, message)) << message;
	ASSERT_TRUE(message.empty()) << message;
	auto opened = ReadPsd(path, false, message);
	ASSERT_TRUE(opened) << message;
	ASSERT_TRUE(message.empty()) << message;
	ASSERT_NE(opened->ActiveLayer(), nullptr);
	auto const& reopened = *opened->ActiveLayer();
	EXPECT_EQ(reopened.adjustment.kind, AdjustmentKind::Gradient);
	EXPECT_EQ(reopened.adjustment.values, layer.adjustment.values);
	EXPECT_EQ(reopened.x, -60);
	EXPECT_EQ(reopened.y, -28);
	EXPECT_EQ(reopened.width, 128);
	EXPECT_EQ(reopened.height, 64);
	EXPECT_EQ(reopened.mask, layer.mask);
	EXPECT_EQ(reopened.rgba, layer.rgba);
	EXPECT_EQ(opened->Composite(), doc.Composite());
}

TEST_F(lagi_image_editor_psd, unsupported_gradient_uses_cached_pixels_without_flattening_other_layers) {
	auto doc = Document::CreateBlank("PSD", 12, 8, 72);
	LayerAdjustment fill;
	fill.kind = AdjustmentKind::Gradient;
	fill.values = {0, 0, 100, 0, 0, 0, 0, 0, 0, 0, 0, 1};
	fill.color = {240, 12, 60, 14};
	fill.color2 = {50, 195, 137, 227};
	doc.AddAdjustmentLayer("First", fill);
	fill.values[5] = 125500;
	fill.values[11] = 9876;
	doc.AddAdjustmentLayer("Second", fill);
	ASSERT_TRUE(WritePsd(path, doc, message)) << message;
	ASSERT_TRUE(message.empty()) << message;
	auto file = ReadBytes();
	auto form = file.find("CstS");
	ASSERT_NE(form, std::string::npos);
	file.replace(form, 4, "ClNs"); // Noise gradient
	std::ofstream(path, std::ios::binary).write(file.data(), file.size());
	auto opened = ReadPsd(path, false, message);
	ASSERT_TRUE(opened) << message;
	EXPECT_FALSE(message.empty());
	ASSERT_EQ(opened->layers.size(), 3u);
	EXPECT_FALSE(opened->layers[1].IsParametric());
	EXPECT_EQ(opened->layers[1].rgba, doc.layers[1].rgba);
	EXPECT_EQ(opened->layers[1].mask, doc.layers[1].mask);
	auto const& second = opened->layers[2].adjustment;
	EXPECT_EQ(second.kind, AdjustmentKind::Gradient);
	EXPECT_EQ(second.values, fill.values);
	EXPECT_EQ(second.color, fill.color);
	EXPECT_EQ(second.color2, fill.color2);
	EXPECT_EQ(second.gradient_colors.size(), 2u);
	EXPECT_EQ(second.gradient_opacity.size(), 2u);
	EXPECT_EQ(opened->Composite(), doc.Composite());
}

TEST_F(lagi_image_editor_psd, legacy_gradient_geometry_preserves_raster_appearance) {
	auto doc = Document::CreateBlank("PSD", 21, 12, 72);
	doc.AddAdjustmentLayer("Legacy", {AdjustmentKind::Gradient, {0, 45, 100}});
	ASSERT_TRUE(WritePsd(path, doc, message)) << message;
	EXPECT_FALSE(message.empty());
	auto opened = ReadPsd(path, false, message);
	ASSERT_TRUE(opened) << message;
	ASSERT_EQ(opened->layers.size(), 2u);
	EXPECT_FALSE(opened->layers[1].IsParametric());
	EXPECT_EQ(opened->layers[1].rgba, doc.layers[1].rgba);
}

TEST_F(lagi_image_editor_psd, reads_flat_16_bit_zip_prediction_and_rejects_truncated_data) {
	// Independent PSD fixture, two RGB pixels, one row, no layer section.
	unsigned char header[] = {
		'8', 'B', 'P', 'S', 0, 1, 0, 0, 0, 0, 0, 0,
		0, 3, 0, 0, 0, 1, 0, 0, 0, 2, 0, 16, 0, 3,
		0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 3
	};
	unsigned char deltas[] = {255,255, 0,1, 0,0, 255,255, 128,128, 0,0};
	unsigned char zip[64];
	uLongf size = sizeof(zip);
	ASSERT_EQ(compress(zip, &size, deltas, sizeof(deltas)), Z_OK);
	std::ofstream file(path, std::ios::binary);
	file.write(reinterpret_cast<char const *>(header), sizeof(header));
	file.write(reinterpret_cast<char const *>(zip), size);
	file.close();
	auto doc = ReadPsd(path, false, message);
	ASSERT_TRUE(doc) << message;
	EXPECT_EQ(doc->layers[0].rgba, (std::vector<uint8_t>{255,0,128,255, 0,255,128,255}));
	std::filesystem::resize_file(path, sizeof(header) + size - 3);
	EXPECT_FALSE(ReadPsd(path, true, message));
	EXPECT_FALSE(message.empty());
}

TEST_F(lagi_image_editor_psd, invalid_layer_data_cannot_replace_an_existing_file) {
	auto doc = Document::CreateBlank("PSD", 2, 2, 72, RGBA{33, 65, 128, 144});
	ASSERT_TRUE(WritePsd(path, doc, message)) << message;
	doc.ActiveLayer()->has_mask = true;
	doc.ActiveLayer()->mask = {0};
	EXPECT_FALSE(WritePsd(path, doc, message));
	EXPECT_FALSE(message.empty());
	auto original = ReadPsd(path, false, message);
	ASSERT_TRUE(original) << message;
	EXPECT_FALSE(original->layers[0].has_mask);
	EXPECT_EQ(original->layers[0].rgba, doc.layers[0].rgba);
}
