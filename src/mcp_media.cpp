#include "mcp_tools.h"

#include "ass_dialogue.h"
#include "async_video_provider.h"
#include "audio_controller.h"
#include "include/aegisub/context.h"
#include "project.h"
#include "selection_controller.h"
#include "time_range.h"
#include "video_controller.h"
#include "video_frame.h"

#include <libaegisub/audio/provider.h>

#include <wx/base64.h>
#include <wx/image.h>
#include <wx/imagpng.h>
#include <wx/mstream.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <sstream>
#include <stdexcept>

namespace mcp {
namespace {
int64_t duration_ms(agi::AudioProvider const& audio) {
	return (audio.GetNumSampleFrames() * 1000 + audio.GetSampleRate() - 1) / audio.GetSampleRate();
}

Object media_info(agi::Context& c, Object const&) {
	auto const& project = *c.project;
	auto const& tc = project.Timecodes();
	Object info{{"video", nullptr}, {"audio", nullptr}, {"timecodes", nullptr},
	            {"keyframe_count", project.Keyframes().size()}, {"external_keyframes", project.CanCloseKeyframes()}};
	if (tc.IsLoaded())
		info["timecodes"] = Object{{"fps", tc.FPS()}, {"vfr", tc.IsVFR()}, {"external", project.CanCloseTimecodes()}};
	if (auto video = project.VideoProvider()) {
		auto frame = c.videoController->GetFrameN();
		info["video"] = Object{
			{"path", project.VideoName().string()}, {"decoder", video->GetDecoderName()},
			{"track", project.VideoTrack() < 0 ? Value(nullptr) : Value(project.VideoTrack())},
			{"width", video->GetWidth()}, {"height", video->GetHeight()},
			{"display_aspect_ratio", c.videoController->GetAspectRatioValue()},
			{"frame_count", video->GetFrameCount()}, {"duration_ms", tc.TimeAtFrame(video->GetFrameCount())},
			{"frame", frame}, {"time_ms", tc.TimeAtFrame(frame)}, {"playing", c.videoController->IsPlaying()},
			{"has_audio", video->HasAudio()}, {"can_load_embedded_subtitles", project.CanLoadSubtitlesFromVideo()}
		};
	}
	if (auto audio = project.AudioProvider()) {
		auto range = c.audioController->GetPrimaryPlaybackRange();
		info["audio"] = Object{
			{"path", project.AudioName().string()}, {"sample_rate", audio->GetSampleRate()},
			{"track", project.AudioTrack() < 0 ? Value(nullptr) : Value(project.AudioTrack())},
			{"channels", audio->GetChannels()}, {"duration_ms", duration_ms(*audio)},
			{"playing", c.audioController->IsPlaying()}, {"time_ms", c.audioController->GetPlaybackPosition()},
			{"selection_start_ms", range.begin()}, {"selection_end_ms", range.end()}
		};
	}
	return info;
}

int target_frame(agi::Context& c, Object const& args, bool require_video = true) {
	auto video = c.project->VideoProvider();
	if (require_video && !video) throw std::invalid_argument("No video loaded");
	auto const& tc = c.project->Timecodes();
	if (!tc.IsLoaded()) throw std::invalid_argument("No video or timecodes loaded");
	if (args.if_contains("frame") && args.if_contains("time_ms"))
		throw std::invalid_argument("Supply either frame or time_ms");

	// Bound extrapolation without a video. Framerate uses int64_t for frames * 1000 * 10^9.
	constexpr int max_extrapolated_frames = 9000000;
	int frame = get_int(args, "frame", c.videoController->GetFrameN());
	if (args.if_contains("time_ms")) {
		int ms = get_int(args, "time_ms");
		if (video && ms >= tc.TimeAtFrame(video->GetFrameCount())) throw std::invalid_argument("Time outside the video");
		if (!video && ms * tc.FPS() / 1000 > max_extrapolated_frames)
			throw std::invalid_argument("Time exceeds timecode extrapolation limit");
		frame = tc.FrameAtTime(ms);
	}
	if (video && (frame < 0 || frame >= video->GetFrameCount())) throw std::invalid_argument("Frame outside the video");
	if (!video && frame > max_extrapolated_frames) throw std::invalid_argument("Frame exceeds timecode extrapolation limit");
	return frame;
}

Object convert_time(agi::Context& c, Object const& args) {
	if (args.size() != 1) throw std::invalid_argument("Supply exactly one of frame or time_ms");
	int frame = target_frame(c, args, false);
	auto const& tc = c.project->Timecodes();
	if (args.if_contains("frame")) {
		return {{"frame", frame}, {"time_ms", tc.TimeAtFrame(frame)},
		        {"start_ms", tc.TimeAtFrame(frame, agi::vfr::START)}, {"end_ms", tc.TimeAtFrame(frame, agi::vfr::END)}};
	}
	int ms = get_int(args, "time_ms");
	return {{"time_ms", ms}, {"frame", frame},
	        {"start_frame", tc.FrameAtTime(ms, agi::vfr::START)}, {"end_frame", tc.FrameAtTime(ms, agi::vfr::END)}};
}

Object keyframes(agi::Context& c, Object const& args) {
	auto const& frames = c.project->Keyframes();
	size_t offset = get_int(args, "offset");
	size_t end = std::min(frames.size(), offset + get_int(args, "limit", 100));
	Array page;
	for (size_t i = offset; i < end; ++i)
		page.push_back(frames[i]);
	return {{"keyframes", std::move(page)}, {"offset", offset}, {"total", frames.size()}};
}

Object media_content(char const *type, char const *mime, void const *bytes, size_t size) {
	json::string data(wxBase64EncodedSize(size), '\0');
	wxBase64Encode(data.data(), data.size(), bytes, size);
	return {{"type", type}, {"mimeType", mime}, {"data", std::move(data)}};
}

Object video_frame(agi::Context& c, Object const& args) {
	int frame = target_frame(c, args);
	int ms = c.videoController->TimeAtFrame(frame);
	auto mode = get_string(args, "mode", "composited");
	agi::fs::path path;
	if (args.contains("path")) {
		path = output_path(get_string(args, "path"));
		if (!agi::fs::HasExtension(path, "png")) throw std::invalid_argument("Expected a new .png output file");
	}
	wxImage image = mode == "subtitles" ? GetImageWithAlpha(c.project->VideoProvider()->GetSubtitles(ms))
	                                    : GetImage(*c.videoController->GetFrame(frame, mode == "raw"));
	int source_edge = std::max(image.GetWidth(), image.GetHeight());
	int edge = get_int(args, "max_size", path.empty() ? 960 : source_edge);
	double scale = double(edge) / source_edge;
	if (scale < 1)
		image.Rescale(std::max(1, int(std::round(image.GetWidth() * scale))),
		              std::max(1, int(std::round(image.GetHeight() * scale))), wxIMAGE_QUALITY_HIGH);

	wxMemoryOutputStream png;
	image.SetOption(wxIMAGE_OPTION_PNG_COMPRESSION_LEVEL, 1);
	if (!wxPNGHandler().SaveFile(&image, png, false)) throw std::invalid_argument("Could not encode video frame");
	Object result{{"frame", frame}, {"time_ms", ms}, {"mode", mode}, {"width", image.GetWidth()}, {"height", image.GetHeight()}};
	auto data = static_cast<char const *>(png.GetOutputStreamBuffer()->GetBufferStart());
	if (path.empty())
		result["mediaContent"] = media_content("image", "image/png", data, png.GetSize());
	else {
		result["path"] = path.string();
		write_new_file(path, {data, png.GetSize()});
	}
	return result;
}

Object subtitle_bounds(agi::Context& c, Object const& args) {
	int frame = target_frame(c, args);
	int ms = c.videoController->TimeAtFrame(frame);
	auto layer = c.project->VideoProvider()->GetSubtitles(ms);
	int threshold = get_int(args, "min_alpha", 1);
	int left = layer.width, top = layer.height, right = -1, bottom = -1;
	int pixels = 0;
	for (int y = 0; y < layer.height; ++y) {
		auto row = layer.data.data() + (layer.flipped ? layer.height - 1 - y : y) * layer.pitch;
		for (int x = 0; x < layer.width; ++x) {
			if (row[x * 4 + 3] < threshold) continue;
			left = std::min(left, x);
			right = std::max(right, x);
			top = std::min(top, y);
			bottom = y;
			++pixels;
		}
	}
	Object result{{"frame", frame}, {"time_ms", ms}, {"width", layer.width}, {"height", layer.height},
	              {"visible_pixels", pixels}, {"bounds", nullptr}};
	if (pixels) {
		result["bounds"] = Object{{"x", left}, {"y", top}, {"width", right - left + 1}, {"height", bottom - top + 1}};
		result["margins"] = Object{{"left", left}, {"top", top}, {"right", layer.width - right - 1}, {"bottom", layer.height - bottom - 1}};
	}
	return result;
}

TimeRange audio_range(agi::Context& c, Object const& args) {
	auto audio = c.project->AudioProvider();
	if (!audio) throw std::invalid_argument("No audio loaded");
	int start = get_int(args, "start_ms"), end = get_int(args, "end_ms");
	if (start >= end || end > duration_ms(*audio))
		throw std::invalid_argument("Expected 0 <= start_ms < end_ms <= audio duration");
	return {start, end};
}

struct AudioWindow {
	TimeRange range;
	agi::AudioProvider& source;
	int64_t first;
	int64_t last;
};

AudioWindow decoded_audio(agi::Context& c, Object const& args) {
	auto range = audio_range(c, args);
	auto audio = c.project->AudioProvider();
	int rate = audio->GetSampleRate(), channels = audio->GetChannels();
	auto start = (int64_t(range.begin()) * rate + 999) / 1000;
	auto end = std::min(audio->GetNumSampleFrames(), (int64_t(range.end()) * rate + 999) / 1000);
	if (range.length() > 30000 || (end - start) * channels > 8000000)
		throw std::invalid_argument("Request a shorter audio range (max 30 s or 8 million samples)");
	if (audio->GetBytesPerSample() != 2 || audio->AreSamplesFloat())
		throw std::invalid_argument("Expected 16-bit PCM audio");
	if (end > audio->GetDecodedSampleFrames()) throw std::invalid_argument("Audio is still being decoded");
	return {range, *audio, start, end};
}

Object audio_clip(agi::Context& c, Object const& args) {
	auto clip = decoded_audio(c, args);
	auto& audio = clip.source;
	std::ostringstream wav;
	agi::WriteAudioClip(audio, wav, clip.range.begin(), clip.range.end());
	return {{"start_ms", clip.range.begin()}, {"end_ms", clip.range.end()},
	        {"sample_rate", audio.GetSampleRate()}, {"channels", audio.GetChannels()},
	        {"mediaContent", media_content("audio", "audio/wav", wav.view().data(), wav.view().size())}};
}

Object export_audio_clip(agi::Context& c, Object const& args) {
	auto clip = decoded_audio(c, args);
	auto path = output_path(get_string(args, "path"));
	if (!agi::fs::HasExtension(path, "wav")) throw std::invalid_argument("Expected a .wav output file");
	std::ostringstream wav;
	agi::WriteAudioClip(clip.source, wav, clip.range.begin(), clip.range.end());
	write_new_file(path, wav.view());
	return {{"path", path.string()}, {"start_ms", clip.range.begin()}, {"end_ms", clip.range.end()}};
}

Object detect_silence(agi::Context& c, Object const& args) {
	auto [range, audio, start, end] = decoded_audio(c, args);
	int threshold = get_int(args, "threshold_db", -45);
	double level = 32768 * std::pow(10., threshold / 20.);
	int minimum = get_int(args, "min_duration_ms", 150);
	int rate = audio.GetSampleRate(), channels = audio.GetChannels();
	std::vector<int16_t> samples((end - start) * channels);
	audio.GetAudio(samples.data(), start, end - start);
	Array intervals;
	int quiet_start = range.begin();
	auto finish = [&](int ms) {
		if (ms - quiet_start >= minimum)
			intervals.emplace_back(Object{{"start_ms", quiet_start}, {"end_ms", ms}});
	};
	// Compute RMS in 10 ms windows. Round each endpoint separately for rates
	// that do not have an integral number of samples per millisecond.
	int64_t first = start;
	for (int ms = range.begin(); ms < range.end();) {
		int next = ms + std::min(10, range.end() - ms);
		auto last = std::min(end, (int64_t(next) * rate + 999) / 1000);
		int64_t energy = 0;
		for (auto i = (first - start) * channels; i < (last - start) * channels; ++i)
			energy += int64_t(samples[i]) * samples[i];
		if (energy > level * level * (last - first) * channels) {
			finish(ms);
			quiet_start = next;
		}
		first = last;
		ms = next;
	}
	finish(range.end());
	return {{"intervals", std::move(intervals)}, {"threshold_db", threshold}, {"min_duration_ms", minimum}};
}

Object waveform(agi::Context& c, Object const& args) {
	auto [range, audio, start, end] = decoded_audio(c, args);
	int channels = audio.GetChannels();
	int bins = std::min(get_int(args, "bins", 128), int(end - start));
	std::vector<int16_t> samples((end - start) * channels);
	audio.GetAudio(samples.data(), start, end - start);
	Array peaks;
	for (int bin = 0; bin < bins; ++bin) {
		auto first = (end - start) * bin / bins * channels;
		auto last = (end - start) * (bin + 1) / bins * channels;
		int peak = 0;
		for (auto i = first; i < last; ++i)
			peak = std::max(peak, std::abs(int(samples[i])));
		peaks.push_back(peak);
	}
	return {{"start_ms", range.begin()}, {"end_ms", range.end()}, {"bins", bins}, {"peaks", std::move(peaks)}};
}

Object seek(agi::Context& c, Object const& args) {
	if (args.empty()) throw std::invalid_argument("Supply frame or time_ms");
	int frame = target_frame(c, args);
	c.videoController->JumpToFrame(frame);
	return {{"frame", frame}, {"time_ms", c.videoController->TimeAtFrame(frame)}};
}

Object playback(agi::Context& c, Object const& args) {
	auto action = get_string(args, "action");
	if (action == "stop") {
		c.videoController->Stop();
		c.audioController->Stop();
	}
	else {
		auto video = c.project->VideoProvider();
		if (!video) throw std::invalid_argument("No video loaded");
		if (action == "play_line") {
			auto line = c.selectionController->GetActiveLine();
			if (!line || line->End <= line->Start)
				throw std::invalid_argument("Select a line with positive duration");
			if (line->End > c.videoController->TimeAtFrame(video->GetFrameCount()))
				throw std::invalid_argument("Active subtitle extends beyond the video");
			c.videoController->PlayLine();
		}
		else if (!c.videoController->IsPlaying())
			c.videoController->Play();
	}
	return {{"video_playing", c.videoController->IsPlaying()}, {"audio_playing", c.audioController->IsPlaying()}};
}

Object play_audio(agi::Context& c, Object const& args) {
	auto range = audio_range(c, args);
	c.videoController->Stop();
	c.audioController->PlayRange(range);
	if (!c.audioController->IsPlaying()) throw std::invalid_argument("Audio player unavailable");
	return {{"start_ms", range.begin()}, {"end_ms", range.end()}};
}
}

void add_media_tools(Tools& tools) {
	Object position{{"frame", integer("Zero-based frame")}, {"time_ms", integer("Timestamp in ms", 0, std::numeric_limits<int>::max() - 1)}};
	Object preview = position;
	preview["mode"] = Object{{"type", "string"}, {"enum", Array{"composited", "raw", "subtitles"}}};
	preview["max_size"] = integer("Maximum length of the longer edge in pixels (default 960)", 1, 1280);
	Object audio{{"start_ms", integer("Inclusive start")}, {"end_ms", integer("Exclusive end")}};
	Object wave = audio;
	wave["bins"] = integer("Number of equal intervals (default 128, capped at sample frame count)", 1, 512);
	Object clip = audio;
	clip["path"] = str("Absolute local path for a new .wav file");
	tools.push_back({"get_media_info", "Read video, audio, current position, playback, timecodes and keyframe metadata.",
		Access::Read, schema(), media_info});
	tools.push_back({"convert_video_time", "Supply frame or time_ms to convert using project timecodes. Includes exact position and Aegisub subtitle start/end conversions.",
		Access::Read, schema(position), convert_time});
	tools.push_back({"get_keyframes", "List zero-based keyframe numbers.", Access::Read,
		schema({{"offset", integer("Number of entries to skip")}, {"limit", integer("Page size (default 100)", 1, 1000)}}), keyframes});
	tools.push_back({"get_video_frame", "Get a PNG preview at frame, time_ms or the current position without seeking. Modes are composited (default), raw or transparent subtitles only.",
		Access::Read, schema(preview), video_frame});
	preview["max_size"] = integer("Optional longer-edge limit in pixels (default: original resolution)", 1, 16384);
	preview["path"] = str("Absolute local path for a new .png file");
	tools.push_back({"export_video_frame", "Save a composited (default), raw or transparent subtitles-only frame to PNG, without seeking.",
		Access::Files, schema(preview, {"path"}), video_frame});
	auto bounds = position;
	bounds["min_alpha"] = integer("Minimum opacity to include, from 1 (default) to 255", 1, 255);
	tools.push_back({"get_subtitle_bounds", "Measure all rendered subtitles together at a frame or time_ms in source video pixels. Returns top-left bounds and edge margins, or null bounds for an empty layer.",
		Access::Read, schema(bounds), subtitle_bounds});
	auto silence = audio;
	silence["threshold_db"] = integer("RMS threshold in dBFS (default -45)", -96, 0);
	silence["min_duration_ms"] = integer("Minimum contiguous quiet duration (default 150 ms)", 10, 30000);
	tools.push_back({"detect_silence", "Find quiet intervals across channels in 10 ms windows. Max 30 s or 8 million samples.",
		Access::Read, schema(silence, {"start_ms", "end_ms"}), detect_silence});
	tools.push_back({"get_audio_waveform", "Measure absolute peaks (0-32768 across channels) for subtitle timing. Max 30 s or 8 million samples.",
		Access::Read, schema(wave, {"start_ms", "end_ms"}), waveform});
	tools.push_back({"get_audio_clip", "Read a short segment of the loaded audio as a PCM WAV audio block. Max 30 s or 8 million samples.",
		Access::Read, schema(audio, {"start_ms", "end_ms"}), audio_clip});
	tools.push_back({"export_audio_clip", "Save a short segment of the loaded audio as a new WAV file. Max 30 s or 8 million samples.",
		Access::Files, schema(clip, {"path", "start_ms", "end_ms"}), export_audio_clip});
	tools.push_back({"seek_video", "Seek to frame or time_ms, preserving playback state.", Access::Edit, schema(position), seek});
	tools.push_back({"control_playback", "Play the video or active line with separately loaded audio, or stop both. In headless mode read the moving playhead with get_media_info and pull the current image with get_video_frame.", Access::Edit,
		schema({{"action", Object{{"type", "string"}, {"enum", Array{"play", "play_line", "stop"}}}}}, {"action"}), playback});
	tools.push_back({"play_audio", "Stop video and play an audio range in milliseconds on the host output device. Use control_playback with stop to interrupt.",
		Access::Edit, schema(audio, {"start_ms", "end_ms"}), play_audio});
}
}
