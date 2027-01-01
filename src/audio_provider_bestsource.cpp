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

/// @file audio_provider_bestsource.cpp
/// @brief BS-based audio provider
/// @ingroup audio_input bestsource
///

#ifdef WITH_BESTSOURCE
#include <libaegisub/audio/provider.h>

#include "bestsource_common.h"

#include "audiosource.h"

#include "compat.h"
#include "options.h"

#include <libaegisub/fs.h>
#include <wx/translation.h>

#include <map>

namespace {
class BSAudioProvider final : public agi::AudioProvider {
	std::map<std::string, std::string> bsopts;
	std::unique_ptr<BestAudioSource> bs;

	void FillBuffer(void *buf, int64_t start, int64_t count) const override;
public:
	BSAudioProvider(agi::fs::path const& filename, agi::BackgroundRunner *br, int& track);

	bool NeedsCache() const override { return OPT_GET("Provider/Audio/BestSource/Aegisub Cache")->GetBool(); }
};

/// @brief Constructor
/// @param filename The filename to open
BSAudioProvider::BSAudioProvider(agi::fs::path const& filename, agi::BackgroundRunner *br, int& track) try
: bsopts()
{
	bool interactive = br->IsInteractive();
	if (interactive) provider_bs::CleanBSCache();
	track = media::SelectTrack(provider_bs::ListTracks(filename), "audio", track, interactive);
	if (track < 0)
		throw agi::AudioDataNotFound("no audio tracks found");

	auto cache = interactive ? provider_bs::GetCacheFile(filename) : agi::fs::path{};
	provider_bs::Index(br, from_wx(_("Indexing file... This will take a while!")), [&](auto const& progress) {
		bs = std::make_unique<BestAudioSource>(filename, track, -1, 0,
		                                       interactive ? bcmAutoAbsolutePath : bcmDisable, cache, &bsopts, 0, progress);
	});

	if (bs->GetFormatSets().size() != 1)
		throw agi::AudioProviderError("Variable audio format");
	bs->SelectFormatSet(0);
	bs->SetMaxCacheSize(OPT_GET("Provider/Audio/BestSource/Max Cache Size")->GetInt() << 20);
	auto const& properties = bs->GetAudioProperties();
	float_samples = properties.AF.Float;
	bytes_per_sample = properties.AF.BytesPerSample;
	sample_rate = properties.SampleRate;
	channels = properties.Channels;
	channel_layout = properties.ChannelLayout;
	num_sample_frames = properties.NumSamples;
	decoded_sample_frames = num_sample_frames;
	if (channels <= 0 || sample_rate <= 0 || num_sample_frames <= 0 || properties.NumFrames <= 0)
		throw agi::AudioDataNotFound("Invalid BestSource audio stream");
}
catch (std::exception const& err) {
	throw agi::AudioProviderError(std::string("Failed to create BestAudioSource: ") + err.what());
}

void BSAudioProvider::FillBuffer(void *buf, int64_t start, int64_t count) const try {
	bs->GetPackedAudio(static_cast<uint8_t *>(buf), start, count);
}
catch (BestSourceException const& err) {
	throw agi::AudioDecodeError(err.what());
}

}

std::unique_ptr<agi::AudioProvider> CreateBSAudioProvider(agi::fs::path const& file, agi::BackgroundRunner *br, int& track) {
	return std::make_unique<BSAudioProvider>(file, br, track);
}

#endif /* WITH_BESTSOURCE */
