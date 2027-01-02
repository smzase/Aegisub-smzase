// Copyright (c) 2026, Aegisub-smzase contributors
//
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.

#include <main.h>

#include "../../src/image_editor_doc.h"

using namespace image_editor;

TEST(lagi_image_editor, group_layers_preserves_order_visibility_and_undo) {
	auto doc = Document::CreateBlank("Image", 2, 2, 72, RGBA{200, 0, 0, 255}, "Bottom");
	doc.AddEmptyLayer("Middle");
	doc.AddImageLayer("Top", 1, 1, {80, 0, 0, 255});
	int bottom = doc.layers[0].id, top = doc.layers[2].id;
	ASSERT_EQ(doc.AddGroup("Folder", {top, bottom}), 3);
	EXPECT_EQ(doc.layers[0].name, "Middle");
	EXPECT_EQ(doc.layers[1].id, bottom);
	EXPECT_EQ(doc.layers[2].id, top);
	EXPECT_EQ(doc.layers[1].parent_group_id, doc.layers[3].id);
	EXPECT_EQ(doc.layers[2].parent_group_id, doc.layers[3].id);
	doc.layers[3].group_expanded = false;
	EXPECT_EQ(doc.Composite()[0], 80);
	EXPECT_EQ(doc.Composite()[4], 200);
	doc.layers[3].visible = false;
	EXPECT_EQ(doc.Composite()[3], 0);
	ASSERT_TRUE(doc.UngroupLayer(3));
	EXPECT_EQ(doc.layers[2].parent_group_id, 0);
	EXPECT_FALSE(doc.layers[2].visible);
	ASSERT_TRUE(doc.Undo());
	EXPECT_EQ(doc.LayerRangeStart(3), 1);
	ASSERT_TRUE(doc.Undo());
	EXPECT_EQ(doc.layers[0].id, bottom);
	ASSERT_TRUE(doc.Redo());
	EXPECT_EQ(doc.layers[2].parent_group_id, doc.layers[3].id);
}

TEST(lagi_image_editor, nested_group_moves_are_atomic_and_never_make_cycles) {
	auto doc = Document::CreateBlank("Image", 2, 2, 72);
	doc.AddGroup("Outer");
	doc.AddGroup("Inner");
	doc.AddEmptyLayer("Child");
	ASSERT_EQ(doc.LayerRangeStart(3), 1);
	EXPECT_EQ(doc.layers[1].parent_group_id, doc.layers[2].id);
	EXPECT_EQ(doc.layers[2].parent_group_id, doc.layers[3].id);
	int history = doc.history_index;
	EXPECT_FALSE(doc.MoveLayer(3, 2, LayerDrop::Inside));
	EXPECT_FALSE(doc.MoveLayer(3, 1, LayerDrop::Above));
	EXPECT_FALSE(doc.MoveLayer(2, 0, LayerDrop::Inside));
	EXPECT_EQ(doc.AddGroup("Invalid", {doc.layers[1].id, doc.layers[2].id}), -1);
	EXPECT_EQ(doc.history_index, history);
	ASSERT_TRUE(doc.MoveLayer(3, 2));
	EXPECT_EQ(doc.LayerRangeStart(2), 0);
	EXPECT_EQ(doc.layers[0].name, "Child");
	EXPECT_EQ(doc.layers[1].name, "Inner");
	EXPECT_EQ(doc.layers[2].name, "Outer");
	EXPECT_EQ(doc.history_index, history + 1);
	ASSERT_TRUE(doc.Undo());
	ASSERT_TRUE(doc.MoveLayer(0, 2, LayerDrop::Inside));
	EXPECT_EQ(doc.layers[1].parent_group_id, doc.layers[2].id);
	ASSERT_TRUE(doc.MoveLayer(1, 3, LayerDrop::Above));
	EXPECT_EQ(doc.layers[3].parent_group_id, 0);
	EXPECT_EQ(doc.layers[3].name, "Layer 1");
	ASSERT_TRUE(doc.DeleteLayer(1));
	EXPECT_EQ(doc.layers[0].parent_group_id, doc.layers[1].id);
	EXPECT_EQ(doc.layers[0].name, "Child");
}

TEST(lagi_image_editor, duplicate_group_and_merge_visible_preserve_hidden_members) {
	auto doc = Document::CreateBlank("Image", 2, 2, 72);
	doc.AddGroup("Outer");
	doc.AddGroup("Inner");
	doc.AddImageLayer("Child", 1, 1, {1, 2, 3, 128});
	doc.active_layer = 3;
	doc.selection.SetRect({1, 1, 1, 1}, SelectionOp::Replace);
	EXPECT_EQ(doc.LayerViaCopy(true), -1);
	ASSERT_EQ(doc.LayerViaCopy(), 6);
	EXPECT_NE(doc.layers[4].id, doc.layers[1].id);
	EXPECT_NE(doc.layers[5].id, doc.layers[2].id);
	EXPECT_NE(doc.layers[6].id, doc.layers[3].id);
	EXPECT_EQ(doc.layers[4].parent_group_id, doc.layers[5].id);
	EXPECT_EQ(doc.layers[5].parent_group_id, doc.layers[6].id);
	doc.layers[4].visible = false;
	EXPECT_EQ(doc.Composite()[3], 128);
	doc.MergeVisible();
	ASSERT_EQ(doc.layers.size(), 4u);
	EXPECT_FALSE(doc.layers[0].visible);
	EXPECT_EQ(doc.layers[0].parent_group_id, doc.layers[1].id);
	EXPECT_EQ(doc.layers[1].parent_group_id, doc.layers[2].id);
	EXPECT_EQ(doc.Composite()[3], 128);
}

TEST(lagi_image_editor, merge_group_rasterizes_only_visible_descendants_in_one_step) {
	auto doc = Document::CreateBlank("Image", 2, 1, 72, RGBA{210, 70, 80, 255});
	doc.AddGroup("Parent");
	doc.AddGroup("Artwork");
	doc.AddImageLayer("Child", 1, 1, {60, 90, 120, 128});
	doc.AddGroup("Hidden");
	doc.AddImageLayer("Hidden child", 2, 1, {0, 0, 0, 255, 0, 0, 0, 255});
	doc.layers[3].visible = false;
	doc.layers[4].visible = false;
	doc.active_layer = 4;
	doc.PushHistory("Hide groups");
	int history = doc.history_index;
	ASSERT_TRUE(doc.MergeDown(4));
	ASSERT_EQ(doc.layers.size(), 3u);
	EXPECT_EQ(doc.active_layer, 1);
	EXPECT_FALSE(doc.layers[1].is_group);
	EXPECT_FALSE(doc.layers[1].visible);
	EXPECT_EQ(doc.layers[1].name, "Artwork");
	EXPECT_EQ(doc.layers[1].parent_group_id, doc.layers[2].id);
	EXPECT_EQ(doc.layers[1].rgba, (std::vector<uint8_t>{60, 90, 120, 128, 0, 0, 0, 0}));
	EXPECT_EQ(doc.Composite()[0], 210);
	EXPECT_EQ(doc.history_index, history + 1);
	ASSERT_TRUE(doc.Undo());
	ASSERT_EQ(doc.layers.size(), 6u);
	EXPECT_EQ(doc.LayerRangeStart(4), 1);
	EXPECT_EQ(doc.layers[2].parent_group_id, doc.layers[3].id);
}

TEST(lagi_image_editor, duplicate_and_drag_selected_siblings_keep_nested_ids_and_skip_intervening_layers) {
	auto doc = Document::CreateBlank("Image", 3, 1, 72);
	int first = doc.layers.front().id;
	doc.AddEmptyLayer("Unselected");
	auto middle = doc.layers[1];
	doc.AddGroup("Folder");
	int folder = doc.ActiveLayer()->id;
	doc.AddGroup("Nested");
	doc.AddImageLayer("Child", 1, 1, {80, 90, 100, 255});
	doc.active_layer = 0;
	std::vector<int> selected{folder, first};
	int history = doc.history_index;
	auto copies = doc.DuplicateLayers(selected);
	ASSERT_EQ(copies.size(), 2u);
	ASSERT_EQ(doc.layers.size(), 9u);
	EXPECT_EQ(doc.ActiveLayer()->id, copies.front());
	EXPECT_EQ(doc.layers[1], middle);
	EXPECT_EQ(doc.layers[8].name, "Folder copy");
	EXPECT_EQ(doc.layers[6].parent_group_id, doc.layers[7].id);
	EXPECT_EQ(doc.layers[7].parent_group_id, copies.back());
	EXPECT_EQ(doc.layers[7].name, "Nested");
	EXPECT_NE(doc.layers[7].id, doc.layers[3].id);
	EXPECT_FALSE(doc.MoveLayers(copies, 6, LayerDrop::Below));
	ASSERT_TRUE(doc.MoveLayers(copies, 4, LayerDrop::Inside));
	EXPECT_EQ(doc.history_index, history + 2);
	EXPECT_EQ(doc.layers[8].id, folder);
	EXPECT_EQ(doc.ActiveLayer()->id, copies.front());
	EXPECT_EQ(doc.ActiveLayer()->parent_group_id, folder);
	EXPECT_EQ(doc.layers[7].parent_group_id, folder);
	EXPECT_EQ(doc.layers[6].parent_group_id, copies.back());
	ASSERT_TRUE(doc.Undo());
	EXPECT_EQ(doc.layers[8].parent_group_id, 0);
	ASSERT_TRUE(doc.Undo());
	EXPECT_EQ(doc.layers.size(), 5u);
}

TEST(lagi_image_editor, merge_only_selected_siblings_in_one_step_without_detaching_clipping_sets) {
	auto doc = Document::CreateBlank("Image", 3, 1, 72);
	doc.AddImageLayer("Left", 1, 1, {1, 2, 3, 255});
	int left = doc.ActiveLayer()->id;
	doc.AddImageLayer("Middle", 1, 1, {5, 6, 7, 255}, 1, 0);
	auto middle = *doc.ActiveLayer();
	doc.AddGroup("Right");
	int right = doc.ActiveLayer()->id;
	doc.AddImageLayer("Point", 1, 1, {10, 20, 30, 255}, 2, 0);
	doc.active_layer = 1;
	std::vector<int> selected{left, right};
	doc.layers[2].clipped = true;
	EXPECT_FALSE(doc.MergeLayers(selected));
	doc.layers[2].clipped = false;
	doc.layers[3].lock_all = true;
	EXPECT_FALSE(doc.MergeLayers(selected));
	doc.layers[3].lock_all = false;
	int history = doc.history_index;
	ASSERT_TRUE(doc.MergeLayers(selected));
	EXPECT_EQ(doc.history_index, history + 1);
	ASSERT_EQ(doc.layers.size(), 3u);
	EXPECT_EQ(doc.layers[1], middle);
	EXPECT_EQ(doc.active_layer, 2);
	EXPECT_EQ(doc.ActiveLayer()->name, "Right");
	EXPECT_FALSE(doc.ActiveLayer()->is_group);
	EXPECT_EQ(doc.ActiveLayer()->rgba, (std::vector<uint8_t>{1, 2, 3, 255, 0, 0, 0, 0, 10, 20, 30, 255}));
	ASSERT_TRUE(doc.Undo());
	ASSERT_EQ(doc.layers.size(), 5u);
	EXPECT_EQ(doc.layers[3].parent_group_id, right);
	ASSERT_TRUE(doc.Redo());
	EXPECT_EQ(doc.layers[1], middle);
}
