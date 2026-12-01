/* Generated list; checked against the Rust types by tests/abi_layout.rs. */
#include <stddef.h>
#include <stdio.h>

#include "koan_frame.h"
#include "koan_queue.h"

#define SIZE(s) printf("size %s %zu %zu\n", #s, sizeof(struct s), _Alignof(struct s))
#define FIELD(s, f) printf("field %s.%s %zu\n", #s, #f, offsetof(struct s, f))

int main(void)
{
	SIZE(koan_cmd_create_window);
	FIELD(koan_cmd_create_window, toplevel);
	FIELD(koan_cmd_create_window, width);
	FIELD(koan_cmd_create_window, height);
	FIELD(koan_cmd_create_window, title);
	FIELD(koan_cmd_create_window, app_id);
	FIELD(koan_cmd_create_window, pid);
	FIELD(koan_cmd_create_window, window_out);
	FIELD(koan_cmd_create_window, done);
	SIZE(koan_cmd_destroy_window);
	FIELD(koan_cmd_destroy_window, window);
	SIZE(koan_cmd_set_title);
	FIELD(koan_cmd_set_title, window);
	FIELD(koan_cmd_set_title, title);
	SIZE(koan_cmd_set_size);
	FIELD(koan_cmd_set_size, window);
	FIELD(koan_cmd_set_size, width);
	FIELD(koan_cmd_set_size, height);
	SIZE(koan_cmd_set_buffer);
	FIELD(koan_cmd_set_buffer, window);
	FIELD(koan_cmd_set_buffer, data);
	FIELD(koan_cmd_set_buffer, width);
	FIELD(koan_cmd_set_buffer, height);
	FIELD(koan_cmd_set_buffer, stride);
	FIELD(koan_cmd_set_buffer, format);
	FIELD(koan_cmd_set_buffer, scale);
	FIELD(koan_cmd_set_buffer, acked_width);
	FIELD(koan_cmd_set_buffer, acked_height);
	SIZE(koan_cmd_set_visibility);
	FIELD(koan_cmd_set_visibility, window);
	FIELD(koan_cmd_set_visibility, visible);
	SIZE(koan_cmd_pointer_motion);
	FIELD(koan_cmd_pointer_motion, toplevel);
	FIELD(koan_cmd_pointer_motion, time);
	FIELD(koan_cmd_pointer_motion, x);
	FIELD(koan_cmd_pointer_motion, y);
	FIELD(koan_cmd_pointer_motion, leave);
	SIZE(koan_cmd_pointer_button);
	FIELD(koan_cmd_pointer_button, toplevel);
	FIELD(koan_cmd_pointer_button, time);
	FIELD(koan_cmd_pointer_button, button);
	FIELD(koan_cmd_pointer_button, pressed);
	SIZE(koan_cmd_pointer_axis);
	FIELD(koan_cmd_pointer_axis, toplevel);
	FIELD(koan_cmd_pointer_axis, time);
	FIELD(koan_cmd_pointer_axis, horizontal);
	FIELD(koan_cmd_pointer_axis, steps);
	SIZE(koan_cmd_keyboard_key);
	FIELD(koan_cmd_keyboard_key, toplevel);
	FIELD(koan_cmd_keyboard_key, time);
	FIELD(koan_cmd_keyboard_key, key);
	FIELD(koan_cmd_keyboard_key, pressed);
	SIZE(koan_cmd_keyboard_modifiers);
	FIELD(koan_cmd_keyboard_modifiers, depressed);
	FIELD(koan_cmd_keyboard_modifiers, latched);
	FIELD(koan_cmd_keyboard_modifiers, locked);
	FIELD(koan_cmd_keyboard_modifiers, group);
	SIZE(koan_cmd_keyboard_focus);
	FIELD(koan_cmd_keyboard_focus, toplevel);
	FIELD(koan_cmd_keyboard_focus, focused);
	SIZE(koan_cmd_window_ready);
	FIELD(koan_cmd_window_ready, toplevel);
	FIELD(koan_cmd_window_ready, window);
	SIZE(koan_cmd_toplevel_close);
	FIELD(koan_cmd_toplevel_close, toplevel);
	SIZE(koan_cmd_toplevel_configure);
	FIELD(koan_cmd_toplevel_configure, toplevel);
	FIELD(koan_cmd_toplevel_configure, width);
	FIELD(koan_cmd_toplevel_configure, height);
	FIELD(koan_cmd_toplevel_configure, maximized);
	FIELD(koan_cmd_toplevel_configure, activated);
	FIELD(koan_cmd_toplevel_configure, fullscreen);
	SIZE(koan_cmd_native_action);
	FIELD(koan_cmd_native_action, window);
	FIELD(koan_cmd_native_action, action);
	FIELD(koan_cmd_native_action, arg);
	SIZE(koan_cmd_test_place);
	FIELD(koan_cmd_test_place, toplevel);
	FIELD(koan_cmd_test_place, x);
	FIELD(koan_cmd_test_place, y);
	SIZE(koan_cmd_test_pointer);
	FIELD(koan_cmd_test_pointer, x);
	FIELD(koan_cmd_test_pointer, y);
	FIELD(koan_cmd_test_pointer, button);
	FIELD(koan_cmd_test_pointer, pressed);
	SIZE(koan_cmd_test_fence);
	FIELD(koan_cmd_test_fence, serial);
	FIELD(koan_cmd_test_fence, parts);
	SIZE(koan_cmd_create_popup);
	FIELD(koan_cmd_create_popup, popup);
	FIELD(koan_cmd_create_popup, toplevel);
	FIELD(koan_cmd_create_popup, x);
	FIELD(koan_cmd_create_popup, y);
	FIELD(koan_cmd_create_popup, width);
	FIELD(koan_cmd_create_popup, height);
	SIZE(koan_cmd_move_popup);
	FIELD(koan_cmd_move_popup, window);
	FIELD(koan_cmd_move_popup, x);
	FIELD(koan_cmd_move_popup, y);
	SIZE(koan_cmd_popup_ready);
	FIELD(koan_cmd_popup_ready, popup);
	FIELD(koan_cmd_popup_ready, window);
	SIZE(koan_cmd_output_mode);
	FIELD(koan_cmd_output_mode, width);
	FIELD(koan_cmd_output_mode, height);
	FIELD(koan_cmd_output_mode, refresh_mhz);
	FIELD(koan_cmd_output_mode, scale);
	SIZE(koan_list);
	FIELD(koan_list, prev);
	FIELD(koan_list, next);
	SIZE(koan_command);
	FIELD(koan_command, type);
	FIELD(koan_command, direction);
	FIELD(koan_command, payload);
	FIELD(koan_command, link);
	FIELD(koan_command, completion_sem);
	SIZE(koan_frame_stats);
	FIELD(koan_frame_stats, allocated);
	FIELD(koan_frame_stats, reused);
	FIELD(koan_frame_stats, cached_bytes);
	FIELD(koan_frame_stats, cached);
	printf("size koan_cmd_payload %zu %zu\n", sizeof(union koan_cmd_payload), _Alignof(union koan_cmd_payload));
	return 0;
}
