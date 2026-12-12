/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "SocketUnit.h"

#include <algorithm>
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <net/if.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pwd.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>


namespace units {


static const int64_t kDefaultTriggerLimitInterval = 2000000LL;
static const int kDefaultTriggerLimitBurst = 200;
static const int kDefaultMaxConnections = 64;
static const mode_t kDefaultSocketMode = 0666;
static const mode_t kDefaultDirectoryMode = 0755;


ListenAddress::ListenAddress()
	:
	kind(STREAM),
	form(UNIX_PATH),
	port(0)
{
}


static bool
parse_unsigned(const std::string& text, uint64_t maximum, uint64_t& value)
{
	if (text.empty() || text.size() > 20)
		return false;
	value = 0;
	for (size_t i = 0; i < text.size(); i++) {
		if (text[i] < '0' || text[i] > '9')
			return false;
		value = value * 10 + (text[i] - '0');
		if (value > maximum)
			return false;
	}
	return true;
}


static bool
parse_port(const std::string& text, uint16_t& port)
{
	uint64_t value;
	if (!parse_unsigned(text, 65535, value) || value == 0)
		return false;
	port = (uint16_t)value;
	return true;
}


static bool
fail(std::string* error, const std::string& text)
{
	if (error != NULL)
		*error = text;
	return false;
}


bool
parse_listen_address(ListenAddress::Kind kind, const std::string& text,
	ListenAddress& address, std::string* error)
{
	address = ListenAddress();
	address.kind = kind;
	address.text = text;
	const std::string invalid = "invalid address '" + text + "'";
	if (text.empty())
		return fail(error, "empty address");

	if (kind == ListenAddress::FIFO) {
		if (text[0] != '/')
			return fail(error, invalid + ": a FIFO needs an absolute path");
		address.form = ListenAddress::FIFO_PATH;
		address.path = text;
		return true;
	}

	// unix(7): sun_path holds 108 bytes, a path needs its terminating NUL,
	// an abstract name its leading NUL.
	const size_t pathLimit = sizeof(((struct sockaddr_un*)NULL)->sun_path);
	if (text[0] == '/') {
		if (text.size() >= pathLimit)
			return fail(error, invalid + ": the path is too long");
		address.form = ListenAddress::UNIX_PATH;
		address.path = text;
		return true;
	}
	if (text[0] == '@') {
		if (text.size() < 2 || text.size() > pathLimit)
			return fail(error, invalid + ": bad abstract socket name");
		address.form = ListenAddress::ABSTRACT;
		address.path = text.substr(1);
		return true;
	}
	if (kind == ListenAddress::SEQPACKET)
		return fail(error, invalid + ": sequential packet sockets are Unix only");

	if (text[0] == '[') {
		size_t close = text.find(']');
		if (close == std::string::npos || close + 1 >= text.size()
			|| text[close + 1] != ':')
			return fail(error, invalid);
		std::string host = text.substr(1, close - 1);
		size_t percent = host.find('%');
		if (percent != std::string::npos) {
			address.interface = host.substr(percent + 1);
			host = host.substr(0, percent);
			if (address.interface.empty()
				|| address.interface.size() >= IF_NAMESIZE)
				return fail(error, invalid + ": bad interface");
		}
		struct in6_addr parsed;
		if (inet_pton(AF_INET6, host.c_str(), &parsed) != 1)
			return fail(error, invalid + ": not an IPv6 address");
		if (!parse_port(text.substr(close + 2), address.port))
			return fail(error, invalid + ": bad port");
		address.form = ListenAddress::IPV6;
		address.address = host;
		return true;
	}

	size_t colon = text.find(':');
	if (colon == std::string::npos) {
		if (!parse_port(text, address.port))
			return fail(error, invalid);
		address.form = ListenAddress::PORT;
		return true;
	}
	if (text.find(':', colon + 1) != std::string::npos)
		return fail(error, invalid + ": an IPv6 address needs [brackets]");
	std::string host = text.substr(0, colon);
	struct in_addr parsed;
	if (inet_pton(AF_INET, host.c_str(), &parsed) != 1)
		return fail(error, invalid + ": not an IPv4 address");
	if (!parse_port(text.substr(colon + 1), address.port))
		return fail(error, invalid + ": bad port");
	address.form = ListenAddress::IPV4;
	address.address = host;
	return true;
}


// #pragma mark - SocketUnit


SocketUnit::SocketUnit()
	:
	fAccept(false),
	fMaxConnections(kDefaultMaxConnections),
	fUser((uid_t)-1),
	fGroup((gid_t)-1),
	fSocketMode(kDefaultSocketMode),
	fDirectoryMode(kDefaultDirectoryMode),
	fRemoveOnStop(false),
	fBacklog(SOMAXCONN),
	fBindIPv6Only("default"),
	fReusePort(-1),
	fFreeBind(-1),
	fTransparent(-1),
	fBroadcast(-1),
	fKeepAlive(-1),
	fNoDelay(-1),
	fPassCredentials(-1),
	fPassSecurity(-1),
	fReceiveBuffer(-1),
	fSendBuffer(-1),
	fMark(-1),
	fIPTOS(-1),
	fIPTTL(-1),
	fPriority(-1),
	fTriggerLimitInterval(kDefaultTriggerLimitInterval),
	fTriggerLimitBurst(kDefaultTriggerLimitBurst),
	fOpen(false),
	fConnections(0),
	fNextInstance(0)
{
}


SocketUnit::~SocketUnit()
{
	for (size_t i = 0; i < fDescriptors.size(); i++)
		close(fDescriptors[i]);
}


static bool
parse_mode(const std::string& text, mode_t& mode)
{
	if (text.empty() || text.size() > 4)
		return false;
	mode_t value = 0;
	for (size_t i = 0; i < text.size(); i++) {
		if (text[i] < '0' || text[i] > '7')
			return false;
		value = value * 8 + (text[i] - '0');
	}
	mode = value;
	return true;
}


/*!	"4096", "8K", "1M", "1G" (base 1024). */
static bool
parse_size(const std::string& text, int64_t& size)
{
	std::string digits = text;
	uint64_t factor = 1;
	if (!digits.empty()) {
		char last = digits[digits.size() - 1];
		if (last == 'K' || last == 'k')
			factor = 1024;
		else if (last == 'M' || last == 'm')
			factor = 1024 * 1024;
		else if (last == 'G' || last == 'g')
			factor = 1024 * 1024 * 1024;
		if (factor != 1)
			digits.erase(digits.size() - 1);
	}
	uint64_t value;
	if (!parse_unsigned(digits, 0x7fffffffULL, value)
		|| value * factor > 0x7fffffffULL)
		return false;
	size = (int64_t)(value * factor);
	return true;
}


static bool
lookup_user(const std::string& text, uid_t& uid)
{
	uint64_t number;
	if (parse_unsigned(text, 0xfffffffeULL, number)) {
		uid = (uid_t)number;
		return true;
	}
	struct passwd entry;
	struct passwd* result = NULL;
	char buffer[4096];
	if (getpwnam_r(text.c_str(), &entry, buffer, sizeof(buffer), &result)
			!= 0 || result == NULL)
		return false;
	uid = result->pw_uid;
	return true;
}


static bool
lookup_group(const std::string& text, gid_t& gid)
{
	uint64_t number;
	if (parse_unsigned(text, 0xfffffffeULL, number)) {
		gid = (gid_t)number;
		return true;
	}
	struct group entry;
	struct group* result = NULL;
	char buffer[4096];
	if (getgrnam_r(text.c_str(), &entry, buffer, sizeof(buffer), &result)
			!= 0 || result == NULL)
		return false;
	gid = result->gr_gid;
	return true;
}


bool
SocketUnit::Configure(const Unit& unit, std::string* error,
	std::vector<std::string>* notes)
{
	const UnitFile& file = unit.file;
	fName = unit.name;
	fPrefix = unit.prefix;
	const std::string context = unit.name + ": ";

	// Listen*= lines in the order they were written, across the keys
	static const struct {
		const char*				key;
		ListenAddress::Kind		kind;
	} kListenKeys[] = {
		{ "ListenStream", ListenAddress::STREAM },
		{ "ListenDatagram", ListenAddress::DATAGRAM },
		{ "ListenSequentialPacket", ListenAddress::SEQPACKET },
		{ "ListenFIFO", ListenAddress::FIFO },
		{ NULL, ListenAddress::STREAM }
	};
	fAddresses.clear();
	std::vector<std::pair<std::string, std::string> > entries
		= file.Entries("Socket");
	for (size_t i = 0; i < entries.size(); i++) {
		for (int k = 0; kListenKeys[k].key != NULL; k++) {
			if (entries[i].first != kListenKeys[k].key)
				continue;
			ListenAddress address;
			std::string why;
			std::string value = expand_specifiers(trim(entries[i].second),
				unit.specifiers);
			if (!parse_listen_address(kListenKeys[k].kind, value, address,
					&why))
				return fail(error, std::string(kListenKeys[k].key) + "=: "
					+ why);
			fAddresses.push_back(address);
		}
	}
	if (fAddresses.empty())
		return fail(error, "no Listen*= address");

	fAccept = file.Bool("Socket", "Accept", false);
	std::string acceptText = file.Value("Socket", "Accept");
	bool ignored;
	if (!acceptText.empty() && !parse_bool(acceptText, ignored))
		return fail(error, "invalid Accept= value '" + acceptText + "'");

	if (fAccept) {
		if (file.Has("Socket", "Service"))
			return fail(error, "Service= is not allowed with Accept=yes");
		for (size_t i = 0; i < fAddresses.size(); i++) {
			if (fAddresses[i].kind != ListenAddress::STREAM
				&& fAddresses[i].kind != ListenAddress::SEQPACKET)
				return fail(error, "Accept=yes needs stream or sequential "
					"packet sockets, not '" + fAddresses[i].text + "'");
		}
		fService = unit.prefix + "@.service";
	} else {
		fService = unit.triggers;
		if (fService.empty()) {
			std::string service = file.Value("Socket", "Service");
			if (service.empty()) {
				service = unit.prefix + (unit.instance.empty() ? ""
					: "@" + unit.instance) + ".service";
			}
			fService = expand_specifiers(service, unit.specifiers);
		}
	}

	uint64_t number;
	std::string text = file.Value("Socket", "MaxConnections");
	fMaxConnections = kDefaultMaxConnections;
	if (!text.empty()) {
		if (!parse_unsigned(text, 0x7fffffff, number) || number == 0)
			return fail(error, "invalid MaxConnections= value '" + text + "'");
		fMaxConnections = (int)number;
	}

	text = file.Value("Socket", "Backlog");
	fBacklog = SOMAXCONN;
	if (!text.empty()) {
		if (!parse_unsigned(text, 0x7fffffff, number))
			return fail(error, "invalid Backlog= value '" + text + "'");
		fBacklog = (int)number;
	}

	fSocketMode = kDefaultSocketMode;
	text = file.Value("Socket", "SocketMode");
	if (!text.empty() && !parse_mode(text, fSocketMode))
		return fail(error, "invalid SocketMode= value '" + text + "'");
	fDirectoryMode = kDefaultDirectoryMode;
	text = file.Value("Socket", "DirectoryMode");
	if (!text.empty() && !parse_mode(text, fDirectoryMode))
		return fail(error, "invalid DirectoryMode= value '" + text + "'");

	fUser = (uid_t)-1;
	text = expand_specifiers(file.Value("Socket", "SocketUser"),
		unit.specifiers);
	if (!text.empty() && !lookup_user(text, fUser))
		return fail(error, "SocketUser=: unknown user '" + text + "'");
	fGroup = (gid_t)-1;
	text = expand_specifiers(file.Value("Socket", "SocketGroup"),
		unit.specifiers);
	if (!text.empty() && !lookup_group(text, fGroup))
		return fail(error, "SocketGroup=: unknown group '" + text + "'");

	fRemoveOnStop = file.Bool("Socket", "RemoveOnStop", false);

	fSymlinks.clear();
	std::vector<std::string> links = file.Words("Socket", "Symlinks");
	for (size_t i = 0; i < links.size(); i++) {
		std::string link = expand_specifiers(links[i], unit.specifiers);
		if (link.empty() || link[0] != '/')
			return fail(error, "Symlinks=: not an absolute path '" + link
				+ "'");
		fSymlinks.push_back(link);
	}
	if (!fSymlinks.empty()) {
		bool hasPath = false;
		for (size_t i = 0; i < fAddresses.size(); i++) {
			if (fAddresses[i].form == ListenAddress::UNIX_PATH)
				hasPath = true;
		}
		if (!hasPath && notes != NULL) {
			notes->push_back(context
				+ "Symlinks= not applied: no Unix socket path");
		}
	}

	// default, both or ipv6-only; a boolean is accepted too: true means
	// ipv6-only, false means both (LAUNCH-DAEMON-TRIGGERS.md, [Socket])
	fBindIPv6Only = file.Value("Socket", "BindIPv6Only", "default");
	if (fBindIPv6Only != "default" && fBindIPv6Only != "both"
		&& fBindIPv6Only != "ipv6-only") {
		bool only;
		if (!parse_bool(fBindIPv6Only, only))
			return fail(error, "invalid BindIPv6Only= value '"
				+ fBindIPv6Only + "'");
		fBindIPv6Only = only ? "ipv6-only" : "both";
	}

	fBindToDevice = expand_specifiers(file.Value("Socket", "BindToDevice"),
		unit.specifiers);
	if (fBindToDevice.size() >= IF_NAMESIZE
		|| fBindToDevice.find('/') != std::string::npos)
		return fail(error, "invalid BindToDevice= value '" + fBindToDevice
			+ "'");

	struct Flag {
		static bool Read(const UnitFile& file, const char* key, int& flag,
			std::string* error)
		{
			flag = -1;
			std::string value = file.Value("Socket", key);
			if (value.empty())
				return true;
			bool parsed;
			if (!parse_bool(value, parsed)) {
				return fail(error, std::string("invalid ") + key + "= value '"
					+ value + "'");
			}
			flag = parsed ? 1 : 0;
			return true;
		}
	};
	if (!Flag::Read(file, "ReusePort", fReusePort, error)
		|| !Flag::Read(file, "FreeBind", fFreeBind, error)
		|| !Flag::Read(file, "Transparent", fTransparent, error)
		|| !Flag::Read(file, "Broadcast", fBroadcast, error)
		|| !Flag::Read(file, "KeepAlive", fKeepAlive, error)
		|| !Flag::Read(file, "NoDelay", fNoDelay, error)
		|| !Flag::Read(file, "PassCredentials", fPassCredentials, error)
		|| !Flag::Read(file, "PassSecurity", fPassSecurity, error))
		return false;

	struct Size {
		static bool Read(const UnitFile& file, const char* key,
			int64_t& size, std::string* error)
		{
			size = -1;
			std::string value = file.Value("Socket", key);
			if (value.empty() || parse_size(value, size))
				return true;
			return fail(error, std::string("invalid ") + key + "= value '"
				+ value + "'");
		}
	};
	if (!Size::Read(file, "ReceiveBuffer", fReceiveBuffer, error)
		|| !Size::Read(file, "SendBuffer", fSendBuffer, error))
		return false;

	fMark = -1;
	text = file.Value("Socket", "Mark");
	if (!text.empty()) {
		if (!parse_unsigned(text, 0xffffffffULL, number))
			return fail(error, "invalid Mark= value '" + text + "'");
		fMark = (int64_t)number;
	}

	fIPTOS = -1;
	text = file.Value("Socket", "IPTOS");
	if (!text.empty()) {
		// ip(7), IP_TOS
		if (text == "low-delay")
			fIPTOS = 0x10;
		else if (text == "throughput")
			fIPTOS = 0x08;
		else if (text == "reliability")
			fIPTOS = 0x04;
		else if (text == "low-cost")
			fIPTOS = 0x02;
		else if (parse_unsigned(text, 255, number))
			fIPTOS = (int)number;
		else
			return fail(error, "invalid IPTOS= value '" + text + "'");
	}

	fIPTTL = -1;
	text = file.Value("Socket", "IPTTL");
	if (!text.empty()) {
		if (!parse_unsigned(text, 255, number) || number == 0)
			return fail(error, "invalid IPTTL= value '" + text + "'");
		fIPTTL = (int)number;
	}

	fPriority = -1;
	text = file.Value("Socket", "Priority");
	if (!text.empty()) {
		if (!parse_unsigned(text, 0x7fffffff, number))
			return fail(error, "invalid Priority= value '" + text + "'");
		fPriority = (int)number;
	}

	fDescriptorName = file.Value("Socket", "FileDescriptorName", unit.name);
	if (fDescriptorName.size() > 255)
		return fail(error, "FileDescriptorName= is longer than 255 bytes");
	for (size_t i = 0; i < fDescriptorName.size(); i++) {
		unsigned char c = (unsigned char)fDescriptorName[i];
		if (c <= ' ' || c >= 0x7f || c == ':')
			return fail(error, "invalid FileDescriptorName= value '"
				+ fDescriptorName + "'");
	}

	text = file.Value("Socket", "TriggerLimitIntervalSec");
	fTriggerLimitInterval = kDefaultTriggerLimitInterval;
	if (!text.empty() && !parse_time_span(text, fTriggerLimitInterval))
		return fail(error, "invalid TriggerLimitIntervalSec= value '" + text
			+ "'");
	text = file.Value("Socket", "TriggerLimitBurst");
	fTriggerLimitBurst = kDefaultTriggerLimitBurst;
	if (!text.empty()) {
		if (!parse_unsigned(text, 0x7fffffff, number))
			return fail(error, "invalid TriggerLimitBurst= value '" + text
				+ "'");
		fTriggerLimitBurst = (int)number;
	}
	return true;
}


/*!	Creates the missing parent directories of \a path with DirectoryMode=,
	and removes a socket file left behind at \a path by an earlier run.
*/
bool
SocketUnit::_PrepareFile(const std::string& path, std::string* error)
{
	for (size_t slash = path.find('/', 1); slash != std::string::npos;
			slash = path.find('/', slash + 1)) {
		std::string part = path.substr(0, slash);
		if (mkdir(part.c_str(), fDirectoryMode) == 0) {
			// mkdir(2) applies the umask
			chmod(part.c_str(), fDirectoryMode);
		} else if (errno != EEXIST) {
			return fail(error, part + ": " + strerror(errno));
		}
	}
	struct stat st;
	if (lstat(path.c_str(), &st) == 0 && S_ISSOCK(st.st_mode))
		unlink(path.c_str());
	return true;
}


bool
SocketUnit::_SetOwner(const std::string& path, std::string* error)
{
	if (chmod(path.c_str(), fSocketMode) != 0)
		return fail(error, path + ": chmod: " + strerror(errno));
	if ((fUser != (uid_t)-1 || fGroup != (gid_t)-1)
		&& chown(path.c_str(), fUser, fGroup) != 0)
		return fail(error, path + ": chown: " + strerror(errno));
	return true;
}


static void
set_option(int fd, int level, int name, int value, const char* key,
	const std::string& context, std::vector<std::string>* notes)
{
	if (setsockopt(fd, level, name, &value, sizeof(value)) != 0
		&& notes != NULL) {
		notes->push_back(context + key + "= not applied: "
			+ strerror(errno));
	}
}


void
SocketUnit::_SetOptions(int fd, int family, int type,
	std::vector<std::string>* notes)
{
	const std::string context = fName + ": ";
	bool ip = family == AF_INET || family == AF_INET6;
	bool stream = type == SOCK_STREAM;

	// socket(7)
	if (fReusePort >= 0 && ip)
		set_option(fd, SOL_SOCKET, SO_REUSEPORT, fReusePort, "ReusePort",
			context, notes);
	if (fBroadcast >= 0 && ip && type == SOCK_DGRAM)
		set_option(fd, SOL_SOCKET, SO_BROADCAST, fBroadcast, "Broadcast",
			context, notes);
	if (fKeepAlive >= 0 && stream)
		set_option(fd, SOL_SOCKET, SO_KEEPALIVE, fKeepAlive, "KeepAlive",
			context, notes);
	if (fPassCredentials >= 0 && family == AF_UNIX)
		set_option(fd, SOL_SOCKET, SO_PASSCRED, fPassCredentials,
			"PassCredentials", context, notes);
#ifdef SO_PASSSEC
	if (fPassSecurity >= 0 && family == AF_UNIX)
		set_option(fd, SOL_SOCKET, SO_PASSSEC, fPassSecurity, "PassSecurity",
			context, notes);
#endif
	if (fReceiveBuffer >= 0)
		set_option(fd, SOL_SOCKET, SO_RCVBUF, (int)fReceiveBuffer,
			"ReceiveBuffer", context, notes);
	if (fSendBuffer >= 0)
		set_option(fd, SOL_SOCKET, SO_SNDBUF, (int)fSendBuffer, "SendBuffer",
			context, notes);
#ifdef SO_MARK
	if (fMark >= 0)
		set_option(fd, SOL_SOCKET, SO_MARK, (int)fMark, "Mark", context,
			notes);
#endif
	if (fPriority >= 0)
		set_option(fd, SOL_SOCKET, SO_PRIORITY, fPriority, "Priority",
			context, notes);

	// tcp(7)
	if (fNoDelay >= 0 && ip && stream)
		set_option(fd, IPPROTO_TCP, TCP_NODELAY, fNoDelay, "NoDelay", context,
			notes);

	// ip(7), ipv6(7)
	if (family == AF_INET) {
		if (fFreeBind >= 0)
			set_option(fd, IPPROTO_IP, IP_FREEBIND, fFreeBind, "FreeBind",
				context, notes);
		if (fTransparent >= 0)
			set_option(fd, IPPROTO_IP, IP_TRANSPARENT, fTransparent,
				"Transparent", context, notes);
		if (fIPTOS >= 0)
			set_option(fd, IPPROTO_IP, IP_TOS, fIPTOS, "IPTOS", context,
				notes);
		if (fIPTTL >= 0)
			set_option(fd, IPPROTO_IP, IP_TTL, fIPTTL, "IPTTL", context,
				notes);
	} else if (family == AF_INET6) {
#ifdef IPV6_FREEBIND
		if (fFreeBind >= 0)
			set_option(fd, IPPROTO_IPV6, IPV6_FREEBIND, fFreeBind, "FreeBind",
				context, notes);
#endif
#ifdef IPV6_TRANSPARENT
		if (fTransparent >= 0)
			set_option(fd, IPPROTO_IPV6, IPV6_TRANSPARENT, fTransparent,
				"Transparent", context, notes);
#endif
		if (fIPTOS >= 0)
			set_option(fd, IPPROTO_IPV6, IPV6_TCLASS, fIPTOS, "IPTOS",
				context, notes);
		if (fIPTTL >= 0)
			set_option(fd, IPPROTO_IPV6, IPV6_UNICAST_HOPS, fIPTTL, "IPTTL",
				context, notes);
	}
}


bool
SocketUnit::_OpenFifo(const ListenAddress& address, int& fd,
	std::string* error)
{
	const std::string& path = address.path;
	if (!_PrepareFile(path, error))
		return false;
	if (mkfifo(path.c_str(), fSocketMode) != 0 && errno != EEXIST)
		return fail(error, path + ": mkfifo: " + strerror(errno));
	// Read and write: the FIFO never reads as at its end (no writer), so
	// poll() reports it only when there is data (fifo(7)).
	fd = open(path.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC | O_NOCTTY);
	if (fd < 0)
		return fail(error, path + ": " + strerror(errno));
	struct stat st;
	if (fstat(fd, &st) != 0 || !S_ISFIFO(st.st_mode)) {
		close(fd);
		fd = -1;
		return fail(error, path + ": exists and is not a FIFO");
	}
	// a blocking descriptor for the service, as it would open it itself
	fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) & ~O_NONBLOCK);
	if (!_SetOwner(path, error)) {
		close(fd);
		fd = -1;
		return false;
	}
	return true;
}


bool
SocketUnit::_OpenOne(const ListenAddress& address, int& fd,
	std::string* error, std::vector<std::string>* notes)
{
	fd = -1;
	if (address.kind == ListenAddress::FIFO)
		return _OpenFifo(address, fd, error);

	int type = address.kind == ListenAddress::STREAM ? SOCK_STREAM
		: address.kind == ListenAddress::DATAGRAM ? SOCK_DGRAM
		: SOCK_SEQPACKET;
	int flags = SOCK_CLOEXEC | (fAccept ? SOCK_NONBLOCK : 0);
		// Accept=yes sockets are the launch_daemon's own: it accepts
		// without blocking; the others are the service's, blocking
	const std::string what = address.text + ": ";

	struct sockaddr_storage storage;
	memset(&storage, 0, sizeof(storage));
	socklen_t length = 0;
	int family = AF_UNIX;

	if (address.IsUnix()) {
		struct sockaddr_un* unixAddress = (struct sockaddr_un*)&storage;
		unixAddress->sun_family = AF_UNIX;
		if (address.form == ListenAddress::UNIX_PATH) {
			if (!_PrepareFile(address.path, error))
				return false;
			memcpy(unixAddress->sun_path, address.path.c_str(),
				address.path.size() + 1);
			length = offsetof(struct sockaddr_un, sun_path)
				+ address.path.size() + 1;
		} else {
			// unix(7): the abstract name follows a NUL byte
			memcpy(unixAddress->sun_path + 1, address.path.c_str(),
				address.path.size());
			length = offsetof(struct sockaddr_un, sun_path) + 1
				+ address.path.size();
		}
	} else if (address.form == ListenAddress::IPV4) {
		struct sockaddr_in* in = (struct sockaddr_in*)&storage;
		in->sin_family = AF_INET;
		in->sin_port = htons(address.port);
		inet_pton(AF_INET, address.address.c_str(), &in->sin_addr);
		length = sizeof(*in);
		family = AF_INET;
	} else {
		struct sockaddr_in6* in6 = (struct sockaddr_in6*)&storage;
		in6->sin6_family = AF_INET6;
		in6->sin6_port = htons(address.port);
		if (address.form == ListenAddress::IPV6) {
			inet_pton(AF_INET6, address.address.c_str(), &in6->sin6_addr);
			if (!address.interface.empty()) {
				uint64_t number;
				unsigned index = if_nametoindex(address.interface.c_str());
				if (index == 0 && parse_unsigned(address.interface,
						0xffffffffULL, number))
					index = (unsigned)number;
				if (index == 0)
					return fail(error, what + "unknown interface '"
						+ address.interface + "'");
				in6->sin6_scope_id = index;
			}
		} else
			in6->sin6_addr = in6addr_any;
		length = sizeof(*in6);
		family = AF_INET6;
	}

	fd = socket(family, type | flags, 0);
	if (fd < 0 && address.form == ListenAddress::PORT
		&& errno == EAFNOSUPPORT && fBindIPv6Only != "ipv6-only") {
		// no IPv6 on this system: the IPv4 any address
		memset(&storage, 0, sizeof(storage));
		struct sockaddr_in* in = (struct sockaddr_in*)&storage;
		in->sin_family = AF_INET;
		in->sin_port = htons(address.port);
		in->sin_addr.s_addr = htonl(INADDR_ANY);
		length = sizeof(*in);
		family = AF_INET;
		fd = socket(family, type | flags, 0);
	}
	if (fd < 0)
		return fail(error, what + "socket: " + strerror(errno));

	if (family == AF_INET6 && address.form == ListenAddress::PORT
		&& fBindIPv6Only != "default") {
		int only = fBindIPv6Only == "ipv6-only" ? 1 : 0;
		if (setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &only, sizeof(only))
				!= 0) {
			int saved = errno;
			close(fd);
			fd = -1;
			return fail(error, what + "BindIPv6Only=: " + strerror(saved));
		}
	}
	if (address.IsIP() && type == SOCK_STREAM) {
		// a restarted listener binds again despite connections in TIME_WAIT
		int one = 1;
		setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	}
	if (!fBindToDevice.empty() && address.IsIP()) {
		if (setsockopt(fd, SOL_SOCKET, SO_BINDTODEVICE,
				fBindToDevice.c_str(), fBindToDevice.size()) != 0) {
			int saved = errno;
			close(fd);
			fd = -1;
			return fail(error, what + "BindToDevice=" + fBindToDevice + ": "
				+ strerror(saved));
		}
	}
	_SetOptions(fd, family, type, notes);

	if (bind(fd, (struct sockaddr*)&storage, length) != 0) {
		int saved = errno;
		close(fd);
		fd = -1;
		return fail(error, what + "bind: " + strerror(saved));
	}
	if (address.form == ListenAddress::UNIX_PATH
		&& !_SetOwner(address.path, error)) {
		close(fd);
		fd = -1;
		return false;
	}
	if (type != SOCK_DGRAM && listen(fd, fBacklog) != 0) {
		int saved = errno;
		close(fd);
		fd = -1;
		return fail(error, what + "listen: " + strerror(saved));
	}
	return true;
}


bool
SocketUnit::Open(std::string* error, std::vector<std::string>* notes)
{
	if (fOpen)
		return true;
	fDescriptors.clear();
	for (size_t i = 0; i < fAddresses.size(); i++) {
		int fd;
		if (!_OpenOne(fAddresses[i], fd, error, notes)) {
			fOpen = true;
			Close();
			return false;
		}
		fDescriptors.push_back(fd);
	}
	fOpen = true;

	// Symlinks= point to the first Unix socket path.
	std::string target;
	for (size_t i = 0; i < fAddresses.size() && target.empty(); i++) {
		if (fAddresses[i].form == ListenAddress::UNIX_PATH)
			target = fAddresses[i].path;
	}
	fCreatedLinks.clear();
	for (size_t i = 0; i < fSymlinks.size() && !target.empty(); i++) {
		const std::string& link = fSymlinks[i];
		for (size_t slash = link.find('/', 1); slash != std::string::npos;
				slash = link.find('/', slash + 1)) {
			std::string part = link.substr(0, slash);
			if (mkdir(part.c_str(), fDirectoryMode) == 0)
				chmod(part.c_str(), fDirectoryMode);
		}
		struct stat st;
		if (lstat(link.c_str(), &st) == 0 && S_ISLNK(st.st_mode))
			unlink(link.c_str());
		if (symlink(target.c_str(), link.c_str()) != 0) {
			if (notes != NULL) {
				notes->push_back(fName + ": Symlinks=" + link + ": "
					+ strerror(errno));
			}
			continue;
		}
		fCreatedLinks.push_back(link);
	}
	return true;
}


void
SocketUnit::Close()
{
	if (!fOpen)
		return;
	for (size_t i = 0; i < fDescriptors.size(); i++)
		close(fDescriptors[i]);
	fDescriptors.clear();
	fOpen = false;

	for (size_t i = 0; i < fCreatedLinks.size(); i++) {
		struct stat st;
		if (lstat(fCreatedLinks[i].c_str(), &st) == 0 && S_ISLNK(st.st_mode))
			unlink(fCreatedLinks[i].c_str());
	}
	fCreatedLinks.clear();

	if (!fRemoveOnStop)
		return;
	for (size_t i = 0; i < fAddresses.size(); i++) {
		const ListenAddress& address = fAddresses[i];
		if (address.form != ListenAddress::UNIX_PATH
			&& address.form != ListenAddress::FIFO_PATH)
			continue;
		struct stat st;
		if (lstat(address.path.c_str(), &st) != 0)
			continue;
		if ((address.form == ListenAddress::UNIX_PATH && S_ISSOCK(st.st_mode))
			|| (address.form == ListenAddress::FIFO_PATH
				&& S_ISFIFO(st.st_mode)))
			unlink(address.path.c_str());
	}
}


bool
SocketUnit::Owns(int fd) const
{
	return std::find(fDescriptors.begin(), fDescriptors.end(), fd)
		!= fDescriptors.end();
}


bool
SocketUnit::Trigger(int64_t now)
{
	fTriggers.push_back(now);
	while (!fTriggers.empty() && fTriggerLimitInterval != kInfinity
		&& now - fTriggers.front() > fTriggerLimitInterval)
		fTriggers.pop_front();
	return !(fTriggerLimitInterval != 0 && fTriggerLimitBurst > 0
		&& (int)fTriggers.size() > fTriggerLimitBurst);
}


SocketUnit::AcceptResult
SocketUnit::AcceptConnection(int fd, int64_t now,
	SocketConnection& connection)
{
	connection = SocketConnection();
	struct sockaddr_storage peer;
	socklen_t length = sizeof(peer);
	int client;
	do {
		client = accept4(fd, (struct sockaddr*)&peer, &length, SOCK_CLOEXEC);
	} while (client < 0 && errno == EINTR);
	if (client < 0)
		return ACCEPT_NONE;

	if (!Trigger(now)) {
		close(client);
		return ACCEPT_LIMIT;
	}
	if (fConnections >= fMaxConnections) {
		close(client);
		return ACCEPT_REFUSED;
	}

	connection.fd = client;
	char number[16];
	snprintf(number, sizeof(number), "%u", fNextInstance++);
	connection.instance = fPrefix + "@" + number + ".service";
	format_peer((struct sockaddr*)&peer, length, connection.remoteAddress,
		connection.remotePort);
	fConnections++;
	return ACCEPT_INSTANCE;
}


void
SocketUnit::ConnectionClosed()
{
	if (fConnections > 0)
		fConnections--;
}


// #pragma mark -


static bool
by_name(const SocketUnit* a, const SocketUnit* b)
{
	return a->Name() < b->Name();
}


void
collect_descriptors(std::vector<const SocketUnit*> sockets,
	std::vector<int>& fds, std::vector<std::string>& names)
{
	fds.clear();
	names.clear();
	std::stable_sort(sockets.begin(), sockets.end(), by_name);
	for (size_t i = 0; i < sockets.size(); i++) {
		if (!sockets[i]->IsOpen())
			continue;
		const std::vector<int>& descriptors = sockets[i]->Descriptors();
		for (size_t j = 0; j < descriptors.size(); j++) {
			fds.push_back(descriptors[j]);
			names.push_back(sockets[i]->DescriptorName());
		}
	}
}


bool
format_peer(const struct sockaddr* address, socklen_t length,
	std::string& host, std::string& port)
{
	host.clear();
	port.clear();
	char text[INET6_ADDRSTRLEN];
	char number[8];
	if (address->sa_family == AF_INET
		&& length >= (socklen_t)sizeof(struct sockaddr_in)) {
		const struct sockaddr_in* in = (const struct sockaddr_in*)address;
		if (inet_ntop(AF_INET, &in->sin_addr, text, sizeof(text)) == NULL)
			return false;
		snprintf(number, sizeof(number), "%u", ntohs(in->sin_port));
	} else if (address->sa_family == AF_INET6
		&& length >= (socklen_t)sizeof(struct sockaddr_in6)) {
		const struct sockaddr_in6* in6 = (const struct sockaddr_in6*)address;
		if (IN6_IS_ADDR_V4MAPPED(&in6->sin6_addr)) {
			if (inet_ntop(AF_INET, &in6->sin6_addr.s6_addr[12], text,
					sizeof(text)) == NULL)
				return false;
		} else if (inet_ntop(AF_INET6, &in6->sin6_addr, text, sizeof(text))
				== NULL)
			return false;
		snprintf(number, sizeof(number), "%u", ntohs(in6->sin6_port));
	} else
		return false;
	host = text;
	port = number;
	return true;
}


}	// namespace units
