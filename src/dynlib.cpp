/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "dynlib.h"
#include <vector>
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

void *open_lib(const std::string &name)
{
#ifdef _WIN32
	int n = MultiByteToWideChar(CP_UTF8, 0, name.c_str(), -1, nullptr, 0);
	std::vector<wchar_t> w(n);
	MultiByteToWideChar(CP_UTF8, 0, name.c_str(), -1, w.data(), n);
	bool path = false;
	for (auto &c : w) {
		if (c == L'/')
			c = L'\\';
		path |= c == L'\\';
	}
	return (void *)LoadLibraryExW(w.data(), nullptr, path ? LOAD_WITH_ALTERED_SEARCH_PATH : 0);
#else
	return dlopen(name.c_str(), RTLD_NOW | RTLD_LOCAL);
#endif
}

void close_lib(void *h)
{
#ifdef _WIN32
	FreeLibrary((HMODULE)h);
#else
	dlclose(h);
#endif
}

void *find_symbol(void *h, const char *name)
{
#ifdef _WIN32
	return (void *)GetProcAddress((HMODULE)h, name);
#else
	return dlsym(h, name);
#endif
}

std::string lib_path(void *h, const char *symbol)
{
#ifdef _WIN32
	(void)symbol;
	wchar_t w[1024];
	DWORD n = GetModuleFileNameW((HMODULE)h, w, 1024);
	char b[3072];
	int m = n ? WideCharToMultiByte(CP_UTF8, 0, w, (int)n, b, sizeof(b), nullptr, nullptr) : 0;
	return std::string(b, (size_t)m);
#else
	Dl_info i;
	void *p = find_symbol(h, symbol);
	return p && dladdr(p, &i) && i.dli_fname ? i.dli_fname : "";
#endif
}
