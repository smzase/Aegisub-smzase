#include "mcp_tools.h"

#include "ass_attachment.h"
#include "ass_dialogue.h"
#include "ass_file.h"
#include "ass_info.h"
#include "ass_style.h"
#include "include/aegisub/context.h"
#include "resolution_resampler.h"
#include "style_renamer.h"

#include <libaegisub/ass/uuencode.h>
#include <libaegisub/split.h>
#include <libaegisub/util.h>

#include <boost/algorithm/string/case_conv.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <wx/intl.h>

#include <algorithm>
#include <compare>
#include <filesystem>
#include <map>
#include <set>
#include <span>
#include <stdexcept>

namespace mcp {
namespace {
Object describe_style(AssStyle const& s) {
	return {
		{"name", s.name}, {"font", s.font}, {"font_size", s.fontsize},
		{"primary_color", s.primary.GetAssStyleFormatted()}, {"secondary_color", s.secondary.GetAssStyleFormatted()},
		{"outline_color", s.outline.GetAssStyleFormatted()}, {"shadow_color", s.shadow.GetAssStyleFormatted()},
		{"bold", s.bold}, {"italic", s.italic}, {"underline", s.underline}, {"strikeout", s.strikeout},
		{"scale_x", s.scalex}, {"scale_y", s.scaley}, {"spacing", s.spacing}, {"angle", s.angle},
		{"border_style", s.borderstyle}, {"outline_width", s.outline_w}, {"shadow_distance", s.shadow_w},
		{"alignment", s.alignment}, {"margin_left", s.Margin[0]}, {"margin_right", s.Margin[1]},
		{"margin_vertical", s.Margin[2]}, {"encoding", s.encoding}
	};
}

AssStyle *find_style(AssFile& file, std::string const& name) {
	auto style = file.GetStyle(name);
	if (!style) throw std::invalid_argument("Unknown style: " + name);
	return style;
}

Object list_styles(agi::Context& c, Object const& args) {
	Array styles;
	if (args.if_contains("name"))
		styles.emplace_back(describe_style(*find_style(*c.ass, get_string(args, "name"))));
	else {
		for (auto const& style : c.ass->Styles)
			styles.emplace_back(describe_style(style));
	}
	return {{"styles", std::move(styles)}};
}

struct Font {
	std::string name;
	int weight = 400;
	bool italic = false;
	auto operator<=>(Font const&) const = default;

	void apply_override(AssOverrideTag const& tag, Font const& reset) {
		auto const& param = tag.Params.front();
		if (tag.Name == "\\fn") {
			name = param.Get(reset.name);
			if (name.empty() || name == "0") name = reset.name;
		}
		else if (tag.Name == "\\b") {
			int value = param.Get(reset.weight);
			if (value == 0) weight = 400;
			else if (value == 1) weight = 700;
			else weight = value >= 100 ? value : reset.weight;
		}
		else if (tag.Name == "\\i") {
			int value = param.Get<int>(reset.italic);
			italic = value == 0 || value == 1 ? value != 0 : reset.italic;
		}
	}
};

struct FontUsage {
	Array styles, rows, override_rows;
	size_t count = 0;
	int last_row = 0;
};

// Follow the font collector's dialogue state without initializing a platform
// font database. Only count a font once text actually uses it on the row.
Object list_fonts(agi::Context& c, Object const& args) {
	size_t offset = get_int(args, "offset"), limit = get_int(args, "limit", 100);
	std::map<Font, FontUsage> usage;
	std::set<std::string> missing;
	auto style_font = [](AssStyle const& style) {
		return Font{style.font, style.bold ? 700 : 400, style.italic};
	};
	for (auto const& style : c.ass->Styles)
		usage[style_font(style)].styles.emplace_back(style.name);
	auto lookup = [&](std::string const& name, Font const& fallback) {
		if (auto style = c.ass->GetStyle(name)) return style_font(*style);
		missing.insert(name);
		return fallback;
	};
	for (auto const& line : c.ass->Events) {
		if (line.Comment) continue;
		auto base = lookup(line.Style.get(), {});
		auto reset = base, font = base;
		for (auto const& block : line.ParseTags()) {
			if (block->GetType() == AssBlockType::OVERRIDE) {
				for (auto const& tag : static_cast<AssDialogueBlockOverride&>(*block).Tags) {
					if (tag.Params.empty()) continue;
					if (tag.Name == "\\r") {
						auto name = tag.Params.front().Get(std::string{});
						reset = name.empty() ? base : lookup(name, base);
						font = reset;
					}
					else font.apply_override(tag, reset);
				}
				continue;
			}
			if (block->GetType() != AssBlockType::PLAIN || font.name.empty()) continue;
			std::string_view text = static_cast<AssDialogueBlockPlain&>(*block).text;
			while (text.starts_with("\\N") || text.starts_with("\\n")) text.remove_prefix(2);
			if (text.empty()) continue;
			auto& item = usage[font];
			int row = line.Row + 1;
			if (item.last_row == row) continue;
			item.last_row = row;
			++item.count;
			if (item.count <= offset || item.count > offset + limit) continue;
			item.rows.push_back(row);
			if (font != base) item.override_rows.push_back(row);
		}
	}
	Array fonts, missing_styles;
	for (auto const& name : missing) missing_styles.emplace_back(name);
	Value next;
	for (auto& [font, item] : usage) {
		if (item.count > offset + limit) next = offset + limit;
		fonts.emplace_back(Object{{"font", font.name}, {"weight", font.weight}, {"italic", font.italic},
			{"styles", std::move(item.styles)}, {"row_count", item.count}, {"rows", std::move(item.rows)},
			{"override_rows", std::move(item.override_rows)}});
	}
	return {{"fonts", std::move(fonts)}, {"missing_styles", std::move(missing_styles)}, {"next_offset", next}};
}

void check_name(std::string const& name) {
	if (name.empty() || agi::Trim(name) != name || name.find_first_of(",{}\\") != std::string::npos)
		throw std::invalid_argument("Use a non-empty style name without commas, braces, backslashes or outer whitespace");
}

void apply_fields(AssStyle& s, Object const& args) {
	auto number = [&](char const *key, double fallback) {
		auto value = args.if_contains(key);
		return value ? value->to_number<double>() : fallback;
	};
	auto color = [&](char const *key, agi::Color& target) {
		if (!args.if_contains(key)) return;
		auto value = get_string(args, key);
		bool ass = value.starts_with("&H") && value.size() == 10;
		bool rgb = value.starts_with('#') && value.size() == 7;
		if ((!ass && !rgb) || value.find_first_not_of("0123456789abcdefABCDEF", ass ? 2 : 1) != std::string::npos)
			throw std::invalid_argument(std::string(key) + " must be &HAABBGGRR or #RRGGBB");
		target = agi::Color(value);
	};
	if (args.if_contains("font")) {
		s.font = get_string(args, "font");
		if (s.font.empty() || agi::Trim(s.font) != s.font || s.font.find(',') != std::string::npos)
			throw std::invalid_argument("Use a non-empty font name without commas or outer whitespace");
	}
	s.fontsize = number("font_size", s.fontsize);
	color("primary_color", s.primary);
	color("secondary_color", s.secondary);
	color("outline_color", s.outline);
	color("shadow_color", s.shadow);
	s.bold = get_bool(args, "bold", s.bold);
	s.italic = get_bool(args, "italic", s.italic);
	s.underline = get_bool(args, "underline", s.underline);
	s.strikeout = get_bool(args, "strikeout", s.strikeout);
	s.scalex = number("scale_x", s.scalex);
	s.scaley = number("scale_y", s.scaley);
	s.spacing = number("spacing", s.spacing);
	s.angle = number("angle", s.angle);
	s.borderstyle = get_int(args, "border_style", s.borderstyle);
	s.outline_w = number("outline_width", s.outline_w);
	s.shadow_w = number("shadow_distance", s.shadow_w);
	s.alignment = get_int(args, "alignment", s.alignment);
	s.Margin[0] = get_int(args, "margin_left", s.Margin[0]);
	s.Margin[1] = get_int(args, "margin_right", s.Margin[1]);
	s.Margin[2] = get_int(args, "margin_vertical", s.Margin[2]);
	s.encoding = get_int(args, "encoding", s.encoding);
	s.UpdateData();
}

Object create_style(agi::Context& c, Object const& args) {
	auto name = get_string(args, "name");
	check_name(name);
	if (c.ass->GetStyle(name)) throw std::invalid_argument("Style already exists: " + name);
	auto style = args.contains("copy_from")
		? std::make_unique<AssStyle>(*find_style(*c.ass, get_string(args, "copy_from")))
		: std::make_unique<AssStyle>();
	style->name = name;
	apply_fields(*style, args);
	auto result = describe_style(*style);
	c.ass->Styles.push_back(*style.release());
	c.ass->Commit(_("style change"), AssFile::COMMIT_STYLES);
	return {{"style", std::move(result)}};
}

Object update_style(agi::Context& c, Object const& args) {
	auto original = find_style(*c.ass, get_string(args, "name"));
	AssStyle edited(*original);
	if (args.if_contains("new_name")) {
		edited.name = get_string(args, "new_name");
		check_name(edited.name);
		if (auto existing = c.ass->GetStyle(edited.name); existing && existing != original)
			throw std::invalid_argument("Style already exists: " + edited.name);
	}
	apply_fields(edited, args);
	if (edited.GetEntryData() != original->GetEntryData()) {
		int changes = AssFile::COMMIT_STYLES;
		if (edited.name != original->name) {
			StyleRenamer(&c, original->name, edited.name).Replace();
			changes |= AssFile::COMMIT_DIAG_FULL;
		}
		*original = std::move(edited);
		c.ass->Commit(_("style change"), changes);
	}
	return {{"style", describe_style(*original)}};
}

Object delete_style(agi::Context& c, Object const& args) {
	auto style = find_style(*c.ass, get_string(args, "name"));
	if (c.ass->Styles.size() == 1) throw std::invalid_argument("Keep at least one style");
	int changes = AssFile::COMMIT_STYLES;
	if (args.if_contains("replacement")) {
		auto replacement = find_style(*c.ass, get_string(args, "replacement"));
		if (replacement == style) throw std::invalid_argument("Choose a different replacement style");
		check_name(replacement->name);
		StyleRenamer(&c, style->name, replacement->name).Replace();
		changes |= AssFile::COMMIT_DIAG_FULL;
	}
	else if (StyleRenamer(&c, style->name, "").NeedsReplace())
		throw std::invalid_argument("Style is in use. Supply a replacement style");
	auto name = style->name;
	delete style; // AssEntryListHook unlinks it from the script.
	c.ass->Commit(_("style delete"), changes);
	return {{"deleted", name}};
}

Object describe_attachment(AssAttachment const& attachment, size_t index) {
	return {{"index", index}, {"name", attachment.GetFileName()}, {"encoded_bytes", attachment.GetSize()},
	        {"type", attachment.Group() == AssEntryGroup::FONT ? "font" : "graphic"}};
}

Object list_attachments(agi::Context& c, Object const&) {
	Array attachments;
	for (auto const& attachment : c.ass->Attachments)
		attachments.emplace_back(describe_attachment(attachment, attachments.size()));
	return {{"attachments", std::move(attachments)}};
}

constexpr size_t max_attachment_size = 32 * 1024 * 1024;

AssEntryGroup attachment_group(std::string const& ext) {
	if (ext == ".ttf" || ext == ".ttc" || ext == ".otf" || ext == ".pfb") return AssEntryGroup::FONT;
	if (ext == ".png" || ext == ".bmp" || ext == ".gif" || ext == ".jpg" || ext == ".jpeg" || ext == ".ico" || ext == ".wmf")
		return AssEntryGroup::GRAPHIC;
	throw std::invalid_argument("Unsupported font or graphic file extension");
}

bool matches_signature(std::string const& ext, std::string_view data) {
	using namespace std::string_view_literals;
	if (data.size() < 12) return false;
	if (ext == ".ttf") return data.starts_with("\0\1\0\0"sv) || data.starts_with("true");
	if (ext == ".otf") return data.starts_with("OTTO") || data.starts_with("\0\1\0\0"sv);
	if (ext == ".ttc") return data.starts_with("ttcf");
	if (ext == ".pfb") return data.starts_with("\x80\x01") && data.substr(6).starts_with("%!");
	if (ext == ".png") return data.starts_with("\x89PNG\r\n\x1a\n");
	if (ext == ".bmp") return data.starts_with("BM");
	if (ext == ".gif") return data.starts_with("GIF87a") || data.starts_with("GIF89a");
	if (ext == ".jpg" || ext == ".jpeg") return data.starts_with("\xff\xd8\xff");
	if (ext == ".ico") return data.starts_with("\0\0\1\0"sv);
	if (ext == ".wmf")
		return data.starts_with("\xd7\xcd\xc6\x9a") || data.starts_with("\x01\x00\x09\x00"sv) || data.starts_with("\x02\x00\x09\x00"sv);
	return false;
}

// Check the bytes stored in the document itself, including when reading a
// pre-existing script. Never derive a destination from an embedded filename.
std::span<const char> attachment_payload(AssAttachment const& attachment, std::string const& ext) {
	auto const& data = attachment.GetEntryData();
	auto start = data.find('\n');
	if (start == std::string::npos || attachment.GetSize() > max_attachment_size * 3 / 2)
		throw std::invalid_argument("Invalid attachment or size exceeds 32 MiB");
	auto payload = std::span(data).subspan(start + 1);
	auto header = agi::ass::UUDecode(payload.first(std::min<size_t>(24, payload.size())));
	if (header.empty() || !matches_signature(ext, {header.data(), header.size()}))
		throw std::invalid_argument("Attachment signature does not match its file extension");
	return payload;
}

Object add_attachment(agi::Context& c, Object const& args) {
	auto path = local_path(get_string(args, "path"));
	auto ext = boost::to_lower_copy(path.extension().string());
	auto group = attachment_group(ext);
	auto name = path.filename().string();
	if (name.find_first_of("/\\:") != std::string::npos || std::ranges::any_of(name, [](unsigned char ch) { return ch < 32; }))
		throw std::invalid_argument("Invalid attachment filename");
	for (auto const& attachment : c.ass->Attachments)
		if (boost::iequals(name, attachment.GetFileName())) throw std::invalid_argument("Attachment name already in use");
	if (!std::filesystem::is_regular_file(std::filesystem::symlink_status(path)) || agi::fs::Size(path) > max_attachment_size)
		throw std::invalid_argument("Expected a regular file up to 32 MiB");
	AssAttachment attachment(path, group);
	attachment_payload(attachment, ext);
	auto result = describe_attachment(attachment, c.ass->Attachments.size());
	c.ass->Attachments.push_back(std::move(attachment));
	c.ass->Commit(group == AssEntryGroup::FONT ? _("attach font file") : _("attach graphics file"), AssFile::COMMIT_ATTACHMENT);
	return {{"attachment", std::move(result)}};
}

size_t attachment_index(AssFile const& file, Object const& args) {
	size_t index = get_int(args, "index");
	if (index >= file.Attachments.size()) throw std::invalid_argument("Invalid attachment index");
	return index;
}

Object extract_attachment(agi::Context& c, Object const& args) {
	auto const& attachment = c.ass->Attachments[attachment_index(*c.ass, args)];
	auto path = output_path(get_string(args, "path"));
	auto ext = boost::to_lower_copy(path.extension().string());
	if (attachment_group(ext) != attachment.Group() || !boost::iends_with(attachment.GetFileName(true), ext))
		throw std::invalid_argument("Use the attachment's original file extension");
	auto bytes = agi::ass::UUDecode(attachment_payload(attachment, ext));
	if (bytes.size() > max_attachment_size) throw std::invalid_argument("Attachment exceeds 32 MiB");
	write_new_file(path, {bytes.data(), bytes.size()});
	return {{"path", path.string()}, {"bytes", bytes.size()}};
}

Object delete_attachment(agi::Context& c, Object const& args) {
	auto& attachments = c.ass->Attachments;
	auto index = attachment_index(*c.ass, args);
	auto deleted = describe_attachment(attachments[index], index);
	attachments.erase(attachments.begin() + index);
	c.ass->Commit(_("remove attachment"), AssFile::COMMIT_ATTACHMENT);
	return {{"deleted", std::move(deleted)}};
}

Object get_script_info(agi::Context& c, Object const&) {
	Object info;
	for (auto const& entry : c.ass->Info)
		info.emplace(entry.Key(), entry.Value());
	int width, height;
	c.ass->GetResolution(width, height);
	return {{"info", std::move(info)}, {"width", width}, {"height", height}};
}

Object set_script_info(agi::Context& c, Object const& args) {
	if (args.empty()) throw std::invalid_argument("Supply at least one script property");
	for (auto key : {"PlayResX", "PlayResY", "LayoutResX", "LayoutResY"}) {
		auto value = get_string(args, key);
		int dimension;
		if (!value.empty() && (!agi::util::try_parse(value, &dimension) || dimension < 1 || dimension > 100000))
			throw std::invalid_argument(std::string(key) + " must be an integer from 1 to 100000 or empty");
	}
	bool changed = false;
	for (auto const& [key, value] : args) {
		std::string_view text = value.as_string();
		if (c.ass->GetScriptInfo(key) != text) {
			c.ass->SetScriptInfo(key, text);
			changed = true;
		}
	}
	if (changed) c.ass->Commit(_("property changes"), AssFile::COMMIT_SCRIPTINFO);
	return get_script_info(c, {});
}

Object resample(agi::Context& c, Object const& args) {
	ResampleSettings settings;
	c.ass->GetResolution(settings.source_x, settings.source_y);
	settings.dest_x = get_int(args, "width");
	settings.dest_y = get_int(args, "height");
	if (settings.source_x <= 0 || settings.source_y <= 0)
		throw std::invalid_argument("Correct the source script resolution before resampling");
	auto mode = get_string(args, "mode", "stretch");
	if (mode == "add_border") settings.ar_mode = ResampleARMode::AddBorder;
	if (mode == "remove_border") settings.ar_mode = ResampleARMode::RemoveBorder;
	if (settings.source_x != settings.dest_x || settings.source_y != settings.dest_y)
		ResampleResolution(c.ass.get(), settings);
	return get_script_info(c, {});
}

Object style_fields() {
	auto number = [](int minimum, int maximum) {
		return Object{{"type", "number"}, {"minimum", minimum}, {"maximum", maximum}};
	};
	auto color = str("&HAABBGGRR (00 alpha is opaque) or #RRGGBB");
	auto margin = integer("Pixels", -9999, 99999);
	return {
		{"name", str("Style name")}, {"font", str("Font family")}, {"font_size", number(0, 10000)},
		{"primary_color", color}, {"secondary_color", color}, {"outline_color", color}, {"shadow_color", color},
		{"bold", boolean("Bold")}, {"italic", boolean("Italic")},
		{"underline", boolean("Underline")}, {"strikeout", boolean("Strikeout")},
		{"scale_x", number(0, 10000)}, {"scale_y", number(0, 10000)},
		{"spacing", number(-1000, 1000)}, {"angle", number(-360, 360)},
		{"border_style", Object{{"type", "integer"}, {"enum", Array{1, 3, 4}}}},
		{"outline_width", number(0, 1000)}, {"shadow_distance", number(0, 1000)},
		{"alignment", integer("ASS numpad alignment", 1, 9)},
		{"margin_left", margin}, {"margin_right", margin}, {"margin_vertical", margin},
		{"encoding", integer("Font character set", -1, 255)}
	};
}

Object script_fields() {
	// Legacy ASS headers can also link files and load automation. Expose only
	// the fields available in the Script Properties dialog.
	Object fields;
	for (auto key : {"Title", "Original Script", "Original Translation", "Original Editing",
	                 "Original Timing", "Synch Point", "Script Updated By", "Update Details"})
		fields[key] = str(key);
	for (auto key : {"PlayResX", "PlayResY", "LayoutResX", "LayoutResY"})
		fields[key] = str("Pixels (integer string 1 to 100000)");
	fields["WrapStyle"] = Object{{"type", "string"}, {"enum", Array{"", "0", "1", "2", "3"}}};
	fields["ScaledBorderAndShadow"] = Object{{"type", "string"}, {"enum", Array{"", "yes", "no"}}};
	Array matrices{""};
	for (auto matrix : agi::ycbcr::valid_header_strings) matrices.emplace_back(matrix);
	fields["YCbCr Matrix"] = Object{{"type", "string"}, {"enum", std::move(matrices)}};
	return fields;
}
}

void add_style_tools(Tools& tools) {
	tools.push_back({"list_styles", "Read all ASS style fields, optionally for a single style.", Access::Read,
		schema({{"name", str("Style name")}}), list_styles});
	tools.push_back({"list_fonts", "List fonts by family, weight and italic, styles defining each, dialogue rows using them and rows using inline overrides. Skips comments and drawings. Reports missing styles. Does not scan installed fonts.", Access::Read,
		schema({{"offset", integer("Rows to skip per font (use next_offset to continue)")}, {"limit", integer("Rows per font (default 100)", 1, 1000)}}), list_fonts});
	auto fields = style_fields();
	fields["copy_from"] = str("Existing style to copy before applying supplied fields");
	tools.push_back({"create_style", "Create a style using Aegisub defaults or copy_from for omitted fields. Scale is in percent, angle in degrees.", Access::Edit,
		schema(fields, {"name"}), create_style});
	fields.erase("copy_from");
	fields["new_name"] = str("Rename the style and update line and inline reset references");
	tools.push_back({"update_style", "Change only supplied fields on an existing style. Scale is in percent, angle in degrees.", Access::Edit,
		schema(std::move(fields), {"name"}), update_style});
	tools.push_back({"delete_style", "Delete a style. If in use, supply a replacement for lines and inline resets.", Access::Edit,
		schema({{"name", str("Style to delete")}, {"replacement", str("Existing style to use instead")}}, {"name"}), delete_style});
	tools.push_back({"get_script_info", "Read ASS Script Info headers and effective script resolution.", Access::Read,
		schema(), get_script_info});
	tools.push_back({"set_script_info", "Update Script Info properties using ASS string values. Empty strings remove properties. Resolution changes do not resample lines.", Access::Edit,
		schema(script_fields()), set_script_info});
	tools.push_back({"resample_resolution", "Rescale styles, margins, drawings and override coordinates to a new script resolution. Aspect ratio mode defaults to stretch.", Access::Edit,
		schema({{"width", integer("New PlayResX", 1, 16384)}, {"height", integer("New PlayResY", 1, 16384)},
			{"mode", Object{{"type", "string"}, {"enum", Array{"stretch", "add_border", "remove_border"}}}}}, {"width", "height"}), resample});
	tools.push_back({"list_attachments", "List embedded font and graphic names, zero-based indices and encoded sizes.", Access::Read,
		schema(), list_attachments});
	auto index = integer("Zero-based index from list_attachments");
	tools.push_back({"add_attachment", "Embed a local TTF, TTC, OTF, PFB, PNG, BMP, GIF, JPG, JPEG, ICO or WMF file up to 32 MiB. Requires editing and file access.", Access::EditFiles,
		schema({{"path", str("Absolute local path to the file to attach")}}, {"path"}), add_attachment});
	tools.push_back({"extract_attachment", "Extract a supported embedded font or graphic up to 32 MiB to a new file with the original extension.", Access::Files,
		schema({{"index", index}, {"path", str("Absolute local path for the new file")}}, {"index", "path"}), extract_attachment});
	tools.push_back({"delete_attachment", "Remove an embedded attachment from the subtitle document. Indices may change after removal.", Access::Edit,
		schema({{"index", index}}, {"index"}), delete_attachment});
}
}
