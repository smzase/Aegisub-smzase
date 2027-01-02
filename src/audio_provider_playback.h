#pragma once

#include <libaegisub/audio/provider.h>
#include <signalsmith-stretch/signalsmith-stretch.h>

#include <algorithm>
#include <cmath>
#include <mutex>
#include <vector>

// Only the output device sees stretched samples. Waveforms, exports and timing
// tools use the original provider and the original media timebase.
class PlaybackAudioProvider final : public agi::AudioProviderWrapper<agi::AudioProvider *> {
	struct Stretcher {
		signalsmith::stretch::SignalsmithStretch<float> engine;
		std::vector<int16_t> pcm;
		std::vector<std::vector<float>> input, output;
		int64_t next_frame = -1;

		Stretcher(int channels, int sample_rate) : input(channels), output(channels) {
			engine.presetDefault(channels, sample_rate);
		}
	};

	mutable std::mutex mutex;
	std::unique_ptr<Stretcher> stretch;
	int64_t first = 0, last = 0;
	double speed = 1.;

	void ReadInput(int64_t start, int count) const {
		auto& pcm = stretch->pcm;
		pcm.resize(count * channels);
		int available = std::clamp<int64_t>(last - start, 0, count);
		if (available) source->GetAudio(pcm.data(), start, available);
		std::fill(pcm.begin() + available * channels, pcm.end(), 0);
		for (int c = 0; c < channels; ++c) {
			auto& channel = stretch->input[c];
			channel.resize(count);
			for (int i = 0; i < count; ++i)
				channel[i] = pcm[i * channels + c] / 32768.f;
		}
	}

	void FillBuffer(void *buf, int64_t start, int64_t count) const override {
		std::lock_guard lock(mutex);
		if (speed == 1.) return source->GetAudio(buf, start, count);

		auto& engine = stretch->engine;
		int ahead = engine.outputSeekLength(speed);
		if (start != stretch->next_frame) {
			ReadInput(SourcePosition(start), ahead);
			engine.outputSeek(stretch->input, ahead);
		}

		auto dst = static_cast<int16_t *>(buf);
		while (count > 0) {
			int frames = std::min<int64_t>(count, 4096);
			// Round absolute positions, so fractional rates do not drift as
			// audio backends request differently sized blocks.
			auto position = SourcePosition(start);
			int input_frames = SourcePosition(start + frames) - position;
			ReadInput(position + ahead, input_frames);
			for (auto& channel : stretch->output) channel.resize(frames);
			engine.process(stretch->input, input_frames, stretch->output, frames);
			for (int i = 0; i < frames; ++i) {
				for (auto& channel : stretch->output)
					*dst++ = static_cast<int16_t>(std::clamp(channel[i] * 32768.f, -32768.f, 32767.f));
			}
			start += frames;
			count -= frames;
		}
		stretch->next_frame = start;
	}

public:
	explicit PlaybackAudioProvider(agi::AudioProvider *provider) : AudioProviderWrapper(provider) {
		// Keep the bounds read by GetAudio fixed even while switching rates.
		num_sample_frames *= 4; // 0.25x
	}

	// The player starts at the same sample index, then advances at device rate.
	int64_t Prepare(int64_t begin, int64_t end, double rate) {
		std::lock_guard lock(mutex);
		if (rate != 1.) {
			if (!stretch) stretch = std::make_unique<Stretcher>(channels, sample_rate);
			stretch->next_frame = -1;
		}
		first = begin;
		last = end;
		speed = rate;
		return static_cast<int64_t>(std::ceil((end - begin) / speed));
	}

	int64_t SourcePosition(int64_t frame) const {
		return first + static_cast<int64_t>((frame - first) * speed);
	}
};
