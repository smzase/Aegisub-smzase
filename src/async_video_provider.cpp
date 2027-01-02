// Copyright (c) 2013, Thomas Goyne <plorkyeran@aegisub.org>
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
//
// Aegisub Project http://www.aegisub.org/

#include "async_video_provider.h"

#include "ass_dialogue.h"
#include "ass_file.h"
#include "export_fixstyle.h"
#include "include/aegisub/subtitles_provider.h"
#include "video_frame.h"
#include "video_provider_manager.h"

#include <libaegisub/background_runner.h>
#include <libaegisub/dispatch.h>

#include <boost/gil.hpp>

#include <cstring>

void AsyncVideoProvider::LoadFullTrack() {
	if (preview_time == SUBS_FILE_ALREADY_LOADED) return;
	preview_time = NEW_SUBS_FILE;
	subs_provider->LoadSubtitles(subs.get(), -1, preview);
	preview_time = SUBS_FILE_ALREADY_LOADED;
	preload_after_preview = false;
}

std::shared_ptr<VideoFrame> AsyncVideoProvider::ProcFrame(int frame_number, double time, int opacity) {
	// Find an unused buffer to use or allocate a new one if needed
	std::shared_ptr<VideoFrame> frame;
	for (auto& buffer : buffers) {
		if (buffer.use_count() == 1) {
			frame = buffer;
			break;
		}
	}

	if (!frame) {
		frame = std::make_shared<VideoFrame>();
		buffers.push_back(frame);
	}

	try {
		source_provider->GetFrame(frame_number, *frame);
	}
	catch (VideoProviderError const& err) { throw VideoProviderErrorEvent(err); }

	if (!opacity || !subs_provider || !subs) return frame;

	try {
		// Repeated edits usually only need the frame at the edit position.
		if (preview_time == NEW_SUBS_FILE) {
			subs_provider->LoadSubtitles(subs.get(), time, preview);
			preview_time = time;
		}
		else if (preview_time != time)
			LoadFullTrack();
	}
	catch (agi::Exception const& err) { throw SubtitlesProviderErrorEvent(err.GetMessage()); }

	try {
		// Fade the complete composition, including overlapping outlines and fills.
		// Only intermediate opacity needs a copy of the original pixels.
		if (opacity < 100) unrendered = frame->data;
		subs_provider->DrawSubtitles(*frame, time / 1000.);
		if (opacity < 100) {
			for (int y = 0; y < frame->height; ++y) {
				auto *pixels = frame->data.data() + y * frame->pitch;
				auto *original = unrendered.data() + y * frame->pitch;
				if (std::memcmp(pixels, original, frame->pitch) == 0) continue;
				for (int x = 0; x < frame->pitch; ++x)
					pixels[x] = (pixels[x] * opacity + original[x] * (100 - opacity) + 50) / 100;
			}
		}
	}
	catch (agi::UserCancelException const&) { }

	return frame;
}

VideoFrame AsyncVideoProvider::GetBlankFrame(bool white) {
	VideoFrame result;
	result.width = GetWidth();
	result.height = GetHeight();
	result.pitch = result.width * 4;
	result.flipped = false;
	result.data.resize(result.pitch * result.height, white ? 255 : 0);
	return result;
}

VideoFrame AsyncVideoProvider::GetSubtitles(double time) {
	// We are looking for an RGBA image for which blending that image is equivalent
	// to blending the current frame's subtitles (however the subtitle provider does this,
	// usually by blending many separate small images with alpha).
	// To do this, draw the subtitles once on a black frame and once on a white frame
	// and solve for the color and alpha.
	VideoFrame frame_black = GetBlankFrame(false);
	VideoFrame frame_white = GetBlankFrame(true);

	worker->Sync([&] {
		if (!subs || !subs_provider) return;
		LoadFullTrack();
		subs_provider->DrawSubtitles(frame_black, time / 1000.);
		subs_provider->DrawSubtitles(frame_white, time / 1000.);
	});

	using namespace boost::gil;
	auto blackview = interleaved_view(frame_black.width, frame_black.height, (bgra8_pixel_t*) frame_black.data.data(), frame_black.width * 4);
	auto whiteview = interleaved_view(frame_white.width, frame_white.height, (bgra8_pixel_t*) frame_white.data.data(), frame_white.width * 4);

	transform_pixels(blackview, whiteview, blackview, [=](const bgra8_pixel_t black, const bgra8_pixel_t white) -> bgra8_pixel_t {
		int a = 255 - (white[0] - black[0]);

		bgra8_pixel_t ret;
		if (a == 0) {
			ret[0] = 0;
			ret[1] = 0;
			ret[2] = 0;
			ret[3] = 0;
		} else {
			ret[0] = black[0] / (a / 255.);
			ret[1] = black[1] / (a / 255.);
			ret[2] = black[2] / (a / 255.);
			ret[3] = a;
		}
		return ret;
	});

	return frame_black;
}

std::pair<int, int> AsyncVideoProvider::GetDisplayResolution() const {
	int width = GetWidth();
	int height = GetHeight();
	double sar = double(width) / double(height);

	double dar = GetDAR();
	if (dar == 0)
		dar = sar;

	return std::make_pair(
		std::round(width * std::max(1., dar / sar)),
		std::round(height * std::max(1., sar / dar))
	);
}

static std::unique_ptr<SubtitlesProvider> get_subs_provider(wxEvtHandler *evt_handler, agi::BackgroundRunner *br) {
	try {
		return SubtitlesProviderFactory::GetProvider(br);
	}
	catch (agi::Exception const& err) {
		if (!br->IsInteractive()) throw;
		evt_handler->AddPendingEvent(SubtitlesProviderErrorEvent(err.GetMessage()));
		return nullptr;
	}
}

AsyncVideoProvider::AsyncVideoProvider(agi::fs::path const& video_filename, agi::ycbcr::Header colormatrix, wxEvtHandler *parent, agi::BackgroundRunner *br, int& track)
: worker(agi::dispatch::Create())
, subs_provider(get_subs_provider(parent, br))
, source_provider(VideoProviderFactory::GetProvider(video_filename, colormatrix, br, track))
, parent(parent)
{
}

AsyncVideoProvider::~AsyncVideoProvider() {
	// Block until all currently queued jobs are complete
	worker->Sync([]{});
}

void AsyncVideoProvider::LoadSubtitles(const AssFile *new_subs, bool preload) throw() {
	uint_fast32_t req_version = ++version;

	auto copy = new AssFile(*new_subs);
	worker->Async([=, this]{
		subs.reset(copy);
		preview.clear();
		AssFixStylesFilter::ProcessSubs(subs.get());
		rows.clear();
		for (auto& line : subs->Events)
			rows.push_back(&line);
		preload_after_preview = preload;
		preview_time = NEW_SUBS_FILE;
		render_pending = true;
		ProcAsync(req_version);
	});
}

static bool affects_frame(AssDialogueBase const& before, AssDialogueBase const& after, double time) {
	auto visible = [time](AssDialogueBase const& line) {
		return !line.Comment && line.Start <= time && time < line.End;
	};
	if (!visible(before)) return visible(after);
	if (!visible(after)) return true;
	if (before.Layer != after.Layer || before.Margin != after.Margin || before.Style != after.Style ||
	    before.Effect != after.Effect || before.Text != after.Text)
		return true;

	// A timing-only edit can affect an animation even within the same frame.
	return (before.Start != after.Start || before.End != after.End) &&
	       (!after.Effect.get().empty() || after.Text.get().find('\\') != std::string::npos);
}

void AsyncVideoProvider::UpdateSubtitles(const AssDialogue *changed) throw() {
	uint_fast32_t req_version = ++version;

	worker->Async([this, req_version, copy = AssDialogueBase(*changed)]() mutable {
		auto& line = *rows.at(copy.Row);
		if (copy.Style != line.Style && !subs->GetStyle(copy.Style.get()))
			copy.Style = "Default";

		render_pending |= !preview.empty() || affects_frame(line, copy, time);
		preview.clear();
		static_cast<AssDialogueBase&>(line) = std::move(copy);
		preload_after_preview = false;
		preview_time = NEW_SUBS_FILE;
		ProcAsync(req_version);
	});
}

void AsyncVideoProvider::SetSubtitlePreview(SubtitlePreview replacements) {
	auto request = ++version;
	worker->Async([this, request, records = std::move(replacements)]() mutable {
		preview = std::move(records);
		preview_time = NEW_SUBS_FILE;
		preload_after_preview = false;
		render_pending = true;
		ProcAsync(request);
	});
}

void AsyncVideoProvider::RequestFrame(int new_frame, double new_time, int opacity) throw() {
	uint_fast32_t req_version = ++version;

	worker->Async([=, this]{
		time = new_time;
		frame_number = new_frame;
		preview_opacity = opacity;
		render_pending = true;
		ProcAsync(req_version);
	});
}

void AsyncVideoProvider::ProcAsync(uint_fast32_t req_version) {
	// Only actually produce the frame if there's no queued changes waiting
	if (req_version != version || frame_number < 0 || !render_pending) return;

	try {
		auto evt = new FrameReadyEvent(ProcFrame(frame_number, time, preview_opacity), time);
		render_pending = false;
		evt->SetEventType(EVT_FRAME_READY);
		parent->QueueEvent(evt);

		// After opening a file, let the UI show the first frame immediately
		// while this worker prepares the rest of the track for playback.
		if (preload_after_preview && preview_time >= 0 && req_version == version)
			LoadFullTrack();
	}
	catch (wxEvent const& err) {
		// Pass error back to parent thread
		parent->QueueEvent(err.Clone());
	}
	catch (agi::Exception const& err) {
		parent->QueueEvent(new SubtitlesProviderErrorEvent(err.GetMessage()));
	}
}

std::shared_ptr<VideoFrame> AsyncVideoProvider::GetFrame(int frame, double time, bool raw) {
	std::shared_ptr<VideoFrame> ret;
	worker->Sync([&]{ ret = ProcFrame(frame, time, raw ? 0 : 100); });
	return ret;
}

void AsyncVideoProvider::SetColorSpace(agi::ycbcr::Header matrix) {
	worker->Async([this, matrix]() {
		source_provider->SetColorSpace(matrix);
	});
}

wxDEFINE_EVENT(EVT_FRAME_READY, FrameReadyEvent);
wxDEFINE_EVENT(EVT_VIDEO_ERROR, VideoProviderErrorEvent);
wxDEFINE_EVENT(EVT_SUBTITLES_ERROR, SubtitlesProviderErrorEvent);

VideoProviderErrorEvent::VideoProviderErrorEvent(VideoProviderError const& err)
: agi::Exception(std::string(err.GetMessage()))
{
	SetEventType(EVT_VIDEO_ERROR);
}
SubtitlesProviderErrorEvent::SubtitlesProviderErrorEvent(std::string const& err)
: agi::Exception(std::string(err))
{
	SetEventType(EVT_SUBTITLES_ERROR);
}
