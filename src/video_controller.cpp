// Copyright (c) 2005-2007, Rodrigo Braz Monteiro
// All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are met:
//
//   * Redistributions of source code must retain the above copyright notice,
//     this list of conditions and the following disclaimer.
//   * Redistributions in binary form must reproduce the above copyright notice,
//     this list of conditions and the following disclaimer in the documentation
//     and/or other materials provided with the distribution.
//   * Neither the name of the Aegisub Group nor the names of its contributors
//     may be used to endorse or promote products derived from this software
//     without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
// AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
// IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
// ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS BE
// LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
// CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
// SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
// INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
// CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
// ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
// POSSIBILITY OF SUCH DAMAGE.
//
// Aegisub Project http://www.aegisub.org/

#include "video_controller.h"

#include "ass_dialogue.h"
#include "ass_file.h"
#include "audio_controller.h"
#include "compat.h"
#include "format.h"
#include "include/aegisub/audio_player.h"
#include "include/aegisub/context.h"
#include "options.h"
#include "project.h"
#include "selection_controller.h"
#include "time_range.h"
#include "async_video_provider.h"
#include "utils.h"
#include "video_frame.h"

#include <libaegisub/ass/time.h>
#include <libaegisub/log.h>

#include <algorithm>
#include <stdexcept>

#include <wx/log.h>

VideoController::VideoController(agi::Context *c)
: context(c)
, playAudioOnStep(OPT_GET("Audio/Plays When Stepping Video"))
, connections(agi::signal::make_vector({
	context->ass->AddCommitListener(&VideoController::OnSubtitlesCommit, this),
	context->project->AddVideoProviderListener(&VideoController::OnNewVideoProvider, this),
	context->selectionController->AddActiveLineListener(&VideoController::OnActiveLineChanged, this),
}))
{
	if (context->headless) {
		connections.emplace_back(context->project->AddAudioProviderListener(&VideoController::Stop, this));
		connections.emplace_back(context->project->AddTimecodesListener(&VideoController::Stop, this));
		return;
	}
	Bind(EVT_VIDEO_ERROR, &VideoController::OnVideoError, this);
	Bind(EVT_SUBTITLES_ERROR, &VideoController::OnSubtitlesError, this);
	playback.emplace().Bind(wxEVT_TIMER, [this](wxTimerEvent&) { UpdatePlayback(); });
}

void VideoController::OnNewVideoProvider(AsyncVideoProvider *new_provider) {
	Stop();
	provider = new_provider;
	color_matrix = std::nullopt;
}

void VideoController::OnSubtitlesCommit(int type, const AssDialogue *changed) {
	if (!provider || type == AssFile::COMMIT_EXTRADATA) return;

	if ((type & AssFile::COMMIT_SCRIPTINFO) || type == AssFile::COMMIT_NEW) {
		auto new_matrix = context->ass->GetYCbCrMatrix();
		if (new_matrix != color_matrix) {
			color_matrix = new_matrix;
			provider->SetColorSpace(new_matrix);
		}
	}

	bool dialogue_only = type != AssFile::COMMIT_NEW && !(type & ~AssFile::COMMIT_DIAG_FULL);
	if (dialogue_only && changed && changed->Row >= 0)
		provider->UpdateSubtitles(changed);
	else
		provider->LoadSubtitles(context->ass.get(), type == AssFile::COMMIT_NEW);
}

void VideoController::OnActiveLineChanged(AssDialogue *line) {
	if (line && provider && OPT_GET("Video/Subtitle Sync")->GetBool()) {
		Stop();
		JumpToTime(line->Start);
	}
}

void VideoController::RequestFrame() {
	// A headless client renders synchronously with GetFrame, not via wx events.
	if (context->headless) return;
	context->ass->Properties.video_position = frame_n;
	provider->RequestFrame(frame_n, TimeAtFrame(frame_n));
}

void VideoController::JumpToFrame(int n) {
	if (!provider) return;

	bool was_playing = IsPlaying();
	if (was_playing)
		Stop();

	frame_n = mid(0, n, provider->GetFrameCount() - 1);
	RequestFrame();
	Seek(frame_n);

	if (was_playing)
		Play();
}

void VideoController::JumpToTime(int ms, agi::vfr::Time end) {
	JumpToFrame(FrameAtTime(ms, end));
}

void VideoController::NextFrame() {
	if (!provider || IsPlaying() || frame_n == provider->GetFrameCount())
		return;

	JumpToFrame(frame_n + 1);
	if (playAudioOnStep->GetBool())
		context->audioController->PlayRange(TimeRange(TimeAtFrame(frame_n - 1), TimeAtFrame(frame_n)));
}

void VideoController::PrevFrame() {
	if (!provider || IsPlaying() || frame_n == 0)
		return;

	JumpToFrame(frame_n - 1);
	if (playAudioOnStep->GetBool())
		context->audioController->PlayRange(TimeRange(TimeAtFrame(frame_n), TimeAtFrame(frame_n + 1)));
}

void VideoController::StartHeadlessPlayback(int first_ms, int last_ms) {
	if (last_ms <= first_ms) throw std::invalid_argument("Empty video playback range");
	try {
		context->audioController->PlayRange({first_ms, last_ms});
	}
	catch (AudioPlayerOpenError const& e) {
		// A video can still advance on a machine with no sound device.
		LOG_W("video/playback") << e.GetMessage();
	}
	start_ms = first_ms;
	headless_end_ms = last_ms;
	playback_start_time = std::chrono::steady_clock::now();
}

void VideoController::Play() {
	if (IsPlaying()) {
		Stop();
		return;
	}

	if (!provider) return;
	if (context->headless)
		return StartHeadlessPlayback(TimeAtFrame(frame_n), TimeAtFrame(provider->GetFrameCount()));

	start_ms = TimeAtFrame(frame_n);
	end_frame = provider->GetFrameCount() - 1;

	context->audioController->PlayToEnd(start_ms);

	playback_start_time = std::chrono::steady_clock::now();
	playback->Start(10);
}

void VideoController::PlayLine() {
	Stop();

	AssDialogue *curline = context->selectionController->GetActiveLine();
	if (!curline) return;
	int startFrame = FrameAtTime(curline->Start, agi::vfr::START);
	if (context->headless) {
		if (!provider) return;
		JumpToFrame(startFrame);
		return StartHeadlessPlayback(curline->Start, curline->End);
	}

	context->audioController->PlayRange(TimeRange(curline->Start, curline->End));

	// Round-trip conversion to convert start to exact
	start_ms = TimeAtFrame(startFrame);
	end_frame = FrameAtTime(curline->End, agi::vfr::END) + 1;

	JumpToFrame(startFrame);

	playback_start_time = std::chrono::steady_clock::now();
	playback->Start(10);
}

void VideoController::Stop() {
	if (IsPlaying()) {
		if (playback) playback->Stop();
		headless_end_ms = 0;
		context->audioController->Stop();
	}
}

void VideoController::UpdatePlayback() {
	if (!IsPlaying() || !provider) return;

	using namespace std::chrono;
	auto position = start_ms + duration_cast<milliseconds>(steady_clock::now() - playback_start_time).count();
	if (context->headless) {
		// Sample the clock before each request. Only get_video_frame needs to
		// decode the picture, and no worker thread has to touch project state.
		bool finished = position >= headless_end_ms;
		int target = FrameAtTime(finished ? headless_end_ms - 1 : static_cast<int>(position));
		int next_frame = std::clamp(target, frame_n, provider->GetFrameCount() - 1);
		if (next_frame != frame_n) {
			frame_n = next_frame;
			Seek(frame_n);
		}
		if (finished) Stop();
		return;
	}
	int next_frame = FrameAtTime(position);
	if (next_frame == frame_n) return;

	if (next_frame >= end_frame)
		Stop();
	else {
		frame_n = next_frame;
		RequestFrame();
		Seek(frame_n);
	}
}

double VideoController::GetARFromType(AspectRatio type) const {
	switch (type) {
		case AspectRatio::Default:    return (double)provider->GetWidth()/provider->GetHeight();
		case AspectRatio::Fullscreen: return 4.0/3.0;
		case AspectRatio::Widescreen: return 16.0/9.0;
		case AspectRatio::Cinematic:  return 2.35;
        default: throw agi::InternalError("Bad AR type");
	}
}

void VideoController::SetAspectRatio(double value) {
	ar_type = AspectRatio::Custom;
	ar_value = mid(.5, value, 5.);
	if (context->headless) return;
	context->ass->Properties.ar_mode = (int)ar_type;
	context->ass->Properties.ar_value = ar_value;
	ARChange(ar_type, ar_value);
}

void VideoController::SetAspectRatio(AspectRatio type) {
	ar_value = mid(.5, GetARFromType(type), 5.);
	ar_type = type;
	if (context->headless) return;
	context->ass->Properties.ar_mode = (int)ar_type;
	context->ass->Properties.ar_value = ar_value;
	ARChange(ar_type, ar_value);
}

int VideoController::TimeAtFrame(int frame, agi::vfr::Time type) const {
	auto const& timecodes = context->project->Timecodes();
	return timecodes.IsLoaded() ? timecodes.TimeAtFrame(frame, type) : 0;
}

int VideoController::FrameAtTime(int time, agi::vfr::Time type) const {
	auto const& timecodes = context->project->Timecodes();
	return timecodes.IsLoaded() ? timecodes.FrameAtTime(time, type) : 0;
}

std::shared_ptr<VideoFrame> VideoController::GetFrame(int frame, bool raw) const {
	double timestamp = TimeAtFrame(frame, agi::vfr::EXACT);
	return provider->GetFrame(frame, timestamp, raw);
}

void VideoController::OnVideoError(VideoProviderErrorEvent const& err) {
	wxLogError("%s",
		fmt_tl("Failed seeking video. The video file may be corrupt or incomplete.\nError message reported: %s",
		err.GetMessage()));
}

void VideoController::OnSubtitlesError(SubtitlesProviderErrorEvent const& err) {
	wxLogError("%s",
		fmt_tl("Failed rendering subtitles.\nError message reported: %s",
		err.GetMessage()));
}
