/*
 * SPDX-License-Identifier: MIT
 * Copyright 2026, Koan contributors.
 */

/*
 * Koan Wayland server lifecycle (smithay-koan).
 *
 * Owns the Wayland socket, runs Smithay's protocol implementations for any
 * number of clients and turns their xdg surfaces into native windows
 * through koan_adapter.h. app_server owns the native windows, decorations,
 * focus, stacking and presentation.
 *
 * The interface is wlroots-koan's koan_server.h, with these differences
 * (ARCHITECTURE.md, "Interface to the native side"):
 *  - the display is an opaque handle; koan_server_terminate() stops it;
 *  - there is no wl_event_loop: koan_server_get_fd() is the epoll fd of
 *    Smithay's event loop;
 *  - the Smithay state lives on the thread that first calls
 *    koan_server_run() or koan_server_dispatch(): the functions marked
 *    "Wayland thread" must be called there;
 *  - koan_toplevel_get_*() replace reading struct wlr_xdg_toplevel.
 */

#ifndef KOAN_SERVER_H
#define KOAN_SERVER_H

#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>

#include "koan_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Create the server and its command queue (koan_adapter_queue()). NULL on
 * failure, or if this process already has a server. */
struct wl_display *koan_server_create(void);

/* Bind a Unix domain socket (wayland-0, wayland-1, ... in XDG_RUNTIME_DIR)
 * and return its name for WAYLAND_DISPLAY, valid until
 * koan_server_destroy(). NULL on failure. */
const char *koan_server_add_socket(struct wl_display *display);

/* Check the server can start. */
bool koan_server_start(void);

/* The epoll fd of the event loop, -1 before the loop exists (the first
 * koan_server_dispatch() or koan_server_run() creates it). */
int koan_server_get_fd(struct wl_display *display);

/* Dispatch Wayland events, waiting at most timeout_ms (-1: block), then
 * flush client writes. false on error. Wayland thread. */
bool koan_server_dispatch(struct wl_display *display, int timeout_ms);

/* Run the event loop until koan_server_terminate(); the Smithay state is
 * dropped before it returns. Wayland thread. */
void koan_server_run(struct wl_display *display);

/* Stop koan_server_run(). Any thread. */
void koan_server_terminate(struct wl_display *display);

/* Mode (framebuffer pixels, refresh in mHz, 0: 60 Hz) and scale of the
 * Koan wl_output. Before the loop runs, or on the Wayland thread;
 * app_server sends KOAN_CMD_OUTPUT_MODE instead. */
bool koan_server_set_output_dimensions(int32_t width, int32_t height,
				       int32_t refresh_mhz, float scale);

/* The integer scale for clients without wp_fractional_scale_v1: the output
 * scale rounded up, at least 1. Any thread. */
int32_t koan_server_output_scale(void);

/* The exact output scale, at least 1: what wp_fractional_scale_v1 tells
 * clients, and the pixels per logical unit frames are composed at. Any
 * thread. */
float koan_server_output_scale_exact(void);

/* What the bridge read from struct wlr_xdg_toplevel. Wayland thread,
 * inside the window callbacks. The strings are valid until the callback
 * returns; NULL when unset. pid 0: unknown. */
const char *koan_toplevel_get_title(struct wlr_xdg_toplevel *toplevel);
const char *koan_toplevel_get_app_id(struct wlr_xdg_toplevel *toplevel);
pid_t koan_toplevel_get_pid(struct wlr_xdg_toplevel *toplevel);

/* Destroy the server, its socket and its queue. After the dispatch thread
 * has returned from koan_server_run(). */
void koan_server_destroy(struct wl_display *display);

#ifdef __cplusplus
}
#endif

#endif /* KOAN_SERVER_H */
