//! The app_server protocol, generated from the headers libbe is built with.
//!
//! - [`opcodes`]: the `AS_*` message codes of `ServerProtocol.h`. Their
//!   numeric values are the wire format, so they are never written by hand.
//! - [`wire`]: the structs of `ServerProtocolStructs.h` and the link framing
//!   of `src/kits/app/link_message.h` (`message_header`, `kLinkCode`,
//!   buffer sizes, `kNeedsReply`).

#![no_std]

pub mod opcodes {
	include!(concat!(env!("OUT_DIR"), "/opcodes.rs"));
}

#[allow(non_upper_case_globals, non_camel_case_types, non_snake_case)]
#[allow(clippy::all)]
pub mod wire {
	include!(concat!(env!("OUT_DIR"), "/protocol.rs"));
}

pub use opcodes::*;

#[cfg(test)]
mod tests {
	use super::*;

	#[test]
	fn opcodes_are_dense_and_ordered() {
		assert_eq!(AS_GET_DESKTOP, 0);
		assert_eq!(AS_REGISTER_INPUT_SERVER, 1);
		for (i, (_, value)) in OPCODES.iter().enumerate() {
			assert_eq!(*value, i as i32, "opcode gap at {}", OPCODES[i].0);
		}
		assert_eq!(AS_LAST_CODE as usize, OPCODES.len() - 1);
		assert_eq!(opcode_name(AS_CREATE_APP), Some("AS_CREATE_APP"));
	}

	#[test]
	fn link_framing() {
		assert_eq!(core::mem::size_of::<wire::message_header>(), 12);
		assert_eq!(wire::kInitialBufferSize, 2048);
		assert_eq!(wire::kMaxBufferSize, 65536);
		assert_eq!(wire::kNeedsReply, 1);
		assert_eq!(wire::kLinkCode, i32::from_be_bytes(*b"_PTL"));
	}
}
