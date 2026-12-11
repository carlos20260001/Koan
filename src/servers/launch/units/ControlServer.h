/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef LAUNCH_UNITS_CONTROL_SERVER_H
#define LAUNCH_UNITS_CONTROL_SERVER_H


//!	The launch_daemon's control socket (docs/koan/LAUNCH-DAEMON-TRIGGERS.md,
//!	"unitctl"): a Unix stream socket, one request and one reply per
//!	connection (ControlProtocol.h). Every connection is served by a thread
//!	of its own, with a deadline for reading the request and one for
//!	writing the reply, so a slow client holds up only itself. Commands that
//!	change units are refused to every user but the privileged one (root).
//!	POSIX only: launch_unit_test runs it with a fake handler.


#include <condition_variable>
#include <functional>
#include <mutex>
#include <set>
#include <string>
#include <sys/types.h>
#include <thread>

#include "ControlProtocol.h"


namespace units {


/*!	The client's credentials, from SO_PEERCRED (unix(7)). */
struct ControlPeer {
	pid_t				pid;
	uid_t				uid;
	gid_t				gid;

						ControlPeer() : pid(-1), uid((uid_t)-1),
							gid((gid_t)-1) {}
};


class ControlServer {
public:
	typedef std::function<ControlReply(const ControlRequest&,
		const ControlPeer&)> Handler;

								ControlServer();
								~ControlServer();

			void				SetPrivilegedUser(uid_t uid);
				// who may change units; root (0) by default
			void				SetTimeouts(int64_t request, int64_t reply);
				// microseconds; 5 s and 10 s by default
			void				SetMaxConnections(int count);
				// served at once; beyond, connections are refused (32)

			/*!	Binds and listens on \a path (a stale socket file there is
				removed), then gives the file \a mode. */
			bool				Listen(const std::string& path, mode_t mode,
									std::string* error);
			/*!	Serves connections in a thread of its own, calling
				\a handler from the connection's thread. */
			bool				Start(const Handler& handler,
									std::string* error);
			/*!	Stops accepting, shuts the open connections down, waits
				for their threads (and so for running handlers) and removes
				the socket file. */
			void				Stop();

			int					Connections();
				// being served now

private:
			void				_AcceptLoop();
			void				_Serve(int fd);
			void				_Finish(int fd);

			std::string			fPath;
			int					fListenFd;
			int					fWakeFd;
			Handler				fHandler;
			uid_t				fPrivileged;
			int64_t				fRequestTimeout;
			int64_t				fReplyTimeout;
			int					fMaxConnections;

			std::thread			fAcceptThread;
			std::mutex			fLock;
			std::condition_variable fDone;
			std::set<int>		fOpen;
				// connections being served
			bool				fStopping;
};


}	// namespace units


#endif	// LAUNCH_UNITS_CONTROL_SERVER_H
