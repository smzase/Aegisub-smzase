// Copyright (c) 2026, Aegisub-smzase contributors
//
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.

#include <main.h>

#include "../../src/image_editor_transform_target.h"

using namespace image_editor;

namespace {

TransformedPixels Translate(TransformTarget const& target, int dx, int dy) {
	auto const& layer = target.source;
	return {{layer.x + dx, layer.y + dy, layer.width, layer.height},
		layer.width, layer.height, layer.rgba, layer.mask};
}

TEST(lagi_transform_target, uses_tight_content_bounds_and_stable_layer_id) {
	auto doc = Document::CreateBlank("Test", 10, 10, 72);
	EXPECT_FALSE(MakeTransformTarget(doc));
	auto& l = doc.layers.front();
	l.x = -4;
	l.y = 7;
	l.rgba[(2 * l.width + 3) * 4 + 3] = 1;
	l.rgba[(4 * l.width + 4) * 4 + 3] = 255;
	l.opacity = 50;
	auto target = MakeTransformTarget(doc);
	ASSERT_TRUE(target);
	EXPECT_EQ(target->source.x, -1);
	EXPECT_EQ(target->source.y, 9);
	EXPECT_EQ(target->source.width, 2);
	EXPECT_EQ(target->source.height, 3);
	EXPECT_TRUE(target->background.IsEmpty());
	auto preview = Translate(*target, 3, -5);
	PrepareTransformPreview(*target, preview);
	EXPECT_EQ(preview.rgba.back(), 128);
	doc.AddEmptyLayer("Other");
	ASSERT_TRUE(doc.MoveLayer(0, 1));
	doc.active_layer = 0;
	ASSERT_TRUE(ApplyTransformTarget(doc, *target, Translate(*target, 3, -5)));
	EXPECT_EQ(doc.active_layer, 1);
	auto bounds = TransformContentBounds(doc.layers[1]);
	EXPECT_EQ(bounds.x, 2);
	EXPECT_EQ(bounds.y, 4);
	EXPECT_EQ(doc.layers[1].width, 10);
	EXPECT_EQ(doc.layers[1].opacity, 50);
	EXPECT_EQ(doc.layers[1].rgba[(4 * 10 + 4) * 4 + 3], 255);
	EXPECT_TRUE(TransformContentBounds(doc.layers[0]).Empty());
}

TEST(lagi_transform_target, moves_feathered_selection_and_undoes_in_one_step) {
	auto doc = Document::CreateBlank("Test", 8, 1, 72);
	doc.AddImageLayer("Row", 3, 1, {255, 0, 0, 255, 0, 255, 0, 0, 0, 0, 255, 128}, 1, 0);
	doc.selection.CombineMask({0, 128, 255, 255, 0, 0, 0, 0}, SelectionOp::Replace);
	doc.PushHistory("Select");
	auto before = doc.ActiveLayer()->rgba;
	auto old_selection = doc.selection.alpha;
	int history_index = doc.history_index;
	auto target = MakeTransformTarget(doc);
	ASSERT_TRUE(target);
	EXPECT_EQ(target->source.rgba[3], 128);
	EXPECT_EQ(target->background.rgba[3], 127);
	EXPECT_EQ(doc.ActiveLayer()->rgba, before);
	ASSERT_TRUE(ApplyTransformTarget(doc, *target, Translate(*target, 0, 0)));
	EXPECT_EQ(doc.history_index, history_index);
	ASSERT_TRUE(ApplyTransformTarget(doc, *target, Translate(*target, 3, 0)));
	EXPECT_EQ(doc.history_index, history_index + 1);
	EXPECT_EQ(doc.layers.size(), 2u);
	EXPECT_EQ(doc.SampleColor(1, 0).a, 127);
	EXPECT_EQ(doc.SampleColor(3, 0).a, 0);
	EXPECT_EQ(doc.SampleColor(4, 0).a, 128);
	EXPECT_EQ(doc.SampleColor(5, 0).a, 0);
	EXPECT_EQ(doc.SampleColor(6, 0).a, 128);
	EXPECT_EQ(doc.selection.alpha, (std::vector<uint8_t>{0, 0, 0, 0, 128, 255, 255, 0}));
	ASSERT_TRUE(doc.Undo());
	EXPECT_EQ(doc.ActiveLayer()->rgba, before);
	EXPECT_EQ(doc.selection.alpha, old_selection);
	ASSERT_TRUE(doc.Redo());
	EXPECT_EQ(doc.SampleColor(4, 0).a, 128);
}

TEST(lagi_transform_target, distinguishes_layer_mask_from_selected_pixels) {
	auto doc = Document::CreateBlank("Test", 4, 1, 72, RGBA{7, 8, 9, 255});
	doc.AddLayerMask(0);
	auto& l = doc.layers.front();
	l.mask = {0, 255, 70, 0};
	auto original = l.rgba;
	auto mask_target = MakeTransformTarget(doc);
	ASSERT_TRUE(mask_target && mask_target->mask_only);
	ASSERT_TRUE(ApplyTransformTarget(doc, *mask_target, Translate(*mask_target, 1, 0)));
	EXPECT_EQ(l.rgba, original);
	EXPECT_EQ(l.mask, (std::vector<uint8_t>{0, 0, 255, 70}));
	doc.editing_mask = false;
	doc.selection.SetRect({2, 0, 1, 1}, SelectionOp::Replace);
	auto pixel_target = MakeTransformTarget(doc);
	ASSERT_TRUE(pixel_target && pixel_target->selected && !pixel_target->mask_only);
	auto preview = Translate(*pixel_target, 1, 0);
	PrepareTransformPreview(*pixel_target, preview);
	EXPECT_EQ(preview.rgba[3], 70);
	ASSERT_TRUE(ApplyTransformTarget(doc, *pixel_target, Translate(*pixel_target, 1, 0)));
	EXPECT_EQ(l.mask, (std::vector<uint8_t>{0, 0, 255, 70}));
	EXPECT_EQ(doc.SampleColor(3, 0).a, 70);
	doc.Deselect();
	auto entire = MakeTransformTarget(doc);
	ASSERT_TRUE(entire && !entire->mask_only && !entire->selected);
	ASSERT_TRUE(ApplyTransformTarget(doc, *entire, Translate(*entire, -1, 0)));
	EXPECT_EQ(doc.SampleColor(2, 0).a, 70);
}

TEST(lagi_transform_target, exact_layer_preview_retains_metadata_and_matches_commit) {
	auto doc = Document::CreateBlank("Test", 5, 1, 72, RGBA{40, 70, 85, 200});
	doc.AddLayerMask(0);
	doc.editing_mask = false;
	auto& l = doc.layers.front();
	l.opacity = 70;
	l.blend_mode = BlendMode::Multiply;
	l.mask[2] = 100;
	doc.selection.CombineMask({0, 130, 200, 0, 0}, SelectionOp::Replace);
	auto target = MakeTransformTarget(doc);
	ASSERT_TRUE(target);
	Layer preview = l;
	preview.rgba.clear();
	preview.mask.clear();
	ASSERT_TRUE(PrepareTransformLayer(preview, *target, Translate(*target, 0, 0)));
	EXPECT_EQ(preview, l);
	ASSERT_TRUE(PrepareTransformLayer(preview, *target, Translate(*target, -2, 0)));
	EXPECT_EQ(l.x, 0);
	EXPECT_EQ(preview.x, -1);
	EXPECT_EQ(preview.opacity, 70);
	EXPECT_EQ(preview.blend_mode, BlendMode::Multiply);
	ASSERT_TRUE(ApplyTransformTarget(doc, *target, Translate(*target, -2, 0)));
	EXPECT_EQ(preview, l);
	EXPECT_EQ(doc.selection.alpha, (std::vector<uint8_t>{200, 0, 0, 0, 0}));
}

TEST(lagi_transform_target, flips_a_group_about_shared_bounds_and_undoes_in_one_step) {
	auto doc = Document::CreateBlank("Test", 12, 8, 72);
	doc.AddImageLayer("Red", 1, 1, {255, 0, 0, 255}, 2, 1);
	int red = doc.ActiveLayer()->id;
	doc.AddLayerMask(doc.active_layer);
	doc.ActiveLayer()->mask[doc.width + 2] = 180;
	doc.AddImageLayer("Blue", 1, 1, {0, 0, 255, 255}, 5, 2);
	int blue = doc.ActiveLayer()->id;
	ASSERT_GE(doc.AddGroup("Folder", {red, blue}), 0);
	auto original = doc.layers;
	int history = doc.history_index;
	auto target = MakeTransformTarget(doc);
	ASSERT_TRUE(target);
	EXPECT_EQ(target->group_layers, (std::vector<int>{red, blue}));
	EXPECT_EQ(target->source.width, 4);
	EXPECT_EQ(target->source.height, 2);
	TransformGeometry geometry;
	geometry.corners = {PointF{6, 1}, PointF{2, 1}, PointF{2, 3}, PointF{6, 3}};
	ASSERT_TRUE(ApplyGroupTransform(doc, *target, geometry, ResampleMethod::Nearest));
	EXPECT_EQ(doc.history_index, history + 1);
	EXPECT_TRUE(doc.ActiveLayer()->is_group);
	EXPECT_EQ(doc.layers[1].parent_group_id, doc.ActiveLayer()->id);
	EXPECT_EQ(doc.layers[2].parent_group_id, doc.ActiveLayer()->id);
	EXPECT_EQ(doc.SampleColor(5, 1).r, 255);
	EXPECT_EQ(doc.SampleColor(5, 1).a, 180);
	EXPECT_EQ(doc.SampleColor(2, 2).b, 255);
	ASSERT_TRUE(doc.Undo());
	EXPECT_EQ(doc.layers, original);
}

TEST(lagi_transform_target, moves_hidden_descendants_and_rejects_locked_groups_atomically) {
	auto doc = Document::CreateBlank("Test", 12, 8, 72);
	doc.AddImageLayer("Red", 1, 1, {255, 0, 0, 255}, 2, 1);
	int red = doc.ActiveLayer()->id;
	doc.AddImageLayer("Blue", 1, 1, {0, 0, 255, 255}, 5, 2);
	int blue = doc.ActiveLayer()->id;
	doc.ActiveLayer()->visible = false;
	ASSERT_GE(doc.AddGroup("Inner", {blue}), 0);
	ASSERT_GE(doc.AddGroup("Outer", {red, doc.ActiveLayer()->id}), 0);
	auto target = MakeTransformTarget(doc);
	ASSERT_TRUE(target);
	TransformGeometry geometry;
	geometry.corners = {PointF{3, 2}, PointF{7, 2}, PointF{7, 4}, PointF{3, 4}};
	doc.layers[2].lock_position = true;
	EXPECT_FALSE(MakeTransformTarget(doc));
	EXPECT_FALSE(ApplyGroupTransform(doc, *target, geometry, ResampleMethod::Nearest));
	EXPECT_EQ(doc.layers[1].x, 2);
	doc.layers[2].lock_position = false;
	ASSERT_TRUE(ApplyGroupTransform(doc, *target, geometry, ResampleMethod::Nearest));
	EXPECT_EQ(doc.layers[1].x, 3);
	EXPECT_EQ(doc.layers[2].x, 6);
	EXPECT_EQ(doc.layers[2].width, 1);
	EXPECT_FALSE(doc.layers[2].visible);
}

TEST(lagi_transform_target, selected_rows_move_together_around_an_unselected_sibling) {
	auto doc = Document::CreateBlank("Test", 16, 8, 72);
	doc.AddImageLayer("Left", 1, 1, {255, 0, 0, 255}, 2, 1);
	int left = doc.ActiveLayer()->id;
	doc.AddImageLayer("Middle", 1, 1, {0, 255, 0, 255}, 5, 1);
	doc.AddImageLayer("Right", 1, 1, {0, 0, 255, 255}, 9, 1);
	int right = doc.ActiveLayer()->id;
	doc.AddGroup("Inner", {right});
	doc.AddGroup("Outer", {doc.ActiveLayer()->id});
	int folder = doc.ActiveLayer()->id;
	std::vector<int> selected{folder, left};
	auto original = doc.layers;
	int history = doc.history_index;
	auto move = MakeLayerMoveTarget(doc, selected);
	EXPECT_EQ(move.indices, (std::vector<int>{1, 3}));
	EXPECT_EQ(move.bounds.x, 2);
	EXPECT_EQ(move.bounds.w, 8);
	auto target = MakeTransformTarget(doc, selected);
	ASSERT_TRUE(target);
	EXPECT_EQ(target->group_layers, (std::vector<int>{left, right}));
	TransformGeometry geometry;
	geometry.corners = {PointF{5, 1}, PointF{13, 1}, PointF{13, 2}, PointF{5, 2}};
	std::vector<uint8_t> preview;
	ASSERT_TRUE(ApplyGroupTransform(doc, *target, geometry, ResampleMethod::Nearest, [&] { preview = doc.Composite(); }));
	EXPECT_EQ(doc.layers, original);
	EXPECT_EQ(doc.history_index, history);
	ASSERT_TRUE(ApplyGroupTransform(doc, *target, geometry, ResampleMethod::Nearest));
	EXPECT_EQ(doc.Composite(), preview);
	EXPECT_EQ(doc.SampleColor(5, 1).g, 255);
	EXPECT_EQ(doc.SampleColor(12, 1).b, 255);
	EXPECT_EQ(doc.layers[2], original[2]);
	EXPECT_EQ(doc.history_index, history + 1);
	ASSERT_TRUE(doc.Undo());
	EXPECT_EQ(doc.layers, original);
	doc.layers[3].lock_position = true;
	EXPECT_TRUE(MakeLayerMoveTarget(doc, selected).indices.empty());
	EXPECT_FALSE(ApplyGroupTransform(doc, *target, geometry, ResampleMethod::Nearest));
	EXPECT_EQ(doc.layers[1], original[1]);
	doc.layers[3].lock_position = false;
	selected = {folder, right};
	EXPECT_FALSE(MakeTransformTarget(doc, selected));
	selected = {folder, -1};
	EXPECT_TRUE(MakeLayerMoveTarget(doc, selected).indices.empty());
}

TEST(lagi_transform_target, mask_and_layer_preview_restores_original_buffers) {
	auto doc = Document::CreateBlank("Test", 8, 3, 72, RGBA{20, 7, 99, 255});
	doc.selection.SetRect({1, 1, 3, 1}, SelectionOp::Replace);
	doc.AddAdjustmentLayer("Fill", {AdjustmentKind::SolidColor, {}, {252, 5, 4, 255}});
	std::vector<int> ids{doc.layers[0].id, doc.layers[1].id};
	auto target = MakeTransformTarget(doc, ids);
	ASSERT_TRUE(target);
	auto original = doc.layers;
	TransformGeometry flip;
	flip.corners = {PointF{8, 0}, PointF{0, 0}, PointF{0, 3}, PointF{8, 3}};
	std::vector<uint8_t> preview;
	ASSERT_TRUE(ApplyGroupTransform(doc, *target, flip, ResampleMethod::Nearest, [&] { preview = doc.Composite(); }));
	EXPECT_EQ(doc.layers, original);
	ASSERT_TRUE(ApplyGroupTransform(doc, *target, flip, ResampleMethod::Nearest));
	EXPECT_EQ(doc.Composite(), preview);
	EXPECT_EQ(doc.SampleColor(5, 1).r, 252);
	EXPECT_EQ(doc.SampleColor(1, 1).r, 20);
}

TEST(lagi_transform_target, transforms_a_copy_without_cutting_the_original_or_adding_intermediate_steps) {
	auto doc = Document::CreateBlank("Test", 8, 3, 72, RGBA{20, 7, 99, 255});
	doc.selection.SetRect({1, 0, 3, 2}, SelectionOp::Replace);
	doc.PushHistory("Select");
	auto target = MakeTransformTarget(doc);
	ASSERT_TRUE(target);
	auto original = *doc.ActiveLayer();
	ASSERT_TRUE(ApplyTransformTarget(doc, *target, Translate(*target, 3, 1), "Copy"));
	ASSERT_EQ(doc.layers.size(), 2u);
	EXPECT_EQ(doc.layers.front(), original);
	EXPECT_EQ(doc.ActiveLayer()->x, 4);
	EXPECT_EQ(doc.ActiveLayer()->y, 1);
	EXPECT_EQ(doc.ActiveLayer()->width, 3);
	EXPECT_NE(doc.ActiveLayer()->id, original.id);
	EXPECT_FALSE(doc.ActiveLayer()->has_mask);
	EXPECT_EQ(doc.selection.Bounds().x, 4);
	ASSERT_TRUE(doc.Undo());
	EXPECT_EQ(doc.layers.size(), 1u);
	EXPECT_EQ(doc.selection.Bounds().x, 1);
	EXPECT_EQ(*doc.ActiveLayer(), original);
}

TEST(lagi_transform_target, rejects_locked_deleted_and_invalid_destinations) {
	auto doc = Document::CreateBlank("Test", 8, 8, 72, RGBA{1, 2, 3, 255});
	auto target = MakeTransformTarget(doc);
	ASSERT_TRUE(target);
	doc.ActiveLayer()->lock_position = true;
	EXPECT_FALSE(MakeTransformTarget(doc));
	EXPECT_FALSE(ApplyTransformTarget(doc, *target, Translate(*target, 1, 1)));
	doc.ActiveLayer()->lock_position = false;
	EXPECT_FALSE(ApplyTransformTarget(doc, *target, Translate(*target, 500000, -500000)));
	auto malformed = Translate(*target, 1, 1);
	malformed.rgba.pop_back();
	EXPECT_FALSE(ApplyTransformTarget(doc, *target, std::move(malformed)));
	EXPECT_FALSE(doc.CanUndo());
	doc.AddEmptyLayer();
	ASSERT_TRUE(doc.DeleteLayer(0));
	EXPECT_FALSE(ApplyTransformTarget(doc, *target, Translate(*target, 1, 1)));
}

} // namespace
