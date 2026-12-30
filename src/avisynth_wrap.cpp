// Copyright (c) 2005, Rodrigo Braz Monteiro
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

/// @file avisynth_wrap.cpp
/// @brief Wrapper-layer for Avisynth
/// @ingroup video_input audio_input
///

#ifdef WITH_AVISYNTH
#include "avisynth_wrap.h"

#include "avisynth.h"
#include "options.h"

#include <mutex>

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

const AVS_Linkage *AVS_linkage = nullptr;

// Allocate storage for and initialise static members
namespace {
	int avs_refcount = 0;
#ifdef _WIN32
	HINSTANCE hLib = nullptr;
#else
	void *hLib = nullptr;
#endif
	IScriptEnvironment *env = nullptr;
	std::mutex AviSynthMutex;

	void UnloadAviSynth() {
		if (env) env->DeleteScriptEnvironment();
		env = nullptr;
		AVS_linkage = nullptr;
#ifdef _WIN32
		if (hLib) FreeLibrary(hLib);
#else
		if (hLib) dlclose(hLib);
#endif
		hLib = nullptr;
	}
}

typedef IScriptEnvironment* __stdcall FUNC(int);

AviSynthWrapper::AviSynthWrapper() {
	if (avs_refcount) {
		++avs_refcount;
		return;
	}

	try {
#ifdef _WIN32
		hLib = LoadLibraryExW(L"avisynth.dll", nullptr,
			LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);

		if (!hLib)
			throw AvisynthError("Could not load avisynth.dll from the application or Windows system directory");

		FUNC *CreateScriptEnv = (FUNC*)GetProcAddress(hLib, "CreateScriptEnvironment");
#else
		hLib = dlopen("libavisynth.so", RTLD_LAZY | RTLD_LOCAL);
		if (!hLib)
			throw AvisynthError("Could not load libavisynth.so");
		FUNC *CreateScriptEnv = (FUNC*)dlsym(hLib, "CreateScriptEnvironment");
#endif
		if (!CreateScriptEnv)
			throw AvisynthError("Could not find CreateScriptEnvironment in AviSynth");

		env = CreateScriptEnv(AVISYNTH_INTERFACE_VERSION);

		if (!env)
			throw AvisynthError("Failed to create a new avisynth script environment. Avisynth is too old?");
		AVS_linkage = env->GetAVSLinkage();

		// Set memory limit
		const int memoryMax = static_cast<int>(OPT_GET("Provider/Avisynth/Memory Max")->GetInt());
		if (memoryMax)
			env->SetMemoryMax(memoryMax);

		avs_refcount = 1;
	}
	catch (...) {
		UnloadAviSynth();
		throw;
	}
}

AviSynthWrapper::~AviSynthWrapper() {
	if (!--avs_refcount)
		UnloadAviSynth();
}

std::mutex& AviSynthWrapper::GetMutex() const {
	return AviSynthMutex;
}

IScriptEnvironment *AviSynthWrapper::GetEnv() const {
	return env;
}

#endif
