#include "mcp_tools.h"

#include "ass_dialogue.h"
#include "ass_file.h"
#include "ass_karaoke.h"
#include "ass_style.h"
#include "include/aegisub/context.h"
#include "project.h"
#include "selection_controller.h"
#include "text_to_shape.h"
#include "visual_tool.h"

#include <libaegisub/ass/karaoke.h>
#include <libaegisub/character_count.h>
#include <libaegisub/split.h>
#include <wx/intl.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <tuple>

namespace mcp {
namespace {
constexpr int max_time = 35999990; // 9:59:59.99 in ASS

int row_count(AssFile const& file) {
	return file.Events.empty() ? 0 : file.Events.back().Row + 1;
}

// Resolve the entire batch against the same document, preserving request order.
std::vector<AssDialogue *> resolve_rows(AssFile& file, Array const& rows) {
	std::vector<AssDialogue *> index;
	index.reserve(row_count(file));
	for (auto& line : file.Events)
		index.push_back(&line);

	std::vector<AssDialogue *> result;
	result.reserve(rows.size());
	for (auto const& value : rows) {
		int row = value.is_object() ? get_int(value.as_object(), "row") : value.to_number<int>();
		if (row < 1 || row > std::ssize(index))
			throw std::invalid_argument("Row out of range: " + std::to_string(row));
		auto& line = index[row - 1];
		if (!line) throw std::invalid_argument("Duplicate row: " + std::to_string(row));
		result.push_back(line);
		line = nullptr;
	}
	return result;
}

Object describe_line(SelectionController const& selection, AssDialogue& line, bool plain) {
	Object result{
		{"row", line.Row + 1}, {"id", line.Id}, {"selected", selection.GetSelectedSet().count(&line) != 0},
		{"active", selection.GetActiveLine() == &line}, {"visible", line.Fold.isVisible()},
		{"start_ms", int(line.Start)}, {"end_ms", int(line.End)}, {"text", line.Text.get()},
		{"comment", line.Comment}, {"style", line.Style.get()}, {"layer", line.Layer},
		{"actor", line.Actor.get()}, {"effect", line.Effect.get()}, {"margin_left", line.Margin[0]},
		{"margin_right", line.Margin[1]}, {"margin_vertical", line.Margin[2]}
	};
	if (plain) result["plain_text"] = line.GetStrippedText();
	return result;
}

struct Page {
	std::vector<AssDialogue *> rows;
	Value next;
};

Page read_page(agi::Context& c, Object const& args, bool skip_comments) {
	int first = get_int(args, "start_row", 1);
	int last = get_int(args, "end_row", row_count(*c.ass));
	if (args.if_contains("end_row") && first > last)
		throw std::invalid_argument("start_row must not exceed end_row");
	int limit = get_int(args, "limit", 50);
	int time = get_int(args, "at_ms", -1);
	auto contains = get_string(args, "contains");
	auto const& selection = *c.selectionController;
	bool selected = get_bool(args, "selected_only");
	auto style = args.if_contains("style");
	auto actor = args.if_contains("actor");
	auto effect = args.if_contains("effect");
	auto comment = args.if_contains("comment");
	Page page;
	for (auto& line : c.ass->Events) {
		if (line.Row + 1 < first) continue;
		if (line.Row + 1 > last) break;
		if (selected && !selection.GetSelectedSet().count(&line)) continue;
		if (time >= 0 && (time < line.Start || time >= line.End)) continue;
		if (skip_comments && line.Comment) continue;
		if (comment && comment->as_bool() != line.Comment) continue;
		if (style && style->as_string() != line.Style.get()) continue;
		if (actor && actor->as_string() != line.Actor.get()) continue;
		if (effect && effect->as_string() != line.Effect.get()) continue;
		if (line.Text.get().find(contains) == std::string::npos) continue;
		if (std::ssize(page.rows) == limit) {
			page.next = line.Row + 1;
			break;
		}
		page.rows.push_back(&line);
	}
	return page;
}

Object list_lines(agi::Context& c, Object const& args) {
	auto page = read_page(c, args, false);
	bool plain = get_bool(args, "include_plain_text");
	Array lines;
	for (auto line : page.rows)
		lines.emplace_back(describe_line(*c.selectionController, *line, plain));
	return {{"total_rows", row_count(*c.ass)}, {"lines", std::move(lines)}, {"next_row", std::move(page.next)}};
}

Object get_lines(agi::Context& c, Object const& args) {
	Array lines;
	bool plain = get_bool(args, "include_plain_text");
	for (auto line : resolve_rows(*c.ass, args.at("rows").as_array()))
		lines.emplace_back(describe_line(*c.selectionController, *line, plain));
	return {{"lines", std::move(lines)}};
}

AssDialogue& get_line(agi::Context& c, Object const& args) {
	int row = get_int(args, "row");
	if (row > row_count(*c.ass)) throw std::invalid_argument("Row out of range");
	return *std::next(c.ass->Events.begin(), row - 1);
}

Object inspect_line(agi::Context& c, Object const& args) {
	auto& line = get_line(c, args);
	auto result = describe_line(*c.selectionController, line, true);
	auto& blocks = result["blocks"].emplace_array();
	for (auto const& block : line.ParseTags()) {
		Object item{{"text", block->GetText()}};
		switch (block->GetType()) {
			case AssBlockType::PLAIN: item["type"] = "text"; break;
			case AssBlockType::COMMENT: item["type"] = "comment"; break;
			case AssBlockType::DRAWING:
				item["type"] = "drawing";
				item["scale"] = static_cast<AssDialogueBlockDrawing&>(*block).Scale;
				break;
			case AssBlockType::OVERRIDE: {
				item["type"] = "override";
				auto& tags = item["tags"].emplace_array();
				for (auto const& tag : static_cast<AssDialogueBlockOverride&>(*block).Tags) {
					Array params;
					for (auto const& param : tag.Params)
						params.push_back(param.omitted ? Value(nullptr) : Value(param.Get<std::string>()));
					tags.emplace_back(Object{{"name", tag.Name}, {"recognized", tag.IsValid()}, {"params", std::move(params)}});
				}
				break;
			}
		}
		blocks.emplace_back(std::move(item));
	}
	auto& syllables = result["syllables"].emplace_array();
	for (auto const& syl : ParseKaraokeSyllables(&line)) {
		syllables.emplace_back(Object{{"start_ms", syl.start_time}, {"duration_ms", syl.duration},
			{"tag", syl.tag_type}, {"text", syl.GetText(false)}});
	}
	Vector2D size;
	if (text_to_shape::Available() && text_to_shape::MeasureText(&c, &line, size))
		result["unscaled_text_size"] = Object{{"width", size.X()}, {"height", size.Y()}};
	return result;
}

Object text_to_drawing(agi::Context& c, Object const& args) {
	auto& line = get_line(c, args);
	std::vector<std::string> errors;
	auto pieces = text_to_shape::ConvertLines(&c, {&line}, errors);
	if (!errors.empty()) throw std::invalid_argument(errors.front());
	if (pieces.empty()) throw std::invalid_argument("No text to convert");
	Array drawings;
	for (auto& piece : pieces) drawings.emplace_back(std::move(piece.text));
	return {{"row", line.Row + 1}, {"drawings", std::move(drawings)}};
}

Object set_karaoke(agi::Context& c, Object const& args) {
	auto& line = get_line(c, args);
	std::string text;
	int duration = 0;
	for (auto const& entry : args.at("syllables").as_array()) {
		auto const& fields = entry.as_object();
		agi::ass::KaraokeSyllable syl{};
		syl.tag_type = get_string(fields, "tag", "\\k");
		syl.text = get_string(fields, "text");
		syl.duration = get_int(fields, "duration_ms");
		if (syl.duration % 10 || duration + syl.duration > max_time)
			throw std::invalid_argument("Use multiples of 10 ms within the ASS time range");
		duration += syl.duration;
		text += syl.GetText(true);
	}
	if (line.Text.get() != text) {
		line.Text = std::move(text);
		c.ass->Commit(_("karaoke split"), AssFile::COMMIT_DIAG_TEXT);
	}
	return {{"row", line.Row + 1}, {"duration_ms", duration}, {"line_duration_ms", line.End - line.Start}};
}

// Sweep valid events by time, including rows outside this page. The longest
// active interval also catches nested overlaps that adjacent pairs miss.
std::vector<int> find_overlaps(AssFile const& file) {
	std::vector<AssDialogue const *> timed;
	timed.reserve(row_count(file));
	for (auto const& line : file.Events) {
		if (!line.Comment && line.Start < line.End) timed.push_back(&line);
	}
	auto earlier = [](auto a, auto b) {
		return std::tie(a->Start, a->Row) < std::tie(b->Start, b->Row);
	};
	if (!std::is_sorted(timed.begin(), timed.end(), earlier))
		std::sort(timed.begin(), timed.end(), earlier);
	std::vector<int> overlap(row_count(file));
	AssDialogue const *latest = nullptr;
	for (auto line : timed) {
		if (latest && line->Start < latest->End) {
			overlap[line->Row] = latest->Row + 1;
			if (!overlap[latest->Row]) overlap[latest->Row] = line->Row + 1;
		}
		if (!latest || line->End > latest->End) latest = line;
	}
	return overlap;
}

Object check_subtitles(agi::Context& c, Object const& args) {
	int minimum = get_int(args, "min_duration_ms", 500);
	int maximum = get_int(args, "max_duration_ms", 7000);
	int max_cps = get_int(args, "max_cps", 20);
	if (minimum > maximum) throw std::invalid_argument("min_duration_ms must not exceed max_duration_ms");
	auto page = read_page(c, args, true);
	auto overlap = page.rows.empty() ? std::vector<int>{} : find_overlaps(*c.ass);
	Array issues;
	for (auto line : page.rows) {
		int duration = line->End - line->Start;
		Array codes;
		if (duration <= 0) codes.push_back("invalid_timing");
		else if (duration < minimum) codes.push_back("too_short");
		else if (duration > maximum) codes.push_back("too_long");
		if (!c.ass->GetStyle(line->Style.get())) codes.push_back("missing_style");
		if (overlap[line->Row]) codes.push_back("overlap");

		std::string plain;
		bool drawing = false;
		for (auto const& block : line->ParseTags()) {
			if (block->GetType() == AssBlockType::PLAIN) plain += block->GetText();
			if (block->GetType() == AssBlockType::DRAWING) drawing = true;
		}
		auto count = agi::CharacterCount(plain, agi::IGNORE_WHITESPACE);
		if (!count && !drawing) codes.push_back("empty");
		double cps = duration > 0 ? count * 1000.0 / duration : 0;
		if (cps > max_cps) codes.push_back("high_cps");
		if (codes.empty()) continue;
		Object issue{{"row", line->Row + 1}, {"id", line->Id}, {"codes", std::move(codes)},
		             {"duration_ms", duration}, {"characters", count}};
		if (duration > 0) issue["cps"] = cps;
		if (overlap[line->Row]) issue["overlap_row"] = overlap[line->Row];
		issues.emplace_back(std::move(issue));
	}
	return {{"checked", page.rows.size()}, {"issues", std::move(issues)}, {"next_row", std::move(page.next)}};
}

Object set_selection(agi::Context& c, Object const& args) {
	auto lines = resolve_rows(*c.ass, args.at("rows").as_array());
	int row = get_int(args, "active_row", lines.front()->Row + 1);
	AssDialogue *active = nullptr;
	for (auto line : lines) {
		if (!line->Fold.isVisible()) throw std::invalid_argument("Expand folded rows before selecting them");
		if (line->Row + 1 == row) active = line;
	}
	if (!active) throw std::invalid_argument("active_row must be one of rows");
	c.selectionController->SetSelectionAndActive(Selection(lines.begin(), lines.end()), active);
	return {{"active_row", row}, {"selected", lines.size()}};
}

void apply_fields(AssFile& file, AssDialogueBase& line, Object const& fields) {
	if (fields.if_contains("text")) line.Text = get_string(fields, "text");
	if (fields.if_contains("style")) {
		auto name = get_string(fields, "style");
		auto style = file.GetStyle(name);
		if (!style) throw std::invalid_argument("Unknown style: " + name);
		line.Style = style->name;
	}
	auto set_string = [&](char const *key, auto& target) {
		if (!fields.if_contains(key)) return;
		auto value = get_string(fields, key);
		if (value.find(',') != std::string::npos || agi::Trim(value) != value)
			throw std::invalid_argument(std::string(key) + " cannot contain commas or outer whitespace");
		target = value;
	};
	set_string("actor", line.Actor);
	set_string("effect", line.Effect);
	line.Comment = get_bool(fields, "comment", line.Comment);
	line.Layer = get_int(fields, "layer", line.Layer);
	line.Margin[0] = get_int(fields, "margin_left", line.Margin[0]);
	line.Margin[1] = get_int(fields, "margin_right", line.Margin[1]);
	line.Margin[2] = get_int(fields, "margin_vertical", line.Margin[2]);
	if (fields.if_contains("start_ms") || fields.if_contains("end_ms")) {
		int start = get_int(fields, "start_ms", line.Start);
		int end = get_int(fields, "end_ms", line.End);
		if (end < start) throw std::invalid_argument("end_ms must not precede start_ms");
		if (fields.if_contains("start_ms")) line.Start = start;
		if (fields.if_contains("end_ms")) line.End = end;
	}
}

// Stage only value fields, keeping list links, line identities and UI references intact.
template<class Edit>
Object edit_lines(agi::Context& c, Array const& rows, wxString const& label, Edit edit) {
	auto lines = resolve_rows(*c.ass, rows);
	std::vector<AssDialogueBase> staged;
	staged.reserve(lines.size());
	int flags = 0;
	int changed = 0;
	for (size_t i = 0; i < lines.size(); ++i) {
		auto& original = *lines[i];
		auto& modified = staged.emplace_back(original);
		edit(modified, rows[i]);
		auto metadata = [](AssDialogueBase const& line) {
			return std::tie(line.Actor, line.Style, line.Comment, line.Layer, line.Effect, line.Margin);
		};
		int changes = 0;
		if (modified.Text != original.Text) changes |= AssFile::COMMIT_DIAG_TEXT;
		if (modified.Start != original.Start || modified.End != original.End) changes |= AssFile::COMMIT_DIAG_TIME;
		if (metadata(modified) != metadata(original)) changes |= AssFile::COMMIT_DIAG_META;
		if (changes) ++changed;
		flags |= changes;
	}
	if (flags) {
		for (size_t i = 0; i < lines.size(); ++i)
			static_cast<AssDialogueBase&>(*lines[i]) = staged[i];
		c.ass->Commit(label, flags);
	}
	return {{"changed", changed}};
}

Object update_lines(agi::Context& c, Object const& args) {
	return edit_lines(c, args.at("lines").as_array(), _("Edit"), [&](AssDialogueBase& line, Value const& patch) {
		auto const& fields = patch.as_object();
		if (get_int(fields, "expected_id", line.Id) != line.Id)
			throw std::invalid_argument("Line identity changed at row " + std::to_string(line.Row + 1));
		apply_fields(*c.ass, line, fields);
	});
}

Object edit_tags(agi::Context& c, Object const& args) {
	auto const& rows = args.at("rows").as_array();
	auto name = get_string(args, "tag");
	auto value = get_string(args, "value");
	AssOverrideTag tag(name + value);
	if (!tag.IsValid() || tag.Name != name || value.find_first_of("{}") != std::string::npos ||
	    (name != "\\t" && value.find('\\') != std::string::npos))
		throw std::invalid_argument("Supply a single recognized ASS tag and its value separately");
	if (value.size() * rows.size() > 4 * 1024 * 1024) throw std::invalid_argument("Tag data exceeds 4 MiB");
	return edit_lines(c, rows, _("Edit"), [&](AssDialogueBase& line, Value const&) {
		AssDialogue copy(line);
		if (args.contains("value")) VisualToolBase::SetOverride(&copy, name, value);
		else VisualToolBase::RemoveOverride(&copy, name);
		line.Text = copy.Text;
	});
}

struct Timing {
	AssDialogue *line;
	int start;
	int end;
};

std::vector<Timing> read_timing(agi::Context& c, Object const& args) {
	std::vector<Timing> times;
	for (auto line : resolve_rows(*c.ass, args.at("rows").as_array()))
		times.push_back({line, line->Start, line->End});
	return times;
}

// Preview and commit validate the same staged batch, including ASS rounding.
Object finish_timing(agi::Context& c, std::vector<Timing> const& times, bool preview, wxString const& label,
                     bool allow_zero = false) {
	Array changes;
	int changed = 0;
	for (auto [line, start, end] : times) {
		int rounded_start = agi::Time(start), rounded_end = agi::Time(end);
		if (start < 0 || end > max_time || end < start || (!allow_zero && rounded_start == rounded_end))
			throw std::invalid_argument("Invalid timing at row " + std::to_string(line->Row + 1));
		if (rounded_start == line->Start && rounded_end == line->End) continue;
		++changed;
		if (preview)
			changes.emplace_back(Object{{"row", line->Row + 1}, {"old_start_ms", int(line->Start)},
				{"old_end_ms", int(line->End)}, {"start_ms", rounded_start}, {"end_ms", rounded_end}});
	}
	if (preview) return {{"preview", true}, {"changed", changed}, {"changes", std::move(changes)}};
	if (changed) {
		for (auto [line, start, end] : times) {
			if (agi::Time(start) != line->Start) line->Start = start;
			if (agi::Time(end) != line->End) line->End = end;
		}
		c.ass->Commit(label, AssFile::COMMIT_DIAG_TIME);
	}
	return {{"changed", changed}};
}

// Framerate extrapolation uses signed 64-bit products of frames and 10^12.
constexpr int max_frame = 9000000;

int subtitle_frame(agi::vfr::Framerate const& tc, int ms, agi::vfr::Time type) {
	if (ms * tc.FPS() / 1000 > max_frame)
		throw std::invalid_argument("Time exceeds timecode extrapolation limit");
	return tc.FrameAtTime(ms, type);
}

// At low frame rates even a frame below max_frame can extrapolate past
// INT_MAX milliseconds. Check it against the ASS range before converting.
int last_subtitle_frame(agi::vfr::Framerate const& tc, agi::vfr::Time type) {
	if (max_time * tc.FPS() / 1000 > max_frame) return max_frame;
	return std::min(max_frame, tc.FrameAtTime(max_time, type));
}

Object shift_times(agi::Context& c, Object const& args) {
	bool frames = args.contains("delta_frames");
	if (frames == args.contains("delta_ms")) throw std::invalid_argument("Supply exactly one of delta_ms or delta_frames");
	auto const& tc = c.project->Timecodes();
	if (frames && !tc.IsLoaded()) throw std::invalid_argument("Load video or timecodes before shifting by frames");
	int delta = get_int(args, frames ? "delta_frames" : "delta_ms");
	auto shift = [&](int ms, agi::vfr::Time type) {
		if (!frames || !delta) return ms + delta;
		int frame = subtitle_frame(tc, ms, type) + delta;
		if (frame < 0 || frame > last_subtitle_frame(tc, type)) throw std::invalid_argument("Shifted frame out of range");
		if (!frame && type == agi::vfr::START) return 0;
		return tc.TimeAtFrame(frame, type);
	};
	auto which = get_string(args, "which", "both");
	auto times = read_timing(c, args);
	for (auto& t : times) {
		if (which != "end") t.start = shift(t.start, agi::vfr::START);
		if (which != "start") t.end = shift(t.end, agi::vfr::END);
	}
	return finish_timing(c, times, get_bool(args, "preview"), _("shifting"), !frames);
}

Object retime_lines(agi::Context& c, Object const& args) {
	int source = get_int(args, "source_start_ms"), target = get_int(args, "target_start_ms");
	int64_t source_span = get_int(args, "source_end_ms") - source;
	int64_t target_span = get_int(args, "target_end_ms") - target;
	if (source_span <= 0 || target_span <= 0) throw std::invalid_argument("Source and target anchors must increase");
	auto map_time = [&](int ms) {
		int64_t scaled = target * source_span + (ms - source) * target_span;
		if (scaled < 0 || scaled > max_time * source_span)
			throw std::invalid_argument("Retimed timestamp outside the ASS time range");
		// Round directly to centiseconds, avoiding two successive rounding steps.
		return int((scaled + 5 * source_span) / (10 * source_span)) * 10;
	};
	auto times = read_timing(c, args);
	for (auto& t : times) {
		t.start = map_time(t.start);
		t.end = map_time(t.end);
	}
	return finish_timing(c, times, get_bool(args, "preview"), _("timing"));
}

void snap_to_keyframes(Project const& project, std::vector<Timing>& times, int snap_start, int snap_end) {
	auto const& tc = project.Timecodes();
	auto const& keys = project.Keyframes();
	if (!tc.IsLoaded() || keys.empty()) throw std::invalid_argument("Load timecodes and keyframes before snapping");
	if (keys.front() < 0 || !std::is_sorted(keys.begin(), keys.end()))
		throw std::invalid_argument("Keyframes must be ordered and in range");
	int last = last_subtitle_frame(tc, agi::vfr::START);
	// The boundary before a keyframe is both its START and the previous frame's END.
	// Compare distances in milliseconds so the nearest cut also works on VFR video.
	auto snap = [&](int ms, int limit) {
		int frame = subtitle_frame(tc, ms, agi::vfr::START);
		auto next = std::lower_bound(keys.begin(), keys.end(), frame);
		if (next != keys.end() && *next == frame) return ms;
		int best = ms;
		auto consider = [&](int key) {
			if (key > last) return;
			int cut = key == 0 ? 0 : tc.TimeAtFrame(key, agi::vfr::START);
			if (cut < 0 || cut > max_time) return;
			int distance = std::abs(cut - ms);
			if (distance <= limit) {
				best = cut;
				limit = distance - 1;
			}
		};
		if (next != keys.begin()) consider(*std::prev(next));
		if (next != keys.end()) consider(*next);
		return best;
	};
	for (auto& t : times) {
		if (snap_start) t.start = snap(t.start, snap_start);
		if (snap_end) t.end = snap(t.end, snap_end);
	}
}

Object process_timing(agi::Context& c, Object const& args) {
	int lead_in = get_int(args, "lead_in_ms"), lead_out = get_int(args, "lead_out_ms");
	int gap = get_int(args, "max_gap_ms"), overlap = get_int(args, "max_overlap_ms");
	int bias = get_int(args, "bias_percent", 50);
	int snap_start = get_int(args, "snap_start_ms"), snap_end = get_int(args, "snap_end_ms");
	if (!lead_in && !lead_out && !gap && !overlap && !snap_start && !snap_end)
		throw std::invalid_argument("Supply at least one positive lead or threshold");
	auto times = read_timing(c, args);
	std::erase_if(times, [](auto const& t) { return t.line->Comment; });
	for (auto const& t : times) {
		if (t.start >= t.end)
			throw std::invalid_argument("Expected positive duration at row " + std::to_string(t.line->Row + 1));
	}
	std::sort(times.begin(), times.end(), [](auto const& a, auto const& b) {
		return std::tie(a.start, a.line->Row) < std::tie(b.start, b.line->Row);
	});

	// Match the Timing Post-Processor order. Leads stop at the nearest
	// non-overlapping dialogue in the batch, giving lead-in priority.
	if (lead_in) {
		for (auto& t : times) {
			int start = std::max(0, t.start - lead_in);
			for (auto const& other : times)
				if (other.end <= t.start) start = std::max(start, other.end);
			t.start = start;
		}
	}
	if (lead_out) {
		for (auto& t : times) {
			int end = t.end + lead_out;
			for (auto const& other : times)
				if (other.start >= t.end) end = std::min(end, other.start);
			t.end = end;
		}
	}
	for (size_t i = 1; i < times.size(); ++i) {
		auto& previous = times[i - 1];
		auto& current = times[i];
		int distance = current.start - previous.end;
		if (distance < -overlap || distance > gap) continue;
		previous.end += int(int64_t(distance) * bias / 100);
		current.start = previous.end;
	}
	if (snap_start || snap_end) snap_to_keyframes(*c.project, times, snap_start, snap_end);
	return finish_timing(c, times, get_bool(args, "preview"), _("timing processor"));
}

Object replace_text(agi::Context& c, Object const& args) {
	auto find = get_string(args, "find");
	auto replace = get_string(args, "replace");
	if (find.empty()) throw std::invalid_argument("find must not be empty");
	size_t remaining = 4 * 1024 * 1024;
	size_t matches = 0;
	auto result = edit_lines(c, args.at("rows").as_array(), _("replace"), [&](AssDialogueBase& line, Value const&) {
		auto const& text = line.Text.get();
		auto pos = text.find(find);
		if (pos == std::string::npos) return;
		std::string output;
		size_t start = 0;
		while (pos != std::string::npos) {
			if (output.size() + (pos - start) + replace.size() > remaining)
				throw std::invalid_argument("Replaced text exceeds 4 MiB");
			output.append(text, start, pos - start).append(replace);
			++matches;
			start = pos + find.size();
			pos = text.find(find, start);
		}
		if (output.size() + (text.size() - start) > remaining)
			throw std::invalid_argument("Replaced text exceeds 4 MiB");
		output.append(text, start);
		remaining -= output.size();
		line.Text = std::move(output);
	});
	result["matches"] = matches;
	return result;
}

std::unique_ptr<AssDialogue> blank_line(AssFile& file) {
	auto line = std::make_unique<AssDialogue>();
	if (!file.GetStyle(line->Style.get()) && !file.Styles.empty())
		line->Style = file.Styles.front().name;
	return line;
}

Object insert_lines(agi::Context& c, Object const& args) {
	auto& events = c.ass->Events;
	int append = row_count(*c.ass) + 1;
	int before = get_int(args, "before_row", append);
	if (before > append) throw std::invalid_argument("before_row exceeds the append position");
	auto pos = before == append ? events.end() : std::next(events.begin(), before - 1);
	AssFile batch;
	Selection added;
	for (auto const& item : args.at("lines").as_array()) {
		auto line = blank_line(*c.ass);
		apply_fields(*c.ass, *line, item.as_object());
		added.insert(line.get());
		batch.Events.push_back(*line.release());
	}
	auto first = &batch.Events.front();
	events.splice(pos, batch.Events);
	c.ass->Commit(_("line insertion"), AssFile::COMMIT_DIAG_ADDREM);
	if (first->Fold.isVisible())
		c.selectionController->SetSelectionAndActive(std::move(added), first);
	return {{"first_row", before}, {"inserted", args.at("lines").as_array().size()}, {"total_rows", row_count(*c.ass)}};
}

Object delete_lines(agi::Context& c, Object const& args) {
	auto lines = resolve_rows(*c.ass, args.at("rows").as_array());
	auto& selection = *c.selectionController;
	auto selected = selection.GetSelectedSet();
	auto active = selection.GetActiveLine();
	int previous_row = active ? active->Row : 0;
	auto& events = c.ass->Events;
	// Unlink immediately, but preserve objects referenced by listeners until selection changes.
	std::vector<std::unique_ptr<AssDialogue>> removed;
	removed.reserve(lines.size());
	if (std::ssize(lines) == row_count(*c.ass)) events.push_back(*blank_line(*c.ass).release());
	for (auto line : lines) {
		if (active && line->Row < active->Row) --previous_row;
		selected.erase(line);
		events.erase(c.ass->iterator_to(*line));
		removed.emplace_back(line);
	}
	c.ass->Commit(_("delete lines"), AssFile::COMMIT_DIAG_ADDREM);
	std::erase_if(selected, [](auto line) { return !line->Fold.isVisible(); });
	if (!selected.count(active)) {
		for (auto& candidate : events) {
			if (!candidate.Fold.isVisible() || (!selected.empty() && !selected.count(&candidate))) continue;
			active = &candidate;
			if (active->Row >= previous_row) break;
		}
		selected.insert(active);
	}
	selection.SetSelectionAndActive(std::move(selected), active);
	return {{"deleted", lines.size()}, {"total_rows", row_count(*c.ass)}, {"active_row", active->Row + 1}};
}
}

void add_line_tools(Tools& tools) {
	auto row = integer("One-based document row, including folded lines", 1);
	auto rows = arrayOf(row);
	auto plain = boolean("Also return plain_text without ASS tags, comments or drawings");
	Object page{
		{"start_row", integer("First row, inclusive (default 1)", 1)}, {"end_row", integer("Last row, inclusive", 1)},
		{"limit", integer("Page size (default 50)", 1, 500)}, {"selected_only", boolean("Only selected rows")},
		{"at_ms", integer("Timestamp in [start_ms, end_ms)")}, {"contains", str("Literal substring of raw ASS text")},
		{"style", str("Exact style name")}, {"actor", str("Exact actor")}, {"effect", str("Exact effect")}
	};
	auto query = page;
	query["include_plain_text"] = plain;
	query["comment"] = boolean("True for comments, false for dialogues");
	tools.push_back({"list_lines", "Read subtitle rows in document order. Filters are combined and case-sensitive. Continue with start_row = next_row until null.",
		Access::Read, schema(query), list_lines});
	page["min_duration_ms"] = integer("Minimum duration (default 500 ms)", 0, max_time);
	page["max_duration_ms"] = integer("Maximum duration (default 7000 ms)", 1, max_time);
	page["max_cps"] = integer("Maximum characters per second excluding tags, drawings and spaces (default 20)", 1);
	tools.push_back({"check_subtitles", "Check a page of non-comment rows for invalid timing, duration, missing styles, empty text, reading speed and overlaps with any dialogue. Continue with start_row = next_row until null.",
		Access::Read, schema(page), check_subtitles});
	tools.push_back({"get_lines", "Read specific rows in the requested order, including raw ASS text, metadata, selection and timing in ms.",
		Access::Read, schema({{"rows", rows}, {"include_plain_text", plain}}, {"rows"}), get_lines});
	tools.push_back({"inspect_line", "Parse a row into text, comments, drawings, override tags and karaoke syllables. Includes unscaled text size where available.",
		Access::Read, schema({{"row", row}}, {"row"}), inspect_line});
	if (text_to_shape::Available())
		tools.push_back({"text_to_drawing", "Preview text as ASS drawing strings at the current frame. Each string represents a separate subtitle line.",
			Access::Read, schema({{"row", row}}, {"row"}), text_to_drawing});
	tools.push_back({"edit_tags", "Set one override in the first block on each row using Aegisub visual tool rules. Omit value to remove that tag from all blocks.",
		Access::Edit, schema({{"rows", rows}, {"tag", str("ASS tag including backslash, e.g. \\pos")},
			{"value", str("Tag value, e.g. (320,180)")}}, {"rows", "tag"}), edit_tags});
	auto syllable = schema({{"text", str("ASS text without karaoke tags")}, {"duration_ms", integer("Multiple of 10 ms", 0, max_time)},
		{"tag", Object{{"type", "string"}, {"enum", Array{"\\k", "\\kf", "\\ko"}}}}}, {"text", "duration_ms"});
	tools.push_back({"set_karaoke", "Replace row text with timed syllables, preserving line start and end. The default syllable tag is \\k.",
		Access::Edit, schema({{"row", row}, {"syllables", arrayOf(std::move(syllable))}}, {"row", "syllables"}), set_karaoke});
	tools.push_back({"set_selection", "Select visible rows. active_row defaults to the first requested row.",
		Access::Edit, schema({{"rows", rows}, {"active_row", row}}, {"rows"}), set_selection});
	Object fields{
		{"text", str("Raw ASS text. Use \\N for a hard line break.")}, {"style", str("Existing style name")},
		{"start_ms", integer("Inclusive start in ms", 0, max_time)}, {"end_ms", integer("Exclusive end in ms", 0, max_time)},
		{"actor", str("Actor")}, {"effect", str("Effect")}, {"layer", integer("Layer", 0, 999)},
		{"comment", boolean("Mark as a comment")}, {"margin_left", integer("Left margin", -9999, 99999)},
		{"margin_right", integer("Right margin", -9999, 99999)}, {"margin_vertical", integer("Vertical margin", -9999, 99999)}
	};
	tools.push_back({"insert_lines", "Insert timed lines before a row or append by default. Times use ASS 10 ms precision. Selects inserted rows when visible.",
		Access::Edit, schema({{"before_row", row}, {"lines", arrayOf(schema(fields, {"text", "start_ms", "end_ms"}))}}, {"lines"}), insert_lines});
	fields["row"] = row;
	fields["expected_id"] = integer("Optional id from list_lines or get_lines to guard against reordered rows", 1);
	tools.push_back({"update_lines", "Patch only supplied fields of distinct rows in one undo step. Times use ASS 10 ms precision.",
		Access::Edit, schema({{"lines", arrayOf(schema(fields, {"row"}))}}, {"lines"}), update_lines});
	tools.push_back({"delete_lines", "Remove exactly the specified rows. Deleting all rows leaves one blank line.",
		Access::Edit, schema({{"rows", rows}}, {"rows"}), delete_lines});
	auto preview = boolean("Return proposed timing changes without editing (default false)");
	tools.push_back({"shift_times", "Shift starts, ends or both (default) by exactly one of delta_ms or delta_frames. Invalid ranges reject the entire edit.",
		Access::Edit, schema({{"rows", rows}, {"preview", preview}, {"delta_ms", integer("Signed offset in ms (ASS precision 10 ms)", -max_time, max_time)},
			{"delta_frames", integer("Signed frame shift using project timecodes, including VFR", -max_frame, max_frame)},
			{"which", Object{{"type", "string"}, {"enum", Array{"start", "end", "both"}}}}}, {"rows"}), shift_times});
	tools.push_back({"retime_lines", "Correct offset and drift by mapping two increasing source times to target times. Linearly extrapolates outside the anchors. Only changes line start and end times.",
		Access::Edit, schema({{"rows", rows}, {"preview", preview},
			{"source_start_ms", integer("First subtitle anchor", 0, max_time)}, {"source_end_ms", integer("Second subtitle anchor", 0, max_time)},
			{"target_start_ms", integer("First target anchor", 0, max_time)}, {"target_end_ms", integer("Second target anchor", 0, max_time)}},
			{"rows", "source_start_ms", "source_end_ms", "target_start_ms", "target_end_ms"}), retime_lines});
	tools.push_back({"process_timing", "Post-process specified dialogue rows in time order. Add leads, close short gaps/overlaps, then snap to keyframes. Comments and other rows are ignored. Omitted thresholds disable each operation.",
		Access::Edit, schema({{"rows", rows}, {"preview", preview},
			{"lead_in_ms", integer("Extend starts earlier", 0, max_time)}, {"lead_out_ms", integer("Extend ends later", 0, max_time)},
			{"max_gap_ms", integer("Largest gap to close", 0, max_time)}, {"max_overlap_ms", integer("Largest overlap to remove", 0, max_time)},
			{"bias_percent", integer("0 moves only the next start, 100 only the previous end (default 50)", 0, 100)},
			{"snap_start_ms", integer("Maximum start distance from a keyframe cut", 0, max_time)},
			{"snap_end_ms", integer("Maximum end distance from a keyframe cut", 0, max_time)}}, {"rows"}), process_timing});
	tools.push_back({"replace_text", "Replace all case-sensitive literal matches in the raw ASS text of specific rows, including tags.",
		Access::Edit, schema({{"rows", rows}, {"find", str("Non-empty search text")}, {"replace", str("Literal replacement")}},
			{"rows", "find", "replace"}), replace_text});
}
}
