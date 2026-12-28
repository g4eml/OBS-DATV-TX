/*
 * Libraries of the radios, loaded at run time, so that the plugin also starts on
 * a computer that does not have them.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include <cstring>
#include <string>

/* Null if it is not there. A name with a folder also finds its neighbours there */
void *open_lib(const std::string &name);
void close_lib(void *h);
void *find_symbol(void *h, const char *name);
/* The file that was loaded, for the log */
std::string lib_path(void *h, const char *symbol);

/* Looks functions up and remembers whether one was missing */
struct Symbols {
	void *lib;
	bool ok = true;
	template<class F> void get(F &fn, const char *name)
	{
		void *p = find_symbol(lib, name);
		if (!p)
			ok = false;
		memcpy(&fn, &p, sizeof(p));
	}
};
