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
| `be-message` | `Message.cpp` | `BMessage`: fields kept as the C++ class keeps them (header, hash-chained field headers, one data buffer), the typed `Add`/`Find`/`Replace`/`Set` calls, `GetInfo`/`CountNames`, flatten/unflatten with the same validation, and sending to a port (`kPortMessageCode`, reply address, pass-by-area for more than ten pages of data). |
| `be-link-compat` | (tests only) | Builds libbe's own `LinkSender.cpp`, `LinkReceiver.cpp`, `Message.cpp` and what they need over an in-memory fake kernel, then runs the same calls through C++ and Rust. Link: same statuses, same port bytes and caps, each receiver decodes the other sender's messages, 300 random scripts. Message: same status for every call and same flattened bytes after every call, same answers to every query, each side unflattens the other's bytes, both judge 3000 corrupted buffers alike, sent messages are the same port messages, 200 random scripts. |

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
- A field name hashes as signed `char`s: bytes from 0x80 up are
  sign-extended (`_HashName()`), which decides the hash chains of
  non-ASCII names.
- `AddMessenger()` puts 12 bytes of uninitialized stack on the wire: it
  takes the `BMessenger` by value and the copy constructor leaves the
  reserved bytes unset. be-message sends zeroes; receivers ignore them.

## Where the Rust side differs from the C++ one

- `read_region()` fails on a negative count (C++ returns a region with
  that count).
- `read_shape()` returns the read error (C++ always reports `B_OK`).
- Structs with a `bool` member read any non-zero byte as `true` instead of
  making an invalid `bool`.
- A message passed by area is copied out of the area, which is then
  deleted; the C++ one maps it and keeps its id in the header until it
  is written to, so flattening it again gives a different `message_area`.

## Not done yet

- In `be-message`: the other flattened formats (R5, Dano, byte-swapped;
  `MessageAdapter.cpp`), `KMessage` replies, specifiers, local delivery
  into a looper of the same team, and vref caps for `B_REF_TYPE`/
  `B_NODE_REF_TYPE` fields (tested only as on a system without a vref
  device; a message that owns vrefs is refused by `send()`).
- Registration with the registrar, so that a client's first
  `AS_GET_DESKTOP` (a `BMessage` through a `BMessenger`) reaches the
  server.
- `BRegion` arithmetic, the drawing and font facade over AGG and
  FreeType, and the server itself.
- Running against Nexus ports on a target: everything here is tested on the
  build host with the fake kernel.
