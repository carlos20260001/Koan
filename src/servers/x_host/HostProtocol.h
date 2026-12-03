/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef X_HOST_PROTOCOL_H
#define X_HOST_PROTOCOL_H

/*
 * The link between x_host (the native window host) and yserver running
 * rootless (PORTING.md M12). yserver's side is the "native" display host
 * in 3rdparty/yserver (crates/yserver/src/rootless/socket_host.rs), which
 * mirrors this header; both must change together, and HOST_PROTOCOL_VERSION
 * with them.
 *
 * Transport: one AF_UNIX SOCK_SEQPACKET socket pair. x_host makes it and
 * starts yserver with the other end as --host-fd <n>. One message
 * per packet: a host_header followed by the message body; a message never
 * spans packets. Integers are host byte order (both ends are the same
 * machine). Descriptors travel as SCM_RIGHTS on the packet that names them.
 *
 * Coordinates are X root coordinates in X pixels. The host's screen is the
 * X root: x_host reports its size and scale in HOST_HELLO, and converts
 * between its own coordinates and these.
 *
 * Pixels: each top-level has one shared-memory backing at a time, a memfd
 * yserver sends with SERVER_BACKING. It holds HOST_BACKING_SLOTS images of
 * height * stride bytes, B, G, R, A per pixel (depth 32 premultiplied,
 * depth 24 alpha undefined). SERVER_FRAME names the slot just written;
 * x_host answers HOST_FRAME_RELEASED for it once it no longer reads that
 * slot, and yserver writes a slot only after it was released. The release
 * is also the frame's delivery: x_host has shown it, or dropped it for a
 * newer one.
 */

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HOST_PROTOCOL_VERSION	2
#define HOST_BACKING_SLOTS		2
#define HOST_MAX_PACKET			65536
#define HOST_MAX_TEXT			1024


typedef struct host_header {
	uint16_t	type;		/* host_message_type */
	uint16_t	reserved;
	uint32_t	size;		/* body bytes after this header */
} host_header;


enum host_message_type {
	/* x_host -> yserver */
	HOST_HELLO				= 1,
	HOST_ACTIVATED			= 2,
	HOST_DEACTIVATED		= 3,
	HOST_MOVED				= 4,
	HOST_RESIZED			= 5,
	HOST_CLOSE_REQUESTED	= 6,
	HOST_STATE_CHANGED		= 7,
	HOST_KEY				= 8,
	HOST_POINTER			= 9,
	HOST_BUTTON				= 10,
	HOST_SCROLL				= 11,
	HOST_FRAME_RELEASED		= 12,
	HOST_SCREEN_CHANGED		= 13,
	HOST_WINDOW_READY		= 14,
	HOST_CLIPBOARD			= 15,	/* + 1 memfd when size > 0 */
	HOST_KEYBOARD_LAYOUT	= 16,	/* version 2 */

	/* yserver -> x_host */
	SERVER_HELLO			= 0x101,
	SERVER_MAPPED			= 0x102,
	SERVER_UNMAPPED			= 0x103,
	SERVER_DESTROYED		= 0x104,
	SERVER_CONFIGURED		= 0x105,
	SERVER_RESTACKED		= 0x106,
	SERVER_INFO				= 0x107,
	SERVER_WM_REQUEST		= 0x108,
	SERVER_BACKING			= 0x109,	/* + 1 memfd */
	SERVER_FRAME			= 0x10a,
	SERVER_CURSOR			= 0x10b,
	SERVER_POINTER_LOCK		= 0x10c,
	SERVER_CLIPBOARD		= 0x10d		/* + 1 memfd when size > 0 */
};


typedef struct host_geometry {
	int32_t		x;
	int32_t		y;
	uint16_t	width;
	uint16_t	height;
} host_geometry;


/* HOST_HELLO: the first message, before yserver starts its listeners. */
typedef struct host_hello {
	uint32_t	version;		/* HOST_PROTOCOL_VERSION */
	uint16_t	width;			/* the root, in X pixels */
	uint16_t	height;
	uint32_t	refresh_mhz;	/* 0 when unknown */
	uint32_t	scale_milli;	/* X pixels per native unit x 1000 */
	char		layout[32];		/* xkb layout, "" for yserver's default */
	char		variant[32];
} host_hello;

/* SERVER_HELLO: yserver's answer. The display number comes on the
   -displayfd descriptor, as for any X server. */
typedef struct server_hello {
	uint32_t	version;
	uint32_t	reserved;
} server_hello;


enum host_window_kind {
	HOST_WINDOW_MANAGED	= 0,	/* a titled, decorated window */
	HOST_WINDOW_POPUP	= 1		/* override-redirect: menu, tooltip */
};

enum host_window_flags {
	HOST_WINDOW_NOT_RESIZABLE	= 1 << 0,	/* min size == max size */
	HOST_WINDOW_MODAL			= 1 << 1,
	HOST_WINDOW_DIALOG			= 1 << 2,
	HOST_WINDOW_SKIP_TASKBAR	= 1 << 3
};

/* SERVER_MAPPED, followed by title_size bytes of UTF-8 title and
   class_size bytes of WM_CLASS ("instance\0class"). */
typedef struct server_mapped {
	uint64_t		id;
	uint64_t		parent;		/* popup or transient parent; 0 none */
	uint64_t		above;		/* stacked above this one; 0 bottom */
	host_geometry	geometry;
	uint32_t		kind;		/* host_window_kind */
	uint32_t		flags;		/* host_window_flags */
	uint16_t		min_width;
	uint16_t		min_height;
	uint16_t		max_width;	/* 0: no maximum */
	uint16_t		max_height;
	uint8_t			depth;
	uint8_t			reserved[3];
	uint32_t		pid;		/* _NET_WM_PID, 0 unknown */
	uint16_t		title_size;
	uint16_t		class_size;
} server_mapped;

/* SERVER_UNMAPPED, SERVER_DESTROYED */
typedef struct server_window {
	uint64_t	id;
} server_window;

/* SERVER_CONFIGURED: acked is the HOST_MOVED/HOST_RESIZED serial this
   answers, 0 when the client moved the window itself. */
typedef struct server_configured {
	uint64_t		id;
	uint64_t		acked;
	host_geometry	geometry;
} server_configured;

typedef struct server_restacked {
	uint64_t	id;
	uint64_t	above;		/* 0: bottom */
	uint64_t	acked;
} server_restacked;

/* SERVER_INFO: same tail as SERVER_MAPPED. */
typedef struct server_info {
	uint64_t	id;
	uint32_t	flags;
	uint16_t	min_width;
	uint16_t	min_height;
	uint16_t	max_width;
	uint16_t	max_height;
	uint16_t	title_size;
	uint16_t	class_size;
} server_info;

enum host_wm_request {
	HOST_WM_FULLSCREEN		= 1,	/* arg 0/1 */
	HOST_WM_MAXIMIZE		= 2,	/* arg 0/1 */
	HOST_WM_MINIMIZE		= 3,
	HOST_WM_ACTIVATE		= 4,
	HOST_WM_CLOSE			= 5,
	HOST_WM_BEGIN_MOVE		= 6,	/* arg: button */
	HOST_WM_BEGIN_RESIZE	= 7		/* arg: edge << 8 | button */
};

/* HOST_WM_BEGIN_RESIZE's edge, as _NET_WM_MOVERESIZE numbers it. */
enum host_resize_edge {
	HOST_EDGE_TOP_LEFT		= 0,
	HOST_EDGE_TOP			= 1,
	HOST_EDGE_TOP_RIGHT		= 2,
	HOST_EDGE_RIGHT			= 3,
	HOST_EDGE_BOTTOM_RIGHT	= 4,
	HOST_EDGE_BOTTOM		= 5,
	HOST_EDGE_BOTTOM_LEFT	= 6,
	HOST_EDGE_LEFT			= 7
};

typedef struct server_wm_request {
	uint64_t	id;
	uint32_t	request;	/* host_wm_request */
	uint32_t	arg;
} server_wm_request;

/* SERVER_BACKING, with the memfd as SCM_RIGHTS. Replaces the window's
   previous backing; generation names it in SERVER_FRAME. */
typedef struct server_backing {
	uint64_t	id;
	uint64_t	generation;
	uint16_t	width;
	uint16_t	height;
	uint32_t	stride;
	uint8_t		depth;
	uint8_t		reserved[7];
} server_backing;

typedef struct host_rect {
	int32_t		x;
	int32_t		y;
	uint16_t	width;
	uint16_t	height;
} host_rect;

/* SERVER_FRAME, followed by damage_count host_rects in backing pixels. */
typedef struct server_frame {
	uint64_t	id;
	uint64_t	generation;
	uint64_t	seq;
	uint32_t	slot;
	uint32_t	damage_count;
} server_frame;

/* SERVER_CURSOR, followed by width * height straight-alpha B, G, R, A
   pixels; width 0 hides the cursor over X windows. */
typedef struct server_cursor {
	uint16_t	width;
	uint16_t	height;
	uint16_t	hot_x;
	uint16_t	hot_y;
} server_cursor;

typedef struct server_pointer_lock {
	uint64_t	id;		/* 0: released */
} server_pointer_lock;


/* HOST_ACTIVATED, HOST_CLOSE_REQUESTED, and HOST_WINDOW_READY: the native
   window for a SERVER_MAPPED exists and takes frames. */
typedef struct host_window {
	uint64_t	id;
} host_window;

/* HOST_MOVED (geometry.x/y), HOST_RESIZED (geometry.width/height); serial
   increases with every request x_host sends. */
typedef struct host_configure {
	uint64_t		id;
	uint64_t		serial;
	host_geometry	geometry;
} host_configure;

enum host_window_state {
	HOST_STATE_MAXIMIZED	= 1 << 0,
	HOST_STATE_FULLSCREEN	= 1 << 1,
	HOST_STATE_MINIMIZED	= 1 << 2,
	HOST_STATE_FOCUSED		= 1 << 3
};

typedef struct host_state {
	uint64_t	id;
	uint32_t	state;	/* host_window_state */
	uint32_t	reserved;
} host_state;

/* HOST_KEY: code is the Linux evdev key code (KEY_*). */
typedef struct host_key {
	uint32_t	time;	/* milliseconds */
	uint16_t	code;
	uint8_t		pressed;
	uint8_t		reserved;
} host_key;

enum host_pointer_kind {
	HOST_POINTER_ENTER	= 0,
	HOST_POINTER_MOTION	= 1,
	HOST_POINTER_LEAVE	= 2
};

/* HOST_POINTER: x, y in the window's backing pixels (local), for ENTER
   and MOTION; id 0 with LEAVE. */
typedef struct host_pointer {
	uint64_t	id;
	double		x;
	double		y;
	uint32_t	time;
	uint32_t	kind;	/* host_pointer_kind */
} host_pointer;

/* HOST_BUTTON: button is the evdev code (BTN_LEFT 0x110, BTN_RIGHT,
   BTN_MIDDLE, BTN_SIDE, BTN_EXTRA). */
typedef struct host_button {
	uint32_t	time;
	uint16_t	button;
	uint8_t		pressed;
	uint8_t		reserved;
} host_button;

/* HOST_SCROLL: wheel steps, fractional for smooth scrolling; positive is
   down / right. */
typedef struct host_scroll {
	uint32_t	time;
	uint32_t	reserved;
	double		dx;
	double		dy;
} host_scroll;

typedef struct host_frame_released {
	uint64_t	id;
	uint64_t	generation;
	uint64_t	seq;
	uint32_t	slot;
	uint32_t	reserved;
} host_frame_released;

/* HOST_CLIPBOARD: the native clipboard changed; SERVER_CLIPBOARD: an X
   client took CLIPBOARD. size bytes of UTF-8 text from the start of the
   memfd that comes with it; size 0 (and no memfd): no text. At most
   HOST_MAX_CLIPBOARD bytes. yserver ignores the host's echo of the text
   it sent last. */
#define HOST_MAX_CLIPBOARD		(16 << 20)

typedef struct host_clipboard {
	uint32_t	size;
	uint32_t	reserved;
} host_clipboard;

/* HOST_KEYBOARD_LAYOUT: the xkb layout of the host's keymap changed (Keymap
   preferences); X clients get the new keymap as with setxkbmap. Sent after
   HOST_HELLO too, for the options HOST_HELLO has no room for. Strings are
   NUL-terminated; rules and model stay yserver's. */
typedef struct host_keyboard_layout {
	char		layout[32];
	char		variant[32];
	char		options[128];
} host_keyboard_layout;

/* HOST_SCREEN_CHANGED: the host's screen changed size or scale. */
typedef struct host_screen {
	uint16_t	width;
	uint16_t	height;
	uint32_t	refresh_mhz;
	uint32_t	scale_milli;
	uint32_t	reserved;
} host_screen;

#ifdef __cplusplus
}
#endif

#endif /* X_HOST_PROTOCOL_H */
