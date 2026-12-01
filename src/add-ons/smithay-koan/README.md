# smithay-koan

Koan's Wayland server on Smithay, inside app_server. Design:
[ARCHITECTURE.md](ARCHITECTURE.md); milestone M14 in the tree's
`PORTING.md`.

## Status

| Part | State |
|---|---|
| Workspace, Smithay at `840be4e6` in `third_party/smithay` | done |
| C headers (`include/koan_*.h`) | done; `koan_server.h` and `koan_adapter.h` are declared, not implemented |
| Command queue (`queue.rs`), frame pool (`frame.rs`), their C functions (`ffi.rs`) | done, tested |
| Server, adapter, composition, output | not started |
| `VOS_WITH_SMITHAY_KOAN`, app_server's Wayland bridge | not started |

Tests (2026-12-01, host and the `airos-haiku-master_build` container,
Rust 1.99.1): 5 unit tests (queue order and directions, string copies,
frame replacement, wake pipe, frame reuse), `abi_layout` (size, alignment
and every field offset of the 26 structs and the payload union, C compiler
against the Rust types; fails when two fields are swapped) and `c_queue`
(a C program uses the queue and frame pool through the headers, linked
against `libsmithay_koan.a`).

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
