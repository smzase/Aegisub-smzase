// Copyright (c) 2009-2010, Niels Martin Hansen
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

#include "audio_controller.h"

#include "audio_provider_playback.h"
#include "audio_timing.h"
#include "include/aegisub/audio_player.h"
#include "include/aegisub/context.h"
#include "options.h"
#include "project.h"

#include <libaegisub/audio/provider.h>

#include <algorithm>

AudioController::AudioController(agi::Context *context)
: context(context)
, provider_connection(context->project->AddAudioProviderListener(&AudioController::OnAudioProvider, this))
{
	if (context->headless) return;
	Bind(wxEVT_TIMER, &AudioController::OnPlaybackTimer, this, playback_timer.emplace(this).GetId());

#ifdef wxHAS_POWER_EVENTS
	Bind(wxEVT_POWER_SUSPENDED, &AudioController::OnComputerSuspending, this);
	Bind(wxEVT_POWER_RESUME, &AudioController::OnComputerResuming, this);
#endif

	BindConnection(OPT_SUB("Audio/Player", &AudioController::OnAudioPlayerChanged, this));
}

AudioController::~AudioController()
{
	Stop();
}

void AudioController::OnPlaybackTimer(wxTimerEvent &)
{
	if (!player) return;

	int64_t pos = player->GetCurrentPosition();
	if (!player->IsPlaying() ||
		(playback_mode != PM_ToEnd && pos >= player->GetEndPosition()+200))
	{
		// The +200 is to allow the player to end the sound output cleanly,
		// otherwise a popping artifact can sometimes be heard.
		Stop();
	}
	else
	{
		AnnouncePlaybackPosition(MillisecondsFromSamples(pos));
	}
}

#ifdef wxHAS_POWER_EVENTS
void AudioController::OnComputerSuspending(wxPowerEvent &)
{
	Stop();
	player.reset();
}

void AudioController::OnComputerResuming(wxPowerEvent &)
{
	OnAudioPlayerChanged();
}
#endif

void AudioController::OnAudioPlayerChanged()
{
	if (!provider) return;

	Stop();
	player.reset();

	try
	{
		playback_provider = std::make_unique<PlaybackAudioProvider>(provider);
		player = AudioPlayerFactory::GetAudioPlayer(playback_provider.get(), context->parent);
	}
	catch (...)
	{
		/// @todo This really shouldn't be just swallowing all audio player open errors
		context->project->CloseAudio();
	}
	AnnounceAudioPlayerOpened();
}

void AudioController::OnAudioProvider(agi::AudioProvider *new_provider)
{
	Stop();
	player.reset();
	playback_provider.reset();
	provider = new_provider;
	// A background worker can decode and analyze audio without an output device.
	if (context->headless)
		SetTimingController(provider ? CreateDialogueTimingController(context) : nullptr);
	else
		OnAudioPlayerChanged();
}

void AudioController::SetTimingController(std::unique_ptr<AudioTimingController> new_controller)
{
	timing_controller = std::move(new_controller);
	if (timing_controller)
		timing_controller_connection = timing_controller->AddUpdatedPrimaryRangeListener(&AudioController::OnTimingControllerUpdatedPrimaryRange, this);
	else
		timing_controller_connection = agi::signal::Connection();

	AnnounceTimingControllerChanged();
}

void AudioController::OnTimingControllerUpdatedPrimaryRange()
{
	if (playback_mode == PM_PrimaryRange)
		player->SetEndPosition(SamplesFromMilliseconds(timing_controller->GetPrimaryPlaybackRange().end()));
}

void AudioController::StartPlayback(int start_ms, int64_t end_sample, double speed, PlaybackMode mode)
{
	if (!player) return;
	auto start = SamplesFromMilliseconds(start_ms);
	end_sample = std::min(end_sample, provider->GetNumSampleFrames());
	if (start >= end_sample) return Stop();
	auto count = playback_provider->Prepare(start, end_sample, speed);
	player->Play(start, count);
	playback_mode = mode;
	playback_timer->Start(20);
	AnnouncePlaybackPosition(start_ms);
}

void AudioController::PlayRange(const TimeRange &range, double speed)
{
	if (context->headless) {
		if (!provider) return;
		Stop();
		// The worker may be blocked reading stdin for the rest of playback.
		// Give the output thread the exact endpoint, even for video playback.
		auto start = std::max<int64_t>(0, SamplesFromMilliseconds(range.begin()));
		auto end = std::min(provider->GetNumSampleFrames(), SamplesFromMilliseconds(range.end()));
		if (start >= end) return;
		if (!player) player = AudioPlayerFactory::GetAudioPlayer(provider, nullptr);
		player->Play(start, end - start);
		playback_mode = PM_Range;
		return;
	}
	StartPlayback(range.begin(), SamplesFromMilliseconds(range.end()), speed, PM_Range);
}

void AudioController::PlayPrimaryRange()
{
	PlayRange(GetPrimaryPlaybackRange());
	if (playback_mode == PM_Range)
		playback_mode = PM_PrimaryRange;
}

void AudioController::PlayToEndOfPrimary(int start_ms)
{
	PlayRange(TimeRange(start_ms, GetPrimaryPlaybackRange().end()));
	if (playback_mode == PM_Range)
		playback_mode = PM_PrimaryRange;
}

void AudioController::PlayToEnd(int start_ms)
{
	if (context->headless) return PlayRange({start_ms, std::max(start_ms, GetDuration())});
	if (provider) StartPlayback(start_ms, provider->GetNumSampleFrames(), 1., PM_ToEnd);
}

void AudioController::Stop()
{
	if (!player) return;

	player->Stop();
	playback_mode = PM_NotPlaying;
	if (playback_timer) playback_timer->Stop();

	AnnouncePlaybackStop();
}

bool AudioController::IsPlaying()
{
	if (!player || playback_mode == PM_NotPlaying) return false;
	if (context->headless && (!player->IsPlaying() || player->GetCurrentPosition() >= player->GetEndPosition()))
		playback_mode = PM_NotPlaying;
	return playback_mode != PM_NotPlaying;
}

int AudioController::GetPlaybackPosition()
{
	if (!IsPlaying()) return 0;

	return MillisecondsFromSamples(player->GetCurrentPosition());
}

int AudioController::GetDuration() const
{
	if (!provider) return 0;
	return (provider->GetNumSampleFrames() * 1000 + provider->GetSampleRate() - 1) / provider->GetSampleRate();
}

TimeRange AudioController::GetPrimaryPlaybackRange() const
{
	if (timing_controller)
		return timing_controller->GetPrimaryPlaybackRange();
	else
		return TimeRange{0, 0};
}

void AudioController::SetVolume(double volume)
{
	if (!player) return;
	player->SetVolume(volume);
}

int64_t AudioController::SamplesFromMilliseconds(int64_t ms) const
{
	if (!provider) return 0;
	return (ms * provider->GetSampleRate() + 999) / 1000;
}

int64_t AudioController::MillisecondsFromSamples(int64_t samples) const
{
	if (!provider) return 0;
	if (playback_provider) samples = playback_provider->SourcePosition(samples);
	return samples * 1000 / provider->GetSampleRate();
}
