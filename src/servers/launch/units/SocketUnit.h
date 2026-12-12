/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef LAUNCH_UNITS_SOCKET_UNIT_H
#define LAUNCH_UNITS_SOCKET_UNIT_H


//!	The [Socket] section of a .socket unit: its addresses, opening and
//!	closing the sockets, accepting connections for Accept=yes, and the
//!	descriptors a service gets (docs/koan/LAUNCH-DAEMON-TRIGGERS.md,
//!	"Sockets").
//!	POSIX only: launch_unit_test runs it on the build host. Not locked:
//!	the UnitManager calls it under its lock.


#include <deque>
#include <stdint.h>
#include <string>
#include <sys/socket.h>
#include <sys/types.h>
#include <vector>

#include "UnitLoader.h"


namespace units {


/*!	One Listen*= line. */
struct ListenAddress {
	enum Kind {
		STREAM,		// ListenStream=
		DATAGRAM,	// ListenDatagram=
		SEQPACKET,	// ListenSequentialPacket=
		FIFO		// ListenFIFO=
	};
	enum Form {
		UNIX_PATH,	// "/run/foo.sock"
		ABSTRACT,	// "@foo"
		PORT,		// "80": IPv6 any (IPv4 mapped), or IPv4 any
		IPV4,		// "127.0.0.1:80"
		IPV6,		// "[::1]:80", "[fe80::1%eth0]:80"
		FIFO_PATH	// ListenFIFO=
	};

	Kind				kind;
	Form				form;
	std::string			text;		// as written
	std::string			path;		// UNIX_PATH, FIFO_PATH; ABSTRACT: the name
	uint16_t			port;		// PORT, IPV4, IPV6
	std::string			address;	// IPV4, IPV6: the numeric address
	std::string			interface;	// IPV6: after '%', "" for none

						ListenAddress();

			bool		IsUnix() const
							{ return form == UNIX_PATH || form == ABSTRACT; }
			bool		IsIP() const
							{ return form == PORT || form == IPV4
								|| form == IPV6; }
};


/*!	Parses one Listen*= value of \a kind. */
bool parse_listen_address(ListenAddress::Kind kind, const std::string& text,
	ListenAddress& address, std::string* error);


/*!	A connection accepted for an Accept=yes socket unit. */
struct SocketConnection {
	int					fd;
	std::string			instance;		// "<prefix>@<n>.service"
	std::string			remoteAddress;	// IP connections only
	std::string			remotePort;

						SocketConnection() : fd(-1) {}
};


class SocketUnit {
public:
	enum AcceptResult {
		ACCEPT_NONE,		// no connection pending
		ACCEPT_INSTANCE,	// a connection for a new instance
		ACCEPT_REFUSED,		// MaxConnections= reached: accepted and closed
		ACCEPT_LIMIT		// the trigger limit is hit: accepted and closed
	};

								SocketUnit();
								~SocketUnit();

			/*!	Reads the unit's [Socket] section. An invalid value fails
				with \a error; \a notes gets what is accepted and not
				applied.
			*/
			bool				Configure(const Unit& unit,
									std::string* error,
									std::vector<std::string>* notes = NULL);

			const std::string&	Name() const { return fName; }
			const std::string&	Service() const { return fService; }
				// Accept=no: the service; Accept=yes: the template
				// "<prefix>@.service"
			bool				Accept() const { return fAccept; }
			int					MaxConnections() const
									{ return fMaxConnections; }
			const std::string&	DescriptorName() const
									{ return fDescriptorName; }
			const std::string&	BindIPv6Only() const
									{ return fBindIPv6Only; }
				// "default", "both" or "ipv6-only"
			const std::vector<ListenAddress>& Addresses() const
									{ return fAddresses; }

			/*!	Creates and binds every socket and FIFO, in the order of
				the Listen*= lines. On failure nothing stays open and
				\a error names the address. \a notes gets the socket
				options the kernel refused.
			*/
			bool				Open(std::string* error,
									std::vector<std::string>* notes = NULL);
			/*!	Closes the sockets, removes the Symlinks= and, with
				RemoveOnStop=, the socket files and FIFOs.
			*/
			void				Close();
			bool				IsOpen() const { return fOpen; }
			const std::vector<int>& Descriptors() const
									{ return fDescriptors; }
				// in the order of the Listen*= lines
			bool				Owns(int fd) const;

			/*!	Records a trigger at \a now (microseconds of a monotonic
				clock). False when it exceeds TriggerLimitBurst= within
				TriggerLimitIntervalSec=.
			*/
			bool				Trigger(int64_t now);

			/*!	Accept=yes: takes one pending connection of \a fd. Each one
				counts as a trigger. An instance connection counts until
				ConnectionClosed().
			*/
			AcceptResult		AcceptConnection(int fd, int64_t now,
									SocketConnection& connection);
			void				ConnectionClosed();
			int					Connections() const { return fConnections; }

private:
			bool				_OpenOne(const ListenAddress& address,
									int& fd, std::string* error,
									std::vector<std::string>* notes);
			bool				_OpenFifo(const ListenAddress& address,
									int& fd, std::string* error);
			void				_SetOptions(int fd, int family, int type,
									std::vector<std::string>* notes);
			bool				_PrepareFile(const std::string& path,
									std::string* error);
			bool				_SetOwner(const std::string& path,
									std::string* error);

			std::string			fName;
			std::string			fPrefix;
			std::string			fService;
			std::vector<ListenAddress> fAddresses;
			bool				fAccept;
			int					fMaxConnections;
			std::string			fDescriptorName;

			uid_t				fUser;		// (uid_t)-1: not changed
			gid_t				fGroup;		// (gid_t)-1: not changed
			mode_t				fSocketMode;
			mode_t				fDirectoryMode;
			bool				fRemoveOnStop;
			std::vector<std::string> fSymlinks;
			int					fBacklog;
			std::string			fBindIPv6Only;	// default, both, ipv6-only
			std::string			fBindToDevice;

			// socket options; -1 for not set
			int					fReusePort;
			int					fFreeBind;
			int					fTransparent;
			int					fBroadcast;
			int					fKeepAlive;
			int					fNoDelay;
			int					fPassCredentials;
			int					fPassSecurity;
			int64_t				fReceiveBuffer;
			int64_t				fSendBuffer;
			int64_t				fMark;
			int					fIPTOS;
			int					fIPTTL;
			int					fPriority;

			int64_t				fTriggerLimitInterval;
			int					fTriggerLimitBurst;
			std::deque<int64_t>	fTriggers;

			bool				fOpen;
			std::vector<int>	fDescriptors;
			std::vector<std::string> fCreatedLinks;
			int					fConnections;
			unsigned			fNextInstance;
};


/*!	The descriptors a service gets from the socket units that name it:
	ordered by socket unit name, then by the order of the Listen*= lines;
	\a names has the matching FileDescriptorName= of each. Sockets that are
	not open are left out.
*/
void collect_descriptors(std::vector<const SocketUnit*> sockets,
	std::vector<int>& fds, std::vector<std::string>& names);

/*!	REMOTE_ADDR and REMOTE_PORT of a peer address (IP only; false for
	others). An IPv4-mapped IPv6 address is given as IPv4.
*/
bool format_peer(const struct sockaddr* address, socklen_t length,
	std::string& host, std::string& port);


}	// namespace units


#endif	// LAUNCH_UNITS_SOCKET_UNIT_H
