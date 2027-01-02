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

#include "dialog_image_embed.h"

#include "ass_dialogue.h"
#include "ass_file.h"
#include "ass_style.h"
#include "compat.h"
#include "fold_controller.h"
#include "image_embed_exchange.h"
#include "include/aegisub/context.h"
#include "options.h"
#include "project.h"
#include "selection_controller.h"
#include "subs_controller.h"
#include "video_controller.h"
#include "video_frame.h"

#include <algorithm>
#include <libaegisub/path.h>
#include <wx/display.h>
#include <wx/filename.h>
#include <wx/image.h>
#include <wx/intl.h>
#include <wx/msgdlg.h>
#include <wx/process.h>
#include <wx/stdpaths.h>
#include <wx/utils.h>
#include <wx/weakref.h>

namespace typesetting {
namespace {

constexpr char project_key[] = "_aegi_image_project";

// Re-open the whole native fold even if only one of its expanded rows was
// selected. Never consume a neighbouring fold, a nested fold or a partial image.
std::vector<std::string> ReadSelectedImage(agi::Context *context, std::vector<AssDialogue *>& selected) {
	if (selected.empty()) return {};
	auto *first = selected.front();
	auto *opener = first->Fold.hasFold() && !first->Fold.isEnd() ? first : first->Fold.getFoldOpener();
	std::vector<AssDialogue *> rows;
	if (opener) {
		auto *end = opener->Fold.getCounterpart();
		if (!end || selected.back()->Row > end->Row) return {};
		for (auto it = context->ass->Events.iterator_to(*opener); ; ++it) {
			if (&*it != opener && &*it != end && it->Fold.hasFold()) return {};
			rows.push_back(&*it);
			if (&*it == end) break;
		}
	}
	else {
		rows = selected;
		if (std::any_of(rows.begin(), rows.end(), [](auto *row) { return row->Fold.hasFold(); }))
			return {};
	}

	std::vector<std::string> texts;
	texts.reserve(rows.size());
	int row_number = rows.front()->Row;
	for (auto *row : rows) {
		if (row->Row != row_number++ || row->Start != first->Start || row->End != first->End ||
			row->Layer != first->Layer || row->Style != first->Style) return {};
		// The second endpoint of a one-drawing fold is an empty comment.
		if (opener && rows.size() == 2 && row == rows.back() && row->Comment &&
			row->Effect.get() == imagemask::kEmbedEffectName && row->Text.get().empty()) break;
		if (row->Comment || !imagemask::IsEncodedLine(row->Effect.get(), row->Text.get())) return {};
		texts.push_back(row->Text.get());
	}
	selected = std::move(rows);
	return texts;
}

imagemask::StyleHint StyleFor(agi::Context *context, AssDialogue const& prototype) {
	AssStyle const *ass_style = context->ass->GetStyle(prototype.Style.get());
	imagemask::StyleHint hint;
	if (ass_style) {
		hint.alignment = ass_style->alignment;
		hint.outline_w = ass_style->outline_w;
		hint.shadow_w = ass_style->shadow_w;
		hint.scalex = ass_style->scalex;
		hint.scaley = ass_style->scaley;
		hint.angle = ass_style->angle;
		hint.spacing = ass_style->spacing;
		hint.borderstyle = ass_style->borderstyle;
	}

	return hint;
}

void InsertImage(agi::Context *context, std::vector<AssDialogue *> const& selected,
	AssDialogue const& prototype, int start_ms, int end_ms, bool replace_selected, image_embed::Result result) {
	auto& encoded_texts = result.drawings;
	// Insert generated AssDialogue lines into Events
	auto insert_at = context->ass->Events.end();
	if (!selected.empty()) {
		if (replace_selected)
			insert_at = context->ass->Events.iterator_to(*selected.front());
		else {
			insert_at = context->ass->Events.iterator_to(*selected.back());
			++insert_at;
		}
	}

	// Native folds need two endpoints. An empty comment keeps a single solid
	// drawing collapsible without rendering it twice or changing its opacity.
	if (encoded_texts.size() == 1 && context->foldController) encoded_texts.emplace_back();
	std::vector<std::unique_ptr<AssDialogue>> pending;
	std::vector<AssDialogue *> inserted;
	inserted.reserve(encoded_texts.size());
	for (auto& txt : encoded_texts) {
		auto line = std::make_unique<AssDialogue>(prototype);
		line->Fold = FoldInfo{};
		line->Comment = txt.empty();
		line->Start = start_ms;
		line->End = end_ms;
		line->Effect = imagemask::kEmbedEffectName;
		line->ExtradataIds = std::vector<uint32_t>();
		line->Text = std::move(txt);
		inserted.push_back(line.get());
		pending.push_back(std::move(line));
	}

	if (!result.project.empty()) context->ass->SetExtradataValue(*inserted.front(), project_key, result.project);
	std::vector<std::unique_ptr<AssDialogue>> removed;
	removed.reserve(selected.size());
	for (auto& line : pending) context->ass->Events.insert(insert_at, *line.release());
	if (replace_selected) {
		for (auto *src_line : selected) {
			context->ass->Events.erase(context->ass->Events.iterator_to(*src_line));
			removed.emplace_back(src_line);
		}
	}

	// Collapse generated lines using Aegisub's native FoldController (default collapsed)
	if (inserted.size() >= 2 && context->foldController) {
		std::string fold_label = result.name;
		if (fold_label.empty()) fold_label = from_wx(_("Image Embed"));
		context->foldController->PrepareFold(*inserted.front(), *inserted.back(),
			/*collapsed=*/true, fold_label);
	}

	// Single atomic commit FIRST so undo snapshot keeps pre-embed selection cleanly
	context->ass->Commit(_("embed image"),
		AssFile::COMMIT_DIAG_ADDREM | AssFile::COMMIT_DIAG_FULL | AssFile::COMMIT_FOLD);

	// Select only the visible fold header line (so hidden rows inside the fold stay unselected)
	if (context->selectionController && !inserted.empty()) {
		Selection sel;
		sel.insert(inserted.front());
		context->selectionController->SetSelectionAndActive(std::move(sel), inserted.front());
	}
}

// No timer or global listener. wx dispatches the exit event on the GUI thread.
// Resolve the original row IDs at that point, even after unrelated edits or undo.
class EditorProcess final : public wxProcess {
	agi::Context *context;
	wxWeakRef<wxWindow> parent;
	bool file_changed = false;
	agi::signal::Connection file_open;
	wxString exchange;
	std::vector<AssDialogueBase> anchors;
	AssDialogue prototype;
	int start_ms = 0, end_ms = 0, play_w = 0, play_h = 0;
	bool blank = false, editing = false;

	bool Resolve(std::vector<AssDialogue *>& rows) {
		if (file_changed) return false;
		int w, h;
		context->ass->GetResolution(w, h);
		if (w != play_w || h != play_h) return false;
		if (anchors.empty()) return true;
		auto it = context->ass->Events.begin();
		for (auto const& anchor : anchors) {
			while (it != context->ass->Events.end() && it->Id != anchor.Id) ++it;
			if (it == context->ass->Events.end()) return false;
			if ((editing || blank) && (it->Text != anchor.Text || it->Effect != anchor.Effect ||
				it->Start != anchor.Start || it->End != anchor.End || it->Style != anchor.Style ||
				it->Layer != anchor.Layer || it->Comment != anchor.Comment || it->Actor != anchor.Actor ||
				it->Margin != anchor.Margin || it->ExtradataIds != anchor.ExtradataIds)) return false;
			if (editing && !rows.empty() && rows.back()->Row + 1 != it->Row) return false;
			rows.push_back(&*it++);
		}
		return StyleFor(context, prototype) == original_style;
	}
	imagemask::StyleHint original_style;

public:
	explicit EditorProcess(agi::Context *c) : context(c), parent(c->parent),
		file_open(c->subsController->AddFileOpenListener([this] { file_changed = true; })) {}
	~EditorProcess() override {
		if (!exchange.empty()) {
			std::error_code ec;
			std::filesystem::remove(agi::fs::path(from_wx(exchange)), ec);
		}
	}
	bool Start() {
		wxFileName binary(wxStandardPaths::Get().GetExecutablePath());
		binary.SetName("aegisub-image-editor");
#ifndef __WXMSW__
		binary.ClearExt();
#endif
		if (!binary.FileExists()) return false;
		image_embed::Request request;
		request.parent_pid = static_cast<int>(wxGetProcessId());
		context->ass->GetResolution(play_w, play_h);
		if (play_w > 0 && play_h > 0) {
			request.width = play_w;
			request.height = play_h;
		}
		request.display = wxDisplay::GetFromWindow(context->parent);
		request.language = OPT_GET("App/Language")->GetString();
		request.user_dir = config::path->Decode("?user").string();
		request.locale_dir = config::path->Decode("?data/locale").string();
		end_ms = OPT_GET("Timing/Default Duration")->GetInt();
		if (context->project && context->project->VideoProvider() && context->videoController) {
			auto& video = *context->videoController;
			video.Stop();
			int fn = video.GetFrameN();
			start_ms = video.TimeAtFrame(fn);
			end_ms = start_ms + std::max(100, end_ms);
			if (auto frame = video.GetFrame(fn, true)) {
				auto img = GetImage(*frame);
				if (img.IsOk() && img.GetWidth() <= 16384 && img.GetHeight() <= 16384) {
					request.frame_width = img.GetWidth();
					request.frame_height = img.GetHeight();
					request.frame.assign(img.GetData(), img.GetData() + size_t(img.GetWidth()) * img.GetHeight() * 3);
				}
			}
		}
		auto selected = context->selectionController->GetRowsIncludingCollapsed();
		request.drawings = ReadSelectedImage(context, selected);
		editing = !request.drawings.empty();
		if (!selected.empty()) {
			auto const& first = *selected.front();
			prototype = first;
			prototype.Fold = {};
			anchors.reserve(selected.size());
			start_ms = first.Start;
			end_ms = first.End;
			for (auto *row : selected) {
				anchors.push_back(*row);
				anchors.back().Fold = {};
				start_ms = std::min(start_ms, int(row->Start));
				end_ms = std::max(end_ms, int(row->End));
			}
			blank = selected.size() == 1 && !first.Comment && !first.Fold.hasFold() &&
				first.Text.get().empty() && first.Effect.get().empty() && first.ExtradataIds.get().empty();
			if (editing && first.Fold.hasFold() && context->foldController) {
				request.name = context->foldController->GetName(first);
				for (auto const& item : context->ass->GetExtradata(first.ExtradataIds))
					if (item.key == project_key) request.project = item.value;
			}
		}
		if (end_ms <= start_ms) end_ms = start_ms + 5000;
		request.style = original_style = StyleFor(context, prototype);
		exchange = wxFileName::CreateTempFileName("aegi-img-");
		if (exchange.empty()) return false;
		image_embed::Writer(agi::fs::path(from_wx(exchange))).Write(request);
		auto exe = binary.GetFullPath().ToStdWstring();
		auto path = exchange.ToStdWstring();
		wchar_t const *args[] = {exe.c_str(), L"--embed", path.c_str(), nullptr};
		return wxExecute(args, wxEXEC_ASYNC, this) > 0;
	}
	void OnTerminate(int, int status) override {
		std::unique_ptr<EditorProcess> cleanup(this);
		if (status == 2 || !parent || parent->IsBeingDeleted()) return;
		image_embed::Result result;
		if (!status) {
			try { result = image_embed::Reader(agi::fs::path(from_wx(exchange))).ReadResult(); }
			catch (std::exception const&) { status = 1; }
		}
		if (status) {
			wxMessageBox(_("Could not receive the image editor result."), _("Image Embed"), wxOK | wxICON_ERROR, parent.get());
			return;
		}
		std::vector<AssDialogue *> rows;
		bool replace = blank || (editing && result.replace);
		if (!Resolve(rows)) {
			if (wxMessageBox(_("The original subtitle or its style has changed. Insert the image as a new fold after the current selection?"),
				_("Image Embed"), wxYES_NO | wxNO_DEFAULT | wxICON_QUESTION, parent.get()) != wxYES) return;
			if (!parent || parent->IsBeingDeleted()) return;
			rows = context->selectionController->GetRowsIncludingCollapsed();
			replace = false;
		}
		InsertImage(context, rows, prototype, start_ms, end_ms, replace, std::move(result));
	}
};

} // namespace

void ShowImageEmbedDialog(agi::Context *context) {
	if (!context || !context->parent || !context->selectionController || !context->subsController) return;
	auto child = std::make_unique<EditorProcess>(context);
	try {
		if (child->Start()) {
			child.release(); // wxProcess owns its lifetime until OnTerminate.
			return;
		}
	}
	catch (std::exception const&) {}
	wxMessageBox(_("Could not start the image editor. Check that aegisub-image-editor is installed alongside Aegisub."),
		_("Image Embed"), wxOK | wxICON_ERROR, context->parent);
}

} // namespace typesetting
