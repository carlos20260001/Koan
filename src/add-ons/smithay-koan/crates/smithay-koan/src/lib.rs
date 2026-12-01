//! Koan's Wayland server on Smithay (`ARCHITECTURE.md`).
//!
//! Smithay speaks the Wayland protocol; this crate is the Koan layer that
//! turns xdg surfaces into app_server windows through the C interface in
//! `include/`.

pub mod adapter;
pub mod backend;
pub mod compose;
pub mod ffi;
pub mod frame;
pub mod queue;
pub mod server;
