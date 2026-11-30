//! `BMessage` (src/kits/app/Message.cpp) in Rust: its fields, its flattened
//! form and its sending to a port.
//!
//! A message is kept the way the C++ class keeps it: a `message_header`, an
//! array of `field_header`s chained from a five-slot hash table, and one data
//! buffer holding every field's name and values. Every change follows the
//! C++ code step for step (where a field goes, how offsets and chains are
//! fixed up when data grows, shrinks or a field goes away), so
//! [`Message::flatten`] gives the bytes `BMessage::Flatten()` gives for the
//! same calls, and [`Message::unflatten`] accepts and rejects what
//! `BMessage::Unflatten()` does. be-link-compat checks both against
//! libbe's Message.cpp.
//!
//! Not ported here: the other flattened formats (R5, Dano, byte-swapped;
//! `MessageAdapter.cpp`), `KMessage` replies, vref-carrying fields
//! (`B_REF_TYPE`/`B_NODE_REF_TYPE` with caps), specifiers, and local
//! (same-team) delivery straight into a looper's queue.

use be_kernel::{bigtime_t, port_id, team_id, Error, Kernel, Result};
use be_kernel::{INFINITE_TIMEOUT, PAGE_SIZE};
use be_proto::wire as proto;
use be_wire::{FromWire, ToWire};

/// `MESSAGE_FORMAT_HAIKU` ('1FMH'), the native flattened format.
pub const MESSAGE_FORMAT: u32 = u32::from_be_bytes(*b"1FMH");
/// `kPortMessageCode` ('pjpp'): the port message code of a sent message.
pub const PORT_MESSAGE_CODE: i32 = i32::from_be_bytes(*b"pjpp");
/// `B_NULL_TOKEN`.
pub const NULL_TOKEN: i32 = -1;
/// `B_PREFERRED_TOKEN`.
pub const PREFERRED_TOKEN: i32 = -2;

const HASH_TABLE_SIZE: usize = 5;
/// `kMaxUnflattenFields`, `kMaxUnflattenData`.
const MAX_UNFLATTEN_FIELDS: u32 = 1024 * 1024;
const MAX_UNFLATTEN_DATA: u32 = 64 * 1024 * 1024;
/// Messages with more data than this are sent through an area.
const PASS_BY_AREA_THRESHOLD: u32 = (PAGE_SIZE * 10) as u32;

pub mod flags {
	pub const VALID: u32 = 0x0001;
	pub const REPLY_REQUIRED: u32 = 0x0002;
	pub const REPLY_DONE: u32 = 0x0004;
	pub const IS_REPLY: u32 = 0x0008;
	pub const WAS_DELIVERED: u32 = 0x0010;
	pub const HAS_SPECIFIERS: u32 = 0x0020;
	pub const WAS_DROPPED: u32 = 0x0040;
	pub const PASS_BY_AREA: u32 = 0x0080;
	pub const REPLY_AS_KMESSAGE: u32 = 0x0100;
	pub const OWNS_VREFS: u32 = 0x0200;
	pub const CAPS_ADOPTED: u32 = 0x0400;
}

const FIELD_FLAG_VALID: u16 = 0x0001;
const FIELD_FLAG_FIXED_SIZE: u16 = 0x0002;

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

/// `BMessage::message_header`, 68 bytes, all members 4 bytes wide.
#[repr(C)]
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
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
	pub hash_table: [i32; HASH_TABLE_SIZE],
}

/// `BMessage::field_header`, 24 bytes (packed, but naturally aligned).
#[repr(C)]
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct FieldHeader {
	pub flags: u16,
	pub name_length: u16,
	pub type_code: u32,
	pub count: u32,
	pub data_size: u32,
	pub offset: u32,
	pub next_field: i32,
}

pub const MESSAGE_HEADER_SIZE: usize = core::mem::size_of::<MessageHeader>();
pub const FIELD_HEADER_SIZE: usize = core::mem::size_of::<FieldHeader>();

const _: () = assert!(MESSAGE_HEADER_SIZE == 68);
const _: () = assert!(FIELD_HEADER_SIZE == 24);

unsafe impl ToWire for MessageHeader {}
impl FromWire for MessageHeader {}
unsafe impl ToWire for FieldHeader {}
impl FromWire for FieldHeader {}

impl Default for MessageHeader {
	/// What `_InitHeader()` writes.
	fn default() -> Self {
		MessageHeader {
			format: MESSAGE_FORMAT,
			what: 0,
			flags: flags::VALID,
			target: NULL_TOKEN,
			current_specifier: -1,
			message_area: -1,
			reply_port: -1,
			reply_target: NULL_TOKEN,
			reply_team: -1,
			data_size: 0,
			field_count: 0,
			hash_table_size: HASH_TABLE_SIZE as u32,
			hash_table: [-1; HASH_TABLE_SIZE],
		}
	}
}

/// A `BMessenger`: 24 bytes on the wire (`B_MESSENGER_TYPE`), the last
/// twelve reserved. Sent as zeroes here.
#[repr(C)]
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Messenger {
	pub port: port_id,
	pub token: i32,
	pub team: team_id,
	pub reserved: [i32; 3],
}

impl Default for Messenger {
	/// `BMessenger()`: no target.
	fn default() -> Self {
		Messenger {
			port: -1,
			token: NULL_TOKEN,
			team: -1,
			reserved: [0; 3],
		}
	}
}

impl Messenger {
	pub fn new(team: team_id, port: port_id, token: i32) -> Self {
		Messenger {
			port,
			token,
			team,
			reserved: [0; 3],
		}
	}
}

unsafe impl ToWire for Messenger {}
impl FromWire for Messenger {}

/// `BSize` (`B_SIZE_TYPE`).
#[repr(C)]
#[derive(Debug, Clone, Copy, PartialEq, Default)]
pub struct Size {
	pub width: f32,
	pub height: f32,
}

unsafe impl ToWire for Size {}
impl FromWire for Size {}

/// `_HashName()`. The name's bytes are C `char`s, signed: bytes from 0x80
/// up are sign-extended before they go into the hash.
fn hash_name(name: &[u8]) -> u32 {
	let mut result: u32 = 0;
	for &byte in name {
		result = (result << 7) ^ (result >> 24);
		result ^= byte as i8 as i32 as u32;
	}
	result ^= result << 12;
	result
}

/// A name as the C++ code sees it: up to its first NUL.
fn c_name(name: &str) -> &[u8] {
	let bytes = name.as_bytes();
	&bytes[..bytes.iter().position(|&b| b == 0).unwrap_or(bytes.len())]
}

fn read_u32(data: &[u8], at: usize) -> u32 {
	u32::from_ne_bytes(data[at..at + 4].try_into().unwrap())
}

/// Information about one field, as `GetInfo()` reports it.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct FieldInfo {
	pub name: String,
	pub type_code: u32,
	pub count: u32,
	pub fixed_size: bool,
}

#[derive(Debug, Clone, PartialEq)]
pub struct Message {
	/// The public `what` member; synced into the header when flattened.
	pub what: u32,
	header: MessageHeader,
	fields: Vec<FieldHeader>,
	data: Vec<u8>,
}

impl Default for Message {
	fn default() -> Self {
		Message::new(0)
	}
}

impl Message {
	/// `BMessage(what)`.
	pub fn new(what: u32) -> Self {
		let header = MessageHeader {
			what,
			..MessageHeader::default()
		};
		Message {
			what,
			header,
			fields: Vec::new(),
			data: Vec::new(),
		}
	}

	pub fn header(&self) -> &MessageHeader {
		&self.header
	}

	/// The header as `Flatten()` writes it.
	pub fn flat_header(&self) -> MessageHeader {
		MessageHeader {
			what: self.what,
			..self.header
		}
	}

	/// `MakeEmpty()`: no fields, a fresh header (`what` stays).
	pub fn make_empty(&mut self) {
		self.header = MessageHeader {
			what: self.what,
			..MessageHeader::default()
		};
		self.fields.clear();
		self.data.clear();
	}

	pub fn is_empty(&self) -> bool {
		self.header.field_count == 0
	}

	pub fn target(&self) -> i32 {
		self.header.target
	}

	pub fn set_target(&mut self, token: i32) {
		self.header.target = token;
	}

	/// The messenger replies go to (`ReturnAddress()`).
	pub fn reply_to(&self) -> Messenger {
		Messenger::new(
			self.header.reply_team,
			self.header.reply_port,
			self.header.reply_target,
		)
	}

	pub fn set_reply(&mut self, messenger: Messenger) {
		self.header.reply_port = messenger.port;
		self.header.reply_target = messenger.token;
		self.header.reply_team = messenger.team;
	}

	pub fn flags(&self) -> u32 {
		self.header.flags
	}

	pub fn was_delivered(&self) -> bool {
		self.header.flags & flags::WAS_DELIVERED != 0
	}

	pub fn is_reply(&self) -> bool {
		self.header.flags & flags::IS_REPLY != 0
	}

	/// `IsSourceWaiting()`.
	pub fn is_source_waiting(&self) -> bool {
		self.header.flags & flags::REPLY_REQUIRED != 0 && self.header.flags & flags::REPLY_DONE == 0
	}

	pub fn was_dropped(&self) -> bool {
		self.header.flags & flags::WAS_DROPPED != 0
	}

	pub fn set_was_dropped(&mut self, dropped: bool) {
		if dropped {
			self.header.flags |= flags::WAS_DROPPED;
		} else {
			self.header.flags &= !flags::WAS_DROPPED;
		}
	}

	pub fn field_count(&self) -> usize {
		self.header.field_count as usize
	}

	fn field_name(&self, field: &FieldHeader) -> &[u8] {
		let start = field.offset as usize;
		let end = start + field.name_length as usize - 1;
		&self.data[start..end]
	}

	// #pragma mark - fields

	/// `_FindField()`: the index of the field called `name`.
	fn find_field(&self, name: &[u8], type_code: u32) -> Result<usize> {
		let header = &self.header;
		if header.field_count == 0 || self.data.is_empty() {
			return Err(Error::NAME_NOT_FOUND);
		}
		if header.hash_table_size == 0 || header.hash_table_size as usize > HASH_TABLE_SIZE {
			return Err(Error::BAD_VALUE);
		}

		let hash = hash_name(name) % header.hash_table_size;
		let mut next = header.hash_table[hash as usize];
		let mut steps = 0u32;
		while next >= 0 {
			// a corrupt next_field chain can loop
			if next as u32 >= header.field_count || steps >= header.field_count {
				return Err(Error::BAD_VALUE);
			}
			steps += 1;

			let field = &self.fields[next as usize];
			if field.flags & FIELD_FLAG_VALID == 0 {
				break;
			}
			if field.offset > header.data_size
				|| field.name_length as u32 > header.data_size - field.offset
			{
				return Err(Error::BAD_VALUE);
			}

			// strncmp() over name_length bytes, the stored NUL included
			let stored = &self.data
				[field.offset as usize..field.offset as usize + field.name_length as usize];
			if strncmp_eq(stored, name) {
				if type_code != B_ANY_TYPE && field.type_code != type_code {
					return Err(Error::BAD_TYPE);
				}
				return Ok(next as usize);
			}
			next = field.next_field;
		}
		Err(Error::NAME_NOT_FOUND)
	}

	/// `_ResizeData()`: makes room for (or removes) `change` bytes at
	/// `offset` and moves the fields behind it.
	fn resize_data(&mut self, offset: u32, change: i32) {
		if change == 0 {
			return;
		}
		let at = offset as usize;
		if change > 0 {
			let insert = vec![0u8; change as usize];
			self.data.splice(at..at, insert);
		} else {
			self.data.drain(at..at + (-change) as usize);
		}
		self.header.data_size = (self.header.data_size as i64 + change as i64) as u32;
		// _UpdateOffsets(): every counted field from there on moves
		for field in &mut self.fields[..self.header.field_count as usize] {
			if field.offset >= offset {
				field.offset = (field.offset as i64 + change as i64) as u32;
			}
		}
	}

	/// `_AddField()`: a new, empty field at the end of the data, appended
	/// to its hash chain.
	fn add_field(&mut self, name: &[u8], type_code: u32, fixed_size: bool) -> Result<usize> {
		let index = self.header.field_count as usize;
		let hash = (hash_name(name) % self.header.hash_table_size) as usize;
		if self.header.hash_table[hash] < 0 {
			self.header.hash_table[hash] = index as i32;
		} else {
			let mut at = self.header.hash_table[hash] as usize;
			while self.fields[at].next_field >= 0 {
				at = self.fields[at].next_field as usize;
			}
			self.fields[at].next_field = index as i32;
		}

		let name_length = name.len() + 1;
		if name_length > u16::MAX as usize {
			// The C++ field_header would truncate it.
			return Err(Error::BAD_VALUE);
		}
		let offset = self.header.data_size;
		self.fields.truncate(index);
		self.fields.push(FieldHeader {
			flags: 0,
			name_length: name_length as u16,
			type_code,
			count: 0,
			data_size: 0,
			offset,
			next_field: -1,
		});
		self.resize_data(offset, name_length as i32);
		let at = offset as usize;
		self.data[at..at + name.len()].copy_from_slice(name);
		self.data[at + name.len()] = 0;

		let field = &mut self.fields[index];
		field.flags = FIELD_FLAG_VALID;
		if fixed_size {
			field.flags |= FIELD_FLAG_FIXED_SIZE;
		}
		self.header.field_count += 1;
		Ok(index)
	}

	/// `_RemoveField()`.
	fn remove_field(&mut self, index: usize) {
		let field = self.fields[index];
		self.resize_data(
			field.offset,
			-((field.data_size + field.name_length as u32) as i32),
		);

		let index = index as i32;
		let mut next = field.next_field;
		if next > index {
			next -= 1;
		}
		let size = self.header.hash_table_size as usize;
		for slot in &mut self.header.hash_table[..size] {
			if *slot > index {
				*slot -= 1;
			} else if *slot == index {
				*slot = next;
			}
		}
		let count = self.header.field_count as usize;
		for other in &mut self.fields[..count] {
			if other.next_field > index {
				other.next_field -= 1;
			} else if other.next_field == index {
				other.next_field = next;
			}
		}
		self.fields.remove(index as usize);
		self.header.field_count -= 1;
	}

	/// `AddData()`. `fixed_size` fields hold items of one size back to
	/// back; the others prefix each item with its `uint32` size.
	pub fn add_data(
		&mut self,
		name: &str,
		type_code: u32,
		data: &[u8],
		fixed_size: bool,
	) -> Result<()> {
		if data.is_empty() {
			return Err(Error::BAD_VALUE);
		}
		let name = c_name(name);

		let index = match self.find_field(name, type_code) {
			Ok(index) => index,
			Err(Error::NAME_NOT_FOUND) => self.add_field(name, type_code, fixed_size)?,
			Err(error) => return Err(error),
		};

		let field = self.fields[index];
		let offset = field.offset + field.name_length as u32 + field.data_size;
		if field.flags & FIELD_FLAG_FIXED_SIZE != 0 {
			if field.count != 0 && (field.data_size / field.count) as usize != data.len() {
				return Err(Error::BAD_VALUE);
			}
			self.resize_data(offset, data.len() as i32);
			let at = offset as usize;
			self.data[at..at + data.len()].copy_from_slice(data);
			self.fields[index].data_size += data.len() as u32;
		} else {
			let change = data.len() + 4;
			self.resize_data(offset, change as i32);
			let at = offset as usize;
			self.data[at..at + 4].copy_from_slice(&(data.len() as u32).to_ne_bytes());
			self.data[at + 4..at + change].copy_from_slice(data);
			self.fields[index].data_size += change as u32;
		}
		self.fields[index].count += 1;
		Ok(())
	}

	/// Where item `index` of a field starts (its size prefix, for
	/// variable-size fields) and how many bytes it takes, prefix included.
	fn item_span(&self, field: &FieldHeader, index: u32) -> (usize, usize) {
		let start = (field.offset + field.name_length as u32) as usize;
		if field.flags & FIELD_FLAG_FIXED_SIZE != 0 {
			let size = (field.data_size / field.count) as usize;
			(start + index as usize * size, size)
		} else {
			let mut at = start;
			for _ in 0..index {
				at += read_u32(&self.data, at) as usize + 4;
			}
			(at, read_u32(&self.data, at) as usize + 4)
		}
	}

	/// `FindData()`: item `index` of the field `name`.
	pub fn find_data(&self, name: &str, type_code: u32, index: i32) -> Result<&[u8]> {
		let field = self.fields[self.find_field(c_name(name), type_code)?];
		if index < 0 || index as u32 >= field.count {
			return Err(Error::BAD_INDEX);
		}
		let (at, size) = self.item_span(&field, index as u32);
		if field.flags & FIELD_FLAG_FIXED_SIZE != 0 {
			Ok(&self.data[at..at + size])
		} else {
			Ok(&self.data[at + 4..at + size])
		}
	}

	/// `ReplaceData()`.
	pub fn replace_data(
		&mut self,
		name: &str,
		type_code: u32,
		index: i32,
		data: &[u8],
	) -> Result<()> {
		if data.is_empty() {
			return Err(Error::BAD_VALUE);
		}
		let field_index = self.find_field(c_name(name), type_code)?;
		let field = self.fields[field_index];
		if index < 0 || index as u32 >= field.count {
			return Err(Error::BAD_INDEX);
		}
		let (at, size) = self.item_span(&field, index as u32);
		if field.flags & FIELD_FLAG_FIXED_SIZE != 0 {
			if size != data.len() {
				return Err(Error::BAD_VALUE);
			}
			self.data[at..at + size].copy_from_slice(data);
		} else {
			// The C++ code resizes at the item's size prefix by the
			// difference, then rewrites prefix and data from there.
			let change = data.len() as i32 - (size as i32 - 4);
			self.resize_data(at as u32, change);
			self.data[at..at + 4].copy_from_slice(&(data.len() as u32).to_ne_bytes());
			self.data[at + 4..at + 4 + data.len()].copy_from_slice(data);
			self.fields[field_index].data_size = (field.data_size as i64 + change as i64) as u32;
		}
		Ok(())
	}

	/// `RemoveData()`: item `index` of the field; the field goes with its
	/// last item.
	pub fn remove_data(&mut self, name: &str, index: i32) -> Result<()> {
		if index < 0 {
			return Err(Error::BAD_INDEX);
		}
		let field_index = self.find_field(c_name(name), B_ANY_TYPE)?;
		let field = self.fields[field_index];
		if index as u32 >= field.count {
			return Err(Error::BAD_INDEX);
		}
		if field.count == 1 {
			self.remove_field(field_index);
			return Ok(());
		}
		let (at, size) = self.item_span(&field, index as u32);
		self.resize_data(at as u32, -(size as i32));
		let field = &mut self.fields[field_index];
		field.data_size -= size as u32;
		field.count -= 1;
		Ok(())
	}

	/// `RemoveName()`.
	pub fn remove_name(&mut self, name: &str) -> Result<()> {
		let index = self.find_field(c_name(name), B_ANY_TYPE)?;
		self.remove_field(index);
		Ok(())
	}

	/// `HasData()`.
	pub fn has_data(&self, name: &str, type_code: u32, index: i32) -> bool {
		match self.find_field(c_name(name), type_code) {
			Ok(i) => index >= 0 && (index as u32) < self.fields[i].count,
			Err(_) => false,
		}
	}

	/// `SetData()`: replaces item 0, or adds the field.
	pub fn set_data(
		&mut self,
		name: &str,
		type_code: u32,
		data: &[u8],
		fixed_size: bool,
	) -> Result<()> {
		if data.is_empty() {
			return Err(Error::BAD_VALUE);
		}
		if self.replace_data(name, type_code, 0, data).is_ok() {
			return Ok(());
		}
		self.add_data(name, type_code, data, fixed_size)
	}

	/// `GetInfo(name, ...)`.
	pub fn get_info(&self, name: &str) -> Result<FieldInfo> {
		let field = self.fields[self.find_field(c_name(name), B_ANY_TYPE)?];
		Ok(self.info_of(&field))
	}

	fn info_of(&self, field: &FieldHeader) -> FieldInfo {
		FieldInfo {
			name: String::from_utf8_lossy(self.field_name(field)).into_owned(),
			type_code: field.type_code,
			count: field.count,
			fixed_size: field.flags & FIELD_FLAG_FIXED_SIZE != 0,
		}
	}

	/// `GetInfo(type, index, ...)`: the `index`th field of `type_code`
	/// (`B_ANY_TYPE` for any), in the order they were added.
	pub fn get_info_at(&self, type_code: u32, index: i32) -> Result<FieldInfo> {
		if index < 0 || index as usize >= self.field_count() {
			return Err(Error::BAD_INDEX);
		}
		let fields = &self.fields[..self.field_count()];
		if type_code == B_ANY_TYPE {
			return Ok(self.info_of(&fields[index as usize]));
		}
		let mut matching = fields
			.iter()
			.filter(|f| f.type_code == type_code)
			.peekable();
		if matching.peek().is_none() {
			return Err(Error::BAD_TYPE);
		}
		matching
			.nth(index as usize)
			.map(|f| self.info_of(f))
			.ok_or(Error::BAD_INDEX)
	}

	/// `CountNames()`.
	pub fn count_names(&self, type_code: u32) -> usize {
		self.fields[..self.field_count()]
			.iter()
			.filter(|f| type_code == B_ANY_TYPE || f.type_code == type_code)
			.count()
	}

	/// Every field, in the order they were added.
	pub fn fields(&self) -> impl Iterator<Item = FieldInfo> + '_ {
		self.fields[..self.field_count()]
			.iter()
			.map(|f| self.info_of(f))
	}

	// #pragma mark - typed accessors

	/// Adds a fixed-size value of `type_code`.
	pub fn add<T: ToWire>(&mut self, name: &str, type_code: u32, value: &T) -> Result<()> {
		let mut bytes = vec![0u8; core::mem::size_of::<T>()];
		value.write_wire(&mut bytes);
		self.add_data(name, type_code, &bytes, true)
	}

	/// Finds a fixed-size value of `type_code`.
	pub fn find<T: FromWire>(&self, name: &str, type_code: u32, index: i32) -> Result<T> {
		let bytes = self.find_data(name, type_code, index)?;
		if bytes.len() != core::mem::size_of::<T>() {
			return Err(Error::BAD_VALUE);
		}
		Ok(T::from_wire(bytes))
	}

	/// `Replace...()` of a fixed-size value.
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

	/// `Set...()` of a fixed-size value.
	pub fn set<T: ToWire>(&mut self, name: &str, type_code: u32, value: &T) -> Result<()> {
		let mut bytes = vec![0u8; core::mem::size_of::<T>()];
		value.write_wire(&mut bytes);
		self.set_data(name, type_code, &bytes, true)
	}

	/// `AddString()`: the bytes and a NUL, variable size. Stops at an
	/// embedded NUL, as `strlen()` would.
	pub fn add_string(&mut self, name: &str, string: &str) -> Result<()> {
		let bytes = c_name(string);
		let mut data = Vec::with_capacity(bytes.len() + 1);
		data.extend_from_slice(bytes);
		data.push(0);
		self.add_data(name, B_STRING_TYPE, &data, false)
	}

	/// `FindString()`: the string without its NUL.
	pub fn find_string(&self, name: &str, index: i32) -> Result<&[u8]> {
		let bytes = self.find_data(name, B_STRING_TYPE, index)?;
		Ok(&bytes[..bytes.iter().position(|&b| b == 0).unwrap_or(bytes.len())])
	}

	/// `ReplaceString()`.
	pub fn replace_string(&mut self, name: &str, index: i32, string: &str) -> Result<()> {
		let mut data = c_name(string).to_vec();
		data.push(0);
		self.replace_data(name, B_STRING_TYPE, index, &data)
	}

	/// `AddMessage()`: the flattened message, variable size.
	pub fn add_message(&mut self, name: &str, message: &Message) -> Result<()> {
		self.add_data(name, B_MESSAGE_TYPE, &message.flatten(), false)
	}

	/// `FindMessage()`.
	pub fn find_message(&self, name: &str, index: i32) -> Result<Message> {
		Message::unflatten(self.find_data(name, B_MESSAGE_TYPE, index)?)
	}

	/// `AddPointer()`: a pointer-sized value, meaningful only to the team
	/// that put it there.
	pub fn add_pointer(&mut self, name: &str, pointer: usize) -> Result<()> {
		self.add(name, B_POINTER_TYPE, &(pointer as u64))
	}

	pub fn find_pointer(&self, name: &str, index: i32) -> Result<usize> {
		self.find::<u64>(name, B_POINTER_TYPE, index)
			.map(|p| p as usize)
	}

	pub fn add_messenger(&mut self, name: &str, messenger: Messenger) -> Result<()> {
		self.add(name, B_MESSENGER_TYPE, &messenger)
	}

	pub fn find_messenger(&self, name: &str, index: i32) -> Result<Messenger> {
		self.find(name, B_MESSENGER_TYPE, index)
	}

	// #pragma mark - flattening

	/// `FlattenedSize()`.
	pub fn flattened_size(&self) -> usize {
		MESSAGE_HEADER_SIZE + self.field_count() * FIELD_HEADER_SIZE + self.data.len()
	}

	/// `Flatten()`: the header (with `what` synced in), the field headers,
	/// the data.
	pub fn flatten(&self) -> Vec<u8> {
		let mut out = vec![0u8; self.flattened_size()];
		self.flatten_into(&mut out, self.flat_header());
		out
	}

	fn flatten_into(&self, out: &mut [u8], header: MessageHeader) {
		header.write_wire(&mut out[..MESSAGE_HEADER_SIZE]);
		let mut at = MESSAGE_HEADER_SIZE;
		for field in &self.fields[..self.field_count()] {
			field.write_wire(&mut out[at..at + FIELD_HEADER_SIZE]);
			at += FIELD_HEADER_SIZE;
		}
		out[at..at + self.data.len()].copy_from_slice(&self.data);
	}

	/// `Unflatten()` of a native message. A message passed by area cannot
	/// be read this way; see [`unflatten_with`](Self::unflatten_with).
	pub fn unflatten(buffer: &[u8]) -> Result<Message> {
		Self::unflatten_impl(buffer, None::<&be_kernel::MemKernel>)
	}

	/// `Unflatten()`, reading the fields and data of a message passed by
	/// area out of that area (and deleting it, as the C++ receiver does
	/// once the message is done with).
	pub fn unflatten_with<K: Kernel>(buffer: &[u8], kernel: &K) -> Result<Message> {
		Self::unflatten_impl(buffer, Some(kernel))
	}

	fn unflatten_impl<K: Kernel>(buffer: &[u8], kernel: Option<&K>) -> Result<Message> {
		if buffer.len() < 4 {
			return Err(Error::BAD_VALUE);
		}
		if read_u32(buffer, 0) != MESSAGE_FORMAT {
			// MessageAdapter's formats are not ported.
			return Err(Error::NOT_A_MESSAGE);
		}
		if buffer.len() < MESSAGE_HEADER_SIZE {
			return Err(Error::BAD_VALUE);
		}
		let mut header = MessageHeader::from_wire(&buffer[..MESSAGE_HEADER_SIZE]);
		if header.flags & flags::VALID == 0
			|| header.field_count > MAX_UNFLATTEN_FIELDS
			|| header.data_size > MAX_UNFLATTEN_DATA
		{
			return Err(Error::BAD_VALUE);
		}

		let fields_size = header.field_count as usize * FIELD_HEADER_SIZE;
		let body_size = fields_size + header.data_size as usize;
		let body: Vec<u8>;
		let body: &[u8] = if header.flags & flags::PASS_BY_AREA != 0 && header.message_area >= 0 {
			header.flags &= !flags::PASS_BY_AREA;
			if body_size == 0 {
				&[]
			} else {
				let kernel = kernel.ok_or(Error::BAD_VALUE)?;
				let mut copy = vec![0u8; body_size];
				kernel.receive_area(header.message_area, &mut copy)?;
				body = copy;
				&body
			}
		} else {
			let rest = &buffer[MESSAGE_HEADER_SIZE..];
			if rest.len() < body_size {
				return Err(Error::BAD_VALUE);
			}
			&rest[..body_size]
		};
		// Read out of the area into our own buffers, as after
		// _CopyForWrite(): the message no longer refers to an area.
		header.message_area = -1;

		let fields = body[..fields_size]
			.chunks_exact(FIELD_HEADER_SIZE)
			.map(FieldHeader::from_wire)
			.collect();
		let data = body[fields_size..].to_vec();
		let message = Message {
			what: header.what,
			header,
			fields,
			data,
		};
		message.validate()?;
		Ok(message)
	}

	/// `_ValidateMessage()`.
	fn validate(&self) -> Result<()> {
		let header = &self.header;
		if header.hash_table_size == 0 || header.hash_table_size as usize > HASH_TABLE_SIZE {
			return Err(Error::BAD_VALUE);
		}
		for &slot in &header.hash_table {
			if slot < -1 || (slot >= 0 && slot as u32 >= header.field_count) {
				return Err(Error::BAD_VALUE);
			}
		}
		for field in &self.fields {
			if field.next_field < -1
				|| (field.next_field >= 0 && field.next_field as u32 >= header.field_count)
			{
				return Err(Error::BAD_VALUE);
			}
			let (name_length, data_size, offset) =
				(field.name_length as u32, field.data_size, field.offset);
			if name_length == 0
				|| name_length > header.data_size
				|| offset > header.data_size
				|| name_length > header.data_size - offset
				|| data_size > header.data_size - offset - name_length
			{
				return Err(Error::BAD_VALUE);
			}
		}
		Ok(())
	}

	// #pragma mark - sending

	/// `_SendMessage()` to a port of another team: the message flattened
	/// (or, with more than ten pages of data, its header and an area handed
	/// to `port_owner`), written with code `kPortMessageCode`.
	///
	/// `reply_to` is where replies go; when it has no port, the message's
	/// own reply address is used, and when that has none either,
	/// `default_reply` (the C++ code uses `be_app_messenger`). `timeout` is
	/// relative; `None` waits.
	#[allow(clippy::too_many_arguments)]
	pub fn send<K: Kernel>(
		&mut self,
		kernel: &K,
		port: port_id,
		port_owner: team_id,
		token: i32,
		timeout: Option<bigtime_t>,
		reply_required: bool,
		reply_to: Messenger,
		default_reply: Messenger,
	) -> Result<()> {
		if self.header.flags & flags::OWNS_VREFS != 0 {
			// Its vref caps would not travel.
			return Err(Error::BAD_VALUE);
		}

		let mut header = self.flat_header();
		let mut buffer;
		let pass_by_area = self.header.data_size > PASS_BY_AREA_THRESHOLD;
		if pass_by_area {
			// _FlattenToArea()
			header.message_area = -1;
			if header.field_count != 0 || header.data_size != 0 {
				let fields_size = self.field_count() * FIELD_HEADER_SIZE;
				let mut body = vec![0u8; fields_size + self.data.len()];
				for (field, out) in self
					.fields
					.iter()
					.zip(body.chunks_exact_mut(FIELD_HEADER_SIZE))
				{
					field.write_wire(out);
				}
				body[fields_size..].copy_from_slice(&self.data);
				let size = (body.len() + PAGE_SIZE) & !(PAGE_SIZE - 1);
				let team = if port_owner < 0 {
					kernel.port_team(port)?
				} else {
					port_owner
				};
				header.message_area = kernel.send_area(&body, size, team)?;
				header.flags |= flags::PASS_BY_AREA;
			}
			buffer = vec![0u8; MESSAGE_HEADER_SIZE];
		} else {
			buffer = vec![0u8; self.flattened_size()];
		}

		let mut reply = reply_to;
		if reply.port < 0 || kernel.port_team(reply.port).is_err() {
			reply = self.reply_to();
			if reply.port < 0 || kernel.port_team(reply.port).is_err() {
				reply = default_reply;
			}
		}

		if reply_required {
			header.flags |= flags::REPLY_REQUIRED;
			header.flags &= !flags::REPLY_DONE;
		}
		header.target = token;
		header.reply_team = reply.team;
		header.reply_port = reply.port;
		header.reply_target = reply.token;
		header.flags |= flags::WAS_DELIVERED;

		if pass_by_area {
			header.write_wire(&mut buffer);
		} else {
			self.flatten_into(&mut buffer, header);
		}

		let timeout = timeout.filter(|&t| t != INFINITE_TIMEOUT);
		let result =
			be_kernel::status(kernel.write_port(port, PORT_MESSAGE_CODE, &buffer, &[], timeout));
		if result.is_ok() && self.is_source_waiting() {
			// the forwarded message will handle the reply
			self.header.flags |= flags::REPLY_DONE;
		}
		result
	}
}

/// `strncmp(stored, name, stored.len()) == 0` where `stored` ends in the
/// NUL the C++ code stored and `name` is a C string.
fn strncmp_eq(stored: &[u8], name: &[u8]) -> bool {
	for (i, &s) in stored.iter().enumerate() {
		let n = name.get(i).copied().unwrap_or(0);
		if s != n {
			return false;
		}
		if s == 0 {
			return true;
		}
	}
	true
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

#[cfg(test)]
mod tests {
	use super::*;

	#[test]
	fn constants() {
		assert_eq!(MESSAGE_FORMAT, 0x31464d48);
		assert_eq!(B_STRING_TYPE, u32::from_be_bytes(*b"CSTR"));
	}

	#[test]
	fn add_find_remove() {
		let mut m = Message::new(0x1234);
		m.add_int32("a", 1).unwrap();
		m.add_int32("a", 2).unwrap();
		m.add_string("s", "hello").unwrap();
		m.add_string("s", "").unwrap();
		assert_eq!(m.find_int32("a", 1).unwrap(), 2);
		assert_eq!(m.find_string("s", 0).unwrap(), b"hello");
		assert_eq!(m.find_string("s", 1).unwrap(), b"");
		assert_eq!(m.find_int32("s", 0), Err(Error::BAD_TYPE));
		assert_eq!(m.find_int32("x", 0), Err(Error::NAME_NOT_FOUND));
		assert_eq!(m.add_int64("a", 5), Err(Error::BAD_TYPE));
		m.replace_string("s", 0, "a longer string").unwrap();
		assert_eq!(m.find_string("s", 0).unwrap(), b"a longer string");
		assert_eq!(m.find_string("s", 1).unwrap(), b"");
		m.remove_data("a", 0).unwrap();
		assert_eq!(m.find_int32("a", 0).unwrap(), 2);
		m.remove_name("a").unwrap();
		assert!(!m.has_data("a", B_ANY_TYPE, 0));
		assert_eq!(m.find_string("s", 0).unwrap(), b"a longer string");

		let flat = m.flatten();
		let back = Message::unflatten(&flat).unwrap();
		assert_eq!(back.flatten(), flat);
		assert_eq!(back.what, 0x1234);
	}

	#[test]
	fn nested_messages() {
		let mut inner = Message::new(7);
		inner.add_float("f", 1.5).unwrap();
		let mut outer = Message::new(8);
		outer.add_message("m", &inner).unwrap();
		assert_eq!(
			outer
				.find_message("m", 0)
				.unwrap()
				.find_float("f", 0)
				.unwrap(),
			1.5
		);
	}

	#[test]
	fn send_and_receive() {
		let kernel = be_kernel::MemKernel::new();
		let port = kernel.create_port(5);
		let reply_port = kernel.create_port(9);
		let mut m = Message::new(42);
		m.add_int32("x", 3).unwrap();
		m.send(
			&kernel,
			port,
			5,
			77,
			None,
			true,
			Messenger::new(9, reply_port, 3),
			Messenger::default(),
		)
		.unwrap();
		let (code, bytes, _) = kernel.take(port).unwrap();
		assert_eq!(code, PORT_MESSAGE_CODE);
		let got = Message::unflatten(&bytes).unwrap();
		assert_eq!(got.target(), 77);
		assert!(got.was_delivered() && got.is_source_waiting());
		assert_eq!(got.reply_to(), Messenger::new(9, reply_port, 3));
		assert_eq!(got.find_int32("x", 0).unwrap(), 3);

		// more than ten pages of data: through an area
		let mut big = Message::new(1);
		big.add_data("blob", B_RAW_TYPE, &vec![5u8; 50_000], false)
			.unwrap();
		big.send(
			&kernel,
			port,
			5,
			1,
			None,
			false,
			Messenger::default(),
			Messenger::default(),
		)
		.unwrap();
		let (_, bytes, _) = kernel.take(port).unwrap();
		assert_eq!(bytes.len(), MESSAGE_HEADER_SIZE);
		let got = Message::unflatten_with(&bytes, &kernel).unwrap();
		assert_eq!(
			got.find_data("blob", B_RAW_TYPE, 0).unwrap(),
			&vec![5u8; 50_000][..]
		);
		assert_eq!(kernel.area_count(), 0);
	}
}
