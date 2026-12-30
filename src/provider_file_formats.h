// Copyright (c) 2026, Aegisub contributors
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted.

#pragma once

#include <libaegisub/fs.h>

#include <span>
#include <string>
#include <utility>
#include <vector>

/// Turn an extension list into the pattern portion of a wx file-dialog filter.
std::string MakeWildcard(std::vector<std::string> const& extensions);

bool IsVapourSynthScript(agi::fs::path const& path);
std::string PreferredMediaProvider(agi::fs::path const& path, std::string const& preferred);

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
