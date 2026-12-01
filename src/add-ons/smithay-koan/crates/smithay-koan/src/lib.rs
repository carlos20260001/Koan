//! Koan's Wayland server on Smithay (`ARCHITECTURE.md`).
//!
//! Smithay speaks the Wayland protocol; this crate is the Koan layer that
//! turns xdg surfaces into app_server windows through the C interface in
//! `include/`. Built so far: the command queue and the frame pool.

pub mod ffi;
pub mod frame;
pub mod queue;
