/*
 * The settings window is OBS's own, and OBS can only rebuild it as a whole. This
 * finds the label in it and sets its text. As in controls_button.cpp, Qt is not
 * linked: the functions are looked up by name, and without them nothing happens.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "status_label.h"
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif
#include "output.h"
#include <obs-frontend-api.h>

/* Memory layouts of Qt 6, all from its public headers */
struct RawString {
	std::atomic<int> *d; /* QArrayData, starts with the reference count; null: borrowed text */
	const char16_t *ptr;
	ptrdiff_t size;
};
struct RawObjectData { /* QObjectData */
	void *vtable, *self, *parent;
	void *children_d, **children;
	ptrdiff_t count;
};
struct RawObject { /* QObject */
	void *vtable;
	RawObjectData *d;
};

static struct {
	void *(*find_child)(const void *parent, const RawString &name, const void *meta, int options);
	const void *(*cast)(const void *meta, const void *object);
	void (*construct)(RawString *self, const char16_t *text, ptrdiff_t size);
	void (*deallocate)(void *d, ptrdiff_t object_size, ptrdiff_t alignment);
	void (*set_text)(void *label, const RawString &);
#ifdef _WIN32 /* member functions take the object first, then the place for the result */
	RawString *(*text)(const void *label, RawString *result);
#else
	RawString (*text)(const void *label);
#endif
	const void *widget_meta, *label_meta;
} qt;

static bool load_qt()
{
	bool ok = true;
	auto get = [&](auto &fn, bool widgets, const char *msvc, const char *itanium) {
#ifdef _WIN32
		HMODULE m = GetModuleHandleW(widgets ? L"Qt6Widgets.dll" : L"Qt6Core.dll");
		void *p = m ? (void *)GetProcAddress(m, msvc) : nullptr;
#else
		(void)widgets;
		(void)msvc;
		void *p = dlsym(RTLD_DEFAULT, itanium);
#endif
		if (!p) {
			plog(LOG_INFO, "Qt function not found, the status will not update itself: %s", itanium);
			ok = false;
		}
		memcpy(&fn, &p, sizeof(p));
	};
	get(qt.find_child, false,
	    "?qt_qFindChild_helper@@YAPEAVQObject@@PEBV1@AEBVQString@@AEBUQMetaObject@@V?$QFlags@W4FindChildOption@Qt@@@@@Z",
	    "_Z20qt_qFindChild_helperPK7QObjectRK7QStringRK11QMetaObject6QFlagsIN2Qt15FindChildOptionEE");
	get(qt.cast, false, "?cast@QMetaObject@@QEBAPEBVQObject@@PEBV2@@Z", "_ZNK11QMetaObject4castEPK7QObject");
	get(qt.construct, false, "??0QString@@QEAA@PEBVQChar@@_J@Z", "_ZN7QStringC1EPK5QCharx");
	get(qt.deallocate, false, "?deallocate@QArrayData@@SAXPEAU1@_J1@Z", "_ZN10QArrayData10deallocateEPS_xx");
	get(qt.set_text, true, "?setText@QLabel@@QEAAXAEBVQString@@@Z", "_ZN6QLabel7setTextERK7QString");
	get(qt.text, true, "?text@QLabel@@QEBA?AVQString@@XZ", "_ZNK6QLabel4textEv");
	get(qt.widget_meta, true, "?staticMetaObject@QWidget@@2UQMetaObject@@B", "_ZN7QWidget16staticMetaObjectE");
	get(qt.label_meta, true, "?staticMetaObject@QLabel@@2UQMetaObject@@B", "_ZN6QLabel16staticMetaObjectE");
	return ok;
}

/* What the destructor of QString does */
static void release(RawString &s)
{
	if (s.d && s.d->fetch_sub(1) == 1)
		qt.deallocate(s.d, sizeof(char16_t), 8);
	s.d = nullptr;
}

static std::u16string utf16(const char *s)
{
	std::u16string out;
	for (const unsigned char *p = (const unsigned char *)s; *p;) {
		const int more = *p >= 0xF0 ? 3 : *p >= 0xE0 ? 2 : *p >= 0xC0 ? 1 : 0;
		uint32_t c = more ? *p & (0x3F >> more) : *p;
		p++;
		for (int i = 0; i < more && (*p & 0xC0) == 0x80; i++)
			c = c << 6 | (*p++ & 0x3F);
		if (c >= 0x10000) {
			c -= 0x10000;
			out += (char16_t)(0xD800 + (c >> 10 & 0x3FF));
			c = 0xDC00 + (c & 0x3FF);
		}
		out += (char16_t)c;
	}
	return out;
}

static bool has_text(const void *label, const std::u16string &want)
{
	RawString s = {};
#ifdef _WIN32
	qt.text(label, &s);
#else
	s = qt.text(label);
#endif
	const bool same = s.size == (ptrdiff_t)want.size() && !memcmp(s.ptr, want.data(), want.size() * sizeof(char16_t));
	release(s);
	return same;
}

/* The children of an object, or none if the layout is not what we expect */
static const RawObjectData *data_of(const void *object)
{
	static const RawObjectData none = {};
	const RawObjectData *d = object ? ((const RawObject *)object)->d : nullptr;
	return d && d->self == object ? d : &none;
}

void status_label_set(const char *marker, const char *text)
{
	static const bool loaded = load_qt();
	void *main = obs_frontend_get_main_window();
	if (!loaded || !main)
		return;
	static const char16_t container[] = u"PropertiesContainer"; /* OBSPropertiesView */
	const RawString name = {nullptr, container, sizeof(container) / sizeof(*container) - 1};
	const std::u16string mark = utf16(marker), value = utf16(text);

	/* Every properties window is a child of the main window */
	const RawObjectData *windows = data_of(main);
	for (ptrdiff_t i = 0; i < windows->count; i++) {
		const int recursively = 1;
		const void *box = qt.find_child(windows->children[i], name, qt.widget_meta, recursively);
		const RawObjectData *in = data_of(box);
		void *first = nullptr;
		bool ours = false;
		for (ptrdiff_t k = 0; k < in->count && !ours; k++) {
			void *w = in->children[k];
			if (!qt.cast(qt.label_meta, w))
				continue;
			if (!first)
				first = w;
			ours = has_text(w, mark);
		}
		if (!ours || has_text(first, value))
			continue;
		RawString s = {};
		qt.construct(&s, (const char16_t *)value.data(), (ptrdiff_t)value.size());
		qt.set_text(first, s);
		release(s);
	}
}
