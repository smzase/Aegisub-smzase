#pragma once

#include <functional>
#include <wx/bitmap.h>
#include <wx/image.h>
#include <wx/panel.h>

class ImagePositionPicker final : public wxPanel {
	using Update = std::function<void(int, int, bool)>;
	wxImage image;
	wxBitmap resized;
	Update update;

	void OnPaint(wxPaintEvent& event);
	void OnMouseEvent(wxMouseEvent& event);

public:
	ImagePositionPicker(wxWindow *parent, wxImage const& image, Update update);
};
