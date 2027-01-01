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

#include "video_provider_manager.h"

#include "compat.h"
#include "factory_manager.h"
#include "include/aegisub/video_provider.h"
#include "options.h"
#include "provider_file_formats.h"

#include <libaegisub/background_runner.h>
#include <libaegisub/fs.h>
#include <libaegisub/log.h>
#include <libaegisub/string.h>

#include <wx/translation.h>

#include <algorithm>
#include <vector>

std::unique_ptr<VideoProvider> CreateDummyVideoProvider(agi::fs::path const&, agi::ycbcr::Header, agi::BackgroundRunner *);
std::unique_ptr<VideoProvider> CreateYUV4MPEGVideoProvider(agi::fs::path const&, agi::ycbcr::Header, agi::BackgroundRunner *);
std::unique_ptr<VideoProvider> CreateFFmpegSourceVideoProvider(agi::fs::path const&, agi::ycbcr::Header, agi::BackgroundRunner *, int&);
std::unique_ptr<VideoProvider> CreateAvisynthVideoProvider(agi::fs::path const&, agi::ycbcr::Header, agi::BackgroundRunner *);
std::unique_ptr<VideoProvider> CreateBSVideoProvider(agi::fs::path const&, agi::ycbcr::Header, agi::BackgroundRunner *, int&);
std::unique_ptr<VideoProvider> CreateVapourSynthVideoProvider(agi::fs::path const&, agi::ycbcr::Header, agi::BackgroundRunner *);

std::unique_ptr<VideoProvider> CreateCacheVideoProvider(std::unique_ptr<VideoProvider>);

namespace {
	struct factory {
		const char *name;
		std::unique_ptr<VideoProvider> (*create)(agi::fs::path const&, agi::ycbcr::Header, agi::BackgroundRunner *);
		bool hidden;
		std::vector<const char *> extensions;
		std::unique_ptr<VideoProvider> (*create_track)(agi::fs::path const&, agi::ycbcr::Header, agi::BackgroundRunner *, int&) = nullptr;
	};

#if defined(WITH_FFMS2) || defined(WITH_BESTSOURCE)
	const std::vector<const char *> ffmpeg_extensions = {
		".asf", ".avi", ".avs", ".d2v", ".h264", ".hevc", ".m2ts", ".m4v", ".mkv", ".mov", ".mp4",
		".mpeg", ".mpg", ".ogm", ".ts", ".webm", ".wmv"
	};
#endif

	// This can't be a std::initializer_list: GCC (at least 13 to 16.2) zeroes the
	// elements of one that can be constant-initialized (here, the ones with an
	// empty extensions list) when others can't be, leaving a null name.
	// https://gcc.gnu.org/bugzilla/show_bug.cgi?id=126472
	const std::vector<factory> providers = {
		{"Dummy", CreateDummyVideoProvider, true, {}},
		{"YUV4MPEG", CreateYUV4MPEGVideoProvider, true, {".y4m", ".yuv"}},
#ifdef WITH_FFMS2
		{"FFmpegSource", nullptr, false, ffmpeg_extensions, CreateFFmpegSourceVideoProvider},
#endif
#ifdef WITH_AVISYNTH
		{"Avisynth", CreateAvisynthVideoProvider, false, {".avi", ".avs", ".d2v"}},
#endif
#ifdef WITH_BESTSOURCE
		{"BestSource", nullptr, false, ffmpeg_extensions, CreateBSVideoProvider},
#endif
#ifdef WITH_VAPOURSYNTH
		{"VapourSynth", CreateVapourSynthVideoProvider, false, {".vpy"}},
#endif
	};
}

std::vector<std::string> VideoProviderFactory::GetClasses() {
	return ::GetClasses(providers);
}

std::vector<std::string> VideoProviderFactory::GetFileExtensions() {
	std::vector<std::string> extensions;
	for (auto const& provider : providers)
		extensions.insert(extensions.end(), provider.extensions.begin(), provider.extensions.end());
	std::sort(extensions.begin(), extensions.end());
	extensions.erase(std::unique(extensions.begin(), extensions.end()), extensions.end());
	return extensions;
}

std::unique_ptr<VideoProvider> VideoProviderFactory::GetProvider(agi::fs::path const& filename, agi::ycbcr::Header colormatrix, agi::BackgroundRunner *br, int& track) {
	auto preferred = PreferredMediaProvider(filename, OPT_GET("Video/Provider")->GetString());
	auto sorted = GetSorted(providers, preferred);

	bool found = false;
	bool supported = false;
	std::string errors;
	errors.reserve(1024);

	for (size_t i = 0; i < sorted.size(); ++i) {
		auto factory = sorted[i];
		if (!br->IsInteractive() && !HeadlessMediaProvider(factory->name)) continue;
		if (track >= 0 && !factory->create_track) continue;
		std::string err;
		try {
			int selected = track;
			auto provider = factory->create_track ? factory->create_track(filename, colormatrix, br, selected)
			                                      : factory->create(filename, colormatrix, br);
			if (!provider) continue;
			track = selected;
			LOG_I("manager/video/provider") << factory->name << ": opened " << filename;
			return provider->WantsCaching() ? CreateCacheVideoProvider(std::move(provider)) : std::move(provider);
		}
		catch (agi::fs::FileNotFound const&) {
			err = from_wx(_("file not found."));
			// Keep trying other providers as this one may just not be able to
			// open a valid path
		}
		catch (VideoNotSupported const&) {
			found = true;
			err = from_wx(_("video is not in a supported format."));
		}
		catch (VideoOpenError const& ex) {
			found = true;
			supported = true;
			err = ex.GetMessage();
		}
		catch (agi::vfr::Error const& ex) {
			found = true;
			supported = true;
			err = ex.GetMessage();
		}

		agi::AppendStr(errors, factory->name, ": ", err, "\n");
		LOG_D("manager/video/provider") << factory->name << ": " << err;
		if (track < 0 && br->IsInteractive() && preferred == factory->name && i + 1 < sorted.size()) {
			SelectFallbackProvider(filename, errors, std::span(sorted).subspan(i + 1), false);
			sorted.resize(i + 2);
		}
	}

	// No provider could open the file
	LOG_E("manager/video/provider") << "Could not open " << filename;
	std::string msg = from_wx(_("Could not open ")) + filename.string() + ":\n" + errors;

	if (track >= 0 && errors.empty()) throw VideoOpenError("Track selection requires BestSource or FFmpegSource");
	if (!found) throw agi::fs::FileNotFound(filename.string());
	if (!supported) throw VideoNotSupported(msg);
	throw VideoOpenError(msg);
}
