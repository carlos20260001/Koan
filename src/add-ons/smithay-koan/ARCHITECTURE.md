# smithay-koan architecture

Date: 2026-11-30. Status: the command queue, the frame pool and the C
headers are built and tested; the server and adapter are not written yet
(README.md, PORTING.md M14).

smithay-koan is Koan's Wayland server built on [Smithay] instead of
wlroots. It keeps the architecture of wlroots-koan (Koan `master`,
`src/add-ons/wlroots-koan`): a protocol library used as is, a thin Koan
layer that turns xdg surfaces into native windows, and a command queue
between the Wayland thread and the thread that owns those windows. The Rust
code follows yserver's coding rules (`3rdparty/yserver`, see
[Coding guidelines](#coding-guidelines)).

[Smithay]: https://github.com/Smithay/smithay

## What is kept from wlroots-koan

| Rule | wlroots-koan | smithay-koan |
|---|---|---|
| Transport | Unix socket, `wl_display_add_socket_auto()` | Unix socket, Smithay `ListeningSocketSource` (`wayland-N` in `XDG_RUNTIME_DIR`) |
| Clients | many, each its own `wl_client` | same |
| Protocol | wlroots, sources verbatim | Smithay, sources verbatim at a pinned commit |
| Koan layer | `server/koan_server.c`, `koan_adapter.c`, `backend/koan/` | the same three parts, in Rust |
| Compositing | the native side composes; one frame per window | same; the frame is made with Smithay's pixman renderer |
| No second compositor | wlroots manages surfaces only | Smithay manages surfaces only (no `Space`, no output rendering) |
| Threads | Wayland dispatch thread + native thread, `koan_queue` | same, same queue |
| Handles | `wlr_xdg_toplevel *` crosses the queue as a key only | an opaque key, never dereferenced on the native side |
| Pixels | Koan-owned copies (`koan_frame`), never client buffers | same |

## Layers

```
Wayland clients
      |  Unix domain socket (wayland-N)
      v
+--------------------------------------------+
| Smithay (third_party/smithay, verbatim)    |
|  wayland-server (pure Rust backend),       |
|  compositor, subcompositor, xdg-shell, shm,|
|  seat, data device, viewporter, fractional |
|  scale, xdg/kde decoration, xdg-output     |
+--------------------------------------------+
      |  handler traits (CompositorHandler,
      |  XdgShellHandler, SeatHandler, ...)
      v
+--------------------------------------------+
| Koan layer (crates/smithay-koan)           |
|  server   event loop, globals, input,      |
|           frame callbacks                  |
|  adapter  toplevel/popup records, compose, |
|           configure answers                |
|  backend  the one Koan wl_output           |
|  queue    koan_queue, koan_frame           |
+--------------------------------------------+
      |  koan_window_callbacks / koan_queue
      |  (C interface, include/koan_*.h)
      v
+--------------------------------------------+
| app_server: WaylandWindowBridge (C++)      |
|  native Windows, decorations, stacking,    |
|  focus, input from EventDispatcher         |
+--------------------------------------------+
      v
   display (DRM/KMS)
```

## Where the native side runs (decision D1: inside app_server)

Decided 2026-11-30: inside app_server, as wlroots-koan. app_server's
Wayland bridge (`WaylandWindowBridge`, ported from Koan's
`src/servers/app/WaylandWindow.{h,cpp}`) registers the window callbacks,
starts the dispatch thread, drains the queue on app_server's thread and
makes the native `Window`s, with decorations, stacking and focus as for
any other window. It is compiled only with `VOS_WITH_SMITHAY_KOAN`.

This replaces PORTING.md M12's "Not wanted: a Wayland server in
app_server" for smithay-koan. Considered and not taken: a separate
`wayland_host` program like `x_host`, and a rootless server speaking
x_host's `HostProtocol.h` as yserver does.

## Threads and ownership

- **Wayland thread** (created by app_server's bridge, runs
  `koan_server_run()`):
  owns the calloop `EventLoop`, the `Display`, every Smithay state object,
  the pixman renderer and the adapter's records. Smithay types are not
  `Send`; they are made on this thread, at its first `koan_server_run()` or
  `koan_server_dispatch()`, and dropped there when the loop ends.
- **app_server thread**: owns windows and bitmaps. It reaches the Wayland side
  only through `koan_queue_push()` (input, configures, `WINDOW_READY`,
  `OUTPUT_MODE`); the wake pipe is a calloop source, so a push wakes the
  loop.
- Before the loop exists, `koan_server_create()` and
  `koan_server_add_socket()` only build `Send` things: the queue and the
  bound listening socket, kept in a process-wide `Mutex`.
- `koan_server_terminate()` (any thread) stops the loop through calloop's
  `LoopSignal`; it replaces wlroots-koan's call to `wl_display_terminate()`.
- Callbacks into C run with no Koan lock held and no `RefCell` borrowed.
  What a callback may read back (title, app id, pid) comes from a separate
  table (`koan_toplevel_get_*()`), so a callback that calls into the library
  cannot hit a borrow conflict.

## Interface to the native side

The C headers are wlroots-koan's, so the native side's code is the same
for either server:

- `koan_queue.h`: same commands (`KOAN_CMD_*`, values unchanged), same
  payload structs, same `struct koan_command` layout. Push copies strings
  with `strdup`, a newer `SET_BUFFER` replaces the same window's queued
  one, drains are per direction and in order.
- `koan_frame.h`: same pool; a 64-byte header holds each buffer's size.
- `koan_adapter.h`: `struct koan_window_callbacks` unchanged; only the
  functions the native side calls are public (`set_window_callbacks`,
  `drain_commands`, `get_wake_fd`, `queue`).
- `koan_server.h`: create, add socket, start, run, dispatch, get fd, set
  output dimensions, output scale, destroy.

Differences, all forced by not having libwayland or wlroots structures:

| wlroots-koan | smithay-koan |
|---|---|
| `struct wl_display *` is libwayland's | opaque handle of the same name (`koan_types.h`) |
| `wl_display_terminate()` | `koan_server_terminate()` |
| `koan_server_get_event_loop()` | removed; `koan_server_get_fd()` is calloop's epoll fd |
| bridge reads `toplevel->title`, `->app_id`, credentials | `koan_toplevel_get_title/app_id/pid()` |
| `struct wl_list link` in `koan_command` | `struct koan_list` with the same layout |
| `koan_adapter_init()`, `_toplevel_*()`, `_popup_*()`, `_window_box()` | internal |

The layout of every struct is checked by a test that compiles a C file
with `offsetof`/`sizeof` and compares it with the Rust definitions.

## Surface lifecycle

Smithay replaces wlroots' signals with handler traits; the behaviour is
wlroots-koan's:

| Event | Smithay entry point | Koan action |
|---|---|---|
| new toplevel | `XdgShellHandler::new_toplevel` | record + key; no window yet |
| initial commit | `CompositorHandler::commit`, initial configure not sent | server-side decoration mode, configure 0x0 (client picks its size) |
| first commit with a buffer | `commit`, root has a buffer | `create_window(width, height)` from the window geometry; frame kept until `WINDOW_READY` |
| later commits | `commit` (not for synchronized subsurfaces) | compose if the tree's signature changed; `set_buffer` |
| buffer removed | `commit`, root has no buffer | `set_visibility(false)`; a remap shows the same window |
| destroy | `XdgShellHandler::toplevel_destroyed` | `destroy_window`, or an orphan key if creation is still pending |
| title / app id | `title_changed`, `app_id_changed` | `set_title`; table update |
| maximize / fullscreen | `maximize_request` ... `unfullscreen_request` | `request_state`, deferred while creation is pending; `TOPLEVEL_CONFIGURE` answers with a configure even when the state is kept |
| minimize | `minimize_request` | `request_minimize` |
| close button | `KOAN_CMD_TOPLEVEL_CLOSE` | `ToplevelSurface::send_close()` |

**Keys.** A key is a counter value never reused, not an address. That
makes the orphan rule simpler than wlroots-koan's (no address reuse to
order around): a `WINDOW_READY` for a dead key destroys the window.

**Window box.** `desktop::Window::geometry()`: the xdg window geometry
clamped to the surface tree. Pointer positions from the native side are
relative to its origin.

**Composing.** One frame per window at the output scale:
`render_elements_from_surface_tree()` for the root (subsurfaces, viewports,
buffer scale and transforms come from Smithay), drawn with
`draw_render_elements()` by `PixmanRenderer` into a pixman image over a
`koan_frame_alloc()` buffer, ARGB8888 premultiplied. Width and height are
the box times the scale, rounded. The acked size sent with the frame is the
size of the configure the client acked
(`ToplevelSurface::with_committed_state()`).

**Change detection.** Like wlroots-koan's `tree_signature()`: FNV-1a over
the box, the scale and, per surface in stacking order, its position,
sizes, viewport source and `RendererSurfaceState::current_commit()`. The
commit counter covers new pixels, so a commit without new pixels and
without a layout change composes nothing.

**Popups.** Tracked with `desktop::PopupManager`. On the first mapped
commit, `create_popup` with the position from `popups_for_surface()`
(relative to the toplevel's window geometry, the same space as pointer
positions); pixels through `set_buffer` with the popup's window; `move_popup`
on reposition; unmapped or destroyed → `destroy_window`. Grabs are not
Smithay pointer grabs (input arrives per native window): a grabbing popup
gets the keyboard when it maps and hands it back when it unmaps, and
`DISMISS_POPUPS` or a deactivating configure sends `popup_done`.

**Frame callbacks.** Answered from a calloop timer at the output's refresh
interval after the tree was presented (`send_frames_surface_tree`), never
inside the commit: clients that ask for a frame from every callback would
spin otherwise.

## Input

From queue commands, on the Wayland thread, through Smithay's `Seat`
(one pointer, one keyboard with the XKB defaults, repeat 25/s after 600 ms):

- motion: window box origin + position, hit-test with
  `Window::surface_under(.., WindowSurfaceType::ALL)` (popups included),
  `PointerHandle::motion`. Each window is its own coordinate space; the
  implicit grab is Smithay's click grab.
- leave, button, axis (15 units and 120 v120 per wheel click): only when
  the pointer focus is in that toplevel's tree.
- keys: evdev code + 8 as the XKB keycode, `KeyboardHandle::input`;
  focus follows `KEYBOARD_FOCUS` unless a menu of the window has it.

## Output

`backend`: one Smithay `Output` ("Koan-1") with a `wl_output` and
xdg-output global. `KOAN_CMD_OUTPUT_MODE` (or
`koan_server_set_output_dimensions()` before the loop) sets mode, refresh
and a fractional scale. Clients get `wl_output.scale` rounded up,
`preferred_buffer_scale` and `wp_fractional_scale_v1` with the exact
value (`output_update` and `with_fractional_scale` at presentation). A
scale change recomposes every mapped window.

## Not in the first version

Carried over from wlroots-koan when its native side needs them:
`koan_test_v1` (WLCS test control), `request_move`/`request_resize`
(wlroots-koan logs them too), keyboard layout from the native keymap,
clipboard to the native clipboard, cursor images, dmabuf/GPU buffers
(shm only; the pixman renderer imports shm and single-pixel buffers).

## Source layout

```
src/add-ons/smithay-koan/
  ARCHITECTURE.md        this file
  README.md, AGENTS.md   status, how to build and test
  Cargo.toml             workspace (members: crates/*), lints, profiles
  Cargo.lock             committed; builds use --locked
  rust-toolchain.toml    stable, as yserver (the build image pins 1.99.1)
  rustfmt.toml           yserver's
  CMakeLists.txt         drives cargo; target smithay_koan + include dir
  include/               koan_types.h, koan_server.h, koan_adapter.h,
                         koan_queue.h, koan_frame.h
  crates/smithay-koan/   the Koan layer
    src/lib.rs
    src/server.rs        event loop, globals, handler impls, input
    src/adapter.rs       records, lifecycle, popups, commands
    src/compose.rs       pixman composition, signatures
    src/backend.rs       the Koan output
    src/queue.rs         koan_queue
    src/frame.rs         koan_frame
    src/ffi.rs           every extern "C" function, nothing else
    tests/               wayland-client tests, C layout test, C queue
                         program (tests/c/)
  third_party/smithay/   Smithay at the pinned commit, verbatim
  vendor/                (open decision 1) crates.io dependencies for
                         offline builds, as in yserver's koan branch
```

Smithay pin: `840be4e6db402d2c3d92e624955e805a68604454` (master,
2026-11-29, version 0.7.0, MSRV 1.88). Features: `wayland_frontend`,
`desktop`, `renderer_pixman`, without defaults: no DRM, GBM, libinput,
EGL, Vulkan, winit, X11 or Xwayland. Native libraries: libxkbcommon and
pixman-1 only; wayland-server is the pure Rust backend, so no libwayland.

Build switch: `VOS_WITH_SMITHAY_KOAN` (default `OFF`), like
`VOS_WITH_YSERVER`; CMake runs `cargo build --release --locked` and
imports the static library, as `src/rust/CMakeLists.txt` does.

## Coding guidelines

From yserver (`3rdparty/yserver`: AGENTS.md, CONTRIBUTING.md, Cargo.toml,
rustfmt.toml):

- Edition 2024, stable toolchain pinned in `rust-toolchain.toml`; nightly
  only for formatting.
- Before every commit, as yserver's CI:
  `cargo +nightly fmt -- --check`,
  `cargo clippy --all-targets -- -D warnings`,
  `cargo test --all-targets --locked`. Regular clippy, not pedantic.
- `rustfmt.toml`: `unstable_features = true`,
  `imports_granularity = "Crate"`.
- Workspace lints: `wildcard_imports = "warn"` (explicit imports;
  `use super::*` in test modules is fine). Allow a lint only at workspace
  level with a comment saying why, as yserver does.
- Crates: shared versions in `[workspace.dependencies]`, members use
  `.workspace = true` and `[lints] workspace = true`.
- Logging with `log` (`log::info!` ...), errors with `thiserror`; no
  `unwrap()` on anything a client controls.
- Module doc comments (`//!`) say what the module is for; comments say
  why, not what.
- `unsafe` only in `ffi.rs`, `queue.rs` and `frame.rs` (raw C memory),
  each block small.
- Portability as yserver: Linux glibc and musl; watch libc-isms.
- `[profile.release] debug = true`, for perf.
- Design specs in `docs/superpowers/specs/`, plans in
  `docs/superpowers/plans/` (dated file names), kept up to date with the
  code; a status file with evidence, not assumptions.
- Tests prove behaviour against a real client: `wayland-client` tests
  connect to the server over its socket (configure, map, subsurface
  composition, frame callbacks, popups, input, disconnect), and a C test
  links the static library and drives the queue through the headers.
  Every fixed bug gets a test that fails on the old code.

## Open decisions

1. Whether `vendor/` holds the crates.io dependencies in this tree or the
   build image keeps a cargo cache (yserver's fork vendors them). Vendored
   with `cargo vendor-filterer` for x86_64 and aarch64 Linux they are
   70 MB, so they are not committed yet: `Cargo.lock` pins every version
   and builds use `--locked`, as `src/rust` does.
2. Which of the "not in the first version" items the native side needs
   first.
