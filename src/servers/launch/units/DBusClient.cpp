/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "DBusClient.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>


namespace units {


static const char* const kDefaultSystemBus = "/run/dbus/system_bus_socket";
static const char* const kBusName = "org.freedesktop.DBus";
static const char* const kBusPath = "/org/freedesktop/DBus";
static const char* const kBusInterface = "org.freedesktop.DBus";
static const size_t kMaxAuthLine = 1024;
static const uint32_t kMaxHeaderFields = 1 << 26;
	// the specification's array limit

// header field codes (D-Bus Specification, "Message Format")
enum {
	FIELD_PATH = 1,
	FIELD_INTERFACE = 2,
	FIELD_MEMBER = 3,
	FIELD_ERROR_NAME = 4,
	FIELD_REPLY_SERIAL = 5,
	FIELD_DESTINATION = 6,
	FIELD_SENDER = 7,
	FIELD_SIGNATURE = 8,
	FIELD_UNIX_FDS = 9
};


DBusMessage::DBusMessage()
	:
	type(DBUS_INVALID),
	flags(0),
	bigEndian(false),
	serial(0),
	replySerial(0)
{
}


// #pragma mark - reading


/*!	Reads marshalled values from \a data between \a position and \a limit;
	alignment counts from offset 0 of \a data.
*/
class DBusReader {
public:
	DBusReader(const std::string& data, size_t position, size_t limit,
			bool bigEndian)
		:
		fData(data),
		fPosition(position),
		fLimit(limit),
		fBigEndian(bigEndian)
	{
	}

	size_t Position() const { return fPosition; }

	bool Align(size_t alignment)
	{
		size_t aligned = (fPosition + alignment - 1) / alignment * alignment;
		if (aligned > fLimit)
			return false;
		for (size_t i = fPosition; i < aligned; i++) {
			if (fData[i] != '\0')
				return false;
					// padding is nul bytes
		}
		fPosition = aligned;
		return true;
	}

	bool Byte(uint8_t& value)
	{
		if (fPosition + 1 > fLimit)
			return false;
		value = (uint8_t)fData[fPosition++];
		return true;
	}

	bool Uint32(uint32_t& value)
	{
		if (!Align(4) || fPosition + 4 > fLimit)
			return false;
		const unsigned char* bytes
			= (const unsigned char*)fData.data() + fPosition;
		value = fBigEndian
			? ((uint32_t)bytes[0] << 24 | (uint32_t)bytes[1] << 16
				| (uint32_t)bytes[2] << 8 | bytes[3])
			: ((uint32_t)bytes[3] << 24 | (uint32_t)bytes[2] << 16
				| (uint32_t)bytes[1] << 8 | bytes[0]);
		fPosition += 4;
		return true;
	}

	bool Skip(size_t alignment, size_t size)
	{
		if (!Align(alignment) || fPosition + size > fLimit)
			return false;
		fPosition += size;
		return true;
	}

	//!	\a length bytes, then a nul; no other nul in them
	bool Text(size_t length, std::string& value)
	{
		if (length > fLimit - fPosition || fLimit - fPosition - length < 1)
			return false;
		const char* start = fData.data() + fPosition;
		if (memchr(start, '\0', length) != NULL || start[length] != '\0')
			return false;
		value.assign(start, length);
		fPosition += length + 1;
		return true;
	}

	bool String(std::string& value)
	{
		uint32_t length;
		return Uint32(length) && Text(length, value);
	}

	bool Signature(std::string& value)
	{
		uint8_t length;
		return Byte(length) && Text(length, value);
	}

private:
	const std::string&	fData;
	size_t				fPosition;
	size_t				fLimit;
	bool				fBigEndian;
};


static bool
valid_signature_codes(const std::string& signature)
{
	static const char* const kCodes = "ybnqiuxtdsogavh(){}";
	for (size_t i = 0; i < signature.size(); i++) {
		if (strchr(kCodes, signature[i]) == NULL)
			return false;
	}
	return true;
}


/*!	Reads a header field's value of the basic type \a code into \a text
	(strings) or \a number (UINT32); other basic types are skipped.
	Containers are not accepted in header fields here.
*/
static bool
read_basic(DBusReader& reader, char code, std::string& text, uint32_t& number)
{
	switch (code) {
		case 's':
		case 'o':
			return reader.String(text);
		case 'g':
			return reader.Signature(text) && valid_signature_codes(text);
		case 'u':
		case 'i':
			return reader.Uint32(number);
		case 'b':
			return reader.Uint32(number) && number <= 1;
		case 'h':
			return reader.Uint32(number);
		case 'y':
			return reader.Skip(1, 1);
		case 'n':
		case 'q':
			return reader.Skip(2, 2);
		case 'x':
		case 't':
		case 'd':
			return reader.Skip(8, 8);
		default:
			return false;
	}
}


static DBusParseResult
invalid(std::string* error, const char* text)
{
	if (error != NULL)
		*error = text;
	return DBUS_PARSE_INVALID;
}


DBusParseResult
dbus_parse_message(const std::string& data, DBusMessage& message,
	size_t& length, std::string* error)
{
	if (data.size() < 16)
		return DBUS_PARSE_INCOMPLETE;
	DBusMessage result;
	if (data[0] == 'l')
		result.bigEndian = false;
	else if (data[0] == 'B')
		result.bigEndian = true;
	else
		return invalid(error, "unknown byte order");
	result.type = (uint8_t)data[1];
	result.flags = (uint8_t)data[2];
	if (data[3] != 1)
		return invalid(error, "unknown protocol version");
	if (result.type == DBUS_INVALID)
		return invalid(error, "message type 0");

	DBusReader fixed(data, 4, 16, result.bigEndian);
	uint32_t bodyLength, fieldsLength;
	fixed.Uint32(bodyLength);
	fixed.Uint32(result.serial);
	fixed.Uint32(fieldsLength);
	if (result.serial == 0)
		return invalid(error, "serial 0");
	if (fieldsLength > kMaxHeaderFields)
		return invalid(error, "header fields too long");
	uint64_t headerEnd = 16 + (uint64_t)fieldsLength;
	uint64_t bodyStart = (headerEnd + 7) / 8 * 8;
	uint64_t total = bodyStart + bodyLength;
	if (total > kDBusMaxMessage)
		return invalid(error, "message too long");
	if (data.size() < total)
		return DBUS_PARSE_INCOMPLETE;

	// a(yv): structs aligned to 8
	DBusReader fields(data, 16, (size_t)headerEnd, result.bigEndian);
	bool hasUnixFds = false;
	while (fields.Position() < headerEnd) {
		uint8_t code;
		std::string signature;
		if (!fields.Align(8) || !fields.Byte(code)
			|| !fields.Signature(signature))
			return invalid(error, "malformed header field");
		if (signature.size() != 1 || strchr("ybnqiuxtdsogh", signature[0])
				== NULL)
			return invalid(error, "header field of an unsupported type");

		char expected = 0;
		switch (code) {
			case FIELD_PATH: expected = 'o'; break;
			case FIELD_INTERFACE:
			case FIELD_MEMBER:
			case FIELD_ERROR_NAME:
			case FIELD_DESTINATION:
			case FIELD_SENDER: expected = 's'; break;
			case FIELD_REPLY_SERIAL:
			case FIELD_UNIX_FDS: expected = 'u'; break;
			case FIELD_SIGNATURE: expected = 'g'; break;
			default: break;
				// unknown fields are ignored
		}
		if (expected != 0 && signature[0] != expected)
			return invalid(error, "header field of the wrong type");
		std::string text;
		uint32_t number = 0;
		if (!read_basic(fields, signature[0], text, number))
			return invalid(error, "malformed header field value");
		switch (code) {
			case FIELD_PATH:
				if (!dbus_valid_object_path(text))
					return invalid(error, "invalid object path");
				result.path = text;
				break;
			case FIELD_INTERFACE: result.interface = text; break;
			case FIELD_MEMBER: result.member = text; break;
			case FIELD_ERROR_NAME: result.errorName = text; break;
			case FIELD_DESTINATION: result.destination = text; break;
			case FIELD_SENDER: result.sender = text; break;
			case FIELD_SIGNATURE: result.signature = text; break;
			case FIELD_REPLY_SERIAL:
				if (number == 0)
					return invalid(error, "reply serial 0");
				result.replySerial = number;
				break;
			case FIELD_UNIX_FDS:
				hasUnixFds = number != 0;
				break;
		}
	}
	for (uint64_t i = headerEnd; i < bodyStart; i++) {
		if (data[i] != '\0')
			return invalid(error, "header padding is not nul");
	}
	if (hasUnixFds)
		return invalid(error, "file descriptors were not negotiated");

	switch (result.type) {
		case DBUS_METHOD_CALL:
			if (result.path.empty() || result.member.empty())
				return invalid(error, "method call without path or member");
			break;
		case DBUS_METHOD_RETURN:
			if (result.replySerial == 0)
				return invalid(error, "method return without reply serial");
			break;
		case DBUS_ERROR:
			if (result.replySerial == 0 || result.errorName.empty())
				return invalid(error, "error without reply serial or name");
			break;
		case DBUS_SIGNAL:
			if (result.path.empty() || result.interface.empty()
				|| result.member.empty())
				return invalid(error, "signal without path, interface or "
					"member");
			break;
		default:
			break;
				// unknown types are ignored by the caller
	}
	if (bodyLength > 0 && result.signature.empty())
		return invalid(error, "body without a signature");

	result.body = data.substr((size_t)bodyStart, bodyLength);
	message = result;
	length = (size_t)total;
	return DBUS_PARSE_OK;
}


bool
dbus_body_boolean(const DBusMessage& message, bool& value)
{
	if (message.signature != "b" || message.body.size() != 4)
		return false;
	DBusReader reader(message.body, 0, 4, message.bigEndian);
	uint32_t number;
	if (!reader.Uint32(number) || number > 1)
		return false;
	value = number == 1;
	return true;
}


bool
dbus_body_string(const DBusMessage& message, std::string& value)
{
	if (message.signature.empty() || message.signature[0] != 's')
		return false;
	DBusReader reader(message.body, 0, message.body.size(),
		message.bigEndian);
	return reader.String(value);
}


// #pragma mark - writing


static void
put_uint32(std::string& data, uint32_t value)
{
	data += (char)(value & 0xff);
	data += (char)((value >> 8) & 0xff);
	data += (char)((value >> 16) & 0xff);
	data += (char)((value >> 24) & 0xff);
}


static void
pad(std::string& data, size_t alignment)
{
	while (data.size() % alignment != 0)
		data += '\0';
}


static void
put_string(std::string& data, const std::string& text)
{
	pad(data, 4);
	put_uint32(data, (uint32_t)text.size());
	data += text;
	data += '\0';
}


static void
put_field(std::string& data, uint8_t code, char type, const std::string& text)
{
	pad(data, 8);
	data += (char)code;
	data += (char)1;
	data += type;
	data += '\0';
	if (type == 'g') {
		data += (char)text.size();
		data += text;
		data += '\0';
	} else
		put_string(data, text);
}


std::string
dbus_marshal_string(const std::string& text)
{
	std::string data;
	put_string(data, text);
	return data;
}


std::string
dbus_method_call(uint32_t serial, const std::string& destination,
	const std::string& path, const std::string& interface,
	const std::string& member, const std::string& signature,
	const std::string& body)
{
	std::string data;
	data += 'l';
	data += (char)DBUS_METHOD_CALL;
	data += '\0';	// flags: a reply is expected, auto-start allowed
	data += (char)1;
	put_uint32(data, (uint32_t)body.size());
	put_uint32(data, serial);
	put_uint32(data, 0);	// the fields' length, below

	put_field(data, FIELD_PATH, 'o', path);
	if (!interface.empty())
		put_field(data, FIELD_INTERFACE, 's', interface);
	put_field(data, FIELD_MEMBER, 's', member);
	if (!destination.empty())
		put_field(data, FIELD_DESTINATION, 's', destination);
	if (!signature.empty())
		put_field(data, FIELD_SIGNATURE, 'g', signature);

	uint32_t fieldsLength = (uint32_t)(data.size() - 16);
	for (int i = 0; i < 4; i++)
		data[12 + i] = (char)((fieldsLength >> (8 * i)) & 0xff);
	pad(data, 8);
	data += body;
	return data;
}


// #pragma mark - names and addresses


static bool
name_character(char c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
		|| (c >= '0' && c <= '9') || c == '_' || c == '-';
}


bool
dbus_valid_bus_name(const std::string& name)
{
	if (name.empty() || name.size() > 255 || name[0] == '.')
		return false;
	bool unique = name[0] == ':';
	size_t start = unique ? 1 : 0;
	bool hasPeriod = false;
	size_t elementStart = start;
	for (size_t i = start; i <= name.size(); i++) {
		if (i == name.size() || name[i] == '.') {
			if (i == elementStart)
				return false;
					// an empty element
			if (!unique && name[elementStart] >= '0'
				&& name[elementStart] <= '9')
				return false;
			if (i < name.size())
				hasPeriod = true;
			elementStart = i + 1;
			continue;
		}
		if (!name_character(name[i]))
			return false;
	}
	return hasPeriod;
}


bool
dbus_valid_object_path(const std::string& path)
{
	if (path.empty() || path[0] != '/')
		return false;
	if (path.size() == 1)
		return true;
	if (path[path.size() - 1] == '/')
		return false;
	for (size_t i = 1; i < path.size(); i++) {
		char c = path[i];
		if (c == '/') {
			if (path[i - 1] == '/')
				return false;
		} else if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
				|| (c >= '0' && c <= '9') || c == '_'))
			return false;
	}
	return true;
}


static int
hex_digit(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}


std::string
dbus_system_bus_path(const char* address)
{
	if (address == NULL)
		return kDefaultSystemBus;
	std::string text = address;
	// addresses separated by ';', "transport:key=value,key=value"
	size_t start = 0;
	while (start <= text.size()) {
		size_t end = text.find(';', start);
		if (end == std::string::npos)
			end = text.size();
		std::string one = text.substr(start, end - start);
		start = end + 1;
		if (one.compare(0, 5, "unix:") != 0)
			continue;
		size_t keyStart = 5;
		while (keyStart <= one.size()) {
			size_t keyEnd = one.find(',', keyStart);
			if (keyEnd == std::string::npos)
				keyEnd = one.size();
			std::string pair = one.substr(keyStart, keyEnd - keyStart);
			keyStart = keyEnd + 1;
			if (pair.compare(0, 5, "path=") != 0)
				continue;
			std::string value;
			bool valid = true;
			for (size_t i = 5; i < pair.size() && valid; i++) {
				if (pair[i] != '%') {
					value += pair[i];
					continue;
				}
				int high = i + 2 < pair.size() ? hex_digit(pair[i + 1]) : -1;
				int low = i + 2 < pair.size() ? hex_digit(pair[i + 2]) : -1;
				if (high < 0 || low < 0 || (high == 0 && low == 0))
					valid = false;
				else
					value += (char)(high * 16 + low);
				i += 2;
			}
			if (valid && !value.empty() && value[0] == '/')
				return value;
		}
	}
	return kDefaultSystemBus;
}


std::string
dbus_auth_line(uid_t uid)
{
	char decimal[24];
	snprintf(decimal, sizeof(decimal), "%lu", (unsigned long)uid);
	std::string line = "AUTH EXTERNAL ";
	for (const char* c = decimal; *c != '\0'; c++) {
		char hex[3];
		snprintf(hex, sizeof(hex), "%02x", (unsigned char)*c);
		line += hex;
	}
	return line + "\r\n";
}


// #pragma mark - DBusConnection


static int64_t
now_microseconds()
{
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	return (int64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000;
}


static bool
wait_ready(int fd, short events, int64_t deadline)
{
	while (true) {
		int64_t left = deadline - now_microseconds();
		if (left <= 0)
			return false;
		int timeout = left > INT_MAX / 1000 ? INT_MAX
			: (int)((left + 999) / 1000);
		struct pollfd pfd = { fd, events, 0 };
		int result = poll(&pfd, 1, timeout);
		if (result > 0)
			return true;
		if (result < 0 && errno != EINTR)
			return false;
	}
}


static void
set_error(std::string* error, const std::string& text)
{
	if (error != NULL)
		*error = text;
}


DBusConnection::DBusConnection()
	:
	fFd(-1),
	fSerial(0)
{
}


DBusConnection::~DBusConnection()
{
	Close();
}


void
DBusConnection::Close()
{
	if (fFd >= 0)
		close(fFd);
	fFd = -1;
	fBuffer.clear();
	fUniqueName.clear();
}


bool
DBusConnection::Open(const std::string& path, int64_t timeout,
	std::string* error)
{
	Close();
	int64_t deadline = now_microseconds() + timeout;
	struct sockaddr_un address;
	memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	if (path.empty() || path.size() >= sizeof(address.sun_path)) {
		set_error(error, "invalid bus socket path");
		return false;
	}
	memcpy(address.sun_path, path.c_str(), path.size());

	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	if (fd < 0) {
		set_error(error, std::string("socket: ") + strerror(errno));
		return false;
	}
	while (connect(fd, (struct sockaddr*)&address, sizeof(address)) != 0) {
		if (errno == EINTR)
			continue;
		if (errno == EAGAIN && now_microseconds() < deadline) {
			// the listen backlog is full: try again shortly
			usleep(10000);
			continue;
		}
		set_error(error, path + ": " + strerror(errno));
		close(fd);
		return false;
	}
	return Attach(fd, deadline - now_microseconds(), error);
}


bool
DBusConnection::Attach(int fd, int64_t timeout, std::string* error)
{
	Close();
	int flags = fcntl(fd, F_GETFL);
	if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) != 0) {
		set_error(error, std::string("fcntl: ") + strerror(errno));
		close(fd);
		return false;
	}
	fFd = fd;
	fSerial = 0;
	int64_t deadline = now_microseconds() + timeout;
	if (!_Authenticate(deadline, error)) {
		Close();
		return false;
	}
	DBusMessage reply;
	if (!_Call("Hello", "", "", deadline, reply, error)) {
		Close();
		return false;
	}
	if (reply.type == DBUS_ERROR) {
		set_error(error, "Hello: " + reply.errorName);
		Close();
		return false;
	}
	std::string name;
	if (!dbus_body_string(reply, name)) {
		set_error(error, "Hello: malformed reply");
		Close();
		return false;
	}
	fUniqueName = name;
	return true;
}


int
DBusConnection::NameHasOwner(const std::string& name, int64_t timeout,
	std::string* error)
{
	if (fFd < 0) {
		set_error(error, "not connected");
		return -1;
	}
	if (!dbus_valid_bus_name(name)) {
		set_error(error, "invalid bus name");
		return -1;
	}
	DBusMessage reply;
	if (!_Call("NameHasOwner", "s", dbus_marshal_string(name),
			now_microseconds() + timeout, reply, error)) {
		Close();
		return -1;
	}
	if (reply.type == DBUS_ERROR) {
		std::string text;
		set_error(error, reply.errorName + (dbus_body_string(reply, text)
			? ": " + text : ""));
		return -1;
	}
	bool owned;
	if (!dbus_body_boolean(reply, owned)) {
		set_error(error, "NameHasOwner: malformed reply");
		Close();
		return -1;
	}
	return owned ? 1 : 0;
}


/*!	SASL (D-Bus Specification, "Authentication Protocol"): a nul byte,
	AUTH EXTERNAL with the uid, OK with the server's GUID, BEGIN.
*/
bool
DBusConnection::_Authenticate(int64_t deadline, std::string* error)
{
	std::string hello(1, '\0');
	hello += dbus_auth_line(geteuid());
	if (!_Write(hello, deadline, error))
		return false;

	size_t end;
	while ((end = fBuffer.find("\r\n")) == std::string::npos) {
		if (fBuffer.size() > kMaxAuthLine) {
			set_error(error, "authentication: reply line too long");
			return false;
		}
		if (!_Fill(deadline, error))
			return false;
	}
	std::string line = fBuffer.substr(0, end);
	fBuffer.erase(0, end + 2);
	if (line.compare(0, 3, "OK ") != 0 || line.size() < 4) {
		std::string shown;
		for (size_t i = 0; i < line.size() && i < 80; i++)
			shown += line[i] >= 0x20 && line[i] < 0x7f ? line[i] : '?';
		set_error(error, "authentication refused: " + shown);
		return false;
	}
	return _Write("BEGIN\r\n", deadline, error);
}


/*!	Sends a method call to the bus and returns the METHOD_RETURN or ERROR
	that answers it; other messages (signals) are dropped.
*/
bool
DBusConnection::_Call(const std::string& member, const std::string& signature,
	const std::string& body, int64_t deadline, DBusMessage& reply,
	std::string* error)
{
	if (++fSerial == 0)
		fSerial = 1;
	uint32_t serial = fSerial;
	if (!_Write(dbus_method_call(serial, kBusName, kBusPath, kBusInterface,
			member, signature, body), deadline, error))
		return false;

	while (true) {
		DBusMessage message;
		size_t length;
		std::string problem;
		DBusParseResult result = dbus_parse_message(fBuffer, message, length,
			&problem);
		if (result == DBUS_PARSE_INVALID) {
			set_error(error, "malformed message from the bus: " + problem);
			return false;
		}
		if (result == DBUS_PARSE_INCOMPLETE) {
			if (!_Fill(deadline, error))
				return false;
			continue;
		}
		fBuffer.erase(0, length);
		if ((message.type == DBUS_METHOD_RETURN
				|| message.type == DBUS_ERROR)
			&& message.replySerial == serial) {
			reply = message;
			return true;
		}
	}
}


bool
DBusConnection::_Write(const std::string& data, int64_t deadline,
	std::string* error)
{
	size_t sent = 0;
	while (sent < data.size()) {
		ssize_t bytes = send(fFd, data.data() + sent, data.size() - sent,
			MSG_NOSIGNAL | MSG_DONTWAIT);
		if (bytes > 0) {
			sent += bytes;
			continue;
		}
		if (bytes < 0 && errno != EINTR && errno != EAGAIN
			&& errno != EWOULDBLOCK) {
			set_error(error, std::string("writing to the bus: ")
				+ strerror(errno));
			return false;
		}
		if (!wait_ready(fFd, POLLOUT, deadline)) {
			set_error(error, "timed out writing to the bus");
			return false;
		}
	}
	return true;
}


bool
DBusConnection::_Fill(int64_t deadline, std::string* error)
{
	while (true) {
		char buffer[16384];
		ssize_t bytes = recv(fFd, buffer, sizeof(buffer), MSG_DONTWAIT);
		if (bytes > 0) {
			fBuffer.append(buffer, bytes);
			return true;
		}
		if (bytes == 0) {
			set_error(error, "the bus closed the connection");
			return false;
		}
		if (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK) {
			set_error(error, std::string("reading from the bus: ")
				+ strerror(errno));
			return false;
		}
		if (!wait_ready(fFd, POLLIN, deadline)) {
			set_error(error, "timed out waiting for the bus");
			return false;
		}
	}
}


}	// namespace units
