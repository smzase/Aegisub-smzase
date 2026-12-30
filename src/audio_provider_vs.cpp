// Copyright (c) 2022, arch1t3cht <arch1t3cht@gmail.com>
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

/// @file audio_provider_vs.cpp
/// @brief VapourSynth-based audio provider
/// @ingroup audio_input
///

#ifdef WITH_VAPOURSYNTH
#include <libaegisub/audio/provider.h>

#include "options.h"

#include <libaegisub/access.h>
#include <libaegisub/format.h>
#include <libaegisub/path.h>
#include <libaegisub/scoped_ptr.h>

#include <algorithm>
#include <cstring>
#include <mutex>

#include "vapoursynth_wrap.h"
#include "vapoursynth_common.h"
#include "VSScript4.h"

namespace {
class VapourSynthAudioProvider final : public agi::AudioProvider {
	VapourSynthWrapper vs;
	agi::scoped_holder<VSScript *> script;
	agi::scoped_holder<VSNode *> node;
	const VSAudioInfo *vi = nullptr;

	void FillBufferWithFrame(void *buf, int frame, int64_t start, int64_t count) const;
	void FillBuffer(void *buf, int64_t start, int64_t count) const override;
public:
	VapourSynthAudioProvider(agi::fs::path const& filename);

	bool NeedsCache() const override { return true; }
};

VapourSynthAudioProvider::VapourSynthAudioProvider(agi::fs::path const& filename) try
: vs()
, script(nullptr, vs.GetScriptAPI()->freeScript)
, node(nullptr, vs.GetAPI()->freeNode) {
	std::lock_guard<std::mutex> lock(vs.GetMutex());
	agi::acs::CheckFileRead(filename);

	VSCleanCache();

	// createScript takes ownership of the core so no need for a scoped_holder here
	VSCore *core = vs.GetAPI()->createCore(OPT_GET("Provider/VapourSynth/Autoload User Plugins")->GetBool() ? 0 : VSCoreCreationFlags::ccfDisableAutoLoading);
	if (core == nullptr) {
		throw VapourSynthError("Error creating core");
	}
	script = vs.GetScriptAPI()->createScript(core);
	if (script == nullptr) {
		throw VapourSynthError("Error creating script API");
	}
	vs.GetScriptAPI()->evalSetWorkingDir(script, 1);
	if (OpenScriptOrVideo(vs.GetAPI(), vs.GetScriptAPI(), script, filename, OPT_GET("Provider/Audio/VapourSynth/Default Script")->GetString())) {
		std::string msg = agi::format("Error executing VapourSynth script: %s", vs.GetScriptAPI()->getError(script));
		throw VapourSynthError(msg);
	}
	node = vs.GetScriptAPI()->getOutputNode(script, 0);
	if (node == nullptr) {
		throw VapourSynthError("No output node set");
	}
	if (vs.GetAPI()->getNodeType(node) != mtAudio) {
		throw VapourSynthError("Output node isn't an audio node");
	}
	vi = vs.GetAPI()->getAudioInfo(node);
	if (!vi || vi->sampleRate <= 0 || vi->format.numChannels <= 0 || vi->numSamples <= 0)
		throw VapourSynthError("Invalid VapourSynth audio stream");
	float_samples = vi->format.sampleType == stFloat;
	bytes_per_sample = vi->format.bytesPerSample;
	sample_rate = vi->sampleRate;
	channels = vi->format.numChannels;
	channel_layout = vi->format.channelLayout;
	num_sample_frames = vi->numSamples;
	decoded_sample_frames = num_sample_frames;
}
catch (VapourSynthError const& err) {
	throw agi::AudioProviderError(err.GetMessage());
}

void VapourSynthAudioProvider::FillBufferWithFrame(void *buf, int n, int64_t start, int64_t count) const {
	char errorMsg[1024];
	agi::scoped_holder frame(vs.GetAPI()->getFrame(n, node, errorMsg, sizeof(errorMsg)), vs.GetAPI()->freeFrame);
	if (frame == nullptr) {
		throw agi::AudioDecodeError(agi::format("Error getting frame: %s", errorMsg));
	}
	if (vs.GetAPI()->getFrameLength(frame) < start + count) {
		throw agi::AudioDecodeError("Audio frame too short");
	}
	if (vs.GetAPI()->getAudioFrameFormat(frame)->numChannels != channels || vs.GetAPI()->getAudioFrameFormat(frame)->bytesPerSample != bytes_per_sample) {
		throw agi::AudioDecodeError("Audio format is not constant");
	}

	auto interleave = [&]<int width>() {
		for (int c = 0; c < channels; ++c) {
			auto plane = vs.GetAPI()->getReadPtr(frame, c);
			if (!plane) throw agi::AudioDecodeError("Missing audio channel");
			auto src = plane + width * start;
			auto dst = static_cast<uint8_t *>(buf) + c * width;
			for (int64_t i = 0; i < count; ++i)
				std::memcpy(dst + i * channels * width, src + i * width, width);
		}
	};
	switch (bytes_per_sample) {
		case 1: return interleave.operator()<1>();
		case 2: return interleave.operator()<2>();
		case 4: return interleave.operator()<4>();
		case 8: return interleave.operator()<8>();
		default: throw agi::AudioDecodeError("Unsupported sample width");
	}
}

void VapourSynthAudioProvider::FillBuffer(void *buf, int64_t start, int64_t count) const {
	auto dst = static_cast<uint8_t *>(buf);
	while (count > 0) {
		auto offset = start % VS_AUDIO_FRAME_SAMPLES;
		auto length = std::min(count, VS_AUDIO_FRAME_SAMPLES - offset);
		FillBufferWithFrame(dst, static_cast<int>(start / VS_AUDIO_FRAME_SAMPLES), offset, length);
		dst += length * channels * bytes_per_sample;
		start += length;
		count -= length;
	}
}

}

std::unique_ptr<agi::AudioProvider> CreateVapourSynthAudioProvider(agi::fs::path const& file, agi::BackgroundRunner *) {
	return std::make_unique<VapourSynthAudioProvider>(file);
}
#endif
