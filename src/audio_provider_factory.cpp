// Copyright (c) 2014, Thomas Goyne <plorkyeran@aegisub.org>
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

#include "audio_provider_factory.h"

#include "factory_manager.h"
#include "options.h"
#include "provider_file_formats.h"
#include "utils.h"

#include <libaegisub/audio/provider.h>
#include <libaegisub/background_runner.h>
#include <libaegisub/fs.h>
#include <libaegisub/log.h>
#include <libaegisub/path.h>
#include <libaegisub/string.h>

#include <algorithm>
#include <vector>

using namespace agi;

std::unique_ptr<AudioProvider> CreateAvisynthAudioProvider(fs::path const& filename, BackgroundRunner *);
std::unique_ptr<AudioProvider> CreateFFmpegSourceAudioProvider(fs::path const& filename, BackgroundRunner *, int&);
std::unique_ptr<AudioProvider> CreateBSAudioProvider(fs::path const& filename, BackgroundRunner *, int&);
std::unique_ptr<AudioProvider> CreateVapourSynthAudioProvider(fs::path const& filename, BackgroundRunner *);

namespace {
struct factory {
	const char *name;
	std::unique_ptr<AudioProvider> (*create)(fs::path const&, BackgroundRunner *);
	bool hidden;
	std::vector<const char *> extensions;
	std::unique_ptr<AudioProvider> (*create_track)(fs::path const&, BackgroundRunner *, int&) = nullptr;
};

#if defined(WITH_FFMS2) || defined(WITH_BESTSOURCE)
const std::vector<const char *> ffmpeg_extensions = {
	".aac", ".ac3", ".ape", ".asf", ".avi", ".avs", ".d2v", ".dts", ".eac3", ".flac", ".m2ts",
	".m4a", ".m4v", ".mka", ".mkv", ".mov", ".mp3", ".mp4", ".mpeg", ".mpg", ".ogg", ".ogm", ".opus",
	".ts", ".w64", ".wav", ".webm", ".wma", ".wmv"
};
#endif

// This can't be a std::initializer_list: GCC (at least 13 to 16.2) zeroes the
// elements of one that can be constant-initialized (here, the ones with an
// empty extensions list) when others can't be, leaving a null name.
// https://gcc.gnu.org/bugzilla/show_bug.cgi?id=126472
const std::vector<factory> providers = {
	{"Dummy", CreateDummyAudioProvider, true, {}},
	{"PCM", CreatePCMAudioProvider, true, {".w64", ".wav"}},
#ifdef WITH_FFMS2
	{"FFmpegSource", nullptr, false, ffmpeg_extensions, CreateFFmpegSourceAudioProvider},
#endif
#ifdef WITH_AVISYNTH
	{"Avisynth", CreateAvisynthAudioProvider, false, {".avi", ".avs"}},
#endif
#ifdef WITH_BESTSOURCE
	{"BestSource", nullptr, false, ffmpeg_extensions, CreateBSAudioProvider},
#endif
#ifdef WITH_VAPOURSYNTH
	{"VapourSynth", CreateVapourSynthAudioProvider, false, {".vpy"}},
#endif
};
}

std::vector<std::string> GetAudioProviderNames() {
	return ::GetClasses(providers);
}

std::vector<std::string> GetAudioProviderFileExtensions() {
	std::vector<std::string> extensions;
	for (auto const& provider : providers)
		extensions.insert(extensions.end(), provider.extensions.begin(), provider.extensions.end());
	std::sort(extensions.begin(), extensions.end());
	extensions.erase(std::unique(extensions.begin(), extensions.end()), extensions.end());
	return extensions;
}

std::unique_ptr<agi::AudioProvider> GetAudioProvider(fs::path const& filename,
                                                     Path const& path_helper,
                                                     BackgroundRunner *br, int& track) {
	auto preferred = PreferredMediaProvider(filename, OPT_GET("Audio/Provider")->GetString());
	auto sorted = GetSorted(providers, preferred);

	std::unique_ptr<AudioProvider> provider;
	bool found_file = false;
	bool found_audio = false;
	std::string msg_all;     // error messages from all attempted providers
	std::string msg_partial; // error messages from providers that could partially load the file (knows container, missing codec)

	for (size_t i = 0; i < sorted.size(); ++i) {
		auto factory = sorted[i];
		if (!br->IsInteractive() && !HeadlessMediaProvider(factory->name)) continue;
		if (track >= 0 && !factory->create_track) continue;
		try {
			int selected = track;
			provider = factory->create_track ? factory->create_track(filename, br, selected) : factory->create(filename, br);
			if (!provider) continue;
			track = selected;
			LOG_I("audio_provider") << "Using audio provider: " << factory->name;
			break;
		}
		catch (fs::FileNotFound const& err) {
			LOG_D("audio_provider") << err.GetMessage();
			agi::AppendStr(msg_all, factory->name, ": ", err.GetMessage(), " not found.\n");
		}
		catch (AudioDataNotFound const& err) {
			LOG_D("audio_provider") << err.GetMessage();
			found_file = true;
			agi::AppendStr(msg_all, factory->name, ": ", err.GetMessage(), "\n");
		}
		catch (AudioProviderError const& err) {
			LOG_D("audio_provider") << err.GetMessage();
			found_audio = true;
			found_file = true;
			std::string thismsg = agi::Str(factory->name, ": ", err.GetMessage(), "\n");
			msg_all += thismsg;
			msg_partial += thismsg;
		}
		if (track < 0 && br->IsInteractive() && preferred == factory->name && i + 1 < sorted.size()) {
			SelectFallbackProvider(filename, msg_all, std::span(sorted).subspan(i + 1), true);
			sorted.resize(i + 2);
		}
	}

	if (!provider) {
		if (track >= 0 && msg_all.empty()) throw AudioProviderError("Track selection requires BestSource or FFmpegSource");
		if (found_audio)
			throw AudioProviderError(msg_partial);
		if (found_file)
			throw AudioDataNotFound(msg_all);
		throw fs::FileNotFound(filename);
	}

	bool needs_cache = provider->NeedsCache();

	// Give it a converter if needed
	provider = CreateConvertAudioProvider(std::move(provider));

	// Change provider to RAM/HD cache if needed
	auto cache = OPT_GET("Audio/Cache/Type")->GetInt();
	if (!br->IsInteractive() || !cache || !needs_cache)
		return CreateLockAudioProvider(std::move(provider));

	// Convert to RAM
	if (cache == 1) return CreateRAMAudioProvider(std::move(provider));

	// Convert to HD
	if (cache == 2) {
		auto path = OPT_GET("Audio/Cache/HD/Location")->GetString();
		if (path == "default")
			path = "?temp";
		auto cache_dir = path_helper.MakeAbsolute(path_helper.Decode(path), "?temp");
		return CreateHDAudioProvider(std::move(provider), cache_dir);
	}

	throw InternalError("Invalid audio caching method");
}
