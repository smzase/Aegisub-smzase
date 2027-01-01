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

#pragma once

#include "provider_file_formats.h"

#include <libaegisub/exception.h>
#include <libaegisub/fs.h>

DEFINE_EXCEPTION(MatroskaException, agi::Exception);

class AssFile;
namespace agi { class BackgroundRunner; }

class MatroskaWrapper {
public:
	/// Check if the file is a matroska file with at least one subtitle track
	static bool HasSubtitles(agi::fs::path const& filename);
	static std::vector<media::Track> SubtitleTracks(agi::fs::path const& filename);
	/// With a supplied runner, use the requested track or the first supported one without prompting.
	static void GetSubtitles(agi::fs::path const& filename, AssFile *target, agi::BackgroundRunner *runner = nullptr, int track = -1);
};
