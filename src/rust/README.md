# app_server in Rust, and the bindings it stands on

Bindings to libroot, libbe and app_server's own drawing and font code, so
that an app_server written in Rust talks to clients exactly as the C++ one
does (the messaging code on both sides is libbe's own) and draws exactly as
it does (Painter, AGG and FreeType, through app_server's DrawingEngine and
ServerFont).

- **libroot** has a C API, so `libroot-sys` is generated from `OS.h` with
  bindgen.
- **libbe** is C++, so each binding crate has a small C shim
  (`<crate>/shim/*.cpp`) with one `extern "C"` function per member function
  used, compiled against the tree's headers, and a safe Rust type that owns
  the C++ object. Every call goes to libbe; none of its logic is rewritten.

One crate per C++ source file it binds. Crates with no C++ counterpart hold
what those share.

| Crate | Binds | What it is |
|---|---|---|
| `libroot-sys` | `OS.h` | bindgen of ports, areas, semaphores, threads, `write_port_with_caps()`/`read_port_with_caps_etc()`, plus the error codes bindgen leaves out. Feature `link` links libroot. |
| `be-proto` | `ServerProtocol.h`, `ServerProtocolStructs.h`, `link_message.h`, `TypeConstants.h` | bindgen of the `AS_*` opcodes (with `opcode_name()`), the protocol structs, the link framing and the type codes. |
| `be-status` | (none) | `status_t` as a Rust error. |
| `be-wire` | (none) | `ToWire`/`FromWire` for values sent as their bytes; shape and gradient data for the link bindings. |
| `be-build` | (none) | Build helper: compiles a crate's shim with libbe's flags and include path, links libbe when the crate's `link` feature is on. |
| `be-region` | `Region.cpp` | `Region` owns a `BRegion`: include, exclude, intersect, offset, scale, rects, contains. |
| `be-message` | `Message.cpp` | `Message` owns a `BMessage`: `AddData`/`FindData`/`ReplaceData`/`SetData`/`RemoveData`/`RemoveName`, the typed accessors, strings, nested messages, messengers, `GetInfo`/`CountNames`, flatten/unflatten, sending to a port and replying. |
| `be-messenger` | `Messenger.cpp` | `Messenger` owns a `BMessenger`: a target by port/token/team or by signature (through the roster), `IsValid`, sending with or without waiting for the reply. |
| `be-server` | `Server.cpp` | `Server` owns a `BServer` subclass whose `MessageReceived`/`ReadyToRun`/`QuitRequested` call a Rust `Hooks` implementation. Creating one registers its signature with the registrar, as `AppServer` does; `run()` runs the looper. Example: `desktop_server`, answering `AS_GET_DESKTOP` like `AppServer::MessageReceived()`. |
| `as-cxx` | app_server's drawing and font layers | Compiles them as app_server's build does (its source list, include order and `-iquote` directories), with AGG and the libshared pieces they use, into a static library the `as-*` crates link. Windows, views, desktops and applications stay out: they are what the Rust server reimplements. FreeType is the system's. |
| `as-app-font-manager` | `font/AppFontManager.cpp` | Fonts loaded from a file or memory; sets up FreeType as app_server's startup does. |
| `as-global-font-manager` | `font/GlobalFontManager.cpp` | `gFontManager`, the system fonts: `start()`/`stop()` do what `AppServer`'s constructor and destructor do (create it, install it, run its looper, which scans and watches the font directories); default plain/bold/fixed fonts, fonts by family and style, the family list, recent font mappings. Must run before any drawing engine: `Painter` starts with its default font. |
| `as-server-font` | `ServerFont.cpp` | A font at a size: string widths, heights, escapements, bounding box, face, family and style names. |
| `as-drawing-engine` | `drawing/DrawingEngine.cpp` | Locking, clipping, colors, pen, stroke and drawing modes, patterns, transforms; rects, regions, lines, ellipses, arcs, round rects, Béziers, polygons, triangles, shapes, gradients; strings and their widths; copying regions. |
| `as-bitmap-drawing-engine` | `drawing/BitmapDrawingEngine.cpp` | A `DrawingEngine` drawing into its own bitmap (off screen), and its pixels exported. |
| `be-link-sender` | `LinkSender.cpp` | `LinkSender`: messages, flushing, attachments (bytes, values, strings, regions, shapes, gradients, transforms), vref caps. |
| `be-link-receiver` | `LinkReceiver.cpp` | `LinkReceiver`: next message, reply flag, reads of the same kinds, vref caps. |
| `as-system-palette` | `SystemPalette.cpp` | The system color map (binding). |
| `be-interface-defs` | `InterfaceDefs.cpp` | libbe's default UI colors (binding). |
| `as-message-looper` | `MessageLooper.cpp` (port) | app_server's looper: a thread reading link messages from a port and dispatching them under the looper's lock. |
| `as-draw-state` | `DrawState.cpp` (port, begun) | A view's drawing state and its defaults, read from `AS_VIEW_SET_STATE`. |
| `as-view` | `View.cpp` (port, begun) | The view tree (`AS_VIEW_CREATE_ROOT`, `AS_VIEW_CREATE`) and its geometry: where a view lies in its window, and what it covers without its children. |
| `as-window` | `Window.cpp` (port, begun) | A window's frame, look, feel, flags, show level and size limits (the C++ defaults while there is no decorator), its top view; its update sessions (pending and current regions, whether `_UPDATE_` was requested, whether the client is inside `AS_BEGIN_UPDATE`); and `DesktopWindows`, what a window asks of its desktop. |
| `as-server-window` | `ServerWindow.cpp` (port, begun) | One window's port (named after its title) and thread; the first reply (`B_OK`, port, frame, size limits); views, the current view, its state and colors; `AS_SHOW_OR_HIDE_WINDOW`; updates (`AS_ENABLE_UPDATES`/`AS_DISABLE_UPDATES`, `_UPDATE_` sent to the client for what was exposed, `AS_BEGIN_UPDATE` answered with the views and their rects, `AS_END_UPDATE`, drawing kept out of the pending region and, inside an update, to the current one); filled and stroked rects and lines, clipped to the view and the window's visible region; `B_OK` to `AS_DELETE_WINDOW`; `B_ERROR` to the requests not handled yet that wait for a reply. |
| `as-server-app` | `ServerApp.cpp` (port, begun) | One application's server side: its port (`a<TEAM:LEAF>`, owned by the client's team), the first reply (`B_OK`, that port, the shared area, the server's team), `AS_CREATE_WINDOW`, `AS_DELETE_APP` to the desktop when the client goes. Other requests get `B_ERROR` if the client waits, as the C++ ServerApp answers codes it does not know. |
| `as-desktop` | `Desktop.cpp` (port, begun) | A user's desktop: its port (`d:UID:SCREEN`), the read-only memory it shares with its applications (system color map, default colors, device scale, dark mode), `AS_CREATE_APP` and `AS_DELETE_APP`; its windows (front to back, visible regions, clearing what a change exposes with the desktop and view colors) and the frame buffer they draw into: an off-screen bitmap until there are screens (`VOS_RUST_AS_SCREEN`, 1024x768 by default), written out as a PPM after each change when `VOS_RUST_AS_DUMP` names a file. |
| `app-server` | `AppServer.cpp` (port) | The server: `AS_GET_DESKTOP` with the C++ checks (protocol version, sender uid), a desktop per user; the `app_server` binary registers as a `BServer` after starting `gFontManager`. Examples: `connect`, a client doing what `BApplication::_ConnectToServer()` does; `window`, a client drawing in two windows as `BWindow` and `BView` do; `update`, a client that draws only when asked through `_UPDATE_`. |
| `be-host` | (tests only) | libbe's own sources (the bound files and what they need) built over an in-memory fake kernel (ports whose reads block and time out like the kernel's, areas, semaphores, libroot's user mutex), standing in for libbe.so and libroot.so so the bindings can be tested on the build host. What libbe or the storage kit would do that the tests never reach aborts with a message. |

## Building and testing

```bash
cd src/rust && cargo test --workspace
```

or through CMake, with `-DVOS_BUILD_RUST=ON` on the tree, or on its own:

```bash
cmake -S src/rust -B build-rust && cmake --build build-rust && ctest --test-dir build-rust
```

Needs cargo, a C++ compiler and libclang (bindgen reads the tree's
headers). The build container has neither cargo nor libclang yet, so
`VOS_BUILD_RUST` is off by default.

On a target, enable the binding crates' `link` feature (it enables their
dependencies' and libroot-sys's too) so the binary links libbe.so and
libroot.so; `VOS_LIBBE_DIR` and `VOS_LIBROOT_DIR` point the linker at them.
On the build host, tests link `be-host` instead.

Tests that need more than be-host provides live in their crates and are
compiled only with `link`, to run on a target:

```bash
cargo test -p as-bitmap-drawing-engine -p as-global-font-manager --features as-bitmap-drawing-engine/link,as-global-font-manager/link
```

## Running on a target (the ISO in QEMU)

The binaries must be built against the image's libraries, not the build
host's (its glibc and libstdc++ are newer than Debian trixie's): build them
in the project's container, which has cargo and libclang, and link the
image's own libbe.so and libroot.so from the baked chroot:

```bash
CH=/vitruvian/generated.release/image_tree/chroot.baked-YYYYMMDD
podman run --rm --network host -v "$PWD":/vitruvian:z -w /vitruvian/src/rust \
    -e CARGO_HOME=/vitruvian/generated.release/cargo-home \
    -e CARGO_TARGET_DIR=/vitruvian/generated.release/rust-target \
    -e VOS_LIBBE_DIR=$CH/usr/lib -e VOS_LIBROOT_DIR=$CH/usr/lib \
    -e "RUSTFLAGS=-C link-arg=-Wl,-rpath-link,$CH/usr/lib:$CH/usr/lib/x86_64-linux-gnu" \
    localhost/airos-haiku-master_build \
    cargo test --no-run -p as-bitmap-drawing-engine -p as-global-font-manager \
        --features as-bitmap-drawing-engine/link,as-global-font-manager/link
```

Then boot the ISO with `docker/debug/qemu-headless.sh` (with
`VOS_VM_SHARED` pointing at a directory holding the binaries), get a root
shell with `docker/debug/vm-shell.sh`, mount the share
(`mount -t 9p -o trans=virtio,version=9p2000.L host_shared /mnt/host_shared`)
and run them.

Run so far (2026-12-01, the 2026-11-30 ISO): the Rust `app_server`
under a test signature, beside the C++ one, with the `connect` example as
its client (registration, `AS_GET_DESKTOP`, `AS_CREATE_APP`, the shared
memory mapped and read, `B_ERROR` for a request not handled yet, the
client quitting), and the `window` example drawing in two overlapping
windows, checked in the dumped frame buffer (desktop color, view colors,
fills and lines in the right views, the front window covering the back one,
drawing under it clipped), and the `update` example: `_UPDATE_` for each window once shown, `AS_BEGIN_UPDATE` giving the views and their rects, and, once the front window was hidden, an `_UPDATE_` for just the rect it had covered (150,180 to 299,249), redrawn by the client and checked in the frame buffer; the font-manager test, the
three drawing tests (shapes, clipping and gradients, text measured and
drawn), and `desktop_server` with `desktop_client`: the server registers
with the registrar and shows in `roster`; the client finds it by signature,
sends `AS_GET_DESKTOP` and gets the desktop port back, or `B_ERROR` for a
wrong protocol version, as from `AppServer`.

## libbe behaviour worth knowing

- A region goes over the link as `BRegion` stores it: rects with exclusive
  `right`/`bottom`, unlike the inclusive ones `RectAtInt()` and
  `FrameInt()` return (and `Region::rects()` gives).
- `ReadGradient()` reports `B_ERROR` for a gradient of `TYPE_NONE`, though
  `AttachGradient()` sends it; `ReadShape()` reports success whatever it
  read; a `BShape` with no ops drops its points.
- `AddMessenger()` puts 12 bytes of uninitialized stack on the wire: it
  takes the `BMessenger` by value and the copy constructor leaves the
  reserved bytes unset. `Message::add_messenger()` adds the same field with
  those bytes zeroed.
- `BMessage::Flatten()` is const but writes the header, so `Message` is
  `Send` but not `Sync`.
- `BRect` and `BPoint` have user-defined copy constructors, so the C++ ABI
  passes them by hidden reference: the shims take them by pointer. Every
  type a shim passes by value is checked at compile time to have a trivial
  copy constructor and destructor (`rgb_color` has a user `operator=`,
  which does not matter).
- A font added from memory is opened from the data handed to its style
  afterwards (`SetFontData()`, as `ServerApp` does); the style owns that
  `malloc()`ed copy.
- Quitting `gFontManager` shuts FreeType down while the static `FontCache`
  still holds faces, which it closes at process exit: app_server's own
  test-mode shutdown has the same order, and the process crashes on its
  way out.
- `handle_reply()` (the synchronous `SendMessage()`) calls
  `VRefCache::AdoptCaps()` for every reply, with caps or without.
- A message whose sender waits for a reply sends `B_NO_REPLY` when it is
  deleted unanswered.

## Not done yet

- The binding tests in be-host (link, message, messenger, region) run on
  the build host only; on a target they would need their own versions over
  real ports.
- The screen's drawing engine and hardware interfaces (DRM/KMS, fbdev),
  `ServerBitmap`/`DrawBitmap`, and `BShape`/`BGradient` themselves (the
  link and drawing bindings pass their data; the shims build the C++
  objects).
- FreeType could later give way to skrifa (Rust): that means rewriting
  app_server's FreeType users (FontEngine, FontCacheEntry, FontStyle,
  the font managers, ColorGlyphRenderer, OpenTypeLigatures, AGG's font
  adapter) on it, compared glyph by glyph against FreeType's output.
- Windows: decorators; moving, resizing, activation, workspaces; text and the
  other drawing calls; view scrolling and user clipping.
- ServerApp's other requests (fonts, colors, cursors, screens, bitmaps).
  A real `BApplication` asks for several right after connecting, so it
  cannot use the Rust server yet.
- Screens and input.
