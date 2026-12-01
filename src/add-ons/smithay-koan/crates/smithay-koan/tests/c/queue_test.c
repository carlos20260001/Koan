/*
 * SPDX-License-Identifier: MIT
 * Copyright 2026, Koan contributors.
 *
 * The command queue and frame pool as app_server's bridge uses them: only
 * through include/koan_queue.h and koan_frame.h, linked against the static
 * library. Run by tests/c_queue.rs.
 */

#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "koan_frame.h"
#include "koan_queue.h"

static int failures;

#define CHECK(cond) do { \
	if (!(cond)) { \
		fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, \
			#cond); \
		failures++; \
	} \
} while (0)

struct seen {
	int count;
	int types[8];
	void *windows[8];
	char title[64];
	char app_id[64];
};

static int
record(struct koan_command *cmd, void *userdata)
{
	struct seen *seen = userdata;
	if (seen->count < 8) {
		seen->types[seen->count] = cmd->type;
		seen->windows[seen->count] = cmd->type == KOAN_CMD_SET_BUFFER
			? cmd->payload.set_buffer.window : NULL;
	}
	seen->count++;
	if (cmd->type == KOAN_CMD_CREATE_WINDOW) {
		snprintf(seen->title, sizeof(seen->title), "%s",
			cmd->payload.create_window.title);
		snprintf(seen->app_id, sizeof(seen->app_id), "%s",
			cmd->payload.create_window.app_id);
		CHECK(cmd->payload.create_window.width == 640);
		CHECK(cmd->payload.create_window.height == 480);
		CHECK(cmd->payload.create_window.pid == 42);
	}
	if (cmd->type == KOAN_CMD_TOPLEVEL_CONFIGURE) {
		CHECK(cmd->payload.toplevel_configure.fullscreen == KOAN_STATE_ENTER);
		CHECK(cmd->payload.toplevel_configure.maximized == -1);
	}
	CHECK(cmd->direction == (cmd->type == KOAN_CMD_TOPLEVEL_CONFIGURE
		? KOAN_QUEUE_TO_WAYLAND : KOAN_QUEUE_TO_APP_SERVER));
	return 0;
}

static int
readable(int fd)
{
	struct pollfd pfd = { .fd = fd, .events = POLLIN };
	return poll(&pfd, 1, 0) == 1;
}

static void
push_frame(struct koan_queue *queue, void *window)
{
	union koan_cmd_payload payload = {0};
	payload.set_buffer.window = window;
	payload.set_buffer.data = koan_frame_alloc(16 * 16 * 4);
	CHECK(payload.set_buffer.data != NULL);
	payload.set_buffer.width = 16;
	payload.set_buffer.height = 16;
	payload.set_buffer.stride = 64;
	payload.set_buffer.scale = 1.0f;
	CHECK(koan_queue_push(queue, KOAN_CMD_SET_BUFFER, &payload, NULL)
		!= NULL);
}

int
main(void)
{
	struct koan_queue *queue = koan_queue_create();
	CHECK(queue != NULL);
	int fd = koan_queue_get_wake_fd(queue);
	CHECK(fd >= 0);
	CHECK(!readable(fd));

	/* CREATE_WINDOW: the queue keeps its own copy of the strings. */
	char *title = strdup("Koan test");
	char *app_id = strdup("org.koan.Test");
	union koan_cmd_payload payload = {0};
	payload.create_window.width = 640;
	payload.create_window.height = 480;
	payload.create_window.title = title;
	payload.create_window.app_id = app_id;
	payload.create_window.pid = 42;
	struct koan_command *queued = koan_queue_push(queue,
		KOAN_CMD_CREATE_WINDOW, &payload, NULL);
	CHECK(queued != NULL);
	CHECK(queued->payload.create_window.title != title);
	free(title);
	free(app_id);
	CHECK(readable(fd));

	/* Two frames for window 1, one for window 2: window 1's newest only. */
	push_frame(queue, (void *)1);
	push_frame(queue, (void *)2);
	push_frame(queue, (void *)1);

	/* A command for the other thread stays queued. */
	union koan_cmd_payload configure = {0};
	configure.toplevel_configure.maximized = -1;
	configure.toplevel_configure.activated = -1;
	configure.toplevel_configure.fullscreen = KOAN_STATE_ENTER;
	CHECK(koan_queue_push(queue, KOAN_CMD_TOPLEVEL_CONFIGURE, &configure,
		NULL) != NULL);

	struct seen seen = {0};
	CHECK(koan_queue_drain_direction(queue, KOAN_QUEUE_TO_APP_SERVER,
		record, &seen) == 3);
	CHECK(seen.types[0] == KOAN_CMD_CREATE_WINDOW);
	CHECK(strcmp(seen.title, "Koan test") == 0);
	CHECK(strcmp(seen.app_id, "org.koan.Test") == 0);
	CHECK(seen.types[1] == KOAN_CMD_SET_BUFFER && seen.windows[1] == (void *)2);
	CHECK(seen.types[2] == KOAN_CMD_SET_BUFFER && seen.windows[2] == (void *)1);

	memset(&seen, 0, sizeof(seen));
	CHECK(koan_queue_drain_direction(queue, KOAN_QUEUE_TO_WAYLAND, record,
		&seen) == 1);
	CHECK(seen.types[0] == KOAN_CMD_TOPLEVEL_CONFIGURE);
	CHECK(koan_queue_drain_direction(queue, KOAN_QUEUE_TO_WAYLAND, record,
		&seen) == 0);
	CHECK(koan_queue_drain_direction(NULL, KOAN_QUEUE_TO_WAYLAND, record,
		&seen) == -1);

	/* Queued commands still own memory when the queue goes away. */
	push_frame(queue, (void *)3);
	koan_queue_destroy(queue);

	struct koan_frame_stats stats;
	koan_frame_get_stats(&stats);
	CHECK(stats.cached > 0);
	koan_frame_trim();
	koan_frame_get_stats(&stats);
	CHECK(stats.cached == 0);
	CHECK(stats.allocated >= 1);

	if (failures == 0)
		printf("queue_test: ok\n");
	return failures == 0 ? 0 : 1;
}
