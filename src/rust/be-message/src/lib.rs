//! Bindings to libbe's `BMessage` (src/kits/app/Message.cpp).
//!
//! [`Message`] owns a `BMessage`; every call goes to libbe. The typed
//! accessors (`add_int32`, `find_point`, ...) are what libbe's own are:
//! `AddData()`/`FindData()` of a fixed-size value of the type's code.

use be_proto::wire as proto;
use be_status::{check, Error, Result, INFINITE_TIMEOUT};
use be_wire::{FromWire, ToWire};
use core::ffi::{c_char, c_void, CStr};
use libroot_sys::{bigtime_t, port_id, status_t, team_id};
use std::ffi::CString;

type Raw = *mut c_void;

/// Where a message goes: a `BMessenger`'s port, handler token and team, as
/// plain data. be-messenger's `Messenger` is the `BMessenger` itself.
#[repr(C)]
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Target {
	pub port: port_id,
	pub token: i32,
	pub team: team_id,
}

impl Default for Target {
	/// `BMessenger()`: no target.
	fn default() -> Self {
		Target {
			port: -1,
			token: NULL_TOKEN,
			team: -1,
		}
	}
}

impl Target {
	pub fn new(team: team_id, port: port_id, token: i32) -> Self {
		Target { port, token, team }
	}
}

/// `B_NULL_TOKEN`.
pub const NULL_TOKEN: i32 = -1;
/// `B_PREFERRED_TOKEN`.
pub const PREFERRED_TOKEN: i32 = -2;

extern "C" {
	fn be_message_new(what: u32) -> Raw;
	fn be_message_clone(other: Raw) -> Raw;
	fn be_message_delete(m: Raw);
	fn be_message_assign(m: Raw, other: Raw);
	fn be_message_what(m: Raw) -> u32;
	fn be_message_set_what(m: Raw, what: u32);
	fn be_message_add_data(
		m: Raw,
		name: *const c_char,
		t: u32,
		data: *const c_void,
		size: isize,
		fixed: bool,
	) -> status_t;
	fn be_message_find_data(
		m: Raw,
		name: *const c_char,
		t: u32,
		index: i32,
		data: *mut *const c_void,
		size: *mut isize,
	) -> status_t;
	fn be_message_replace_data(
		m: Raw,
		name: *const c_char,
		t: u32,
		index: i32,
		data: *const c_void,
		size: isize,
	) -> status_t;
	fn be_message_set_data(
		m: Raw,
		name: *const c_char,
		t: u32,
		data: *const c_void,
		size: isize,
		fixed: bool,
	) -> status_t;
	fn be_message_remove_data(m: Raw, name: *const c_char, index: i32) -> status_t;
	fn be_message_remove_name(m: Raw, name: *const c_char) -> status_t;
	fn be_message_make_empty(m: Raw) -> status_t;
	fn be_message_is_empty(m: Raw) -> bool;
	fn be_message_has_data(m: Raw, name: *const c_char, t: u32, index: i32) -> bool;
	fn be_message_count_names(m: Raw, t: u32) -> i32;
	fn be_message_get_info_at(
		m: Raw,
		t: u32,
		index: i32,
		name: *mut *const c_char,
		found: *mut u32,
		count: *mut i32,
	) -> status_t;
	fn be_message_get_info(
		m: Raw,
		name: *const c_char,
		t: *mut u32,
		count: *mut i32,
		fixed: *mut bool,
	) -> status_t;
	fn be_message_add_string(m: Raw, name: *const c_char, string: *const c_char) -> status_t;
	fn be_message_find_string(
		m: Raw,
		name: *const c_char,
		index: i32,
		string: *mut *const c_char,
	) -> status_t;
	fn be_message_replace_string(
		m: Raw,
		name: *const c_char,
		index: i32,
		string: *const c_char,
	) -> status_t;
	fn be_message_add_message(m: Raw, name: *const c_char, other: Raw) -> status_t;
	fn be_message_find_message(m: Raw, name: *const c_char, index: i32, out: Raw) -> status_t;
	fn be_message_add_messenger(m: Raw, name: *const c_char, target: Target) -> status_t;
	fn be_message_find_messenger(
		m: Raw,
		name: *const c_char,
		index: i32,
		target: *mut Target,
	) -> status_t;
	fn be_message_flattened_size(m: Raw) -> isize;
	fn be_message_flatten(m: Raw, buffer: *mut u8, size: isize) -> status_t;
	fn be_message_unflatten(m: Raw, buffer: *const u8, size: usize) -> status_t;
	fn be_message_header(m: Raw, out: *mut MessageHeader);
	fn be_message_header_size() -> usize;
	fn be_message_set_target(m: Raw, token: i32);
	fn be_message_set_reply(m: Raw, reply: Target);
	fn be_message_was_delivered(m: Raw) -> bool;
	fn be_message_is_source_waiting(m: Raw) -> bool;
	fn be_message_is_reply(m: Raw) -> bool;
	fn be_message_was_dropped(m: Raw) -> bool;
	fn be_message_sender_uid(m: Raw) -> u32;
	fn be_message_send(
		m: Raw,
		port: port_id,
		owner: team_id,
		token: i32,
		timeout: bigtime_t,
		reply_required: bool,
		reply_to: Target,
	) -> status_t;
	fn be_message_send_reply(m: Raw, reply: Raw, reply_to: Target, timeout: bigtime_t) -> status_t;
}

/// `type_code`s of the typed accessors (TypeConstants.h).
pub mod types {
	use be_proto::wire as p;

	macro_rules! codes {
		($($name:ident),* $(,)?) => {$(
			pub const $name: u32 = p::$name as u32;
		)*};
	}

	codes!(
		B_ANY_TYPE,
		B_ALIGNMENT_TYPE,
		B_BOOL_TYPE,
		B_DOUBLE_TYPE,
		B_FLOAT_TYPE,
		B_INT8_TYPE,
		B_INT16_TYPE,
		B_INT32_TYPE,
		B_INT64_TYPE,
		B_MESSAGE_TYPE,
		B_MESSENGER_TYPE,
		B_POINTER_TYPE,
		B_POINT_TYPE,
		B_RAW_TYPE,
		B_RECT_TYPE,
		B_REF_TYPE,
		B_NODE_REF_TYPE,
		B_RGB_32_BIT_TYPE,
		B_SIZE_TYPE,
		B_STRING_TYPE,
		B_UINT8_TYPE,
		B_UINT16_TYPE,
		B_UINT32_TYPE,
		B_UINT64_TYPE,
	);
}

use types::*;

/// `BMessage::message_header`, as `header()` copies it out.
#[repr(C)]
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct MessageHeader {
	pub format: u32,
	pub what: u32,
	pub flags: u32,
	pub target: i32,
	pub current_specifier: i32,
	pub message_area: i32,
	pub reply_port: i32,
	pub reply_target: i32,
	pub reply_team: i32,
	pub data_size: u32,
	pub field_count: u32,
	pub hash_table_size: u32,
	pub hash_table: [i32; 5],
}

/// Information about one field, as `GetInfo()` reports it.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct FieldInfo {
	pub name: String,
	pub type_code: u32,
	pub count: u32,
	pub fixed_size: bool,
}

/// `BSize` (`B_SIZE_TYPE`).
#[repr(C)]
#[derive(Debug, Clone, Copy, PartialEq, Default)]
pub struct Size {
	pub width: f32,
	pub height: f32,
}

unsafe impl ToWire for Size {}
impl FromWire for Size {}

/// A name or string for C: up to its first NUL, as `strlen()` sees it.
fn c_string(s: &str) -> CString {
	let bytes = s.as_bytes();
	let end = bytes.iter().position(|&b| b == 0).unwrap_or(bytes.len());
	CString::new(&bytes[..end]).unwrap()
}

/// An owned `BMessage`.
pub struct Message(Raw);

// SAFETY: a BMessage has no thread affinity. It is not Sync: some const
// members write to it (Flatten() syncs `what` into the header).
unsafe impl Send for Message {}

impl Message {
	/// `BMessage(what)`.
	pub fn new(what: u32) -> Self {
		let raw = unsafe { be_message_new(what) };
		assert!(!raw.is_null(), "out of memory");
		Message(raw)
	}

	/// The `BMessage*` for passing to other libbe bindings.
	pub fn as_raw(&self) -> *mut c_void {
		self.0
	}

	/// Takes ownership of a `BMessage*` allocated by libbe.
	///
	/// # Safety
	/// `raw` is a valid `BMessage*` nobody else deletes.
	pub unsafe fn from_raw(raw: *mut c_void) -> Message {
		assert!(!raw.is_null());
		Message(raw)
	}

	/// Gives up ownership: the `BMessage*`, for libbe to delete.
	pub fn into_raw(self) -> *mut c_void {
		let raw = self.0;
		core::mem::forget(self);
		raw
	}

	/// A message libbe owns, lent for the duration of a call (what a
	/// looper hands its `MessageReceived()`).
	///
	/// # Safety
	/// `raw` is a valid `BMessage*` that outlives the returned value and is
	/// not used through other pointers meanwhile.
	pub unsafe fn borrow_raw<'a>(raw: *mut c_void) -> Borrowed<'a> {
		assert!(!raw.is_null());
		Borrowed(
			core::mem::ManuallyDrop::new(Message(raw)),
			core::marker::PhantomData,
		)
	}

	pub fn what(&self) -> u32 {
		unsafe { be_message_what(self.0) }
	}

	pub fn set_what(&mut self, what: u32) {
		unsafe { be_message_set_what(self.0, what) }
	}

	// #pragma mark - fields

	/// `AddData()`.
	pub fn add_data(
		&mut self,
		name: &str,
		type_code: u32,
		data: &[u8],
		fixed_size: bool,
	) -> Result<()> {
		let name = c_string(name);
		check(unsafe {
			be_message_add_data(
				self.0,
				name.as_ptr(),
				type_code,
				data.as_ptr().cast(),
				data.len() as isize,
				fixed_size,
			)
		})
	}

	/// `FindData()`: item `index` of the field `name`, borrowed from the
	/// message.
	pub fn find_data(&self, name: &str, type_code: u32, index: i32) -> Result<&[u8]> {
		let name = c_string(name);
		let mut data: *const c_void = core::ptr::null();
		let mut size = 0isize;
		check(unsafe {
			be_message_find_data(
				self.0,
				name.as_ptr(),
				type_code,
				index,
				&mut data,
				&mut size,
			)
		})?;
		// SAFETY: libbe points into the message's data, which stays put
		// while the message is borrowed.
		Ok(unsafe { core::slice::from_raw_parts(data.cast(), size as usize) })
	}

	/// `ReplaceData()`.
	pub fn replace_data(
		&mut self,
		name: &str,
		type_code: u32,
		index: i32,
		data: &[u8],
	) -> Result<()> {
		let name = c_string(name);
		check(unsafe {
			be_message_replace_data(
				self.0,
				name.as_ptr(),
				type_code,
				index,
				data.as_ptr().cast(),
				data.len() as isize,
			)
		})
	}

	/// `SetData()`: replaces item 0, or adds the field.
	pub fn set_data(
		&mut self,
		name: &str,
		type_code: u32,
		data: &[u8],
		fixed_size: bool,
	) -> Result<()> {
		let name = c_string(name);
		check(unsafe {
			be_message_set_data(
				self.0,
				name.as_ptr(),
				type_code,
				data.as_ptr().cast(),
				data.len() as isize,
				fixed_size,
			)
		})
	}

	/// `RemoveData()`.
	pub fn remove_data(&mut self, name: &str, index: i32) -> Result<()> {
		let name = c_string(name);
		check(unsafe { be_message_remove_data(self.0, name.as_ptr(), index) })
	}

	/// `RemoveName()`.
	pub fn remove_name(&mut self, name: &str) -> Result<()> {
		let name = c_string(name);
		check(unsafe { be_message_remove_name(self.0, name.as_ptr()) })
	}

	/// `MakeEmpty()`.
	pub fn make_empty(&mut self) -> Result<()> {
		check(unsafe { be_message_make_empty(self.0) })
	}

	pub fn is_empty(&self) -> bool {
		unsafe { be_message_is_empty(self.0) }
	}

	/// `HasData()`.
	pub fn has_data(&self, name: &str, type_code: u32, index: i32) -> bool {
		let name = c_string(name);
		unsafe { be_message_has_data(self.0, name.as_ptr(), type_code, index) }
	}

	/// `CountNames()`.
	pub fn count_names(&self, type_code: u32) -> usize {
		unsafe { be_message_count_names(self.0, type_code) as usize }
	}

	/// `GetInfo(type, index, ...)`: the `index`th field of `type_code`
	/// (`B_ANY_TYPE` for any).
	pub fn get_info_at(&self, type_code: u32, index: i32) -> Result<FieldInfo> {
		let mut name: *const c_char = core::ptr::null();
		let (mut found, mut count) = (0u32, 0i32);
		check(unsafe {
			be_message_get_info_at(self.0, type_code, index, &mut name, &mut found, &mut count)
		})?;
		// SAFETY: libbe returns the field's NUL-terminated name.
		let name = unsafe { CStr::from_ptr(name) }
			.to_string_lossy()
			.into_owned();
		let fixed_size = self.get_info(&name).map(|i| i.fixed_size).unwrap_or(false);
		Ok(FieldInfo {
			name,
			type_code: found,
			count: count as u32,
			fixed_size,
		})
	}

	/// `GetInfo(name, ...)`.
	pub fn get_info(&self, name: &str) -> Result<FieldInfo> {
		let cname = c_string(name);
		let (mut found, mut count, mut fixed) = (0u32, 0i32, false);
		check(unsafe {
			be_message_get_info(self.0, cname.as_ptr(), &mut found, &mut count, &mut fixed)
		})?;
		Ok(FieldInfo {
			name: name.to_string(),
			type_code: found,
			count: count as u32,
			fixed_size: fixed,
		})
	}

	/// Every field, in the order they were added.
	pub fn fields(&self) -> Vec<FieldInfo> {
		(0..self.count_names(B_ANY_TYPE) as i32)
			.filter_map(|i| self.get_info_at(B_ANY_TYPE, i).ok())
			.collect()
	}

	// #pragma mark - typed accessors

	/// Adds a fixed-size value of `type_code`, as libbe's `Add<Type>()`.
	pub fn add<T: ToWire>(&mut self, name: &str, type_code: u32, value: &T) -> Result<()> {
		let mut bytes = vec![0u8; core::mem::size_of::<T>()];
		value.write_wire(&mut bytes);
		self.add_data(name, type_code, &bytes, true)
	}

	/// Finds a fixed-size value of `type_code`, as libbe's `Find<Type>()`.
	pub fn find<T: FromWire>(&self, name: &str, type_code: u32, index: i32) -> Result<T> {
		let bytes = self.find_data(name, type_code, index)?;
		if bytes.len() != core::mem::size_of::<T>() {
			return Err(Error::BAD_VALUE);
		}
		Ok(T::from_wire(bytes))
	}

	/// `Replace<Type>()`.
	pub fn replace<T: ToWire>(
		&mut self,
		name: &str,
		type_code: u32,
		index: i32,
		value: &T,
	) -> Result<()> {
		let mut bytes = vec![0u8; core::mem::size_of::<T>()];
		value.write_wire(&mut bytes);
		self.replace_data(name, type_code, index, &bytes)
	}

	/// `Set<Type>()`.
	pub fn set<T: ToWire>(&mut self, name: &str, type_code: u32, value: &T) -> Result<()> {
		let mut bytes = vec![0u8; core::mem::size_of::<T>()];
		value.write_wire(&mut bytes);
		self.set_data(name, type_code, &bytes, true)
	}

	/// `AddString()`.
	pub fn add_string(&mut self, name: &str, string: &str) -> Result<()> {
		let (name, string) = (c_string(name), c_string(string));
		check(unsafe { be_message_add_string(self.0, name.as_ptr(), string.as_ptr()) })
	}

	/// `FindString()`: the string's bytes, without the NUL.
	pub fn find_string(&self, name: &str, index: i32) -> Result<&[u8]> {
		let name = c_string(name);
		let mut string: *const c_char = core::ptr::null();
		check(unsafe { be_message_find_string(self.0, name.as_ptr(), index, &mut string) })?;
		// SAFETY: a NUL-terminated string inside the message's data.
		Ok(unsafe { CStr::from_ptr(string) }.to_bytes())
	}

	/// `ReplaceString()`.
	pub fn replace_string(&mut self, name: &str, index: i32, string: &str) -> Result<()> {
		let (name, string) = (c_string(name), c_string(string));
		check(unsafe { be_message_replace_string(self.0, name.as_ptr(), index, string.as_ptr()) })
	}

	/// `AddMessage()`.
	pub fn add_message(&mut self, name: &str, message: &Message) -> Result<()> {
		let name = c_string(name);
		check(unsafe { be_message_add_message(self.0, name.as_ptr(), message.0) })
	}

	/// `FindMessage()`.
	pub fn find_message(&self, name: &str, index: i32) -> Result<Message> {
		let name = c_string(name);
		let out = Message::new(0);
		check(unsafe { be_message_find_message(self.0, name.as_ptr(), index, out.0) })?;
		Ok(out)
	}

	/// `AddMessenger()`, with the `BMessenger`'s reserved bytes zeroed
	/// (libbe's own call sends uninitialized stack there).
	pub fn add_messenger(&mut self, name: &str, messenger: Target) -> Result<()> {
		let name = c_string(name);
		check(unsafe { be_message_add_messenger(self.0, name.as_ptr(), messenger) })
	}

	/// `FindMessenger()`.
	pub fn find_messenger(&self, name: &str, index: i32) -> Result<Target> {
		let name = c_string(name);
		let mut out = Target::default();
		check(unsafe { be_message_find_messenger(self.0, name.as_ptr(), index, &mut out) })?;
		Ok(out)
	}

	/// `AddPointer()`.
	pub fn add_pointer(&mut self, name: &str, pointer: usize) -> Result<()> {
		self.add(name, B_POINTER_TYPE, &(pointer as u64))
	}

	/// `FindPointer()`.
	pub fn find_pointer(&self, name: &str, index: i32) -> Result<usize> {
		self.find::<u64>(name, B_POINTER_TYPE, index)
			.map(|p| p as usize)
	}

	// #pragma mark - flattening

	/// `FlattenedSize()`.
	pub fn flattened_size(&self) -> usize {
		unsafe { be_message_flattened_size(self.0) as usize }
	}

	/// `Flatten()`.
	pub fn flatten(&self) -> Vec<u8> {
		let size = self.flattened_size();
		let mut out = vec![0u8; size];
		let status = unsafe { be_message_flatten(self.0, out.as_mut_ptr(), size as isize) };
		assert_eq!(
			status,
			libroot_sys::B_OK,
			"Flatten() into a buffer of FlattenedSize()"
		);
		out
	}

	/// `Unflatten()` of `buffer`, never reading past its end.
	pub fn unflatten(buffer: &[u8]) -> Result<Message> {
		let message = Message::new(0);
		check(unsafe { be_message_unflatten(message.0, buffer.as_ptr(), buffer.len()) })?;
		Ok(message)
	}

	// #pragma mark - delivery

	/// The header as libbe holds it.
	pub fn header(&self) -> MessageHeader {
		let mut header = MessageHeader::default();
		unsafe { be_message_header(self.0, &mut header) };
		header
	}

	pub fn target(&self) -> i32 {
		self.header().target
	}

	pub fn set_target(&mut self, token: i32) {
		unsafe { be_message_set_target(self.0, token) }
	}

	/// Where replies go (`ReturnAddress()`).
	pub fn reply_to(&self) -> Target {
		let h = self.header();
		Target::new(h.reply_team, h.reply_port, h.reply_target)
	}

	pub fn set_reply(&mut self, reply: Target) {
		unsafe { be_message_set_reply(self.0, reply) }
	}

	pub fn was_delivered(&self) -> bool {
		unsafe { be_message_was_delivered(self.0) }
	}

	pub fn is_source_waiting(&self) -> bool {
		unsafe { be_message_is_source_waiting(self.0) }
	}

	pub fn is_reply(&self) -> bool {
		unsafe { be_message_is_reply(self.0) }
	}

	pub fn was_dropped(&self) -> bool {
		unsafe { be_message_was_dropped(self.0) }
	}

	/// `SenderUid()`: the uid of the team that wrote the message to the
	/// port, as the kernel reported it (`u32::MAX` if unknown).
	pub fn sender_uid(&self) -> u32 {
		unsafe { be_message_sender_uid(self.0) }
	}

	/// Sends the message to `port` of team `port_owner` (-1 if unknown),
	/// for handler `token` (`BMessage::Private::SendMessage()`). Replies go
	/// to `reply_to`; when its port is not valid, to the message's own reply
	/// address, then to `be_app_messenger`. `timeout` is relative; `None`
	/// waits.
	pub fn send(
		&mut self,
		port: port_id,
		port_owner: team_id,
		token: i32,
		timeout: Option<bigtime_t>,
		reply_required: bool,
		reply_to: Target,
	) -> Result<()> {
		let timeout = timeout.unwrap_or(INFINITE_TIMEOUT);
		check(unsafe {
			be_message_send(
				self.0,
				port,
				port_owner,
				token,
				timeout,
				reply_required,
				reply_to,
			)
		})
	}

	/// `SendReply()` to this message's sender, replies to the reply going
	/// to `reply_to`.
	pub fn send_reply(
		&mut self,
		reply: &mut Message,
		reply_to: Target,
		timeout: Option<bigtime_t>,
	) -> Result<()> {
		let timeout = timeout.unwrap_or(INFINITE_TIMEOUT);
		check(unsafe { be_message_send_reply(self.0, reply.0, reply_to, timeout) })
	}
}

/// A [`Message`] libbe owns and lends; see [`Message::borrow_raw`].
pub struct Borrowed<'a>(
	core::mem::ManuallyDrop<Message>,
	core::marker::PhantomData<&'a mut ()>,
);

impl core::ops::Deref for Borrowed<'_> {
	type Target = Message;
	fn deref(&self) -> &Message {
		&self.0
	}
}

impl core::ops::DerefMut for Borrowed<'_> {
	fn deref_mut(&mut self) -> &mut Message {
		&mut self.0
	}
}

/// Size of the C++ `message_header`, to check [`MessageHeader`] against.
pub fn header_size() -> usize {
	unsafe { be_message_header_size() }
}

impl Default for Message {
	fn default() -> Self {
		Message::new(0)
	}
}

impl Clone for Message {
	fn clone(&self) -> Self {
		let raw = unsafe { be_message_clone(self.0) };
		assert!(!raw.is_null(), "out of memory");
		Message(raw)
	}

	fn clone_from(&mut self, source: &Self) {
		unsafe { be_message_assign(self.0, source.0) }
	}
}

impl core::fmt::Debug for Message {
	fn fmt(&self, f: &mut core::fmt::Formatter<'_>) -> core::fmt::Result {
		f.debug_struct("Message")
			.field("what", &self.what())
			.field("fields", &self.fields())
			.finish()
	}
}

impl Drop for Message {
	fn drop(&mut self) {
		unsafe { be_message_delete(self.0) }
	}
}

macro_rules! typed {
	($($add:ident, $find:ident, $replace:ident, $set:ident: $t:ty = $code:ident;)*) => {
		impl Message {$(
			pub fn $add(&mut self, name: &str, value: $t) -> Result<()> {
				self.add(name, $code, &value)
			}
			pub fn $find(&self, name: &str, index: i32) -> Result<$t> {
				self.find(name, $code, index)
			}
			pub fn $replace(&mut self, name: &str, index: i32, value: $t) -> Result<()> {
				self.replace(name, $code, index, &value)
			}
			pub fn $set(&mut self, name: &str, value: $t) -> Result<()> {
				self.set(name, $code, &value)
			}
		)*}
	};
}

typed! {
	add_int8, find_int8, replace_int8, set_int8: i8 = B_INT8_TYPE;
	add_uint8, find_uint8, replace_uint8, set_uint8: u8 = B_UINT8_TYPE;
	add_int16, find_int16, replace_int16, set_int16: i16 = B_INT16_TYPE;
	add_uint16, find_uint16, replace_uint16, set_uint16: u16 = B_UINT16_TYPE;
	add_int32, find_int32, replace_int32, set_int32: i32 = B_INT32_TYPE;
	add_uint32, find_uint32, replace_uint32, set_uint32: u32 = B_UINT32_TYPE;
	add_int64, find_int64, replace_int64, set_int64: i64 = B_INT64_TYPE;
	add_uint64, find_uint64, replace_uint64, set_uint64: u64 = B_UINT64_TYPE;
	add_bool, find_bool, replace_bool, set_bool: bool = B_BOOL_TYPE;
	add_float, find_float, replace_float, set_float: f32 = B_FLOAT_TYPE;
	add_double, find_double, replace_double, set_double: f64 = B_DOUBLE_TYPE;
	add_point, find_point, replace_point, set_point: proto::BPoint = B_POINT_TYPE;
	add_rect, find_rect, replace_rect, set_rect: proto::BRect = B_RECT_TYPE;
	add_size, find_size, replace_size, set_size: Size = B_SIZE_TYPE;
	add_color, find_color, replace_color, set_color: proto::rgb_color = B_RGB_32_BIT_TYPE;
}
