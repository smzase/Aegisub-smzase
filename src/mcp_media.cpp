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
	wxImage image = mode == "subtitles" ? GetImageWithAlpha(c.project->VideoProvider()->GetSubtitles(ms))
	                                    : GetImage(*c.videoController->GetFrame(frame, mode == "raw"));
	int edge = get_int(args, "max_size", 960);
	double scale = double(edge) / std::max(image.GetWidth(), image.GetHeight());
	if (scale < 1)
		image.Rescale(std::max(1, int(std::round(image.GetWidth() * scale))),
		              std::max(1, int(std::round(image.GetHeight() * scale))), wxIMAGE_QUALITY_HIGH);

	wxMemoryOutputStream png;
	image.SetOption(wxIMAGE_OPTION_PNG_COMPRESSION_LEVEL, 1);
	if (!image.SaveFile(png, wxBITMAP_TYPE_PNG)) throw std::invalid_argument("Could not encode video frame");
	return {{"frame", frame}, {"time_ms", ms}, {"mode", mode}, {"width", image.GetWidth()}, {"height", image.GetHeight()},
	        {"mediaContent", media_content("image", "image/png", png.GetOutputStreamBuffer()->GetBufferStart(), png.GetSize())}};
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
	agi::SaveAudioClip(clip.source, path, clip.range.begin(), clip.range.end());
	return {{"path", path.string()}, {"start_ms", clip.range.begin()}, {"end_ms", clip.range.end()}};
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
	tools.push_back({"get_audio_waveform", "Measure absolute peaks (0-32768 across channels) for subtitle timing. Max 30 s or 8 million samples.",
		Access::Read, schema(wave, {"start_ms", "end_ms"}), waveform});
	tools.push_back({"get_audio_clip", "Read a short segment of the loaded audio as a PCM WAV audio block. Max 30 s or 8 million samples.",
		Access::Read, schema(audio, {"start_ms", "end_ms"}), audio_clip});
	tools.push_back({"export_audio_clip", "Save a short segment of the loaded audio as a new WAV file. Max 30 s or 8 million samples.",
		Access::Files, schema(clip, {"path", "start_ms", "end_ms"}), export_audio_clip});
	tools.push_back({"seek_video", "Seek to frame or time_ms, preserving playback state.", Access::Edit, schema(position), seek});
	tools.push_back({"control_playback", "Play the video, play the active subtitle line, or stop both video and audio.", Access::Edit,
		schema({{"action", Object{{"type", "string"}, {"enum", Array{"play", "play_line", "stop"}}}}}, {"action"}), playback});
	tools.push_back({"play_audio", "Stop video and play an audio range in milliseconds.",
		Access::Edit, schema(audio, {"start_ms", "end_ms"}), play_audio});
}
}
