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

#include "project.h"

#include "ass_dialogue.h"
#include "ass_file.h"
#include "async_video_provider.h"
#include "audio_controller.h"
#include "audio_provider_factory.h"
#include "base_grid.h"
#include "bestsource_common.h"
#include "charset_detect.h"
#include "compat.h"
#include "dialog_progress.h"
#include "dialogs.h"
#include "ffmpegsource_common.h"
#include "format.h"
#include "frame_main.h"
#include "include/aegisub/context.h"
#include "include/aegisub/video_provider.h"
#include "mkv_wrap.h"
#include "options.h"
#include "provider_file_formats.h"
#include "selection_controller.h"
#include "subs_controller.h"
#include "subtitle_format_txt.h"
#include "utils.h"
#include "video_controller.h"
#include "video_display.h"
#include "video_provider_manager.h"

#include <libaegisub/audio/provider.h>
#include <libaegisub/format_path.h>
#include <libaegisub/fs.h>
#include <libaegisub/keyframe.h>
#include <libaegisub/log.h>
#include <libaegisub/path.h>

#include <boost/algorithm/string/case_conv.hpp>
#include <cmath>
#include <wx/msgdlg.h>

Project::Project(agi::Context *c) : context(c) {
	BindConnection(OPT_SUB("Audio/Cache/Type", &Project::ReloadAudio, this));
	BindConnection(OPT_SUB("Audio/Provider", &Project::ReloadAudio, this));
	BindConnection(OPT_SUB("Provider/Audio/FFmpegSource/Decode Error Handling", &Project::ReloadAudio, this));
	BindConnection(OPT_SUB("Provider/Audio/FFmpegSource/Downmix", &Project::ReloadAudio, this));
	BindConnection(OPT_SUB("Audio/Downmixer", &Project::ReloadAudio, this));
	BindConnection(OPT_SUB("Provider/Avisynth/Memory Max", &Project::ReloadVideo, this));
	BindConnection(OPT_SUB("Provider/Video/FFmpegSource/Decoding Threads", &Project::ReloadVideo, this));
	BindConnection(OPT_SUB("Provider/Video/FFmpegSource/Unsafe Seeking", &Project::ReloadVideo, this));
	BindConnection(OPT_SUB("Subtitle/Provider", &Project::ReloadVideo, this));
	BindConnection(OPT_SUB("Video/Provider", &Project::ReloadVideo, this));
}

Project::~Project() { }

agi::BackgroundRunner *Project::GetProgressRunner() {
	// A headless client already runs outside the GUI. Do indexing inline,
	// without a modal dialog or a dependency on the wx event loop.
	if (context->headless) {
		class InlineRunner final : public agi::BackgroundRunner, private agi::ProgressSink {
			bool IsInteractive() const override { return false; }
			void Run(std::function<void(agi::ProgressSink *)> task) override { task(this); }
			void SetIndeterminate() override { }
			void SetTitle(std::string const&) override { }
			void SetMessage(std::string const&) override { }
			void SetProgress(int64_t, int64_t) override { }
			void Log(std::string const& message) override { LOG_I("media") << message; }
			bool IsCancelled() override { return false; }
		};
		static InlineRunner runner;
		return &runner;
	}
	if (!progress)
		progress = new DialogProgress(context->parent);
	return progress;
}

void Project::UpdateRelativePaths() {
	// Preserve the document's media links across temporary headless previews.
	if (context->headless) return;
	using namespace std::string_view_literals;
	context->ass->Properties.audio_file     = context->path->MakeRelative(audio_file, "?script"sv).generic_string();
	context->ass->Properties.video_file     = context->path->MakeRelative(video_file, "?script"sv).generic_string();
	context->ass->Properties.timecodes_file = context->path->MakeRelative(timecodes_file, "?script"sv).generic_string();
	context->ass->Properties.keyframes_file = context->path->MakeRelative(keyframes_file, "?script"sv).generic_string();
}

void Project::ReloadAudio() {
	if (audio_provider)
		LoadAudio(audio_file);
}

void Project::ReloadVideo() {
	if (video_provider) {
		DoLoadVideo(video_file);
		context->videoController->JumpToFrame(context->videoController->GetFrameN());
	}
}

void Project::ShowError(wxString const& message) {
	wxMessageBox(message, _("Error loading file"), wxOK | wxICON_ERROR | wxCENTER, context->parent);
}

void Project::ShowError(std::string const& message) {
	ShowError(to_wx(message));
}

void Project::SetPath(agi::fs::path& var, const char *token, const char *mru, agi::fs::path const& value) {
	var = value;
	if (*token)
		context->path->SetToken(token, value);
	if (*mru && !context->headless)
		config::mru->Add(mru, value);
	UpdateRelativePaths();
}

bool Project::DoLoadSubtitles(agi::fs::path const& path, std::string encoding, ProjectProperties &properties) {
	try {
		if (encoding.empty())
			encoding = CharSetDetect::GetEncoding(path);
	}
	catch (agi::UserCancelException const&) {
		return false;
	}
	catch (agi::fs::FileNotFound const&) {
		config::mru->Remove("Subtitle", path);
		ShowError(fmt_tl("%s not found.", path.string()));
		return false;
	}

	if (encoding != "binary") {
		// Try loading as timecodes and keyframes first since we can't
		// distinguish them based on filename alone, and just ignore failures
		// rather than trying to differentiate between malformed timecodes
		// files and things that aren't timecodes files at all
		try { DoLoadTimecodes(path); return false; } catch (...) { }
		try { DoLoadKeyframes(path); return false; } catch (...) { }
	}

	try {
		properties = context->subsController->Load(path, encoding.c_str());
	}
	catch (agi::UserCancelException const&) { return false; }
	catch (agi::fs::FileNotFound const&) {
		config::mru->Remove("Subtitle", path);
		ShowError(fmt_tl("%s not found.", path.string()));
		return false;
	}
	catch (agi::Exception const& e) {
		ShowError(e.GetMessage());
		return false;
	}
	catch (std::exception const& e) {
		ShowError(std::string(e.what()));
		return false;
	}
	catch (...) {
		ShowError(_("Unknown error"));
		return false;
	}

	RestoreSubtitleView(properties);
	return true;
}

void Project::RestoreSubtitleView(ProjectProperties const& properties) {
	Selection sel;
	AssDialogue *active_line = nullptr;
	if (!context->ass->Events.empty()) {
		int row = mid<int>(0, properties.active_row, context->ass->Events.size() - 1);
		active_line = &*std::next(context->ass->Events.begin(), row);
		sel.insert(active_line);
	}
	context->selectionController->SetSelectionAndActive(std::move(sel), active_line);
	if (context->subsGrid) context->subsGrid->ScrollTo(properties.scroll_position);
}

void Project::LoadSubtitlesOnly(agi::fs::path const& path, std::string const& encoding, int track) {
	AssFile document;
	if (encoding == "binary")
		MatroskaWrapper::GetSubtitles(path, &document, GetProgressRunner(), track);
	else if (agi::fs::HasExtension(path, "txt"))
		TXTSubtitleFormat::ReadWithSettings(&document, path, encoding.c_str());
	else
		SubtitleFormat::GetReader(path, encoding.c_str())->ReadFile(&document, path, timecodes, encoding.c_str());
	auto properties = context->subsController->LoadParsed(path, document, false);
	RestoreSubtitleView(properties);
	UpdateRelativePaths();
}

void Project::LoadSubtitles(agi::fs::path path, std::string encoding, bool load_linked) {
	ProjectProperties properties;
	if (!DoLoadSubtitles(path, encoding, properties))
		return;

	if (load_linked)
		LoadUnloadFiles(properties);
	else
		UpdateRelativePaths();
}

void Project::SetSubtitlesFilename(agi::fs::path path) {
	context->path->SetToken("?script", path.parent_path());
	UpdateRelativePaths();
}

void Project::CloseSubtitles(bool unload_linked) {
	context->subsController->Close();
	context->path->SetToken("?script", "");
	if (unload_linked)
		LoadUnloadFiles(context->ass->Properties);
	else
		UpdateRelativePaths();
	auto line = &*context->ass->Events.begin();
	context->selectionController->SetSelectionAndActive({line}, line);
}

void Project::LoadUnloadFiles(ProjectProperties properties) {
	auto load_linked = OPT_GET("App/Auto/Load Linked Files")->GetInt();
	if (!load_linked) return;

	auto audio     = context->path->MakeAbsolute(properties.audio_file, "?script");
	auto video     = context->path->MakeAbsolute(properties.video_file, "?script");
	auto timecodes = context->path->MakeAbsolute(properties.timecodes_file, "?script");
	auto keyframes = context->path->MakeAbsolute(properties.keyframes_file, "?script");

	if (video == video_file && audio == audio_file && keyframes == keyframes_file && timecodes == timecodes_file)
		return;

	if (load_linked == 2) {
		// There are TOCTOU races here but they should not cause any actual harm.
		if (!agi::fs::Exists(audio) && !context->path->IsDummyPath(audio))
			audio = "";

		if (!agi::fs::Exists(video) && !context->path->IsDummyPath(video))
			video = "";

		if (!agi::fs::Exists(timecodes))
			timecodes = "";

		if (!agi::fs::Exists(keyframes))
			keyframes = "";

		if (video == video_file && audio == audio_file && keyframes == keyframes_file && timecodes == timecodes_file)
			return;

		wxString str = _("Do you want to load/unload the associated files?");
		str += "\n";

		auto append_file = [&](agi::fs::path const& p, wxString const& unload, wxString const& load) {
			if (p.empty())
				str += "\n" + unload;
			else
				str += "\n" + agi::wxformat(load, p);
		};

		if (audio != audio_file)
			append_file(audio, _("Unload audio"), _("Load audio file: %s"));
		if (video != video_file)
			append_file(video, _("Unload video"), _("Load video file: %s"));
		if (timecodes != timecodes_file)
			append_file(timecodes, _("Unload timecodes"), _("Load timecodes file: %s"));
		if (keyframes != keyframes_file)
			append_file(keyframes, _("Unload keyframes"), _("Load keyframes file: %s"));

		if (wxMessageBox(str, _("(Un)Load files?"), wxYES_NO | wxCENTRE, context->parent) != wxYES)
			return;
	}

	auto is_linked_script = [](agi::fs::path const& linked, agi::fs::path const& current) {
		return linked != current && (agi::fs::HasExtension(linked, "avs") || IsVapourSynthScript(linked));
	};
	bool script_audio = is_linked_script(audio, audio_file);
	bool script_video = is_linked_script(video, video_file);
	if (script_audio || script_video) {
		wxString script_list;
		if (script_audio) {
			script_list += "\n    ";
			script_list += audio.wstring();
		}
		if (script_video && (!script_audio || video != audio)) {
			script_list += "\n    ";
			script_list += video.wstring();
		}

		bool multiple_scripts = script_audio && script_video && audio != video;
		wxString message = multiple_scripts
			? _("The subtitle file references AviSynth scripts. AviSynth scripts can execute arbitrary code with your user permissions. Only load them if you trust the subtitle's author. You do not need to load these scripts to view or edit this subtitle file.\n\nScripts:")
			: _("The subtitle file references an AviSynth script. AviSynth scripts can execute arbitrary code with your user permissions. Only load it if you trust the subtitle's author. You do not need to load this script to view or edit this subtitle file.\n\nScript:");
		wxString title = _("Load linked AviSynth script?");
		if ((script_audio && IsVapourSynthScript(audio)) || (script_video && IsVapourSynthScript(video))) {
			message = _("The subtitle file references scripts that can execute arbitrary code with your user permissions. Only load them if you trust the subtitle's author. You do not need to load these scripts to view or edit this subtitle file.\n\nScripts:");
			title = _("Load linked scripts?");
		}
		message += script_list;
		message += multiple_scripts
			? _("\n\nDo you want to load these scripts now?")
			: _("\n\nDo you want to load this script now?");

		wxMessageDialog dlg(
			context->parent, message, title,
			wxYES_NO | wxNO_DEFAULT | wxICON_WARNING | wxCENTRE);
		dlg.SetYesNoLabels(_("Trust author && load"), _("Do not load"));
		if (dlg.ShowModal() != wxID_YES) {
			if (script_audio)
				audio = audio_file;
			if (script_video)
				video = video_file;
		}
	}

	bool loaded_video = false;
	if (video != video_file) {
		if (video.empty())
			CloseVideo();
		else if ((loaded_video = DoLoadVideo(video))) {
			auto vc = context->videoController.get();
			vc->JumpToFrame(properties.video_position);

			auto ar_mode = static_cast<AspectRatio>(properties.ar_mode);
			switch (ar_mode) {
				case AspectRatio::Default:
				case AspectRatio::Fullscreen:
				case AspectRatio::Widescreen:
				case AspectRatio::Cinematic:
					vc->SetAspectRatio(ar_mode);
					break;
				case AspectRatio::Custom:
					if (std::isfinite(properties.ar_value))
						vc->SetAspectRatio(properties.ar_value);
					else
						vc->SetAspectRatio(AspectRatio::Default);
					break;
				default:
					vc->SetAspectRatio(AspectRatio::Default);
					break;
			}
			context->videoDisplay->SetWindowZoom(properties.video_zoom);
		}
	}

	if (!timecodes.empty()) LoadTimecodes(timecodes);
	if (!keyframes.empty()) LoadKeyframes(keyframes);

	if (audio != audio_file) {
		if (audio.empty())
			CloseAudio();
		else
			DoLoadAudio(audio, false);
	}
	else if (loaded_video && OPT_GET("Video/Open Audio")->GetBool() && audio_file != video_file && video_provider->HasAudio())
		DoLoadAudio(video, true);
}

std::vector<media::Track> Project::ListMediaTracks([[maybe_unused]] agi::fs::path const& path) {
#ifdef WITH_BESTSOURCE
	return provider_bs::ListTracks(path);
#elif defined(WITH_FFMS2)
	return FFmpegSourceProvider::ListTracks(path);
#else
	throw agi::EnvironmentError("Track enumeration requires BestSource or FFmpegSource");
#endif
}

void Project::OpenAudioProvider(agi::fs::path const& path, int track) {
	auto provider = GetAudioProvider(path, *context->path, GetProgressRunner(), track);
	audio_provider.swap(provider);
	audio_track = track;
	SetPath(audio_file, "?audio", "Audio", path);
	AnnounceAudioProviderModified(audio_provider.get());
}

void Project::DoLoadAudio(agi::fs::path const& path, bool quiet, int track) {
	try {
		try {
			OpenAudioProvider(path, track);
		}
		catch (agi::UserCancelException const&) { return; }
		catch (...) {
			config::mru->Remove("Audio", path);
			throw;
		}
	}
	catch (agi::fs::FileNotFound const& e) {
		return ShowError(_("The audio file was not found: ") + to_wx(e.GetMessage()));
	}
	catch (agi::AudioDataNotFound const& e) {
		if (quiet) {
			LOG_D("video/open/audio") << "File " << video_file << " has no audio data: " << e.GetMessage();
			return;
		}
		else
			return ShowError(_("None of the available audio providers recognised the selected file as containing audio data.\n\nThe following providers were tried:\n") + to_wx(e.GetMessage()));
	}
	catch (agi::AudioProviderError const& e) {
		return ShowError(_("None of the available audio providers have a codec available to handle the selected file.\n\nThe following providers were tried:\n") + to_wx(e.GetMessage()));
	}
	catch (agi::Exception const& e) {
		return ShowError(e.GetMessage());
	}
}

void Project::LoadAudio(agi::fs::path path, bool interactive, int track) {
	if (interactive) DoLoadAudio(path, false, track);
	else OpenAudioProvider(path, track);
}

void Project::CloseAudio() {
	AnnounceAudioProviderModified(nullptr);
	audio_provider.reset();
	audio_track = -1;
	SetPath(audio_file, "?audio", "", "");
}

bool Project::DoLoadVideo(agi::fs::path const& path, bool interactive, int track) {
	try {
		auto provider = std::make_unique<AsyncVideoProvider>(path, context->ass->GetYCbCrMatrix(), context->videoController.get(), GetProgressRunner(), track);
		if (!context->headless) context->frame->EnsureVideoBox();
		video_provider = std::move(provider);
		video_track = track;
	}
	catch (agi::UserCancelException const&) {
		if (!interactive) throw;
		return false;
	}
	catch (agi::fs::FileSystemError const& err) {
		if (!interactive) throw;
		config::mru->Remove("Video", path);
		ShowError(to_wx(err.GetMessage()));
		return false;
	}
	catch (VideoProviderError const& err) {
		if (!interactive) throw;
		ShowError(to_wx(err.GetMessage()));
		return false;
	}

	AnnounceVideoProviderModified(video_provider.get());

	if (interactive)
		UpdateVideoProperties(context->ass.get(), video_provider.get(), context->parent);
	video_provider->LoadSubtitles(context->ass.get(), true);

	timecodes = video_provider->GetFPS();
	keyframes = video_provider->GetKeyFrames();

	timecodes_file.clear();
	keyframes_file.clear();
	SetPath(video_file, "?video", "Video", path);

	std::string warning = video_provider->GetWarning();
	if (interactive && !warning.empty())
		wxMessageBox(to_wx(warning), _("Warning"), wxICON_WARNING | wxOK);

	video_has_subtitles = false;
	if (agi::fs::HasExtension(path, "mkv"))
		video_has_subtitles = MatroskaWrapper::HasSubtitles(path);

	AnnounceKeyframesModified(keyframes);
	AnnounceTimecodesModified(timecodes);
	return true;
}

void Project::LoadVideo(agi::fs::path path, bool interactive, int track) {
	if (path.empty()) return;
	if (!DoLoadVideo(path, interactive, track)) return;
	if (interactive && OPT_GET("Video/Open Audio")->GetBool() && audio_file != video_file && video_provider->HasAudio())
		DoLoadAudio(video_file, true);

	double dar = video_provider->GetDAR();
	if (dar > 0)
		context->videoController->SetAspectRatio(dar);
	else
		context->videoController->SetAspectRatio(AspectRatio::Default);
	context->videoController->JumpToFrame(0);
}

void Project::CloseVideo() {
	AnnounceVideoProviderModified(nullptr);
	video_provider.reset();
	video_track = -1;
	SetPath(video_file, "?video", "", "");
	video_has_subtitles = false;
	if (context->headless) return;
	context->ass->Properties.ar_mode = 0;
	context->ass->Properties.ar_value = 0.0;
	context->ass->Properties.video_position = 0;
}

void Project::DoLoadTimecodes(agi::fs::path const& path) {
	timecodes = agi::vfr::Framerate(path);
	SetPath(timecodes_file, "", "Timecodes", path);
	AnnounceTimecodesModified(timecodes);
}

void Project::LoadTimecodes(agi::fs::path path, bool interactive) {
	if (!interactive) return DoLoadTimecodes(path);
	try {
		DoLoadTimecodes(path);
	}
	catch (agi::fs::FileSystemError const& e) {
		ShowError(e.GetMessage());
		config::mru->Remove("Timecodes", path);
	}
	catch (agi::vfr::Error const& e) {
		ShowError(_("Failed to parse timecodes file: ") + to_wx(e.GetMessage()));
		config::mru->Remove("Timecodes", path);
	}
}

void Project::CloseTimecodes() {
	timecodes = video_provider ? video_provider->GetFPS() : agi::vfr::Framerate{};
	SetPath(timecodes_file, "", "", "");
	AnnounceTimecodesModified(timecodes);
}

void Project::DoLoadKeyframes(agi::fs::path const& path) {
	keyframes = agi::keyframe::Load(path);
	SetPath(keyframes_file, "", "Keyframes", path);
	AnnounceKeyframesModified(keyframes);
}

void Project::LoadKeyframes(agi::fs::path path, bool interactive) {
	if (!interactive) return DoLoadKeyframes(path);
	try {
		DoLoadKeyframes(path);
	}
	catch (agi::fs::FileSystemError const& e) {
		ShowError(e.GetMessage());
		config::mru->Remove("Keyframes", path);
	}
	catch (agi::keyframe::KeyframeFormatParseError const& e) {
		ShowError(_("Failed to parse keyframes file: ") + to_wx(e.GetMessage()));
		config::mru->Remove("Keyframes", path);
	}
	catch (agi::keyframe::UnknownKeyframeFormatError const& e) {
		ShowError(_("Keyframes file in unknown format: ") + to_wx(e.GetMessage()));
		config::mru->Remove("Keyframes", path);
	}
}

void Project::CloseKeyframes() {
	keyframes = video_provider ? video_provider->GetKeyFrames() : std::vector<int>{};
	SetPath(keyframes_file, "", "", "");
	AnnounceKeyframesModified(keyframes);
}

void Project::LoadList(std::vector<agi::fs::path> const& files) {
	// Keep these lists sorted

	// Subtitle formats
	const char *subsList[] = {
		".ass",
		".srt",
		".ssa",
		".sub",
		".ttxt"
	};

	auto video_formats = VideoProviderFactory::GetFileExtensions();
	auto audio_formats = GetAudioProviderFileExtensions();
	auto search = [](auto const& formats, std::string const& str) {
		return std::binary_search(formats.begin(), formats.end(), str);
	};

	agi::fs::path audio, video, subs, timecodes, keyframes;
	for (auto file : files) {
		if (file.is_relative()) file = agi::fs::Absolute(file);
		if (!agi::fs::FileExists(file)) continue;

		auto ext = file.extension().string();
		boost::to_lower(ext);

		// Could be subtitles, keyframes or timecodes, so try loading as each
		if (ext == ".txt" || ext == ".log") {
			if (timecodes.empty()) {
				try {
					DoLoadTimecodes(file);
					timecodes = file;
					continue;
				} catch (...) { }
			}

			if (keyframes.empty()) {
				try {
					DoLoadKeyframes(file);
					keyframes = file;
					continue;
				} catch (...) { }
			}

			if (subs.empty() && ext != ".log")
				subs = file;
			continue;
		}

		if (subs.empty() && std::binary_search(std::begin(subsList), std::end(subsList), ext.c_str(), [](const char *a, const char *b) { return strcmp(a, b) < 0; }))
			subs = file;
		if (video.empty() && search(video_formats, ext))
			video = file;
		if (audio.empty() && file != video && search(audio_formats, ext))
			audio = file;
	}

	if (!subs.empty() && context->subsController->TryToClose() == wxCANCEL)
		return;

	ProjectProperties properties;
	if (!subs.empty()) {
		if (!DoLoadSubtitles(subs, "", properties))
			subs.clear();
	}

	if (!video.empty() && DoLoadVideo(video)) {
		double dar = video_provider->GetDAR();
		if (dar > 0)
			context->videoController->SetAspectRatio(dar);
		else
			context->videoController->SetAspectRatio(AspectRatio::Default);
		context->videoController->JumpToFrame(0);

		// We loaded these earlier, but loading video unloaded them
		// Non-Do version of Load in case they've vanished or changed between
		// then and now
		if (!timecodes.empty())
			LoadTimecodes(timecodes);
		if (!keyframes.empty())
			LoadKeyframes(keyframes);
	}

	if (!audio.empty())
		DoLoadAudio(audio, false);
	else if (!video.empty() && video == video_file && video_provider && video_provider->HasAudio() && OPT_GET("Video/Open Audio")->GetBool() && audio_file != video_file)
		DoLoadAudio(video_file, true);

	if (!subs.empty())
		LoadUnloadFiles(properties);
}
