// Copyright (c) 2019, Charlie Jiang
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


#include "ass_dialogue.h"
#include "ass_file.h"
#include "async_video_provider.h"
#include "colour_button.h"
#include "dialog_manager.h"
#include "dialog_progress.h"
#include "dialogs.h"
#include "dpi.h"
#include "format.h"
#include "image_position_picker.h"
#include "include/aegisub/context.h"
#include "libresrc/libresrc.h"
#include "options.h"
#include "project.h"
#include "selection_controller.h"
#include "video_controller.h"
#include "video_frame.h"

#include <array>
#include <cmath>
#include <exception>
#include <optional>
#include <wx/iconbndl.h>
#include <wx/msgdlg.h>
#include <wx/sizer.h>
#include <wx/stattext.h>
#include <wx/textctrl.h>

namespace {
using Lab = std::array<double, 3>;
using Bounds = std::array<int, 4>;

Lab rgb2lab(agi::Color color) {
	auto convert = [](double value) {
		return value > 0.008856 ? std::cbrt(value) : 7.787 * value + 16.0 / 116.0;
	};
	double x = (0.412453 * color.r + 0.357580 * color.g + 0.180423 * color.b) / (255.0 * 0.950456);
	double y = (0.212671 * color.r + 0.715160 * color.g + 0.072169 * color.b) / 255.0;
	double z = (0.019334 * color.r + 0.119193 * color.g + 0.950227 * color.b) / (255.0 * 1.088854);
	double fy = convert(y);
	return {y > 0.008856 ? 116.0 * fy - 16.0 : 903.3 * y, 500.0 * (convert(x) - fy), 200.0 * (fy - convert(z))};
}

struct KeyPoint {
	int x, y;
	agi::Color color;
	int tolerance;
	Lab target = rgb2lab(color);

	bool Matches(VideoFrame const& frame, int px, int py) const {
		int row = frame.flipped ? frame.height - 1 - py : py;
		auto pixel = frame.data.data() + size_t(row) * frame.pitch + px * 4;
		if (pixel[2] == color.r && pixel[1] == color.g && pixel[0] == color.b) return true;
		auto lab = rgb2lab({pixel[2], pixel[1], pixel[0]});
		double dl = lab[0] - target[0], da = lab[1] - target[1], db = lab[2] - target[2];
		return dl * dl + da * da + db * db <= tolerance * tolerance;
	}

	std::optional<Bounds> GetBounds(VideoFrame const& frame) const {
		if (x >= frame.width || y >= frame.height || !Matches(frame, x, y)) return {};
		int left = x, right = x, top = y, bottom = y;
		while (left > 0 && Matches(frame, left - 1, y)) --left;
		while (right + 1 < frame.width && Matches(frame, right + 1, y)) ++right;
		while (top > 0 && Matches(frame, x, top - 1)) --top;
		while (bottom + 1 < frame.height && Matches(frame, x, bottom + 1)) ++bottom;
		return Bounds{left, right, top, bottom};
	}
};

class DialogAlignToVideo final : public wxDialog {
	agi::Context *context;
	agi::signal::Connection video_changed;
	int current_frame;
	wxImage preview;
	ColourButton *selected_color;
	wxTextCtrl *selected_x;
	wxTextCtrl *selected_y;
	wxTextCtrl *selected_tolerance;

	void UpdateColor();
	void Process();

public:
	explicit DialogAlignToVideo(agi::Context *context);
	~DialogAlignToVideo();
};

DialogAlignToVideo::DialogAlignToVideo(agi::Context *c)
: wxDialog(c->parent, -1, _("Align subtitle to video by key point"), wxDefaultPosition, wxDefaultSize,
           wxDEFAULT_DIALOG_STYLE | wxMAXIMIZE_BOX | wxRESIZE_BORDER)
, context(c)
, video_changed(c->project->AddVideoProviderListener([this] { Close(); }))
, current_frame(c->videoController->GetFrameN())
, preview(GetImage(*c->videoController->GetFrame(current_frame, true)))
{
	SetIcons(GETICONS(button_align));
	selected_x = new wxTextCtrl(this, -1, "0");
	selected_x->SetToolTip(_("The x coord of the key point"));
	selected_y = new wxTextCtrl(this, -1, "0");
	selected_y->SetToolTip(_("The y coord of the key point"));
	selected_color = new ColourButton(this, dpi::FromDIP(this, wxSize(55, 16)), true);
	selected_color->SetToolTip(_("The key color to be followed"));
	auto tolerance = OPT_GET("Tool/Align to Video/Tolerance")->GetInt();
	selected_tolerance = new wxTextCtrl(this, -1, fmt_wx("%i", tolerance));
	selected_tolerance->SetToolTip(_("Max tolerance of the color"));

	selected_x->Bind(wxEVT_TEXT, [this](wxCommandEvent&) { UpdateColor(); });
	selected_y->Bind(wxEVT_TEXT, [this](wxCommandEvent&) { UpdateColor(); });
	UpdateColor();
	auto picker = new ImagePositionPicker(this, preview, [this](int x, int y, bool submit) {
		selected_x->ChangeValue(fmt_wx("%i", x));
		selected_y->ChangeValue(fmt_wx("%i", y));
		UpdateColor();
		if (submit) Process();
	});

	auto controls = new wxFlexGridSizer(2, 5, 5);
	auto add_control = [&](wxString const& label, wxWindow *control) {
		controls->Add(new wxStaticText(this, -1, label), wxSizerFlags().CenterVertical());
		controls->Add(control, wxSizerFlags().Expand());
	};
	add_control(_("X"), selected_x);
	add_control(_("Y"), selected_y);
	add_control(_("Color"), selected_color);
	add_control(_("Tolerance"), selected_tolerance);

	auto content = new wxBoxSizer(wxHORIZONTAL);
	content->Add(picker, wxSizerFlags(1).Expand().Border(wxRIGHT));
	content->Add(controls);
	auto sizer = new wxBoxSizer(wxVERTICAL);
	sizer->Add(content, wxSizerFlags(1).Border(wxALL & ~wxBOTTOM).Expand());
	sizer->Add(CreateButtonSizer(wxOK | wxCANCEL), wxSizerFlags().Right().Border());
	SetSizerAndFit(sizer);
	SetSize(dpi::FromDIP(this, wxSize(1024, 700)));
	CenterOnParent();

	Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { Process(); }, wxID_OK);
	if (OPT_GET("Tool/Align to Video/Maximized")->GetBool()) Maximize();
}

DialogAlignToVideo::~DialogAlignToVideo() {
	long tolerance = 0;
	if (selected_tolerance->GetValue().ToLong(&tolerance) && tolerance >= 0 && tolerance <= 255)
		OPT_SET("Tool/Align to Video/Tolerance")->SetInt(tolerance);
}

void DialogAlignToVideo::UpdateColor() {
	long x = 0, y = 0;
	if (!selected_x->GetValue().ToLong(&x) || !selected_y->GetValue().ToLong(&y)) return;
	if (x < 0 || y < 0 || x >= preview.GetWidth() || y >= preview.GetHeight()) return;
	selected_color->SetColor({preview.GetRed(x, y), preview.GetGreen(x, y), preview.GetBlue(x, y)});
}

void DialogAlignToVideo::Process() {
	auto provider = context->project->VideoProvider();
	if (!provider || !context->selectionController->GetActiveLine()) return;
	long x = 0, y = 0, tolerance = 0;
	if (!selected_x->GetValue().ToLong(&x) || !selected_y->GetValue().ToLong(&y) || !selected_tolerance->GetValue().ToLong(&tolerance)) {
		wxMessageBox(_("Bad x or y position or tolerance value!"), GetTitle(), wxOK, this);
		return;
	}
	if (x < 0 || y < 0 || x >= preview.GetWidth() || y >= preview.GetHeight()) {
		wxMessageBox(fmt_tl("Bad x or y position! Require: 0 <= x < %i, 0 <= y < %i", preview.GetWidth(), preview.GetHeight()), GetTitle(), wxOK, this);
		return;
	}
	if (tolerance < 0 || tolerance > 255) {
		wxMessageBox(_("Bad tolerance value! Require: 0 <= torlerance <= 255"), GetTitle(), wxOK, this);
		return;
	}

	KeyPoint point{int(x), int(y), selected_color->GetColor(), int(tolerance)};
	auto reference = point.GetBounds(*provider->GetFrame(current_frame, 0, true));
	if (!reference) {
		wxMessageBox(_("Selected position and color are not within tolerance!"), GetTitle(), wxOK, this);
		return;
	}

	int first = current_frame, last = current_frame;
	int count = provider->GetFrameCount();
	std::exception_ptr error;
	DialogProgress progress(this, GetTitle());
	try {
		progress.Run([&](agi::ProgressSink *sink) {
			sink->SetIndeterminate();
			auto matches = [&](int index) {
				auto bounds = point.GetBounds(*provider->GetFrame(index, 0, true));
				if (!bounds) return false;
				for (size_t i = 0; i < bounds->size(); ++i) {
					if (std::abs((*bounds)[i] - (*reference)[i]) > 5) return false;
				}
				return true;
			};
			try {
				while (first > 0 && !sink->IsCancelled() && matches(first - 1)) --first;
				while (last + 1 < count && !sink->IsCancelled() && matches(last + 1)) ++last;
			}
			catch (...) {
				error = std::current_exception();
			}
		});
	}
	catch (agi::UserCancelException const&) {
		return;
	}
	if (error) std::rethrow_exception(error);
	auto line = context->selectionController->GetActiveLine();
	if (!line || context->project->VideoProvider() != provider) return;
	line->Start = context->videoController->TimeAtFrame(first, agi::vfr::START);
	line->End = context->videoController->TimeAtFrame(last, agi::vfr::END);
	context->ass->Commit(_("Align to video by key point"), AssFile::COMMIT_DIAG_TIME, -1, line);
	Close();
}
}

void ShowAlignToVideoDialog(agi::Context *c) {
	c->dialog->Show<DialogAlignToVideo>(c);
}
