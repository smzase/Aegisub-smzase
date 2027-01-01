// Copyright (c) 2026, Aegisub contributors
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted.

#pragma once

#include <libaegisub/fs.h>

#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

/// Turn an extension list into the pattern portion of a wx file-dialog filter.
std::string MakeWildcard(std::vector<std::string> const& extensions);

bool IsVapourSynthScript(agi::fs::path const& path);
std::string PreferredMediaProvider(agi::fs::path const& path, std::string const& preferred);

namespace media {
struct Track {
	int index; // Absolute stream index in the container, including other stream types.
	std::string kind;
	std::string codec;
	std::string language;
	std::string title;
};

/// Return -1 if the file has no streams of this kind. An explicit request must match exactly.
int SelectTrack(std::span<Track const> tracks, std::string_view kind, int requested, bool interactive);
}

// Never fall back to a script engine while processing unattended media.
inline bool HeadlessMediaProvider(std::string_view name) {
	return name == "Dummy" || name == "PCM" || name == "YUV4MPEG" ||
	       name == "FFmpegSource" || name == "BestSource";
}

int ChooseMediaProvider(agi::fs::path const& path, std::string const& errors,
                        std::vector<std::string> const& providers, bool audio);

template<typename Factory>
void SelectFallbackProvider(agi::fs::path const& path, std::string const& errors,
                            std::span<Factory const *> remaining, bool audio) {
	std::vector<std::string> names;
	for (auto provider : remaining)
		names.emplace_back(provider->name);
	auto choice = ChooseMediaProvider(path, errors, names, audio);
	std::swap(remaining.front(), remaining[choice]);
}
