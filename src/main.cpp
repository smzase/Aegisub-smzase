// Copyright (c) 2005, Rodrigo Braz Monteiro
// All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are met:
//
//   * Redistributions of source code must retain the above copyright notice,
//     this list of conditions and the following disclaimer.
//   * Redistributions in binary form must reproduce the above copyright notice,
//     this list of conditions and the following disclaimer in the documentation
//     and/or other materials provided with the distribution.
//   * Neither the name of the Aegisub Group nor the names of its contributors
//     may be used to endorse or promote products derived from this software
//     without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
// AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
// IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
// ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS BE
// LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
// CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
// SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
// INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
// CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
// ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
// POSSIBILITY OF SUCH DAMAGE.
//
// Aegisub Project http://www.aegisub.org/

/// @file main.cpp
/// @brief Main entry point, as well as crash handling
/// @ingroup main
///

#include "main.h"

#include "command/command.h"
#include "include/aegisub/hotkey.h"

#include "auto4_base.h"
#include "auto4_lua_factory.h"
#include "compat.h"
#include "crash_writer.h"
#include "dialogs.h"
#include "dpi.h"
#include "export_fixstyle.h"
#include "export_framerate.h"
#include "format.h"
#include "frame_main.h"
#include "include/aegisub/context.h"
#include "libresrc/libresrc.h"
#include "mcp_server.h"
#include "options.h"
#include "project.h"
#include "subs_controller.h"
#include "subtitles_provider_libass.h"
#include "utils.h"
#include "value_event.h"
#include "version.h"
#include "xdg_desktop_portal_utils.h"

#include <libaegisub/dispatch.h>
#include <libaegisub/format_path.h>
#include <libaegisub/fs.h>
#include <libaegisub/io.h>
#include <libaegisub/log.h>
#include <libaegisub/path.h>
#include <libaegisub/util.h>

#include <boost/interprocess/streams/bufferstream.hpp>
#include <optional>
#include <string_view>
#include <wx/clipbrd.h>
#include <wx/msgdlg.h>
#include <wx/stackwalk.h>
#include <wx/utils.h>
#ifdef __WXMSW__
#include <shellapi.h>
#endif

namespace config {
	agi::Options *opt = nullptr;
	agi::MRUManager *mru = nullptr;
	agi::Path *path = nullptr;
	Automation4::AutoloadScriptManager *global_scripts;
}

// Dispatch both stdio entry points before wx initializes a display or starts
// the editor. Never pass a malformed MCP invocation through to the GUI.
wxIMPLEMENT_WX_THEME_SUPPORT
wxIMPLEMENT_APP_NO_MAIN(AegisubApp);

#ifdef __WXMSW__
extern "C" int WINAPI WinMain(HINSTANCE instance, HINSTANCE previous, wxCmdLineArgType command, int show) {
	wxDISABLE_DEBUG_SUPPORT();
	int count = 0;
	auto args = CommandLineToArgvW(GetCommandLineW(), &count);
	auto mode = args && count > 1 ? std::wstring_view(args[1]) : std::wstring_view{};
	bool stdio_mode = mode == L"--mcp-stdio";
	bool headless = mode == L"--mcp-headless";
	LocalFree(args);
	if (stdio_mode) return count == 2 ? mcp::run_stdio() : 1;
	if (headless) return count == 2 ? mcp::run_headless() : 1;
	return wxEntry(instance, previous, command, show);
}
#else
int main(int argc, char **argv) {
	wxDISABLE_DEBUG_SUPPORT();
	if (argc > 1 && std::string_view(argv[1]) == "--mcp-stdio") return argc == 2 ? mcp::run_stdio() : 1;
	if (argc > 1 && std::string_view(argv[1]) == "--mcp-headless") return argc == 2 ? mcp::run_headless() : 1;
	return wxEntry(argc, argv);
}
#endif

[[maybe_unused]] static const char *LastStartupState = nullptr;

/// Get an absolute path from an environment variable, if it's set and non-empty
/// @param directory Whether the path should be a directory, so that it's
///                  ignored if it's a file (which agi::Path would treat as
///                  meaning its parent directory)
static std::optional<agi::fs::path> PathFromEnv(const char *name, bool directory) {
	auto value = agi::util::GetEnv(name);
	if (!value || value->empty())
		return std::nullopt;
	auto absolute = agi::fs::Absolute(agi::fs::path(*value));
	if (directory && agi::fs::FileExists(absolute)) {
		LOG_W("main") << name << " is set to " << absolute << ", which is a file rather than a directory; ignoring it";
		return std::nullopt;
	}
	return absolute;
}

agi::fs::path config::InitPaths() {
	// Use the same profile for a GUI session and a standalone MCP client.
	if (auto data_dir = PathFromEnv("AEGISUB_DATA_DIR", true))
		path->SetToken("?data", *data_dir);
	auto user_dir = PathFromEnv("AEGISUB_USER_DIR", true);
#ifdef __WXMSW__
	if (!user_dir) {
		try {
			// A readable configuration alongside the executable selects portable mode.
			agi::io::Open(path->Decode("?data/config.json"));
			user_dir = path->Decode("?data");
		}
		catch (agi::fs::FileSystemError const&) { }
	}
#endif
	if (user_dir) path->SetUserDir(*user_dir);
	return PathFromEnv("AEGISUB_CONFIG", false).value_or(path->Decode("?user/config.json"));
}

static void MigrateVideoScrollOptions() {
	auto disable_scroll = OPT_SET("Video/Disable Scroll Zoom");
	auto zoom_by_default = OPT_SET("Video/Default to Video Zoom");
	auto reverse_zoom = OPT_SET("Video/Reverse Zoom");
	if (disable_scroll->GetBool()) {
		OPT_SET("Video/Scroll Action")->SetInt(6);
		OPT_SET("Video/Ctrl Scroll Action")->SetInt(6);
		OPT_SET("Video/Shift Scroll Action")->SetInt(6);
	}
	else if (zoom_by_default->GetBool() || reverse_zoom->GetBool()) {
		int content_zoom = reverse_zoom->GetBool() ? 3 : 2;
		int window_zoom = reverse_zoom->GetBool() ? 1 : 0;
		OPT_SET("Video/Scroll Action")->SetInt(zoom_by_default->GetBool() ? content_zoom : window_zoom);
		OPT_SET("Video/Ctrl Scroll Action")->SetInt(zoom_by_default->GetBool() ? window_zoom : content_zoom);
	}
	else return;

	disable_scroll->Reset();
	zoom_by_default->Reset();
	reverse_zoom->Reset();
}

#ifdef WITH_STARTUPLOG
#define StartupLog(a) MessageBox(0, L ## a, L"Aegisub startup log", 0)
#else
#define StartupLog(a) LastStartupState = a
#endif

void AegisubApp::OnAssertFailure(const wxChar *file, int line, const wxChar *func, const wxChar *cond, const wxChar *msg) {
	LOG_A("wx/assert") << wxString(file) << ":" << line << ":" << wxString(func) << "() " << wxString(cond) << ": " << wxString(msg);
	wxApp::OnAssertFailure(file, line, func, cond, msg);
}

AegisubApp::AegisubApp() {
	// http://trac.wxwidgets.org/ticket/14302
	wxSetEnv("UBUNTU_MENUPROXY", "0");

	// Fallback to X11 if wxGTK implementation is build without Wayland EGL support
	// Fix https://github.com/TypesettingTools/Aegisub/issues/233
	#if defined(__WXGTK__) && !wxUSE_GLCANVAS_EGL && !wxHAS_EGL
		std::string xdg_session_type = agi::util::GetEnv("XDG_SESSION_TYPE").value_or("");
		std::string wayland_display  = agi::util::GetEnv("WAYLAND_DISPLAY").value_or("");
		std::string gdk_backend  = agi::util::GetEnv("GDK_BACKEND").value_or("");	// Do not override GDK_BACKEND if it's already manually set

		if ((xdg_session_type == "wayland" || wayland_display.find("wayland") != std::string::npos) && gdk_backend != "x11") {
			printf("Warning: Running on Wayland, but wxWidgets is not compiled with EGL support.");
			if (gdk_backend.empty()) {
				printf(" Falling back to X11.");
				wxSetEnv("GDK_BACKEND", "x11");
			} else {
				printf(" Set GDK_BACKEND=x11 to run Aegisub under X11.");
			}
			printf("\n");
		}
	#endif

}

namespace {
wxDEFINE_EVENT(EVT_CALL_THUNK, ValueEvent<agi::dispatch::Thunk>);
}

/// Message displayed when an exception has occurred.
static wxString exception_message = "Oops, Aegisub has crashed!\n\nAn attempt has been made to save a copy of your file to:\n\n%s\n\nAegisub will now close.";

/// @brief Gets called when application starts.
/// @return bool
bool AegisubApp::OnInit() {
	// App name (yeah, this is a little weird to get rid of an odd warning)
#if defined(__WXMSW__) || defined(__WXMAC__)
	SetAppName("Aegisub");
#else
	SetAppName("aegisub");
#endif
	SetAppDisplayName("Aegisub smzase");

	// The logger isn't created on demand on background threads, so force it to
	// be created now
	(void)wxLog::GetActiveTarget();

	agi::util::InitLocale();

	agi::dispatch::Init([](agi::dispatch::Thunk f) {
		auto evt = new ValueEvent<agi::dispatch::Thunk>(EVT_CALL_THUNK, -1, std::move(f));
		wxTheApp->QueueEvent(evt);
	});

	wxTheApp->Bind(EVT_CALL_THUNK, [this](ValueEvent<agi::dispatch::Thunk>& evt) {
		try {
			evt.Get()();
		}
		catch (...) {
			OnExceptionInMainLoop();
		}
	});

	config::path = new agi::Path;

	agi::log::log = new agi::log::LogSink;
#ifdef _DEBUG
	agi::log::log->Subscribe(std::make_unique<agi::log::EmitSTDOUT>());
#endif

	// Let the environment relocate Aegisub's files, e.g. to run an uninstalled
	// build against the source tree or to start with a clean profile:
	// AEGISUB_DATA_DIR replaces ?data (the bundled files), AEGISUB_USER_DIR
	// is used for all per-user files instead of the platform's default
	// locations (or the install dir in portable mode), and AEGISUB_CONFIG is
	// the config file to use instead of the one in the user dir
	StartupLog("Load local configuration");
	auto config_file = config::InitPaths();
	crash_writer::Initialize(config::path->Decode("?state"));

	StartupLog("Create log writer");
	auto path_log = config::path->Decode("?state/log/");
	agi::log::log->Subscribe(std::make_unique<agi::log::JsonEmitter>(path_log));
	CleanCache(path_log, "*.json", 10, 100);

	LOG_D("path/init") << "Filled platform paths:";
	for (auto const token : { "?data", "?user", "?state", "?cache", "?dictionary" }) {
		LOG_D("path/init") << agi::format("  %s = %s", token, config::path->Decode(token).string());
	}

	StartupLog("Load user configuration");
	try {
		config::opt = new agi::Options(config_file, GET_DEFAULT_CONFIG(default_config));
	} catch (agi::Exception& e) {
		LOG_E("config/init") << "Caught exception: " << e.GetMessage();
	}

	try {
		// Preserve existing --mcp-stdio clients which target an editor. Older
		// profiles stored the standalone mode as a third transport instead.
		bool has_headless = false;
		agi::signal::Connection headless_option = OPT_SUB("MCP/Headless", [&] { has_headless = true; });
		config::opt->ConfigUser();
		auto transport = OPT_SET("MCP/Transport");
		if (transport->GetString() == "headless") {
			transport->SetString("stdio");
			OPT_SET("MCP/Headless")->SetBool(true);
		}
		else if (!has_headless && transport->GetString() == "stdio" && OPT_GET("MCP/Enabled")->GetBool())
			OPT_SET("MCP/Headless")->SetBool(false);
	}
	catch (agi::Exception const& err) {
		wxMessageBox(fmt_tl("Configuration file is invalid. Error reported:\n%s", err.GetMessage()), _("Error"));
	}

#ifdef _WIN32
	StartupLog("Load installer configuration");
	if (OPT_GET("App/First Start")->GetBool()) {
		try {
			auto installer_config = agi::io::Open(config::path->Decode("?data/installer_config.json"));
			config::opt->ConfigNext(*installer_config.get());
		} catch (agi::fs::FileSystemError const&) {
			// Not an error obviously as the user may not have used the installer
		}
	}
#endif

	if (OPT_GET("Audio/Player")->GetString() == "Xaudio2")
		OPT_SET("Audio/Player")->SetString("XAudio2");

	MigrateVideoScrollOptions();

#ifdef __WXMSW__
	dpi::enabled = OPT_GET("App/High DPI")->GetBool();
#endif

#if defined(__WXMSW__) && wxVERSION_NUMBER >= 3300
	if (OPT_GET("App/Dark Mode")->GetBool()) {
		MSWEnableDarkMode(wxApp::DarkMode_Always);
	}
#endif

	// Init commands.
	cmd::init_builtin_commands();

	// Init hotkeys
	hotkey::init();

	StartupLog("Load MRU");
	config::mru = new agi::MRUManager(config::path->Decode("?state/mru.json"), GET_DEFAULT_CONFIG(default_mru), config::opt);

	agi::util::SetThreadName("AegiMain");

	StartupLog("Inside OnInit");
	try {
		// Initialize randomizer
		StartupLog("Initialize random generator");
		srand(time(nullptr));

		// locale for loading options
		StartupLog("Set initial locale");
		setlocale(LC_NUMERIC, "C");
		setlocale(LC_CTYPE, "C");

		// Crash handling
#if (!defined(_DEBUG) || defined(WITH_EXCEPTIONS)) && (wxUSE_ON_FATAL_EXCEPTION+0)
		StartupLog("Install exception handler");
		wxHandleFatalExceptions(true);
#endif

		StartupLog("Store options back");
		OPT_SET("Version/Last Version")->SetInt(GetSVNRevision());

		StartupLog("Initialize final locale");

		// Set locale
		auto lang = OPT_GET("App/Language")->GetString();
		if (lang.empty() || (lang != "en_US" && !locale.HasLanguage(lang))) {
			lang = locale.PickLanguage();
			OPT_SET("App/Language")->SetString(lang);
		}
		locale.Init(lang);

#ifdef __APPLE__
		// When run from an app bundle, LC_CTYPE defaults to "C", which breaks on
		// anything involving unicode and in some cases number formatting.
		// The right thing to do here would be to query CoreFoundation for the user's
		// locale and add .UTF-8 to that, but :effort:
		setlocale(LC_CTYPE, "en_US.UTF-8");
#endif

		exception_message = _("Oops, Aegisub has crashed!\n\nAn attempt has been made to save a copy of your file to:\n\n%s\n\nAegisub will now close.");

		agi::xdp_utils::Initialize();

		// Load plugins
		Automation4::ScriptFactory::Register(std::make_unique<Automation4::LuaScriptFactory>());
		libass::CacheFonts();

		// Load export filters
		StartupLog("Register export filters");
		AssExportFilterChain::Register(std::make_unique<AssFixStylesFilter>());
		AssExportFilterChain::Register(std::make_unique<AssTransformFramerateFilter>());

		StartupLog("Start loading global Automation scripts");
		config::global_scripts = new Automation4::AutoloadScriptManager(OPT_GET("Path/Automation/Autoload")->GetString());

		StartupLog("Install PNG handler");
		wxImage::AddHandler(new wxPNGHandler);

		// Open main frame
		StartupLog("Create main window");
		NewProjectContext();

		// Version checker
		StartupLog("Possibly perform automatic updates check");
		if (OPT_GET("App/First Start")->GetBool()) {
			OPT_SET("App/First Start")->SetBool(false);
#ifdef WITH_UPDATE_CHECKER
			int result = wxMessageBox(_("Do you want Aegisub to check for updates whenever it starts? You can still do it manually via the Help menu."),_("Check for updates?"), wxYES_NO | wxCENTER);
			OPT_SET("App/Auto/Check For Updates")->SetBool(result == wxYES);
			try {
				config::opt->Flush();
			}
			catch (agi::fs::FileSystemError const& e) {
				wxMessageBox(to_wx(e.GetMessage()), _("Error saving config file"), wxOK | wxICON_ERROR | wxCENTER);
			}
#endif
		}

#ifdef WITH_UPDATE_CHECKER
		PerformVersionCheck(false);
#endif

		// Get parameter subs
		StartupLog("Parse command line");
		auto const& args = argv.GetArguments();
		if (args.size() > 1)
			OpenFiles(wxArrayStringsAdapter(args.size() - 1, &args[1]));
		mcp::start();
	}
	catch (agi::Exception const& e) {
		wxMessageBox(to_wx(e.GetMessage()), _("Fatal error while initializing"));
		return false;
	}
	catch (std::exception const& e) {
		wxMessageBox(to_wx(e.what()), _("Fatal error while initializing"));
		return false;
	}
#ifndef _DEBUG
	catch (...) {
		wxMessageBox(_("Unhandled exception"), _("Fatal error while initializing"));
		return false;
	}
#endif

	StartupLog("Clean old autosave files");
	CleanCache(config::path->Decode(OPT_GET("Path/Auto/Save")->GetString()), "*.AUTOSAVE.ass", 100, 1000);

	StartupLog("Initialization complete");
	return true;
}

int AegisubApp::OnExit() {
	mcp::stop();
	for (auto frame : frames)
		delete frame;
	frames.clear();

	if (wxTheClipboard->Open()) {
		wxTheClipboard->Flush();
		wxTheClipboard->Close();
	}

	// Finish outstanding loads while Lua, the registries and options are alive.
	delete config::global_scripts;
	config::global_scripts = nullptr;
	delete config::opt;
	delete config::mru;
	hotkey::clear();
	cmd::clear();

	AssExportFilterChain::Clear();

	agi::xdp_utils::Cleanup();

	// Keep this last!
	delete agi::log::log;
	crash_writer::Cleanup();

	return wxApp::OnExit();
}

agi::Context& AegisubApp::NewProjectContext() {
	auto frame = new FrameMain;
	active_project_id = frame->context->project_id = next_project_id++;
	frame->Bind(wxEVT_ACTIVATE, [this, id = active_project_id](wxActivateEvent &event) {
		if (event.GetActive()) active_project_id = id;
		event.Skip();
	});
	frame->Bind(wxEVT_DESTROY, [=, this](wxWindowDestroyEvent& evt) {
		if (evt.GetWindow() != frame) {
			evt.Skip();
			return;
		}

		frames.erase(remove(begin(frames), end(frames), frame), end(frames));
		if (frames.empty()) {
			ExitMainLoop();
		}
	});
	frames.push_back(frame);
	return *frame->context;
}

std::vector<agi::Context *> AegisubApp::ProjectContexts() const {
	std::vector<agi::Context *> result;
	for (auto frame : frames) {
		if (frame->IsBeingDeleted() || !frame->context || !frame->context->dialog) continue;
		result.push_back(frame->context.get());
		if (frame->context->project_id == active_project_id)
			std::swap(result.front(), result.back());
	}
	return result;
}

void AegisubApp::CloseAll() {
	for (auto frame : frames) {
		if (!frame->Close())
			break;
	}
}

void AegisubApp::UnhandledException([[maybe_unused]] bool stackWalk) {
#if (!defined(_DEBUG) || defined(WITH_EXCEPTIONS)) && (wxUSE_ON_FATAL_EXCEPTION+0)
	bool any = false;
	agi::fs::path path;
	for (auto& frame : frames) {
		auto c = frame->context.get();
		if (!c || !c->ass || !c->subsController) continue;

		path = config::path->Decode("?state/recovered");
		agi::fs::CreateDirectory(path);

		auto filename = c->subsController->Filename().stem();
		filename.replace_extension(agi::format("%s.ass", agi::util::strftime("%Y-%m-%d-%H-%M-%S")));
		path /= filename;
		c->subsController->Save(path);

		any = true;
	}

	if (stackWalk)
		crash_writer::Write();

	if (any) {
		// Inform user of crash.
		wxMessageBox(agi::wxformat(exception_message, path), _("Program error"), wxOK | wxICON_ERROR | wxCENTER, nullptr);
	}
	else if (LastStartupState) {
		wxMessageBox(fmt_tl("Aegisub has crashed while starting up!\n\nThe last startup step attempted was: %s.", LastStartupState), _("Program error"), wxOK | wxICON_ERROR | wxCENTER);
	}
#endif
}

void AegisubApp::OnUnhandledException() {
	UnhandledException(false);
}

void AegisubApp::OnFatalException() {
	UnhandledException(true);
}

#define SHOW_EXCEPTION(str) \
	wxMessageBox(fmt_tl("An unexpected error has occurred. Please save your work and restart Aegisub.\n\nError Message: %s", str), \
				_("Exception in event handler"), wxOK | wxICON_ERROR | wxCENTER | wxSTAY_ON_TOP)
bool AegisubApp::OnExceptionInMainLoop() {
	try {
		throw;
	}
	catch (const agi::Exception &e) {
		SHOW_EXCEPTION(to_wx(e.GetMessage()));
	}
	catch (const std::exception &e) {
		SHOW_EXCEPTION(to_wx(e.what()));
	}
	catch (...) {
		SHOW_EXCEPTION("Unknown error");
	}
	return true;
}

#undef SHOW_EXCEPTION

int AegisubApp::OnRun() {
	std::string error;

	try {
		return MainLoop();
	}
	catch (const std::exception &e) { error = std::string("std::exception: ") + e.what(); }
	catch (const agi::Exception &e) { error = "agi::exception: " + e.GetMessage(); }
	catch (...) { error = "Program terminated in error."; }

	// Report errors
	if (!error.empty()) {
		crash_writer::Write(error);
		OnUnhandledException();
	}

	ExitMainLoop();
	return 1;
}

void AegisubApp::MacOpenFiles(wxArrayString const& filenames) {
	OpenFiles(filenames);
}

void AegisubApp::OpenFiles(wxArrayStringsAdapter filenames) {
	std::vector<agi::fs::path> files;
	for (size_t i = 0; i < filenames.GetCount(); ++i)
		files.push_back(from_wx(filenames[i]));
	if (!files.empty())
		frames[0]->context->project->LoadList(files);
}
