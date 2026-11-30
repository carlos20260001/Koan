# Rust bindings for an app_server in Rust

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
- `handle_reply()` (the synchronous `SendMessage()`) calls
  `VRefCache::AdoptCaps()` for every reply, with caps or without.
- A message whose sender waits for a reply sends `B_NO_REPLY` when it is
  deleted unanswered.

## Not done yet

- The drawing and font-manager tests have not run: they need
  `gFontManager`, a `BLooper` that scans the system font directories
  through the storage kit and node monitoring, which be-host does not
  provide (bringing those up on the build host means libbe's storage and
  looper sources over libroot2's Linux `fs/` layer, and threads in the
  fake kernel). They are type-checked; running them needs a target.
- `be-server` has not run: `BApplication` needs the registrar, the launch
  daemon and the storage kit, which be-host does not provide, so its shim
  is only checked to compile against the real headers. Registration and the
  `desktop_server` example need a target.
- The screen's drawing engine and hardware interfaces (DRM/KMS, fbdev),
  `ServerBitmap`/`DrawBitmap`, and `BShape`/`BGradient` themselves (the
  link and drawing bindings pass their data; the shims build the C++
  objects).
- FreeType could later give way to skrifa (Rust): that means rewriting
  app_server's FreeType users (FontEngine, FontCacheEntry, FontStyle,
  the font managers, ColorGlyphRenderer, OpenTypeLigatures, AGG's font
  adapter) on it, compared glyph by glyph against FreeType's output.
- Linking against libbe.so and running on a target with Nexus ports: so
  far everything runs on the build host, over be-host's fake kernel.
