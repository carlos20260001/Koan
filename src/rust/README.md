# Rust crates for the app_server port

The first step of an app_server written in Rust that talks to libbe exactly
as the C++ one does. libbe stays as it is; what has to match is what goes
over the ports.

One crate per C++ source file it ports. Crates with no C++ counterpart
hold what those share.

| Crate | Ports | What it is |
|---|---|---|
| `libroot-sys` | `OS.h` | bindgen of ports, areas, semaphores, threads, `write_port_with_caps()`/`read_port_with_caps_etc()`. Feature `link` links libroot. |
| `be-proto` | `ServerProtocol.h`, `ServerProtocolStructs.h`, `link_message.h` | The `AS_*` opcodes (with `opcode_name()`), the protocol structs and the link framing, generated from the headers at build time. |
| `be-kernel` | (none) | Ports and areas behind a `Kernel` trait: `OsKernel` (feature `os`) calls libroot, `MemKernel` keeps them in memory. The shared `status_t` error type. |
| `be-wire` | (none) | `ToWire`/`FromWire` for values sent as their bytes, and the data of regions, shapes, gradients and affine transforms. |
| `be-link-sender` | `LinkSender.cpp` | Same batching, watermark, buffer sizes, area hand-off for attachments of 64 KiB or more, vref caps, and encodings of strings, regions, shapes, gradients and transforms. |
| `be-link-receiver` | `LinkReceiver.cpp` | The other side, with the same error rules. |
| `be-link-compat` | (tests only) | Builds libbe's own `LinkSender.cpp`, `LinkReceiver.cpp` and the region, shape and gradient sources over an in-memory fake kernel, then runs the same calls through C++ and Rust: same statuses, same port bytes and caps, and each receiver decodes the other sender's messages. Includes 300 random scripts. |

## Building and testing

```bash
cd src/rust && cargo test --workspace
```

or through CMake, with `-DVOS_BUILD_RUST=ON` on the tree, or on its own:

```bash
cmake -S src/rust -B build-rust && cmake --build build-rust && ctest --test-dir build-rust
```

Needs cargo and libclang (bindgen reads the tree's headers). The build
container has neither yet, so `VOS_BUILD_RUST` is off by default.

## Wire details worth knowing

- A region goes out as `BRegion` stores it: rects with exclusive
  `right`/`bottom`, and an empty region's bounds are (0, 0, 0, 0), not the
  inclusive values `RectAtInt()`/`FrameInt()` return.
- A string longer than 4096 bytes attached without an explicit length is
  sent empty.
- `ReadGradient()` reports `B_ERROR` for `TYPE_NONE`, though the sender
  sends it.

## Where the Rust receiver is stricter than the C++ one

- `read_region()` fails on a negative count (C++ returns a region with
  that count).
- `read_shape()` returns the read error (C++ always reports `B_OK`).
- Structs with a `bool` member read any non-zero byte as `true` instead of
  making an invalid `bool`.

## Not done yet

- `BMessage` flattening: the client's first `AS_GET_DESKTOP` arrives as a
  `BMessage` through a `BMessenger`, and the server has to be a registered
  application to get it.
- The server itself: `ServerApp`/`ServerWindow` dispatch on top of
  `be-link`, with AGG and FreeType kept as C/C++ dependencies.
- Running against Nexus ports on a target: everything here is tested on the
  build host with the fake kernel.
