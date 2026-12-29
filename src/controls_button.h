/*
 * A push button in OBS's Controls panel, with a small settings button beside it. All calls must be on the UI thread.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
/* False if this OBS cannot take the button; nothing has changed then. */
bool controls_button_create(void (*clicked)(), void (*settings_clicked)());
/* Strings must be ASCII. colour is a CSS background colour, or null for normal */
void controls_button_set(const char *text, const char *tooltip, const char *colour);
void controls_button_destroy();
