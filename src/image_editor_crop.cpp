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

#include "image_editor_canvas.h"
#include "image_editor_controls.h"
#include "image_editor_transform.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <memory>
#include <new>
#include <numbers>
#include <system_error>
#include <utility>

#include <wx/msgdlg.h>

namespace image_editor::ui {
namespace {

using Dimensions = CropOptions::Dimensions;
using Overlay = CropOptions::Overlay;
using Visibility = CropOptions::Visibility;

enum Preset { Ratio, Pixels, Original, FirstRatio };
constexpr int ratios[][2] = {
	{1, 1}, {4, 5}, {5, 7}, {2, 3}, {3, 4}, {16, 9}, {5, 4}, {7, 5}, {3, 2}, {4, 3}, {9, 16}
};

enum CropAction {
	ApplyCrop = 1, DiscardCrop, UndoCrop, RedoCrop, ResetCrop, FromLayer, FromSelection,
	SwapSides, ClearFields, ReadFields, NextOverlay, RotateOverlay, DeletePixels,
	Straighten, ResetAngle, FitToPhoto,
	PresetBase = 100, AlignBase = 200, OverlayBase = 300, VisibilityBase = 400, ShieldBase = 500
};

constexpr int line_handle = 10;

wxArrayString Presets() {
	wxArrayString names;
	names.Add(_("Ratio"));
	names.Add(_("W x H (px)"));
	names.Add(_("Original Ratio"));
	for (auto const& ratio : ratios)
		names.Add(wxString::Format("%d : %d", ratio[0], ratio[1]));
	return names;
}

class CropBar final : public wxPanel {
public:
	using wxPanel::wxPanel;
	EditorChoice *preset = nullptr;
	wxTextCtrl *width = nullptr, *height = nullptr;
	EditorCheck *trim = nullptr;
	EditorButton *accept = nullptr, *cancel = nullptr, *level = nullptr;
};

wxString DimensionText(double value, bool pixels) {
	if (!value) return {};
	wxString text = wxString::FromCDouble(value, 3);
	while (text.EndsWith("0")) text.RemoveLast();
	if (text.EndsWith(".")) text.RemoveLast();
	if (pixels) text += " px";
	return text;
}

double ReadDimension(wxTextCtrl *field, double previous, bool pixels) {
	wxString text = field->GetValue().Lower().Trim().Trim(false);
	if (text.empty()) return 0;
	if (text.EndsWith("px")) text.RemoveLast(2);
	text.Replace(",", ".");
	double value;
	if (!text.Trim().ToCDouble(&value) || !std::isfinite(value) || value <= 0) return previous;
	return pixels ? std::clamp(std::round(value), 1., 8192.) : std::clamp(std::round(value * 1000) / 1000, .001, 100000.);
}

bool SameRect(RectI a, RectI b) {
	return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h;
}

RectI CanvasRect(Document const& doc) {
	return {0, 0, doc.width, doc.height};
}

RectI CropBounds(RectI bounds, Document const& doc) {
	int x = std::max(0, bounds.x), y = std::max(0, bounds.y);
	return {x, y, std::min(doc.width, bounds.Right()) - x, std::min(doc.height, bounds.Bottom()) - y};
}

// Fit the desired aspect around the current centre. Switching presets must not
// keep shrinking the frame each time we toggle landscape and portrait.
RectI FitRatio(RectI rect, double ratio, Document const& doc, bool inside) {
	if (ratio <= 0) return rect;
	if (!inside && (rect.w == doc.width || rect.h == doc.height)) rect = CanvasRect(doc);
	double longest = std::max(rect.w, rect.h);
	double max_w = inside ? rect.w : std::min<double>(doc.width, longest);
	double max_h = inside ? rect.h : std::min<double>(doc.height, longest);
	int w = std::max(1, int(std::lround(std::min(max_w, max_h * ratio))));
	int h = std::max(1, int(std::lround(std::min(max_h, max_w / ratio))));
	return {std::clamp(rect.x + (rect.w - w) / 2, 0, doc.width - w),
		std::clamp(rect.y + (rect.h - h) / 2, 0, doc.height - h), w, h};
}

// Keep all corners of the crop inside the source. Inverse projection of a
// centred frame yields c*w+s*h <= W and s*w+c*h <= H. Check both parities
// of the integer pixel grid so rounding never exposes a hairline at an edge.
RectI InscribedFrame(Document const& doc, RectI frame, double radians, double ratio) {
	if (!radians) return FitRatio(frame, ratio, doc, true);
	CanvasRotation rotation(doc.width, doc.height, -radians, false);
	double c = std::abs(rotation.c), s = std::abs(rotation.s);
	RectI best;
	for (int x_parity = 0; x_parity < 2; ++x_parity) {
		for (int y_parity = 0; y_parity < 2; ++y_parity) {
			int cx2 = 2 * frame.x + frame.w - x_parity;
			int cy2 = 2 * frame.y + frame.h - y_parity;
			auto centre = rotation.Map(cx2 * .5, cy2 * .5);
			double limit_x = doc.width - std::abs(2 * centre.x - doc.width);
			double limit_y = doc.height - std::abs(2 * centre.y - doc.height);
			for (int w = frame.w - x_parity; w > 0; w -= 2) {
				double max_h = std::min({double(frame.h - y_parity), (limit_x - c * w) / s, (limit_y - s * w) / c});
				if (max_h < 1) continue;
				int h = int(max_h);
				if (ratio > 0) {
					if (w / ratio > max_h + .5) continue;
					h = std::max(1, int(std::lround(w / ratio)));
					if (h > max_h || (cy2 - h) % 2) continue;
				}
				else h -= (cy2 - h) % 2;
				if (w * h > best.w * best.h) best = {(cx2 - w) / 2, (cy2 - h) / 2, w, h};
			}
		}
	}
	if (!best.Empty()) return best;
	// A small crop in a corner can rotate outside the document completely.
	if (!SameRect(frame, CanvasRect(doc))) return InscribedFrame(doc, CanvasRect(doc), radians, ratio);
	return {doc.width / 2, doc.height / 2, 1, 1};
}

void OverlayMenu(EditorMenu& menu, CropOptions const& options) {
	wxString names[] = {_("Rule of Thirds"), _("Crop Grid"), _("Diagonal"), _("Triangle"),
		_("Golden Ratio"), _("Golden Spiral")};
	for (int i = 0; i < int(std::size(names)); ++i)
		menu.AppendCheckItem(OverlayBase + i, names[i])->Check(i == int(options.overlay));
	menu.AppendSeparator();
	wxString visibility[] = {_("Always Show Overlay"), _("Auto Show Overlay"), _("Never Show Overlay")};
	for (int i = 0; i < int(std::size(visibility)); ++i)
		menu.AppendCheckItem(VisibilityBase + i, visibility[i])->Check(i == int(options.visibility));
	menu.AppendSeparator();
	menu.Append(NextOverlay, _("Cycle Overlay") + "\tO");
	menu.Append(RotateOverlay, _("Cycle Orientation") + "\tShift+O")
		->Enable(options.overlay == Overlay::Triangle || options.overlay == Overlay::Spiral);
}

void AlignMenu(EditorMenu& menu) {
	wxString names[] = {_("Top Left"), _("Top Center"), _("Top Right"), _("Middle Left"),
		_("Center"), _("Middle Right"), _("Bottom Left"), _("Bottom Center"), _("Bottom Right")};
	for (int i = 0; i < int(std::size(names)); ++i)
		menu.Append(AlignBase + i, names[i]);
}

void ShieldMenu(EditorMenu& menu, CropOptions const& options) {
	for (int value : {0, 25, 50, 75, 100})
		menu.AppendCheckItem(ShieldBase + value, wxString::Format("%d%%", value))->Check(value == options.shield);
}

} // namespace

void PsCanvasPanel::BeginCrop() {
	if (!doc_ || crop_active_) return;
	CancelFreeTransform();
	crop_active_ = true;
	crop_handle_ = -1;
	crop_options_.canvas_width = doc_->width;
	crop_options_.canvas_height = doc_->height;
	auto& dimensions = crop_options_.dimensions;
	if (dimensions.preset == Original)
		dimensions = {Original, double(doc_->width), double(doc_->height)};
	auto rect = doc_->selection.active ? doc_->selection.Bounds() : CanvasRect(*doc_);
	if (rect.Empty()) rect = CanvasRect(*doc_);
	crop_rect_ = FitRatio(rect, dimensions.Ratio(), *doc_, true);
	RecordCropStep();
}

void PsCanvasPanel::CancelCrop() {
	if (!crop_active_) return;
	crop_active_ = false;
	if (crop_handle_ >= 0 && HasCapture()) ReleaseMouse();
	crop_handle_ = -1;
	crop_options_.history.clear();
	crop_options_.step = -1;
	crop_options_.straighten = false;
	crop_options_.rotation = 0;
	crop_options_.preview = {};
	ClearSmartGuides();
	SetCursor(wxNullCursor);
	SyncCropOptions();
	Refresh(false);
}

void PsCanvasPanel::CommitCrop() {
	if (!doc_ || !crop_active_) return;
	if (crop_handle_ == line_handle) return;
	RectI rect = CropBounds(crop_rect_, *doc_);
	if (rect.Empty()) return;
	auto const& dimensions = crop_options_.dimensions;
	int w = rect.w, h = rect.h;
	if (dimensions.preset == Pixels && (dimensions.width || dimensions.height)) {
		// A blank dimension follows the selection's aspect ratio.
		w = dimensions.width ? int(dimensions.width) : std::max(1, int(std::lround(dimensions.height * rect.w / rect.h)));
		h = dimensions.height ? int(dimensions.height) : std::max(1, int(std::lround(dimensions.width * rect.h / rect.w)));
	}
	bool resize = w != rect.w || h != rect.h;
	double rotation = crop_options_.rotation;
	bool crop = rotation != 0 || !SameRect(rect, CanvasRect(*doc_));
	if (!resize && !crop) { CancelCrop(); return; }
	bool trim = opts_->crop_delete_pixels && crop;
	auto size_error = [&] {
		wxMessageBox(_("The output image or a retained layer is too large. Reduce the output dimensions or increase the crop area."),
			_("Crop"), wxOK | wxICON_WARNING, this);
	};
	if (!rotation && !CanResizeImage(*doc_, rect, w, h, trim)) return size_error();
	try {
		// All layers and channels must succeed before publishing a single undo step.
		Document next = *doc_;
		next.previewing_filter = true;
		if (rotation && (!next.RotateCanvas(rotation, false) || !CanResizeImage(next, rect, w, h, trim))) return size_error();
		if (crop && !next.Crop(rect, trim)) return size_error();
		if (resize && !next.ResizeImage(w, h, ResampleMethod::Bicubic, 0, true)) return size_error();
		next.previewing_filter = false;
		next.PushHistory(rotation ? "Crop and Straighten" : "Crop");
		*doc_ = std::move(next);
	}
	catch (std::bad_alloc const&) {
		wxMessageBox(_("Not enough memory to crop this image."), _("Crop"), wxOK | wxICON_ERROR, this);
		return;
	}
	catch (std::system_error const&) {
		wxMessageBox(_("Unable to apply the transform. Check the layer and transformation bounds."),
			_("Straighten"), wxOK | wxICON_WARNING, this);
		return;
	}
	CancelCrop();
	RebuildComposite();
	RebuildSelectionOutline();
	FitToWindow();
	if (cb_.on_document_changed) cb_.on_document_changed();
}

void PsCanvasPanel::RecordCropStep() {
	auto& state = crop_options_;
	if (state.step >= 0) {
		auto const& last = state.history[state.step];
		if (SameRect(last.rect, crop_rect_) && last.rotation == state.rotation && last.dimensions.preset == state.dimensions.preset &&
			last.dimensions.width == state.dimensions.width && last.dimensions.height == state.dimensions.height) {
			SyncCropOptions();
			Refresh(false);
			return;
		}
	}
	state.history.resize(state.step + 1);
	state.history.push_back({crop_rect_, state.dimensions, state.rotation});
	if (state.history.size() > Document::kMaxHistory) state.history.erase(state.history.begin());
	state.step = int(state.history.size()) - 1;
	SyncCropOptions();
	Refresh(false);
}

bool PsCanvasPanel::CanStepCrop(int delta) const {
	int step = crop_options_.step + delta;
	return crop_active_ && crop_handle_ < 0 && step >= 0 && step < int(crop_options_.history.size());
}

void PsCanvasPanel::StepCrop(int delta) {
	if (!CanStepCrop(delta)) return;
	crop_options_.step += delta;
	auto const& step = crop_options_.history[crop_options_.step];
	crop_rect_ = step.rect;
	crop_options_.dimensions = step.dimensions;
	crop_options_.rotation = step.rotation;
	crop_options_.straighten = false;
	SyncCropOptions();
	Refresh(false);
}

void PsCanvasPanel::SyncCropOptions() {
	auto *panel = crop_options_.bar.get();
	if (!panel || panel->IsBeingDeleted()) return;
	auto *bar = static_cast<CropBar *>(panel);
	auto const& dims = crop_options_.dimensions;
	bar->preset->SetSelection(dims.preset);
	bar->width->ChangeValue(DimensionText(dims.width, dims.preset == Pixels));
	bar->height->ChangeValue(DimensionText(dims.height, dims.preset == Pixels));
	bar->trim->SetValue(opts_->crop_delete_pixels);
	bar->level->SetSelected(crop_options_.straighten);
	bar->accept->Enable(crop_active_);
	bar->cancel->Enable(crop_active_);
}

void PsCanvasPanel::StraightenCrop(double radians) {
	if (!doc_ || !crop_active_) return;
	crop_options_.dimensions = {};
	crop_options_.rotation = radians;
	CropCommand(FitToPhoto);
}

void PsCanvasPanel::CropCommand(int id) {
	if (!doc_ || id <= 0 || xform_.active || crop_handle_ >= 0) return;
	switch (id) {
	case ApplyCrop: CommitCrop(); return;
	case DiscardCrop: CancelCrop(); return;
	case UndoCrop: StepCrop(-1); return;
	case RedoCrop: StepCrop(1); return;
	case DeletePixels:
		opts_->crop_delete_pixels = !opts_->crop_delete_pixels;
		SyncCropOptions();
		return;
	}
	auto& state = crop_options_;
	Dimensions dims = state.dimensions;
	if (id == ReadFields) {
		auto *bar = static_cast<CropBar *>(state.bar.get());
		if (!bar) return;
		dims.width = ReadDimension(bar->width, dims.width, dims.preset == Pixels);
		dims.height = ReadDimension(bar->height, dims.height, dims.preset == Pixels);
		if (dims.width == state.dimensions.width && dims.height == state.dimensions.height) {
			SyncCropOptions();
			return;
		}
		if (dims.preset != Pixels) dims.preset = Ratio;
	}
	if (!crop_active_) BeginCrop();
	if (id == Straighten) {
		state.straighten = !state.straighten;
		SetCursor(state.straighten ? wxCursor(wxCURSOR_CROSS) : wxNullCursor);
		SyncCropOptions();
		Refresh(false);
		return;
	}
	if (id >= OverlayBase || id == NextOverlay || id == RotateOverlay) {
		if (id == NextOverlay) {
			state.overlay = Overlay((int(state.overlay) + 1) % int(Overlay::Count));
			if (state.visibility == Visibility::Never) state.visibility = Visibility::Always;
		}
		else if (id == RotateOverlay) state.orientation = (state.orientation + 1) % 4;
		else if (id >= ShieldBase) state.shield = id - ShieldBase;
		else if (id >= VisibilityBase) state.visibility = Visibility(id - VisibilityBase);
		else state.overlay = Overlay(id - OverlayBase);
		Refresh(false);
		return;
	}
	if (id == ResetAngle || id == FitToPhoto) {
		if (id == ResetAngle) state.rotation = 0;
		state.straighten = false;
		crop_rect_ = InscribedFrame(*doc_, CanvasRect(*doc_), state.rotation, dims.Ratio());
	}
	else if (id >= AlignBase) {
		int anchor = id - AlignBase;
		crop_rect_.x = (doc_->width - crop_rect_.w) * (anchor % 3) / 2;
		crop_rect_.y = (doc_->height - crop_rect_.h) * (anchor / 3) / 2;
	}
	else if (id == ResetCrop || id == FromLayer || id == FromSelection) {
		auto rect = CanvasRect(*doc_);
		if (id == FromSelection) rect = doc_->selection.Bounds();
		if (id == FromLayer && doc_->ActiveLayer())
			rect = CropBounds(TransformContentBounds(*doc_->ActiveLayer()), *doc_);
		if (rect.Empty()) return;
		state.rotation = 0;
		state.straighten = false;
		crop_rect_ = rect;
		state.dimensions = {};
	}
	else {
		if (id == ClearFields) dims = {};
		else if (id == SwapSides) {
			if (!dims.width && !dims.height) {
				dims.width = crop_rect_.w;
				dims.height = crop_rect_.h;
			}
			std::swap(dims.width, dims.height);
			if (dims.preset != Pixels) {
				dims.preset = Ratio;
				for (int i = 0; i < int(std::size(ratios)); ++i)
					if (dims.width == ratios[i][0] && dims.height == ratios[i][1]) dims.preset = FirstRatio + i;
			}
		}
		else if (id >= PresetBase) {
			int preset = id - PresetBase;
			dims = {preset};
			if (preset == Original) dims = {preset, double(doc_->width), double(doc_->height)};
			else if (preset >= FirstRatio) {
				auto const& ratio = ratios[preset - FirstRatio];
				dims = {preset, double(ratio[0]), double(ratio[1])};
			}
		}
		state.dimensions = dims;
		if (dims.Ratio()) {
			crop_rect_ = FitRatio(crop_rect_, dims.Ratio(), *doc_, false);
			if (state.rotation) crop_rect_ = InscribedFrame(*doc_, crop_rect_, state.rotation, dims.Ratio());
		}
	}
	RecordCropStep();
}

wxWindow *PsCanvasPanel::BuildCropOptions(wxWindow *parent) {
	auto *bar = new CropBar(parent, wxID_ANY);
	crop_options_.bar = bar;
	bar->SetBackgroundColour(kOptionsBarBg);
	bar->SetForegroundColour(kTextPrimary);
	bar->SetFont(EditorFont(parent, 10));
	auto *row = new wxBoxSizer(wxHORIZONTAL);
	auto add = [&](wxWindow *window, int gap = 3) {
		row->Add(window, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(gap));
	};
	auto divider = [&] {
		auto *line = new wxPanel(bar, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(1, 18)));
		line->SetBackgroundColour(kDocTabBarBg);
		row->Add(line, 0, wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, FromDIP(4));
	};
	auto icon = [&](char const *svg, wxString const& label, int command) {
		auto *button = IconButton(bar, MakeSvgIcon(svg, FromDIP(17)), label, wxSize(22, 21));
		if (command) button->Bind(wxEVT_BUTTON, [this, command](wxCommandEvent&) {
			SetFocus();
			CropCommand(command);
		});
		add(button);
		return button;
	};
	bar->preset = new EditorChoice(bar, Presets(), FromDIP(wxSize(99, 20)));
	bar->preset->SetPopupMinWidth(FromDIP(148));
	bar->preset->Bind(wxEVT_COMBOBOX, [this](wxCommandEvent& ev) {
		SetFocus();
		CropCommand(PresetBase + ev.GetSelection());
	});
	add(bar->preset, 6);
	auto field = [&](wxString const& label) {
		auto *box = new wxPanel(bar, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(59, 20)));
		box->SetBackgroundStyle(wxBG_STYLE_PAINT);
		auto *input = new wxTextCtrl(box, wxID_ANY, {}, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE | wxTE_PROCESS_ENTER);
		input->SetMinSize(FromDIP(wxSize(10, -1)));
		input->SetFont(bar->GetFont());
		input->SetBackgroundColour(kInputBg);
		input->SetForegroundColour(kTextPrimary);
		input->SetName(label);
		input->SetToolTip(label);
		auto *layout = new wxBoxSizer(wxHORIZONTAL);
		layout->Add(input, 1, wxALIGN_CENTER_VERTICAL | wxLEFT | wxRIGHT, FromDIP(4));
		box->SetSizer(layout);
		box->Bind(wxEVT_PAINT, [box, input](wxPaintEvent&) {
			wxAutoBufferedPaintDC dc(box);
			ClearPanel(dc, kOptionsBarBg);
			dc.SetBrush(wxBrush(kInputBg));
			dc.SetPen(wxPen(input->HasFocus() ? kAccentBlue : kInputBorder));
			dc.DrawRoundedRectangle(wxRect(box->GetClientSize()), box->FromDIP(2));
		});
		input->Bind(wxEVT_SET_FOCUS, [box](wxFocusEvent& ev) { box->Refresh(false); ev.Skip(); });
		input->Bind(wxEVT_KILL_FOCUS, [this, bar, box, input](wxFocusEvent& ev) {
			if (!bar->IsBeingDeleted() && !wxGetTopLevelParent(bar)->IsBeingDeleted() &&
				crop_options_.bar.get() == bar && input->IsModified()) CropCommand(ReadFields);
			box->Refresh(false);
			ev.Skip();
		});
		input->Bind(wxEVT_TEXT_ENTER, [this](wxCommandEvent&) { SetFocus(); });
		input->Bind(wxEVT_KEY_DOWN, [this, input](wxKeyEvent& ev) {
			int key = ev.GetKeyCode();
			if (key == WXK_ESCAPE) { SyncCropOptions(); SetFocus(); return; }
			if (key != WXK_UP && key != WXK_DOWN) { ev.Skip(); return; }
			bool pixels = crop_options_.dimensions.preset == Pixels;
			double step = ev.ShiftDown() ? 10. : 1.;
			double next = ReadDimension(input, 0, pixels) + (key == WXK_UP ? step : -step);
			input->ChangeValue(DimensionText(std::max(1., next), pixels));
			CropCommand(ReadFields);
			input->SelectAll();
		});
		add(box);
		return input;
	};
	bar->width = field(_("Width"));
	icon(R"(<path d="M3 8h18l-5-5M21 16H3l5 5" fill="none" stroke="#ddd" stroke-width="2"/>)",
		_("Swap Width and Height") + " (X)", SwapSides);
	bar->height = field(_("Height"));
	auto *clear = new EditorButton(bar, wxID_ANY, _("Clear"), ButtonStyle::Tool, wxSize(-1, 20));
	clear->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { SetFocus(); CropCommand(ClearFields); });
	add(clear, 6);
	divider();
	bar->level = icon(R"(<path d="M2 15 15 2l7 7L9 22zM5 12l3 3m0-6 2 2m1-5 3 3m0-6 2 2" stroke="#ddd" stroke-width="1.6" fill="none"/>)",
		_("Straighten") + " (A)", Straighten);
	auto *label = new EditorButton(bar, wxID_ANY, _("Straighten"), ButtonStyle::Flat, wxSize(-1, 20));
	label->SetToolTip(_("Drag along a line that should be horizontal or vertical."));
	label->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { SetFocus(); CropCommand(Straighten); });
	add(label, 1);
	bar->Bind(wxEVT_SIZE, [bar, label, row](wxSizeEvent& ev) {
		bool show = ev.GetSize().x >= bar->FromDIP(730);
		if (label->IsShown() != show) {
			label->Show(show);
			row->Layout();
		}
		ev.Skip();
	});
	label->Hide();
	auto menuButton = [&](char const *svg, wxString const& label, int group) {
		auto *button = icon(svg, label, 0);
		button->Bind(wxEVT_BUTTON, [this, button, group](wxCommandEvent&) {
			SetFocus();
			EditorMenu menu;
			if (group == OverlayBase) OverlayMenu(menu, crop_options_);
			else if (group == AlignBase) AlignMenu(menu);
			else ShieldMenu(menu, crop_options_);
			wxPoint pos = button->ClientToScreen(wxPoint(0, button->GetClientSize().y));
			CropCommand(GetPopupMenuSelectionFromUser(menu, ScreenToClient(pos)));
		});
	};
	menuButton(R"(<path d="M2 3h16v17H2zM2 9h16M2 14h16M7 3v17M13 3v17" fill="none" stroke="#ddd" stroke-width="1.4"/><path d="M19 12h5l-2.5 3z" fill="#ddd"/>)",
		_("Crop Overlay"), OverlayBase);
	menuButton(R"(<path d="M2 3h16v17H2zM10 1v21M0 11h20" fill="none" stroke="#ddd" stroke-width="1.4"/><path d="M19 12h5l-2.5 3z" fill="#ddd"/>)",
		_("Align Crop to Canvas"), AlignBase);
	menuButton(R"(<path d="M10 4a8 8 0 1 1 0 16 8 8 0 1 1 0-16M10 1v4m0 14v4M0 12h4m12 0h4M3 5l2 2m10 10 2 2M3 19l2-2M15 7l2-2" fill="none" stroke="#ddd" stroke-width="2"/><circle cx="10" cy="12" r="3" fill="none" stroke="#ddd" stroke-width="2"/>)",
		_("Crop Shield Opacity"), ShieldBase);
	divider();
	bar->trim = new EditorCheck(bar, wxID_ANY, _("Delete Cropped Pixels"));
	bar->trim->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) { SetFocus(); CropCommand(DeletePixels); });
	add(bar->trim);
	divider();
	icon(R"(<path d="M5 10a8 8 0 1 1 1 7M5 4v6h6" fill="none" stroke="#ddd" stroke-width="2"/>)", _("Reset Crop"), ResetCrop);
	bar->cancel = icon(R"(<circle cx="12" cy="12" r="8" fill="none" stroke="#ddd" stroke-width="2.2"/><path d="M6 6l12 12" stroke="#ddd" stroke-width="2.2"/>)",
		_("Cancel Crop") + " (Esc)", DiscardCrop);
	bar->accept = icon(R"(<path d="M4 12l6 6L21 5" stroke="#ddd" stroke-width="2.6" fill="none" stroke-linejoin="round"/>)",
		_("Apply Crop") + " (Enter)", ApplyCrop);
	bar->SetSizer(row);
	SyncCropOptions();
	return bar;
}

void PsCanvasPanel::ShowCropMenu(wxPoint pos) {
	if (!doc_ || crop_handle_ >= 0) return;
	EditorMenu menu;
	menu.Append(ApplyCrop, _("Crop") + "\tEnter")->Enable(crop_active_);
	menu.Append(DiscardCrop, _("Cancel Crop") + "\tEsc")->Enable(crop_active_);
	menu.Append(ResetCrop, _("Reset Crop"));
	menu.AppendSeparator();
	menu.Append(UndoCrop, _("Undo") + "\tCtrl+Z")->Enable(CanStepCrop(-1));
	menu.Append(RedoCrop, _("Redo") + "\tCtrl+Shift+Z")->Enable(CanStepCrop(1));
	menu.AppendSeparator();
	auto *ratios_menu = new EditorMenu;
	int id = 0;
	for (auto const& name : Presets()) {
		ratios_menu->AppendCheckItem(PresetBase + id, name)->Check(id == crop_options_.dimensions.preset);
		++id;
	}
	menu.AppendSubMenu(ratios_menu, _("Crop Preset"));
	menu.Append(SwapSides, _("Swap Width and Height") + "\tX");
	menu.AppendCheckItem(Straighten, _("Straighten") + "\tA")->Check(crop_options_.straighten);
	menu.Append(ResetAngle, _("Reset Straightening"))->Enable(crop_options_.rotation != 0);
	menu.Append(FitToPhoto, _("Fit Crop Inside Image"));
	menu.Append(FromSelection, _("Set Crop to Selection"))->Enable(doc_->selection.active);
	auto *layer = doc_->ActiveLayer();
	menu.Append(FromLayer, _("Set Crop to Layer Bounds"))->Enable(layer && !layer->is_group && !layer->IsEmpty());
	auto *alignment = new EditorMenu;
	AlignMenu(*alignment);
	menu.AppendSubMenu(alignment, _("Align Crop to Canvas"));
	menu.AppendSeparator();
	auto *overlays = new EditorMenu;
	OverlayMenu(*overlays, crop_options_);
	menu.AppendSubMenu(overlays, _("Crop Overlay"));
	auto *shield = new EditorMenu;
	ShieldMenu(*shield, crop_options_);
	menu.AppendSubMenu(shield, _("Crop Shield Opacity"));
	menu.AppendCheckItem(DeletePixels, _("Delete Cropped Pixels"))->Check(opts_->crop_delete_pixels);
	CropCommand(GetPopupMenuSelectionFromUser(menu, pos));
}

bool PsCanvasPanel::HandleCropKey(wxKeyEvent& ev) {
	if (!doc_ || !opts_ || opts_->active_tool != ToolId::Crop || xform_.active) return false;
	int key = ev.GetKeyCode();
	if (ev.ControlDown() || ev.AltDown() || ev.MetaDown()) return false;
	if (key == 'A') { CropCommand(Straighten); return true; }
	if (key == WXK_ESCAPE && crop_options_.straighten) {
		if (crop_handle_ == line_handle) {
			crop_handle_ = -1;
			if (HasCapture()) ReleaseMouse();
		}
		CropCommand(Straighten);
		return true;
	}
	if (key == 'O') { CropCommand(ev.ShiftDown() ? RotateOverlay : NextOverlay); return true; }
	if (key == 'X') { CropCommand(SwapSides); return true; }
	if (key != WXK_LEFT && key != WXK_RIGHT && key != WXK_UP && key != WXK_DOWN) return false;
	if (crop_handle_ >= 0) return true;
	if (!crop_active_) BeginCrop();
	int step = ev.ShiftDown() ? 10 : 1;
	if (key == WXK_LEFT || key == WXK_UP) step = -step;
	if (key == WXK_LEFT || key == WXK_RIGHT)
		crop_rect_.x = std::clamp(crop_rect_.x + step, 0, doc_->width - crop_rect_.w);
	else crop_rect_.y = std::clamp(crop_rect_.y + step, 0, doc_->height - crop_rect_.h);
	RecordCropStep();
	return true;
}

void PsCanvasPanel::StartCropDrag(wxMouseEvent& ev) {
	if (!doc_ || HasCapture()) return;
	if (!crop_active_) BeginCrop();
	crop_orig_rect_ = crop_rect_;
	drag_start_doc_ = ScreenToDoc(ev.GetPosition());
	if (crop_options_.straighten) {
		crop_handle_ = line_handle;
		crop_options_.line_rotation = crop_options_.rotation;
		drag_cur_doc_ = drag_start_doc_;
		CaptureMouse();
		Refresh(false);
		return;
	}
	int cursor = 0;
	crop_handle_ = HitTestRectHandles(crop_rect_, ev.GetPosition(), cursor);
	if (crop_handle_ < 0 || (crop_handle_ == 8 && SameRect(crop_rect_, CanvasRect(*doc_))))
		crop_handle_ = 9;
	if (crop_options_.rotation && view_.snap_layers) {
		// Projecting unrotated layer edges would snap to invisible boundaries.
		// Keep the visible document, grid and guide targets while straightening.
		view_.snap_layers = false;
		PrepareSnap();
		view_.snap_layers = true;
	}
	else PrepareSnap();
	CaptureMouse();
}

namespace {

// Each axis is anchored at either the opposite edge or the centre. The same
// constraints apply to edge handles, corners, and a newly drawn rectangle.
struct CropAxis {
	double anchor;
	int direction;
	bool centred;
	int limit;

	double Maximum() const {
		if (centred) return 2 * std::min(anchor, limit - anchor);
		return direction > 0 ? limit - anchor : anchor;
	}
	int Start(int size) const {
		double x = anchor;
		if (centred) x -= size * .5;
		else if (direction < 0) x -= size;
		return std::clamp(int(std::lround(x)), 0, limit - size);
	}
	int Edge(int start, int size) const { return start + (direction > 0 ? size : 0); }
};

CropAxis HandleAxis(int position, int size, int direction, bool symmetric, int limit) {
	bool centre = symmetric || !direction;
	double fixed = centre ? position + size * .5 : position + (direction < 0 ? size : 0);
	return {fixed, direction, centre, limit};
}

RectI ResizeFrame(CropAxis x, CropAxis y, double width, double height, double ratio) {
	width = std::clamp(width, 0., x.Maximum());
	height = std::clamp(height, 0., y.Maximum());
	if (ratio > 0) {
		if (!x.direction) width = height * ratio;
		else if (y.direction) width = (width * ratio + height) * ratio / (1. + ratio * ratio);
		width = std::min({width, x.Maximum(), y.Maximum() * ratio});
		height = width / ratio;
	}
	int w = std::max(1, int(std::lround(width)));
	int h = std::max(1, int(std::lround(height)));
	return {x.Start(w), y.Start(h), w, h};
}

} // namespace

void PsCanvasPanel::DragCrop(wxMouseEvent& ev) {
	if (!doc_) return;
	if (crop_handle_ < 0) {
		if (space_down_ || guide_cursor_ || panning_ || view_drag_ != ViewDrag::None) return;
		if (crop_options_.straighten) { SetCursor(wxCursor(wxCURSOR_CROSS)); return; }
		int cursor = 0;
		int hit = crop_active_ ? HitTestRectHandles(crop_rect_, ev.GetPosition(), cursor) : -1;
		static constexpr wxStockCursor sizes[] = {wxCURSOR_SIZENWSE, wxCURSOR_SIZENS, wxCURSOR_SIZENESW, wxCURSOR_SIZEWE};
		if (hit >= 0 && hit < 8) SetCursor(wxCursor(sizes[hit % 4]));
		else if (hit == 8 && !SameRect(crop_rect_, CanvasRect(*doc_))) SetCursor(wxCursor(wxCURSOR_SIZING));
		else SetCursor(wxCursor(wxCURSOR_CROSS));
		return;
	}
	if (!ev.LeftIsDown() && !ev.LeftUp()) return;
	auto position = ScreenToDoc(ev.GetPosition());
	double dx = position.x - drag_start_doc_.x;
	double dy = position.y - drag_start_doc_.y;
	if (crop_handle_ == line_handle) {
		auto& state = crop_options_;
		drag_cur_doc_ = position;
		bool valid = std::hypot(dx, dy) * zoom_ >= FromDIP(5);
		// Both drawing directions select the same nearest horizontal or vertical.
		double offset = 0;
		if (valid) offset = std::abs(dx) >= std::abs(dy) ? std::atan(dy / dx) : -std::atan(dx / dy);
		state.line_rotation = std::clamp(state.rotation - offset, -std::numbers::pi / 4, std::numbers::pi / 4);
		if (std::abs(state.line_rotation) < 1e-7) state.line_rotation = 0;
		if (ev.LeftUp()) {
			crop_handle_ = -1;
			if (valid) {
				if (state.line_rotation != state.rotation) {
					state.rotation = state.line_rotation;
					crop_rect_ = InscribedFrame(*doc_, crop_orig_rect_, state.rotation, state.dimensions.Ratio());
				}
				state.straighten = false;
				RecordCropStep();
			}
		}
		Refresh(false);
		return;
	}
	RectI original = crop_orig_rect_;
	RectI next = original;
	bool fresh = crop_handle_ == 9;
	bool moving = crop_handle_ == 8;
	bool symmetric = ev.AltDown();
	ClearSmartGuides();
	auto snap = [&](int value, int size, std::vector<int> const& targets, std::optional<int>& guide) {
		if (!view_.snap || ev.ControlDown()) return 0;
		int best = int(std::floor(FromDIP(5) / zoom_)) + 1;
		int offset = 0;
		for (int edge : {value, value + size / 2, value + size}) {
			auto compare = [&](int target) {
				int distance = std::abs(target - edge);
				if (distance >= best) return;
				best = distance;
				offset = target - edge;
				if (view_.smart && view_.extras) guide = target;
			};
			for (int target : targets) compare(target);
			if (view_.snap_grid && show_grid_ && view_.extras)
				compare(int(std::lround(double(edge) / GridStep())) * GridStep());
			if (!size || !best) break;
		}
		return offset;
	};
	if (moving) {
		next.x += int(std::lround(dx));
		next.y += int(std::lround(dy));
		if (next.x != original.x) next.x += snap(next.x, next.w, snap_x_, smart_x_);
		if (next.y != original.y) next.y += snap(next.y, next.h, snap_y_, smart_y_);
		next.x = std::clamp(next.x, 0, doc_->width - next.w);
		next.y = std::clamp(next.y, 0, doc_->height - next.h);
	}
	else if (std::max(std::abs(dx), std::abs(dy)) * zoom_ >= FromDIP(fresh ? 3 : 1)) {
		static constexpr int axis_x[] = {-1, 0, 1, 1, 1, 0, -1, -1};
		static constexpr int axis_y[] = {-1, -1, -1, 0, 1, 1, 1, 0};
		int sx = fresh ? (dx < 0 ? -1 : 1) : axis_x[crop_handle_];
		int sy = fresh ? (dy < 0 ? -1 : 1) : axis_y[crop_handle_];
		if (fresh) {
			original.x = std::clamp(int(std::lround(drag_start_doc_.x)), 0, doc_->width);
			original.y = std::clamp(int(std::lround(drag_start_doc_.y)), 0, doc_->height);
			original.w = original.h = 0;
			dx = position.x - original.x;
			dy = position.y - original.y;
		}
		auto x = HandleAxis(original.x, original.w, sx, symmetric, doc_->width);
		auto y = HandleAxis(original.y, original.h, sy, symmetric, doc_->height);
		double scale = symmetric ? 2 : 1;
		double w = original.w + sx * dx * scale, h = original.h + sy * dy * scale;
		double ratio = crop_options_.dimensions.Ratio();
		if (!ratio && ev.ShiftDown()) ratio = fresh ? 1. : double(original.w) / original.h;
		next = ResizeFrame(x, y, w, h, ratio);
		int adjust_x = sx ? snap(x.Edge(next.x, next.w), 0, snap_x_, smart_x_) : 0;
		int adjust_y = sy ? snap(y.Edge(next.y, next.h), 0, snap_y_, smart_y_) : 0;
		if (adjust_x || adjust_y) {
			w = next.w + adjust_x * sx * scale;
			h = next.h + adjust_y * sy * scale;
			if (ratio) {
				if (adjust_x && (!adjust_y || std::abs(adjust_x) <= std::abs(adjust_y))) h = w / ratio;
				else w = h * ratio;
			}
			if (w >= 1 && h >= 1) next = ResizeFrame(x, y, w, h, ratio);
		}
	}
	auto aligned = [](std::optional<int>& guide, int pos, int size) {
		if (guide && *guide != pos && *guide != pos + size / 2 && *guide != pos + size) guide.reset();
	};
	aligned(smart_x_, next.x, next.w);
	aligned(smart_y_, next.y, next.h);
	crop_rect_ = next;
	if (ev.LeftUp()) {
		crop_handle_ = -1;
		ClearSmartGuides();
		RecordCropStep();
	}
	Refresh(false);
}

namespace {

void DrawRotatedImage(wxGraphicsContext& gc, CropOptions& state, wxImage const& image,
	RectI frame, double angle, wxRect target) {
	if (target.IsEmpty() || frame.Empty() || !image.IsOk()) return;
	if (state.preview.IsNull()) {
		// The composite already contains the current channels and checkerboard.
		// Keep a single graphics bitmap across line motions and crop edits.
		double scale = std::min(1., 3072. / std::max(image.GetWidth(), image.GetHeight()));
		if (scale < 1) {
			auto reduced = image.Scale(std::max(1, int(std::lround(image.GetWidth() * scale))),
				std::max(1, int(std::lround(image.GetHeight() * scale))), wxIMAGE_QUALITY_BILINEAR);
			if (reduced.IsOk()) state.preview = gc.CreateBitmapFromImage(reduced);
		}
		else state.preview = gc.CreateBitmapFromImage(image);
	}
	if (state.preview.IsNull()) return;
	gc.PushState();
	gc.Clip(target.x, target.y, target.width, target.height);
	gc.SetPen(*wxTRANSPARENT_PEN);
	gc.SetBrush(wxBrush(kPasteboardBg));
	gc.DrawRectangle(target.x, target.y, target.width, target.height);
	gc.SetInterpolationQuality(wxINTERPOLATION_GOOD);
	gc.Translate(target.x, target.y);
	gc.Scale(double(target.width) / frame.w, double(target.height) / frame.h);
	double cx = image.GetWidth() * .5, cy = image.GetHeight() * .5;
	gc.Translate(cx - frame.x, cy - frame.y);
	gc.Rotate(angle);
	gc.DrawBitmap(state.preview, -cx, -cy, image.GetWidth(), image.GetHeight());
	gc.PopState();
}

void DrawStraightenLine(wxDC& dc, wxPoint start, wxPoint end, int radius) {
	auto axis = start;
	if (std::abs(end.x - start.x) >= std::abs(end.y - start.y)) axis.x = end.x;
	else axis.y = end.y;
	dc.SetPen(wxPen(wxColour(210, 210, 210), 1, wxPENSTYLE_SHORT_DASH));
	dc.DrawLine(start, axis);
	dc.DrawLine(axis, end);
	for (auto thickness : {3, 1}) {
		dc.SetPen(wxPen(thickness == 3 ? *wxBLACK : *wxWHITE, thickness));
		dc.DrawLine(start, end);
		for (auto p : {start, end}) {
			dc.DrawLine(p.x - radius, p.y, p.x + radius, p.y);
			dc.DrawLine(p.x, p.y - radius, p.x, p.y + radius);
		}
	}
}

void DrawComposition(wxGraphicsContext& gc, wxRect rect, CropOptions const& options) {
	double w = rect.width - 1, h = rect.height - 1;
	if (w <= 4 || h <= 4) return;
	gc.PushState();
	gc.Translate(rect.x + .5, rect.y + .5);
	wxGraphicsPath path = gc.CreatePath();
	auto line = [&](double x0, double y0, double x1, double y1) {
		path.MoveToPoint(x0, y0);
		path.AddLineToPoint(x1, y1);
	};
	auto grid = [&](double fraction) {
		line(w * fraction, 0, w * fraction, h);
		line(0, h * fraction, w, h * fraction);
	};
	switch (options.overlay) {
	case Overlay::Thirds: grid(1. / 3); grid(2. / 3); break;
	case Overlay::Grid:
		for (int i = 1; i < 8; ++i) grid(i / 8.);
		break;
	case Overlay::Diagonal: {
		double d = std::min(w, h);
		line(0, 0, d, d);
		line(0, h, d, h - d);
		line(w, 0, w - d, d);
		line(w, h, w - d, h - d);
		break;
	}
	case Overlay::Triangle: {
		if (options.orientation % 2) { gc.Translate(w, 0); gc.Scale(-1, 1); }
		line(0, 0, w, h);
		double t = w * w / (w * w + h * h);
		line(w, 0, t * w, t * h);
		line(0, h, (1 - t) * w, (1 - t) * h);
		break;
	}
	case Overlay::Golden: grid(.38196601125); grid(.61803398875); break;
	case Overlay::Spiral: {
		// Follow successive subdivisions of a golden rectangle with quarter arcs.
		if (options.orientation == 1 || options.orientation == 2) { gc.Translate(w, 0); gc.Scale(-1, 1); }
		if (options.orientation >= 2) { gc.Translate(0, h); gc.Scale(1, -1); }
		constexpr double phi = 1.61803398875, k = .552284749831;
		double x = 0, y = h, dx = w / phi, dy = -h;
		path.MoveToPoint(x, y);
		for (int i = 0; i < 12; ++i) {
			if (i % 2 == 0) path.AddCurveToPoint(x, y + dy * k, x + dx * (1 - k), y + dy, x + dx, y + dy);
			else path.AddCurveToPoint(x + dx * k, y, x + dx, y + dy * (1 - k), x + dx, y + dy);
			x += dx;
			y += dy;
			dx /= (i % 2 ? -phi : phi);
			dy /= (i % 2 ? phi : -phi);
		}
		break;
	}
	case Overlay::Count: break;
	}
	gc.SetPen(wxPen(wxColour(0, 0, 0, 95), 2));
	gc.StrokePath(path);
	gc.SetPen(wxPen(wxColour(255, 255, 255, 205), 1));
	gc.StrokePath(path);
	gc.PopState();
}

} // namespace

void PsCanvasPanel::PaintCropOverlay(wxDC& dc) {
	if (!doc_ || !crop_active_) return;
	auto tl = DocToScreen({float(crop_rect_.x), float(crop_rect_.y)});
	auto br = DocToScreen({float(crop_rect_.Right()), float(crop_rect_.Bottom())});
	wxRect rect(tl, br);
	auto viewport = ViewportRect();
	auto& state = crop_options_;
	bool measuring = crop_handle_ == line_handle;
	if (auto gc = std::unique_ptr<wxGraphicsContext>(wxGraphicsContext::CreateFromUnknownDC(dc))) {
		gc->Clip(viewport.x, viewport.y, viewport.width, viewport.height);
		if (state.rotation) {
			auto origin = DocToScreen({0, 0});
			auto limit = DocToScreen({float(doc_->width), float(doc_->height)});
			wxRect target(origin, wxSize(std::max(1, limit.x - origin.x), std::max(1, limit.y - origin.y)));
			DrawRotatedImage(*gc, state, display_img_, CanvasRect(*doc_), state.rotation, target);
		}
		if (state.shield && !state.straighten) {
			gc->SetBrush(wxBrush(wxColour(0, 0, 0, state.shield * 255 / 100)));
			gc->SetPen(*wxTRANSPARENT_PEN);
			auto area = wxRect(rect).Intersect(viewport);
			if (area.IsEmpty()) gc->DrawRectangle(viewport.x, viewport.y, viewport.width, viewport.height);
			else {
				gc->DrawRectangle(viewport.x, viewport.y, viewport.width, area.y - viewport.y);
				gc->DrawRectangle(viewport.x, area.GetBottom() + 1, viewport.width, viewport.GetBottom() - area.GetBottom());
				gc->DrawRectangle(viewport.x, area.y, area.x - viewport.x, area.height);
				gc->DrawRectangle(area.GetRight() + 1, area.y, viewport.GetRight() - area.GetRight(), area.height);
			}
		}
		if (measuring && viewport.width >= FromDIP(160) && viewport.height >= FromDIP(120)) {
			// Keep the source steady beneath the pointer. Show the levelled result
			// separately so both end points can still be placed precisely.
			auto frame = InscribedFrame(*doc_, crop_orig_rect_, state.line_rotation, state.dimensions.Ratio());
			double scale = std::min(double(std::min(FromDIP(280), viewport.width / 3)) / frame.w,
				double(std::min(FromDIP(180), viewport.height / 3)) / frame.h);
			int w = std::max(1, int(std::lround(frame.w * scale)));
			int h = std::max(1, int(std::lround(frame.h * scale)));
			int pad = FromDIP(10);
			bool left = mouse_screen_.x > viewport.x + viewport.width / 2;
			int x = left ? viewport.x + pad : viewport.GetRight() - pad - w;
			wxRect thumbnail(x, viewport.y + pad, w, h);
			DrawRotatedImage(*gc, state, display_img_, frame, state.line_rotation, thumbnail);
			gc->SetPen(wxPen(kTextPrimary));
			gc->SetBrush(*wxTRANSPARENT_BRUSH);
			gc->DrawRectangle(x, thumbnail.y, w, h);
			gc->StrokeLine(x, thumbnail.y + .5 * h, x + w, thumbnail.y + .5 * h);
			gc->StrokeLine(x + .5 * w, thumbnail.y, x + .5 * w, thumbnail.y + h);
		}
		else if (!state.straighten && (state.visibility == Visibility::Always ||
			(state.visibility == Visibility::Dragging && crop_handle_ >= 0)))
			DrawComposition(*gc, rect, state);
	}
	int w = br.x - tl.x, h = br.y - tl.y;
	int cx = tl.x + (w + 1) / 2, cy = tl.y + (h + 1) / 2;
	int arm = std::max(1, std::min({FromDIP(14), w / 4, h / 4}));
	dc.SetBrush(*wxTRANSPARENT_BRUSH);
	if (state.straighten && !measuring) return;
	if (measuring) DrawStraightenLine(dc, DocToScreen(drag_start_doc_), DocToScreen(drag_cur_doc_), FromDIP(7));
	else for (int pass : {0, 1}) {
		auto color = pass ? *wxWHITE : *wxBLACK;
		dc.SetPen(wxPen(color, pass ? 1 : 2));
		dc.DrawRectangle(rect);
		wxPen bracket(color, FromDIP(3) + (pass ? 0 : 2));
		bracket.SetCap(wxCAP_BUTT);
		dc.SetPen(bracket);
		for (int x : {tl.x, br.x}) {
			for (int y : {tl.y, br.y}) {
				dc.DrawLine(x, y, x + (x == tl.x ? arm : -arm), y);
				dc.DrawLine(x, y, x, y + (y == tl.y ? arm : -arm));
			}
			dc.DrawLine(x, cy - arm / 2, x, cy + arm / 2);
		}
		for (int y : {tl.y, br.y}) dc.DrawLine(cx - arm / 2, y, cx + arm / 2, y);
	}
	if (crop_handle_ < 0) return;
	auto text = measuring
		? wxString::Format(wxString::FromUTF8("%+.2f°"), state.line_rotation * 180 / std::numbers::pi)
		: wxString::Format(wxString::FromUTF8("%d × %d px"), crop_rect_.w, crop_rect_.h);
	dc.SetFont(EditorFont(this, 11));
	auto extent = dc.GetTextExtent(text);
	int margin = FromDIP(6);
	int x = std::max(viewport.x, std::min(mouse_screen_.x + margin * 3, viewport.GetRight() - extent.x - 2 * margin));
	int y = std::max(viewport.y, std::min(mouse_screen_.y + margin * 3, viewport.GetBottom() - extent.y - margin));
	dc.SetPen(*wxTRANSPARENT_PEN);
	dc.SetBrush(wxBrush(kInputBg));
	dc.DrawRoundedRectangle(x, y, extent.x + 2 * margin, extent.y + margin, FromDIP(3));
	dc.SetTextForeground(kTextPrimary);
	dc.DrawText(text, x + margin, y + margin / 2);
}

} // namespace image_editor::ui
