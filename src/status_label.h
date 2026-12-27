/*
 * Changes the status text in open DATV Tx settings windows without rebuilding them.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
/* On the UI thread. A window is ours if it has a label with the text marker (ASCII);
 * its first label gets the text (UTF-8). Does nothing if this OBS is different. */
void status_label_set(const char *marker, const char *text);
