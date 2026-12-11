/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef LAUNCH_UNITS_DBUS_CLIENT_H
#define LAUNCH_UNITS_DBUS_CLIENT_H


//!	A minimal client of the D-Bus system bus, enough for the Type=dbus
//!	check of the launch_daemon (docs/koan/LAUNCH-DAEMON-UNITS.md): connect
//!	over a Unix socket, authenticate with SASL EXTERNAL, Hello, then
//!	org.freedesktop.DBus.NameHasOwner. Written from the D-Bus
//!	Specification (message format, marshalling, authentication, message
//!	bus methods). POSIX only, with a timeout on every read and write:
//!	launch_unit_test runs it against a fake server and a private bus.


#include <stdint.h>
#include <string>
#include <sys/types.h>


namespace units {


static const size_t kDBusMaxMessage = 1024 * 1024;
	// larger messages are refused (the specification allows 2^27 bytes;
	// the replies this client waits for are a few dozen)

enum DBusMessageType {
	DBUS_INVALID = 0,
	DBUS_METHOD_CALL = 1,
	DBUS_METHOD_RETURN = 2,
	DBUS_ERROR = 3,
	DBUS_SIGNAL = 4
};


/*!	One parsed message. */
struct DBusMessage {
	uint8_t				type;
	uint8_t				flags;
	bool				bigEndian;
	uint32_t			serial;
	uint32_t			replySerial;	// 0 for none
	std::string			path;
	std::string			interface;
	std::string			member;
	std::string			errorName;
	std::string			destination;
	std::string			sender;
	std::string			signature;		// of the body
	std::string			body;

						DBusMessage();
};


enum DBusParseResult {
	DBUS_PARSE_OK,
	DBUS_PARSE_INCOMPLETE,	// more bytes are needed
	DBUS_PARSE_INVALID
};

/*!	Parses the message at the start of \a data; \a length gets its size
	(the bytes to drop) on DBUS_PARSE_OK. Both byte orders are accepted.
*/
DBusParseResult dbus_parse_message(const std::string& data,
	DBusMessage& message, size_t& length, std::string* error);

/*!	A METHOD_CALL in little-endian order. \a signature and \a body (already
	marshalled from offset 0, which is 8-aligned) may be empty.
*/
std::string dbus_method_call(uint32_t serial, const std::string& destination,
	const std::string& path, const std::string& interface,
	const std::string& member, const std::string& signature,
	const std::string& body);

std::string dbus_marshal_string(const std::string& text);
	// a STRING at offset 0, little-endian

bool dbus_body_boolean(const DBusMessage& message, bool& value);
	// the body is exactly one BOOLEAN ("b")
bool dbus_body_string(const DBusMessage& message, std::string& value);
	// the body starts with a STRING ("s...")

bool dbus_valid_bus_name(const std::string& name);
bool dbus_valid_object_path(const std::string& path);

/*!	The socket path of the system bus: the first "unix:path=" address of
	\a address (DBUS_SYSTEM_BUS_ADDRESS, NULL or empty when unset), else
	/run/dbus/system_bus_socket. */
std::string dbus_system_bus_path(const char* address);

std::string dbus_auth_line(uid_t uid);
	// "AUTH EXTERNAL <hex of the decimal uid>\r\n"


/*!	A connection to a bus. Not thread-safe; one caller at a time. */
class DBusConnection {
public:
								DBusConnection();
								~DBusConnection();

			/*!	Connects to the Unix socket \a path, authenticates and says
				Hello, within \a timeout microseconds. */
			bool				Open(const std::string& path, int64_t timeout,
									std::string* error);
			/*!	The same over a connected socket \a fd (taken over, closed
				on failure too). */
			bool				Attach(int fd, int64_t timeout,
									std::string* error);
			void				Close();
			bool				IsOpen() const { return fFd >= 0; }
			const std::string&	UniqueName() const { return fUniqueName; }

			/*!	org.freedesktop.DBus.NameHasOwner: 1 or 0, -1 with \a error
				when there is no answer. An error reply keeps the
				connection; a timeout or malformed input closes it.
			*/
			int					NameHasOwner(const std::string& name,
									int64_t timeout, std::string* error);

private:
			bool				_Authenticate(int64_t deadline,
									std::string* error);
			bool				_Call(const std::string& member,
									const std::string& signature,
									const std::string& body, int64_t deadline,
									DBusMessage& reply, std::string* error);
			bool				_Write(const std::string& data,
									int64_t deadline, std::string* error);
			bool				_Fill(int64_t deadline, std::string* error);

			int					fFd;
			uint32_t			fSerial;
			std::string			fBuffer;
			std::string			fUniqueName;
};


}	// namespace units


#endif	// LAUNCH_UNITS_DBUS_CLIENT_H
