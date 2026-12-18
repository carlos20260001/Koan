/*
 * SPDX-License-Identifier: MIT
 * Copyright 2026, Koan contributors.
 */

/*
 * Koan window adapter (smithay-koan).
 *
 * Each mapped xdg_toplevel becomes a native window; its surface tree is
 * composed with Smithay's pixman renderer into one premultiplied ARGB8888
 * frame at the output scale. Mapped xdg_popups become frameless native
 * windows above their toplevel's.
 *
 * Threading (koan_queue.h): the callbacks run on the Wayland thread and
 * only push commands; app_server's thread drains them and does the native
 * work. set_buffer hands over Koan-owned memory (koan_frame_alloc());
 * client buffers never cross the queue.
 *
 * The interface is wlroots-koan's koan_adapter.h without the functions only
 * its server called (internal here).
 */

#ifndef KOAN_ADAPTER_H
#define KOAN_ADAPTER_H

#include <stdbool.h>
#include <stdint.h>

#include "koan_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * app_server's side. Called on the Wayland thread; must not block. A
 * toplevel or popup handle is valid during the callback and a key only
 * afterwards.
 */
struct koan_window_callbacks {
	void *userdata;

	/* A toplevel mapped: queue KOAN_CMD_CREATE_WINDOW. app_server answers
	 * with KOAN_CMD_WINDOW_READY. */
	void (*create_window)(void *userdata, struct koan_queue *queue,
			      struct wlr_xdg_toplevel *toplevel,
			      int32_t width, int32_t height);

	/* Destroy a native window (a toplevel's or a popup's). */
	void (*destroy_window)(void *userdata, struct koan_queue *queue,
			       void *window);

	void (*set_title)(void *userdata, struct koan_queue *queue,
			  void *window, const char *title);

	void (*set_size)(void *userdata, struct koan_queue *queue,
			 void *window, int32_t width, int32_t height);

	/* A composed frame; the receiver owns 'data' and releases it with
	 * koan_frame_release(). width x height are pixels: the content box
	 * times 'scale', rounded. acked_width x acked_height: the configure
	 * the client acked for this frame, in window coordinates (0 x 0: the
	 * client chose); app_server must not resize the window to a frame
	 * answering an older configure than its latest. */
	void (*set_buffer)(void *userdata, struct koan_queue *queue,
			   void *window, void *data,
			   int32_t width, int32_t height, int32_t stride,
			   uint32_t format, float scale,
			   int32_t acked_width, int32_t acked_height);

	void (*set_visibility)(void *userdata, struct koan_queue *queue,
			       void *window, bool visible);

	/* (Un)maximize / (un)fullscreen request: 1 enter, 0 leave, -1 not part
	 * of it. Answer with KOAN_CMD_TOPLEVEL_CONFIGURE. NULL: Koan answers
	 * with the current state. */
	void (*request_state)(void *userdata, struct koan_queue *queue,
			      void *window, int32_t maximized, int32_t fullscreen);

	/* xdg_toplevel.set_minimized. NULL: ignored. */
	void (*request_minimize)(void *userdata, struct koan_queue *queue,
				 void *window);

	/* A popup mapped; (x, y) is its top-left in the toplevel's
	 * window-content coordinates. Answer with KOAN_CMD_POPUP_READY. NULL:
	 * popups are not shown. */
	void (*create_popup)(void *userdata, struct koan_queue *queue,
			     struct wlr_xdg_popup *popup,
			     struct wlr_xdg_toplevel *toplevel,
			     int32_t x, int32_t y, int32_t width, int32_t height);

	/* A shown popup moved; same coordinates as create_popup. */
	void (*move_popup)(void *userdata, struct koan_queue *queue,
			   void *window, int32_t x, int32_t y);

	/* Wake app_server after a command was queued outside the callbacks
	 * above. May be NULL. */
	void (*wake_app_server)(void *userdata);

	/* A frame that is a client's dmabuf as it is (one plane, linear;
	 * format a DRM fourcc): shown without copying it. The receiver owns
	 * 'fd' and closes it; other arguments as set_buffer. Koan holds the
	 * client's buffer until KOAN_CMD_BUFFER_RELEASED brings 'buffer_id'
	 * back (koan_queue.h). NULL: Koan composes such windows and calls
	 * set_buffer. */
	void (*set_dmabuf)(void *userdata, struct koan_queue *queue,
			   void *window, int fd, int32_t width, int32_t height,
			   int32_t stride, uint32_t offset, uint32_t format,
			   float scale, int32_t acked_width, int32_t acked_height,
			   uint64_t buffer_id);
};

/* Register app_server's callbacks; queue NULL: the server's own. Before
 * the dispatch thread runs. */
void koan_adapter_set_window_callbacks(
		const struct koan_window_callbacks *cb,
		struct koan_queue *queue, void *userdata);

/* Drain the app_server -> Wayland commands (the event loop does it when
 * the wake fd is readable). Wayland thread. The number processed, -1
 * without a queue. */
int koan_adapter_drain_commands(void);

/* The queue's wake fd, -1 without a queue. */
int koan_adapter_get_wake_fd(void);

/* The server's command queue, NULL before koan_server_create(). */
struct koan_queue *koan_adapter_queue(void);

#ifdef __cplusplus
}
#endif

#endif /* KOAN_ADAPTER_H */
