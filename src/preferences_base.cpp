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

/// @file preferences_base.cpp
/// @brief Base preferences dialogue classes
/// @ingroup configuration_ui

#include "preferences_base.h"

#include "colour_button.h"
#include "compat.h"
#include "dpi.h"
#include "options.h"
#include "preferences.h"

#include <libaegisub/exception.h>
#include <libaegisub/path.h>

#include <algorithm>

#include <wx/checkbox.h>
#include <wx/combobox.h>
#include <wx/dirdlg.h>
#include <wx/event.h>
#include <wx/fontdlg.h>
#include <wx/listctrl.h>
#include <wx/odcombo.h>
#include <wx/sizer.h>
#include <wx/spinctrl.h>
#include <wx/statbox.h>
#include <wx/stattext.h>
#include <wx/treebook.h>

#undef Bool

#define OPTION_UPDATER(type, evttype, opt, body)                            \
	class type {                                                            \
		std::string name;                                                   \
		Preferences *parent;                                                \
	public:                                                                 \
		type(std::string const& n, Preferences *p) : name(n), parent(p) { } \
		void operator()(evttype& evt) {                                     \
			evt.Skip();                                                     \
			parent->SetOption(std::make_unique<agi::opt>(name, body));      \
		}                                                                   \
	}

OPTION_UPDATER(StringUpdater, wxCommandEvent, OptionValueString, from_wx(evt.GetString()));
OPTION_UPDATER(IntUpdater, wxSpinEvent, OptionValueInt, evt.GetInt());
OPTION_UPDATER(IntCBUpdater, wxCommandEvent, OptionValueInt, evt.GetInt());
OPTION_UPDATER(DoubleUpdater, wxSpinDoubleEvent, OptionValueDouble, evt.GetValue());
OPTION_UPDATER(BoolUpdater, wxCommandEvent, OptionValueBool, !!evt.GetInt());
OPTION_UPDATER(ColourUpdater, ValueEvent<agi::Color>, OptionValueColor, evt.Get());

class StringChoiceUpdater {
	std::string name;
	Preferences *parent;
	wxArrayString values;

public:
	StringChoiceUpdater(std::string const& n, Preferences *p, const wxArrayString &values) : name(n), parent(p), values(values) { }
	void operator()(wxCommandEvent& evt) {
		evt.Skip();
		int index = evt.GetInt();
		if (index >= 0 && static_cast<size_t>(index) < values.size())
			parent->SetOption(std::make_unique<agi::OptionValueString>(name, from_wx(values[index])));
	}
};

static void browse_button(wxTextCtrl *ctrl) {
	wxDirDialog dlg(nullptr, _("Please choose the folder:"), config::path->Decode(from_wx(ctrl->GetValue())).wstring());
	if (dlg.ShowModal() == wxID_OK) {
		wxString dir = dlg.GetPath();
		if (!dir.empty())
			ctrl->SetValue(dir);
	}
}

static void font_button(Preferences *parent, wxTextCtrl *name, wxSpinCtrl *size) {
	wxFont font = *wxNORMAL_FONT;
	wxString fontname = name->GetValue();
	if (!fontname.empty()) font.SetFaceName(fontname);
	font.SetPointSize(size->GetValue());
	font = wxGetFontFromUser(parent, font);
	if (font.IsOk()) {
		name->SetValue(font.GetFaceName());
		size->SetValue(font.GetPointSize());
		// wxGTK doesn't generate wxEVT_SPINCTRL from SetValue
		wxSpinEvent evt(wxEVT_SPINCTRL);
		evt.SetInt(font.GetPointSize());
		size->ProcessWindowEvent(evt);
	}
}

OptionPage::OptionPage(wxTreebook *book, Preferences *parent, wxString name, Populate populate, Style style)
: wxScrolled<wxPanel>(book, -1, wxDefaultPosition, wxDefaultSize, wxVSCROLL | wxHSCROLL | wxTAB_TRAVERSAL)
, populate(populate)
, parent(parent)
{
	if (style == PAGE_SUB)
		book->AddSubPage(this, name);
	else
		book->AddPage(this, name);
}

void OptionPage::EnsureInitialized() {
	if (GetSizer()) return;

	sizer = new wxBoxSizer(wxVERTICAL);
	populate(this);
	int scroll_step = dpi::FromDIP(this, 20);
	SetScrollRate(scroll_step, scroll_step);
	DisableKeyboardScrolling();
	SetSizer(sizer);
	FitInside();
}

template<class T>
void OptionPage::Add(PageSection section, wxString const& label, T *control) {
	section.sizer->Add(new wxStaticText(section.box, -1, label), 1, wxALIGN_CENTRE_VERTICAL);
	section.sizer->Add(control, wxSizerFlags().Expand());
}

void OptionPage::CellSkip(PageSection section) {
	section.sizer->AddStretchSpacer();
}

wxControl *OptionPage::OptionAdd(PageSection section, const wxString &name, const char *opt_name, OptionAddArgs kwargs) {
	parent->AddChangeableOption(opt_name);
	const auto opt = OPT_GET(opt_name);

	switch (opt->GetType()) {
		case agi::OptionType::Bool: {
			auto cb = new wxCheckBox(section.box, -1, name);
			section.sizer->Add(cb, 1, wxEXPAND, 0);
			cb->SetValue(opt->GetBool());
			cb->Bind(wxEVT_CHECKBOX, BoolUpdater(opt_name, parent));
			return cb;
		}

		case agi::OptionType::Int: {
			auto sc = new wxSpinCtrl(section.box, -1, std::to_wstring((int)opt->GetInt()), wxDefaultPosition, wxDefaultSize, wxSP_ARROW_KEYS, kwargs.min, kwargs.max, opt->GetInt());
			sc->Bind(wxEVT_SPINCTRL, IntUpdater(opt_name, parent));
			Add(section, name, sc);
			return sc;
		}

		case agi::OptionType::Double: {
			auto scd = new wxSpinCtrlDouble(section.box, -1, std::to_wstring(opt->GetDouble()), wxDefaultPosition, wxDefaultSize, wxSP_ARROW_KEYS, kwargs.min, kwargs.max, opt->GetDouble(), kwargs.inc);
			scd->Bind(wxEVT_SPINCTRLDOUBLE, DoubleUpdater(opt_name, parent));
			Add(section, name, scd);
			return scd;
		}

		case agi::OptionType::String: {
			auto text = new wxTextCtrl(section.box, -1 , to_wx(opt->GetString()));
			text->Bind(wxEVT_TEXT, StringUpdater(opt_name, parent));
			Add(section, name, text);
			return text;
		}

		case agi::OptionType::Color: {
			auto cb = new ColourButton(section.box, dpi::FromDIP(this, wxSize(40, 10)), kwargs.alpha, opt->GetColor());
			cb->Bind(EVT_COLOR, ColourUpdater(opt_name, parent));
			Add(section, name, cb);
			return cb;
		}

		default:
			throw agi::InternalError("Unsupported type");
	}
}

void OptionPage::OptionScript(PageSection section, const wxString &hint, const char *opt_name) {
	parent->AddChangeableOption(opt_name);
	auto opt = OPT_GET(opt_name);
	auto instructions = new wxStaticText(section.box, wxID_ANY, hint);
	instructions->Wrap(dpi::FromDIP(this, 400));
	section.sizer->Add(instructions, 0, wxALL, 5);
	CellSkip(section);

	auto text = new wxTextCtrl(section.box, -1, to_wx(opt->GetString()), wxDefaultPosition, dpi::FromDIP(this, wxSize(-1, 200)), wxTE_MULTILINE);
	text->Bind(wxEVT_TEXT, StringUpdater(opt_name, parent));
	section.sizer->Add(text, wxSizerFlags().Expand());
	CellSkip(section);

	auto reset = new wxButton(section.box, -1, _("Set to Default"));
	reset->Bind(wxEVT_BUTTON, [text, opt](wxCommandEvent&) {
		text->SetValue(to_wx(opt->GetDefaultString()));
	});
	section.sizer->Add(reset, wxSizerFlags().Right());
}

void OptionPage::OptionChoice(PageSection section, const wxString &name, const wxArrayString &choices, const char *opt_name, bool translate) {
	parent->AddChangeableOption(opt_name);
	const auto opt = OPT_GET(opt_name);

	wxArrayString choices_translated;
	if (translate) {
		choices_translated.reserve(choices.size());
		std::transform(choices.begin(), choices.end(), std::back_inserter(choices_translated), [](const wxString &s) { return wxGetTranslation(s); });
	}

	auto const& labels = translate ? choices_translated : choices;
#if defined(__WXMSW__) && wxUSE_ODCOMBOBOX
	auto cb = new wxOwnerDrawnComboBox(section.box, -1, wxEmptyString, wxDefaultPosition, wxDefaultSize, labels, wxCB_READONLY);
#else
	auto cb = new wxComboBox(section.box, -1, wxEmptyString, wxDefaultPosition, wxDefaultSize, labels, wxCB_READONLY | wxCB_DROPDOWN);
#endif
	Add(section, name, cb);

	switch (opt->GetType()) {
		case agi::OptionType::Int: {
			auto val = opt->GetInt();
			if (!choices.empty())
				cb->Select(val >= 0 && static_cast<uint64_t>(val) < choices.size() ? static_cast<int>(val) : 0);
			cb->Bind(wxEVT_COMBOBOX, IntCBUpdater(opt_name, parent));
			break;
		}
		case agi::OptionType::String: {
			wxString val(to_wx(opt->GetString()));
			int index = choices.Index(val, false);
			if (index == wxNOT_FOUND && translate)
				index = labels.Index(val, false);
			if (!choices.empty())
				cb->SetSelection(index == wxNOT_FOUND ? 0 : index);
			cb->Bind(wxEVT_COMBOBOX, StringChoiceUpdater(opt_name, parent, choices));
			break;
		}

		default:
			throw agi::InternalError("Unsupported type");
	}
}

PageSection OptionPage::PageSizer(wxString name) {
	auto tmp_sizer = new wxStaticBoxSizer(wxHORIZONTAL, this, name);
	sizer->Add(tmp_sizer, 0,wxEXPAND, 5);
	int gap = dpi::FromDIP(this, 5);
	auto flex = new wxFlexGridSizer(2, gap, gap);
	flex->AddGrowableCol(0,1);
	tmp_sizer->Add(flex, 1, wxEXPAND, 5);
	sizer->AddSpacer(dpi::FromDIP(this, 8));
	return {flex, tmp_sizer->GetStaticBox()};
}

void OptionPage::OptionBrowse(PageSection section, const wxString &name, const char *opt_name, wxControl *enabler, bool do_enable) {
	parent->AddChangeableOption(opt_name);
	const auto opt = OPT_GET(opt_name);

	if (opt->GetType() != agi::OptionType::String)
		throw agi::InternalError("Option must be agi::OptionType::String for BrowseButton.");

	auto text = new wxTextCtrl(section.box, -1 , to_wx(opt->GetString()));
	text->SetMinSize(dpi::FromDIP(this, wxSize(160, -1)));
	text->Bind(wxEVT_TEXT, StringUpdater(opt_name, parent));

	auto browse = new wxButton(section.box, -1, _("Browse..."));
	browse->Bind(wxEVT_BUTTON, std::bind(browse_button, text));

	auto button_sizer = new wxBoxSizer(wxHORIZONTAL);
	button_sizer->Add(text, wxSizerFlags(1).CenterVertical());
	button_sizer->Add(browse, wxSizerFlags().CenterVertical());

	Add(section, name, button_sizer);

	if (enabler) {
		if (do_enable) {
			EnableIfChecked(enabler, text);
			EnableIfChecked(enabler, browse);
		}
		else {
			DisableIfChecked(enabler, text);
			DisableIfChecked(enabler, browse);
		}
	}
}

void OptionPage::OptionFont(PageSection section, std::string opt_prefix) {
	const auto face_opt = OPT_GET(opt_prefix + "Font Face");
	const auto size_opt = OPT_GET(opt_prefix + "Font Size");

	parent->AddChangeableOption(face_opt->GetName());
	parent->AddChangeableOption(size_opt->GetName());

	auto font_name = new wxTextCtrl(section.box, -1, to_wx(face_opt->GetString()));
	font_name->SetMinSize(dpi::FromDIP(this, wxSize(160, -1)));
	font_name->Bind(wxEVT_TEXT, StringUpdater(face_opt->GetName().c_str(), parent));
	font_name->SetHint(wxNORMAL_FONT->GetFaceName());

	auto font_size = new wxSpinCtrl(section.box, -1, std::to_wstring((int)size_opt->GetInt()), wxDefaultPosition, wxDefaultSize, wxSP_ARROW_KEYS, 3, 42, size_opt->GetInt());
	font_size->Bind(wxEVT_SPINCTRL, IntUpdater(size_opt->GetName().c_str(), parent));

	auto pick_btn = new wxButton(section.box, -1, _("Choose..."));
	pick_btn->Bind(wxEVT_BUTTON, std::bind(font_button, parent, font_name, font_size));

	auto button_sizer = new wxBoxSizer(wxHORIZONTAL);
	button_sizer->Add(font_name, wxSizerFlags(1).CenterVertical());
	button_sizer->Add(pick_btn, wxSizerFlags().CenterVertical());

	Add(section, _("Font Face"), button_sizer);
	Add(section, _("Font Size"), font_size);
}

void OptionPage::EnableIfChecked(wxControl *cbx, wxControl *ctrl) {
	auto cb = dynamic_cast<wxCheckBox*>(cbx);
	if (!cb) return;

	ctrl->Enable(cb->IsChecked());
	cb->Bind(wxEVT_CHECKBOX, [=](wxCommandEvent& evt) { ctrl->Enable(!!evt.GetInt()); evt.Skip(); });
}

void OptionPage::DisableIfChecked(wxControl *cbx, wxControl *ctrl) {
	auto cb = dynamic_cast<wxCheckBox*>(cbx);
	if (!cb) return;

	ctrl->Enable(!cb->IsChecked());
	cb->Bind(wxEVT_CHECKBOX, [=](wxCommandEvent& evt) { ctrl->Enable(!evt.GetInt()); evt.Skip(); });
}
