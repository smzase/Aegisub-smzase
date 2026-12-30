#pragma once

#include <wx/window.h>

namespace dpi {
#ifdef __WXMSW__
	inline bool enabled = false;
#else
	inline constexpr bool enabled = false;
#endif

	template<typename F>
	void OnChange(wxWindow *window, F update) {
#if defined(__WXMSW__) && wxCHECK_VERSION(3, 1, 3)
		if (enabled) {
			window->Bind(wxEVT_DPI_CHANGED, [update](wxDPIChangedEvent& event) {
				update();
				event.Skip();
			});
		}
#endif
	}

	template<typename T>
	T FromDIP(const wxWindow *window, T value) {
#if defined(__WXMSW__) && wxCHECK_VERSION(3, 1, 0)
		return enabled ? window->FromDIP(value) : value;
#else
		return value;
#endif
	}

	inline double IconScale(const wxWindow *window, double scale = 1.0) {
#if defined(__WXMSW__) && wxCHECK_VERSION(3, 1, 4)
		return enabled ? window->GetDPIScaleFactor() : scale;
#elif defined(__WXMSW__)
		return FromDIP(window, 96) / 96.0;
#else
		return scale;
#endif
	}

	inline int ToDIP(const wxWindow *window, int value) {
#if defined(__WXMSW__) && wxCHECK_VERSION(3, 1, 0)
		return enabled ? window->ToDIP(value) : value;
#else
		return value;
#endif
	}
}
