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
#include "format.h"
#include "options.h"
#include "utils.h"

#include <libaegisub/fs.h>
#include <libaegisub/path.h>

#include <boost/crc.hpp>
#include <exception>
#include <wx/choicdlg.h>

#undef CreateDirectory

namespace provider_bs {

std::pair<TrackSelection, bool> SelectTrack(agi::fs::path const& filename, bool audio) {
	std::map<std::string, std::string> opts;
	BestTrackList tracklist(filename, &opts);

	int n = tracklist.GetNumTracks();
	AVMediaType type = audio ? AVMEDIA_TYPE_AUDIO : AVMEDIA_TYPE_VIDEO;

	std::vector<int> TrackNumbers;
	wxArrayString Choices;
	bool has_audio = false;

	for (int i = 0; i < n; i++) {
		auto const& info = tracklist.GetTrackInfo(i);
		has_audio = has_audio || (info.MediaType == AVMEDIA_TYPE_AUDIO);

		if (info.MediaType == type) {
			TrackNumbers.push_back(i);
			auto metadata = tracklist.GetTrackMetadata(i);
			auto description = info.CodecString;
			if (!metadata["language"].empty()) description += " - [" + metadata["language"] + "]";
			if (!metadata["title"].empty()) description += " - " + metadata["title"];
			Choices.Add(agi::wxformat(_("Track %02d: %s"), i, description));
		}
	}

	TrackSelection result;

	if (TrackNumbers.empty()) {
		result = TrackSelection::NoTracks;
	} else if (TrackNumbers.size() == 1) {
		result = static_cast<TrackSelection>(TrackNumbers[0]);
	} else {
		int Choice = wxGetSingleChoiceIndex(
			audio ? _("Multiple audio tracks detected, please choose the one you wish to load:") : _("Multiple video tracks detected, please choose the one you wish to load:"),
			audio ? _("Choose audio track") : _("Choose video track"),
			Choices);

		if (Choice >= 0)
			result = static_cast<TrackSelection>(TrackNumbers[Choice]) ;
		else
			result = TrackSelection::None;
	}

	return std::make_pair(result, has_audio);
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
