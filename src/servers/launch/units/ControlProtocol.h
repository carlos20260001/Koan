/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef LAUNCH_UNITS_CONTROL_PROTOCOL_H
#define LAUNCH_UNITS_CONTROL_PROTOCOL_H


//!	unitctl and the launch_daemon's control socket
//!	(docs/koan/LAUNCH-DAEMON-TRIGGERS.md, "unitctl"): the requests and
//!	replies on the wire, unitctl's command line, exit statuses and output.
//!	Standard C++ and POSIX only: launch_unit_test runs it on the build host,
//!	and unitctl is built from it.
//!
//!	A request is one line of at most kMaxRequestSize bytes:
//!		"unitctl1" TAB command TAB unit TAB flags LF
//!	with an empty unit for list and daemon-reload, and flags empty or
//!	"no-block". A reply is a sequence of lines of TAB separated fields
//!	(backslash escapes for backslash, TAB, LF and other control
//!	characters), each at most kMaxReplyLine bytes:
//!		"unit" name state pid since next path triggers reason
//!		"note" text			(a key not applied, of the unit before it)
//!	and ends with exactly one result line, after which the server closes:
//!		"ok" message, or "error" message


#include <stdint.h>
#include <string>
#include <sys/types.h>
#include <vector>


namespace units {


extern const char* const kControlSocketPath;
	// "/run/launch_daemon/control"

static const size_t kMaxRequestSize = 1024;
	// one request line, its LF included
static const size_t kMaxReplyLine = 16384;
static const size_t kMaxReplySize = 8 * 1024 * 1024;
static const size_t kMaxUnitNameLength = 255;
static const size_t kMaxReasonLength = 1024;
static const size_t kMaxNoteLength = 512;
static const size_t kMaxNotes = 64;


enum ControlCommand {
	CONTROL_INVALID,
	CONTROL_LIST,
	CONTROL_STATUS,
	CONTROL_START,
	CONTROL_STOP,
	CONTROL_RESTART,
	CONTROL_RELOAD,
	CONTROL_DAEMON_RELOAD
};

const char* control_command_name(ControlCommand command);
ControlCommand control_command(const std::string& name);
	// CONTROL_INVALID for an unknown name
bool control_command_takes_unit(ControlCommand command);
bool control_command_changes_units(ControlCommand command);
	// everything but list and status: root only
bool control_command_can_wait(ControlCommand command);
	// start, stop, restart, reload, daemon-reload: --no-block applies

bool valid_unit_name(const std::string& name);
	// printable ASCII without white space or '/', a type after the last '.'


struct ControlRequest {
	ControlCommand		command;
	std::string			unit;
	bool				noBlock;

						ControlRequest();
};

std::string encode_request(const ControlRequest& request);
bool decode_request(const std::string& line, ControlRequest& request,
	std::string* error);
	// \a line with its LF


/*!	What list and status report of one unit. */
struct UnitStatus {
	std::string			name;
	std::string			state;
		// unit_state_name(), or "reloading"
	pid_t				mainPid;		// -1 for none
	int64_t				since;
		// CLOCK_REALTIME microseconds the state was entered, -1 unknown
	int64_t				nextElapse;
		// timers: CLOCK_REALTIME microseconds of the next elapse, -1 none
	std::string			fragmentPath;
	std::string			triggers;		// trigger units: the service
	std::string			reason;			// of a failure, or a skip
	std::vector<std::string> notApplied;
		// the keys of the unit that are accepted and not applied

						UnitStatus();
};


struct ControlReply {
	bool				success;
	std::string			message;
	std::vector<UnitStatus> units;

						ControlReply();
	static	ControlReply Ok(const std::string& message);
	static	ControlReply Error(const std::string& message);
};

std::string escape_field(const std::string& text);
bool unescape_field(const std::string& text, std::string& value);

std::string encode_reply(const ControlReply& reply);
	// fields cut to the limits above, so every line fits kMaxReplyLine
bool decode_reply(const std::string& text, ControlReply& reply,
	std::string* error);
	// the whole reply, up to and including its result line


/*!	Sends \a request to the launch_daemon listening on \a socketPath and
	reads its reply. False with \a error when it cannot be reached or the
	reply is malformed; a reply that reports a failure is still true.
	\a timeout in microseconds bounds the whole exchange (-1: none, as
	commands wait for their jobs).
*/
bool control_transact(const std::string& socketPath,
	const ControlRequest& request, ControlReply& reply, std::string* error,
	int64_t timeout = -1);


// #pragma mark - unitctl


enum {
	UNITCTL_SUCCESS = 0,
	UNITCTL_FAILURE = 1,
	UNITCTL_USAGE = 2,
	UNITCTL_NOT_ACTIVE = 3
};

std::string unitctl_usage();

/*!	unitctl's arguments (without argv[0]). False with \a error for a
	usage error; \a help is set for -h and --help.
*/
bool parse_unitctl_arguments(const std::vector<std::string>& arguments,
	ControlRequest& request, bool& help, std::string* error);

std::string unit_name_argument(const std::string& text);
	// a name without a known unit type gets ".service"

/*!	The exit status of a command whose exchange \a transported (or not)
	and got \a reply: 0, 1 on failure, 3 for status of a unit that is not
	active (reloading counts as active).
*/
int unitctl_exit_status(const ControlRequest& request, bool transported,
	const ControlReply& reply);

std::string format_timestamp(int64_t realtime);
	// "2026-12-09 17:00:00 UTC"
std::string format_duration(int64_t microseconds);
	// "2d 3h 4min 5s", "350ms", "0s"
std::string format_unit_list(const std::vector<UnitStatus>& units);
std::string format_unit_status(const UnitStatus& status, int64_t now);
	// \a now: CLOCK_REALTIME microseconds

/*!	unitctl: runs the command line \a arguments against \a socketPath and
	returns the exit status; what it prints goes to \a output and
	\a errors.
*/
int unitctl_main(const std::vector<std::string>& arguments,
	const std::string& socketPath, std::string& output, std::string& errors);

int64_t realtime_microseconds();


}	// namespace units


#endif	// LAUNCH_UNITS_CONTROL_PROTOCOL_H
