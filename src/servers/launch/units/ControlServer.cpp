/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "ControlServer.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <stdint.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>


namespace units {


static int64_t
now_microseconds()
{
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	return (int64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000;
}


/*!	Waits for \a events on \a fd until \a deadline (monotonic
	microseconds). False on timeout or a poll error.
*/
static bool
wait_until(int fd, short events, int64_t deadline)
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


/*!	Reads one request line (up to and with its LF) before \a deadline.
	An over-long line is reported as soon as kMaxRequestSize bytes came
	without an LF. False with an empty \a error when the client went away
	or was too slow: it gets no reply then.
*/
static bool
read_request(int fd, int64_t deadline, std::string& line, std::string& error)
{
	line.clear();
	error.clear();
	while (true) {
		if (!wait_until(fd, POLLIN, deadline))
			return false;
		char buffer[256];
		size_t room = kMaxRequestSize + 1 - line.size();
		ssize_t bytes = recv(fd, buffer, std::min(sizeof(buffer), room),
			MSG_DONTWAIT);
		if (bytes < 0) {
			if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)
				continue;
			return false;
		}
		if (bytes == 0)
			return false;
		for (ssize_t i = 0; i < bytes; i++) {
			line += buffer[i];
			if (buffer[i] == '\n')
				return true;
				// anything after the LF is ignored
		}
		if (line.size() > kMaxRequestSize) {
			error = "request too long";
			return false;
		}
	}
}


/*!	Writes \a data before \a deadline; false when the client does not
	take it in time or went away. */
static bool
write_all(int fd, const std::string& data, int64_t deadline)
{
	size_t sent = 0;
	while (sent < data.size()) {
		ssize_t bytes = send(fd, data.c_str() + sent, data.size() - sent,
			MSG_DONTWAIT | MSG_NOSIGNAL);
		if (bytes > 0) {
			sent += bytes;
			continue;
		}
		if (bytes < 0 && errno != EINTR && errno != EAGAIN
			&& errno != EWOULDBLOCK)
			return false;
		if (!wait_until(fd, POLLOUT, deadline))
			return false;
	}
	return true;
}


ControlServer::ControlServer()
	:
	fListenFd(-1),
	fWakeFd(-1),
	fPrivileged(0),
	fRequestTimeout(5000000),
	fReplyTimeout(10000000),
	fMaxConnections(32),
	fStopping(false)
{
}


ControlServer::~ControlServer()
{
	Stop();
}


void
ControlServer::SetPrivilegedUser(uid_t uid)
{
	fPrivileged = uid;
}


void
ControlServer::SetTimeouts(int64_t request, int64_t reply)
{
	fRequestTimeout = request;
	fReplyTimeout = reply;
}


void
ControlServer::SetMaxConnections(int count)
{
	fMaxConnections = count;
}


bool
ControlServer::Listen(const std::string& path, mode_t mode,
	std::string* error)
{
	struct sockaddr_un address;
	memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	if (path.size() >= sizeof(address.sun_path)) {
		if (error != NULL)
			*error = path + ": path too long";
		return false;
	}
	memcpy(address.sun_path, path.c_str(), path.size());

	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	if (fd < 0) {
		if (error != NULL)
			*error = std::string("socket: ") + strerror(errno);
		return false;
	}
	unlink(path.c_str());
	if (bind(fd, (struct sockaddr*)&address, sizeof(address)) != 0
		|| chmod(path.c_str(), mode) != 0 || listen(fd, SOMAXCONN) != 0) {
		if (error != NULL)
			*error = path + ": " + strerror(errno);
		close(fd);
		unlink(path.c_str());
		return false;
	}
	fListenFd = fd;
	fPath = path;
	return true;
}


bool
ControlServer::Start(const Handler& handler, std::string* error)
{
	if (fListenFd < 0) {
		if (error != NULL)
			*error = "not listening";
		return false;
	}
	fWakeFd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
	if (fWakeFd < 0) {
		if (error != NULL)
			*error = std::string("eventfd: ") + strerror(errno);
		return false;
	}
	fHandler = handler;
	fAcceptThread = std::thread(&ControlServer::_AcceptLoop, this);
	return true;
}


void
ControlServer::Stop()
{
	{
		std::lock_guard<std::mutex> locker(fLock);
		if (fStopping)
			return;
		fStopping = true;
	}
	if (fWakeFd >= 0) {
		uint64_t one = 1;
		if (write(fWakeFd, &one, sizeof(one)) < 0) {
			// already pending
		}
	}
	if (fAcceptThread.joinable())
		fAcceptThread.join();
	if (fListenFd >= 0) {
		close(fListenFd);
		fListenFd = -1;
		unlink(fPath.c_str());
	}

	// open connections: their reads and writes end at once; a handler
	// that is running is waited for
	std::unique_lock<std::mutex> locker(fLock);
	for (std::set<int>::iterator iterator = fOpen.begin();
			iterator != fOpen.end(); iterator++)
		shutdown(*iterator, SHUT_RDWR);
	while (!fOpen.empty())
		fDone.wait(locker);
	locker.unlock();

	if (fWakeFd >= 0) {
		close(fWakeFd);
		fWakeFd = -1;
	}
}


int
ControlServer::Connections()
{
	std::lock_guard<std::mutex> locker(fLock);
	return (int)fOpen.size();
}


void
ControlServer::_AcceptLoop()
{
	while (true) {
		struct pollfd fds[2] = {
			{ fWakeFd, POLLIN, 0 },
			{ fListenFd, POLLIN, 0 }
		};
		int result = poll(fds, 2, -1);
		if (result < 0) {
			if (errno == EINTR)
				continue;
			usleep(100000);
			continue;
		}
		{
			std::lock_guard<std::mutex> locker(fLock);
			if (fStopping)
				return;
		}
		if (fds[1].revents == 0)
			continue;

		while (true) {
			int fd = accept4(fListenFd, NULL, NULL,
				SOCK_CLOEXEC | SOCK_NONBLOCK);
			if (fd < 0) {
				if (errno == EINTR || errno == ECONNABORTED)
					continue;
				if (errno == EMFILE || errno == ENFILE || errno == ENOBUFS
					|| errno == ENOMEM) {
					// do not spin while out of descriptors
					usleep(100000);
				}
				break;
			}
			bool refuse;
			{
				std::lock_guard<std::mutex> locker(fLock);
				refuse = fStopping || (int)fOpen.size() >= fMaxConnections;
				if (!refuse)
					fOpen.insert(fd);
			}
			if (refuse) {
				std::string busy = encode_reply(ControlReply::Error(
					"too many connections, try again"));
				if (send(fd, busy.c_str(), busy.size(),
						MSG_DONTWAIT | MSG_NOSIGNAL) < 0) {
					// the client sees the connection close
				}
				close(fd);
				continue;
			}
			std::thread(&ControlServer::_Serve, this, fd).detach();
		}
	}
}


void
ControlServer::_Serve(int fd)
{
	ControlPeer peer;
	struct ucred credentials;
	socklen_t length = sizeof(credentials);
	bool known = getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &credentials,
		&length) == 0 && length == sizeof(credentials);
	if (known) {
		peer.pid = credentials.pid;
		peer.uid = credentials.uid;
		peer.gid = credentials.gid;
	}

	std::string line;
	std::string problem;
	if (!read_request(fd, now_microseconds() + fRequestTimeout, line,
			problem)) {
		if (!problem.empty()) {
			write_all(fd, encode_reply(ControlReply::Error(problem)),
				now_microseconds() + fReplyTimeout);
		}
		_Finish(fd);
		return;
	}

	ControlRequest request;
	ControlReply reply;
	if (!decode_request(line, request, &problem))
		reply = ControlReply::Error("malformed request: " + problem);
	else if (control_command_changes_units(request.command)
		&& (!known || peer.uid != fPrivileged)) {
		reply = ControlReply::Error(std::string("permission denied: ")
			+ control_command_name(request.command)
			+ " is reserved to root");
	} else if (fHandler)
		reply = fHandler(request, peer);
	else
		reply = ControlReply::Error("no handler");

	write_all(fd, encode_reply(reply), now_microseconds() + fReplyTimeout);
	_Finish(fd);
}


void
ControlServer::_Finish(int fd)
{
	{
		std::lock_guard<std::mutex> locker(fLock);
		fOpen.erase(fd);
		close(fd);
		// under the lock: Stop() may return, and the server go, once the
		// set is empty
		fDone.notify_all();
	}
}


}	// namespace units
