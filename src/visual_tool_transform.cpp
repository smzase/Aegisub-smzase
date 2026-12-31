// Copyright (c) 2026, Aegisub contributors
// Permission to use, copy, modify, and distribute this software for any
// purpose with or without fee is hereby granted, provided that the above
// copyright notice and this permission notice appear in all copies.

#include "visual_tool_transform.h"

#include "ass_dialogue.h"
#include "ass_file.h"
#include "ass_override.h"
#include "ass_style.h"
#include "async_video_provider.h"
#include "command/command.h"
#include "compat.h"
#include "fold_controller.h"
#include "include/aegisub/context.h"
#include "libresrc/libresrc.h"
#include "project.h"
#include "selection_controller.h"
#include "spline.h"
#include "subs_controller.h"
#include "text_to_shape.h"
#include "typesetting_perspective.h"
#include "utils.h"
#include "video_display.h"

#include <libaegisub/color.h>
#include <algorithm>
#include <iterator>
#include <numbers>
#include <wx/bmpbuttn.h>
#include <wx/button.h>
#include <wx/choice.h>
#include <wx/dcclient.h>
#include <wx/menu.h>
#include <wx/msgdlg.h>
#include <wx/panel.h>
#include <wx/settings.h>
#include <wx/sizer.h>
#include <wx/statline.h>
#include <wx/stattext.h>
#include <wx/textctrl.h>
#include <wx/tglbtn.h>

namespace {
	constexpr const char *actions[] = {
		wxTRANSLATE("Free Transform"), wxTRANSLATE("Distort"),
		wxTRANSLATE("Perspective"), wxTRANSLATE("Warp"), wxTRANSLATE("Rotate 180°"),
		wxTRANSLATE("Rotate 90° Clockwise"), wxTRANSLATE("Rotate 90° Counterclockwise"),
		wxTRANSLATE("Flip Horizontal"), wxTRANSLATE("Flip Vertical")
	};
	constexpr int mode_count = int(typesetting::Mode::Warp) + 1;
	enum { Rotate180 = mode_count, Clockwise, Counterclockwise, FlipHorizontal, FlipVertical };
	// Warp uses all 16 slots for mesh nodes instead of the four groups below.
	enum { Edge = 4, Shear = 8, Axis = 12, Move = 16, Rotate, Pivot, WarpInterior };
	constexpr const char *fields[] = {
		wxTRANSLATE("X position (pixels)"), wxTRANSLATE("Y position (pixels)"),
		wxTRANSLATE("Width (%)"), wxTRANSLATE("Height (%)"), wxTRANSLATE("Rotation (degrees)"),
		wxTRANSLATE("Horizontal skew (degrees)"), wxTRANSLATE("Vertical skew (degrees)")
	};
	constexpr float degrees = 180 / std::numbers::pi_v<float>;
	wxString action_name(int i) { return wxGetTranslation(wxString::FromUTF8(actions[i])); }
	const Vector2D handles[] = {{0,0}, {1,0}, {1,1}, {0,1}, {.5f,0}, {1,.5f}, {.5f,1}, {0,.5f}};
	Vector2D node(int index) { return {index % 4 / 3.f, index / 4 / 3.f}; }
	bool usable(Vector2D point) {
		return point && std::abs(point.X()) < 1e7f && std::abs(point.Y()) < 1e7f;
	}

	wxBitmapBundle link_icon() {
#ifdef wxHAS_SVG
		auto ink = wxSystemSettings::GetColour(wxSYS_COLOUR_BTNTEXT).GetAsString(wxC2S_HTML_SYNTAX);
		auto svg = "<svg xmlns='http://www.w3.org/2000/svg' width='16' height='16'>"
			"<path fill='none' stroke='" + ink + "' stroke-width='1.3' stroke-linecap='round' "
			"d='M7 5H4.5a3 3 0 0 0 0 6H7 M9 5h2.5a3 3 0 0 1 0 6H9 M5.5 8h5'/></svg>";
		return wxBitmapBundle::FromSVG(svg.utf8_str(), {16, 16});
#else
		return GETBUNDLE(toggle_audio_link, 16);
#endif
	}
}

struct VisualToolTransform::Source {
	AssDialogue *line;
	text_to_shape::Placement placement;
	std::pair<Vector2D, Vector2D> box;
	typesetting::Quad quad;
	Vector2D origin;
	int alignment;
	std::string clip;
	int clip_scale;
	bool inverse;
	struct Shape { std::string prefix; Spline path; };
	std::vector<Shape> shapes;
	std::vector<std::string> output;
};

// The strip belongs to the video box, including when the video is detached.
// On a narrow video, page through whole fields rather than clipping an input
// or adding a second row. The action buttons and history never move offscreen.
class TransformBar final : public wxPanel {
	VisualToolTransform *tool = nullptr;
	wxChoice *mode, *quality;
	wxPanel *pivot, *options;
	wxBitmapToggleButton *warp, *link;
	wxButton *more;
	wxBoxSizer *row;
	int next = 0;
	typesetting::Mode previous_mode = typesetting::Mode::Free;
	wxStaticText *hint;
	wxBitmapButton *apply;
	wxTextCtrl *inputs[7];
	wxStaticText *scrubbing = nullptr;
	int start_x = 0;
	float start_value = 0;
	Vector2D selected_anchor;
	int page_start = 0;
	wxSize page_size;
	std::vector<int> widths;

	void Page(int start) {
		page_size = options->GetClientSize();
		int available = page_size.x;
		if (available < 1) return;
		if (widths.empty()) {
			row->ShowItems(true);
			row->GetMinSize();
			for (auto item : row->GetChildren()) widths.push_back(item->GetMinSize().x);
		}
		int width = 0;
		for (auto w : widths) width += w;
		bool overflow = width > available;
		more->Show(overflow);
		if (overflow) available -= more->GetBestSize().x + FromDIP(4);
		else start = 0;
		page_start = start;
		next = 0;
		for (int i = 0; i < int(widths.size()); ++i) {
			if (i >= start) available -= widths[i];
			if (i > start && available < 0 && !next) next = i;
			bool visible = i >= start && !next;
			if (row->IsShown(i) != visible) row->Show(i, visible);
		}
		options->Layout();
	}

	void Enter(int i) {
		if (!tool || !inputs[i]->IsModified()) return;
		double value;
		if (inputs[i]->GetValue().ToDouble(&value) && std::isfinite(value) && std::abs(value) < 1e6)
			tool->ChangeField(i, static_cast<float>(value));
		Sync();
	}

	void BindScrub(wxStaticText *label, int i) {
		label->SetCursor(wxCursor(wxCURSOR_SIZEWE));
		label->Bind(wxEVT_LEFT_DOWN, [this, label, i](wxMouseEvent& e) {
			if (!tool || tool->dragging || tool->finishing || scrubbing) return;
			tool->parent->SetFocus(); // commit a pending text edit before taking the snapshot
			scrubbing = label;
			start_x = e.GetX();
			start_value = tool->Value(i);
			tool->before = tool->state;
			label->CaptureMouse();
		});
		auto change = [this, label, i](wxMouseEvent& e) {
			if (scrubbing != label) return;
			float step = e.AltDown() ? .1f : e.ShiftDown() ? 10.f : 1.f;
			auto value = start_value + ToDIP(e.GetX() - start_x) * step;
			if (i >= 5) value = std::clamp(value, -89.9f, 89.9f);
			tool->ChangeField(i, value, false);
			if (e.LeftUp()) {
				StopScrub();
				tool->Record(wxGetTranslation(fields[i]));
			}
		};
		label->Bind(wxEVT_MOTION, change);
		label->Bind(wxEVT_LEFT_UP, change);
		label->Bind(wxEVT_MOUSE_CAPTURE_LOST, [this](wxMouseCaptureLostEvent&) {
			if (!scrubbing) return;
			scrubbing = nullptr;
			tool->state = tool->before;
			tool->Update();
		});
	}

public:
	explicit TransformBar(wxWindow *box) : wxPanel(box) {
		Hide();
		SetName("TransformBar");
		auto strip = new wxBoxSizer(wxHORIZONTAL);
		auto add = [&](wxWindow *w) { strip->Add(w, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(3)); };
		auto separator = [this](wxWindow *p) {
			return new wxStaticLine(p, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(2, 20)), wxLI_VERTICAL);
		};
		wxArrayString modes;
		for (int i = 0; i < mode_count; ++i) modes.Add(action_name(i));
		mode = new wxChoice(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, modes);
		mode->Bind(wxEVT_CHOICE, [this](wxCommandEvent& e) {
			tool->SetSubTool(e.GetSelection());
			tool->parent->SetFocus();
		});
		add(mode);
		hint = new wxStaticText(this, wxID_ANY, _("Select a visible subtitle line"), wxDefaultPosition,
			wxDefaultSize, wxST_ELLIPSIZE_END);
		hint->SetMinSize({1, -1});
		strip->Add(hint, 1, wxALIGN_CENTER_VERTICAL);
		options = new wxPanel(this);
		row = new wxBoxSizer(wxHORIZONTAL);
		wxBoxSizer *group = nullptr;
		auto begin_group = [&] {
			group = new wxBoxSizer(wxHORIZONTAL);
			row->Add(group, 0, wxALIGN_CENTER_VERTICAL);
		};
		auto field = [&](wxWindow *w, int gap) { group->Add(w, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(gap)); };
		begin_group();
		pivot = new wxPanel(options, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(27, 27)));
		pivot->SetToolTip(_("Reference point"));
		pivot->Bind(wxEVT_PAINT, [this](wxPaintEvent&) {
			wxPaintDC dc(pivot);
			if (!tool) return;
			auto colour = wxSystemSettings::GetColour(wxSYS_COLOUR_WINDOWTEXT);
			dc.SetPen(wxPen(colour));
			int step = pivot->GetSize().x / 3;
			for (int i = 0; i < 9; ++i) {
				bool selected = selected_anchor == Vector2D(i % 3, i / 3) / 2;
				dc.SetBrush(selected ? wxBrush(colour) : *wxTRANSPARENT_BRUSH);
				int r = FromDIP(selected ? 3 : 2);
				dc.DrawRectangle((i % 3) * step + step/2 - r, (i / 3) * step + step/2 - r, 2*r+1, 2*r+1);
			}
		});
		pivot->Bind(wxEVT_LEFT_DOWN, [this](wxMouseEvent& e) {
			tool->parent->SetFocus();
			int step = pivot->GetSize().x / 3;
			tool->state.custom_pivot = {};
			tool->state.anchor = Vector2D(std::min(2, e.GetX()/step), std::min(2, e.GetY()/step)) / 2;
			tool->Record(_("Reference point"));
			Sync();
			tool->parent->Render();
		});
		field(pivot, 6);
		const wxString labels[] = {"X:", "Y:", "W:", "H:", wxString::FromUTF8("∠"), "H:", "V:"};
		for (int i = 0; i < 7; ++i) {
			if (i) begin_group();
			if (i == 2 || i == 4) field(separator(options), 6);
			if (i == 3) {
				link = new wxBitmapToggleButton(options, wxID_ANY, link_icon(),
					wxDefaultPosition, wxDefaultSize, wxBU_EXACTFIT);
				link->SetToolTip(_("Maintain aspect ratio"));
				link->Bind(wxEVT_TOGGLEBUTTON, [this](wxCommandEvent& e) {
					tool->linked = e.IsChecked();
					tool->parent->SetFocus();
				});
				field(link, 5);
			}
			auto title = new wxStaticText(options, wxID_ANY, labels[i]);
			title->SetToolTip(wxGetTranslation(fields[i]));
			BindScrub(title, i);
			field(title, 3);
			auto input = inputs[i] = new wxTextCtrl(options, wxID_ANY, wxEmptyString, wxDefaultPosition,
				wxSize(FromDIP(i < 2 ? 60 : 53), -1), wxTE_PROCESS_ENTER | wxTE_RIGHT);
			input->SetToolTip(wxGetTranslation(fields[i]));
			input->Bind(wxEVT_TEXT_ENTER, [this, i](wxCommandEvent&) {
				Enter(i);
				tool->parent->SetFocus();
			});
			input->Bind(wxEVT_KILL_FOCUS, [this, i](wxFocusEvent& e) { Enter(i); e.Skip(); });
			field(input, 2);
			field(new wxStaticText(options, wxID_ANY, wxString::FromUTF8(i < 2 ? "px" : i < 4 ? "%" : "°")), 6);
		}
		begin_group();
		field(separator(options), 6);
		field(new wxStaticText(options, wxID_ANY, _("Sampling:")), 3);
		wxString levels[] = {_("Coarse"), _("Standard"), _("Fine")};
		quality = new wxChoice(options, wxID_ANY, wxDefaultPosition, wxDefaultSize, std::size(levels), levels);
		quality->SetToolTip(_("Warp sampling quality"));
		quality->Bind(wxEVT_CHOICE, [this](wxCommandEvent& e) {
			tool->state.quality = e.GetSelection();
			tool->Record(_("Warp sampling quality"));
			tool->Update();
			tool->parent->SetFocus();
		});
		field(quality, 4);
		auto page = new wxBoxSizer(wxHORIZONTAL);
		page->Add(row, 1, wxALIGN_CENTER_VERTICAL);
		more = new wxButton(options, wxID_ANY, wxString::FromUTF8("»"), wxDefaultPosition, wxDefaultSize, wxBU_EXACTFIT);
		more->SetToolTip(_("More transform options"));
		more->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { Page(next); tool->parent->SetFocus(); });
		page->Add(more, 0, wxRIGHT | wxALIGN_CENTER_VERTICAL, FromDIP(4));
		options->SetSizer(page);
		options->SetMinSize({1, page->GetMinSize().y + FromDIP(6)});
		// Sizers also send forced size events when nothing changed. Don't
		// show and re-hide every off-page native control on each layout.
		options->Bind(wxEVT_SIZE, [this](wxSizeEvent&) {
			if (page_size != options->GetClientSize()) Page(0);
		});
		Bind(wxEVT_DPI_CHANGED, [this](wxDPIChangedEvent& e) {
			widths.clear();
			page_size = wxDefaultSize;
			e.Skip();
		});
		strip->Add(options, 1, wxEXPAND);
		add(separator(this));
		warp = new wxBitmapToggleButton(this, wxID_ANY, GETBUNDLE(visual_perspective_grid, 16),
			wxDefaultPosition, wxDefaultSize, wxBU_EXACTFIT);
		warp->SetToolTip(_("Warp"));
		warp->Bind(wxEVT_TOGGLEBUTTON, [this](wxCommandEvent&) {
			if (tool->mode != typesetting::Mode::Warp) previous_mode = tool->mode;
			tool->SetSubTool(int(tool->mode == typesetting::Mode::Warp ? previous_mode : typesetting::Mode::Warp));
			tool->parent->SetFocus();
		});
		add(warp);
		add(separator(this));
		auto cancel = new wxBitmapButton(this, wxID_ANY, GETBUNDLE(kara_split_cancel, 16));
		cancel->SetToolTip(_("Cancel transform (Esc)"));
		cancel->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { tool->Finish(false); });
		add(cancel);
		apply = new wxBitmapButton(this, wxID_ANY, GETBUNDLE(kara_split_accept, 16));
		apply->SetToolTip(_("Apply transform (Enter)"));
		apply->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { tool->Finish(true); });
		add(apply);
		add(separator(this));
		auto history = new wxButton(this, wxID_ANY, _("History") + wxString::FromUTF8(" ▾"),
			wxDefaultPosition, wxDefaultSize, wxBU_EXACTFIT);
		history->Bind(wxEVT_BUTTON, [this, history](wxCommandEvent&) { tool->ShowHistory(history); });
		add(history);
		SetSizer(strip);
		SetMinSize({1, strip->GetMinSize().y});
		Bind(wxEVT_CHAR_HOOK, [this](wxKeyEvent& e) {
			if (tool && e.GetKeyCode() == WXK_ESCAPE) tool->Finish(false);
			else e.Skip();
		});
	}

	void Sync() {
		bool ready = !tool->sources.empty();
		if (mode->GetSelection() != int(tool->mode)) mode->SetSelection(int(tool->mode));
		bool warping = tool->mode == typesetting::Mode::Warp;
		if (warp->GetValue() != warping) warp->SetValue(warping);
		if (link->GetValue() != tool->linked) link->SetValue(tool->linked);
		auto anchor = tool->state.custom_pivot ? Vector2D() : tool->state.anchor;
		if (anchor != selected_anchor) {
			selected_anchor = anchor;
			pivot->Refresh();
		}
		apply->Enable(ready);
		auto tip = tool->status.empty() ? _("Apply transform (Enter)") : tool->status;
		if (apply->GetToolTipText() != tip) apply->SetToolTip(tip);
		bool changed = options->IsShown() != ready || hint->IsShown() == ready;
		if (changed) {
			options->Show(ready);
			hint->Show(!ready);
		}
		if (ready) {
			for (int i = 0; i < 7; ++i) {
				auto value = wxString::Format("%.2f", tool->Value(i));
				if (inputs[i]->GetValue() != value) inputs[i]->ChangeValue(value);
				if (inputs[i]->IsModified()) inputs[i]->DiscardEdits();
			}
			if (quality->GetSelection() != tool->state.quality) quality->SetSelection(tool->state.quality);
			quality->Enable(warping || tool->state.warped);
		}
		if (changed && IsShown()) Layout();
	}

	void StopScrub() {
		auto label = scrubbing;
		scrubbing = nullptr;
		if (label && label->HasCapture()) label->ReleaseMouse();
	}

	bool Scrubbing() const { return scrubbing != nullptr; }

	void Attach(VisualToolTransform *owner) {
		tool = owner;
		previous_mode = typesetting::Mode::Free;
		if (page_start) Page(0);
	}

	void Detach() {
		StopScrub();
		tool = nullptr;
		Hide();
		if (auto sizer = GetContainingSizer()) sizer->Detach(this);
		GetParent()->InvalidateBestSize();
	}
};

VisualToolTransform::VisualToolTransform(VideoDisplay *display, agi::Context *context)
: VisualToolBase(display, context) {
	connections.push_back(c->selectionController->AddSelectionListener(&VisualToolTransform::Reset, this));
}

VisualToolTransform::~VisualToolTransform() {
	ClearPreview();
	if (bar && !bar->IsBeingDeleted()) bar->Detach();
}

void VisualToolTransform::SetToolbar(wxToolBar *) {
	auto box = parent->GetParent();
	// Keep the native controls with this video box, not the short-lived tool.
	for (auto child : box->GetChildren()) {
		if (auto strip = dynamic_cast<TransformBar *>(child)) { bar = strip; break; }
	}
	if (!bar) bar = new TransformBar(box);
	bar->Attach(this);
	box->GetSizer()->Insert(0, bar.get(), 0, wxEXPAND | wxLEFT | wxTOP, box->FromDIP(2));
	Reset();
	// Do the first layout while the strip is still hidden.
	bar->SetSize(std::max(1, box->GetClientSize().x - box->FromDIP(2)), bar->GetMinSize().y);
	bar->Layout();
	bar->Show();
	box->InvalidateBestSize();
}

void VisualToolTransform::ClearPreview() {
	if (preview && c->project->VideoProvider()) c->project->VideoProvider()->SetSubtitlePreview({});
	preview = false;
}

void VisualToolTransform::Reset() {
	if (finishing) return;
	if (bar) bar->StopScrub();
	if (dragging && parent->HasCapture()) parent->ReleaseMouse();
	dragging = false;
	handle = -1;
	ClearPreview();
	sources.clear();
	status.clear();
	state = Transform();
	minimum = {1e7f, 1e7f};
	Vector2D maximum(-1e7f, -1e7f);
	// On undo the file can already be new while the selection is still old.
	auto const& selected = c->selectionController->GetSelectedSet();
	for (auto& line : c->ass->Events) {
		if (!selected.count(&line) || !IsDisplayed(&line) || line.Text.get().empty()) continue;
		Source source{};
		source.line = &line;
		source.alignment = GetLineAlignment(&line);
		if (source.alignment < 1 || source.alignment > 9) source.alignment = 2;
		source.clip = GetLineVectorClip(&line, source.clip_scale, source.inverse);
		source.placement = text_to_shape::WherePlaced(c, &line);
		auto& placement = source.placement;
		if (!placement.told) placement.at = placement.first = placement.second = GetLinePosition(&line);
		Vector2D size;
		if (text_to_shape::MeasureText(c, &line, size)) source.box = {{0, 0}, size};
		else source.box = GetLineBaseExtents(&line);
		auto& [lo, hi] = source.box;
		if (lo == hi) continue;
		hi = hi.Max(lo + 1);
		source.origin = GetLineOrigin(&line);
		typesetting::PerspectiveTags tags;
		tags.pos = placement.at;
		tags.org = source.origin ? source.origin : placement.at;
		GetLineScale(&line, tags.scale);
		float x, y, z;
		GetLineRotation(&line, x, y, z);
		tags.angle_x = x; tags.angle_y = y; tags.angle_z = z;
		GetLineShear(&line, x, y);
		tags.shear_x = x; tags.shear_y = y;
		typesetting::PerspectiveQuad(tags, source.alignment, lo, hi, script_res / layout_res, source.quad.data());
		if (!std::all_of(source.quad.begin(), source.quad.end(), usable)) continue;
		for (auto p : source.quad) {
			minimum = minimum.Min(p);
			maximum = maximum.Max(p);
		}
		sources.push_back(std::move(source));
	}
	maximum = maximum.Max(minimum + 1);
	extent = maximum - minimum;
	state.corners = {minimum, Vector2D(maximum, minimum), maximum, Vector2D(minimum, maximum)};
	history = {{state, _("Initial state")}};
	current = 0;
	if (bar) bar->Sync();
	parent->Refresh(false);
}

void VisualToolTransform::OnFileChanged() { Reset(); }
void VisualToolTransform::OnLineChanged() { Reset(); }
void VisualToolTransform::OnFrameChanged() {
	if (finishing) return;
	size_t count = 0;
	for (auto line : c->selectionController->GetSelectedSet())
		if (IsDisplayed(line) && !line->Text.get().empty()) ++count;
	if (count != sources.size() || std::any_of(sources.begin(), sources.end(), [this](Source const& s) {
		return s.placement.moving || !IsDisplayed(s.line);
	})) Reset();
}

Vector2D VisualToolTransform::Map(Vector2D p) const { return state.At((p - minimum) / extent); }

namespace {
	template<typename F> bool map_points(Spline& path, F map) {
		for (auto& curve : path) {
			auto change = [&](Vector2D& p) { p = map(p); return usable(p); };
			if (!change(curve.p1)) return false;
			if (curve.type != SplineCurve::POINT && !change(curve.p2)) return false;
			if (curve.type == SplineCurve::BICUBIC && (!change(curve.p3) || !change(curve.p4))) return false;
		}
		return true;
	}

	// Subdivide in source space, testing the error *after* bending the curve.
	// This includes implicit closing segments, which are straight only before warping.
	template<typename F> std::string bend(Spline const& path, F map, int quality) {
		Spline result;
		Vector2D first, last;
		float tolerance = 1.f / (1 << quality);
		auto segment = [&](auto&& self, SplineCurve curve, int level) -> bool {
			auto start = result.back().EndPoint(), end = map(curve.EndPoint());
			if (!usable(end) || result.size() > 100000) return false;
			for (float t : {.25f, .5f, .75f}) {
				auto sample = map(curve.GetPoint(t));
				if (!usable(sample)) return false;
				if (level < 10 && (sample - (start + (end - start) * t)).Len() > tolerance) {
					auto [a, b] = curve.Split();
					return self(self, a, level+1) && self(self, b, level+1);
				}
			}
			result.emplace_back(start, end);
			return true;
		};
		auto close = [&] { return !first || last == first || segment(segment, {last, first}, 0); };
		for (auto curve : path) {
			if (curve.type == SplineCurve::POINT) {
				if (!close() || !usable(map(curve.p1))) return {};
				first = curve.p1;
				result.emplace_back(map(first));
			}
			else if (result.empty() || !segment(segment, curve, 0)) return {};
			last = curve.EndPoint();
		}
		return close() ? result.EncodeToAss() : std::string();
	}
}

bool VisualToolTransform::PrepareWarp() {
	for (auto& source : sources) {
		if (!source.shapes.empty()) continue;
		auto line = source.line;
		bool drawing = false, text = false;
		for (auto const& b : line->ParseTags()) {
			drawing |= b->GetType() == AssBlockType::DRAWING;
			text |= b->GetType() == AssBlockType::PLAIN && b->GetText().find_first_not_of(" \t") != std::string::npos;
		}
		if ((drawing && text) || source.placement.moving || line->Text.get().find("\\t(") != std::string::npos) {
			status = _("Warp requires static text or a single ASS drawing.");
			return false;
		}
		std::vector<std::string> reasons;
		std::vector<text_to_shape::Converted> pieces;
		if (drawing) pieces.push_back({line, line->Text.get()});
		else pieces = text_to_shape::ConvertLines(c, {line}, reasons);
		if (pieces.empty()) {
			if (!reasons.empty()) status = to_wx(reasons.front());
			return false;
		}
		std::vector<Source::Shape> shapes;
		for (auto const& piece : pieces) {
			AssDialogue copy(static_cast<AssDialogueBase const&>(*line));
			copy.Text = piece.text;
			auto pos = text_to_shape::WherePlaced(c, &copy).at;
			Source::Shape shape;
			for (auto const& b : copy.ParseTags()) {
				if (auto path = dynamic_cast<AssDialogueBlockDrawing *>(b.get())) {
					if (!shape.path.empty() || path->Scale < 1 || path->Scale > 30) return false;
					shape.path.SetScale(path->Scale);
					if (!shape.path.DecodeFromAss(path->GetText())) return false;
				}
				if (auto tags = dynamic_cast<AssDialogueBlockOverride *>(b.get())) {
					static const std::set<std::string> baked = {"\\pos", "\\org", "\\an", "\\a", "\\p", "\\fr", "\\frz",
						"\\frx", "\\fry", "\\fscx", "\\fscy", "\\fax", "\\fay", "\\clip", "\\iclip"};
					if (shape.path.empty()) {
						for (auto const& tag : tags->Tags)
							if (!baked.count(tag.Name)) shape.prefix += static_cast<std::string>(tag);
					}
				}
			}
			if (shape.path.empty() || !map_points(shape.path, [&](Vector2D p) {
				if (!drawing) return p + pos;
				auto [lo, hi] = source.box;
				return typesetting::Project(source.quad, (p - lo) / (hi - lo));
			})) return false;
			shape.prefix = "{" + shape.prefix + "\\an7\\pos(0,0)\\fscx100\\fscy100\\frz0\\p1";
			shapes.push_back(std::move(shape));
		}
		source.shapes = std::move(shapes);
	}
	return true;
}

bool VisualToolTransform::Build() {
	if (!state.Valid() || (state.warped && !PrepareWarp())) return false;
	auto map = [this](Vector2D p) { return Map(p); };
	auto delta = state.corners[0] - minimum;
	bool translation = true;
	for (int i = 1; i < 4; ++i)
		translation &= (state.corners[i] - history.front().value.corners[i] - delta).Len() < .001f;
	for (auto& source : sources) {
		auto line = source.line;
		source.output.clear();
		std::string overrides;
		if (!source.clip.empty()) {
			Spline path;
			path.SetScale(source.clip_scale);
			if (!path.DecodeFromAss(source.clip)) return false;
			std::string clip;
			if (state.warped) clip = bend(path, map, state.quality);
			else {
				if (!map_points(path, map)) return false;
				path.SetScale(1);
				clip = path.EncodeToAss();
			}
			if (clip.empty()) return false;
			overrides = (source.inverse ? "\\iclip(" : "\\clip(") + clip + ")";
		}
		if (state.warped) {
			for (auto const& shape : source.shapes) {
				auto path = bend(shape.path, map, state.quality);
				if (path.empty()) return false;
				source.output.push_back(shape.prefix + overrides + "}" + path + "{\\p0}");
			}
			continue;
		}
		auto const& placement = source.placement;
		Vector2D first, second;
		if (translation) {
			first = placement.first + delta;
			second = placement.second + delta;
			if (source.origin) overrides += "\\org" + (source.origin + delta).PStr();
		}
		else {
			auto target = source.quad;
			for (auto& corner : target) corner = Map(corner);
			auto tags = typesetting::SolvePerspective(target.data(), source.alignment, source.box.first,
				source.box.second, script_res / layout_res, source.origin ? Map(source.origin) : Vector2D());
			if (!tags.ok || !usable(tags.pos) || !usable(tags.scale)) return false;
			first = second = tags.pos;
			if (placement.moving) {
				auto at = Map(placement.at), a = Map(placement.first), b = Map(placement.second);
				if (!at || !a || !b) return false;
				first = tags.pos + a - at;
				second = tags.pos + b - at;
			}
			auto set = [&](const char *tag, double value, double fallback, int precision) {
				auto number = float_to_string(value, precision);
				if (number == "-0") number = "0";
				if (number != float_to_string(fallback, precision)) overrides += tag + number;
			};
			auto style = c->ass->GetStyle(line->Style);
			if (!style) style = c->ass->GetStyle("Default");
			if (source.origin || std::abs(tags.angle_x) + std::abs(tags.angle_y) + std::abs(tags.angle_z) > .00001)
				overrides += "\\org" + tags.org.PStr();
			set("\\fscx", tags.scale.X(), style ? style->scalex : 100, 3);
			set("\\fscy", tags.scale.Y(), style ? style->scaley : 100, 3);
			set("\\fax", tags.shear_x, 0, 6);
			set("\\frx", tags.angle_x, 0, 5);
			set("\\fry", tags.angle_y, 0, 5);
			set("\\frz", tags.angle_z, style ? style->angle : 0, 5);
		}
		auto [name, value] = text_to_shape::PlacementOverride(placement, first, second);
		overrides += name + value;
		// Rewrite the leading overrides in one pass, not one parse per tag per
		// mouse motion. Never strip per-run formatting from the rest of the line.
		std::string prefix, suffix;
		bool leading = true;
		for (auto const& block : line->ParseTags()) {
			auto tags = dynamic_cast<AssDialogueBlockOverride *>(block.get());
			if (!tags) {
				if (block->GetType() != AssBlockType::COMMENT) leading = false;
				suffix += block->GetText();
				continue;
			}
			std::erase_if(tags->Tags, [&](AssOverrideTag const& tag) {
				static const std::set<std::string> placement_tags = {"\\pos", "\\move", "\\org", "\\clip", "\\iclip"};
				static const std::set<std::string> geometry = {"\\fr", "\\frz", "\\frx", "\\fry", "\\fscx", "\\fscy", "\\fax", "\\fay"};
				if (source.clip.empty() && (tag.Name == "\\clip" || tag.Name == "\\iclip")) return false;
				return placement_tags.count(tag.Name) || (leading && !translation && geometry.count(tag.Name));
			});
			if (leading) {
				for (auto const& tag : tags->Tags) prefix += static_cast<std::string>(tag);
			}
			else if (!tags->Tags.empty()) suffix += tags->GetText();
		}
		source.output.push_back("{" + prefix + overrides + "}" + suffix);
	}
	return true;
}

void VisualToolTransform::Update() {
	status.clear();
	if (sources.empty() || (state.corners == history.front().value.corners && !state.warped)) ClearPreview();
	else if (!Build()) {
		if (status.empty()) status = _("This selection cannot be transformed to that shape.");
		ClearPreview();
	}
	else if (auto provider = c->project->VideoProvider()) {
		SubtitlePreview records;
		for (auto const& source : sources) {
			AssDialogue copy(static_cast<AssDialogueBase const&>(*source.line));
			for (auto const& text : source.output) {
				copy.Text = text;
				records[source.line->Row].push_back(copy.GetEntryData());
			}
		}
		provider->SetSubtitlePreview(std::move(records));
		preview = true;
	}
	if (bar) bar->Sync();
	parent->Render();
}

void VisualToolTransform::Finish(bool apply) {
	if (finishing) return;
	if (apply && !status.empty()) {
		wxMessageBox(status, _("Free Transform"), wxOK | wxICON_INFORMATION, parent);
		return;
	}
	finishing = true;
	if (apply && preview) {
		Selection selection;
		AssDialogue *active = nullptr;
		for (auto const& source : sources) {
			if (!state.warped) {
				source.line->Text = source.output.front();
				continue;
			}
			// An outline is not editable text. Keep its source in the file.
			source.line->Comment = true;
			auto insert = c->ass->iterator_to(*source.line);
			if (!source.line->Fold.hasFold() || !source.line->Fold.isEnd()) ++insert;
			for (auto const& text : source.output) {
				auto line = new AssDialogue(*source.line);
				line->Text = text;
				line->Comment = false;
				line->Fold = {};
				c->ass->DeleteExtradataValue(*line, folds_key);
				c->ass->DeleteExtradataValue(*line, fold_name_key);
				c->ass->Events.insert(insert, *line);
				selection.insert(line);
				if (!active) active = line;
			}
		}
		preview = false; // the commit replaces the renderer's preview
		c->ass->Commit(state.warped ? _("Warp") : _("Free Transform"), state.warped ?
			AssFile::COMMIT_DIAG_ADDREM | AssFile::COMMIT_DIAG_META : AssFile::COMMIT_DIAG_TEXT);
		if (active) c->selectionController->SetSelectionAndActive(std::move(selection), active);
	}
	else ClearPreview();
	parent->SetFocus();
	// Do not remove the button or its owner in the middle of a wx event.
	CallAfter([this] { cmd::call("video/tool/cross", c); });
}

void VisualToolTransform::Record(wxString const& label) {
	if (state == history[current].value) return;
	history.resize(current + 1);
	history.push_back({state, label});
	// Keep the unmodified source at index zero, including after a long session.
	if (history.size() > 101) history.erase(history.begin() + 1);
	current = static_cast<int>(history.size()) - 1;
}

void VisualToolTransform::Restore(int index) {
	if (index < 0 || size_t(index) >= history.size() || dragging) return;
	current = index;
	state = history[index].value;
	Update();
}

void VisualToolTransform::ShowHistory(wxWindow *button) {
	wxMenu menu;
	int id = wxID_HIGHEST + 1;
	auto append = [&](wxMenu& list, wxString name, bool active) {
		if (name.empty()) name = _("Initial state");
		name.Replace("&", "&&");
		name.Replace("\t", " ");
		list.AppendCheckItem(id++, name)->Check(active);
	};
	for (int i = 0; i < int(history.size()); ++i) append(menu, history[i].label, i == current);
	int file_start = id;
	auto [labels, index] = c->subsController->History();
	if (!labels.empty()) {
		menu.AppendSeparator();
		auto file = new wxMenu;
		for (int i = 0; i < int(labels.size()); ++i) append(*file, labels[i], i == index);
		menu.AppendSubMenu(file, _("Subtitle history"));
	}
	int result = button->GetPopupMenuSelectionFromUser(menu, wxPoint(0, button->GetSize().y));
	parent->SetFocus();
	if (result == wxID_NONE) return;
	if (result < file_start) Restore(result - wxID_HIGHEST - 1);
	else if (result - file_start != index) {
		if (preview && wxMessageBox(_("Discard the pending transform and switch to this subtitle revision?"),
			_("Subtitle history"), wxYES_NO | wxNO_DEFAULT | wxICON_QUESTION, parent) != wxYES) return;
		c->subsController->JumpToHistory(result - file_start);
	}
}

void VisualToolTransform::PrependContextMenu(wxMenu& menu) {
	int pos = 0;
	for (int i = 0; i < int(std::size(actions)); ++i) {
		auto item = menu.Insert(pos++, wxID_ANY, action_name(i), wxEmptyString,
			i < mode_count ? wxITEM_CHECK : wxITEM_NORMAL);
		if (i < mode_count) item->Check(i == int(mode));
		else item->Enable(!sources.empty());
		menu.Bind(wxEVT_MENU, [this, i](wxCommandEvent&) { Action(i); }, item->GetId());
		if (i == mode_count - 1 || i == FlipVertical) menu.InsertSeparator(pos++);
	}
}

void VisualToolTransform::SetSubTool(int index) {
	if (index < 0 || index >= mode_count || dragging || finishing) return;
	mode = Mode(index);
	handle = -1;
	if (bar) bar->Sync();
	parent->Render();
}

void VisualToolTransform::Action(int id) {
	if (dragging || finishing) return;
	parent->SetFocus();
	if (id < mode_count) return SetSubTool(id);
	if (sources.empty()) return;
	auto pivot = state.Pivot();
	if (id <= Counterclockwise) state.Rotate(pivot, id == Rotate180 ? 180.f : id == Clockwise ? 90.f : -90.f);
	else {
		Vector2D factors = id == FlipHorizontal ? Vector2D(-1, 1) : Vector2D(1, -1);
		for (auto& p : state.corners) p = pivot + (p - pivot) * factors;
		for (auto& d : state.offsets) d = d * factors;
		state.angle = -state.angle;
		state.scale = state.scale * factors;
		state.skew = -state.skew;
	}
	Record(action_name(id));
	Update();
}

float VisualToolTransform::Value(int index) const {
	switch (index) {
		case 0: return state.Pivot().X();
		case 1: return state.Pivot().Y();
		case 2: return state.scale.X();
		case 3: return state.scale.Y();
		case 4: return state.angle;
		case 5: return state.skew.X();
		default: return state.skew.Y();
	}
}

void VisualToolTransform::ChangeField(int index, float value, bool record) {
	if (finishing || sources.empty() || dragging) return;
	// Scrubbing always starts from the mouse-down snapshot, so dragging back
	// to the starting pixel restores the exact original geometry.
	auto next = record ? state : before;
	auto pivot = next.Pivot();
	if (index < 2) next.Translate(index == 0 ? Vector2D(value - pivot.X(), 0) : Vector2D(0, value - pivot.Y()));
	else if (index < 4) {
		if (std::abs(value) < .01f) return;
		float f = value / (index == 2 ? next.scale.X() : next.scale.Y());
		if (f != 1) next.Resize(pivot, {linked || index == 2 ? f : 1, linked || index == 3 ? f : 1});
	}
	else if (index == 4) {
		if (value != next.angle) next.Rotate(pivot, value - next.angle);
	}
	else {
		if (std::abs(value) >= 90) return;
		auto skew = index == 5 ? Vector2D(value, next.skew) : Vector2D(next.skew, value);
		if (skew != next.skew) next.Skew(pivot, skew);
	}
	if (next == state || !next.Valid()) return;
	state = next;
	if (record) Record(wxGetTranslation(fields[index]));
	Update();
}

Vector2D VisualToolTransform::SideHandle(int edge, bool axis) const {
	// Offset in display pixels, independent of zoom and the user's rotation pivot.
	auto mid = FromScriptCoords(state.At(handles[Edge + edge]));
	auto out = (mid - FromScriptCoords(state.At({.5f, .5f}))).Unit();
	auto p = mid + out * parent->FromDIP(28);
	if (!axis) return p;
	return p + out.Perpendicular() * parent->FromDIP(edge == 0 || edge == 3 ? 32 : -32);
}

void VisualToolTransform::Draw() {
	if (finishing || sources.empty() || !video_size) return;
	auto point = [&](Vector2D uv) { return FromScriptCoords(state.At(uv)); };
	int cells = mode == Mode::Warp ? 3 : 1;
	int samples = state.warped ? 32 : 1;
	std::vector<float> lines;
	auto line = [&](Vector2D a, Vector2D b) {
		lines.insert(lines.end(), {a.X(), a.Y(), b.X(), b.Y()});
	};
	float dash = parent->FromDIP(5);
	auto segment = [&](Vector2D a, Vector2D b) {
		if (mode != Mode::Free || state.warped) return line(a, b);
		auto d = b - a;
		// Bound tessellation even for an extremely enlarged, off-screen box.
		int n = int(std::clamp(d.Len() / (2 * dash), 1.f, 4096.f));
		for (int k = 0; k < n; ++k)
			line(a + d * (float(k) / n), a + d * ((k + .5f) / n));
	};
	for (int i = 0; i <= cells; ++i) {
		float v = float(i) / cells;
		for (int j = 0; j < samples; ++j) {
			float a = float(j) / samples, b = float(j + 1) / samples;
			segment(point({v, a}), point({v, b}));
			segment(point({a, v}), point({b, v}));
		}
	}
	auto outline = to_wx(line_color_secondary_opt->GetColor());
	auto highlight = to_wx(highlight_color_secondary_opt->GetColor());
	gl.SetLineColour(to_wx(line_color_primary_opt->GetColor()), .9f);
	gl.DrawLines(2, lines);
	gl.SetFillColour(outline, 0);
	float r = parent->FromDIP(5);
	auto select = [&](int i) { gl.SetLineColour(handle == i ? highlight : outline, 1, handle == i ? 2 : 1); };
	for (int i = 0; i < (mode == Mode::Warp ? 16 : 8); ++i) {
		auto p = point(mode == Mode::Warp ? node(i) : handles[i]);
		select(i);
		gl.DrawRectangle(p - r, p + r);
	}
	if (mode == Mode::Free) {
		for (int i = 0; i < 4; ++i) {
			auto p = SideHandle(i, false);
			Vector2D a(r, 0), b(-.35f*r, r);
			if (i % 2) { a = a.Perpendicular(); b = b.Perpendicular(); }
			select(Shear + i);
			gl.DrawLine(p - a - b, p + a - b);
			gl.DrawLine(p + a - b, p + a + b);
			gl.DrawLine(p + a + b, p - a + b);
			gl.DrawLine(p - a + b, p - a - b);

			p = SideHandle(i, true);
			select(Axis + i);
			gl.SetFillColour(highlight, handle == Axis + i ? .3f : .14f);
			gl.DrawRectangle(p - r, p + r);
			auto d = (i % 2 ? Vector2D(1, 0) : Vector2D(0, 1)) * r * .75f;
			gl.DrawLine(p - d, p + d);
			gl.SetFillColour(handle == Axis + i ? highlight : outline);
			for (auto end : {d, -d}) {
				auto base = p + end * .3f;
				gl.DrawTriangle(p + end, base + end.Perpendicular() * .45f, base - end.Perpendicular() * .45f);
			}
			gl.SetFillColour(outline, 0);
		}
	}
	auto p = FromScriptCoords(state.Pivot());
	if (mode == Mode::Free && handle == Rotate && mouse_pos && (mouse_pos - p).Len() > 3*r) {
		gl.SetLineColour(highlight);
		gl.DrawLine(p, mouse_pos);
		auto direction = (mouse_pos - p).Unit();
		auto normal = direction.Perpendicular();
		if (normal.Y() > 0) normal = -normal;
		auto center = mouse_pos - direction * (2.8f*r) + normal * (1.8f*r);
		gl.DrawRing(center, 1.2f*r, 1.2f*r, 1, 120, 405);
		auto tip = center + Vector2D(-.6f*r, -1.04f*r);
		gl.SetFillColour(highlight);
		gl.DrawTriangle(tip + Vector2D(.65f*r, -.35f*r), tip + Vector2D(-.6f*r, -.3f*r), tip + Vector2D(0, .65f*r));
	}
	select(Pivot);
	gl.SetFillColour(highlight, .65f);
	gl.DrawCircle(p, r);
	gl.DrawLine(p - Vector2D(2*r, 0), p + Vector2D(2*r, 0));
	gl.DrawLine(p - Vector2D(0, 2*r), p + Vector2D(0, 2*r));
}

int VisualToolTransform::Hit(Vector2D p) {
	float best = parent->FromDIP(8);
	int hit = -1;
	for (int i = 0; i < (mode == Mode::Warp ? 16 : 8); ++i) {
		auto uv = mode == Mode::Warp ? node(i) : handles[i];
		float distance = (FromScriptCoords(state.At(uv)) - p).Len();
		if (distance < best) { best = distance; hit = i; grab_uv = uv; }
	}
	if (mode == Mode::Free) {
		for (int i = 0; i < 4; ++i) for (bool axis : {false, true}) {
			float distance = (SideHandle(i, axis) - p).Len();
			if (distance < best) {
				best = distance;
				hit = (axis ? Axis : Shear) + i;
				grab_uv = handles[Edge + i];
			}
		}
		if ((FromScriptCoords(state.Pivot()) - p).Len() < best) return Pivot;
	}
	if (hit != -1) return hit;
	int outside = mode == Mode::Free ? Rotate : -1;
	if (!state.warped && mode != Mode::Warp) {
		// Valid unwarped quads are convex, including after mirroring.
		auto q = ToScriptCoords(p);
		bool positive = false, negative = false;
		for (int i = 0; i < 4; ++i) {
			auto a = state.corners[i], b = state.corners[(i+1)%4];
			auto side = (b - a).Cross(q - a);
			positive |= side > 0;
			negative |= side < 0;
		}
		return positive && negative ? outside : Move;
	}
	// Find the closest surface point, including after a perspective or warp.
	grab_uv = {.5f, .5f};
	best = 1e20f;
	for (float step = .25f; step > .00001f; step *= .5f) {
		auto center = grab_uv;
		for (int i = -2; i <= 2; ++i) for (int j = -2; j <= 2; ++j) {
			auto uv = center + Vector2D(i, j) * step;
			if (uv.X() < 0 || uv.Y() < 0 || uv.X() > 1 || uv.Y() > 1) continue;
			float distance = (FromScriptCoords(state.At(uv)) - p).SquareLen();
			if (distance < best) { best = distance; grab_uv = uv; }
		}
	}
	if (best < 9) return mode == Mode::Warp ? WarpInterior : Move;
	return outside;
}

void VisualToolTransform::Drag(Vector2D point, bool shift, bool alt) {
	auto last = state;
	state = before;
	auto delta = point - drag_start;
	auto pivot = before.Pivot();
	if (handle == Pivot) {
		if (delta != Vector2D(0, 0)) state.custom_pivot = pivot + delta;
		if (bar) bar->Sync();
		parent->Render();
		return;
	}
	if (delta == Vector2D(0, 0)) { if (!(state == last)) Update(); return; }
	if (mode == Mode::Warp) {
		if (handle == 0 || handle == 3 || handle == 12 || handle == 15) {
			state.offsets[handle] = state.offsets[handle] + delta;
			state.warped = true;
		}
		else state.Warp(grab_uv, delta);
	}
	else if (handle == Move) state.Translate(shift ? delta.SingleAxis() : delta);
	else if (handle == Rotate) {
		if ((point - pivot).SquareLen() < 1e-6f) { state = last; return; }
		float angle = ((point - pivot).Angle() - (drag_start - pivot).Angle()) * degrees;
		if (shift) angle = std::round(angle / 15) * 15;
		state.Rotate(pivot, angle);
	}
	else if (handle >= Axis) state.Translate(handle % 2 ? Vector2D(delta, 0) : Vector2D(0, delta));
	else if (handle >= Shear) {
		if (alt) pivot = before.At(1.f - grab_uv);
		state.DragSkew(pivot, before.At(grab_uv), delta, handle % 2 == 0);
	}
	else if (mode == Mode::Free) {
		if (!alt) pivot = before.At(1.f - grab_uv);
		auto size = typesetting::RotatePoint(before.At(grab_uv) - pivot, -before.angle);
		auto moved = size + typesetting::RotatePoint(delta, -before.angle);
		float x = grab_uv.X() != .5f && std::abs(size.X()) > .001f ? moved.X()/size.X() : 1;
		float y = grab_uv.Y() != .5f && std::abs(size.Y()) > .001f ? moved.Y()/size.Y() : 1;
		if (handle < 4 && linked != shift) x = y = size.Dot(moved) / std::max(.001f, size.SquareLen());
		state.Resize(pivot, {x, y});
	}
	else if (handle < 4 && mode == Mode::Perspective) {
		auto d = typesetting::RotatePoint(delta, -before.angle).SingleAxis();
		delta = typesetting::RotatePoint(d, before.angle);
		int opposite = handle ^ (d.X() != 0 ? 1 : 3);
		state.corners[handle] = state.corners[handle] + delta;
		state.corners[opposite] = state.corners[opposite] - delta;
	}
	else {
		if (shift) delta = delta.SingleAxis();
		int i = handle % 4;
		state.corners[i] = state.corners[i] + delta;
		if (handle >= 4) state.corners[(i+1)%4] = state.corners[(i+1)%4] + delta;
	}
	if (!state.Valid()) state = last;
	if (!(state == last)) Update();
}

void VisualToolTransform::OnMouseEvent(wxMouseEvent& event) {
	if (finishing || sources.empty() || !video_size || (bar && bar->Scrubbing())) return;
	Vector2D p(event.GetPosition());
	mouse_pos = event.Leaving() ? Vector2D() : p;
	if (!dragging && (event.Moving() || event.Entering() || event.Leaving())) {
		int old = handle;
		handle = mouse_pos ? Hit(p) : -1;
		if (old != handle || handle == Rotate) parent->RequestHoverRedraw();
		return;
	}
	if (event.LeftDown() && !dragging) {
		handle = Hit(p);
		if (handle < 0) return;
		if (mode == Mode::Warp && !PrepareWarp()) {
			wxMessageBox(status.empty() ? _("Warp requires static text or a single ASS drawing.") : status,
				_("Warp"), wxOK | wxICON_INFORMATION, parent);
			status.clear();
			return;
		}
		before = state;
		drag_start = ToScriptCoords(p);
		dragging = true;
		parent->CaptureMouse();
	}
	else if (dragging && (event.Dragging() || event.LeftUp())) {
		Drag(ToScriptCoords(p), event.ShiftDown(), event.AltDown());
		if (event.LeftUp()) {
			dragging = false;
			if (parent->HasCapture()) parent->ReleaseMouse();
			if (handle == Move) Record(_("Move"));
			else if (mode != Mode::Free) Record(action_name(int(mode)));
			else if (handle == Pivot) Record(_("Reference point"));
			else if (handle == Rotate) Record(_("Rotate selection"));
			else if (handle >= Axis) Record(_("Move"));
			else if (handle >= Shear) Record(_("Skew"));
			else Record(_("Resize selection"));
			handle = Hit(p);
			parent->RequestHoverRedraw();
		}
	}
	else if (event.LeftDClick() && !dragging) {
		if (Hit(p) != Pivot) return Finish(true);
		state.custom_pivot = {};
		state.anchor = {.5f, .5f};
		Record(_("Reference point"));
		if (bar) bar->Sync();
		parent->Render();
	}
}

bool VisualToolTransform::OnKeyEvent(wxKeyEvent& event) {
	if (finishing) return false;
	int key = event.GetKeyCode();
	if (key == WXK_ESCAPE) { Finish(false); return true; }
	if (dragging || (bar && bar->Scrubbing())) return false;
	if (key == WXK_RETURN || key == WXK_NUMPAD_ENTER) { Finish(true); return true; }
	if (event.CmdDown() && (key == 'Z' || key == 'Y')) {
		Restore(current + (key == 'Y' || event.ShiftDown() ? 1 : -1));
		return true;
	}
	if (sources.empty() || event.CmdDown() || event.AltDown()) return false;
	Vector2D nudge;
	switch (key) {
		case WXK_LEFT: nudge = {-1, 0}; break;
		case WXK_RIGHT: nudge = {1, 0}; break;
		case WXK_UP: nudge = {0, -1}; break;
		case WXK_DOWN: nudge = {0, 1}; break;
		default: return false;
	}
	state.Translate(nudge * (event.ShiftDown() ? 10.f : 1.f));
	Record(_("Move"));
	Update();
	return true;
}
