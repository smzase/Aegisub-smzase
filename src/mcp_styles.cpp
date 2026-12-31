#include "mcp_tools.h"

#include "ass_attachment.h"
#include "ass_file.h"
#include "ass_info.h"
#include "ass_style.h"
#include "include/aegisub/context.h"
#include "resolution_resampler.h"
#include "style_renamer.h"

#include <libaegisub/split.h>
#include <libaegisub/util.h>

#include <wx/intl.h>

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
	auto style = std::make_unique<AssStyle>();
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

Object list_attachments(agi::Context& c, Object const&) {
	Array attachments;
	for (auto const& attachment : c.ass->Attachments) {
		attachments.emplace_back(Object{
			{"name", attachment.GetFileName()}, {"encoded_bytes", attachment.GetSize()},
			{"type", attachment.Group() == AssEntryGroup::FONT ? "font" : "graphic"}
		});
	}
	return {{"attachments", std::move(attachments)}};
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
	auto fields = style_fields();
	tools.push_back({"create_style", "Create a style using Aegisub defaults for omitted fields. Scale is in percent, angle in degrees.", Access::Edit,
		schema(fields, {"name"}), create_style});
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
	tools.push_back({"list_attachments", "List embedded font and graphic names and encoded sizes.", Access::Read,
		schema(), list_attachments});
}
}
