//! Raw bindings to `<OS.h>`: ports, areas, semaphores, threads and the
//! air/OS port capability calls (`write_port_with_caps`,
//! `read_port_with_caps_etc`).
//!
//! Generated at build time from `headers/os/kernel/OS.h`. Enable the `link`
//! feature to link libroot.so; without it the declarations are present but
//! nothing is linked, which is what host-side tests want.

#![no_std]
#![allow(non_upper_case_globals, non_camel_case_types, non_snake_case)]
#![allow(clippy::all)]

include!(concat!(env!("OUT_DIR"), "/os.rs"));

// Macros bindgen cannot evaluate (they are casts, not literals).

/// `B_OK` is `((int)0)` in Errors.h.
pub const B_OK: status_t = 0;

extern "C" {
	/// Private syscall from `<syscalls.h>`; LinkSender uses it to hand an
	/// area holding a large attachment to the receiving team.
	pub fn _kern_transfer_area(
		area: area_id,
		_address: *mut *mut core::ffi::c_void,
		addressSpec: uint32,
		target: team_id,
	) -> area_id;
}
