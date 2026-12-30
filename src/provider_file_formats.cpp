// Copyright (c) 2026, Aegisub contributors
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted.

#include "provider_file_formats.h"

#include "compat.h"
#include "format.h"

#include <wx/choicdlg.h>

bool IsVapourSynthScript([[maybe_unused]] agi::fs::path const& path) {
#ifdef WITH_VAPOURSYNTH
	return agi::fs::HasExtension(path, "vpy") || agi::fs::HasExtension(path, "py");
#else
	return false;
#endif
}

std::string PreferredMediaProvider(agi::fs::path const& path, std::string const& preferred) {
#ifdef WITH_AVISYNTH
	if (agi::fs::HasExtension(path, "avs")) return "Avisynth";
#endif
	if (IsVapourSynthScript(path)) return "VapourSynth";
	return preferred;
}

int ChooseMediaProvider(agi::fs::path const& path, std::string const& errors,
                        std::vector<std::string> const& providers, bool audio) {
	auto message = audio
		? fmt_tl("Could not open %s with the preferred provider:\n\n%s\nPlease choose a different audio provider to try:", path.string(), errors)
		: fmt_tl("Could not open %s with the preferred provider:\n\n%s\nPlease choose a different video provider to try:", path.string(), errors);
	auto choice = wxGetSingleChoiceIndex(message, audio ? _("Error loading audio") : _("Error loading video"), to_wx(providers));
	if (choice < 0)
		throw agi::UserCancelException("media loading cancelled by user");
	return choice;
}

std::string MakeWildcard(std::vector<std::string> const& extensions) {
	std::string result;
	for (auto const& extension : extensions) {
		if (!result.empty()) result += ';';
		result += '*' + extension;
	}
	return result;
}
