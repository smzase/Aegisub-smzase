#include "image_position_picker.h"

#include <algorithm>
#include <utility>
#include <wx/dcbuffer.h>

ImagePositionPicker::ImagePositionPicker(wxWindow *parent, wxImage const& image, Update update)
: wxPanel(parent)
, image(image)
, update(std::move(update))
{
	SetBackgroundStyle(wxBG_STYLE_PAINT);
	Bind(wxEVT_PAINT, &ImagePositionPicker::OnPaint, this);
	Bind(wxEVT_SIZE, [this](wxSizeEvent& event) {
		Refresh(false);
		event.Skip();
	});
	Bind(wxEVT_LEFT_DOWN, &ImagePositionPicker::OnMouseEvent, this);
	Bind(wxEVT_LEFT_DCLICK, &ImagePositionPicker::OnMouseEvent, this);
	Bind(wxEVT_MOTION, &ImagePositionPicker::OnMouseEvent, this);
}

void ImagePositionPicker::OnPaint(wxPaintEvent&) {
	wxAutoBufferedPaintDC dc(this);
	dc.SetBackground(wxBrush(GetBackgroundColour()));
	dc.Clear();
	auto size = GetClientSize();
	if (size.x <= 0 || size.y <= 0) return;
	double scale = std::min(double(size.x) / image.GetWidth(), double(size.y) / image.GetHeight());
	int width = std::max(1, int(image.GetWidth() * scale));
	int height = std::max(1, int(image.GetHeight() * scale));
	if (!resized.IsOk() || resized.GetWidth() != width || resized.GetHeight() != height)
		resized = wxBitmap(image.Scale(width, height));
	dc.DrawBitmap(resized, 0, 0, false);
}

void ImagePositionPicker::OnMouseEvent(wxMouseEvent& event) {
	if (!resized.IsOk() || (!event.LeftIsDown() && !event.LeftDClick())) return;
	auto pos = event.GetPosition();
	if (pos.x < 0 || pos.y < 0 || pos.x >= resized.GetWidth() || pos.y >= resized.GetHeight()) return;
	update(pos.x * image.GetWidth() / resized.GetWidth(), pos.y * image.GetHeight() / resized.GetHeight(), event.LeftDClick());
}
