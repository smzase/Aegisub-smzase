// Copyright (c) 2026, Aegisub-smzase contributors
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

#include "image_editor_shortcuts.h"

#include "image_editor_commands.h"
#include "image_editor_controls.h"

#include <algorithm>
#include <set>
#include <sstream>
#include <utility>

#include <wx/accel.h>
#include <wx/dialog.h>
#include <wx/display.h>
#include <wx/file.h>
#include <wx/filename.h>
#include <wx/log.h>
#include <wx/msgdlg.h>
#include <wx/stattext.h>
#include <wx/textentry.h>
#include <wx/vlbox.h>

namespace image_editor::ui {
namespace {

// Menu command IDs are positive. Negative IDs give tools their own stable
// namespace, including Move (ToolId 0). Both Type menu entries select tools.
int ToolCommand(ToolId tool) { return -1 - static_cast<int>(tool); }
ToolId CommandTool(int id) { return static_cast<ToolId>(-1 - id); }

int MenuCommand(int id) {
	if (id == ID_TYPE_HORIZ) return ToolCommand(ToolId::TypeHorizontal);
	if (id == ID_TYPE_VERT) return ToolCommand(ToolId::TypeVertical);
	return id;
}

wxString ToolName(ToolId tool) {
	auto label = ToolDisplayName(tool);
	if (label.EndsWith(")") && label.size() >= 3 && label[label.size() - 3] == '(')
		label.RemoveLast(3).Trim();
	return label;
}

int Chord(int key, int flags = 0) {
	if (!key) return 0;
	if (key >= 'a' && key <= 'z') key -= 'a' - 'A';
	if (key == ':' && (flags & wxACCEL_SHIFT)) key = ';';
	if (key == '{' && (flags & wxACCEL_SHIFT)) key = '[';
	if (key == '}' && (flags & wxACCEL_SHIFT)) key = ']';
	if (key == '+' || key == WXK_NUMPAD_ADD || key == '=') {
		key = '+';
		flags &= ~wxACCEL_SHIFT;
	}
	if (key == WXK_NUMPAD_SUBTRACT) key = '-';
	return (flags << 16) | key;
}

int Chord(wxKeyEvent const& event) {
	int flags = 0;
	if (event.CmdDown()) flags |= wxACCEL_CTRL;
	if (event.AltDown()) flags |= wxACCEL_ALT;
	if (event.ShiftDown()) flags |= wxACCEL_SHIFT;
	return Chord(event.GetKeyCode(), flags);
}

bool Assignable(int chord) {
	int key = chord & 0xffff, flags = chord >> 16;
	if (flags < 0 || flags > (wxACCEL_CTRL | wxACCEL_ALT | wxACCEL_SHIFT)) return false;
	if (key == WXK_F4 && flags == wxACCEL_ALT) return false;
	if ((key >= '!' && key <= '~') || (key >= WXK_F1 && key <= WXK_F24) ||
		(key >= WXK_NUMPAD0 && key <= WXK_NUMPAD9)) return true;
	switch (key) {
	case WXK_BACK: case WXK_DELETE: case WXK_INSERT:
	case WXK_HOME: case WXK_END: case WXK_PAGEUP: case WXK_PAGEDOWN:
	case WXK_NUMPAD_MULTIPLY: case WXK_NUMPAD_DIVIDE: case WXK_NUMPAD_DECIMAL:
		return true;
	case WXK_LEFT: case WXK_RIGHT: case WXK_UP: case WXK_DOWN:
		return (flags & (wxACCEL_CTRL | wxACCEL_ALT)) != 0;
	default: return false;
	}
}

wxString KeyName(int chord) {
	if (!chord) return {};
	auto name = wxAcceleratorEntry(chord >> 16, chord & 0xffff).ToRawString();
	name.Replace("Ctrl+Shift+Alt+", "Ctrl+Alt+Shift+");
	return name;
}

bool Alias(int id, int key) {
	return (id == ID_EDIT_REDO && key == Chord('Y', wxACCEL_CTRL)) ||
		(id == ID_EDIT_CLEAR && key == Chord(WXK_BACK));
}

int DefaultChord(wxMenuItem const& item) {
	auto shortcut = item.GetItemLabel().AfterFirst('\t');
	wxAcceleratorEntry accel;
	if (shortcut.empty() || !accel.FromString(shortcut)) return 0;
	return Chord(accel.GetKeyCode(), accel.GetFlags());
}

} // namespace

void EditorShortcuts::Load(wxString const& directory) {
	overrides.clear();
	profile.clear();
	if (directory.empty()) return;
	profile = wxFileName(directory, "image-editor-shortcuts.txt").GetFullPath();
	if (!wxFileExists(profile)) return;
	wxLogNull quiet;
	wxFile file(profile, wxFile::read);
	auto length = file.IsOpened() ? file.Length() : wxInvalidOffset;
	if (length <= 0 || length > 128 * 1024) return;
	std::string data(static_cast<size_t>(length), '\0');
	if (file.Read(data.data(), data.size()) != length) return;
	std::istringstream input(data);
	std::string header;
	int version, count;
	if (!(input >> header >> version >> count) || header != "ImageShortcuts" || version != 1 || count < 0 || count > 4096)
		return;
	Overrides loaded;
	std::set<int> used;
	for (int i = 0; i < count; ++i) {
		int id;
		Binding binding;
		if (!(input >> id >> binding.original >> binding.assigned)) return;
		bool menu = id >= ID_FILE_NEW && id < 30000;
		bool tool = id < 0 && id > -1024 && !ToolDisplayName(CommandTool(id)).empty();
		if ((!menu && !tool) || loaded.contains(id) || binding.original == binding.assigned) return;
		if (binding.original && !Assignable(binding.original)) return;
		if (binding.assigned && (!Assignable(binding.assigned) || !used.insert(binding.assigned).second)) return;
		loaded.emplace(id, binding);
	}
	if ((input >> std::ws).eof()) overrides = std::move(loaded);
}

bool EditorShortcuts::Save(Overrides const& changes) const {
	if (profile.empty()) return false;
	std::ostringstream output;
	output << "ImageShortcuts 1 " << changes.size() << '\n';
	for (auto const& [id, binding] : changes)
		output << id << ' ' << binding.original << ' ' << binding.assigned << '\n';
	auto text = output.str();
	wxLogNull quiet;
	auto directory = wxFileName(profile).GetPath();
	if (!wxDirExists(directory) && !wxFileName::Mkdir(directory, wxS_DIR_DEFAULT, wxPATH_MKDIR_FULL)) return false;
	wxTempFile file(profile);
	return file.IsOpened() && file.Write(text.data(), text.size()) && file.Commit();
}

void EditorShortcuts::Add(Entry entry) {
	auto found = std::find_if(entries.begin(), entries.end(), [&](auto const& old) { return old.id == entry.id; });
	if (found == entries.end()) entries.push_back(std::move(entry));
	else if (!found->original && entry.original) found->original = entry.original;
}

void EditorShortcuts::AddMenu(wxMenu& menu, wxString const& title) {
	auto visit = [&](auto&& self, wxMenu& parent, wxString const& path) -> void {
		for (size_t i = 0; i < parent.GetMenuItemCount(); ++i) {
			auto *item = parent.FindItemByPosition(i);
			if (item->IsSeparator()) continue;
			auto name = item->GetItemLabelText();
			if (auto *sub = item->GetSubMenu()) {
				self(self, *sub, path + "  >  " + name);
				continue;
			}
			// Omit transient entries such as individual recent files.
			if (item->GetId() < ID_FILE_NEW || item->GetId() >= 30000) continue;
			int id = MenuCommand(item->GetId());
			if (id < 0) Add({id, DefaultChord(*item), ToolName(CommandTool(id)), _("Tools"), _("Tools")});
			else Add({id, DefaultChord(*item), name, title, path});
		}
	};
	visit(visit, menu, title);
}

void EditorShortcuts::AddTool(ToolId tool, int key) {
	Add({ToolCommand(tool), key > 0 ? Chord(key) : 0, ToolName(tool), _("Tools"), _("Tools")});
}

void EditorShortcuts::Apply(wxMenu& menu) const {
	if (overrides.empty()) return;
	for (size_t i = 0; i < menu.GetMenuItemCount(); ++i) {
		auto *item = menu.FindItemByPosition(i);
		if (auto *sub = item->GetSubMenu()) { Apply(*sub); continue; }
		if (item->IsSeparator() || item->GetId() < ID_FILE_NEW) continue;
		auto found = overrides.find(MenuCommand(item->GetId()));
		if (found == overrides.end()) continue;
		auto label = item->GetItemLabel().BeforeFirst('\t');
		if (found->second.assigned) label += "\t" + KeyName(found->second.assigned);
		item->SetItemLabel(label);
	}
}

wxString EditorShortcuts::ToolLabel(ToolId tool) const {
	auto found = overrides.find(ToolCommand(tool));
	if (found == overrides.end()) return ToolDisplayName(tool);
	auto label = ToolName(tool);
	if (found->second.assigned) label += " (" + KeyName(found->second.assigned) + ")";
	return label;
}

bool EditorShortcuts::Modified(int id) const {
	return overrides.contains(MenuCommand(id));
}

bool EditorShortcuts::IsEnabled(wxMenu& menu, int id) {
	for (size_t i = 0; i < menu.GetMenuItemCount(); ++i) {
		auto *item = menu.FindItemByPosition(i);
		if (item->IsSeparator() || !item->IsEnabled()) continue;
		if (auto *sub = item->GetSubMenu()) {
			if (IsEnabled(*sub, id)) return true;
		}
		else if (item->GetId() == id) return true;
	}
	return false;
}

bool EditorShortcuts::Handle(wxKeyEvent& event, std::function<void(int)> const& command,
	std::function<void(ToolId)> const& select_tool) const {
	if (overrides.empty() || wxWindow::GetCapture()) return false;
	auto *focus = wxWindow::FindFocus();
	if (dynamic_cast<wxTextEntryBase *>(focus) || dynamic_cast<EditorChoice *>(focus) ||
		dynamic_cast<EditorSlider *>(focus)) return false;
	int chord = Chord(event);
	if (!chord) return false;
	bool previous = false;
	// The default menu catalogue is lazy. Persisting the original chord lets
	// us suppress a replaced default even before the first preferences visit.
	for (auto const& [id, binding] : overrides) {
		if (binding.assigned == chord) {
			if (id < 0) select_tool(CommandTool(id));
			else command(id);
			return true;
		}
		if (binding.original == chord || Alias(id, chord)) previous = true;
	}
	return previous;
}

class EditorShortcuts::Dialog final : public wxDialog {
	EditorShortcuts& target;
	Overrides changes;
	std::vector<Overrides> undo;
	std::vector<size_t> matches;
	EditorChoice *section;
	EditorCheck *modified;
	wxTextCtrl *search, *record;
	wxStaticText *empty, *status;
	EditorButton *assign, *remove, *reset, *reset_all, *revert;
	int pending = 0;

	class List final : public wxVListBox {
		Dialog& editor;
		wxFont path_font, bold;

		wxCoord OnMeasureItem(size_t) const override { return FromDIP(40); }
		void OnDrawBackground(wxDC& dc, wxRect const& area, size_t index) const override {
			dc.SetPen(*wxTRANSPARENT_PEN);
			dc.SetBrush(wxBrush(IsSelected(index) ? kPanelRowSel : index % 2 ? kPanelRowAlt : kPanelBodyBg));
			dc.DrawRectangle(area);
			if (IsSelected(index)) {
				dc.SetBrush(wxBrush(kAccentBlue));
				dc.DrawRectangle(area.x, area.y, FromDIP(3), area.height);
			}
		}
		void OnDrawItem(wxDC& dc, wxRect const& area, size_t index) const override {
			auto const& entry = editor.target.entries[editor.matches[index]];
			int key = editor.Current(entry);
			int col = FromDIP(122), padding = FromDIP(10);
			int width = std::max(1, area.width - col * 2 - 2 * padding);
			int x = area.x + padding;
			dc.SetFont(GetFont());
			dc.SetTextForeground(kTextPrimary);
			dc.DrawText(wxControl::Ellipsize(entry.label, dc, wxELLIPSIZE_END, width), x, area.y + FromDIP(4));
			dc.SetFont(path_font);
			dc.SetTextForeground(IsSelected(index) ? kTextPrimary : kTextMuted);
			dc.DrawText(wxControl::Ellipsize(entry.path, dc, wxELLIPSIZE_END, width), x, area.y + FromDIP(22));
			wxRect cell(area.x + area.width - col * 2, area.y, col - padding, area.height);
			bool changed = key != entry.original;
			dc.SetTextForeground(changed ? wxColour(157, 210, 255) : kTextPrimary);
			dc.SetFont(changed ? bold : GetFont());
			auto value = changed && !key ? _("Unassigned") : KeyName(key);
			dc.DrawLabel(wxControl::Ellipsize(value, dc, wxELLIPSIZE_END, cell.width), cell, wxALIGN_CENTER_VERTICAL);
			cell.x += col;
			dc.SetFont(GetFont());
			dc.SetTextForeground(IsSelected(index) ? kTextPrimary : kTextMuted);
			dc.DrawLabel(wxControl::Ellipsize(KeyName(entry.original), dc, wxELLIPSIZE_END, cell.width), cell, wxALIGN_CENTER_VERTICAL);
		}
	public:
		explicit List(Dialog *parent)
		: wxVListBox(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE), editor(*parent) {
			SetBackgroundColour(kPanelBodyBg);
			SetFont(parent->GetFont());
			path_font = EditorFont(parent, 10);
			bold = GetFont().Bold();
		}
	};
	List *list;

	int Current(Entry const& entry) const {
		auto found = changes.find(entry.id);
		return found == changes.end() ? entry.original : found->second.assigned;
	}
	Entry const *Selected() const {
		int row = list->GetSelection();
		return row < 0 ? nullptr : &target.entries[matches[row]];
	}

	void Filter(int keep = 0) {
		auto query = search->GetValue().Trim().Trim(false).Lower();
		auto category = section->GetString(section->GetSelection());
		int selection = 0;
		list->SetItemCount(0);
		matches.clear();
		for (size_t i = 0; i < target.entries.size(); ++i) {
			auto const& entry = target.entries[i];
			if (section->GetSelection() > 0 && category != entry.section) continue;
			if (modified->GetValue() && Current(entry) == entry.original) continue;
			if (!query.empty() && !entry.label.Lower().Contains(query) && !entry.path.Lower().Contains(query) &&
				!KeyName(Current(entry)).Lower().Contains(query) && !KeyName(entry.original).Lower().Contains(query)) continue;
			if (keep == entry.id) selection = int(matches.size());
			matches.push_back(i);
		}
		list->SetItemCount(matches.size());
		if (!matches.empty()) list->SetSelection(selection);
		list->Show(!matches.empty());
		empty->Show(matches.empty());
		Layout();
		Sync();
	}

	std::vector<int> Conflicts(Entry const& entry, int key) const {
		std::vector<int> result;
		if (!key) return result;
		for (auto const& other : target.entries) {
			if (other.id == entry.id) continue;
			bool alias = !changes.contains(other.id) && Alias(other.id, key);
			if (Current(other) == key || alias) result.push_back(other.id);
		}
		// A command may be absent from the current menu, e.g. embedded source
		// operations are only listed while such a document is open.
		for (auto const& [id, binding] : changes) {
			if (id != entry.id && binding.assigned == key && std::find(result.begin(), result.end(), id) == result.end())
				result.push_back(id);
		}
		return result;
	}

	wxString Owner(int id) const {
		for (auto const& entry : target.entries)
			if (entry.id == id) return entry.path + "  >  " + entry.label;
		return _("A command unavailable in this document");
	}

	void Sync() {
		auto *entry = Selected();
		pending = 0;
		record->Enable(entry != nullptr);
		record->ChangeValue(entry ? KeyName(Current(*entry)) : wxString{});
		assign->Disable();
		remove->Enable(entry && Current(*entry));
		reset->Enable(entry && Current(*entry) != entry->original);
		reset_all->Enable(!changes.empty());
		revert->Enable(!undo.empty());
		status->SetLabelText(entry ? entry->label : wxString{});
		list->Refresh(false);
	}

	void SetBinding(int id, int key) {
		int original = 0;
		if (auto found = changes.find(id); found != changes.end()) original = found->second.original;
		for (auto const& entry : target.entries)
			if (entry.id == id) { original = entry.original; break; }
		if (key == original) changes.erase(id);
		else changes[id] = {original, key};
	}

	bool Assign(int key) {
		auto *entry = Selected();
		if (!entry || Current(*entry) == key) return true;
		auto conflicts = Conflicts(*entry, key);
		if (!conflicts.empty()) {
			wxString names;
			for (int id : conflicts) names += "\n" + Owner(id);
			wxString question = wxString::Format(_("Reassign %s to %s and remove the shortcut from the following commands?"),
				KeyName(key), entry->label) + "\n" + names;
			if (wxMessageBox(question, GetTitle(), wxYES_NO | wxNO_DEFAULT | wxICON_QUESTION, this) != wxYES)
				return false;
		}
		undo.push_back(changes);
		for (int id : conflicts) {
			// The alternate Redo and Clear keys are handled after custom bindings.
			// Reassigning just the alias must preserve the primary shortcut.
			if (!changes.contains(id) && Alias(id, key)) continue;
			SetBinding(id, 0);
		}
		SetBinding(entry->id, key);
		Filter(entry->id);
		if (list->IsShown()) list->SetFocus();
		return true;
	}

	void Capture(wxKeyEvent& event) {
		int key = event.GetKeyCode();
		if (key == WXK_TAB) { event.Skip(); return; }
		if (key == WXK_ESCAPE) {
			Sync();
			list->SetFocus();
			return;
		}
		if (key == WXK_RETURN || key == WXK_NUMPAD_ENTER) {
			if (pending) Assign(pending);
			else list->SetFocus();
			return;
		}
		if (key == WXK_SHIFT || key == WXK_ALT || key == WXK_CONTROL || key == WXK_MENU || !Selected()) return;
		int chord = Chord(event);
		if (!Assignable(chord)) {
			Sync();
			status->SetLabelText(_("This key is reserved. Press another shortcut."));
			return;
		}
		auto const& entry = *Selected();
		pending = chord == Current(entry) ? 0 : chord;
		record->ChangeValue(KeyName(chord));
		record->SelectAll();
		assign->Enable(pending != 0);
		auto conflicts = Conflicts(entry, chord);
		if (conflicts.empty()) status->SetLabelText(entry.label);
		else status->SetLabelText(wxString::Format(_("Currently assigned to %s"), Owner(conflicts.front())));
	}

	void KeyDown(wxKeyEvent& event) {
		if (record->HasFocus()) { Capture(event); return; }
		if (section->IsPopupShown()) { event.Skip(); return; }
		int key = event.GetKeyCode();
		if (event.CmdDown() && key == 'F') { search->SetFocus(); search->SelectAll(); return; }
		if (search->HasFocus() && !matches.empty() && (key == WXK_UP || key == WXK_DOWN)) {
			int row = list->GetSelection() + (key == WXK_UP ? -1 : 1);
			list->SetSelection(std::clamp(row, 0, int(matches.size()) - 1));
			Sync();
			return;
		}
		if ((list->HasFocus() || search->HasFocus()) && (key == WXK_RETURN || key == WXK_NUMPAD_ENTER)) {
			if (Selected()) record->SetFocus();
			return;
		}
		if (list->HasFocus() && Selected()) {
			if (!event.HasAnyModifiers()) {
				if (key == WXK_DELETE) { Assign(0); return; }
				if (key == WXK_HOME || key == WXK_END || key == WXK_PAGEUP || key == WXK_PAGEDOWN) {
					event.Skip();
					return;
				}
			}
			if (Assignable(Chord(event))) {
				record->SetFocus();
				Capture(event);
				return;
			}
		}
		event.Skip();
	}

	void Accept() {
		if (pending && !Assign(pending)) return;
		if (changes != target.overrides && !target.Save(changes)) {
			wxMessageBox(_("Could not save the keyboard shortcuts."), GetTitle(), wxOK | wxICON_ERROR, this);
			return;
		}
		target.overrides = std::move(changes);
		EndModal(wxID_OK);
	}

public:
	Dialog(wxWindow *parent, EditorShortcuts& shortcuts)
	: wxDialog(parent, wxID_ANY, _("Keyboard Shortcuts"), wxDefaultPosition, wxDefaultSize,
		wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER), target(shortcuts), changes(shortcuts.overrides) {
		SetBackgroundColour(kOptionsBarBg);
		SetForegroundColour(kTextPrimary);
		SetFont(EditorFont(parent, 12));
		ApplyDarkTitleBar(this, kDocTabBarBg);

		auto *outer = new wxBoxSizer(wxHORIZONTAL);
		auto *body = new wxBoxSizer(wxVERTICAL);
		outer->Add(body, 1, wxEXPAND | wxALL, FromDIP(16));
		auto *filter = new wxBoxSizer(wxHORIZONTAL);
		wxArrayString categories;
		categories.Add(_("All Menus and Tools"));
		for (auto const& entry : target.entries)
			if (categories.Index(entry.section) == wxNOT_FOUND) categories.Add(entry.section);
		section = new EditorChoice(this, categories, FromDIP(wxSize(166, 24)));
		section->SetPopupMinWidth(FromDIP(202));
		filter->Add(section, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(10));
		auto text = [&](long style) {
			auto *field = new wxTextCtrl(this, wxID_ANY, {}, wxDefaultPosition, FromDIP(wxSize(166, 25)), wxBORDER_NONE | style);
			field->SetBackgroundColour(kInputBg);
			field->SetForegroundColour(kTextPrimary);
			field->SetMargins(FromDIP(7), FromDIP(5));
			return field;
		};
		search = text(wxTE_PROCESS_ENTER);
		search->SetHint(_("Search commands or shortcuts"));
		filter->Add(search, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(10));
		modified = new EditorCheck(this, wxID_ANY, _("Modified Only"));
		filter->Add(modified, 0, wxALIGN_CENTER_VERTICAL);
		body->Add(filter, 0, wxEXPAND | wxBOTTOM, FromDIP(12));

		auto *header = new wxPanel(this, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(-1, 26)));
		header->SetBackgroundColour(kPanelHeaderBg);
		auto *columns = new wxBoxSizer(wxHORIZONTAL);
		columns->AddSpacer(FromDIP(10));
		columns->Add(new wxStaticText(header, wxID_ANY, _("Command")), 1, wxALIGN_CENTER_VERTICAL);
		for (auto const& name : {_("Shortcut"), _("Default")})
			columns->Add(new wxStaticText(header, wxID_ANY, name, wxDefaultPosition, FromDIP(wxSize(122, -1))),
				0, wxALIGN_CENTER_VERTICAL);
		columns->AddSpacer(FromDIP(16));
		header->SetSizer(columns);
		body->Add(header, 0, wxEXPAND);
		list = new List(this);
		body->Add(list, 1, wxEXPAND);
		empty = new wxStaticText(this, wxID_ANY, _("No results"), wxDefaultPosition, wxDefaultSize, wxALIGN_CENTER_HORIZONTAL);
		empty->SetForegroundColour(kTextMuted);
		body->Add(empty, 1, wxEXPAND | wxTOP, FromDIP(20));

		status = new wxStaticText(this, wxID_ANY, {}, wxDefaultPosition, FromDIP(wxSize(100, 22)),
			wxST_NO_AUTORESIZE | wxST_ELLIPSIZE_END);
		status->SetForegroundColour(kTextPrimary);
		body->Add(status, 0, wxEXPAND | wxTOP, FromDIP(10));
		auto *bottom = new wxBoxSizer(wxHORIZONTAL);
		bottom->Add(new wxStaticText(this, wxID_ANY, _("New Shortcut")), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));
		record = text(wxTE_READONLY | wxTE_PROCESS_ENTER);
		record->SetMinSize(FromDIP(wxSize(100, 25)));
		record->SetHint(_("Press a shortcut"));
		record->SetName(_("New Shortcut"));
		bottom->Add(record, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(9));
		auto action = [&](wxString const& label, auto callback) {
			auto *button = new EditorButton(this, wxID_ANY, label, ButtonStyle::Tool, wxSize(-1, 25));
			button->Bind(wxEVT_BUTTON, [callback](wxCommandEvent&) { callback(); });
			bottom->Add(button, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(5));
			return button;
		};
		assign = action(_("Accept"), [this] { if (pending) Assign(pending); });
		remove = action(_("Delete Shortcut"), [this] { Assign(0); });
		reset = action(_("Use Default"), [this] { if (auto *entry = Selected()) Assign(entry->original); });
		body->Add(bottom, 0, wxEXPAND);

		auto *side = new wxBoxSizer(wxVERTICAL);
		outer->Add(side, 0, wxEXPAND | wxTOP | wxRIGHT | wxBOTTOM, FromDIP(16));
		auto button = [&](int id, wxString const& label, ButtonStyle style = ButtonStyle::Outline) {
			auto *control = new EditorButton(this, id, label, style, wxSize(-1, 27));
			control->SetMinSize(wxSize(std::max(FromDIP(112), control->GetMinSize().x), FromDIP(27)));
			side->Add(control, 0, wxEXPAND | wxBOTTOM, FromDIP(9));
			return control;
		};
		auto *ok = button(wxID_OK, _("OK"), ButtonStyle::Primary);
		ok->SetDefault();
		ok->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { Accept(); });
		button(wxID_CANCEL, _("Cancel"));
		side->AddSpacer(FromDIP(10));
		revert = button(wxID_ANY, _("Undo"));
		reset_all = button(wxID_ANY, _("Restore Defaults"));
		revert->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
			if (undo.empty()) return;
			changes = std::move(undo.back());
			undo.pop_back();
			Filter(Selected() ? Selected()->id : 0);
		});
		reset_all->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
			undo.push_back(changes);
			changes.clear();
			modified->SetValue(false);
			Filter(Selected() ? Selected()->id : 0);
		});

		search->Bind(wxEVT_TEXT, [this](wxCommandEvent&) { Filter(); });
		section->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent&) { Filter(); });
		modified->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) { Filter(); });
		list->Bind(wxEVT_LISTBOX, [this](wxCommandEvent&) { Sync(); });
		list->Bind(wxEVT_LISTBOX_DCLICK, [this](wxCommandEvent&) { if (Selected()) record->SetFocus(); });
		record->Bind(wxEVT_SET_FOCUS, [this](wxFocusEvent& event) { record->SelectAll(); event.Skip(); });
		Bind(wxEVT_CHAR_HOOK, &Dialog::KeyDown, this);
		SetSizer(outer);
		auto screen = wxDisplay(parent).GetClientArea();
		SetMinSize(FromDIP(wxSize(690, 382)));
		SetClientSize(std::min(FromDIP(826), screen.width - FromDIP(44)), std::min(FromDIP(568), screen.height - FromDIP(60)));
		Filter();
		CentreOnParent();
		search->SetFocus();
	}
};

bool EditorShortcuts::Edit(wxWindow *parent) {
	return Dialog(parent, *this).ShowModal() == wxID_OK;
}

} // namespace image_editor::ui
