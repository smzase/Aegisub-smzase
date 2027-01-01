// Copyright (c) 2010, Amar Takhar <verm@aegisub.org>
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

/// @file preferences.cpp
/// @brief Preferences dialogue
/// @ingroup configuration_ui

#include "preferences.h"

#include "ass_style_storage.h"
#include "audio_provider_factory.h"
#include "audio_renderer_waveform.h"
#include "command/command.h"
#include "compat.h"
#include "dpi.h"
#include "help_button.h"
#include "hotkey_data_view_model.h"
#include "include/aegisub/audio_player.h"
#include "include/aegisub/hotkey.h"
#include "include/aegisub/subtitles_provider.h"
#include "libresrc/libresrc.h"
#include "mcp_server.h"
#include "options.h"
#include "preferences_base.h"
#include "utils.h"
#include "video_provider_manager.h"

#ifdef WITH_PORTAUDIO
#include "audio_player_portaudio.h"
#endif

#ifdef WITH_FFMS2
#include <ffms.h>
#endif

#include <libaegisub/hotkey.h>

#include <algorithm>
#include <unordered_set>

#include <wx/checkbox.h>
#include <wx/choice.h>
#include <wx/button.h>
#include <wx/combobox.h>
#include <wx/dc.h>
#include <wx/display.h>
#include <wx/event.h>
#include <wx/listctrl.h>
#include <wx/msgdlg.h>
#include <wx/srchctrl.h>
#include <wx/sizer.h>
#include <wx/spinctrl.h>
#include <wx/statbox.h>
#include <wx/stattext.h>
#include <wx/stdpaths.h>
#include <wx/treebook.h>
#include <wx/treectrl.h>

namespace {
wxArrayString get_registered_commands() {
	wxArrayString commands = to_wx(cmd::get_registered_commands());
	commands.Sort();
	return commands;
}

#ifdef __APPLE__
void add_current_hotkey_commands(wxArrayString& commands, HotkeyDataViewModel *model, wxDataViewItem const& parent) {
	wxDataViewItemArray children;
	model->GetChildren(parent, children);

	for (auto const& child : children) {
		wxVariant value;
		model->GetValue(value, child, 1);
		wxString command = value.GetString();
		if (commands.Index(command) == wxNOT_FOUND)
			commands.Add(command);

		if (model->IsContainer(child))
			add_current_hotkey_commands(commands, model, child);
	}
}

wxArrayString get_hotkey_command_choices(HotkeyDataViewModel *model) {
	wxArrayString commands = get_registered_commands();
	if (commands.Index("") == wxNOT_FOUND)
		commands.Add("");

	add_current_hotkey_commands(commands, model, wxDataViewItem(nullptr));
	commands.Sort();
	return commands;
}
#endif

/// General preferences page
void General(OptionPage *p) {
	auto general = p->PageSizer(_("General"));
	p->OptionAdd(general, _("Check for updates on startup"), "App/Auto/Check For Updates");
	p->OptionAdd(general, _("Show main toolbar"), "App/Show Toolbar");
	p->OptionAdd(general, _("Save UI state in subtitles files"), "App/Save UI State");
	p->CellSkip(general);

	p->OptionAdd(general, _("Toolbar Icon Size"), "App/Toolbar Icon Size");
	wxString autoload_modes[] = { _("Never"), _("Always"), _("Ask") };
	wxArrayString autoload_modes_arr(3, autoload_modes);
	p->OptionChoice(general, _("Automatically load linked files"), autoload_modes_arr, "App/Auto/Load Linked Files");
	p->OptionAdd(general, _("Undo Levels"), "Limits/Undo Levels", {.min = 2, .max = 10000});

	auto recent = p->PageSizer(_("Recently Used Lists"));
	p->OptionAdd(recent, _("Files"), "Limits/MRU", {.min = 0, .max = 16});
	p->OptionAdd(recent, _("Find/Replace"), "Limits/Find Replace");
}

void General_DefaultStyles(OptionPage *p) {
	auto staticbox = new wxStaticBoxSizer(wxVERTICAL, p, _("Default style catalogs"));
	p->sizer->Add(staticbox, 0, wxEXPAND, 5);
	p->sizer->AddSpacer(8);

	auto instructions = new wxStaticText(staticbox->GetStaticBox(), wxID_ANY, _("The chosen style catalogs will be loaded when you start a new file or import files in the various formats.\n\nYou can set up style catalogs in the Style Manager."));
	instructions->Wrap(dpi::FromDIP(p, 400));
	staticbox->Add(instructions, 0, wxALL, 5);
	staticbox->AddSpacer(16);

	auto general = new wxFlexGridSizer(2, 5, 5);
	general->AddGrowableCol(0, 1);
	staticbox->Add(general, 1, wxEXPAND, 5);

	// Build a list of available style catalogs, and wished-available ones
	auto const& avail_catalogs = AssStyleStorage::GetCatalogs();
	std::unordered_set<std::string> catalogs_set(begin(avail_catalogs), end(avail_catalogs));
	// Always include one named "Default" even if it doesn't exist (ensure there is at least one on the list)
	catalogs_set.insert("Default");
	// Include all catalogs named in the existing configuration
	static const char *formats[] = { "ASS", "MicroDVD", "SRT", "TTXT", "TXT" };
	for (auto formatname : formats)
		catalogs_set.insert(OPT_GET("Subtitle Format/" + std::string(formatname) + "/Default Style Catalog")->GetString());
	// Sorted version
	wxArrayString catalogs;
	for (auto const& cn : catalogs_set)
		catalogs.Add(to_wx(cn));
	catalogs.Sort();

	PageSection section = {general, staticbox->GetStaticBox()};

	p->OptionChoice(section, _("New files"), catalogs, "Subtitle Format/ASS/Default Style Catalog");
	p->OptionChoice(section, _("MicroDVD import"), catalogs, "Subtitle Format/MicroDVD/Default Style Catalog");
	p->OptionChoice(section, _("SRT import"), catalogs, "Subtitle Format/SRT/Default Style Catalog");
	p->OptionChoice(section, _("TTXT import"), catalogs, "Subtitle Format/TTXT/Default Style Catalog");
	p->OptionChoice(section, _("Plain text import"), catalogs, "Subtitle Format/TXT/Default Style Catalog");
}

/// Audio preferences page
void Audio(OptionPage *p) {
	auto general = p->PageSizer(_("Options"));
	p->OptionAdd(general, _("Default mouse wheel to zoom"), "Audio/Wheel Default to Zoom");
	p->OptionAdd(general, _("Lock scroll on cursor"), "Audio/Lock Scroll on Cursor");
	p->OptionAdd(general, _("Snap markers by default"), "Audio/Snap/Enable");
	p->OptionAdd(general, _("Auto-focus on mouse over"), "Audio/Auto/Focus");
	p->OptionAdd(general, _("Play audio when stepping in video"), "Audio/Plays When Stepping Video");
	p->OptionAdd(general, _("Left-click-drag moves end marker"), "Audio/Drag Timing");
	p->OptionAdd(general, _("Default timing length (ms)"), "Timing/Default Duration", {.min = 0, .max = 36000});
	p->OptionAdd(general, _("Default lead-in length (ms)"), "Audio/Lead/IN", {.min = 0, .max = 36000});
	p->OptionAdd(general, _("Default lead-out length (ms)"), "Audio/Lead/OUT", {.min = 0, .max = 36000});

	p->OptionAdd(general, _("Marker drag-start sensitivity (px)"), "Audio/Start Drag Sensitivity", {.min = 1, .max = 15});
	p->OptionAdd(general, _("Line boundary thickness (px)"), "Audio/Line Boundaries Thickness", {.min = 1, .max = 5});
	p->OptionAdd(general, _("Maximum snap distance (px)"), "Audio/Snap/Distance", {.min = 0, .max = 25});

	const wxString dtl_arr[] = { _("Don't show"), _("Show previous"), _("Show previous and next"), _("Show all") };
	wxArrayString choice_dtl(4, dtl_arr);
	p->OptionChoice(general, _("Show inactive lines"), choice_dtl, "Audio/Inactive Lines Display Mode");
	p->CellSkip(general);
	p->OptionAdd(general, _("Include commented inactive lines"), "Audio/Display/Draw/Inactive Comments");

	auto display = p->PageSizer(_("Display Visual Options"));
	p->OptionAdd(display, _("Keyframes in dialogue mode"), "Audio/Display/Draw/Keyframes in Dialogue Mode");
	p->OptionAdd(display, _("Keyframes in karaoke mode"), "Audio/Display/Draw/Keyframes in Karaoke Mode");
	p->OptionAdd(display, _("Cursor time"), "Audio/Display/Draw/Cursor Time");
	p->OptionAdd(display, _("Video position"), "Audio/Display/Draw/Video Position");
	p->OptionAdd(display, _("Seconds boundaries"), "Audio/Display/Draw/Seconds");
	p->CellSkip(display);
	p->OptionChoice(display, _("Waveform Style"), AudioWaveformRenderer::GetWaveformStyles(), "Audio/Display/Waveform Style");

	auto label = p->PageSizer(_("Audio labels"));
	p->OptionFont(label, "Audio/Karaoke/");
}

/// Video preferences page
void Video(OptionPage *p) {
	auto general = p->PageSizer(_("Options"));
	p->OptionAdd(general, _("Show keyframes in slider"), "Video/Slider/Show Keyframes");
	p->CellSkip(general);
	p->OptionAdd(general, _("Only show visual tools when mouse is over video"), "Tool/Visual/Autohide");
	p->CellSkip(general);
	p->OptionAdd(general, _("Seek video to line start on selection change"), "Video/Subtitle Sync");
	p->CellSkip(general);
	p->OptionAdd(general, _("Automatically open audio when opening video"), "Video/Open Audio");
	p->CellSkip(general);

	const wxString cscroll_arr[] = {_("Resizes the video box"), _("Resizes the video box (reversed)"), _("Zooms the video"), _("Zooms the video (reversed)"), _("Pans the video"), _("Pans the video (X/Y swapped)"), _("Does nothing")};
	wxArrayString choice_scroll(7, cscroll_arr);
	p->OptionChoice(general, _("Scrolling on the video display"), choice_scroll, "Video/Scroll Action");
	p->OptionChoice(general, _("Ctrl+Scrolling on the video display"), choice_scroll, "Video/Ctrl Scroll Action");
	p->OptionChoice(general, _("Shift+Scrolling on the video display"), choice_scroll, "Video/Shift Scroll Action");

	const wxString czoom_arr[24] = { "12.5%", "25%", "37.5%", "50%", "62.5%", "75%", "87.5%", "100%", "112.5%", "125%", "137.5%", "150%", "162.5%", "175%", "187.5%", "200%", "212.5%", "225%", "237.5%", "250%", "262.5%", "275%", "287.5%", "300%" };
	wxArrayString choice_zoom(24, czoom_arr);
	p->OptionChoice(general, _("Default Zoom"), choice_zoom, "Video/Default Zoom");

	p->OptionAdd(general, _("Fast jump step in frames"), "Video/Slider/Fast Jump Step");

	const wxString cscr_arr[3] = { "?video", "?script", "." };
	wxArrayString scr_res(3, cscr_arr);
	p->OptionChoice(general, _("Screenshot save path"), scr_res, "Path/Screenshot");

	auto resolution = p->PageSizer(_("Script Resolution"));
	wxControl *autocb = p->OptionAdd(resolution, _("Use resolution of first video opened"), "Subtitle/Default Resolution/Auto");
	p->CellSkip(resolution);
	p->DisableIfChecked(autocb,
		p->OptionAdd(resolution, _("Default width"), "Subtitle/Default Resolution/Width"));
	p->DisableIfChecked(autocb,
		p->OptionAdd(resolution, _("Default height"), "Subtitle/Default Resolution/Height"));

	const wxString cres_arr[] = {_("Never"), _("Ask"), _("Always resample")};
	wxArrayString choice_res(3, cres_arr);
	p->OptionChoice(resolution, _("Match video resolution on open"), choice_res, "Video/PlayRes Mismatch");

	auto layoutres = p->PageSizer(_("Layout Resolution"));

	const wxString cnolayoutres_arr[] = {_("Never"), _("Ask"), _("Always set"), _("Always set from script resolution")};
	wxArrayString choice_nolayoutres(4, cnolayoutres_arr);
	p->OptionChoice(layoutres, _("Set layout resolution from video on open"), choice_nolayoutres, "Video/No LayoutRes in Script");

	const wxString clayoutresmismatch_arr[] = {_("Never"), _("When aspect ratio changes"), _("Always")};
	wxArrayString choice_layoutresmismatch(3, clayoutresmismatch_arr);
	p->OptionChoice(layoutres, _("Prompt on layout resolution mismatch"), choice_layoutresmismatch, "Video/LayoutRes Mismatch");

	auto ycbcr = p->PageSizer(_("YCbCr Matrix"));
	p->OptionAdd(ycbcr, _("Warn on untagged video color matrix"), "Video/Untagged Matrix Warning");
	p->OptionAdd(ycbcr, _("Warn on HDR/WCG video"), "Video/HDR Video Warning");

	const wxString cnoycbcr_arr[] = {_("Never"), _("Ask"), _("Always set")};
	wxArrayString choice_noycbcr(3, cnoycbcr_arr);
	p->OptionChoice(ycbcr, _("Use video's YCbCr Matrix when script has no matrix set"), choice_noycbcr, "Video/No YCbCr Matrix in Script");

	const wxString cmisycbcr_arr[] = {_("Never"), _("Ask"), _("Always set")};
	wxArrayString choice_misycbcr(3, cmisycbcr_arr);
	p->OptionChoice(ycbcr, _("Match video's YCbCr Matrix on open"), choice_misycbcr, "Video/YCbCr Matrix Mismatch");
}

/// Interface preferences page
void Interface(OptionPage *p) {
#ifdef __WXMSW__
	auto general = p->PageSizer(_("General"));
	p->OptionAdd(general, _("Enable high DPI scaling"), "App/High DPI");
#endif

	auto edit_box = p->PageSizer(_("Edit Box"));
	p->OptionAdd(edit_box, _("Enable call tips"), "App/Call Tips");
	p->OptionAdd(edit_box, _("Overwrite in time boxes"), "Subtitle/Time Edit/Insert Mode");
	p->OptionAdd(edit_box, _("Shift+Enter adds \\n"), "Subtitle/Edit Box/Soft Line Break");
	p->OptionAdd(edit_box, _("Enable syntax highlighting"), "Subtitle/Highlight/Syntax");
	p->OptionBrowse(edit_box, _("Dictionaries path"), "Path/Dictionary");
	p->OptionFont(edit_box, "Subtitle/Edit Box/");

	auto character_count = p->PageSizer(_("Character Counter"));
	p->OptionAdd(character_count, _("Maximum characters per line"), "Subtitle/Character Limit", {.min = 0, .max = 1000});
	p->OptionAdd(character_count, _("Characters Per Second Warning Threshold"), "Subtitle/Character Counter/CPS Warning Threshold", {.min = 0, .max = 1000});
	p->OptionAdd(character_count, _("Characters Per Second Error Threshold"), "Subtitle/Character Counter/CPS Error Threshold", {.min = 0, .max = 1000});
	p->OptionAdd(character_count, _("Ignore whitespace"), "Subtitle/Character Counter/Ignore Whitespace");
	p->OptionAdd(character_count, _("Ignore punctuation"), "Subtitle/Character Counter/Ignore Punctuation");

	auto grid = p->PageSizer(_("Grid"));
	p->OptionAdd(grid, _("Focus grid on click"), "Subtitle/Grid/Focus Allow");
	p->OptionAdd(grid, _("Highlight visible subtitles"), "Subtitle/Grid/Highlight Subtitles in Frame");
	p->OptionAdd(grid, _("Hide overrides symbol"), "Subtitle/Grid/Hide Overrides Char");
	p->OptionFont(grid, "Subtitle/Grid/");

	auto tl_assistant = p->PageSizer(_("Translation Assistant"));
	p->OptionAdd(tl_assistant, _("Skip over whitespace"), "Tool/Translation Assistant/Skip Whitespace");

	auto visual_tools = p->PageSizer(_("Visual Typesetting Tools"));
	p->OptionAdd(visual_tools, _("Shape handle size"), "Tool/Visual/Shape Handle Size");

	auto color_picker = p->PageSizer(_("Colour Picker"));
	p->OptionAdd(color_picker, _("Restrict Screen Picker to Window"), "Tool/Colour Picker/Restrict to Window");

#if defined(__WXMSW__) && wxVERSION_NUMBER >= 3300
	auto dark_mode = p->PageSizer(_("Dark Mode"));
	p->OptionAdd(dark_mode, _("Enable experimental dark mode (restart required)"), "App/Dark Mode");
#endif
}

/// Interface Colours preferences subpage
void Interface_Colours(OptionPage *p) {
	wxSizer *main_sizer = new wxBoxSizer(wxHORIZONTAL);
	main_sizer->Add(p->sizer, 1, wxEXPAND);

	auto audio = p->PageSizer(_("Audio Display"));
	p->OptionAdd(audio, _("Play cursor"), "Colour/Audio Display/Play Cursor");
	p->OptionAdd(audio, _("Current frame range"), "Colour/Audio Display/Current Frame Range", {.alpha = true});
	p->OptionAdd(audio, _("Previous frame range"), "Colour/Audio Display/Previous Frame Range", {.alpha = true});
	p->OptionAdd(audio, _("Line boundary start"), "Colour/Audio Display/Line boundary Start");
	p->OptionAdd(audio, _("Line boundary end"), "Colour/Audio Display/Line boundary End");
	p->OptionAdd(audio, _("Line boundary inactive line"), "Colour/Audio Display/Line Boundary Inactive Line");
	p->OptionAdd(audio, _("Syllable boundaries"), "Colour/Audio Display/Syllable Boundaries");
	p->OptionAdd(audio, _("Seconds boundaries"), "Colour/Audio Display/Seconds Line");

	auto syntax = p->PageSizer(_("Syntax Highlighting"));
	p->OptionAdd(syntax, _("Background"), "Colour/Subtitle/Background");
	p->OptionAdd(syntax, _("Normal"), "Colour/Subtitle/Syntax/Normal");
	p->OptionAdd(syntax, _("Comments"), "Colour/Subtitle/Syntax/Comment");
	p->OptionAdd(syntax, _("Drawing Commands"), "Colour/Subtitle/Syntax/Drawing Command");
	p->OptionAdd(syntax, _("Drawing X Coords"), "Colour/Subtitle/Syntax/Drawing X");
	p->OptionAdd(syntax, _("Drawing Y Coords"), "Colour/Subtitle/Syntax/Drawing Y");
	p->OptionAdd(syntax, _("Underline Spline Endpoints"), "Colour/Subtitle/Syntax/Underline/Drawing Endpoint");
	p->CellSkip(syntax);
	p->OptionAdd(syntax, _("Brackets"), "Colour/Subtitle/Syntax/Brackets");
	p->OptionAdd(syntax, _("Slashes and Parentheses"), "Colour/Subtitle/Syntax/Slashes");
	p->OptionAdd(syntax, _("Tags"), "Colour/Subtitle/Syntax/Tags");
	p->OptionAdd(syntax, _("Parameters"), "Colour/Subtitle/Syntax/Parameters");
	p->OptionAdd(syntax, _("Error"), "Colour/Subtitle/Syntax/Error");
	p->OptionAdd(syntax, _("Error Background"), "Colour/Subtitle/Syntax/Background/Error");
	p->OptionAdd(syntax, _("Line Break"), "Colour/Subtitle/Syntax/Line Break");
	p->OptionAdd(syntax, _("Karaoke templates"), "Colour/Subtitle/Syntax/Karaoke Template");
	p->OptionAdd(syntax, _("Karaoke variables"), "Colour/Subtitle/Syntax/Karaoke Variable");

	p->sizer = new wxBoxSizer(wxVERTICAL);
	main_sizer->AddSpacer(5);
	main_sizer->Add(p->sizer, 1, wxEXPAND);

	auto color_schemes = p->PageSizer(_("Audio Color Schemes"));
	wxArrayString schemes = to_wx(OPT_GET("Audio/Colour Schemes")->GetListString());
	p->OptionChoice(color_schemes, _("Spectrum"), schemes, "Colour/Audio Display/Spectrum");
	p->OptionChoice(color_schemes, _("Waveform"), schemes, "Colour/Audio Display/Waveform");

	auto grid = p->PageSizer(_("Subtitle Grid"));
	p->OptionAdd(grid, _("Standard foreground"), "Colour/Subtitle Grid/Standard");
	p->OptionAdd(grid, _("Standard background"), "Colour/Subtitle Grid/Background/Background");
	p->OptionAdd(grid, _("Selection foreground"), "Colour/Subtitle Grid/Selection");
	p->OptionAdd(grid, _("Selection background"), "Colour/Subtitle Grid/Background/Selection");
	p->OptionAdd(grid, _("Collision foreground"), "Colour/Subtitle Grid/Collision");
	p->OptionAdd(grid, _("In frame background"), "Colour/Subtitle Grid/Background/Inframe");
	p->OptionAdd(grid, _("Comment background"), "Colour/Subtitle Grid/Background/Comment");
	p->OptionAdd(grid, _("Selected comment background"), "Colour/Subtitle Grid/Background/Selected Comment");
	p->OptionAdd(grid, _("Open fold background"), "Colour/Subtitle Grid/Background/Open Fold");
	p->OptionAdd(grid, _("Closed fold background"), "Colour/Subtitle Grid/Background/Closed Fold");
	p->OptionAdd(grid, _("Header background"), "Colour/Subtitle Grid/Header");
	p->OptionAdd(grid, _("Left Column"), "Colour/Subtitle Grid/Left Column");
	p->OptionAdd(grid, _("Active Line Border"), "Colour/Subtitle Grid/Active Border");
	p->OptionAdd(grid, _("Lines"), "Colour/Subtitle Grid/Lines");
	p->OptionAdd(grid, _("CPS Error"), "Colour/Subtitle Grid/CPS Error");

	auto visual_tools = p->PageSizer(_("Visual Typesetting Tools"));
	p->OptionAdd(visual_tools, _("Primary Lines"), "Colour/Visual Tools/Lines Primary");
	p->OptionAdd(visual_tools, _("Secondary Lines"), "Colour/Visual Tools/Lines Secondary");
	p->OptionAdd(visual_tools, _("Primary Highlight"), "Colour/Visual Tools/Highlight Primary");
	p->OptionAdd(visual_tools, _("Secondary Highlight"), "Colour/Visual Tools/Highlight Secondary");

	// Separate sizer to prevent the colors in the visual tools section from getting resized
	auto visual_tools_alpha = p->PageSizer(_("Visual Typesetting Tools Alpha"));
	p->OptionAdd(visual_tools_alpha, _("Shaded Area"), "Colour/Visual Tools/Shaded Area Alpha", {.min = 0, .max = 1, .inc = 0.1});

	p->sizer = main_sizer;
}

/// Backup preferences page
void Backup(OptionPage *p) {
	auto save = p->PageSizer(_("Automatic Save"));
	wxControl *cb = p->OptionAdd(save, _("Enable"), "App/Auto/Save");
	p->CellSkip(save);
	p->EnableIfChecked(cb,
		p->OptionAdd(save, _("Interval in seconds"), "App/Auto/Save Every Seconds", {.min = 1}));
	p->OptionBrowse(save, _("Path"), "Path/Auto/Save", cb, true);
	p->OptionAdd(save, _("Autosave after every change"), "App/Auto/Save on Every Change");

	auto backup = p->PageSizer(_("Automatic Backup"));
	cb = p->OptionAdd(backup, _("Enable"), "App/Auto/Backup");
	p->CellSkip(backup);
	p->OptionBrowse(backup, _("Path"), "Path/Auto/Backup", cb, true);
}

/// Automation preferences page
void Automation(OptionPage *p) {
	auto general = p->PageSizer(_("General"));

	p->OptionAdd(general, _("Base path"), "Path/Automation/Base");
	p->OptionAdd(general, _("Include path"), "Path/Automation/Include");
	p->OptionAdd(general, _("Auto-load path"), "Path/Automation/Autoload");

	const wxString tl_arr[6] = { _("0: Fatal"), _("1: Error"), _("2: Warning"), _("3: Hint"), _("4: Debug"), _("5: Trace") };
	wxArrayString tl_choice(6, tl_arr);
	p->OptionChoice(general, _("Trace level"), tl_choice, "Automation/Trace Level");

	const wxString ar_arr[4] = { _("No scripts"), _("Subtitle-local scripts"), _("Global autoload scripts"), _("All scripts") };
	wxArrayString ar_choice(4, ar_arr);
	p->OptionChoice(general, _("Autoreload on Export"), ar_choice, "Automation/Autoreload Mode");
}

void MCP(OptionPage *p) {
	auto server = p->PageSizer(_("Local MCP server"));
	auto enabled = static_cast<wxCheckBox *>(p->OptionAdd(server, _("Enable MCP on this computer"), "MCP/Enabled"));
	p->CellSkip(server);
	p->parent->AddChangeableOption("MCP/Transport");
	auto transport = new wxChoice(server.box, -1);
	transport->Append("stdio");
	transport->Append("Streamable HTTP");
	transport->SetSelection(OPT_GET("MCP/Transport")->GetString() == "http" ? 1 : 0);
	server.sizer->Add(new wxStaticText(server.box, -1, _("MCP transport")), wxSizerFlags().CenterVertical());
	server.sizer->Add(transport, wxSizerFlags().Expand());
	auto headless = static_cast<wxCheckBox *>(p->OptionAdd(server, _("Headless mode (run without the editor)"), "MCP/Headless"));
	p->CellSkip(server);
	auto port_label = server.sizer->GetItemCount();
	auto port = static_cast<wxSpinCtrl *>(p->OptionAdd(server, _("Port number"), "MCP/Port", {.min = 1024, .max = 65535}));
	auto state = new wxStaticText(server.box, -1, mcp::status());
	state->Wrap(dpi::FromDIP(p, 360));
	server.sizer->Add(state, wxSizerFlags().Expand());
	p->CellSkip(server);
	p->parent->FindWindow(wxID_APPLY)->Bind(wxEVT_BUTTON, [p, state](wxCommandEvent& event) {
		event.Skip();
		// Refresh after OnApply has either changed the listener or kept the old one.
		p->CallAfter([p, state] {
			state->SetLabel(mcp::status());
			state->Wrap(dpi::FromDIP(p, 360));
			p->Layout();
			p->FitInside();
		});
	});

	auto permissions = p->PageSizer(_("Client permissions"));
	auto info = new wxStaticText(permissions.box, -1, "");
	permissions.sizer->Add(info);
	p->CellSkip(permissions);
	p->OptionAdd(permissions, _("Allow editing, selection and playback control"), "MCP/Allow Editing");
	p->CellSkip(permissions);
	p->OptionAdd(permissions, _("Allow opening, closing, saving and exporting files"), "MCP/Allow Files");
	p->CellSkip(permissions);

	auto connection = new wxStaticBoxSizer(wxVERTICAL, p, _("MCP client setup"));
	p->sizer->Add(connection, wxSizerFlags().Expand());
	auto box = connection->GetStaticBox();
	auto endpoint = new wxTextCtrl(box, -1, "", wxDefaultPosition, wxDefaultSize, wxTE_READONLY);
	connection->Add(endpoint, wxSizerFlags().Expand().Border());
	auto executable = wxStandardPaths::Get().GetExecutablePath();
	auto use_stdio = [transport] { return transport->GetSelection() == 0; };
	auto use_headless = [use_stdio, headless] { return use_stdio() && headless->IsChecked(); };
	auto update_url = [=] {
		endpoint->ChangeValue(use_stdio() ? executable : wxString::Format("http://127.0.0.1:%d/mcp", port->GetValue()));
	};
	port->Bind(wxEVT_SPINCTRL, [update_url](wxSpinEvent& event) { update_url(); event.Skip(); });
	port->Bind(wxEVT_TEXT, [p, port, update_url](wxCommandEvent& event) {
		long value;
		if (event.GetString().ToLong(&value) && value >= port->GetMin() && value <= port->GetMax()) {
			p->parent->SetOption(std::make_unique<agi::OptionValueInt>("MCP/Port", value));
			update_url();
		}
		event.Skip();
	});

	// Stage token rotation like any other option so Cancel keeps existing clients connected.
	p->parent->AddChangeableOption("MCP/Token");
	auto token = new wxTextCtrl(box, -1, to_wx(OPT_GET("MCP/Token")->GetString()), wxDefaultPosition,
	                            wxDefaultSize, wxTE_READONLY | wxTE_PASSWORD);
	token->SetHint(_("Bearer token generated when enabled"));
	connection->Add(token, wxSizerFlags().Expand().Border());
	auto buttons = new wxBoxSizer(wxHORIZONTAL);
	auto copy_token = new wxButton(box, -1, _("Copy token"));
	auto renew = new wxButton(box, -1, _("Generate new token"));
	auto copy_config = new wxButton(box, -1, _("Copy Codex config"));
	buttons->Add(copy_token, wxSizerFlags().Border());
	buttons->Add(renew, wxSizerFlags().Border());
	buttons->AddStretchSpacer();
	buttons->Add(copy_config, wxSizerFlags().Border());
	connection->Add(buttons, wxSizerFlags().Expand());
	auto generate = [=] {
		auto value = mcp::generate_token();
		token->ChangeValue(to_wx(value));
		p->parent->SetOption(std::make_unique<agi::OptionValueString>("MCP/Token", value));
		copy_token->Enable();
		copy_config->Enable();
	};
	copy_token->Enable(!token->IsEmpty());
	copy_config->Enable(!token->IsEmpty());
	enabled->Bind(wxEVT_CHECKBOX, [=](wxCommandEvent& event) {
		if (event.IsChecked() && token->IsEmpty()) generate();
		event.Skip();
	});
	renew->Bind(wxEVT_BUTTON, [generate](wxCommandEvent&) { generate(); });
	copy_token->Bind(wxEVT_BUTTON, [token](wxCommandEvent&) { SetClipboard(from_wx(token->GetValue())); });
	copy_config->Bind(wxEVT_BUTTON, [endpoint, token, use_stdio, use_headless](wxCommandEvent&) {
		if (use_stdio()) {
			SetClipboard(mcp::stdio_config(from_wx(endpoint->GetValue()), from_wx(token->GetValue()), use_headless()));
			return;
		}
		SetClipboard("[mcp_servers.aegisub]\nurl = \"" + from_wx(endpoint->GetValue()) +
		             "\"\nhttp_headers = { Authorization = \"Bearer " + from_wx(token->GetValue()) + "\" }\n");
	});
	auto hint = new wxStaticText(box, -1, "");
	connection->Add(hint, wxSizerFlags().Border());
	auto update_transport = [=] {
		headless->Show(use_stdio());
		server.sizer->Show(port_label, !use_stdio());
		port->Show(!use_stdio());
		update_url();
		info->SetLabel(use_headless()
			? _("Each client has a separate project. Allow file operations to open or save files. Unsaved edits are lost on disconnect.")
			: _("Connected clients can read open projects, subtitles, video frames, audio clips and waveforms."));
		info->Wrap(dpi::FromDIP(p, 430));
		hint->SetLabel(use_headless()
			? _("No editor window required. Launch with --mcp-headless.\nSet AEGISUB_MCP_TOKEN to the access token.")
			: use_stdio()
			? _("Keep Aegisub open. Launch the program above with --mcp-stdio.\nSet AEGISUB_MCP_TOKEN to the access token.")
			: _("Send the request header Authorization: Bearer <token>\nApply changes, then reconnect your client."));
		hint->Wrap(dpi::FromDIP(p, 430));
		p->Layout();
		p->FitInside();
	};
	update_transport();
	transport->Bind(wxEVT_CHOICE, [=](wxCommandEvent&) {
		p->parent->SetOption(std::make_unique<agi::OptionValueString>("MCP/Transport", use_stdio() ? "stdio" : "http"));
		update_transport();
	});
	headless->Bind(wxEVT_CHECKBOX, [update_transport](wxCommandEvent& event) {
		event.Skip();
		update_transport();
	});
}

/// Advanced preferences page
void Advanced(OptionPage *p) {
	auto general = p->PageSizer(_("General"));

	auto warning = new wxStaticText(general.box, wxID_ANY ,_("Changing these settings might result in bugs and/or crashes. Do not touch these unless you know what you're doing."));
	auto font = p->GetFont().MakeBold();
	font.SetPointSize(12);
	warning->SetFont(font);
	warning->Wrap(dpi::FromDIP(p, 400));
	general.sizer->Add(warning, 0, wxALL, 5);
}

/// Advanced Audio preferences subpage
void Advanced_Audio(OptionPage *p) {
	auto expert = p->PageSizer(_("Expert"));

	wxArrayString ap_choice = to_wx(GetAudioProviderNames());
	p->OptionChoice(expert, _("Audio provider"), ap_choice, "Audio/Provider");

	wxArrayString apl_choice = to_wx(AudioPlayerFactory::GetClasses());
	p->OptionChoice(expert, _("Audio player"), apl_choice, "Audio/Player");

	auto cache = p->PageSizer(_("Cache"));
	const wxString ct_arr[3] = { _("None (NOT RECOMMENDED)"), _("RAM"), _("Hard Disk") };
	wxArrayString ct_choice(3, ct_arr);
	p->OptionChoice(cache, _("Cache type"), ct_choice, "Audio/Cache/Type");
	p->OptionBrowse(cache, _("Path"), "Audio/Cache/HD/Location");

	auto spectrum = p->PageSizer(_("Spectrum"));

	const wxString sq_arr[4] = { _("Regular quality"), _("Better quality"), _("High quality"), _("Insane quality") };
	wxArrayString sq_choice(4, sq_arr);
	p->OptionChoice(spectrum, _("Quality"), sq_choice, "Audio/Renderer/Spectrum/Quality");

	const wxString sc_arr[5] = { _("Linear"), _("Extended"), _("Medium"), _("Compressed"), _("Logarithmic") };
	wxArrayString sc_choice(5, sc_arr);
	p->OptionChoice(spectrum, _("Frequency mapping"), sc_choice, "Audio/Renderer/Spectrum/FreqCurve");

	p->OptionAdd(spectrum, _("Cache memory max (MB)"), "Audio/Renderer/Spectrum/Memory Max", {.min = 2, .max = 1024});

#ifdef WITH_AVISYNTH
	auto avisynth = p->PageSizer("Avisynth");
	const wxString adm_arr[4] = { "None", "ConvertToMono", "GetLeftChannel", "GetRightChannel" };
	wxArrayString adm_choice(4, adm_arr);
	p->OptionChoice(avisynth, _("Avisynth down-mixer"), adm_choice, "Audio/Downmixer");
	p->OptionAdd(avisynth, _("Force sample rate"), "Provider/Audio/AVS/Sample Rate");
#endif

#ifdef WITH_FFMS2
	auto ffms = p->PageSizer("FFmpegSource");

	const wxString error_modes[] = { wxTRANSLATE("Ignore"), wxTRANSLATE("Clear"), wxTRANSLATE("Stop"), wxTRANSLATE("Abort") };
	wxArrayString error_modes_choice(4, error_modes);
	p->OptionChoice(ffms, _("Audio indexing error handling mode"), error_modes_choice, "Provider/Audio/FFmpegSource/Decode Error Handling", true);

	p->OptionAdd(ffms, _("Always index all audio tracks"), "Provider/FFmpegSource/Index All Tracks");
	p->OptionAdd(ffms, _("Downmix to stereo"), "Provider/Audio/FFmpegSource/Downmix");
#endif

#ifdef WITH_BESTSOURCE
	auto bs = p->PageSizer("BestSource");
	p->OptionAdd(bs, _("Max BS cache size (MB)"), "Provider/Audio/BestSource/Max Cache Size");
	p->OptionAdd(bs, _("Use Aegisub's Cache"), "Provider/Audio/BestSource/Aegisub Cache");
#endif

#ifdef WITH_PORTAUDIO
	auto portaudio = p->PageSizer("Portaudio");
	p->OptionChoice(portaudio, _("Portaudio device"), PortAudioPlayer::GetOutputDevices(), "Player/Audio/PortAudio/Device Name");
#endif

#ifdef WITH_OSS
	auto oss = p->PageSizer("OSS");
	p->OptionBrowse(oss, _("OSS Device"), "Player/Audio/OSS/Device");
#endif

#ifdef WITH_DIRECTSOUND
	auto dsound = p->PageSizer("DirectSound");
	p->OptionAdd(dsound, _("Buffer latency"), "Player/Audio/DirectSound/Buffer Latency", {.min = 1, .max = 1000});
	p->OptionAdd(dsound, _("Buffer length"), "Player/Audio/DirectSound/Buffer Length", {.min = 1, .max = 100});
#endif
}

/// Advanced Video preferences subpage
void Advanced_Video(OptionPage *p) {
	auto expert = p->PageSizer(_("Expert"));

	wxArrayString vp_choice = to_wx(VideoProviderFactory::GetClasses());
	p->OptionChoice(expert, _("Video provider"), vp_choice, "Video/Provider");

	wxArrayString sp_choice = to_wx(SubtitlesProviderFactory::GetClasses());
	p->OptionChoice(expert, _("Subtitles provider"), sp_choice, "Subtitle/Provider");

#ifdef WITH_AVISYNTH
	auto avisynth = p->PageSizer("Avisynth");
	p->OptionAdd(avisynth, _("Avisynth memory limit"), "Provider/Avisynth/Memory Max");
#endif

#ifdef WITH_FFMS2
	auto ffms = p->PageSizer("FFmpegSource");

	const wxString log_levels[] = { wxTRANSLATE("Quiet"), wxTRANSLATE("Panic"), wxTRANSLATE("Fatal"), wxTRANSLATE("Error"), wxTRANSLATE("Warning"), wxTRANSLATE("Info"), wxTRANSLATE("Verbose"), wxTRANSLATE("Debug") };
	wxArrayString log_levels_choice(8, log_levels);
	p->OptionChoice(ffms, _("Debug log verbosity"), log_levels_choice, "Provider/FFmpegSource/Log Level", true);

	p->OptionAdd(ffms, _("Decoding threads"), "Provider/Video/FFmpegSource/Decoding Threads", {.min = -1});
	p->OptionAdd(ffms, _("Enable unsafe seeking"), "Provider/Video/FFmpegSource/Unsafe Seeking");
#endif

#ifdef WITH_BESTSOURCE
	auto bs = p->PageSizer("BestSource");
	p->OptionAdd(bs, _("Max cache size (MB)"), "Provider/Video/BestSource/Max Cache Size");
	p->OptionAdd(bs, _("Decoder Threads (0 to autodetect)"), "Provider/Video/BestSource/Threads");
	p->OptionAdd(bs, _("Seek preroll (Frames)"), "Provider/Video/BestSource/Seek Preroll");
	p->OptionAdd(bs, _("Apply RFF"), "Provider/Video/BestSource/Apply RFF");
#endif
}

#ifdef WITH_VAPOURSYNTH
void VapourSynth(OptionPage *p) {
	auto general = p->PageSizer(_("General"));
	const wxString log_levels[] = { wxTRANSLATE("Quiet"), wxTRANSLATE("Fatal"), wxTRANSLATE("Critical"), wxTRANSLATE("Warning"), wxTRANSLATE("Information"), wxTRANSLATE("Debug") };
	wxArrayString log_levels_choice(6, log_levels);
	p->OptionChoice(general, _("Log level"), log_levels_choice, "Provider/Video/VapourSynth/Log Level", true);
	p->OptionAdd(general, _("Load user plugins"), "Provider/VapourSynth/Autoload User Plugins");

	auto video = p->PageSizer(_("Default Video Script"));
	p->OptionScript(video, _("This script will be executed to load video files that aren't\nVapourSynth scripts (i.e. end in .py or .vpy).\nThe filename variable stores the path to the file."), "Provider/Video/VapourSynth/Default Script");

	auto audio = p->PageSizer(_("Default Audio Script"));
	p->OptionScript(audio, _("This script will be executed to load audio files that aren't\nVapourSynth scripts (i.e. end in .py or .vpy).\nThe filename variable stores the path to the file."), "Provider/Audio/VapourSynth/Default Script");
}
#endif

/// wxDataViewIconTextRenderer with command name autocompletion
class CommandRenderer final : public wxDataViewCustomRenderer {
	wxArrayString autocomplete;
	wxDataViewIconText value;
	static int IconWidth(wxWindow *window) {
#ifdef __WXMSW__
		return dpi::FromDIP(window, 20);
#else
		return window->FromDIP(20);
#endif
	}

	wxDataViewIconText MakeValue(wxString const& text) const {
		wxBitmapBundle icon;
		try {
			icon = cmd::get(from_wx(text))->Icon();
		}
		catch (agi::Exception const&) {
			// Invalid command names are reported in the description column.
		}
		return wxDataViewIconText(text, icon);
	}

public:
	CommandRenderer()
	: wxDataViewCustomRenderer("string", wxDATAVIEW_CELL_EDITABLE)
	{
	}

	wxWindow *CreateEditorCtrl(wxWindow *parent, wxRect label_rect, wxVariant const& var) override {
		wxString text;
		if (var.GetType() == "wxDataViewIconText") {
			wxDataViewIconText iconText;
			iconText << var;
			text = iconText.GetText();
		}
		else {
			text = var.GetString();
		}

		// adjust the label rect to take the width of the icon into account
		int offset = IconWidth(parent);
		label_rect.x += offset;
		label_rect.width -= offset;

		wxTextCtrl* ctrl = new wxTextCtrl(parent, -1, text, label_rect.GetPosition(), label_rect.GetSize(), wxTE_PROCESS_ENTER);
		ctrl->SetInsertionPointEnd();
		ctrl->SelectAll();
		if (autocomplete.empty())
			autocomplete = get_registered_commands();
		ctrl->AutoComplete(autocomplete);
		return ctrl;
	}

	bool SetValue(wxVariant const& var) override {
		if (var.GetType() == "wxDataViewIconText") {
			value << var;
			return true;
		}
		if (var.GetType() == "string") {
			value = MakeValue(var.GetString());
			return true;
		}
		return false;
	}

	bool Render(wxRect rect, wxDC *dc, int state) override {
		wxIcon const& icon = value.GetBitmapBundle().GetIconFor(GetView());
		if (icon.IsOk())
			dc->DrawIcon(icon, rect.x, rect.y + (rect.height - icon.GetLogicalHeight()) / 2);

		// Using FromDIP here creates slightly awkward spacing when there is no bitmap available for the exact
		// requested size (e.g. on 125% DPI scaling), but we cannot use the actual icon's size because our value
		// may not have an icon.
		RenderText(value.GetText(), IconWidth(GetView()), rect, dc, state);

		return true;
	}

	wxSize GetSize() const override {
		if (!value.GetText().empty()) {
			wxSize size = GetTextExtent(value.GetText());
			size.x += IconWidth(GetView());
			if (dpi::enabled)
				size.y = std::max(size.y, dpi::FromDIP(GetView(), 16));
			return size;
		}
		return dpi::FromDIP(GetView(), wxSize(80, 20));
	}

	bool GetValueFromEditorCtrl(wxWindow* editor, wxVariant &var) override {
		wxTextCtrl *text = static_cast<wxTextCtrl*>(editor);
		var = text->GetValue();
		return true;
	}

	bool GetValue(wxVariant &) const override { return false; }
	bool HasEditorCtrl() const override { return true; }
};

class HotkeyRenderer final : public wxDataViewCustomRenderer {
	wxString value;
	wxTextCtrl *ctrl = nullptr;

public:
	HotkeyRenderer()
	: wxDataViewCustomRenderer("string", wxDATAVIEW_CELL_EDITABLE)
	{ }

	wxWindow *CreateEditorCtrl(wxWindow *parent, wxRect label_rect, wxVariant const& var) override {
		ctrl = new wxTextCtrl(parent, -1, var.GetString(), label_rect.GetPosition(), label_rect.GetSize(), wxTE_PROCESS_ENTER);
		ctrl->SetInsertionPointEnd();
		ctrl->SelectAll();
		ctrl->Bind(wxEVT_CHAR_HOOK, &HotkeyRenderer::OnKeyDown, this);
		return ctrl;
	}

	void OnKeyDown(wxKeyEvent &evt) {
		ctrl->ChangeValue(to_wx(hotkey::keypress_to_str(evt.GetKeyCode(), evt.GetModifiers())));
	}

	bool SetValue(wxVariant const& var) override {
		value = var.GetString();
		return true;
	}

	bool Render(wxRect rect, wxDC *dc, int state) override {
		RenderText(value, 0, rect, dc, state);
		return true;
	}

	bool GetValueFromEditorCtrl(wxWindow*, wxVariant &var) override {
		var = ctrl->GetValue();
		return true;
	}

	bool GetValue(wxVariant &) const override { return false; }
	wxSize GetSize() const override { return !value ? wxSize(80, 20) : GetTextExtent(value); }
	bool HasEditorCtrl() const override { return true; }
};

static void edit_item(wxDataViewCtrl *dvc, wxDataViewItem item) {
	if (item.IsOk() && !dvc->GetModel()->IsContainer(item))
		dvc->EditItem(item, dvc->GetColumn(0));
}

/// Interface Hotkeys preferences subpage
void Interface_Hotkeys(OptionPage *p) {
	wxObjectDataPtr<HotkeyDataViewModel> model(new HotkeyDataViewModel(p->parent));
	auto quick_search = new wxSearchCtrl(p, -1);
	quick_search->SetDescriptiveText(_("Search"));
	auto new_button = new wxButton(p, -1, _("&New"));
	auto edit_button = new wxButton(p, -1, _("&Edit"));
	auto remove_button = new wxButton(p, -1, _("&Delete"));
	auto dvc = new wxDataViewCtrl(p, -1);

	new_button->Bind(wxEVT_BUTTON, [=](wxCommandEvent&) {
		wxDataViewItem sel = dvc->GetSelection();
		if (!sel.IsOk()) return;
		dvc->ExpandAncestors(sel);
		dvc->Expand(sel);

		wxDataViewItem new_item = model->New(sel);
		if (new_item.IsOk()) {
			dvc->Select(new_item);
			dvc->EnsureVisible(new_item);
			edit_item(dvc, new_item);
		}
	});
	edit_button->Bind(wxEVT_BUTTON, [=](wxCommandEvent&) { edit_item(dvc, dvc->GetSelection()); });
	remove_button->Bind(wxEVT_BUTTON, [=](wxCommandEvent&) { model->Delete(dvc->GetSelection()); });

	quick_search->Bind(wxEVT_TEXT, [=](wxCommandEvent&) {
		model->SetFilter(quick_search->GetValue());
		if (!quick_search->GetValue().empty()) {
			wxDataViewItemArray contexts;
			model->GetChildren(wxDataViewItem(nullptr), contexts);
			for (auto const& context : contexts)
				dvc->Expand(context);
		}
	});
	quick_search->Bind(wxEVT_SEARCHCTRL_CANCEL_BTN, [=](wxCommandEvent&) { quick_search->SetValue(""); });

	dvc->AssociateModel(model.get());
#ifndef __APPLE__
	dvc->AppendColumn(new wxDataViewColumn(_("Hotkey"), new HotkeyRenderer, 0, dpi::FromDIP(p, 125), wxALIGN_LEFT, wxCOL_SORTABLE | wxCOL_RESIZABLE));
	dvc->AppendColumn(new wxDataViewColumn(_("Command"), new CommandRenderer, 1, dpi::FromDIP(p, 250), wxALIGN_LEFT, wxCOL_SORTABLE | wxCOL_RESIZABLE));
#else
	auto col = new wxDataViewColumn(_("Hotkey"), new wxDataViewTextRenderer("string", wxDATAVIEW_CELL_EDITABLE), 0, 150, wxALIGN_LEFT, wxCOL_SORTABLE | wxCOL_RESIZABLE);
	col->SetMinWidth(150);
	dvc->AppendColumn(col);
	dvc->AppendColumn(new wxDataViewColumn(_("Command"), new wxDataViewChoiceRenderer(get_hotkey_command_choices(model.get()), wxDATAVIEW_CELL_EDITABLE), 1, 250, wxALIGN_LEFT, wxCOL_SORTABLE | wxCOL_RESIZABLE));
#endif
	dvc->AppendTextColumn(_("Description"), 2, wxDATAVIEW_CELL_INERT, dpi::FromDIP(p, 300), wxALIGN_LEFT, wxCOL_SORTABLE | wxCOL_RESIZABLE);

	wxSizer *buttons = new wxBoxSizer(wxHORIZONTAL);
	buttons->Add(quick_search, wxSizerFlags(1).CenterVertical().Border());
	buttons->Add(new_button, wxSizerFlags().Border());
	buttons->Add(edit_button, wxSizerFlags().Border());
	buttons->Add(remove_button, wxSizerFlags().Border());

	p->sizer->Add(buttons, wxSizerFlags().Expand());
	p->sizer->Add(dvc, wxSizerFlags(1).Expand().Border(wxLEFT | wxRIGHT));
}
}

void Preferences::SetOption(std::unique_ptr<agi::OptionValue> new_value) {
	pending_changes[new_value->GetName()] = std::move(new_value);
	applyButton->Enable(true);
}

void Preferences::AddPendingChange(Thunk const& callback) {
	pending_callbacks.push_back(callback);
	applyButton->Enable(true);
}

void Preferences::AddChangeableOption(std::string const& name) {
	option_names.push_back(name);
}

void Preferences::OnApply(wxCommandEvent &event) {
	auto mcp_change = pending_changes.lower_bound("MCP/");
	if (mcp_change != pending_changes.end() && mcp_change->first.starts_with("MCP/")) {
		auto option = [this](char const *name) -> agi::OptionValue const * {
			auto it = pending_changes.find(name);
			return it != pending_changes.end() ? it->second.get() : OPT_GET(name);
		};
		auto error = mcp::configure(option("MCP/Enabled")->GetBool(), option("MCP/Transport")->GetString(),
		                            option("MCP/Headless")->GetBool(), option("MCP/Port")->GetInt(), option("MCP/Token")->GetString());
		if (!error.empty()) {
			wxMessageBox(error, "MCP", wxOK | wxICON_ERROR, this);
			return;
		}
	}
	for (auto const& change : pending_changes)
		OPT_SET(change.first)->Set(change.second.get());
	pending_changes.clear();

	for (auto const& thunk : pending_callbacks)
		thunk();
	pending_callbacks.clear();

	applyButton->Enable(false);
	config::opt->Flush();
	if (event.GetId() == wxID_OK) EndModal(0);
}

void Preferences::OnResetDefault(wxCommandEvent&) {
	if (wxYES != wxMessageBox(_("Are you sure that you want to restore the defaults? All your settings will be overridden."), _("Restore defaults?"), wxYES_NO))
		return;

	// Pages register their resettable options when their controls are built.
	for (size_t i = 0; i < book->GetPageCount(); ++i)
		static_cast<OptionPage *>(book->GetPage(i))->EnsureInitialized();

	for (auto const& opt_name : option_names) {
		agi::OptionValue *opt = OPT_SET(opt_name);
		if (!opt->IsDefault())
			opt->Reset();
	}
	mcp::stop();
	config::opt->Flush();

	agi::hotkey::Hotkey def_hotkeys("", GET_DEFAULT_CONFIG(default_hotkey));
	hotkey::inst->SetHotkeyMap(def_hotkeys.GetHotkeyMap());

	// Close and reopen the dialog to update all the controls with the new values
	OPT_SET("Tool/Preferences/Page")->SetInt(book->GetSelection());
	EndModal(-1);
}

Preferences::Preferences(wxWindow *parent): wxDialog(parent, -1, _("Preferences"), wxDefaultPosition, wxSize(-1, -1), wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER) {
	SetIcons(GETICONS(options_button));

	book = new wxTreebook(this, -1, wxDefaultPosition, wxDefaultSize);
	new OptionPage(book, this, _("General"), General);
	new OptionPage(book, this, _("Default styles"), General_DefaultStyles, OptionPage::PAGE_SUB);
	new OptionPage(book, this, _("Audio"), Audio);
	new OptionPage(book, this, _("Video"), Video);
	new OptionPage(book, this, _("Interface"), Interface);
	new OptionPage(book, this, _("Colors"), Interface_Colours, OptionPage::PAGE_SUB);
	new OptionPage(book, this, _("Hotkeys"), Interface_Hotkeys, OptionPage::PAGE_SUB);
	new OptionPage(book, this, _("Backup"), Backup);
	new OptionPage(book, this, _("Automation"), Automation);
	new OptionPage(book, this, _("Advanced"), Advanced);
	new OptionPage(book, this, _("Audio"), Advanced_Audio, OptionPage::PAGE_SUB);
	new OptionPage(book, this, _("Video"), Advanced_Video, OptionPage::PAGE_SUB);
#ifdef WITH_VAPOURSYNTH
	new OptionPage(book, this, _("VapourSynth"), VapourSynth, OptionPage::PAGE_SUB);
#endif
	new OptionPage(book, this, "MCP", MCP);
	book->GetTreeCtrl()->ExpandAll();

	// Size the book independently of which pages have been visited.
	wxSize page_size = FromDIP(wxSize(dpi::enabled ? 560 : 520, 660));
	wxSize book_size = book->CalcSizeFromPage(page_size);
	book_size.DecTo(wxDisplay(parent).GetClientArea().GetSize() - FromDIP(wxSize(40, 100)));
	book->SetMinSize(book_size);

	auto page = OPT_GET("Tool/Preferences/Page")->GetInt();
	if (page < 0 || static_cast<uint64_t>(page) >= book->GetPageCount())
		page = 0;
	book->ChangeSelection(page);
	book->Bind(wxEVT_TREEBOOK_PAGE_CHANGING, [this](wxBookCtrlEvent &evt) {
		static_cast<OptionPage *>(book->GetPage(evt.GetSelection()))->EnsureInitialized();
	});
	book->Bind(wxEVT_TREEBOOK_PAGE_CHANGED, [](wxBookCtrlEvent &evt) {
		OPT_SET("Tool/Preferences/Page")->SetInt(evt.GetSelection());
	});

	// Bottom Buttons
	auto stdButtonSizer = CreateStdDialogButtonSizer(wxOK | wxCANCEL | wxAPPLY | wxHELP);
	applyButton = stdButtonSizer->GetApplyButton();
	wxSizer *buttonSizer = new wxBoxSizer(wxHORIZONTAL);
	auto defaultButton = new wxButton(this, -1, _("&Restore Defaults"));
	buttonSizer->Add(defaultButton, wxSizerFlags(0).Expand());
	buttonSizer->AddStretchSpacer(1);
	buttonSizer->Add(stdButtonSizer, wxSizerFlags(0).Expand());

	// Main Sizer
	wxSizer *mainSizer = new wxBoxSizer(wxVERTICAL);
	mainSizer->Add(book, wxSizerFlags(1).Expand().Border());
	mainSizer->Add(buttonSizer, wxSizerFlags(0).Expand().Border(wxALL & ~wxTOP));

	SetSizerAndFit(mainSizer);
	static_cast<OptionPage *>(book->GetCurrentPage())->EnsureInitialized();
	CenterOnParent();

	applyButton->Enable(false);

	Bind(wxEVT_BUTTON, &Preferences::OnApply, this, wxID_OK);
	Bind(wxEVT_BUTTON, &Preferences::OnApply, this, wxID_APPLY);
	Bind(wxEVT_BUTTON, std::bind(&HelpButton::OpenPage, "Options"), wxID_HELP);
	defaultButton->Bind(wxEVT_BUTTON, &Preferences::OnResetDefault, this);
}

void ShowPreferences(wxWindow *parent) {
	while (Preferences(parent).ShowModal() < 0);
}
