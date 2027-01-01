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

#ifdef WITH_BESTSOURCE
#include "bestsource_common.h"
#include "tracklist.h"

extern "C" {
#include <libavutil/avutil.h>
}

#include "compat.h"
#include "options.h"
#include "utils.h"

#include <libaegisub/fs.h>
#include <libaegisub/path.h>

#include <boost/crc.hpp>
#include <boost/locale/encoding_utf.hpp>
#include <exception>
#include <wx/intl.h>

#undef CreateDirectory

namespace provider_bs {

std::vector<media::Track> ListTracks(agi::fs::path const& filename) {
	BestTrackList tracklist(filename, nullptr);
	std::vector<media::Track> tracks;
	for (int i = 0; i < tracklist.GetNumTracks(); ++i) {
		auto const& info = tracklist.GetTrackInfo(i);
		if (info.MediaType != AVMEDIA_TYPE_AUDIO && info.MediaType != AVMEDIA_TYPE_VIDEO) continue;
		auto metadata = tracklist.GetTrackMetadata(i);
		tracks.push_back({i, info.MediaTypeString, info.CodecString,
		                  boost::locale::conv::utf_to_utf<char>(metadata["language"]),
		                  boost::locale::conv::utf_to_utf<char>(metadata["title"])});
	}
	return tracks;
}

agi::fs::path GetCacheFile(agi::fs::path const& filename) {
	auto key = filename.lexically_normal().string();
	boost::crc_32_type hash;
	hash.process_bytes(key.data(), key.size());

	auto modified = agi::fs::ModifiedTime(filename).time_since_epoch().count();
	auto result = config::path->Decode("?cache/bsindex/" + std::to_string(hash.checksum()) + "_" + std::to_string(modified));
	agi::fs::CreateDirectory(result.parent_path());

	return result;
}

void Index(agi::BackgroundRunner *br, std::string const& message, std::function<void(ProgressFunction const&)> load) {
	std::exception_ptr error;
	br->Run([&](agi::ProgressSink *ps) {
		ps->SetTitle(from_wx(_("Indexing")));
		ps->SetMessage(message);
		try {
			load([ps](int, int64_t current, int64_t total) {
				if (total > 0) ps->SetProgress(current, total);
				return !ps->IsCancelled();
			});
		}
		catch (...) {
			error = std::current_exception();
		}
	});
	if (error) std::rethrow_exception(error);
}

void CleanBSCache() {
	CleanCache(config::path->Decode("?cache/bsindex/"),
		"*.bsindex",
		OPT_GET("Provider/BestSource/Cache/Size")->GetInt(),
		OPT_GET("Provider/BestSource/Cache/Files")->GetInt());
}
}

#endif // WITH_BESTSOURCE
