/*
 * OBS has no interface for adding to the Controls panel, so this finds the
 * panel's layout by name and inserts a QPushButton.
 *
 * The plugin is not linked with Qt: the Windows build uses MinGW, whose C++
 * names differ from those of OBS's Qt. The few functions needed are looked up
 * by their exported names in the Qt that OBS has already loaded. They are
 * ordinary functions that take the object as first argument, on both x64
 * Windows and x64/arm64 System V. If any is missing, there is no button.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "controls_button.h"
#include <atomic>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif
#include "output.h"
#include <obs-frontend-api.h>

/* Memory layout of QString in Qt 6. Without a data block (d) Qt treats the
 * characters as borrowed and never frees them. */
struct RawString {
	void *d;
	const char16_t *ptr;
	ptrdiff_t size;
};

/* QtPrivate::QSlotObjectBase in Qt 6 */
struct SlotObject {
	std::atomic<int> ref;
	void (*impl)(int which, SlotObject *self, void *receiver, void **args, bool *ret);
};
enum { SLOT_DESTROY = 0, SLOT_CALL = 1, SLOT_COMPARE = 2 };

static struct {
	void *(*find_child)(const void *parent, const RawString &name, const void *meta, int options);
	void *(*connect)(void *result, const void *sender, void **signal, const void *receiver, void **slot,
			 SlotObject *obj, int type, const int *types, const void *sender_meta);
	void (*connection_destroy)(void *);
	void (*button_construct)(void *self, void *parent);
	void (*button_destroy)(void *self);
	void (*insert_widget)(void *layout, int index, void *widget, int stretch, int alignment);
	void (*set_text)(void *self, const RawString &);
	void (*set_style)(void *self, const RawString &);
	void (*set_tooltip)(void *self, const RawString &);
	void (*show)(void *self);
	void *clicked;
	const void *layout_meta, *button_meta;
} qt;

static void *button = nullptr;
static void (*on_click)() = nullptr;

static void *sym(bool widgets, const char *msvc, const char *itanium)
{
#ifdef _WIN32
	(void)itanium;
	HMODULE m = GetModuleHandleW(widgets ? L"Qt6Widgets.dll" : L"Qt6Core.dll");
	return m ? (void *)GetProcAddress(m, msvc) : nullptr;
#else
	(void)widgets;
	(void)msvc;
	return dlsym(RTLD_DEFAULT, itanium);
#endif
}

static bool load_qt()
{
	bool ok = true;
	auto get = [&](auto &fn, bool widgets, const char *msvc, const char *itanium) {
		void *p = sym(widgets, msvc, itanium);
		if (!p) {
			plog(LOG_INFO, "Qt function not found: %s", itanium);
			ok = false;
		}
		memcpy(&fn, &p, sizeof(p));
	};
	get(qt.find_child, false,
	    "?qt_qFindChild_helper@@YAPEAVQObject@@PEBV1@AEBVQString@@AEBUQMetaObject@@V?$QFlags@W4FindChildOption@Qt@@@@@Z",
	    "_Z20qt_qFindChild_helperPK7QObjectRK7QStringRK11QMetaObject6QFlagsIN2Qt15FindChildOptionEE");
	get(qt.connect, false,
	    "?connectImpl@QObject@@CA?AVConnection@QMetaObject@@PEBV1@PEAPEAX01PEAVQSlotObjectBase@QtPrivate@@W4ConnectionType@Qt@@PEBHPEBU3@@Z",
	    "_ZN7QObject11connectImplEPKS_PPvS1_S3_PN9QtPrivate15QSlotObjectBaseEN2Qt14ConnectionTypeEPKiPK11QMetaObject");
	get(qt.connection_destroy, false, "??1Connection@QMetaObject@@QEAA@XZ", "_ZN11QMetaObject10ConnectionD1Ev");
	get(qt.button_construct, true, "??0QPushButton@@QEAA@PEAVQWidget@@@Z", "_ZN11QPushButtonC1EP7QWidget");
	get(qt.button_destroy, true, "??1QPushButton@@UEAA@XZ", "_ZN11QPushButtonD1Ev");
	get(qt.insert_widget, true, "?insertWidget@QBoxLayout@@QEAAXHPEAVQWidget@@HV?$QFlags@W4AlignmentFlag@Qt@@@@@Z",
	    "_ZN10QBoxLayout12insertWidgetEiP7QWidgeti6QFlagsIN2Qt13AlignmentFlagEE");
	get(qt.set_text, true, "?setText@QAbstractButton@@QEAAXAEBVQString@@@Z",
	    "_ZN15QAbstractButton7setTextERK7QString");
	get(qt.set_style, true, "?setStyleSheet@QWidget@@QEAAXAEBVQString@@@Z",
	    "_ZN7QWidget13setStyleSheetERK7QString");
	get(qt.set_tooltip, true, "?setToolTip@QWidget@@QEAAXAEBVQString@@@Z",
	    "_ZN7QWidget10setToolTipERK7QString");
	get(qt.show, true, "?show@QWidget@@QEAAXXZ", "_ZN7QWidget4showEv");
	get(qt.clicked, true, "?clicked@QAbstractButton@@QEAAX_N@Z", "_ZN15QAbstractButton7clickedEb");
	get(qt.layout_meta, true, "?staticMetaObject@QVBoxLayout@@2UQMetaObject@@B",
	    "_ZN11QVBoxLayout16staticMetaObjectE");
	get(qt.button_meta, true, "?staticMetaObject@QPushButton@@2UQMetaObject@@B",
	    "_ZN11QPushButton16staticMetaObjectE");
	return ok;
}

/* The characters are deliberately never freed, Qt may keep pointing at them.
 * Only a handful of different texts exist, so each is made once. */
static RawString text_of(const char *s)
{
	static struct {
		const char *key;
		RawString str;
	} cache[16];
	for (auto &c : cache) {
		if (c.key && !strcmp(c.key, s))
			return c.str;
		if (!c.key) {
			const size_t n = strlen(s);
			char16_t *p = (char16_t *)malloc((n + 1) * sizeof(char16_t));
			char *k = (char *)malloc(n + 1);
			for (size_t i = 0; i <= n; i++) {
				p[i] = (unsigned char)s[i];
				k[i] = s[i];
			}
			c.key = k;
			c.str = {nullptr, p, (ptrdiff_t)n};
			return c.str;
		}
	}
	return cache[0].str;
}

static void slot_impl(int which, SlotObject *, void *, void **, bool *ret)
{
	if (which == SLOT_CALL && on_click)
		on_click();
	else if (which == SLOT_COMPARE && ret)
		*ret = false;
	/* SLOT_DESTROY: the object is static */
}
static SlotObject slot;

bool controls_button_create(void (*clicked)())
{
	void *main = obs_frontend_get_main_window();
	if (button || !main || !load_qt())
		return false;
	const int recursively = 1;
	void *layout = qt.find_child(main, text_of("buttonsVLayout"), qt.layout_meta, recursively);
	/* Also make sure it is the layout we think it is */
	if (!layout || !qt.find_child(main, text_of("modeSwitch"), qt.button_meta, recursively)) {
		plog(LOG_INFO, "This OBS has a different Controls panel, no button added");
		return false;
	}

	/* A QPushButton is 40 bytes in Qt 6. We destroy it ourselves, so the
	 * memory never crosses between C runtimes. */
	button = calloc(1, 512);
	qt.button_construct(button, nullptr);

	on_click = clicked;
	slot.ref = 1;
	slot.impl = slot_impl;
	void *signal[2] = {qt.clicked, nullptr}; /* a pointer to member function */
	void *connection[2] = {};
	const int direct = 1;
	qt.connect(connection, button, signal, button, nullptr, &slot, direct, nullptr, qt.button_meta);
	const bool connected = connection[0] != nullptr;
	qt.connection_destroy(connection);
	if (!connected) {
		controls_button_destroy();
		return false;
	}
	/* After stream, record, replay and virtual camera, before Studio Mode */
	qt.insert_widget(layout, 4, button, 0, 0);
	qt.show(button);
	return true;
}

void controls_button_set(const char *text, const char *tooltip, const char *colour)
{
	if (!button)
		return;
	qt.set_text(button, text_of(text));
	qt.set_tooltip(button, text_of(tooltip));
	char style[96] = "";
	if (colour)
		snprintf(style, sizeof(style), "QPushButton { background-color: %s; color: white; }", colour);
	qt.set_style(button, text_of(style));
}

void controls_button_destroy()
{
	if (!button)
		return;
	void *b = button;
	button = nullptr;
	on_click = nullptr;
	qt.button_destroy(b); /* also leaves the layout and disconnects */
	free(b);
}
