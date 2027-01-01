// Copyright (c) 2026, Aegisub contributors
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted.

#include "provider_file_formats.h"

#include "compat.h"
#include "format.h"

#include <libaegisub/exception.h>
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

int media::SelectTrack(std::span<Track const> tracks, std::string_view kind, int requested, bool interactive) {
	std::vector<int> indices;
	wxArrayString choices;
	for (auto const& track : tracks) {
		if (track.kind != kind) continue;
		if (requested >= 0) {
			if (track.index == requested) return requested;
			continue;
		}
		if (!interactive) return track.index;
		indices.push_back(track.index);
		if (kind == "subtitles") {
			auto description = agi::format("%d (%s %s)", track.index, track.codec, track.language);
			if (!track.title.empty()) description += ": " + track.title;
			choices.Add(to_wx(description));
			continue;
		}
		auto description = track.codec;
		if (!track.language.empty()) description += " - [" + track.language + "]";
		if (!track.title.empty()) description += " - " + track.title;
		choices.Add(agi::wxformat(_("Track %02d: %s"), track.index, description));
	}
	if (requested >= 0)
		throw agi::InvalidInputException("No " + std::string(kind) + " track at stream index " + std::to_string(requested));
	if (indices.empty()) return -1;
	if (indices.size() == 1) return indices.front();
	int choice;
	if (kind == "subtitles")
		choice = wxGetSingleChoiceIndex(_("Choose which track to read:"), _("Multiple subtitle tracks found"), choices);
	else
		choice = wxGetSingleChoiceIndex(
			kind == "audio" ? _("Multiple audio tracks detected, please choose the one you wish to load:") : _("Multiple video tracks detected, please choose the one you wish to load:"),
			kind == "audio" ? _("Choose audio track") : _("Choose video track"), choices);
	if (choice < 0) throw agi::UserCancelException("Media loading cancelled by user");
	return indices[choice];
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
