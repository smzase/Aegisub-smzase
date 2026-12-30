#pragma once

#include <wx/window.h>

namespace dpi {
#ifdef __WXMSW__
	inline bool enabled = false;
#else
	inline constexpr bool enabled = false;
#endif

	template<typename T>
	T FromDIP(const wxWindow *window, T value) {
#ifdef __WXMSW__
		if (!enabled) return value;
#endif
		return window->FromDIP(value);
	}

	inline int ToDIP(const wxWindow *window, int value) {
#ifdef __WXMSW__
		if (!enabled) return value;
#endif
		return window->ToDIP(value);
	}
}
