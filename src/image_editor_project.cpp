// Copyright (c) 2026, Aegisub-smzase contributors
//
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.

#include "image_editor_project.h"
#include "image_editor_gradient.h"

#include <algorithm>
#include <bit>
#include <climits>
#include <cstring>
#include <new>
#include <unordered_set>

#include <unicode/utf8.h>
#include <zlib.h>

namespace image_editor {
namespace {

// Header: magic, version, uncompressed size. Each 1 MiB block has a stored
// byte count and either zlib data or (when the sizes match) raw bytes. A
// trailing CRC32 covers the header and encoded blocks. Integers are LE.
using Bytes = std::span<uint8_t const>;
constexpr uint32_t base_version = 1;
constexpr uint32_t source_version = 2;
constexpr uint32_t extended_version = 3; // Gradient tracks, alpha view and optional PSD source.
constexpr uint32_t frame_version = 4; // Keep the source of a placed frame across reopen.
constexpr uint32_t orientation_version = 5; // Editable rotated frames and type.
constexpr size_t block_size = 1024 * 1024;
constexpr size_t max_payload = 768 * block_size;
constexpr size_t max_layers = 4096;
constexpr int max_id = 1 << 30;
constexpr int max_coordinate = 1000000;
static_assert(max_payload + max_payload / block_size * 4 + 20 <= kMaxProjectBytes);

struct InvalidProject {};

void Require(bool valid) {
	if (!valid) throw InvalidProject{};
}

void AppendUInt(std::vector<uint8_t>& data, uint32_t value) {
	for (int shift = 0; shift < 32; shift += 8)
		data.push_back(static_cast<uint8_t>(value >> shift));
}

uint32_t TakeUInt(Bytes& data) {
	Require(data.size() >= 4);
	uint32_t value = 0;
	for (int i = 0; i < 4; ++i) value |= static_cast<uint32_t>(data[i]) << (8 * i);
	data = data.subspan(4);
	return value;
}

uint32_t Checksum(Bytes data) {
	return static_cast<uint32_t>(crc32(0, data.data(), static_cast<uInt>(data.size())));
}

class Writer {
	std::vector<uint8_t> data;
	std::vector<uint8_t> pending;
	std::vector<uint8_t> compressed;
	size_t total = 0;

	void Block(Bytes raw) {
		compressed.resize(raw.size());
		uLongf size = static_cast<uLongf>(raw.size());
		auto result = compress2(compressed.data(), &size, raw.data(), static_cast<uLong>(raw.size()), Z_BEST_SPEED);
		Require(result == Z_OK || result == Z_BUF_ERROR);
		if (result == Z_OK && size < raw.size()) raw = Bytes(compressed).first(size);
		AppendUInt(data, static_cast<uint32_t>(raw.size()));
		data.insert(data.end(), raw.begin(), raw.end());
	}

public:
	static constexpr bool reading = false;
	uint32_t const version;

	explicit Writer(uint32_t format = base_version) : version(format) {
		data.insert(data.end(), kProjectMagic.begin(), kProjectMagic.end());
		AppendUInt(data, version);
		AppendUInt(data, 0);
		pending.reserve(block_size);
	}

	void Transfer(void const *source, size_t size) {
		Require(size <= max_payload - total);
		total += size;
		Bytes input(static_cast<uint8_t const *>(source), size);
		while (!input.empty()) {
			if (pending.empty() && input.size() >= block_size) {
				Block(input.first(block_size));
				input = input.subspan(block_size);
				continue;
			}
			size_t copied = std::min(input.size(), block_size - pending.size());
			pending.insert(pending.end(), input.begin(), input.begin() + copied);
			input = input.subspan(copied);
			if (pending.size() == block_size) {
				Block(pending);
				pending.clear();
			}
		}
	}

	std::vector<uint8_t> Finish() {
		if (!pending.empty()) Block(pending);
		for (int i = 0; i < 4; ++i) data[kProjectMagic.size() + 4 + i] = static_cast<uint8_t>(total >> (8 * i));
		AppendUInt(data, Checksum(data));
		return std::move(data);
	}
};

class Reader {
	Bytes data;
	Bytes block;
	std::vector<uint8_t> scratch;
	size_t remaining;

	void NextBlock() {
		size_t raw_size = std::min(remaining, block_size);
		size_t stored = TakeUInt(data);
		Require(stored && stored <= raw_size && stored <= data.size());
		if (stored == raw_size) block = data.first(stored);
		else {
			scratch.resize(raw_size);
			uLongf out_size = static_cast<uLongf>(raw_size);
			uLong in_size = static_cast<uLong>(stored);
			int result = uncompress2(scratch.data(), &out_size, data.data(), &in_size);
			Require(result == Z_OK && in_size == stored && out_size == raw_size);
			block = scratch;
		}
		data = data.subspan(stored);
	}

public:
	static constexpr bool reading = true;
	uint32_t version;

	explicit Reader(Bytes file) {
		Require(file.size() >= kProjectMagic.size() + 12 && file.size() <= kMaxProjectBytes);
		Require(std::equal(kProjectMagic.begin(), kProjectMagic.end(), file.begin()));
		data = file.first(file.size() - 4);
		auto trailer = file.last(4);
		Require(TakeUInt(trailer) == Checksum(data));
		data = data.subspan(kProjectMagic.size());
		version = TakeUInt(data);
		Require(version >= base_version && version <= orientation_version);
		remaining = TakeUInt(data);
		Require(remaining && remaining <= max_payload);

		// Check all block boundaries before any size in the file can cause
		// an image allocation. This also excludes trailing data after the payload.
		auto blocks = data;
		for (size_t offset = 0; offset < remaining; offset += block_size) {
			auto stored = TakeUInt(blocks);
			Require(stored && stored <= std::min(block_size, remaining - offset) && stored <= blocks.size());
			blocks = blocks.subspan(stored);
		}
		Require(blocks.empty());
	}

	size_t Remaining() const { return remaining; }

	void Transfer(void *destination, size_t size) {
		Require(size <= remaining);
		auto *out = static_cast<uint8_t *>(destination);
		while (size) {
			if (block.empty()) NextBlock();
			size_t copied = std::min(size, block.size());
			std::memcpy(out, block.data(), copied);
			block = block.subspan(copied);
			out += copied;
			size -= copied;
			remaining -= copied;
		}
	}

	void Finish() const { Require(!remaining && block.empty() && data.empty()); }
};

// Keep the field order shared by the encoder and decoder. The v1 wire format
// uses explicit scalar sizes and enum values, independent of struct padding.
template<class Archive, class T>
void Scalar(Archive& io, T& value) {
	static_assert(sizeof(T) == 4);
	uint8_t bytes[4];
	if constexpr (Archive::reading) {
		io.Transfer(bytes, 4);
		Bytes input(bytes);
		value = std::bit_cast<T>(TakeUInt(input));
	}
	else {
		auto bits = std::bit_cast<uint32_t>(value);
		for (int i = 0; i < 4; ++i) bytes[i] = static_cast<uint8_t>(bits >> (8 * i));
		io.Transfer(bytes, 4);
	}
}

void Number(auto& io, auto& value, int low, int high) {
	Scalar(io, value);
	Require(value >= low && value <= high);
}

template<class Archive, class T>
void Flag(Archive& io, T& value) {
	uint8_t byte = value ? 1 : 0;
	io.Transfer(&byte, 1);
	Require(byte <= 1);
	if constexpr (Archive::reading) value = byte != 0;
}

template<class Archive, class T>
void Choice(Archive& io, T& value, auto last) {
	uint8_t code = static_cast<uint8_t>(value);
	io.Transfer(&code, 1);
	Require(code <= static_cast<uint8_t>(last));
	if constexpr (Archive::reading) value = static_cast<T>(code);
	else Require(static_cast<int>(value) == code);
}

void Blend(auto& io, auto& mode) { Choice(io, mode, BlendMode::Luminosity); }
void Percent(auto& io, auto& value) { Number(io, value, 0, 100); }
void Angle(auto& io, auto& value) { Number(io, value, -180, 180); }

void Color(auto& io, auto& color) {
	io.Transfer(&color.r, 1);
	io.Transfer(&color.g, 1);
	io.Transfer(&color.b, 1);
	io.Transfer(&color.a, 1);
}

size_t Count(auto& io, size_t size, size_t limit) {
	Require(size <= limit);
	auto code = static_cast<uint32_t>(size);
	Scalar(io, code);
	Require(code <= limit);
	return code;
}

template<class Archive, class Container>
void ListSize(Archive& io, Container& list, size_t limit) {
	size_t count = Count(io, list.size(), limit);
	if constexpr (Archive::reading) list.resize(count);
}

template<class Archive, class Container>
void Buffer(Archive& io, Container& bytes, size_t size) {
	if constexpr (Archive::reading) {
		Require(size <= io.Remaining());
		bytes.resize(size);
	}
	else Require(bytes.size() == size);
	if (size) io.Transfer(bytes.data(), size);
}

void Text(auto& io, auto& text, size_t limit = 65536) {
	Buffer(io, text, Count(io, text.size(), limit));
	size_t i = 0;
	while (i < text.size()) {
		UChar32 c;
		U8_NEXT(text.data(), i, text.size(), c);
		Require(c > 0);
	}
}

void Effects(auto& io, auto& fx) {
	Flag(io, fx.enabled);
	Flag(io, fx.drop_shadow);
	Color(io, fx.shadow_color);
	Percent(io, fx.shadow_opacity);
	Angle(io, fx.shadow_angle);
	Number(io, fx.shadow_distance, 0, 300);
	Number(io, fx.shadow_size, 0, 250);
	Blend(io, fx.shadow_mode);
	Percent(io, fx.shadow_spread);

	Flag(io, fx.stroke);
	Color(io, fx.stroke_color);
	Percent(io, fx.stroke_opacity);
	Number(io, fx.stroke_size, 1, 250);
	Choice(io, fx.stroke_pos, StrokePosition::Center);
	Blend(io, fx.stroke_mode);
	Flag(io, fx.color_overlay);
	Color(io, fx.overlay_color);
	Percent(io, fx.overlay_opacity);
	Blend(io, fx.overlay_mode);
	Flag(io, fx.outer_glow);
	Color(io, fx.glow_color);
	Percent(io, fx.glow_opacity);
	Number(io, fx.glow_size, 0, 250);
	Blend(io, fx.glow_mode);
	Percent(io, fx.glow_spread);

	Flag(io, fx.bevel);
	Choice(io, fx.bevel_style, LayerEffects::BevelStyle::Stroke);
	Number(io, fx.bevel_depth, 1, 1000);
	Flag(io, fx.bevel_down);
	Number(io, fx.bevel_size, 1, 250);
	Number(io, fx.bevel_soften, 0, 16);
	Angle(io, fx.bevel_angle);
	Number(io, fx.bevel_altitude, 0, 90);
	Blend(io, fx.highlight_mode);
	Color(io, fx.highlight_color);
	Percent(io, fx.highlight_opacity);
	Blend(io, fx.shade_mode);
	Color(io, fx.shade_color);
	Percent(io, fx.shade_opacity);

	Flag(io, fx.inner_shadow);
	Blend(io, fx.inner_shadow_mode);
	Color(io, fx.inner_shadow_color);
	Percent(io, fx.inner_shadow_opacity);
	Angle(io, fx.inner_shadow_angle);
	Number(io, fx.inner_shadow_distance, 0, 300);
	Percent(io, fx.inner_shadow_choke);
	Number(io, fx.inner_shadow_size, 0, 250);
	Flag(io, fx.inner_glow);
	Blend(io, fx.inner_glow_mode);
	Color(io, fx.inner_glow_color);
	Percent(io, fx.inner_glow_opacity);
	Flag(io, fx.inner_glow_center);
	Percent(io, fx.inner_glow_choke);
	Number(io, fx.inner_glow_size, 0, 250);

	Flag(io, fx.satin);
	Blend(io, fx.satin_mode);
	Color(io, fx.satin_color);
	Percent(io, fx.satin_opacity);
	Angle(io, fx.satin_angle);
	Number(io, fx.satin_distance, 0, 300);
	Number(io, fx.satin_size, 0, 250);
	Flag(io, fx.satin_invert);
	Flag(io, fx.gradient_overlay);
	Blend(io, fx.gradient_mode);
	Color(io, fx.gradient_start);
	Color(io, fx.gradient_end);
	Choice(io, fx.gradient_style, GradientStyle::Diamond);
	Percent(io, fx.gradient_opacity);
	Angle(io, fx.gradient_angle);
	Number(io, fx.gradient_scale, 1, 1000);
	Flag(io, fx.gradient_reverse);
	Flag(io, fx.gradient_align);
	Flag(io, fx.pattern_overlay);
	Blend(io, fx.pattern_mode);
	Choice(io, fx.pattern, LayerEffects::Pattern::Noise);
	Color(io, fx.pattern_fg);
	Color(io, fx.pattern_bg);
	Percent(io, fx.pattern_opacity);
	Number(io, fx.pattern_scale, 1, 1000);
	Angle(io, fx.pattern_angle);
	Flag(io, fx.pattern_link);
}

void Typography(auto& io, auto& text) {
	Flag(io, text.active);
	Text(io, text.text, 4 * 1024 * 1024);
	Text(io, text.font_family);
	Number(io, text.font_size, 1, 2048);
	Flag(io, text.bold);
	Flag(io, text.italic);
	Number(io, text.align, 0, 6);
	Number(io, text.line_gap, 0, 4096);
	Flag(io, text.vertical);
	Color(io, text.color);
	Flag(io, text.underline);
	Flag(io, text.strike);
	Flag(io, text.all_caps);
	Flag(io, text.small_caps);
	Number(io, text.script, -1, 1);
	Number(io, text.tracking, -1000, 5000);
	Number(io, text.leading, 0, 4096);
	Number(io, text.baseline_shift, -4096, 4096);
	Number(io, text.width_scale, 1, 1000);
	Number(io, text.height_scale, 1, 1000);
	Number(io, text.indent_left, 0, 4096);
	Number(io, text.indent_right, 0, 4096);
	Number(io, text.indent_first, -4096, 4096);
	Number(io, text.space_before, 0, 4096);
	Number(io, text.space_after, 0, 4096);
	Number(io, text.box_width, 0, 16384);
	Number(io, text.antialias, 0, 2);
	Number(io, text.warp, 0, 8);
	Number(io, text.bend, -100, 100);
	Number(io, text.distort_x, -100, 100);
	Number(io, text.distort_y, -100, 100);
	Number(io, text.origin_x, -65536, 65536);
	Number(io, text.origin_y, -65536, 65536);
	Scalar(io, text.raster_checksum);
	if (io.version >= orientation_version) {
		Number(io, text.rotation, -18000, 18000);
		Flag(io, text.mirrored);
	}
}

void GradientTrack(auto& io, auto& stops) {
	ListSize(io, stops, MaxGradientStops);
	for (auto& stop : stops) {
		Scalar(io, stop.position);
		Scalar(io, stop.midpoint);
		Color(io, stop.color);
	}
}

void Adjustment(auto& io, auto& adjustment) {
	Choice(io, adjustment.kind, AdjustmentKind::SelectiveColor);
	bool gradient = adjustment.kind == AdjustmentKind::Gradient && io.version >= extended_version;
	for (size_t i = 0; i < adjustment.values.size(); ++i) {
		int limit = gradient && (i == 5 || i == 6) ? 1000000 : 65536;
		Number(io, adjustment.values[i], -limit, limit);
	}
	Color(io, adjustment.color);
	Color(io, adjustment.color2);
	if (gradient) {
		GradientTrack(io, adjustment.gradient_colors);
		GradientTrack(io, adjustment.gradient_opacity);
		Require(ValidGradient(adjustment));
	}
	else Require(adjustment.gradient_colors.empty() && adjustment.gradient_opacity.empty());
}

void FrameData(auto& io, auto& frame, auto& pixels) {
	Choice(io, frame.shape, FrameShape::Selection);
	Number(io, frame.source_width, 0, 32768);
	Number(io, frame.source_height, 0, 32768);
	Require((frame.source_width == 0) == (frame.source_height == 0));
	if (!frame.source_width) {
		Require(!frame.source && frame.image.Empty());
		return;
	}
	// The scaled source can extend far beyond the frame. Only the original
	// pixels and the part inside the mask are ever allocated.
	constexpr int limit = 1 << 30;
	Number(io, frame.image.w, 1, limit);
	Number(io, frame.image.h, 1, limit);
	Number(io, frame.image.x, -limit, std::min(limit, INT_MAX - frame.image.w));
	Number(io, frame.image.y, -limit, std::min(limit, INT_MAX - frame.image.h));
	Flag(io, frame.flip_horizontal);
	Flag(io, frame.flip_vertical);
	if (io.version >= orientation_version) {
		Number(io, frame.rotation, -18000, 18000);
		Number(io, frame.offset_x, -1, 1);
		Number(io, frame.offset_y, -1, 1);
	}
	size_t count = size_t(frame.source_width) * frame.source_height;
	Require(count <= max_payload / 4);
	Buffer(io, pixels, count * 4);
}

void Frame(Writer& io, Layer const& layer) {
	bool present = layer.frame != nullptr;
	Flag(io, present);
	if (!present) return;
	Require(layer.has_mask && !layer.IsParametric() && !layer.text_meta.active);
	auto const& frame = *layer.frame;
	Require(bool(frame.source) == (frame.source_width > 0));
	FrameData(io, frame, frame.source ? *frame.source : layer.rgba);
}

void Frame(Reader& io, Layer& layer) {
	bool present = false;
	Flag(io, present);
	if (!present) return;
	Require(layer.has_mask && !layer.IsParametric() && !layer.text_meta.active);
	auto frame = std::make_shared<FrameContent>();
	auto pixels = std::make_shared<std::vector<uint8_t>>();
	FrameData(io, *frame, *pixels);
	if (!pixels->empty()) frame->source = std::move(pixels);
	layer.frame = std::move(frame);
}

void LayerData(auto& io, auto& layer) {
	Number(io, layer.id, 1, max_id - 1);
	Text(io, layer.name);
	Flag(io, layer.is_group);
	Flag(io, layer.group_expanded);
	Number(io, layer.parent_group_id, 0, max_id - 1);
	Flag(io, layer.visible);
	Flag(io, layer.clipped);
	Flag(io, layer.has_mask);
	Flag(io, layer.mask_enabled);
	Flag(io, layer.lock_transparent);
	Flag(io, layer.lock_pixels);
	Flag(io, layer.lock_position);
	Flag(io, layer.lock_all);
	Blend(io, layer.blend_mode);
	Percent(io, layer.opacity);
	Percent(io, layer.fill_opacity);
	Effects(io, layer.effects);
	Typography(io, layer.text_meta);
	Adjustment(io, layer.adjustment);
	Number(io, layer.x, -max_coordinate, max_coordinate);
	Number(io, layer.y, -max_coordinate, max_coordinate);
	Number(io, layer.width, layer.is_group ? 0 : 1, layer.is_group ? 0 : 32768);
	Number(io, layer.height, layer.is_group ? 0 : 1, layer.is_group ? 0 : 32768);
	if (layer.is_group) Require(!layer.has_mask && !layer.IsParametric() && !layer.text_meta.active);
	if (layer.IsParametric()) Require(!layer.text_meta.active);
	size_t pixels = static_cast<size_t>(layer.width) * layer.height;
	Require(pixels <= max_payload / 4);
	Buffer(io, layer.rgba, pixels * 4);
	Buffer(io, layer.mask, layer.has_mask ? pixels : 0);
	if (io.version >= frame_version) Frame(io, layer);
}

// A group header follows every member of its contiguous subtree. Traverse
// top to bottom to reject orphaned children, broken spans and cycles.
void ValidateTree(Document const& doc) {
	std::unordered_set<int> ids;
	std::vector<int> groups;
	for (auto it = doc.layers.rbegin(); it != doc.layers.rend(); ++it) {
		if (it->is_reference) continue;
		Require(it->id < doc.next_layer_id && ids.insert(it->id).second);
		while (!groups.empty() && groups.back() != it->parent_group_id) groups.pop_back();
		Require(!it->parent_group_id || !groups.empty());
		if (it->is_group) groups.push_back(it->id);
		if (it->clipped) Require(it + 1 != doc.layers.rend() && CanClipTo(*it, *(it + 1)));
	}
}

void Layers(Writer& io, Document const& doc) {
	Require(doc.ActiveLayer());
	ValidateTree(doc);
	auto editable = [](Layer const& layer) { return !layer.is_reference; };
	size_t size = std::count_if(doc.layers.begin(), doc.layers.end(), editable);
	Require(size > 0);
	Count(io, size, max_layers);
	size_t active = std::count_if(doc.layers.begin(), doc.layers.begin() + doc.active_layer, editable);
	Count(io, std::min(active, size - 1), size - 1);
	bool editing_mask = doc.editing_mask && !doc.ActiveLayer()->is_reference;
	Require(!editing_mask || doc.ActiveLayer()->has_mask);
	Flag(io, editing_mask);
	for (auto const& layer : doc.layers) if (editable(layer)) LayerData(io, layer);
}

void Layers(Reader& io, Document& doc) {
	size_t size = Count(io, 0, max_layers);
	Require(size > 0);
	doc.active_layer = static_cast<int>(Count(io, 0, size - 1));
	Flag(io, doc.editing_mask);
	doc.layers.resize(size);
	for (auto& layer : doc.layers) LayerData(io, layer);
	ValidateTree(doc);
	Require(!doc.editing_mask || doc.ActiveLayer()->has_mask);
}

template<class Archive, class Mask>
void Selection(Archive& io, Mask& selection, int width, int height) {
	if constexpr (Archive::reading) {
		selection.width = width;
		selection.height = height;
	}
	else Require(selection.width == width && selection.height == height);
	bool previous = !selection.last_alpha.empty();
	Flag(io, previous);
	size_t pixels = static_cast<size_t>(width) * height;
	Buffer(io, selection.alpha, pixels);
	Buffer(io, selection.last_alpha, previous ? pixels : 0);
	if constexpr (Archive::reading) selection.UpdateActiveFlag();
}

void NamedSelections(Writer& io, Document const& doc) {
	Count(io, doc.saved_selections.size(), 512);
	for (auto const& [name, selection] : doc.saved_selections) {
		Require(selection && !name.empty());
		Text(io, name);
		Selection(io, *selection, doc.width, doc.height);
	}
}

void NamedSelections(Reader& io, Document& doc) {
	size_t count = Count(io, 0, 512);
	for (size_t i = 0; i < count; ++i) {
		std::string name;
		Text(io, name);
		Require(!name.empty() && !doc.saved_selections.contains(name));
		auto selection = std::make_shared<SelectionMask>();
		Selection(io, *selection, doc.width, doc.height);
		doc.saved_selections.emplace(std::move(name), std::move(selection));
	}
}

void AlphaView(auto& io, auto& doc) {
	// Undo can remove the selected channel while leaving its view name behind.
	bool active = doc.saved_selections.contains(doc.visible_alpha_channel);
	Flag(io, active);
	if (active) {
		Text(io, doc.visible_alpha_channel);
		Require(doc.saved_selections.contains(doc.visible_alpha_channel));
		Flag(io, doc.alpha_overlay);
	}
}

void Position(auto& io, auto& point) {
	Number(io, point.x, -max_coordinate, max_coordinate);
	Number(io, point.y, -max_coordinate, max_coordinate);
}

void ProjectData(auto& io, auto& doc) {
	Text(io, doc.name);
	Number(io, doc.width, 1, 8192);
	Number(io, doc.height, 1, 8192);
	Number(io, doc.dpi, 1, 1200);
	Number(io, doc.next_layer_id, 1, max_id);
	Flag(io, doc.channel_r);
	Flag(io, doc.channel_g);
	Flag(io, doc.channel_b);
	Layers(io, doc);
	Selection(io, doc.selection, doc.width, doc.height);
	NamedSelections(io, doc);
	if (io.version >= extended_version) AlphaView(io, doc);
	ListSize(io, doc.guides_x, 65536);
	for (auto& x : doc.guides_x) Number(io, x, 0, doc.width);
	ListSize(io, doc.guides_y, 65536);
	for (auto& y : doc.guides_y) Number(io, y, 0, doc.height);
	ListSize(io, doc.paths, 4096);
	Number(io, doc.active_path, -1, static_cast<int>(doc.paths.size()) - 1);
	size_t remaining_anchors = 1024 * 1024;
	for (auto& path : doc.paths) {
		Text(io, path.name);
		Flag(io, path.closed);
		ListSize(io, path.anchors, remaining_anchors);
		remaining_anchors -= path.anchors.size();
		for (auto& anchor : path.anchors) {
			Position(io, anchor.pt);
			Position(io, anchor.in_ctrl);
			Position(io, anchor.out_ctrl);
			Flag(io, anchor.has_in);
			Flag(io, anchor.has_out);
		}
	}
}

void NativeSource(auto& io, auto& bytes) {
	auto length = Count(io, bytes.size(), kMaxPhotoshopSourceBytes);
	Require(length >= 26);
	Buffer(io, bytes, length);
	Require(std::memcmp(bytes.data(), "8BPS\0\1", 6) == 0);
}

bool HasNativeSource(auto& io, Document const& doc) {
	if (io.version < extended_version) return io.version == source_version;
	bool present = doc.photoshop_source != nullptr;
	Flag(io, present);
	return present;
}

uint32_t ProjectVersion(Document const& doc) {
	for (auto const& layer : doc.layers) {
		if (layer.is_reference) continue;
		if (layer.text_meta.rotation || layer.text_meta.mirrored) return orientation_version;
		if (layer.frame && (layer.frame->rotation || layer.frame->offset_x || layer.frame->offset_y)) return orientation_version;
	}
	for (auto const& layer : doc.layers)
		if (!layer.is_reference && layer.frame) return frame_version;
	if (doc.saved_selections.contains(doc.visible_alpha_channel)) return extended_version;
	for (auto const& layer : doc.layers) {
		if (!layer.is_reference && layer.adjustment.kind == AdjustmentKind::Gradient && !LegacyGradient(layer.adjustment))
			return extended_version;
	}
	return doc.photoshop_source ? source_version : base_version;
}

} // namespace

std::vector<uint8_t> SerializeProject(Document const& document) {
	try {
		Writer io(ProjectVersion(document));
		ProjectData(io, document);
		if (HasNativeSource(io, document)) NativeSource(io, *document.photoshop_source);
		return io.Finish();
	}
	catch (InvalidProject const&) { return {}; }
	catch (std::bad_alloc const&) { return {}; }
}

std::optional<Document> DeserializeProject(std::span<uint8_t const> data) {
	try {
		Reader io(data);
		Document document;
		ProjectData(io, document);
		if (HasNativeSource(io, document)) {
			auto source = std::make_shared<std::vector<uint8_t>>();
			NativeSource(io, *source);
			document.photoshop_source = std::move(source);
		}
		io.Finish();
		document.PushHistory("Open");
		return document;
	}
	catch (InvalidProject const&) { return {}; }
	catch (std::bad_alloc const&) { return {}; }
}

std::vector<uint8_t> SerializeLayerEffects(LayerEffects const& effects) {
	try {
		Writer io;
		Effects(io, effects);
		return io.Finish();
	}
	catch (InvalidProject const&) { return {}; }
	catch (std::bad_alloc const&) { return {}; }
}

std::optional<LayerEffects> DeserializeLayerEffects(std::span<uint8_t const> data) {
	try {
		Reader io(data);
		Require(io.version == base_version);
		LayerEffects effects;
		Effects(io, effects);
		io.Finish();
		return effects;
	}
	catch (InvalidProject const&) { return {}; }
	catch (std::bad_alloc const&) { return {}; }
}

} // namespace image_editor
