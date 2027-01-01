#include "mcp_tools.h"

#include "ass_dialogue.h"
#include "ass_file.h"
#include "async_video_provider.h"
#include "audio_controller.h"
#include "audio_provider_factory.h"
#include "command/command.h"
#include "compat.h"
#include "fold_controller.h"
#include "include/aegisub/context.h"
#include "mkv_wrap.h"
#include "project.h"
#include "selection_controller.h"
#include "subs_controller.h"
#include "subtitle_format.h"
#include "subtitle_format_txt.h"
#include "video_provider_dummy.h"
#include "video_provider_manager.h"

#include <libaegisub/charset.h>
#include <libaegisub/charset_conv.h>
#include <libaegisub/keyframe.h>

#include <algorithm>
#include <boost/algorithm/string/case_conv.hpp>
#include <filesystem>
#include <iterator>
#include <stdexcept>
#include <wx/file.h>
#ifdef _WIN32
#include <windows.h>
#endif

namespace mcp {
namespace {
Object project_info(agi::Context& c, Object const&) {
	auto& subs = *c.subsController;
	auto& project = *c.project;
	auto active = c.selectionController->GetActiveLine();
	auto const& selected = c.selectionController->GetSelectedSet();
	Array rows;
	for (auto& line : c.ass->Events) {
		if (rows.size() == selected.size() || rows.size() == 1000) break;
		if (selected.contains(&line)) rows.push_back(line.Row + 1);
	}
	return {
		{"subtitle_path", subs.FilePath().string()}, {"video_path", project.VideoName().string()},
		{"audio_path", project.AudioName().string()}, {"timecodes_path", project.TimecodesName().string()},
		{"keyframes_path", project.KeyframesName().string()}, {"modified", subs.IsModified()},
		{"can_undo", !subs.IsUndoStackEmpty()}, {"can_redo", !subs.IsRedoStackEmpty()},
		{"total_rows", c.ass->Events.empty() ? 0 : c.ass->Events.back().Row + 1},
		{"active_row", active ? Value(active->Row + 1) : Value(nullptr)},
		{"selected_count", selected.size()}, {"selected_rows", std::move(rows)}
	};
}

Object history(agi::Context& c, Object const&) {
	auto [labels, current] = c.subsController->History();
	Array entries;
	for (auto const& label : labels) entries.emplace_back(from_wx(label));
	return {{"entries", std::move(entries)}, {"current_index", current}};
}

Object undo(agi::Context& c, Object const&) {
	if (c.subsController->IsUndoStackEmpty()) throw std::invalid_argument("Nothing to undo");
	c.subsController->Undo();
	return project_info(c, {});
}

Object redo(agi::Context& c, Object const&) {
	if (c.subsController->IsRedoStackEmpty()) throw std::invalid_argument("Nothing to redo");
	c.subsController->Redo();
	return project_info(c, {});
}

Object jump_to_history(agi::Context& c, Object const& args) {
	int index = get_int(args, "index");
	if (index >= std::ssize(c.subsController->History().first)) throw std::invalid_argument("Invalid history index");
	c.subsController->JumpToHistory(index);
	return project_info(c, {});
}

Object list_folds(agi::Context& c, Object const& args) {
	Array folds;
	int offset = get_int(args, "offset"), limit = get_int(args, "limit", 100), total = 0;
	for (auto const& line : c.ass->Events) {
		if (!line.Fold.hasFold() || line.Fold.isEnd()) continue;
		++total;
		if (total <= offset || std::ssize(folds) >= limit) continue;
		folds.emplace_back(Object{{"name", c.foldController->GetName(line)}, {"start_row", line.Row + 1},
			{"end_row", line.Fold.getCounterpart()->Row + 1}, {"collapsed", line.Fold.isFolded()}});
	}
	return {{"folds", std::move(folds)}, {"offset", offset}, {"total", total}};
}

Object create_fold(agi::Context& c, Object const& args) {
	auto rows = c.selectionController->GetSortedSelection();
	if (rows.size() < 2 || !rows.front()->Fold.isVisible())
		throw std::invalid_argument("Select at least two rows starting with a visible row");
	bool collapsed = get_bool(args, "collapsed", true);
	if (!c.foldController->AddFold(*rows.front(), *rows.back(), collapsed, get_string(args, "name")))
		throw std::invalid_argument("Selection conflicts with an existing fold");
	if (collapsed) c.selectionController->SetSelectionAndActive({rows.front()}, rows.front());
	return {{"start_row", rows.front()->Row + 1}, {"end_row", rows.back()->Row + 1}, {"collapsed", collapsed}};
}

// Only commands that act directly on the current document or selection.
constexpr std::string_view commands[] = {
	"subtitle/select/all", "subtitle/select/visible", "grid/line/next", "grid/line/prev", "grid/line/next/create",
	"subtitle/insert/after", "subtitle/insert/before", "subtitle/insert/after/videotime", "subtitle/insert/before/videotime",
	"grid/move/up", "grid/move/down", "grid/swap",
	"grid/sort/start", "grid/sort/end", "grid/sort/style", "grid/sort/actor", "grid/sort/layer", "grid/sort/effect",
	"grid/sort/text", "grid/sort/text_stripped", "grid/sort/start/selected", "grid/sort/end/selected",
	"grid/sort/style/selected", "grid/sort/actor/selected", "grid/sort/layer/selected", "grid/sort/effect/selected",
	"grid/sort/text/selected", "grid/sort/text_stripped/selected",
	"grid/fold/open", "grid/fold/close", "grid/fold/toggle", "grid/fold/clear",
	"grid/fold/open_all", "grid/fold/close_all", "grid/fold/clear_all",
	"edit/line/duplicate", "edit/line/split/before", "edit/line/split/after", "edit/line/split/by_karaoke",
	"edit/clear", "edit/clear/text", "edit/revert", "edit/line/recombine",
	"edit/line/join/as_karaoke", "edit/line/join/concatenate", "edit/line/join/keep_first",
	"time/continuous/start", "time/continuous/end", "time/frame/current",
	"time/snap/start_video", "time/snap/end_video", "time/snap/scene",
	"video/frame/next", "video/frame/prev", "video/frame/next/keyframe", "video/frame/prev/keyframe",
	"video/frame/next/boundary", "video/frame/prev/boundary", "video/frame/next/large", "video/frame/prev/large",
	"video/jump/start", "video/jump/end"
};

// These act on pending audio timing markers, which exist only with audio loaded.
constexpr std::string_view timing_commands[] = {
	"audio/commit/stay", "audio/commit/next", "audio/commit/default", "audio/commit",
	"audio/play/line", "audio/play/selection", "audio/play/selection/before", "audio/play/selection/after",
	"audio/play/selection/begin", "audio/play/selection/end", "audio/play/to_end",
	"time/lead/in", "time/lead/out", "time/lead/both", "time/length/increase", "time/length/decrease",
	"time/length/increase/shift", "time/length/decrease/shift", "time/start/increase", "time/start/decrease",
	"time/next", "time/prev"
};

Object list_commands(agi::Context& c, Object const&) {
	Array result;
	auto add = [&](std::string_view name, bool available) {
		auto command = cmd::get(name);
		result.emplace_back(Object{{"name", name}, {"description", from_wx(command->StrHelp())},
			{"enabled", available && command->Validate(&c)}});
	};
	for (auto name : commands) add(name, true);
	for (auto name : timing_commands) add(name, c.audioController->GetTimingController() != nullptr);
	return {{"commands", std::move(result)}};
}

Object run_command(agi::Context& c, Object const& args) {
	auto name = get_string(args, "name");
	bool timing = std::ranges::find(timing_commands, name) != std::end(timing_commands);
	if (!timing && std::ranges::find(commands, name) == std::end(commands))
		throw std::invalid_argument("Command not available through MCP. Use list_commands");
	if (timing && !c.audioController->GetTimingController())
		throw std::invalid_argument("Load audio before using audio timing commands");
	auto command = cmd::get(name);
	if (!command->Validate(&c)) throw std::invalid_argument("Command disabled for this project or selection");
	(*command)(&c);
	return project_info(c, {});
}

Object create_dummy_video(agi::Context& c, Object const& args) {
	int width = get_int(args, "width", 1280), height = get_int(args, "height", 720);
	int frames = get_int(args, "frames", 600);
	auto fps = args.if_contains("fps") ? json::serialize(args.at("fps")) : "24";
	auto name = DummyVideoProvider::MakeFilename(fps, frames, width, height,
	                                             agi::Color(64, 64, 64), get_bool(args, "checkerboard"));
	c.project->LoadVideo(name, false);
	return {{"width", width}, {"height", height}, {"frames", frames}, {"fps", c.project->Timecodes().FPS()}};
}

}

agi::fs::path local_path(std::string const& input) {
	agi::fs::path path(input);
	path.make_preferred();
	if (!path.is_absolute() || !path.has_filename() || input.starts_with("//"))
		throw std::invalid_argument("Expected an absolute local file path");
#ifdef _WIN32
	if (path.root_name().native().size() != 2 || input.find(':', 2) != std::string::npos ||
	    GetDriveTypeW(path.root_path().c_str()) == DRIVE_REMOTE)
		throw std::invalid_argument("Expected a local drive path");
#endif
	return path;
}

namespace {
void require_saved(agi::Context& c) {
	if (c.subsController->IsModified()) throw std::invalid_argument("Save the current subtitles first");
}

bool matroska(std::string const& ext) {
	return ext == ".mkv" || ext == ".mka" || ext == ".mks";
}

bool media_format(std::string const& ext, std::string_view kind) {
	if (ext == ".avs" || ext == ".vpy" || ext == ".py" || ext == ".d2v") return false;
	auto formats = kind == "video" ? VideoProviderFactory::GetFileExtensions() : GetAudioProviderFileExtensions();
	return std::binary_search(formats.begin(), formats.end(), ext);
}

Object list_media_tracks(agi::Context&, Object const& args) {
	auto path = local_path(get_string(args, "path"));
	auto ext = boost::to_lower_copy(path.extension().string());
	if (!agi::fs::FileExists(path)) throw std::invalid_argument("File not found");
	std::vector<media::Track> tracks;
	if (media_format(ext, "video") || media_format(ext, "audio"))
		tracks = Project::ListMediaTracks(path);
	else if (!matroska(ext))
		throw std::invalid_argument("Expected a supported media file");
	if (matroska(ext)) {
		auto subtitles = MatroskaWrapper::SubtitleTracks(path);
		tracks.insert(tracks.end(), subtitles.begin(), subtitles.end());
		std::ranges::sort(tracks, {}, &media::Track::index);
	}
	Array items;
	for (auto const& track : tracks)
		items.emplace_back(Object{{"index", track.index}, {"kind", track.kind}, {"codec", track.codec},
		                          {"language", track.language}, {"title", track.title}});
	return {{"path", path.string()}, {"tracks", std::move(items)}};
}

Object open_file(agi::Context& c, Object const& args) {
	auto path = local_path(get_string(args, "path"));
	auto kind = get_string(args, "kind");
	auto ext = boost::to_lower_copy(path.extension().string());
	if (!agi::fs::FileExists(path)) throw std::invalid_argument("File not found");
	int track = get_int(args, "track", -1);
	bool embedded = kind == "subtitles" && matroska(ext);
	if (track >= 0 && !embedded && kind != "video" && kind != "audio")
		throw std::invalid_argument("track is only valid for audio, video or embedded subtitles");
	if (args.contains("encoding") && (kind != "subtitles" || embedded || ext == ".ttxt"))
		throw std::invalid_argument("encoding is only valid for ASS, SSA, SRT or TXT");
	if (kind == "subtitles") {
		require_saved(c);
		if (embedded)
			c.project->LoadSubtitlesOnly(path, "binary", track);
		else {
			if (ext != ".ass" && ext != ".ssa" && ext != ".srt" && ext != ".ttxt" && ext != ".txt")
				throw std::invalid_argument("Expected ASS, SSA, SRT, TTXT, TXT or Matroska subtitles");
			auto encoding = args.contains("encoding") ? get_string(args, "encoding") : agi::charset::Detect(path);
			if (encoding.empty() || encoding == "binary" || !agi::charset::IsConversionSupported(encoding.c_str(), "UTF-8"))
				throw std::invalid_argument("Unknown subtitle encoding");
			c.project->LoadSubtitlesOnly(path, encoding);
		}
	}
	else if (kind == "video" || kind == "audio") {
		if (!media_format(ext, kind))
			throw std::invalid_argument("Expected a supported media file, excluding scripts and project files");
		if (kind == "video") c.project->LoadVideo(path, false, track);
		else c.project->LoadAudio(path, false, track);
	}
	else if (kind == "timecodes") c.project->LoadTimecodes(path, false);
	else if (kind == "keyframes") c.project->LoadKeyframes(path, false);
	return project_info(c, {});
}

Object close_file(agi::Context& c, Object const& args) {
	auto kind = get_string(args, "kind");
	if (kind == "subtitles") {
		require_saved(c);
		c.project->CloseSubtitles(false);
	}
	else if (kind == "video") c.project->CloseVideo();
	else if (kind == "audio") c.project->CloseAudio();
	else if (kind == "timecodes") c.project->CloseTimecodes();
	else if (kind == "keyframes") c.project->CloseKeyframes();
	return project_info(c, {});
}

}

agi::fs::path output_path(std::string const& input, bool overwrite) {
	auto path = local_path(input);
	if (!agi::fs::DirectoryExists(path.parent_path())) throw std::invalid_argument("Directory not found");
	auto status = std::filesystem::symlink_status(path);
	if (!std::filesystem::exists(status)) return path;
	if (!std::filesystem::is_regular_file(status)) throw std::invalid_argument("Expected a regular file");
	if (!overwrite) throw std::invalid_argument("Output file already exists");
	return path;
}

void write_new_file(agi::fs::path const& path, std::string_view bytes) {
	wxFile file;
	if (!file.Create(to_wx(path.string()), false)) throw std::invalid_argument("Could not create output file");
	auto written = file.Write(bytes.data(), bytes.size());
	if (!file.Close() || written != bytes.size()) {
		std::error_code ignored;
		std::filesystem::remove(path, ignored);
		throw std::runtime_error("Could not write output file");
	}
}

namespace {
Object save_subtitles(agi::Context& c, Object const& args) {
	auto& subs = *c.subsController;
	auto path = output_path(get_string(args, "path", subs.FilePath().string()), get_bool(args, "overwrite"));
	bool compatible_srt = path == subs.FilePath() && agi::fs::HasExtension(path, "srt") && subs.CanSave();
	if (!agi::fs::HasExtension(path, "ass") && !compatible_srt)
		throw std::invalid_argument("Use an .ass path to save the full project, or export_file for other formats");
	subs.Save(path);
	return project_info(c, {});
}

Object export_file(agi::Context& c, Object const& args) {
	auto path = output_path(get_string(args, "path"));
	auto kind = get_string(args, "kind");
	if (kind == "subtitles") {
		if (agi::fs::HasExtension(path, "txt"))
			TXTSubtitleFormat().WriteFile(c.ass.get(), path, c.project->Timecodes(), "UTF-8");
		else if (agi::fs::HasExtension(path, "ass") || agi::fs::HasExtension(path, "ssa") || agi::fs::HasExtension(path, "srt"))
			SubtitleFormat::GetWriter(path)->ExportFile(c.ass.get(), path, c.project->Timecodes(), "UTF-8");
		else throw std::invalid_argument("Expected .ass, .ssa, .srt or .txt output");
	}
	else if (!agi::fs::HasExtension(path, "txt")) throw std::invalid_argument("Expected .txt output");
	else if (kind == "timecodes") {
		if (!c.project->Timecodes().IsLoaded()) throw std::invalid_argument("No timecodes loaded");
		auto video = c.project->VideoProvider();
		c.project->Timecodes().Save(path, video ? video->GetFrameCount() : -1);
	}
	else if (kind == "keyframes") {
		if (c.project->Keyframes().empty()) throw std::invalid_argument("No keyframes loaded");
		agi::keyframe::Save(path, c.project->Keyframes());
	}
	return {{"path", path.string()}};
}
}

void add_project_tools(Tools& tools) {
	tools.push_back({"get_project_info", "Get file paths, modified status, undo availability and one-based selection (first 1000 rows).",
		Access::Read, schema(), project_info});
	tools.push_back({"get_history", "Get undo and redo entries in chronological order and zero-based current_index.",
		Access::Read, schema(), history});
	tools.push_back({"undo", "Undo the last subtitle edit.", Access::Edit, schema(), undo});
	tools.push_back({"redo", "Redo the last undone subtitle edit.", Access::Edit, schema(), redo});
	tools.push_back({"jump_to_history", "Restore a subtitle history entry.", Access::Edit,
		schema({{"index", integer("Zero-based entry index from get_history")}}, {"index"}), jump_to_history});
	tools.push_back({"list_folds", "List named folds and inclusive one-based row ranges in document order.", Access::Read,
		schema({{"offset", integer("Folds to skip")}, {"limit", integer("Page size (default 100)", 1, 500)}}), list_folds});
	tools.push_back({"create_fold", "Group all rows from the first selected row through the last, inclusive.", Access::Edit,
		schema({{"name", str("Optional fold name")}, {"collapsed", boolean("Collapse the new fold (default true)")}}), create_fold});
	tools.push_back({"list_commands", "List available built-in editing commands and whether each is enabled.", Access::Read, schema(), list_commands});
	tools.push_back({"run_command", "Run an enabled command from list_commands on the current project and selection.", Access::Edit,
		schema({{"name", str("Command name, e.g. grid/sort/start or edit/line/join/concatenate")}}, {"name"}), run_command});
	tools.push_back({"create_dummy_video", "Replace video, keyframes and timecodes with a generated gray preview clip for typesetting.",
		Access::Edit, schema({{"width", integer("Width (default 1280)", 16, 4096)}, {"height", integer("Height (default 720)", 16, 4096)},
			{"frames", integer("Frame count (default 600)", 1, 1000000)}, {"checkerboard", boolean("Use a checkerboard pattern")},
			{"fps", Object{{"type", "number"}, {"minimum", 1}, {"maximum", 240}, {"description", "Frames per second (default 24)"}}}}), create_dummy_video});
	Object kind{{"type", "string"}, {"enum", Array{"subtitles", "video", "audio", "timecodes", "keyframes"}}};
	auto path = str("Absolute local file path");
	tools.push_back({"list_media_tracks", "Inspect a local file's audio, video and supported Matroska text subtitle tracks. Pass kind and index (as track) to open_file.",
		Access::Files, schema({{"path", path}}, {"path"}), list_media_tracks});
	tools.push_back({"open_file", "Open ASS/SSA/SRT/TTXT/TXT, Matroska text subtitles, media, timecodes or keyframes. Open audio separately from video. Skips linked files and rejects scripts. Save before replacing subtitles.",
		Access::Files, schema({{"kind", kind}, {"path", path}, {"track", integer("Zero-based index from list_media_tracks. Headless defaults to first matching track.")},
			{"encoding", str("Optional input character set for ASS/SSA/SRT/TXT, e.g. GB18030 (default: auto-detect)")}}, {"kind", "path"}), open_file});
	tools.push_back({"close_file", "Close one project file. Closing saved subtitles starts a blank document and clears history.",
		Access::Files, schema({{"kind", kind}}, {"kind"}), close_file});
	tools.push_back({"save_subtitles", "Save the current ASS or compatible SRT in place, or save as an ASS project. Existing files require overwrite=true.",
		Access::Files, schema({{"path", path}, {"overwrite", boolean("Allow replacing the destination file (default false)")}}), save_subtitles});
	kind["enum"] = Array{"subtitles", "timecodes", "keyframes"};
	tools.push_back({"export_file", "Export subtitles (.ass, .ssa, .srt or untimed .txt) or timecodes/keyframes (.txt) to a new file. Export may omit formatting and project metadata.",
		Access::Files, schema({{"kind", kind}, {"path", path}}, {"kind", "path"}), export_file});
}
}
