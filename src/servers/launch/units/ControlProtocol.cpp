/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "ControlProtocol.h"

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

#include <algorithm>


namespace units {


const char* const kControlSocketPath = "/run/launch_daemon/control";

static const char* const kRequestMagic = "unitctl1";
static const char* const kNoBlockFlag = "no-block";


static const struct {
	ControlCommand	command;
	const char*		name;
} kCommands[] = {
	{ CONTROL_LIST, "list" },
	{ CONTROL_STATUS, "status" },
	{ CONTROL_START, "start" },
	{ CONTROL_STOP, "stop" },
	{ CONTROL_RESTART, "restart" },
	{ CONTROL_RELOAD, "reload" },
	{ CONTROL_DAEMON_RELOAD, "daemon-reload" },
	{ CONTROL_SECURITY_STATUS, "security-status" },
	{ CONTROL_SECURITY_LIST, "security-list" },
	{ CONTROL_SC_SERVICE, "sc-service" },
	{ CONTROL_INVALID, NULL }
};


const char*
control_command_name(ControlCommand command)
{
	for (int i = 0; kCommands[i].name != NULL; i++) {
		if (kCommands[i].command == command)
			return kCommands[i].name;
	}
	return "?";
}


ControlCommand
control_command(const std::string& name)
{
	for (int i = 0; kCommands[i].name != NULL; i++) {
		if (name == kCommands[i].name)
			return kCommands[i].command;
	}
	return CONTROL_INVALID;
}


bool
control_command_takes_unit(ControlCommand command)
{
	return command == CONTROL_STATUS || command == CONTROL_START
		|| command == CONTROL_STOP || command == CONTROL_RESTART
		|| command == CONTROL_RELOAD || command == CONTROL_SC_SERVICE;
}


bool
control_command_changes_units(ControlCommand command)
{
	return command != CONTROL_INVALID && command != CONTROL_LIST
		&& command != CONTROL_STATUS && command != CONTROL_SECURITY_STATUS
		&& command != CONTROL_SECURITY_LIST && command != CONTROL_SC_SERVICE;
}


bool
control_command_can_wait(ControlCommand command)
{
	return control_command_changes_units(command);
}


bool
valid_unit_name(const std::string& name)
{
	if (name.empty() || name.size() > kMaxUnitNameLength || name[0] == '.')
		return false;
	for (size_t i = 0; i < name.size(); i++) {
		unsigned char c = (unsigned char)name[i];
		if (c <= 0x20 || c >= 0x7f || c == '/')
			return false;
	}
	size_t dot = name.rfind('.');
	return dot != std::string::npos && dot + 1 < name.size();
}


ControlRequest::ControlRequest()
	:
	command(CONTROL_INVALID),
	noBlock(false)
{
}


UnitStatus::UnitStatus()
	:
	mainPid(-1),
	since(-1),
	nextElapse(-1),
	securityRunning(false)
{
}


SecurityStatus::SecurityStatus()
	:
	known(false),
	runsc(false),
	kvm(false)
{
}


SandboxStatus::SandboxStatus()
	:
	member(false),
	pid(-1),
	vpid(-1),
	since(-1)
{
}


std::string
sandbox_mode_label(const std::string& mode)
{
	static const struct {
		const char*	mode;
		const char*	label;
	} kLabels[] = {
		{ "gvisor-kvm", "Virtualized (gVisor, KVM): Hardware Secured" },
		{ "gvisor-systrap", "Sandboxed (gVisor, systrap): Software Secured" },
		{ "none", "Refused: no sandbox available" },
		{ NULL, NULL }
	};
	for (int i = 0; kLabels[i].mode != NULL; i++) {
		if (mode == kLabels[i].mode)
			return kLabels[i].label;
	}
	return "?";
}


ControlReply::ControlReply()
	:
	success(false)
{
}


ControlReply
ControlReply::Ok(const std::string& message)
{
	ControlReply reply;
	reply.success = true;
	reply.message = message;
	return reply;
}


ControlReply
ControlReply::Error(const std::string& message)
{
	ControlReply reply;
	reply.success = false;
	reply.message = message;
	return reply;
}


static std::vector<std::string>
split_fields(const std::string& line)
{
	std::vector<std::string> fields;
	size_t start = 0;
	while (true) {
		size_t tab = line.find('\t', start);
		if (tab == std::string::npos) {
			fields.push_back(line.substr(start));
			return fields;
		}
		fields.push_back(line.substr(start, tab - start));
		start = tab + 1;
	}
}


static bool
parse_integer(const std::string& text, int64_t minimum, int64_t maximum,
	int64_t& value)
{
	if (text.empty() || text.size() > 20)
		return false;
	size_t i = 0;
	bool negative = false;
	if (text[0] == '-') {
		negative = true;
		i = 1;
		if (text.size() == 1)
			return false;
	}
	uint64_t result = 0;
	for (; i < text.size(); i++) {
		if (text[i] < '0' || text[i] > '9')
			return false;
		uint64_t digit = text[i] - '0';
		if (result > (UINT64_MAX - digit) / 10)
			return false;
		result = result * 10 + digit;
	}
	if (!negative && result > (uint64_t)INT64_MAX)
		return false;
	if (negative && result > (uint64_t)INT64_MAX)
		return false;
	int64_t signedResult = negative ? -(int64_t)result : (int64_t)result;
	if (signedResult < minimum || signedResult > maximum)
		return false;
	value = signedResult;
	return true;
}


static std::string
number(int64_t value)
{
	char text[24];
	snprintf(text, sizeof(text), "%lld", (long long)value);
	return text;
}


std::string
encode_request(const ControlRequest& request)
{
	return std::string(kRequestMagic) + "\t"
		+ control_command_name(request.command) + "\t" + request.unit + "\t"
		+ (request.noBlock ? kNoBlockFlag : "") + "\n";
}


bool
decode_request(const std::string& line, ControlRequest& request,
	std::string* error)
{
	if (line.size() > kMaxRequestSize) {
		if (error != NULL)
			*error = "request too long";
		return false;
	}
	if (line.empty() || line[line.size() - 1] != '\n') {
		if (error != NULL)
			*error = "request without an end of line";
		return false;
	}
	std::string text = line.substr(0, line.size() - 1);
	for (size_t i = 0; i < text.size(); i++) {
		unsigned char c = (unsigned char)text[i];
		if ((c < 0x20 && c != '\t') || c == 0x7f) {
			if (error != NULL)
				*error = "control character in the request";
			return false;
		}
	}
	std::vector<std::string> fields = split_fields(text);
	if (fields.size() != 4 || fields[0] != kRequestMagic) {
		if (error != NULL)
			*error = "not a unitctl request";
		return false;
	}
	ControlRequest result;
	result.command = control_command(fields[1]);
	if (result.command == CONTROL_INVALID) {
		if (error != NULL)
			*error = "unknown command";
		return false;
	}
	if (control_command_takes_unit(result.command)) {
		if (!valid_unit_name(fields[2])) {
			if (error != NULL)
				*error = "invalid unit name";
			return false;
		}
		result.unit = fields[2];
	} else if (!fields[2].empty()) {
		if (error != NULL)
			*error = std::string(control_command_name(result.command))
				+ " takes no unit";
		return false;
	}
	if (fields[3] == kNoBlockFlag)
		result.noBlock = true;
	else if (!fields[3].empty()) {
		if (error != NULL)
			*error = "unknown flags";
		return false;
	}
	request = result;
	return true;
}


std::string
escape_field(const std::string& text)
{
	std::string result;
	result.reserve(text.size());
	for (size_t i = 0; i < text.size(); i++) {
		unsigned char c = (unsigned char)text[i];
		if (c == '\\')
			result += "\\\\";
		else if (c == '\t')
			result += "\\t";
		else if (c == '\n')
			result += "\\n";
		else if (c < 0x20 || c == 0x7f) {
			char hex[8];
			snprintf(hex, sizeof(hex), "\\x%02x", c);
			result += hex;
		} else
			result += (char)c;
	}
	return result;
}


static int
hex_value(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}


bool
unescape_field(const std::string& text, std::string& value)
{
	std::string result;
	for (size_t i = 0; i < text.size(); i++) {
		unsigned char c = (unsigned char)text[i];
		if (c < 0x20 || c == 0x7f)
			return false;
		if (c != '\\') {
			result += (char)c;
			continue;
		}
		if (i + 1 >= text.size())
			return false;
		char next = text[++i];
		if (next == '\\')
			result += '\\';
		else if (next == 't')
			result += '\t';
		else if (next == 'n')
			result += '\n';
		else if (next == 'x') {
			if (i + 2 >= text.size())
				return false;
			int high = hex_value(text[i + 1]);
			int low = hex_value(text[i + 2]);
			if (high < 0 || low < 0)
				return false;
			result += (char)(high * 16 + low);
			i += 2;
		} else
			return false;
	}
	value = result;
	return true;
}


/*!	At most \a length bytes of \a text, not cutting a UTF-8 sequence. */
static std::string
cut(const std::string& text, size_t length)
{
	if (text.size() <= length)
		return text;
	size_t end = length;
	while (end > 0 && ((unsigned char)text[end] & 0xc0) == 0x80)
		end--;
	return text.substr(0, end);
}


std::string
encode_reply(const ControlReply& reply)
{
	std::string text;
	for (size_t i = 0; i < reply.units.size(); i++) {
		const UnitStatus& unit = reply.units[i];
		text += "unit\t" + escape_field(cut(unit.name, kMaxUnitNameLength))
			+ "\t" + escape_field(cut(unit.state, 32))
			+ "\t" + number(unit.mainPid > 0 ? unit.mainPid : -1)
			+ "\t" + number(unit.since >= 0 ? unit.since : -1)
			+ "\t" + number(unit.nextElapse >= 0 ? unit.nextElapse : -1)
			+ "\t" + escape_field(cut(unit.fragmentPath, kMaxReasonLength))
			+ "\t" + escape_field(cut(unit.triggers, kMaxUnitNameLength))
			+ "\t" + escape_field(cut(unit.reason, kMaxReasonLength)) + "\n";
		for (size_t n = 0; n < unit.notApplied.size() && n < kMaxNotes; n++) {
			text += "note\t" + escape_field(cut(unit.notApplied[n],
				kMaxNoteLength)) + "\n";
		}
		if (!unit.securityMode.empty()) {
			text += "security\t" + escape_field(cut(unit.securityMode, 32))
				+ "\t" + (unit.securityRunning ? "1" : "0") + "\n";
		}
	}
	const SecurityStatus& machine = reply.machine;
	if (machine.known) {
		text += std::string("machine\t") + (machine.runsc ? "1" : "0")
			+ "\t" + escape_field(cut(machine.runscVersion, 128))
			+ "\t" + (machine.kvm ? "1" : "0")
			+ "\t" + escape_field(cut(machine.kvmProblem, kMaxReasonLength))
			+ "\t" + escape_field(cut(machine.mode, 32)) + "\n";
		for (size_t i = 0; i < machine.running.size(); i++) {
			text += "running\t" + escape_field(cut(machine.running[i].first,
				32)) + "\t" + number(std::max(machine.running[i].second, 0))
				+ "\n";
		}
	}
	for (size_t i = 0; i < reply.sandboxes.size(); i++) {
		const SandboxStatus& sandbox = reply.sandboxes[i];
		text += "sandbox\t" + escape_field(cut(sandbox.name,
				kMaxUnitNameLength))
			+ "\t" + (sandbox.member ? "1" : "0")
			+ "\t" + escape_field(cut(sandbox.state, 32))
			+ "\t" + escape_field(cut(sandbox.mode, 32))
			+ "\t" + number(sandbox.pid > 0 ? sandbox.pid : -1)
			+ "\t" + number(sandbox.vpid > 0 ? sandbox.vpid : -1)
			+ "\t" + number(sandbox.since >= 0 ? sandbox.since : -1)
			+ "\t" + escape_field(cut(sandbox.fallback, kMaxReasonLength))
			+ "\n";
	}
	text += std::string(reply.success ? "ok" : "error") + "\t"
		+ escape_field(cut(reply.message, kMaxReasonLength)) + "\n";
	return text;
}


static bool
is_flag(const std::string& text)
{
	return text == "0" || text == "1";
}


bool
decode_reply(const std::string& text, ControlReply& reply,
	std::string* error)
{
	ControlReply result;
	bool done = false;
	size_t start = 0;
	std::string problem;
	while (start < text.size() && problem.empty()) {
		size_t end = text.find('\n', start);
		if (end == std::string::npos) {
			problem = "truncated reply";
			break;
		}
		std::string line = text.substr(start, end - start);
		start = end + 1;
		if (line.size() > kMaxReplyLine) {
			problem = "reply line too long";
			break;
		}
		if (done) {
			problem = "data after the result";
			break;
		}
		std::vector<std::string> fields = split_fields(line);
		std::vector<std::string> values(fields.size());
		for (size_t i = 0; i < fields.size(); i++) {
			if (!unescape_field(fields[i], values[i])) {
				problem = "invalid escape in the reply";
				break;
			}
		}
		if (!problem.empty())
			break;

		if (values[0] == "unit" && values.size() == 9) {
			UnitStatus unit;
			int64_t pid, since, next;
			if (!parse_integer(values[3], -1, INT_MAX, pid)
				|| pid == 0
				|| !parse_integer(values[4], -1, INT64_MAX, since)
				|| !parse_integer(values[5], -1, INT64_MAX, next)
				|| values[1].empty() || values[2].empty()) {
				problem = "invalid unit record";
				break;
			}
			unit.name = values[1];
			unit.state = values[2];
			unit.mainPid = (pid_t)pid;
			unit.since = since;
			unit.nextElapse = next;
			unit.fragmentPath = values[6];
			unit.triggers = values[7];
			unit.reason = values[8];
			result.units.push_back(unit);
		} else if (values[0] == "note" && values.size() == 2) {
			if (result.units.empty()) {
				problem = "note without a unit";
				break;
			}
			result.units.back().notApplied.push_back(values[1]);
		} else if (values[0] == "security" && values.size() == 3) {
			if (result.units.empty() || values[1].empty()
				|| (values[2] != "0" && values[2] != "1")) {
				problem = "invalid security record";
				break;
			}
			result.units.back().securityMode = values[1];
			result.units.back().securityRunning = values[2] == "1";
		} else if (values[0] == "machine" && values.size() == 6) {
			if (result.machine.known || !is_flag(values[1])
				|| !is_flag(values[3]) || values[5].empty()) {
				problem = "invalid machine record";
				break;
			}
			result.machine.known = true;
			result.machine.runsc = values[1] == "1";
			result.machine.runscVersion = values[2];
			result.machine.kvm = values[3] == "1";
			result.machine.kvmProblem = values[4];
			result.machine.mode = values[5];
		} else if (values[0] == "running" && values.size() == 3) {
			int64_t count;
			if (!result.machine.known || values[1].empty()
				|| !parse_integer(values[2], 0, INT_MAX, count)) {
				problem = "invalid running record";
				break;
			}
			result.machine.running.push_back(
				std::make_pair(values[1], (int)count));
		} else if (values[0] == "sandbox" && values.size() == 9) {
			SandboxStatus sandbox;
			int64_t pid, vpid, since;
			if (values[1].empty() || !is_flag(values[2])
				|| !parse_integer(values[5], -1, INT_MAX, pid) || pid == 0
				|| !parse_integer(values[6], -1, INT_MAX, vpid) || vpid == 0
				|| !parse_integer(values[7], -1, INT64_MAX, since)) {
				problem = "invalid sandbox record";
				break;
			}
			sandbox.name = values[1];
			sandbox.member = values[2] == "1";
			sandbox.state = values[3];
			sandbox.mode = values[4];
			sandbox.pid = (pid_t)pid;
			sandbox.vpid = (pid_t)vpid;
			sandbox.since = since;
			sandbox.fallback = values[8];
			result.sandboxes.push_back(sandbox);
		} else if ((values[0] == "ok" || values[0] == "error")
			&& values.size() == 2) {
			result.success = values[0] == "ok";
			result.message = values[1];
			done = true;
		} else
			problem = "unknown record in the reply";
	}
	if (problem.empty() && !done)
		problem = "reply without a result";
	if (!problem.empty()) {
		if (error != NULL)
			*error = problem;
		return false;
	}
	reply = result;
	return true;
}


// #pragma mark - client


int64_t
realtime_microseconds()
{
	struct timespec now;
	clock_gettime(CLOCK_REALTIME, &now);
	return (int64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000;
}


static int64_t
monotonic_now()
{
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	return (int64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000;
}


/*!	Waits for \a events on \a fd until \a deadline (monotonic
	microseconds, -1 for none). False on timeout.
*/
static bool
wait_for(int fd, short events, int64_t deadline)
{
	while (true) {
		int timeout = -1;
		if (deadline >= 0) {
			int64_t left = deadline - monotonic_now();
			if (left <= 0)
				return false;
			timeout = left > INT_MAX / 1000 ? INT_MAX
				: (int)((left + 999) / 1000);
		}
		struct pollfd pfd = { fd, events, 0 };
		int result = poll(&pfd, 1, timeout);
		if (result > 0)
			return true;
		if (result < 0 && errno != EINTR)
			return true;
				// the next call reports the error
	}
}


bool
control_transact(const std::string& socketPath, const ControlRequest& request,
	ControlReply& reply, std::string* error, int64_t timeout)
{
	int64_t deadline = timeout >= 0 ? monotonic_now() + timeout : -1;
	struct sockaddr_un address;
	memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	if (socketPath.size() >= sizeof(address.sun_path)) {
		if (error != NULL)
			*error = socketPath + ": path too long";
		return false;
	}
	memcpy(address.sun_path, socketPath.c_str(), socketPath.size());

	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0) {
		if (error != NULL)
			*error = std::string("socket: ") + strerror(errno);
		return false;
	}
	if (connect(fd, (struct sockaddr*)&address, sizeof(address)) != 0) {
		if (error != NULL) {
			*error = "cannot reach the launch_daemon at " + socketPath + ": "
				+ strerror(errno);
		}
		close(fd);
		return false;
	}

	std::string problem;
	std::string data = encode_request(request);
	size_t sent = 0;
	while (sent < data.size() && problem.empty()) {
		if (!wait_for(fd, POLLOUT, deadline)) {
			problem = "timed out";
			break;
		}
		ssize_t bytes = send(fd, data.c_str() + sent, data.size() - sent,
			MSG_NOSIGNAL | MSG_DONTWAIT);
		if (bytes > 0)
			sent += bytes;
		else if (bytes < 0 && errno != EINTR && errno != EAGAIN
			&& errno != EWOULDBLOCK)
			problem = std::string("sending the request: ") + strerror(errno);
	}

	// read up to the result line; the server closes after it
	std::string text;
	size_t lineStart = 0;
	bool complete = false;
	while (problem.empty() && !complete) {
		if (!wait_for(fd, POLLIN, deadline)) {
			problem = "timed out waiting for the launch_daemon";
			break;
		}
		char buffer[16384];
		ssize_t bytes = recv(fd, buffer, sizeof(buffer), MSG_DONTWAIT);
		if (bytes < 0) {
			if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)
				continue;
			problem = std::string("reading the reply: ") + strerror(errno);
			break;
		}
		if (bytes == 0) {
			problem = "the launch_daemon closed the connection without a "
				"result";
			break;
		}
		text.append(buffer, bytes);
		if (text.size() > kMaxReplySize) {
			problem = "reply too long";
			break;
		}
		while (true) {
			size_t end = text.find('\n', lineStart);
			if (end == std::string::npos) {
				if (text.size() - lineStart > kMaxReplyLine)
					problem = "reply line too long";
				break;
			}
			if (text.compare(lineStart, 3, "ok\t") == 0
				|| text.compare(lineStart, 6, "error\t") == 0) {
				text.erase(end + 1);
				complete = true;
				break;
			}
			lineStart = end + 1;
		}
	}
	close(fd);

	if (problem.empty() && !decode_reply(text, reply, &problem)) {
		// problem set
	}
	if (!problem.empty()) {
		if (error != NULL)
			*error = problem;
		return false;
	}
	return true;
}


// #pragma mark - unitctl


std::string
unitctl_usage()
{
	return
		"usage: unitctl [--no-block] <command> [<unit>]\n"
		"\n"
		"  list               one line per unit: name, state, main PID\n"
		"  status <unit>      state, main PID, since when, the reason of a\n"
		"                     failure, a timer's next elapse, the keys not\n"
		"                     applied\n"
		"  start <unit>       start the unit with what it requires\n"
		"  stop <unit>        stop the unit and the units that require it\n"
		"  restart <unit>     stop, then start\n"
		"  reload <unit>      run ExecReload=, or signal a "
			"Type=notify-reload service\n"
		"  daemon-reload      read unit files and launch_units.conf again\n"
		"  security status    the sandboxes this machine offers, the mode a\n"
		"                     [Sandboxed] start gets now, and the running\n"
		"                     [Sandboxed] units per mode\n"
		"  security list      one line per running [Sandboxed] unit: name,\n"
		"                     mode, label, PID, vPID\n"
		"  sc-service <unit>  the sandbox of one unit\n"
		"\n"
		"  --no-block         return once the job is queued\n"
		"\n"
		"Exit status: 0 success, 1 failure, 2 usage error, 3 status of a "
			"unit that is\nnot active.\n";
}


std::string
unit_name_argument(const std::string& text)
{
	static const char* const kTypes[] = { "service", "target", "timer",
		"socket", "path", "mount", "automount", "swap", "slice", "scope",
		"device", NULL };
	size_t dot = text.rfind('.');
	if (dot != std::string::npos) {
		std::string type = text.substr(dot + 1);
		for (int i = 0; kTypes[i] != NULL; i++) {
			if (type == kTypes[i])
				return text;
		}
	}
	return text + ".service";
}


bool
parse_unitctl_arguments(const std::vector<std::string>& arguments,
	ControlRequest& request, bool& help, std::string* error)
{
	std::vector<std::string> positional;
	bool noBlock = false;
	bool optionsDone = false;
	help = false;
	for (size_t i = 0; i < arguments.size(); i++) {
		const std::string& argument = arguments[i];
		if (!optionsDone && argument == "--")
			optionsDone = true;
		else if (!optionsDone && argument == "--no-block")
			noBlock = true;
		else if (!optionsDone && (argument == "-h" || argument == "--help"))
			help = true;
		else if (!optionsDone && argument.size() > 1 && argument[0] == '-') {
			if (error != NULL)
				*error = "unknown option " + argument;
			return false;
		} else
			positional.push_back(argument);
	}
	if (help)
		return true;
	if (positional.empty()) {
		if (error != NULL)
			*error = "no command given";
		return false;
	}

	ControlRequest result;
	if (positional[0] == "security") {
		// "security status" and "security list": one command each on the
		// wire
		if (positional.size() < 2) {
			if (error != NULL)
				*error = "security needs status or list";
			return false;
		}
		if (positional[1] == "status")
			result.command = CONTROL_SECURITY_STATUS;
		else if (positional[1] == "list")
			result.command = CONTROL_SECURITY_LIST;
		else {
			if (error != NULL)
				*error = "unknown command security " + positional[1];
			return false;
		}
		if (positional.size() > 2) {
			if (error != NULL)
				*error = "security " + positional[1] + " takes no unit name";
			return false;
		}
		if (noBlock) {
			if (error != NULL)
				*error = "--no-block does not apply to security";
			return false;
		}
		request = result;
		return true;
	}
	result.command = control_command(positional[0]);
	if (result.command == CONTROL_INVALID
		|| result.command == CONTROL_SECURITY_STATUS
		|| result.command == CONTROL_SECURITY_LIST) {
		if (error != NULL)
			*error = "unknown command " + positional[0];
		return false;
	}
	if (control_command_takes_unit(result.command)) {
		if (positional.size() < 2) {
			if (error != NULL)
				*error = positional[0] + " needs a unit name";
			return false;
		}
		if (positional.size() > 2) {
			if (error != NULL)
				*error = "too many arguments";
			return false;
		}
		result.unit = unit_name_argument(positional[1]);
		if (!valid_unit_name(result.unit)) {
			if (error != NULL)
				*error = "invalid unit name " + positional[1];
			return false;
		}
	} else if (positional.size() > 1) {
		if (error != NULL)
			*error = positional[0] + " takes no unit name";
		return false;
	}
	if (noBlock && !control_command_can_wait(result.command)) {
		if (error != NULL)
			*error = "--no-block does not apply to " + positional[0];
		return false;
	}
	result.noBlock = noBlock;
	request = result;
	return true;
}


int
unitctl_exit_status(const ControlRequest& request, bool transported,
	const ControlReply& reply)
{
	if (!transported || !reply.success)
		return UNITCTL_FAILURE;
	if (request.command == CONTROL_STATUS) {
		if (reply.units.size() != 1)
			return UNITCTL_FAILURE;
		const std::string& state = reply.units[0].state;
		if (state != "active" && state != "reloading")
			return UNITCTL_NOT_ACTIVE;
	}
	if (request.command == CONTROL_SC_SERVICE && reply.sandboxes.size() != 1)
		return UNITCTL_FAILURE;
	if (request.command == CONTROL_SECURITY_STATUS && !reply.machine.known)
		return UNITCTL_FAILURE;
	return UNITCTL_SUCCESS;
}


std::string
format_timestamp(int64_t realtime)
{
	time_t seconds = (time_t)(realtime >= 0 ? realtime / 1000000
		: -((-realtime + 999999) / 1000000));
	struct tm broken;
	if (gmtime_r(&seconds, &broken) == NULL)
		return "?";
	char text[64];
	snprintf(text, sizeof(text), "%04d-%02d-%02d %02d:%02d:%02d UTC",
		broken.tm_year + 1900, broken.tm_mon + 1, broken.tm_mday,
		broken.tm_hour, broken.tm_min, broken.tm_sec);
	return text;
}


std::string
format_duration(int64_t microseconds)
{
	if (microseconds <= 0)
		return "0s";
	if (microseconds < 1000000) {
		char text[24];
		snprintf(text, sizeof(text), "%lldms",
			(long long)(microseconds / 1000));
		return text;
	}
	int64_t seconds = microseconds / 1000000;
	static const struct { int64_t length; const char* suffix; } kParts[] = {
		{ 86400, "d" }, { 3600, "h" }, { 60, "min" }, { 1, "s" }, { 0, NULL }
	};
	std::string text;
	for (int i = 0; kParts[i].suffix != NULL; i++) {
		int64_t count = seconds / kParts[i].length;
		seconds -= count * kParts[i].length;
		if (count == 0)
			continue;
		if (!text.empty())
			text += " ";
		text += number(count) + kParts[i].suffix;
	}
	return text;
}


static std::string
pad(const std::string& text, size_t width)
{
	if (text.size() >= width)
		return text;
	return text + std::string(width - text.size(), ' ');
}


std::string
format_unit_list(const std::vector<UnitStatus>& units)
{
	size_t nameWidth = 4;
	size_t stateWidth = 5;
	for (size_t i = 0; i < units.size(); i++) {
		nameWidth = std::max(nameWidth, std::min<size_t>(
			units[i].name.size(), 60));
		stateWidth = std::max(stateWidth, units[i].state.size());
	}
	std::string text = pad("UNIT", nameWidth) + "  " + pad("STATE", stateWidth)
		+ "  PID\n";
	for (size_t i = 0; i < units.size(); i++) {
		text += pad(units[i].name, nameWidth) + "  "
			+ pad(units[i].state, stateWidth) + "  "
			+ (units[i].mainPid > 0 ? number(units[i].mainPid) : "-") + "\n";
	}
	text += "\n" + number(units.size())
		+ (units.size() == 1 ? " unit\n" : " units\n");
	return text;
}


static void
add_field(std::string& text, const char* label, const std::string& value)
{
	char prefix[32];
	snprintf(prefix, sizeof(prefix), "%12s ", label);
	text += prefix + value + "\n";
}


std::string
format_unit_status(const UnitStatus& status, int64_t now)
{
	std::string text = status.name + "\n";
	std::string state = status.state;
	if (status.since >= 0) {
		state += " since " + format_timestamp(status.since) + " ("
			+ format_duration(now - status.since) + " ago)";
	}
	add_field(text, "State:", state);
	add_field(text, "Main PID:",
		status.mainPid > 0 ? number(status.mainPid) : "-");
	if (!status.reason.empty())
		add_field(text, "Reason:", status.reason);
	if (status.nextElapse >= 0) {
		std::string next = format_timestamp(status.nextElapse);
		if (status.nextElapse > now)
			next += " (in " + format_duration(status.nextElapse - now) + ")";
		else
			next += " (due)";
		add_field(text, "Next elapse:", next);
	}
	if (!status.triggers.empty())
		add_field(text, "Triggers:", status.triggers);
	if (!status.securityMode.empty()) {
		std::string security = status.securityMode + " ("
			+ sandbox_mode_label(status.securityMode) + ")";
		if (!status.securityRunning)
			security += ", next start";
		add_field(text, "Security:", security);
	}
	if (!status.fragmentPath.empty())
		add_field(text, "Unit file:", status.fragmentPath);
	for (size_t i = 0; i < status.notApplied.size(); i++)
		add_field(text, i == 0 ? "Not applied:" : "", status.notApplied[i]);
	return text;
}


std::string
format_security_status(const SecurityStatus& status)
{
	std::string text;
	std::string runsc = status.runsc ? "installed" : "not installed";
	if (status.runsc && !status.runscVersion.empty())
		runsc += " (" + status.runscVersion + ")";
	add_field(text, "runsc:", runsc);
	std::string kvm = status.kvm ? "usable" : "not usable";
	if (!status.kvm && !status.kvmProblem.empty())
		kvm += " (" + status.kvmProblem + ")";
	add_field(text, "KVM:", kvm);
	add_field(text, "New starts:", status.mode + " ("
		+ sandbox_mode_label(status.mode) + ")");
	std::string running;
	for (size_t i = 0; i < status.running.size(); i++) {
		if (!running.empty())
			running += ", ";
		running += number(status.running[i].second) + " "
			+ status.running[i].first;
	}
	add_field(text, "Running:", running.empty() ? "0" : running);
	return text;
}


std::string
format_security_list(const std::vector<SandboxStatus>& units)
{
	size_t nameWidth = 4;
	size_t modeWidth = 4;
	size_t labelWidth = 5;
	for (size_t i = 0; i < units.size(); i++) {
		nameWidth = std::max(nameWidth, std::min<size_t>(
			units[i].name.size(), 60));
		modeWidth = std::max(modeWidth, units[i].mode.size());
		labelWidth = std::max(labelWidth,
			sandbox_mode_label(units[i].mode).size());
	}
	std::string text = pad("UNIT", nameWidth) + "  " + pad("MODE", modeWidth)
		+ "  " + pad("LABEL", labelWidth) + "  " + pad("PID", 7) + "  VPID\n";
	for (size_t i = 0; i < units.size(); i++) {
		const SandboxStatus& unit = units[i];
		text += pad(unit.name, nameWidth) + "  " + pad(unit.mode, modeWidth)
			+ "  " + pad(sandbox_mode_label(unit.mode), labelWidth) + "  "
			+ pad(unit.pid > 0 ? number(unit.pid) : "-", 7) + "  "
			+ (unit.vpid > 0 ? number(unit.vpid) : "-") + "\n";
	}
	text += "\n" + number(units.size()) + (units.size() == 1
		? " sandboxed unit running\n" : " sandboxed units running\n");
	return text;
}


std::string
format_sandbox_service(const SandboxStatus& status, int64_t now)
{
	if (!status.member)
		return status.name + " is not in [Sandboxed]\n";
	std::string text = status.name + "\n";
	add_field(text, "Sandboxed:", "yes");
	add_field(text, "State:", status.state);
	bool running = status.since >= 0;
	if (!running) {
		add_field(text, "Next start:", status.mode + " ("
			+ sandbox_mode_label(status.mode) + ")");
		return text;
	}
	add_field(text, "Mode:", status.mode);
	add_field(text, "Label:", sandbox_mode_label(status.mode));
	add_field(text, "PID:", status.pid > 0 ? number(status.pid) : "-");
	add_field(text, "vPID:", status.vpid > 0 ? number(status.vpid) : "-");
	add_field(text, "Since:", format_timestamp(status.since) + " ("
		+ format_duration(now - status.since) + " ago)");
	add_field(text, "Fallback:", status.fallback.empty() ? "no"
		: "yes, " + status.fallback);
	return text;
}


int
unitctl_main(const std::vector<std::string>& arguments,
	const std::string& socketPath, std::string& output, std::string& errors)
{
	ControlRequest request;
	bool help = false;
	std::string error;
	if (!parse_unitctl_arguments(arguments, request, help, &error)) {
		errors += "unitctl: " + error + "\n" + unitctl_usage();
		return UNITCTL_USAGE;
	}
	if (help) {
		output += unitctl_usage();
		return UNITCTL_SUCCESS;
	}

	ControlReply reply;
	bool transported = control_transact(socketPath, request, reply, &error);
	if (!transported) {
		errors += "unitctl: " + error + "\n";
		return UNITCTL_FAILURE;
	}
	int status = unitctl_exit_status(request, transported, reply);
	if (!reply.success) {
		errors += "unitctl: " + reply.message + "\n";
		return status;
	}
	switch (request.command) {
		case CONTROL_LIST:
			output += format_unit_list(reply.units);
			break;
		case CONTROL_STATUS:
			if (reply.units.size() != 1) {
				errors += "unitctl: malformed status reply\n";
				break;
			}
			output += format_unit_status(reply.units[0],
				realtime_microseconds());
			break;
		case CONTROL_SECURITY_STATUS:
			if (!reply.machine.known) {
				errors += "unitctl: malformed security status reply\n";
				break;
			}
			output += format_security_status(reply.machine);
			break;
		case CONTROL_SECURITY_LIST:
			output += format_security_list(reply.sandboxes);
			break;
		case CONTROL_SC_SERVICE:
			if (reply.sandboxes.size() != 1) {
				errors += "unitctl: malformed sc-service reply\n";
				break;
			}
			output += format_sandbox_service(reply.sandboxes[0],
				realtime_microseconds());
			break;
		default:
			if (!reply.message.empty())
				output += reply.message + "\n";
			break;
	}
	return status;
}


}	// namespace units
