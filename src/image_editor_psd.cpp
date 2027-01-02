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

#include "image_editor_psd.h"
#include "image_editor_gradient.h"

#include <libaegisub/file_mapping.h>
#include <libaegisub/io.h>

#include <boost/locale/encoding_utf.hpp>
#include <zlib.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <iterator>
#include <ostream>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <unordered_set>

namespace image_editor {
namespace {

// Adobe Photoshop File Formats Specification, PSD (version 1). Channels
// within a layer use straight colour. The merged image uses a white matte.
constexpr std::string_view blend_keys[] = {
	"norm", "diss", "dark", "mul ", "idiv", "lbrn", "dkCl", "lite", "scrn",
	"div ", "lddg", "lgCl", "over", "sLit", "hLit", "vLit", "lLit", "pLit",
	"hMix", "diff", "smud", "fsub", "fdiv", "hue ", "sat ", "colr", "lum "
};
static_assert(std::size(blend_keys) == static_cast<size_t>(BlendMode::Count));
constexpr int max_records = 10000;
constexpr int max_canvas = 8192;
constexpr size_t max_layer_bytes = 512 * 1024 * 1024;
constexpr char invalid[] = "Invalid or incomplete Photoshop file.";
constexpr char bad_layer[] = "Invalid Photoshop layer size, channels or group structure.";
constexpr char unsupported[] = "This file requires a composite image. Save it with Maximize Compatibility in Photoshop.";
constexpr char too_large[] = "The Photoshop image exceeds the editor's size limit.";
constexpr char rasterized[] = "Some text, fills, effects or adjustments were rasterized in the PSD copy.";

void Check(bool ok, char const *message = invalid) {
	if (!ok) throw std::runtime_error(message);
}

bool ValidBounds(int x, int y, int64_t w, int64_t h) {
	return x >= -1000000 && x <= 1000000 && y >= -1000000 && y <= 1000000 &&
		w >= 0 && w <= 30000 && h >= 0 && h <= 30000 && w * h <= max_canvas * max_canvas;
}

constexpr std::string_view color_keys[] = {"Rd  ", "Yllw", "Grn ", "Cyn ", "Bl  ", "Mgnt"};
constexpr std::string_view gradient_styles[] = {"Lnr ", "Rdl ", "Angl", "Rflc", "Dmnd"};
constexpr std::string_view gradient_methods[] = {"Gcls", "Perc", "Lnr ", "Smoo"};

class Writer {
	std::ostream& out;
public:
	explicit Writer(std::ostream& stream) : out(stream) {
		out.exceptions(std::ios::badbit | std::ios::failbit);
	}

	void Byte(int n) { out.put(static_cast<char>(n)); }
	void Short(int n) { Byte(n >> 8); Byte(n); }
	void Long(uint32_t n) { Short(n >> 16); Short(n & 0xffff); }
	void Bytes(std::string_view data) { if (!data.empty()) out.write(data.data(), data.size()); }
	std::streamoff Position() { return out.tellp(); }
	void Seek(std::streamoff pos) { out.seekp(pos); }

	// The length fields for all layer channels precede the actual channels.
	// Seek back to fill them in, keeping only one compressed row in memory.
	std::streamoff Start() {
		auto pos = Position();
		Long(0);
		return pos;
	}
	void PatchLength(std::streamoff pos, std::streamoff start) {
		auto end = Position();
		Check(end >= start && end <= 0x7fffffff, too_large);
		Seek(pos);
		Long(static_cast<uint32_t>(end - start));
		Seek(end);
	}
	void End(std::streamoff pos) {
		while ((Position() - pos) % 4) Byte(0);
		PatchLength(pos, pos + 4);
	}
	void Tag(std::string_view key, uint32_t length) {
		Bytes("8BIM");
		Bytes(key);
		Long(length);
	}
	void Resource(int id, uint32_t length, std::string_view name = {}) {
		Bytes("8BIM");
		Short(id);
		Check(name.size() <= 255, too_large);
		Byte(static_cast<int>(name.size()));
		Bytes(name);
		if (name.size() % 2 == 0) Byte(0);
		Long(length);
	}
	void Unicode(std::string_view name, bool terminate = false) {
		auto text = boost::locale::conv::utf_to_utf<char16_t>(name.data(), name.data() + name.size(), boost::locale::conv::stop);
		if (terminate) text.push_back(0);
		Check(text.size() <= 32767, too_large);
		Long(static_cast<uint32_t>(text.size()));
		for (char16_t u : text) Short(u);
	}
	void Color(RGBA c) {
		Short(0); // Photoshop RGB colour space
		for (auto component : {c.r, c.g, c.b}) Short(component * 257);
		Short(0);
	}
	void Key(std::string_view key) {
		Long(key.size() == 4 ? 0 : static_cast<uint32_t>(key.size()));
		Bytes(key);
	}
	void Descriptor(std::string_view class_id, int fields, std::string_view name = "") {
		Unicode(name, true);
		Key(class_id);
		Long(fields);
	}
	void Number(std::string_view key, double value, std::string_view unit = {}) {
		Key(key);
		Bytes(unit.empty() ? "doub" : "UntF");
		Bytes(unit);
		uint64_t bits = std::bit_cast<uint64_t>(value);
		Long(static_cast<uint32_t>(bits >> 32));
		Long(static_cast<uint32_t>(bits));
	}
	void Enum(std::string_view key, std::string_view type, std::string_view value) {
		Key(key);
		Bytes("enum");
		Key(type);
		Key(value);
	}
	void DescriptorColor(RGBA color) {
		Key("Clr ");
		Bytes("Objc");
		Descriptor("RGBC", 3);
		Number("Rd  ", color.r);
		Number("Grn ", color.g);
		Number("Bl  ", color.b);
	}
	void Bounds(RectI bounds) {
		Long(bounds.y);
		Long(bounds.x);
		Long(bounds.Bottom());
		Long(bounds.Right());
	}
};

// PackBits repeat packets are useful from three equal bytes onward. Each
// Photoshop row is independent and every packet covers at most 128 bytes.
void PackRow(std::string_view row, std::string& packed) {
	packed.clear();
	size_t first = 0;
	auto flush = [&](size_t end) {
		if (first == end) return;
		packed.push_back(static_cast<char>(end - first - 1));
		packed.append(row.substr(first, end - first));
		first = end;
	};
	for (size_t i = 0; i < row.size();) {
		if (i + 2 < row.size() && row[i] == row[i + 1] && row[i] == row[i + 2]) {
			flush(i);
			size_t end = i + 3;
			while (end < row.size() && end - i < 128 && row[end] == row[i]) ++end;
			packed.push_back(static_cast<char>(257 - (end - i)));
			packed.push_back(row[i]);
			first = i = end;
		}
		else if (++i - first == 128) flush(i);
	}
	flush(row.size());
}

// One RLE length table for all composite planes, one per individual layer
// channel. -2 is a grayscale user mask and -1 is the transparency channel.
void WritePixels(Writer& out, Layer const& layer, int channel, SavedSelections const *merged = nullptr,
	bool white_mask = false) {
	int planes = merged ? 4 + static_cast<int>(merged->size()) : 1;
	out.Short(1); // RLE
	auto table = out.Position();
	std::string lengths(2 * planes * layer.height, '\0');
	out.Bytes(lengths);
	std::string row(layer.width, '\0'), packed;
	size_t entry = 0;
	for (int p = 0; p < planes; ++p) {
		int c = merged ? p : channel == -1 ? 3 : channel;
		auto const *mask = &layer.mask;
		if (p >= 4) mask = &std::next(merged->begin(), p - 4)->second->alpha;
		for (int y = 0; y < layer.height; ++y) {
			size_t base = static_cast<size_t>(y) * layer.width;
			if (c == -2 && white_mask)
				std::fill(row.begin(), row.end(), static_cast<char>(255));
			else if (c == -2 || p >= 4)
				std::copy_n(mask->data() + base, layer.width, row.data());
			else {
				auto pixel = layer.rgba.data() + base * 4;
				for (int x = 0; x < layer.width; ++x, pixel += 4) {
					int value = pixel[c];
					if (merged && c != 3 && pixel[3] != 0)
						value = 255 - ((255 - value) * pixel[3] + 127) / 255;
					row[x] = static_cast<char>(value);
				}
			}
			PackRow(row, packed);
			lengths[entry++] = static_cast<char>(packed.size() >> 8);
			lengths[entry++] = static_cast<char>(packed.size());
			out.Bytes(packed);
		}
	}
	auto end = out.Position();
	out.Seek(table);
	out.Bytes(lengths);
	out.Seek(end);
	Check(end <= 0x7fffffff, too_large);
}

void WriteDescriptor(Writer& out, LayerAdjustment const& adjustment) {
	auto const& v = adjustment.values;
	bool fill = adjustment.kind == AdjustmentKind::SolidColor;
	bool vibrance = adjustment.kind == AdjustmentKind::Vibrance;
	out.Bytes("8BIM");
	out.Bytes(fill ? "SoCo" : vibrance ? "vibA" : "blwh");
	auto tag = out.Start();
	out.Long(16); // Action descriptor version
	if (fill) {
		out.Descriptor("null", 1);
		out.DescriptorColor(adjustment.color);
	}
	else if (vibrance) {
		out.Descriptor("null", 2);
		out.Key("vibrance");
		out.Bytes("long");
		out.Long(v[0]);
		out.Key("Strt");
		out.Bytes("long");
		out.Long(v[1]);
	}
	else {
		out.Descriptor("null", 7);
		for (int i = 0; i < 6; ++i) out.Number(color_keys[i], v[i]);
		out.Key("useTint");
		out.Bytes("bool");
		out.Byte(0);
	}
	out.End(tag);
}

bool GradientCoversCanvas(Layer const& layer, int width, int height) {
	return layer.adjustment.kind == AdjustmentKind::Gradient && layer.x <= 0 && layer.y <= 0 &&
		layer.x + layer.width >= width && layer.y + layer.height >= height;
}

bool CanWriteGradient(Layer const& layer, Document const& doc) {
	// A non-destructive crop can leave the complete fill and its mask larger
	// than the canvas. A partial fill still requires the raster fallback.
	auto const& v = layer.adjustment.values;
	return GradientCoversCanvas(layer, doc.width, doc.height) &&
		v[11] && ValidGradient(layer.adjustment) && std::abs(100 * v[1] + v[4]) <= 36000;
}

void WriteGradientStops(Writer& out, LayerAdjustment const& a, bool opacity) {
	std::span<GradientStop const> stops = opacity ? a.gradient_opacity : a.gradient_colors;
	GradientStop endpoints[] = {{0, 50, a.color}, {4096, 50, a.color2}};
	if (stops.empty()) stops = endpoints;
	out.Key(opacity ? "Trns" : "Clrs");
	out.Bytes("VlLs");
	out.Long(static_cast<uint32_t>(stops.size()));
	for (auto const& stop : stops) {
		out.Bytes("Objc");
		if (opacity) {
			out.Descriptor("TrnS", 3);
			out.Number("Opct", stop.color.a * 100.0 / 255, "#Prc");
		}
		else {
			out.Descriptor("Clrt", 4);
			out.DescriptorColor(stop.color);
			out.Enum("Type", "Clry", "UsrS");
		}
		out.Key("Lctn");
		out.Bytes("long");
		out.Long(stop.position);
		out.Key("Mdpn");
		out.Bytes("long");
		out.Long(stop.midpoint);
	}
}

void WriteGradientDefinition(Writer& out, LayerAdjustment const& a, std::string_view name,
	std::string_view label = "") {
	out.Key("Grad");
	out.Bytes("Objc");
	out.Descriptor("Grdn", 5, label);
	out.Key("Nm  ");
	out.Bytes("TEXT");
	out.Unicode(name, true);
	out.Enum("GrdF", "GrdF", "CstS");
	int smoothness = LegacyGradient(a) ? 0 : 100 - a.values[10];
	out.Number("Intr", std::round(smoothness * 4096.0 / 100));
	WriteGradientStops(out, a, false);
	WriteGradientStops(out, a, true);
}

void WriteGradientFill(Writer& out, LayerAdjustment const& a) {
	auto const& v = a.values;
	out.Bytes("8BIMGdFl");
	auto tag = out.Start();
	out.Long(16);
	out.Descriptor("null", 9);
	out.Key("Dthr");
	out.Bytes("bool");
	out.Byte(v[8] != 0);
	out.Key("Rvrs");
	out.Bytes("bool");
	out.Byte(v[3] != 0);
	out.Enum("gradientsInterpolationMethod", "gradientInterpolationMethodType", gradient_methods[v[7]]);
	out.Number("Angl", v[1] + v[4] / 100.0, "#Ang");
	out.Enum("Type", "GrdT", gradient_styles[v[0]]);
	out.Key("Algn");
	out.Bytes("bool");
	out.Byte(!v[9]);
	out.Number("Scl ", v[2] + (v[11] - 1) / 10000.0, "#Prc");
	out.Key("Ofst");
	out.Bytes("Objc");
	out.Descriptor("Pnt ", 2);
	out.Number("Hrzn", v[5] / 100.0, "#Prc");
	out.Number("Vrtc", v[6] / 100.0, "#Prc");
	WriteGradientDefinition(out, a, "Custom");
	out.End(tag);
}

void WriteGradientMap(Writer& out, LayerAdjustment const& adjustment) {
	out.Bytes("8BIMgrdm");
	auto tag = out.Start();
	out.Short(1);
	out.Byte(adjustment.values[0] != 0);
	out.Byte(0);
	out.Unicode("", true);
	out.Short(2);
	for (int position : {0, 4096}) {
		out.Long(position);
		out.Long(50);
		out.Color(position ? adjustment.color2 : adjustment.color);
		out.Short(0);
	}
	out.Short(2);
	for (int position : {0, 4096}) {
		out.Long(position);
		out.Long(50);
		out.Short(255);
	}
	out.Short(2);
	out.Short(4096);
	out.Short(32); // Expansion data, solid RGB gradient
	out.Short(0);
	out.Long(0);
	out.Long(0);
	out.Long(4096);
	out.Short(3);
	for (int i = 0; i < 4; ++i) out.Short(0);
	for (int i = 0; i < 4; ++i) out.Short(32768);
	out.Long(0);
	out.End(tag);
}

void WriteAdjustment(Writer& out, LayerAdjustment const& adjustment) {
	auto const& v = adjustment.values;
	switch (adjustment.kind) {
	case AdjustmentKind::SolidColor:
	case AdjustmentKind::Vibrance:
	case AdjustmentKind::BlackWhite:
		WriteDescriptor(out, adjustment);
		break;
	case AdjustmentKind::Gradient:
		WriteGradientFill(out, adjustment);
		break;
	case AdjustmentKind::GradientMap:
		WriteGradientMap(out, adjustment);
		break;
	case AdjustmentKind::BrightnessContrast:
		out.Tag("brit", 8);
		out.Short(v[0]);
		out.Short(v[1]);
		out.Short(127);
		out.Short(0);
		break;
	case AdjustmentKind::Curves: {
		Check(v[5] >= 0 && v[5] <= 3, bad_layer);
		out.Bytes("8BIMcurv");
		auto tag = out.Start();
		out.Byte(0); // Control points
		out.Short(1);
		out.Long(1u << v[5]);
		out.Short(5);
		for (int i = 0; i < 5; ++i) {
			out.Short(v[i]);
			out.Short(LayerAdjustment::curve_inputs[i]);
		}
		out.End(tag);
		break;
	}
	case AdjustmentKind::PhotoFilter:
		out.Tag("phfl", 20);
		out.Short(2);
		out.Color(adjustment.color);
		out.Long(v[0] * 100);
		out.Byte(v[1] != 0);
		out.Byte(0);
		out.Short(0);
		break;
	case AdjustmentKind::ChannelMixer:
		out.Tag("mixr", 44);
		out.Short(1);
		out.Short(0);
		for (int c = 0; c < 4; ++c) {
			for (int i = 0; i < 3; ++i) out.Short(c == 3 ? 0 : v[c * 4 + i]);
			out.Short(c == 3 ? 100 : 0);
			out.Short(c == 3 ? 0 : v[c * 4 + 3]);
		}
		break;
	case AdjustmentKind::SelectiveColor:
		out.Tag("selc", 84);
		out.Short(1);
		out.Short(v[5] != 0);
		out.Long(0);
		out.Long(0);
		for (int c = 0; c < 9; ++c)
			for (int i = 1; i <= 4; ++i) out.Short(c == v[0] ? v[i] : 0);
		break;
	case AdjustmentKind::Invert:
		out.Tag("nvrt", 0);
		break;
	case AdjustmentKind::Threshold:
	case AdjustmentKind::Posterize:
		out.Tag(adjustment.kind == AdjustmentKind::Threshold ? "thrs" : "post", 4);
		out.Short(v[0]);
		out.Short(0);
		break;
	case AdjustmentKind::ColorBalance:
		out.Tag("blnc", 20);
		for (int i = 0; i < 9; ++i) out.Short(v[i]);
		out.Byte(v[9] != 0);
		out.Byte(0);
		break;
	case AdjustmentKind::Exposure:
		out.Tag("expA", 16);
		out.Short(1);
		out.Long(std::bit_cast<uint32_t>(v[0] / 100.f));
		out.Long(std::bit_cast<uint32_t>(v[1] / 1000.f));
		out.Long(std::bit_cast<uint32_t>(v[2] / 100.f));
		out.Short(0);
		break;
	case AdjustmentKind::HueSaturation:
		out.Tag("hue2", 100);
		out.Short(2);
		out.Byte(v[3] != 0);
		out.Byte(0);
		out.Short(v[3] ? v[0] : 0);
		out.Short(v[3] ? (v[1] + 101) / 2 : 25);
		out.Short(v[3] ? v[2] : 0);
		for (int i = 0; i < 3; ++i) out.Short(v[3] ? 0 : v[i]);
		for (int hue = 0; hue < 360; hue += 60) {
			// Default hue ranges with no per-colour corrections
			for (int offset : {-45, -15, 15, 45}) out.Short((hue + 360 + offset) % 360);
			out.Long(0);
			out.Short(0);
		}
		break;
	case AdjustmentKind::Levels:
		out.Tag("levl", 292);
		out.Short(2);
		for (int c = 0; c < 29; ++c) {
			out.Short(c == v[5] ? v[0] : 0);
			out.Short(c == v[5] ? v[2] : 255);
			out.Short(c == v[5] ? v[3] : 0);
			out.Short(c == v[5] ? v[4] : 255);
			out.Short(c == v[5] ? v[1] : 100);
		}
		break;
	default: throw std::runtime_error(bad_layer);
	}
}

struct OutputRecord {
	Layer const *layer = nullptr; // Null for the lower boundary of a group
	std::array<std::streamoff, 5> lengths{};
	bool render_style = false;
	bool parametric = false;
	bool limited = false;
	bool HasMask() const { return layer && !render_style && (layer->has_mask || limited); }
	// Photoshop saves gradient pixel channels as a compatibility fallback.
	bool Empty() const {
		return !layer || layer->is_group || (parametric && layer->adjustment.kind != AdjustmentKind::Gradient);
	}
};
constexpr int channels[] = {-1, 0, 1, 2, -2};

void WriteRecord(Writer& out, OutputRecord& record, int id, RectI canvas) {
	Layer const divider;
	auto const& l = record.layer ? *record.layer : divider;
	RectI bounds{l.x, l.y, l.width, l.height};
	out.Bounds(record.Empty() ? RectI{} : record.render_style ? canvas : bounds);
	int planes = record.HasMask() ? 5 : 4;
	out.Short(planes);
	for (int i = 0; i < planes; ++i) {
		out.Short(channels[i]);
		record.lengths[i] = out.Start();
	}
	out.Bytes("8BIM");
	out.Bytes(blend_keys[static_cast<size_t>(l.blend_mode)]);
	out.Byte(record.render_style ? 255 : (l.opacity * 255 + 50) / 100);
	out.Byte(l.clipped);
	out.Byte(8 | (record.Empty() || record.parametric ? 16 : 0) | (l.visible ? 0 : 2) | (l.lock_transparent ? 1 : 0));
	out.Byte(0);
	auto extra = out.Start();
	out.Long(record.HasMask() ? 20 : 0);
	if (record.HasMask()) {
		out.Bounds(bounds);
		out.Byte(record.limited ? 0 : 255);
		out.Byte(record.limited || l.mask_enabled ? 0 : 2);
		out.Short(0);
	}
	out.Long(0); // Default blending ranges
	std::string_view name = record.layer ? std::string_view(l.name) : "</Layer group>";
	auto legacy = name.substr(0, 31);
	out.Byte(static_cast<int>(legacy.size()));
	for (unsigned char c : legacy) out.Byte(c < 128 ? c : '?');
	for (size_t i = legacy.size() + 1; i % 4; ++i) out.Byte(0);
	out.Bytes("8BIMluni");
	auto block = out.Start();
	out.Unicode(name);
	out.End(block);
	out.Tag("lyid", 4);
	out.Long(id);
	out.Tag("lspf", 4);
	out.Long((l.lock_all ? 0x80000000u : 0u) | (l.lock_position ? 4 : 0) |
		(l.lock_pixels ? 2 : 0) | (l.lock_transparent ? 1 : 0));
	if (!record.render_style && l.fill_opacity != 100) {
		out.Tag("iOpa", 4);
		out.Byte((l.fill_opacity * 255 + 50) / 100);
		out.Byte(0);
		out.Short(0);
	}
	if (l.is_group) {
		out.Tag("lsct", 16);
		out.Long(l.group_expanded ? 1 : 2);
		out.Bytes("8BIMpass");
		out.Long(0);
	}
	else if (!record.layer) {
		out.Tag("lsct", 4);
		out.Long(3);
	}
	else if (record.parametric) WriteAdjustment(out, l.adjustment);
	out.End(extra);
}

// Photoshop stores a lower boundary record before each group's children,
// then the folder record. Walk from top to bottom to insert those markers.
struct ExportPlan {
	std::vector<OutputRecord> records;
	int active = 0;
	bool rasterize = false;
};

void PrepareExport(Document const& doc, ExportPlan& plan) {
	Check(doc.width > 0 && doc.width <= max_canvas && doc.height > 0 && doc.height <= max_canvas, too_large);
	Check(doc.layers.size() <= max_records, too_large);
	Check(doc.saved_selections.size() <= 52 && doc.paths.size() <= 998, too_large);
	for (auto const& [name, mask] : doc.saved_selections) {
		Check(mask && mask->width == doc.width && mask->height == doc.height && !name.empty() &&
			mask->alpha.size() == static_cast<size_t>(doc.width) * doc.height, bad_layer);
	}
	auto const& layers = doc.layers;
	std::unordered_set<int> ids;
	std::vector<int> groups;
	for (int i = static_cast<int>(layers.size()) - 1; i >= 0; --i) {
		auto const& l = layers[i];
		if (l.is_reference) continue;
		Check(l.id > 0 && ids.insert(l.id).second, bad_layer);
		Check(!l.clipped || (i && CanClipTo(l, layers[i - 1])), bad_layer);
		Check(l.blend_mode >= BlendMode::Normal && l.blend_mode < BlendMode::Count &&
			l.opacity >= 0 && l.opacity <= 100 && l.fill_opacity >= 0 && l.fill_opacity <= 100, bad_layer);
		while (!groups.empty() && groups.back() != l.parent_group_id) {
			plan.records.emplace_back();
			groups.pop_back();
		}
		Check(!groups.empty() || !l.parent_group_id, bad_layer);
		if (doc.active_layer == i) plan.active = static_cast<int>(plan.records.size());
		auto& record = plan.records.emplace_back();
		record.layer = &l;
		if (l.is_group) {
			Check(!l.has_mask && !l.clipped && !l.IsParametric(), bad_layer);
			groups.push_back(l.id);
			continue;
		}
		Check(ValidBounds(l.x, l.y, l.width, l.height) && !l.IsEmpty(), bad_layer);
		size_t area = static_cast<size_t>(l.width) * l.height;
		Check(l.rgba.size() == 4 * area && (!l.has_mask || l.mask.size() == area), bad_layer);
		bool solid = l.adjustment.kind == AdjustmentKind::SolidColor && l.adjustment.color.a == 255;
		record.render_style = !l.IsAdjustment() && l.effects.HasAnyActive();
		record.parametric = !record.render_style && (l.IsAdjustment() || solid || CanWriteGradient(l, doc));
		// Photoshop applies adjustments everywhere by default. A black mask
		// outside the bounds confines moved or cropped adjustments to the
		// same pixels without merging any of the layers underneath.
		record.limited = record.parametric && (l.x > 0 || l.y > 0 ||
			l.x + l.width < doc.width || l.y + l.height < doc.height);
		plan.rasterize |= (l.IsFill() && !record.parametric) || l.text_meta.active || record.render_style;
	}
	plan.records.resize(plan.records.size() + groups.size());
	Check(!plan.records.empty() && plan.records.size() <= max_records, bad_layer);
	std::reverse(plan.records.begin(), plan.records.end());
	plan.active = static_cast<int>(plan.records.size()) - 1 - plan.active;
}

// Saved paths are fixed-size records in image resources. Coordinates are
// signed 8.24 fractions of the image size, in vertical/horizontal order.
void WritePath(Writer& out, Document const& doc, VectorPath const& path, int id) {
	Check(path.anchors.size() <= 65535, too_large);
	out.Resource(id, static_cast<uint32_t>(26 * (2 + path.anchors.size())), path.name);
	out.Short(6); // Fill rule
	for (int i = 0; i < 6; ++i) out.Long(0);
	out.Short(path.closed ? 0 : 3);
	out.Short(static_cast<int>(path.anchors.size()));
	for (int i = 0; i < 11; ++i) out.Short(0);
	auto coordinate = [&](float position, int extent) {
		double fixed = position * 16777216.0 / extent;
		Check(fixed >= -2147483648.0 && fixed <= 2147483647.0, too_large);
		out.Long(static_cast<uint32_t>(std::lround(fixed)));
	};
	auto point = [&](PointF p) {
		coordinate(p.y, doc.height);
		coordinate(p.x, doc.width);
	};
	for (auto const& a : path.anchors) {
		out.Short(path.closed ? 2 : 5); // Independent handles
		point(a.has_in ? a.in_ctrl : a.pt);
		point(a.pt);
		point(a.has_out ? a.out_ctrl : a.pt);
	}
}

void WriteResources(Writer& out, Document const& doc, int active) {
	auto resources = out.Start();
	out.Resource(1005, 16); // ResolutionInfo
	for (int axis = 0; axis < 2; ++axis) {
		out.Short(std::clamp(doc.dpi, 1, 1200));
		out.Short(0);
		out.Short(1); // Pixels per inch
		out.Short(1); // Inches
	}
	out.Resource(1024, 2);
	out.Short(active);
	auto guides = doc.guides_x.size() + doc.guides_y.size();
	if (guides) {
		Check(guides <= 131072, too_large);
		out.Resource(1032, static_cast<uint32_t>(16 + 5 * guides));
		out.Long(1);
		out.Long(576);
		out.Long(576);
		out.Long(static_cast<uint32_t>(guides));
		for (int axis : {0, 1}) {
			for (int value : axis ? doc.guides_y : doc.guides_x) {
				out.Long(static_cast<uint32_t>(value) * 32);
				out.Byte(axis);
			}
		}
		if (guides % 2) out.Byte(0);
	}
	if (!doc.saved_selections.empty()) {
		out.Bytes("8BIM");
		out.Short(1045); // Unicode alpha names
		out.Short(0);
		auto names = out.Start();
		out.Unicode("Transparency", true);
		for (auto const& entry : doc.saved_selections) out.Unicode(entry.first, true);
		out.PatchLength(names, names + 4);
		out.Resource(1053, static_cast<uint32_t>(4 * (doc.saved_selections.size() + 1)));
		// Identifier zero distinguishes merged transparency from named masks.
		for (size_t i = 0; i <= doc.saved_selections.size(); ++i) out.Long(static_cast<uint32_t>(i));
	}
	int path_id = 2000;
	for (auto const& path : doc.paths) WritePath(out, doc, path, path_id++);
	out.PatchLength(resources, resources + 4);
}

void Encode(Writer& out, Document const& doc, ExportPlan& plan) {
	out.Bytes("8BPS");
	out.Short(1);
	out.Short(0);
	out.Long(0);
	out.Short(4 + static_cast<int>(doc.saved_selections.size()));
	out.Long(doc.height);
	out.Long(doc.width);
	out.Short(8);
	out.Short(3); // RGB
	out.Long(0); // No palette
	WriteResources(out, doc, plan.active);
	auto section = out.Start();
	auto info = out.Start();
	out.Short(-static_cast<int>(plan.records.size()));
	int id = 1;
	RectI canvas{0, 0, doc.width, doc.height};
	for (auto& record : plan.records) WriteRecord(out, record, id++, canvas);
	for (auto const& record : plan.records) {
		auto l = record.layer;
		Layer rendered;
		if (record.render_style) {
			// Render one layer at a time to keep peak memory bounded.
			rendered.width = doc.width;
			rendered.height = doc.height;
			rendered.rgba = doc.CompositeLayers({l, 1}, canvas, false, false, true);
			l = &rendered;
		}
		int planes = record.HasMask() ? 5 : 4;
		for (int i = 0; i < planes; ++i) {
			auto start = out.Position();
			if (record.Empty() && channels[i] != -2) out.Short(0);
			else WritePixels(out, *l, channels[i], nullptr, record.limited && (!l->has_mask || !l->mask_enabled));
			out.PatchLength(record.lengths[i], start);
		}
	}
	out.End(info);
	out.Long(0); // Global layer mask
	out.End(section);
	Layer merged;
	merged.width = doc.width;
	merged.height = doc.height;
	merged.rgba = doc.Composite(false, false);
	WritePixels(out, merged, 0, &doc.saved_selections);
}

// Every length-delimited block is read through a view of that block only.
// This also lets composite-only imports skip all layer pixel data by offset.
struct Reader {
	std::string_view data;
	size_t Left() const { return data.size(); }
	std::string_view Take(size_t n) {
		Check(n <= Left());
		auto bytes = data.substr(0, n);
		data.remove_prefix(n);
		return bytes;
	}
	uint8_t Byte() { return static_cast<uint8_t>(Take(1)[0]); }
	uint16_t Short() {
		unsigned high = Byte();
		return static_cast<uint16_t>((high << 8) | Byte());
	}
	uint32_t Long() {
		uint32_t high = Short();
		return (high << 16) | Short();
	}
	Reader Block(int align = 1) {
		auto size = Long();
		Reader block{Take(size)};
		if (size % align) Take(align - size % align);
		return block;
	}
	std::string_view Pascal(int align) {
		int size = Byte();
		auto s = Take(size);
		Take(align - 1 - (size % align));
		return s;
	}
	std::string Unicode() {
		auto count = Long();
		Check(count <= 32767, too_large);
		std::u16string text(count, 0);
		for (auto& c : text) c = Short();
		while (!text.empty() && !text.back()) text.pop_back();
		return boost::locale::conv::utf_to_utf<char>(text);
	}
	RGBA Color() {
		Check(Short() == 0, unsupported);
		auto component = [&]() { return static_cast<uint8_t>((Short() + 128) / 257); };
		RGBA color{component(), component(), component(), 255};
		Short();
		return color;
	}
	std::string_view Key() {
		auto size = Long();
		return Take(size ? size : 4);
	}
	std::pair<std::string_view, int> Descriptor() {
		Unicode();
		auto id = Key();
		auto n = Long();
		Check(n <= 64, unsupported);
		return {id, static_cast<int>(n)};
	}
	int Fields(std::string_view class_id) {
		auto [id, count] = Descriptor();
		Check(id == class_id, unsupported);
		return count;
	}
	double Real(std::string_view type, std::string_view unit = {}) {
		if (type == "UntF") {
			Check(!unit.empty() && Take(4) == unit, unsupported);
			type = "doub";
		}
		double value;
		if (type == "long") value = static_cast<int32_t>(Long());
		else {
			Check(type == "doub", unsupported);
			uint64_t bits = static_cast<uint64_t>(Long()) << 32;
			value = std::bit_cast<double>(bits | Long());
		}
		Check(std::isfinite(value), unsupported);
		return value;
	}
	int Number(std::string_view type, int low, int high) {
		double value = Real(type);
		Check(value >= low && value <= high, unsupported);
		return static_cast<int>(std::lround(value));
	}
	int Scaled(std::string_view type, std::string_view unit, double factor, int low, int high) {
		double value = std::round(Real(type, unit) * factor);
		Check(value >= low && value <= high, unsupported);
		return static_cast<int>(value);
	}
	std::string_view Enum(std::string_view type, std::string_view class_id) {
		Check(type == "enum" && Key() == class_id, unsupported);
		return Key();
	}
	RectI Bounds() {
		int y = static_cast<int32_t>(Long());
		int x = static_cast<int32_t>(Long());
		int64_t h = static_cast<int64_t>(static_cast<int32_t>(Long())) - y;
		int64_t w = static_cast<int64_t>(static_cast<int32_t>(Long())) - x;
		Check(ValidBounds(x, y, w, h), bad_layer);
		return {x, y, static_cast<int>(w), static_cast<int>(h)};
	}
};

void UnpackRow(Reader packed, std::span<uint8_t> row) {
	while (packed.Left()) {
		int code = packed.Byte();
		if (code == 128) continue;
		size_t count = code < 128 ? code + 1 : 257 - code;
		Check(count <= row.size());
		if (code < 128) {
			auto bytes = packed.Take(count);
			std::copy(bytes.begin(), bytes.end(), row.begin());
		}
		else std::fill_n(row.begin(), count, packed.Byte());
		row = row.subspan(count);
	}
	Check(row.empty());
}

// Decode by row so raw and PackBits inputs need no plane-sized temporary.
// ZIP prediction works on samples, not individual bytes in 16-bit files.
template<class PutRow>
void ReadPixels(Reader data, int width, int height, int planes, int depth, PutRow put_row) {
	int compression = data.Short();
	Check(compression <= 3, unsupported);
	int row_size = width * (depth / 8);
	size_t rows = static_cast<size_t>(height) * planes;
	Check(rows <= 2ull * max_layer_bytes / row_size, too_large);
	Reader lengths;
	std::vector<uint8_t> unpacked;
	if (compression == 1) lengths.data = data.Take(rows * 2);
	else if (compression >= 2) {
		unpacked.resize(rows * row_size);
		uLongf size = static_cast<uLongf>(unpacked.size());
		auto compressed = data.data;
		int result = uncompress(unpacked.data(), &size, reinterpret_cast<Bytef const *>(compressed.data()),
			static_cast<uLong>(compressed.size()));
		Check(result == Z_OK && size == unpacked.size());
		data.data = {reinterpret_cast<char const *>(unpacked.data()), unpacked.size()};
	}
	std::vector<uint8_t> row(row_size);
	for (int c = 0; c < planes; ++c) {
		for (int y = 0; y < height; ++y) {
			if (compression == 1) UnpackRow({data.Take(lengths.Short())}, row);
			else {
				auto bytes = data.Take(row_size);
				std::copy(bytes.begin(), bytes.end(), row.begin());
			}
			if (depth == 16) {
				uint16_t previous = 0;
				for (int x = 0; x < width; ++x) {
					int sample = row[2 * x] * 256 + row[2 * x + 1];
					previous = static_cast<uint16_t>(sample + (compression == 3 ? previous : 0));
					row[x] = static_cast<uint8_t>((previous + 128) / 257);
				}
			}
			else if (compression == 3) {
				for (int x = 1; x < width; ++x) row[x] += row[x - 1];
			}
			put_row(c, y, row.data());
		}
	}
}

struct PsdInfo {
	int width = 0, height = 0, depth = 0, planes = 0;
	int dpi = 72, active = -1;
	bool grayscale = false;
	bool has_merged = true;
	bool transparency = false;
	bool saved_alpha = false;
	std::vector<std::string> alpha_names;
	Reader layers, merged;
};

void ReadPath(Reader data, Document& doc, std::string name, size_t& anchor_budget) {
	auto point = [&]() {
		float y = static_cast<int32_t>(data.Long()) * (doc.height / 16777216.f);
		float x = static_cast<int32_t>(data.Long()) * (doc.width / 16777216.f);
		return PointF{x, y};
	};
	while (data.Left() >= 26) {
		int selector = data.Short();
		if (selector != 0 && selector != 3) {
			data.Take(24); // Fill rule, clipboard or vendor-specific record
			continue;
		}
		int count = data.Short();
		data.Take(22);
		Check(static_cast<size_t>(count) <= anchor_budget && doc.paths.size() < 4096, too_large);
		anchor_budget -= count;
		auto& path = doc.paths.emplace_back();
		if (!name.empty()) path.name = name;
		path.closed = selector == 0;
		path.anchors.reserve(count);
		for (int i = 0; i < count; ++i) {
			int type = data.Short();
			Check(type == selector + 1 || type == selector + 2);
			auto& a = path.anchors.emplace_back();
			a.in_ctrl = point();
			a.pt = point();
			a.out_ctrl = point();
			a.has_in = a.in_ctrl.x != a.pt.x || a.in_ctrl.y != a.pt.y;
			a.has_out = a.out_ctrl.x != a.pt.x || a.out_ctrl.y != a.pt.y;
		}
	}
}

void ReadResources(Reader resources, PsdInfo& info, Document& doc, bool composite_only) {
	size_t anchor_budget = 1024 * 1024;
	while (resources.Left() >= 12) {
		auto signature = resources.Take(4);
		int id = resources.Short();
		auto name = resources.Pascal(2);
		auto data = resources.Block(2);
		if (signature != "8BIM") continue;
		if (id == 1005 && data.Left() >= 4)
			info.dpi = std::clamp(static_cast<int>((data.Long() + 32768ull) >> 16), 1, 1200);
		else if (id == 1006 && info.alpha_names.empty()) {
			while (data.Left() && info.alpha_names.size() < 56)
				info.alpha_names.push_back(boost::locale::conv::utf_to_utf<char>(std::string(data.Pascal(1))));
		}
		else if (id == 1024 && data.Left() >= 2) info.active = data.Short();
		else if (id == 1045) {
			info.alpha_names.clear();
			while (data.Left() >= 4 && info.alpha_names.size() < 56) info.alpha_names.push_back(data.Unicode());
		}
		else if (id == 1053 && data.Left() >= 4) info.saved_alpha = data.Long() != 0;
		else if (id == 1057 && data.Left() >= 5) {
			data.Long();
			info.has_merged = data.Byte() != 0;
		}
		else if (!composite_only && id == 1032 && data.Left() >= 16 && data.Long() == 1) {
			data.Take(8);
			auto count = data.Long();
			Check(count + doc.guides_x.size() + doc.guides_y.size() <= 131072, too_large);
			for (uint32_t i = 0; i < count; ++i) {
				int value = static_cast<int>(std::lround(static_cast<int32_t>(data.Long()) / 32.0));
				bool horizontal = data.Byte() != 0;
				if (value >= 0 && value <= (horizontal ? doc.height : doc.width))
					(horizontal ? doc.guides_y : doc.guides_x).push_back(value);
			}
		}
		else if (!composite_only && (id == 1025 || (id >= 2000 && id <= 2997)))
			ReadPath(data, doc, boost::locale::conv::utf_to_utf<char>(std::string(name)), anchor_budget);
	}
}

PsdInfo ReadHeader(Reader file, Document& doc, bool composite_only) {
	Check(file.Take(4) == "8BPS" && file.Short() == 1, "Only standard Photoshop PSD files are supported.");
	file.Take(6);
	PsdInfo info;
	info.planes = file.Short();
	info.height = static_cast<int>(file.Long());
	info.width = static_cast<int>(file.Long());
	info.depth = file.Short();
	int mode = file.Short();
	info.grayscale = mode == 1;
	Check(info.width > 0 && info.height > 0 && info.width <= max_canvas && info.height <= max_canvas, too_large);
	Check((info.depth == 8 || info.depth == 16) && (mode == 3 || info.grayscale),
		"Use an 8-bit or 16-bit RGB or grayscale Photoshop file.");
	Check(info.planes >= (info.grayscale ? 1 : 3) && info.planes <= 56);
	doc.width = info.width;
	doc.height = info.height;
	file.Block(); // Colour mode data
	ReadResources(file.Block(), info, doc, composite_only);
	auto section = file.Block();
	if (section.Left()) info.layers = section.Block();
	if (section.Left() >= 4) section.Block(); // Global mask
	while (section.Left() >= 12) {
		auto signature = section.Take(4);
		if (signature != "8BIM" && signature != "8B64") break;
		auto key = section.Take(4);
		auto data = section.Block(4);
		if (key == "Mtrn" || key == "Mt16") info.transparency = true;
		if (key == (info.depth == 16 ? "Lr16" : "Layr")) info.layers = data;
	}
	auto layers = info.layers;
	int count = layers.Left() ? static_cast<int16_t>(layers.Short()) : 0;
	int extra = info.planes - (info.grayscale ? 1 : 3);
	bool unnamed = extra > static_cast<int>(info.alpha_names.size());
	bool named = !info.alpha_names.empty() && info.alpha_names.front() == "Transparency";
	info.transparency |= count < 0 || (!info.saved_alpha && (named || (count == 0 && unnamed)));
	info.merged = file;
	return info;
}

// Photoshop stores named selections after the merged colour and opacity
// channels. A layered import only needs the preview data for these masks.
void ReadMerged(PsdInfo const& info, Document& doc, bool composite_only) {
	bool preview = doc.layers.empty();
	int colors = info.grayscale ? 1 : 3;
	bool alpha = info.planes > colors && info.transparency;
	int first_mask = colors + static_cast<int>(alpha);
	int masks = composite_only ? 0 : info.planes - first_mask;
	if (!preview && !masks) return;
	Check(info.has_merged && info.merged.Left() >= 2, unsupported);
	Check(static_cast<size_t>(masks) * info.width * info.height <= max_layer_bytes, too_large);
	std::vector<uint8_t> rgba;
	if (preview) rgba.assign(static_cast<size_t>(info.width) * info.height * 4, 255);
	std::shared_ptr<SelectionMask> selection;
	int name_offset = std::max(0, static_cast<int>(info.alpha_names.size()) - masks);
	ReadPixels(info.merged, info.width, info.height, info.planes, info.depth,
		[&](int c, int y, uint8_t const *row) {
			size_t base = static_cast<size_t>(y) * info.width;
			if (c >= first_mask) {
				if (!masks) return;
				if (y == 0) {
					selection = std::make_shared<SelectionMask>();
					selection->Reset(info.width, info.height);
				}
				std::copy_n(row, info.width, selection->alpha.data() + base);
				if (y + 1 == info.height) {
					selection->UpdateActiveFlag();
					size_t index = name_offset + c - first_mask;
					std::string name;
					if (index < info.alpha_names.size()) name = info.alpha_names[index];
					int suffix = c - first_mask + 1;
					while (name.empty() || doc.saved_selections.contains(name)) name = "Alpha " + std::to_string(suffix++);
					doc.saved_selections.emplace(std::move(name), std::move(selection));
				}
				return;
			}
			if (!preview) return;
			auto out = rgba.data() + base * 4;
			for (int x = 0; x < info.width; ++x, out += 4) {
				if (c == colors) out[3] = row[x];
				else if (info.grayscale) out[0] = out[1] = out[2] = row[x];
				else out[c] = row[x];
			}
		});
	if (!preview) return;
	if (alpha) {
		for (size_t i = 0; i < rgba.size(); i += 4) {
			int a = rgba[i + 3];
			if (a == 0 || a == 255) continue;
			for (int c = 0; c < 3; ++c) {
				int faded = 255 - rgba[i + c];
				rgba[i + c] = static_cast<uint8_t>(std::max(0, 255 - (faded * 255 + a / 2) / a));
			}
		}
	}
	auto& layer = doc.layers.emplace_back();
	layer.rgba = std::move(rgba);
}

struct Channel {
	int id;
	uint32_t length;
};

struct InputRecord {
	Layer layer;
	std::vector<Channel> channels;
	RectI mask;
	uint8_t mask_default = 255;
	bool divider = false;
	bool raster = false;
	bool rendered_mask = false;
	bool gradient_pixels = false;
};

void ReadLevels(Reader data, LayerAdjustment& adjustment) {
	Check(data.Short() == 2, unsupported);
	adjustment.kind = AdjustmentKind::Levels;
	adjustment.values = {0, 100, 255, 0, 255, 0};
	bool changed = false;
	for (int c = 0; c < 4; ++c) {
		int input = data.Short(), white = data.Short();
		int low = data.Short(), high = data.Short(), gamma = data.Short();
		if (input == 0 && white == 255 && low == 0 && high == 255 && gamma == 100) continue;
		Check(!changed && input < white && white <= 255 && low <= 255 && high <= 255 &&
			gamma >= 10 && gamma <= 999, unsupported);
		adjustment.values = {input, gamma, white, low, high, c};
		changed = true;
	}
}

// The editor can represent a single curve with five fixed input positions.
// Other curves need the Photoshop-rendered preview to preserve their shape.
void ReadCurves(Reader data, LayerAdjustment& adjustment) {
	Check(data.Byte() == 0 && data.Short() == 1, unsupported);
	auto mask = data.Long();
	Check(mask && mask <= 8 && (mask & (mask - 1)) == 0 && data.Short() == 5, unsupported);
	adjustment.kind = AdjustmentKind::Curves;
	adjustment.values[5] = std::countr_zero(mask);
	for (int i = 0; i < 5; ++i) {
		int output = data.Short();
		Check(output <= 255 && data.Short() == LayerAdjustment::curve_inputs[i], unsupported);
		adjustment.values[i] = output;
	}
}

RGBA ReadDescriptorColor(Reader& data, bool preset = false) {
	// GRD collections can mix colour spaces, even within one ramp. PSD
	// imports retain the rendered layer fallback for non-RGB descriptors.
	static constexpr std::string_view rgb[] = {"Rd  ", "Grn ", "Bl  "};
	static constexpr std::string_view hsb[] = {"H   ", "Strt", "Brgh"};
	static constexpr std::string_view cmyk[] = {"Cyn ", "Mgnt", "Ylw ", "Blck"};
	static constexpr std::string_view gray[] = {"Gry "};
	auto [id, fields] = data.Descriptor();
	std::span<std::string_view const> keys;
	if (id == "RGBC") keys = rgb;
	else if (preset && id == "HSBC") keys = hsb;
	else if (preset && id == "CMYC") keys = cmyk;
	else if (preset && id == "Grsc") keys = gray;
	Check(!keys.empty() && keys.size() == static_cast<size_t>(fields), unsupported);
	double values[] = {-1, -1, -1, -1};
	for (int i = 0; i < fields; ++i) {
		auto key = data.Key();
		auto it = std::find(keys.begin(), keys.end(), key);
		Check(it != keys.end() && values[it - keys.begin()] < 0, unsupported);
		bool angle = key == "H   ";
		double value = data.Real(data.Take(4), angle ? "#Ang" : "");
		double scale = id == "RGBC" ? 255 : angle ? 360 : 100;
		Check(value >= 0 && value <= scale, unsupported);
		values[it - keys.begin()] = value / scale;
	}
	auto byte = [](double v) { return static_cast<uint8_t>(std::lround(v * 255)); };
	auto [x, y, z, k] = values;
	if (id == "Grsc") return {byte(1 - x), byte(1 - x), byte(1 - x)};
	if (id == "CMYC") return {byte((1 - x) * (1 - k)), byte((1 - y) * (1 - k)), byte((1 - z) * (1 - k))};
	if (id == "HSBC") {
		float r, g, b;
		HsvToRgb(static_cast<float>(x), static_cast<float>(y), static_cast<float>(z), r, g, b);
		return {byte(r), byte(g), byte(b)};
	}
	return {byte(x), byte(y), byte(z)};
}

void ReadGradientStops(Reader& data, std::vector<GradientStop>& stops, bool opacity,
	std::array<RGBA, 2> const *sources) {
	auto count = data.Long();
	Check(stops.empty() && count >= (sources ? 1u : 2u) && count <= MaxGradientStops, unsupported);
	stops.reserve(count);
	for (uint32_t i = 0; i < count; ++i) {
		Check(data.Take(4) == "Objc", unsupported);
		int fields = data.Fields(opacity ? "TrnS" : "Clrt");
		auto& stop = stops.emplace_back();
		bool has_color = false, has_position = false;
		std::string_view source = "UsrS";
		for (int field = 0; field < fields; ++field) {
			auto key = data.Key();
			auto type = data.Take(4);
			if (key == "Lctn") {
				stop.position = data.Number(type, 0, 4096);
				has_position = true;
			}
			else if (key == "Mdpn") stop.midpoint = data.Number(type, 1, 99);
			else if (opacity && key == "Opct") {
				stop.color.a = static_cast<uint8_t>(data.Scaled(type, "#Prc", 255.0 / 100, 0, 255));
				has_color = true;
			}
			else if (!opacity && key == "Clr " && type == "Objc") {
				stop.color = ReadDescriptorColor(data, sources != nullptr);
				has_color = true;
			}
			else if (!opacity && key == "Type") {
				source = data.Enum(type, "Clry");
				Check(source == "UsrS" || source == "FrgC" || source == "BckC", unsupported);
			}
			else throw std::runtime_error(unsupported);
		}
		if (sources && source != "UsrS") {
			stop.color = (*sources)[source == "BckC" ? 1 : 0];
			stop.color.a = 255;
			has_color = true;
		}
		Check(has_color && has_position, unsupported);
	}
	// A single opacity stop in a Photoshop preset means constant opacity.
	if (stops.size() == 1) {
		auto color = stops.front().color;
		stops = {{0, 50, color}, {4096, 50, color}};
	}
	Check(ValidGradientStops(stops), unsupported);
}

// GRD and PSD share the inner gradient descriptor. Only GRD can skip an
// unrepresentable noise entry and still use the other presets in its list.
bool ReadGradientDefinition(Reader& data, LayerAdjustment& a, std::string *name = nullptr,
	std::array<RGBA, 2> const *sources = nullptr) {
	int fields = data.Fields("Grdn");
	bool noise = false;
	for (int i = 0; i < fields; ++i) {
		auto key = data.Key();
		auto type = data.Take(4);
		if (key == "Nm  " && type == "TEXT") {
			auto text = data.Unicode();
			if (name) *name = std::move(text);
		}
		else if (key == "GrdF") {
			auto form = data.Enum(type, "GrdF");
			noise = sources && form == "ClNs";
			Check(noise || form == "CstS", unsupported);
		}
		else if (key == "Intr") a.values[10] = 100 - data.Scaled(type, {}, 100.0 / 4096, 0, 100);
		else if (key == "Clrs" && type == "VlLs") ReadGradientStops(data, a.gradient_colors, false, sources);
		else if (key == "Trns" && type == "VlLs") ReadGradientStops(data, a.gradient_opacity, true, sources);
		else if (noise && (key == "ShTr" || key == "VctC") && type == "bool") data.Byte();
		else if (noise && key == "ClrS") data.Enum(type, "ClrS");
		else if (noise && (key == "RndS" || key == "Smth") && type == "long") data.Long();
		else if (noise && (key == "Mnm " || key == "Mxm ") && type == "VlLs") {
			Check(data.Long() == 4);
			for (int c = 0; c < 4; ++c) data.Number(data.Take(4), 0, 100);
		}
		else throw std::runtime_error(unsupported);
	}
	if (noise) return false;
	Check(!a.gradient_colors.empty(), unsupported);
	a.color = a.gradient_colors.front().color;
	a.color2 = a.gradient_colors.back().color;
	if (!a.gradient_opacity.empty()) {
		a.color.a = a.gradient_opacity.front().color.a;
		a.color2.a = a.gradient_opacity.back().color.a;
	}
	return true;
}

int GradientIndex(std::span<std::string_view const> keys, std::string_view key) {
	auto item = std::find(keys.begin(), keys.end(), key);
	Check(item != keys.end(), unsupported);
	return static_cast<int>(item - keys.begin());
}

LayerAdjustment ReadGradientFill(Reader data) {
	Check(data.Long() == 16, unsupported);
	LayerAdjustment a;
	a.kind = AdjustmentKind::Gradient;
	auto& v = a.values;
	// Photoshop omits the zero-degree angle, 100% scale, zero offset and
	// default alignment. Preserve new geometry even for those defaults.
	v[2] = 100;
	v[11] = 1;
	int fields = data.Fields("null");
	for (int i = 0; i < fields; ++i) {
		auto key = data.Key();
		auto type = data.Take(4);
		if (key == "Type") v[0] = GradientIndex(gradient_styles, data.Enum(type, "GrdT"));
		else if (key == "gradientsInterpolationMethod")
			v[7] = GradientIndex(gradient_methods, data.Enum(type, "gradientInterpolationMethodType"));
		else if (key == "Dthr" && type == "bool") v[8] = data.Byte() != 0;
		else if (key == "Rvrs" && type == "bool") v[3] = data.Byte() != 0;
		else if (key == "Algn" && type == "bool") v[9] = !data.Byte();
		else if (key == "Angl") {
			int angle = data.Scaled(type, "#Ang", 100, -36000, 36000);
			v[1] = angle / 100;
			v[4] = angle % 100;
		}
		else if (key == "Scl ") {
			int scale = data.Scaled(type, "#Prc", 10000, 1, MaxGradientScale * 10000);
			v[2] = scale / 10000;
			v[11] = 1 + scale % 10000;
		}
		else if (key == "Ofst" && type == "Objc") {
			int count = data.Fields("Pnt ");
			for (int axis = 0; axis < count; ++axis) {
				auto name = data.Key();
				Check(name == "Hrzn" || name == "Vrtc", unsupported);
				v[name == "Hrzn" ? 5 : 6] = data.Scaled(data.Take(4), "#Prc", 100, -1000000, 1000000);
			}
		}
		else if (key == "noisePreSeed" && type == "long") data.Long();
		else if (key == "gradientAspectRatio") Check(data.Real(type) == 1.0, unsupported);
		else if (key == "Grad" && type == "Objc") ReadGradientDefinition(data, a);
		else throw std::runtime_error(unsupported);
	}
	Check(!a.gradient_colors.empty(), unsupported);
	return a;
}

void ReadDescriptor(Reader data, std::string_view tag, LayerAdjustment& adjustment) {
	Check(data.Long() == 16, unsupported);
	int count = data.Fields("null");
	if (tag == "SoCo") {
		Check(count == 1 && data.Key() == "Clr " && data.Take(4) == "Objc", unsupported);
		adjustment.kind = AdjustmentKind::SolidColor;
		adjustment.color = ReadDescriptorColor(data);
		return;
	}
	auto& v = adjustment.values;
	if (tag == "vibA") adjustment.kind = AdjustmentKind::Vibrance;
	else if (tag == "blwh") {
		adjustment.kind = AdjustmentKind::BlackWhite;
		v = {40, 60, 40, 60, 20, 80};
	}
	for (int i = 0; i < count; ++i) {
		auto key = data.Key();
		auto type = data.Take(4);
		if (tag == "vibA" && (key == "vibrance" || key == "Strt"))
			v[key == "Strt" ? 1 : 0] = data.Number(type, -100, 100);
		else if (tag == "CgEd" && (key == "Brgh" || key == "Cntr")) {
			adjustment.kind = AdjustmentKind::BrightnessContrast;
			v[key == "Brgh" ? 0 : 1] = data.Number(type, -100, 100);
		}
		else if (key == "tintColor" && type == "Objc") ReadDescriptorColor(data);
		else if (type == "bool") {
			bool enabled = data.Byte() != 0;
			Check(!enabled || (key != "useTint" && key != "Lab "), unsupported);
		}
		else if (type == "TEXT") data.Unicode();
		else {
			auto it = std::find(std::begin(color_keys), std::end(color_keys), key);
			if (tag == "blwh" && it != std::end(color_keys)) v[it - color_keys] = data.Number(type, -200, 300);
			else if (type == "long") data.Long(); // Version and preset metadata
			else throw std::runtime_error(unsupported);
		}
	}
}

void ReadGradientMap(Reader data, LayerAdjustment& adjustment) {
	Check(data.Short() == 1, unsupported);
	adjustment.kind = AdjustmentKind::GradientMap;
	adjustment.values[0] = data.Byte() != 0;
	Check(!data.Byte(), unsupported);
	data.Unicode();
	Check(data.Short() == 2, unsupported);
	for (uint32_t position : {0u, 4096u}) {
		Check(data.Long() == position && data.Long() == 50, unsupported);
		(position ? adjustment.color2 : adjustment.color) = data.Color();
		data.Short();
	}
	Check(data.Short() == 2, unsupported);
	for (uint32_t position : {0u, 4096u})
		Check(data.Long() == position && data.Long() == 50 && data.Short() == 255, unsupported);
	Check(data.Short() == 2 && data.Short() == 4096 && data.Short() == 32 && data.Short() == 0, unsupported);
}

void ReadSelectiveColor(Reader data, LayerAdjustment& adjustment) {
	Check(data.Short() == 1, unsupported);
	adjustment.kind = AdjustmentKind::SelectiveColor;
	auto& v = adjustment.values;
	v[5] = data.Short() != 0;
	data.Take(8);
	bool changed = false;
	for (int c = 0; c < 9; ++c) {
		for (int i = 1; i <= 4; ++i) {
			int value = static_cast<int16_t>(data.Short());
			if (!value) continue;
			Check(std::abs(value) <= 100 && (!changed || c == v[0]), unsupported);
			v[0] = c;
			v[i] = value;
			changed = true;
		}
	}
}

void ReadTags(Reader extra, InputRecord& record) {
	auto& layer = record.layer;
	auto& adjustment = layer.adjustment;
	auto& v = adjustment.values;
	constexpr std::string_view needs_composite[] = {
		"lrFX", "lfx2", "lmfx", "lfxs", "vsms", "hue ", "clrL",
		"PtFl", "artb", "artd", "abdd", "FXid", "FEid", "FELS"
	};
	while (extra.Left() >= 12) {
		auto signature = extra.Take(4);
		Check(signature == "8BIM" || signature == "8B64", unsupported);
		auto key = extra.Take(4);
		auto data = extra.Block(2);
		if (key == "luni") layer.name = data.Unicode();
		else if (key == "lsct" || key == "lsdk") {
			auto kind = data.Long();
			Check(kind <= 3, unsupported);
			layer.is_group = kind == 1 || kind == 2;
			layer.group_expanded = kind == 1;
			record.divider = kind == 3;
			if (layer.is_group && data.Left() >= 8)
				Check(data.Take(8) == "8BIMpass", unsupported);
		}
		else if (key == "lspf") {
			auto flags = data.Long();
			layer.lock_transparent |= (flags & 1) != 0;
			layer.lock_pixels = (flags & 2) != 0;
			layer.lock_position = (flags & 4) != 0;
			layer.lock_all = (flags & 0x80000000u) != 0;
		}
		else if (key == "iOpa") layer.fill_opacity = (data.Byte() * 100 + 127) / 255;
		else if (key == "vmsk") {
			// Photoshop also stores an 8/16-bit mask rendered from the path.
			// Prefer that channel to flattening the entire document.
			Check(record.rendered_mask && data.Long() == 3 && data.Long() == 0, unsupported);
		}
		else if (key == "vibA" || key == "blwh" || key == "SoCo" || key == "CgEd")
			ReadDescriptor(data, key, adjustment);
		else if (key == "GdFl") {
			try { adjustment = ReadGradientFill(data); }
			catch (std::runtime_error const&) {
				// Noise gradients and other unsupported forms can still have
				// complete pixel channels. Keep the surrounding layers editable.
				record.gradient_pixels = true;
			}
		}
		else if (key == "grdm") ReadGradientMap(data, adjustment);
		else if (key == "selc") ReadSelectiveColor(data, adjustment);
		else if (key == "curv") ReadCurves(data, adjustment);
		else if (key == "brit" && !layer.IsAdjustment()) {
			adjustment.kind = AdjustmentKind::BrightnessContrast;
			v[0] = static_cast<int16_t>(data.Short());
			v[1] = static_cast<int16_t>(data.Short());
			// Modern Photoshop writes a zeroed legacy block and stores the
			// actual sliders in an accompanying CgEd descriptor.
			int mean = data.Short();
			Check(std::abs(v[0]) <= 100 && std::abs(v[1]) <= 100 && (mean == 127 || mean == 0) && !data.Byte(), unsupported);
		}
		else if (key == "phfl") {
			Check(data.Short() == 2, unsupported);
			adjustment.kind = AdjustmentKind::PhotoFilter;
			adjustment.color = data.Color();
			auto density = data.Long();
			Check(density <= 10000, unsupported);
			v[0] = (density + 50) / 100;
			v[1] = data.Byte() != 0;
		}
		else if (key == "mixr") {
			Check(data.Short() == 1, unsupported);
			adjustment.kind = AdjustmentKind::ChannelMixer;
			bool mono = data.Short() != 0;
			for (int c = 0; c < (mono ? 1 : 3); ++c) {
				for (int i = 0; i < 4; ++i) {
					if (i == 3) data.Short(); // CMYK black input
					int value = static_cast<int16_t>(data.Short());
					Check(std::abs(value) <= 200, unsupported);
					v[c * 4 + i] = value;
					if (mono) v[4 + i] = v[8 + i] = value;
				}
			}
		}
		else if (key == "nvrt") layer.adjustment.kind = AdjustmentKind::Invert;
		else if (key == "post" || key == "thrs") {
			bool posterize = key == "post";
			int value = data.Short();
			Check(value >= (posterize ? 2 : 0) && value <= (posterize ? 256 : 255), unsupported);
			layer.adjustment.kind = posterize ? AdjustmentKind::Posterize : AdjustmentKind::Threshold;
			layer.adjustment.values[0] = value;
		}
		else if (key == "levl") ReadLevels(data, layer.adjustment);
		else if (key == "blnc") {
			layer.adjustment.kind = AdjustmentKind::ColorBalance;
			for (int i = 0; i < 9; ++i) {
				int value = static_cast<int16_t>(data.Short());
				Check(value >= -100 && value <= 100, unsupported);
				layer.adjustment.values[i] = value;
			}
			layer.adjustment.values[9] = data.Byte() != 0;
		}
		else if (key == "expA") {
			Check(data.Short() == 1, unsupported);
			layer.adjustment.kind = AdjustmentKind::Exposure;
			float exposure = std::bit_cast<float>(data.Long());
			float offset = std::bit_cast<float>(data.Long());
			float gamma = std::bit_cast<float>(data.Long());
			Check(std::abs(exposure) <= 20 && std::abs(offset) <= .5f && gamma >= .01f && gamma <= 9.99f, unsupported);
			layer.adjustment.values = {static_cast<int>(std::lround(exposure * 100)),
				static_cast<int>(std::lround(offset * 1000)), static_cast<int>(std::lround(gamma * 100))};
		}
		else if (key == "hue2") {
			Check(data.Short() == 2, unsupported);
			layer.adjustment.kind = AdjustmentKind::HueSaturation;
			auto& values = layer.adjustment.values;
			values[3] = data.Byte() != 0;
			data.Byte();
			if (!values[3]) data.Take(6);
			for (int i = 0; i < 3; ++i) values[i] = static_cast<int16_t>(data.Short());
			if (values[3]) {
				values[1] = values[1] * 2 - 100;
				data.Take(6);
			}
			Check(std::abs(values[0]) <= 180 && std::abs(values[1]) <= 100 && std::abs(values[2]) <= 100, unsupported);
			for (int sector = 0; sector < 6; ++sector) {
				data.Take(8);
				Check(data.Long() == 0 && data.Short() == 0, unsupported);
			}
		}
		else if (key == "TySh" || key == "tySh" || key == "SoLd" || key == "SoLE" || key == "PlLd")
			record.raster = true;
		else if (std::find(std::begin(needs_composite), std::end(needs_composite), key) != std::end(needs_composite))
			throw std::runtime_error(unsupported);
	}
}

void ReadRecord(Reader& input, InputRecord& record) {
	auto& layer = record.layer;
	auto bounds = input.Bounds();
	layer.x = bounds.x;
	layer.y = bounds.y;
	layer.width = bounds.w;
	layer.height = bounds.h;
	int count = input.Short();
	Check(count <= 56, bad_layer);
	for (int i = 0; i < count; ++i) {
		int id = static_cast<int16_t>(input.Short());
		Check(id >= -2 && id <= 2, unsupported);
		for (auto const& previous : record.channels) Check(previous.id != id, bad_layer);
		record.channels.push_back({id, input.Long()});
	}
	Check(input.Take(4) == "8BIM");
	auto mode = input.Take(4);
	if (mode != "pass") {
		auto it = std::find(std::begin(blend_keys), std::end(blend_keys), mode);
		Check(it != std::end(blend_keys), unsupported);
		layer.blend_mode = static_cast<BlendMode>(it - std::begin(blend_keys));
	}
	layer.opacity = (input.Byte() * 100 + 127) / 255;
	layer.clipped = input.Byte() != 0;
	auto flags = input.Byte();
	layer.visible = !(flags & 2);
	layer.lock_transparent = (flags & 1) != 0;
	input.Byte(); // Padding
	auto extra = input.Block();
	auto mask = extra.Block();
	if (mask.Left()) {
		record.mask = mask.Bounds();
		record.mask_default = mask.Byte();
		auto options = mask.Byte();
		Check(!(options & 4), unsupported); // Legacy inverted mask
		record.rendered_mask = (options & 8) != 0;
		if (options & 16) {
			// Some versions include these parameters even at default values.
			auto parameters = mask.Byte();
			for (int shift : {0, 2}) {
				if (parameters & (1 << shift)) Check(mask.Byte() == 255, unsupported);
				if (parameters & (2 << shift)) Check(mask.Long() == 0 && mask.Long() == 0, unsupported);
			}
		}
		layer.has_mask = true;
		layer.mask_enabled = !(options & 2);
		if (options & 1) {
			record.mask.x += layer.x;
			record.mask.y += layer.y;
		}
	}
	auto ranges = extra.Block();
	while (ranges.Left() >= 4) Check(ranges.Long() == 0x0000ffff, unsupported);
	layer.name = boost::locale::conv::utf_to_utf<char>(std::string(extra.Pascal(4)));
	ReadTags(extra, record);
	if (layer.is_group)
		Check(!layer.has_mask && !layer.clipped && layer.opacity == 100 && layer.blend_mode == BlendMode::Normal, unsupported);
	else if (!record.divider && !layer.IsParametric())
		Check(mode != "pass" && ((flags & 24) != 24 || record.raster || record.gradient_pixels), unsupported);
}

void ReadChannels(Reader& input, InputRecord& record, PsdInfo const& info, size_t& budget) {
	auto& layer = record.layer;
	bool folder = layer.is_group || record.divider;
	bool empty = !layer.width || !layer.height;
	bool pixels = !folder && !empty && !layer.IsParametric();
	if (folder) {
		layer.x = layer.y = layer.width = layer.height = 0;
	}
	else {
		if (!pixels) {
			Check(!record.raster && !record.gradient_pixels, unsupported);
			if (!GradientCoversCanvas(layer, info.width, info.height)) {
				layer.x = layer.y = 0;
				layer.width = info.width;
				layer.height = info.height;
			}
		}
		size_t area = static_cast<size_t>(layer.width) * layer.height;
		size_t bytes = area * (layer.has_mask ? 5 : 4);
		Check(bytes <= budget, too_large);
		budget -= bytes;
		layer.rgba.assign(4 * area, pixels ? 255 : 0);
		if (layer.has_mask) layer.mask.assign(area, record.mask_default);
	}
	int colors = 0;
	bool got_mask = false;
	for (auto const& channel : record.channels) {
		Reader data{input.Take(channel.length)};
		if (folder) continue;
		if (channel.id == -2) {
			auto mask = record.mask;
			Check(layer.has_mask, bad_layer);
			got_mask = true;
			if (mask.Empty()) continue;
			int start = std::max(mask.x, layer.x);
			int end = std::min(mask.Right(), layer.x + layer.width);
			ReadPixels(data, mask.w, mask.h, 1, info.depth, [&](int, int y, uint8_t const *row) {
				int dest_y = y + mask.y - layer.y;
				if (dest_y < 0 || dest_y >= layer.height || start >= end) return;
				size_t offset = static_cast<size_t>(dest_y) * layer.width + (start - layer.x);
				std::copy_n(row + (start - mask.x), end - start, layer.mask.data() + offset);
			});
		}
		else if (pixels) {
			int c = channel.id < 0 ? 3 : channel.id;
			if (c != 3) colors |= 1 << c;
			ReadPixels(data, layer.width, layer.height, 1, info.depth, [&](int, int y, uint8_t const *row) {
				auto out = layer.rgba.data() + static_cast<size_t>(y) * layer.width * 4;
				for (int x = 0; x < layer.width; ++x, out += 4) {
					if (info.grayscale && c == 0) out[0] = out[1] = out[2] = row[x];
					else out[c] = row[x];
				}
			});
		}
	}
	Check(!pixels || colors == (info.grayscale ? 1 : 7), bad_layer);
	Check(!layer.has_mask || got_mask || record.mask.Empty(), bad_layer);
}

void ReadLayers(Document& doc, PsdInfo const& info, std::string& message) {
	auto input = info.layers;
	int count = std::abs(static_cast<int>(static_cast<int16_t>(input.Short())));
	Check(count > 0 && count <= max_records, bad_layer);
	std::vector<InputRecord> records(count);
	for (auto& record : records) ReadRecord(input, record);
	std::vector<int> groups;
	for (int i = count - 1; i >= 0; --i) {
		auto& record = records[i];
		if (record.divider) {
			Check(!groups.empty(), bad_layer);
			groups.pop_back();
			continue;
		}
		auto& layer = record.layer;
		layer.id = i + 1;
		if (!groups.empty()) layer.parent_group_id = groups.back();
		if (layer.is_group) groups.push_back(layer.id);
	}
	Check(groups.empty(), bad_layer);
	size_t budget = max_layer_bytes;
	doc.next_layer_id = count + 1;
	doc.active_layer = -1;
	for (int i = 0; i < count; ++i) {
		auto& record = records[i];
		ReadChannels(input, record, info, budget);
		if (record.divider) continue;
		if (record.layer.IsFill()) doc.UpdateFillLayer(record.layer);
		if (record.raster || record.rendered_mask)
			message = "Photoshop text, smart objects or vector masks were imported as pixels.";
		if (record.gradient_pixels) message = "Some Photoshop gradient fills were imported as pixel layers.";
		if (i == info.active) doc.active_layer = static_cast<int>(doc.layers.size());
		if (record.layer.clipped) {
			Check(!doc.layers.empty() && CanClipTo(record.layer, doc.layers.back()), unsupported);
		}
		doc.layers.push_back(std::move(record.layer));
	}
	Check(!doc.layers.empty(), bad_layer);
	if (doc.active_layer < 0) doc.active_layer = static_cast<int>(doc.layers.size()) - 1;
}

constexpr size_t max_gradient_groups = 16;

bool ValidGrdLabel(std::string const& name) {
	return !name.empty() && name.size() <= 512 && name.find_first_of("\r\n\0", 0, 3) == std::string::npos;
}

void NormalizeGrdLabel(std::string& name) {
	// Photoshop embeds a localization key before the display name in its
	// bundled libraries. Ordinary preset names may contain '=' as well.
	if (name.starts_with("$$$/Presets/")) {
		auto pos = name.find('=');
		if (pos != std::string::npos) name.erase(0, pos + 1);
	}
	Check(ValidGrdLabel(name));
}

void ReadGrdGroups(Reader data, std::vector<GradientPreset>& presets) {
	Check(data.Long() == 16 && data.Fields("null") == 1);
	Check(data.Key() == "hierarchy" && data.Take(4) == "VlLs");
	auto count = data.Long();
	Check(count <= MaxGradientPresets * (2 * max_gradient_groups + 1));
	std::vector<std::string> groups;
	size_t index = 0;
	for (uint32_t i = 0; i < count; ++i) {
		Check(data.Take(4) == "Objc");
		auto [id, fields] = data.Descriptor();
		std::string name;
		for (int j = 0; j < fields; ++j) {
			auto key = data.Key();
			Check(data.Take(4) == "TEXT");
			auto text = data.Unicode();
			if (key == "Nm  ") name = std::move(text);
		}
		if (id == "Grup") {
			Check(groups.size() < max_gradient_groups);
			NormalizeGrdLabel(name);
			groups.push_back(std::move(name));
		}
		else if (id == "groupEnd") {
			Check(!groups.empty());
			groups.pop_back();
		}
		else {
			Check(id == "preset" && index < presets.size());
			presets[index++].groups = groups;
		}
	}
	Check(index == presets.size() && groups.empty() && !data.Left());
}

void WriteGrdGroups(Writer& out, std::span<GradientPreset const> presets) {
	if (std::all_of(presets.begin(), presets.end(), [](auto const& p) { return p.groups.empty(); })) return;
	out.Bytes("8BIMphry");
	auto block = out.Start();
	out.Long(16);
	out.Descriptor("null", 1);
	out.Key("hierarchy");
	out.Bytes("VlLs");
	auto count_pos = out.Start();
	uint32_t count = 0;
	std::vector<std::string> groups;
	auto close = [&] {
		out.Bytes("Objc");
		out.Descriptor("groupEnd", 0);
		groups.pop_back();
		++count;
	};
	for (auto const& item : presets) {
		Check(item.groups.size() <= max_gradient_groups);
		size_t common = 0;
		while (common < groups.size() && common < item.groups.size() && groups[common] == item.groups[common]) ++common;
		while (groups.size() > common) close();
		while (groups.size() < item.groups.size()) {
			auto const& name = item.groups[groups.size()];
			Check(ValidGrdLabel(name));
			out.Bytes("Objc");
			out.Descriptor("Grup", 1);
			out.Key("Nm  ");
			out.Bytes("TEXT");
			out.Unicode(name, true);
			groups.push_back(name);
			++count;
		}
		out.Bytes("Objc");
		out.Descriptor("preset", 0);
		++count;
		Check(out.Position() <= MaxGradientFileBytes);
	}
	while (!groups.empty()) close();
	auto end = out.Position();
	out.Seek(count_pos);
	out.Long(count);
	out.Seek(end);
	out.PatchLength(block, block + 4);
}

} // namespace

std::optional<GradientLibrary> ReadGrd(std::string_view data, RGBA foreground, RGBA background) {
	try {
		Check(data.size() <= MaxGradientFileBytes);
		Reader input{data};
		Check(input.Take(4) == "8BGR" && input.Short() == 5 && input.Long() == 16);
		Check(input.Fields("null") == 1 && input.Key() == "GrdL" && input.Take(4) == "VlLs");
		auto count = input.Long();
		Check(count <= MaxGradientPresets);
		GradientLibrary library;
		std::array<RGBA, 2> sources{foreground, background};
		library.presets.resize(count);
		for (auto& preset : library.presets) {
			Check(input.Take(4) == "Objc" && input.Fields("Grdn") == 1);
			Check(input.Key() == "Grad" && input.Take(4) == "Objc");
			if (ReadGradientDefinition(input, preset.gradient, &preset.name, &sources)) {
				NormalizeGrdLabel(preset.name);
				preset.gradient.kind = AdjustmentKind::Gradient;
				preset.gradient.values[2] = 100;
				preset.gradient.values[11] = 1;
			}
		}
		if (input.Left()) {
			Check(input.Take(8) == "8BIMphry");
			ReadGrdGroups(input.Block(), library.presets);
			Check(!input.Left());
		}
		// The hierarchy is positional and includes entries for skipped ramps.
		library.skipped_noise = std::erase_if(library.presets, [](auto const& item) {
			return item.gradient.kind != AdjustmentKind::Gradient;
		});
		return library;
	}
	catch (std::exception const&) { return std::nullopt; }
}

std::optional<std::string> WriteGrd(std::span<GradientPreset const> presets) {
	try {
		Check(presets.size() <= MaxGradientPresets);
		std::ostringstream stream(std::ios::binary);
		Writer out(stream);
		out.Bytes("8BGR");
		out.Short(5);
		out.Long(16);
		out.Descriptor("null", 1);
		out.Key("GrdL");
		out.Bytes("VlLs");
		out.Long(static_cast<uint32_t>(presets.size()));
		for (auto const& item : presets) {
			Check(ValidGrdLabel(item.name) && ValidGradient(item.gradient));
			out.Bytes("Objc");
			out.Descriptor("Grdn", 1, "Gradient");
			WriteGradientDefinition(out, item.gradient, item.name, "Gradient");
			Check(out.Position() <= MaxGradientFileBytes);
		}
		WriteGrdGroups(out, presets);
		Check(out.Position() <= MaxGradientFileBytes);
		return std::move(stream).str();
	}
	catch (std::exception const&) { return std::nullopt; }
}

bool WritePsd(std::filesystem::path const& path, Document const& doc, std::string& error) {
	error.clear();
	try {
		ExportPlan plan;
		PrepareExport(doc, plan);
		agi::io::Save file(agi::fs::path(path), true, true);
		Writer out(file.Get());
		Encode(out, doc, plan);
		file.Get().flush();
		if (plan.rasterize) error = rasterized;
		return true;
	}
	catch (agi::Exception const& e) { error = e.GetMessage(); }
	catch (std::exception const& e) { error = e.what(); }
	return false;
}

std::optional<Document> ReadPsd(std::filesystem::path const& path, bool composite_only, std::string& error) {
	error.clear();
	try {
		agi::fs::path name(path);
		agi::read_file_mapping file(name);
		Check(file.size() <= 0x7fffffff, too_large);
		auto bytes = file.read();
		Document doc;
		auto info = ReadHeader({{bytes.data(), bytes.size()}}, doc, composite_only);
		doc.dpi = info.dpi;
		doc.name = name.filename().string();
		doc.source_path = name.string();
		auto layers = info.layers;
		bool layered = layers.Left() >= 2 && layers.Short() != 0;
		if (layered && (!composite_only || !info.has_merged || !info.merged.Left())) {
			try { ReadLayers(doc, info, error); }
			catch (std::runtime_error const&) {
				if (!info.has_merged || !info.merged.Left()) throw;
				doc.layers.clear();
				error = "Some Photoshop layers could not be reproduced. The merged image was opened.";
			}
		}
		bool flattened = doc.layers.empty() || composite_only;
		if (composite_only && !doc.layers.empty()) {
			auto pixels = doc.Composite(false, false);
			doc.layers.clear();
			doc.layers.emplace_back().rgba = std::move(pixels);
		}
		else ReadMerged(info, doc, composite_only);
		if (flattened) {
			auto& merged = doc.layers.front();
			merged.name = "Layer 1";
			merged.width = doc.width;
			merged.height = doc.height;
			merged.id = 1;
			doc.next_layer_id = 2;
			doc.active_layer = 0;
		}
		doc.selection.Reset(doc.width, doc.height);
		doc.PushHistory("Open");
		return doc;
	}
	catch (agi::Exception const& e) { error = e.GetMessage(); }
	catch (std::exception const& e) { error = e.what(); }
	return std::nullopt;
}

} // namespace image_editor
