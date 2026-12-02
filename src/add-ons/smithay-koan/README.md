# smithay-koan

Koan's Wayland server on Smithay, inside app_server. Design:
[ARCHITECTURE.md](ARCHITECTURE.md); milestone M14 in the tree's
`PORTING.md`.

## Status

| Part | State |
|---|---|
| Workspace, Smithay at `840be4e6` in `third_party/smithay` | done |
| C headers (`include/koan_*.h`) | done |
| Command queue (`queue.rs`), frame pool (`frame.rs`), their C functions (`ffi.rs`) | done, tested |
| Server, adapter, composition, output (`server.rs`, `adapter.rs`, `compose.rs`, `backend.rs`) | done, tested with wayland-client and GTK 4 on the host |
| `VOS_WITH_SMITHAY_KOAN`, app_server's Wayland bridge (`src/servers/app/WaylandWindow.cpp`) | done; checked in QEMU with `wl_probe` and GTK 3 (PORTING.md M14) |

Tests (2026-12-01, host and the `airos-haiku-master_build` container,
Rust 1.99.1): 5 unit tests (queue order and directions, string copies,
frame replacement, wake pipe, frame reuse), `abi_layout` (size, alignment
and every field offset of the 26 structs and the payload union, C compiler
against the Rust types; fails when two fields are swapped) and `c_queue`
(a C program uses the queue and frame pool through the headers, linked
against `libsmithay_koan.a`).

Wayland client tests (`tests/wayland.rs`, a real wayland-client client and
a stand-in for app_server answering through the queue): a toplevel becomes a
window with its title, pid and pixels; subsurfaces composed into the frame;
frame callbacks; pointer, button and keys reach the client; app_server's
configure and close; state requests; popups as windows (position, pixels,
unmap); output scale 2 (frame 2x, `preferred_buffer_scale`); disconnect
destroys the window and the server goes on.

`examples/wl_probe.rs` is a client that can only use Wayland (it links libc
alone): it opens a window, draws an animated pattern and prints every
configure, frame, pointer and key event. Built in the build image, it runs in
the OS to check app_server's server.

`examples/koan_host.rs` runs the server with a stand-in that answers at once
and can write frames to disk. GNOME Calculator (GTK 4, `GDK_BACKEND=wayland`,
no `DISPLAY`) maps, titles and draws through it, at 100% and at 150%
(rendered by the client at 1.5 through `wp_fractional_scale_v1`).

## Known issues

- Fractional output scales upscale clients that do not use
  `wp_fractional_scale_v1` with a bilinear filter, and Smithay's pixman
  renderer samples outside a texture as transparent: such windows get a
  half-transparent 1-pixel edge. Whole-number scales use nearest and are
  exact.
- Not ported yet from wlroots-koan: `koan_test_v1`, move and resize
  requests, the native keyboard layout, clipboard and drag and drop with
  native windows, cursor images, dmabuf (clients fall back to shared
  memory).

## Build and test

Needs cargo, a C compiler, and for later steps libxkbcommon and pixman-1
development files. Before every commit (yserver's rules):

```sh
cargo +nightly fmt -- --check
cargo clippy --all-targets -- -D warnings
cargo test --all-targets --locked
```

Nightly is only for rustfmt: `rustup toolchain install nightly --profile
minimal -c rustfmt`.
