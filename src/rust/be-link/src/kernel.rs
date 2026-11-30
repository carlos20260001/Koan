//! Ports and areas, the way LinkSender and LinkReceiver reach them.
//!
//! The methods are the libroot calls the C++ classes make, one for one, so
//! the Rust sender and receiver can follow the C++ code path for path.

use std::cell::RefCell;
use std::collections::{HashMap, VecDeque};

use crate::{area_id, bigtime_t, port_cap_in, port_cap_out, port_id, port_message_info};
use crate::{status_t, team_id, Error, Result};

/// One message read from a port.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct PortMessage {
	pub code: i32,
	pub size: usize,
	pub cap_count: usize,
}

pub trait Kernel {
	/// `write_port()`, `write_port_etc()` with `B_RELATIVE_TIMEOUT` when
	/// `timeout` is set, or `write_port_with_caps()` when there are caps.
	fn write_port(
		&self,
		port: port_id,
		code: i32,
		data: &[u8],
		caps: &[port_cap_in],
		timeout: Option<bigtime_t>,
	) -> status_t;

	/// `port_buffer_size_etc()`.
	fn port_buffer_size(&self, port: port_id, timeout: Option<bigtime_t>) -> isize;

	/// `read_port_with_caps_etc()`, or `read_port_etc()`/`read_port()` when
	/// `caps` is `None`. Fills `sender` when given.
	fn read_port(
		&self,
		port: port_id,
		buffer: &mut [u8],
		caps: Option<&mut [port_cap_out]>,
		timeout: Option<bigtime_t>,
		sender: Option<&mut port_message_info>,
	) -> Result<PortMessage>;

	/// `port_count()`.
	fn port_count(&self, port: port_id) -> i32;

	/// The team that owns `port` (`get_port_info()`).
	fn port_team(&self, port: port_id) -> Result<team_id>;

	/// `create_area()` of `size` bytes, then `_kern_transfer_area()` to
	/// `team`, then copies `data` into it. Returns the transferred area's id.
	fn send_area(&self, data: &[u8], size: usize, team: team_id) -> Result<area_id>;

	/// Copies the start of `area` into `out` (`get_area_info()`, or
	/// `clone_area()` when the area is not mapped here) and deletes it.
	fn receive_area(&self, area: area_id, out: &mut [u8]) -> Result<()>;
}

macro_rules! forward {
	($($ptr:ty),*) => {$(
		impl<K: Kernel + ?Sized> Kernel for $ptr {
			fn write_port(
				&self,
				port: port_id,
				code: i32,
				data: &[u8],
				caps: &[port_cap_in],
				timeout: Option<bigtime_t>,
			) -> status_t {
				(**self).write_port(port, code, data, caps, timeout)
			}
			fn port_buffer_size(&self, port: port_id, timeout: Option<bigtime_t>) -> isize {
				(**self).port_buffer_size(port, timeout)
			}
			fn read_port(
				&self,
				port: port_id,
				buffer: &mut [u8],
				caps: Option<&mut [port_cap_out]>,
				timeout: Option<bigtime_t>,
				sender: Option<&mut port_message_info>,
			) -> Result<PortMessage> {
				(**self).read_port(port, buffer, caps, timeout, sender)
			}
			fn port_count(&self, port: port_id) -> i32 {
				(**self).port_count(port)
			}
			fn port_team(&self, port: port_id) -> Result<team_id> {
				(**self).port_team(port)
			}
			fn send_area(&self, data: &[u8], size: usize, team: team_id) -> Result<area_id> {
				(**self).send_area(data, size, team)
			}
			fn receive_area(&self, area: area_id, out: &mut [u8]) -> Result<()> {
				(**self).receive_area(area, out)
			}
		}
	)*};
}

forward!(&K, std::rc::Rc<K>, std::sync::Arc<K>, Box<K>);

#[cfg(feature = "os")]
fn check(code: status_t) -> Result<()> {
	crate::status(code)
}

/// Ports and areas in memory, for tests: one process plays every team.
/// Reads never block; an empty port answers `B_WOULD_BLOCK`.
#[derive(Default)]
pub struct MemKernel {
	state: RefCell<MemState>,
}

#[derive(Default)]
struct MemState {
	next_id: i32,
	ports: HashMap<port_id, MemPort>,
	areas: HashMap<area_id, Vec<u8>>,
}

struct MemPort {
	team: team_id,
	queue: VecDeque<(i32, Vec<u8>, Vec<port_cap_in>)>,
}

impl MemKernel {
	pub fn new() -> Self {
		Self::default()
	}

	pub fn create_port(&self, team: team_id) -> port_id {
		let mut state = self.state.borrow_mut();
		state.next_id += 1;
		let id = state.next_id;
		state.ports.insert(
			id,
			MemPort {
				team,
				queue: VecDeque::new(),
			},
		);
		id
	}

	/// Takes the next raw message off `port`: code, bytes and caps.
	pub fn take(&self, port: port_id) -> Option<(i32, Vec<u8>, Vec<port_cap_in>)> {
		self.state
			.borrow_mut()
			.ports
			.get_mut(&port)?
			.queue
			.pop_front()
	}

	/// Puts a raw message on `port`.
	pub fn put(&self, port: port_id, code: i32, data: &[u8]) {
		self.write_port(port, code, data, &[], None);
	}

	pub fn area_count(&self) -> usize {
		self.state.borrow().areas.len()
	}
}

impl Kernel for MemKernel {
	fn write_port(
		&self,
		port: port_id,
		code: i32,
		data: &[u8],
		caps: &[port_cap_in],
		_timeout: Option<bigtime_t>,
	) -> status_t {
		let mut state = self.state.borrow_mut();
		match state.ports.get_mut(&port) {
			Some(p) => {
				p.queue.push_back((code, data.to_vec(), caps.to_vec()));
				libroot_sys::B_OK
			}
			None => libroot_sys::B_BAD_VALUE,
		}
	}

	fn port_buffer_size(&self, port: port_id, _timeout: Option<bigtime_t>) -> isize {
		let state = self.state.borrow();
		match state.ports.get(&port) {
			Some(p) => match p.queue.front() {
				Some((_, data, _)) => data.len() as isize,
				None => libroot_sys::B_WOULD_BLOCK as isize,
			},
			None => libroot_sys::B_BAD_VALUE as isize,
		}
	}

	fn read_port(
		&self,
		port: port_id,
		buffer: &mut [u8],
		caps: Option<&mut [port_cap_out]>,
		_timeout: Option<bigtime_t>,
		sender: Option<&mut port_message_info>,
	) -> Result<PortMessage> {
		let mut state = self.state.borrow_mut();
		let p = state.ports.get_mut(&port).ok_or(Error::BAD_VALUE)?;
		let team = p.team;
		let (code, data, in_caps) = p.queue.front().ok_or(Error::WOULD_BLOCK)?;
		let cap_room = caps.as_ref().map_or(0, |c| c.len());
		if data.len() > buffer.len() || (caps.is_some() && in_caps.len() > cap_room) {
			return Err(Error::BUFFER_OVERFLOW);
		}
		let message = PortMessage {
			code: *code,
			size: data.len(),
			cap_count: if caps.is_some() { in_caps.len() } else { 0 },
		};
		buffer[..data.len()].copy_from_slice(data);
		if let Some(out) = caps {
			for (o, i) in out.iter_mut().zip(in_caps) {
				*o = cap_out(i);
			}
		}
		if let Some(info) = sender {
			info.size = data.len();
			info.sender_team = team;
		}
		p.queue.pop_front();
		Ok(message)
	}

	fn port_count(&self, port: port_id) -> i32 {
		let state = self.state.borrow();
		state
			.ports
			.get(&port)
			.map_or(libroot_sys::B_BAD_VALUE, |p| p.queue.len() as i32)
	}

	fn port_team(&self, port: port_id) -> Result<team_id> {
		let state = self.state.borrow();
		state
			.ports
			.get(&port)
			.map(|p| p.team)
			.ok_or(Error::BAD_VALUE)
	}

	fn send_area(&self, data: &[u8], size: usize, _team: team_id) -> Result<area_id> {
		let mut state = self.state.borrow_mut();
		state.next_id += 1;
		let id = state.next_id;
		let mut area = vec![0u8; size];
		area[..data.len()].copy_from_slice(data);
		state.areas.insert(id, area);
		Ok(id)
	}

	fn receive_area(&self, area: area_id, out: &mut [u8]) -> Result<()> {
		let mut state = self.state.borrow_mut();
		let data = state.areas.remove(&area).ok_or(Error::BAD_VALUE)?;
		if data.len() < out.len() {
			return Err(Error::BAD_VALUE);
		}
		out.copy_from_slice(&data[..out.len()]);
		Ok(())
	}
}

/// What the kernel hands the receiver for a cap: the same fields and a key
/// minted for the receiving team (here, made up from the id).
pub(crate) fn cap_out(cap: &port_cap_in) -> port_cap_out {
	port_cap_out {
		kind: cap.kind,
		vref_id_: cap.vref_id_,
		buffer_offset: cap.buffer_offset,
		_pad: 0,
		key: 0x1000_0000 + cap.vref_id_ as u64,
	}
}

#[cfg(feature = "os")]
mod os {
	use super::*;
	use core::ffi::c_void;
	use libroot_sys as sys;

	/// Ports and areas through libroot.
	#[derive(Debug, Default, Clone, Copy)]
	pub struct OsKernel;

	fn retry<T: PartialEq + From<i32>>(mut call: impl FnMut() -> T) -> T {
		loop {
			let result = call();
			if result != T::from(sys::B_INTERRUPTED) {
				return result;
			}
		}
	}

	impl Kernel for OsKernel {
		fn write_port(
			&self,
			port: port_id,
			code: i32,
			data: &[u8],
			caps: &[port_cap_in],
			timeout: Option<bigtime_t>,
		) -> status_t {
			let buffer = data.as_ptr() as *const c_void;
			// SAFETY: buffer and caps are valid for their lengths.
			retry(|| unsafe {
				if !caps.is_empty() {
					let (flags, to) = match timeout {
						Some(t) => (sys::B_RELATIVE_TIMEOUT, t),
						None => (0, sys::B_INFINITE_TIMEOUT),
					};
					sys::write_port_with_caps(
						port,
						code,
						buffer,
						data.len(),
						caps.as_ptr(),
						caps.len(),
						flags,
						to,
					)
				} else if let Some(t) = timeout {
					sys::write_port_etc(port, code, buffer, data.len(), sys::B_RELATIVE_TIMEOUT, t)
				} else {
					sys::write_port(port, code, buffer, data.len())
				}
			})
		}

		fn port_buffer_size(&self, port: port_id, timeout: Option<bigtime_t>) -> isize {
			let (flags, to) = match timeout {
				Some(t) => (sys::B_RELATIVE_TIMEOUT, t),
				None => (0, sys::B_INFINITE_TIMEOUT),
			};
			// SAFETY: plain syscall.
			retry(|| unsafe { sys::port_buffer_size_etc(port, flags, to) as i64 }) as isize
		}

		fn read_port(
			&self,
			port: port_id,
			buffer: &mut [u8],
			caps: Option<&mut [port_cap_out]>,
			timeout: Option<bigtime_t>,
			sender: Option<&mut port_message_info>,
		) -> Result<PortMessage> {
			let mut code = 0i32;
			let data = buffer.as_mut_ptr() as *mut c_void;
			match caps {
				Some(caps) => {
					let (flags, to) = match timeout {
						Some(t) => (sys::B_TIMEOUT, t),
						None => (0, sys::B_INFINITE_TIMEOUT),
					};
					let info = sender.map_or(core::ptr::null_mut(), |s| s as *mut _);
					let mut size = 0usize;
					let mut count = 0usize;
					let read = retry(|| {
						size = buffer.len();
						count = caps.len();
						// SAFETY: buffers valid for the sizes passed.
						unsafe {
							sys::read_port_with_caps_etc(
								port,
								&mut code,
								data,
								&mut size,
								caps.as_mut_ptr(),
								&mut count,
								flags,
								to,
								info,
							) as i64
						}
					});
					if read < 0 {
						return Err(Error(read as i32));
					}
					Ok(PortMessage {
						code,
						size,
						cap_count: count,
					})
				}
				None => {
					let read = retry(|| unsafe {
						// SAFETY: buffer valid for its length.
						match timeout {
							Some(t) => sys::read_port_etc(
								port,
								&mut code,
								data,
								buffer.len(),
								sys::B_TIMEOUT,
								t,
							) as i64,
							None => sys::read_port(port, &mut code, data, buffer.len()) as i64,
						}
					});
					if read < 0 {
						return Err(Error(read as i32));
					}
					if let Some(info) = sender {
						// read_port() gives no sender; report only the size.
						*info = port_message_info {
							size: read as usize,
							..Default::default()
						};
					}
					Ok(PortMessage {
						code,
						size: read as usize,
						cap_count: 0,
					})
				}
			}
		}

		fn port_count(&self, port: port_id) -> i32 {
			// SAFETY: plain syscall.
			unsafe { sys::port_count(port) as i32 }
		}

		fn port_team(&self, port: port_id) -> Result<team_id> {
			let mut info = sys::port_info::default();
			// SAFETY: info is a valid port_info of the size passed.
			check(unsafe {
				sys::_get_port_info(port, &mut info, core::mem::size_of::<sys::port_info>())
			})?;
			Ok(info.team)
		}

		fn send_area(&self, data: &[u8], size: usize, team: team_id) -> Result<area_id> {
			let mut address: *mut c_void = core::ptr::null_mut();
			// SAFETY: the name is a C string; address receives the mapping.
			let area = unsafe {
				sys::create_area(
					c"LinkSenderArea".as_ptr(),
					&mut address,
					sys::B_ANY_ADDRESS as u32,
					size,
					sys::B_NO_LOCK as u32,
					(sys::B_READ_AREA | sys::B_WRITE_AREA) as u32,
				)
			};
			check(area)?;
			// SAFETY: area is ours; address receives the new mapping.
			let transferred = unsafe {
				sys::_kern_transfer_area(area, &mut address, sys::B_ANY_ADDRESS as u32, team)
			};
			if transferred < 0 {
				// SAFETY: area is still ours.
				unsafe { sys::delete_area(area) };
				return Err(Error(transferred));
			}
			// SAFETY: the area is mapped at address and at least size
			// bytes, and size >= data.len().
			unsafe {
				core::ptr::copy_nonoverlapping(data.as_ptr(), address as *mut u8, data.len())
			};
			Ok(transferred)
		}

		fn receive_area(&self, area: area_id, out: &mut [u8]) -> Result<()> {
			let mut info = sys::area_info::default();
			let mut address: *mut c_void = core::ptr::null_mut();
			// SAFETY: info is a valid area_info of the size passed.
			if unsafe {
				sys::_get_area_info(area, &mut info, core::mem::size_of::<sys::area_info>())
			} == sys::B_OK
			{
				address = info.address;
			}
			let mut cloned = -1;
			if address.is_null() {
				// SAFETY: address receives the clone's mapping.
				cloned = unsafe {
					sys::clone_area(
						c"recv_area".as_ptr(),
						&mut address,
						sys::B_ANY_ADDRESS as u32,
						(sys::B_READ_AREA | sys::B_WRITE_AREA) as u32,
						area,
					)
				};
				if cloned < 0 {
					return Err(Error::BAD_VALUE);
				}
			}
			if address.is_null() {
				return Err(Error::BAD_VALUE);
			}
			// SAFETY: the sender wrote out.len() bytes into the area.
			unsafe {
				core::ptr::copy_nonoverlapping(address as *const u8, out.as_mut_ptr(), out.len());
				sys::delete_area(area);
				if cloned >= 0 {
					sys::delete_area(cloned);
				}
			}
			Ok(())
		}
	}
}

#[cfg(feature = "os")]
pub use os::OsKernel;
