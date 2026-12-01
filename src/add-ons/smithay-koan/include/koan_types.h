/*
 * SPDX-License-Identifier: MIT
 * Copyright 2026, Koan contributors.
 */

/*
 * Handle types of the smithay-koan C interface.
 *
 * The interface is wlroots-koan's, so the handles keep its type names: a
 * toplevel is a "struct wlr_xdg_toplevel *", a popup a
 * "struct wlr_xdg_popup *" and the server a "struct wl_display *". Here
 * they are opaque keys owned by smithay-koan: never dereference them, and
 * never pass the display to libwayland (koan_server_terminate() replaces
 * wl_display_terminate()). The koan_toplevel_*() accessors give what the
 * bridge read from the wlroots structures.
 */

#ifndef KOAN_TYPES_H
#define KOAN_TYPES_H

struct wl_display;
struct wlr_xdg_toplevel;
struct wlr_xdg_popup;
struct koan_queue;

/* Link of a queued command, with the layout of libwayland's wl_list. */
struct koan_list {
	struct koan_list *prev;
	struct koan_list *next;
};

#endif /* KOAN_TYPES_H */
