/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef LAUNCH_UNITS_SERVICE_EXEC_H
#define LAUNCH_UNITS_SERVICE_EXEC_H


//!	The execution environment of a service's processes
//!	(systemd.exec(5), the part docs/koan/LAUNCH-DAEMON-UNITS.md lists).
//!	POSIX only: launch_unit_test runs real processes through it.


#include <map>
#include <string>
#include <sys/resource.h>
#include <sys/types.h>
#include <utility>
#include <vector>

#include "UnitFile.h"
#include "UnitLoader.h"


namespace units {


struct StdioSpec {
	enum Kind {
		NONE,		// /dev/null
		INHERIT,	// stdin's (for output) / stdout's (for stderr)
		TTY,
		FILE_WRITE,	// file:
		FILE_APPEND,// append:, journal and syslog (the unit's log)
		FILE_TRUNCATE,
		KMSG
	};

	Kind				kind;
	std::string			path;

						StdioSpec() : kind(NONE) {}
};


/*!	Everything a process needs, prepared before the fork: the child only
	makes system calls.
*/
struct ExecRequest {
	std::string			path;
	std::vector<std::string> arguments;		// argv
	std::vector<std::string> environment;	// "KEY=value"

	bool				dropPrivileges;
	uid_t				uid;
	gid_t				gid;
	std::vector<gid_t>	groups;

	std::string			workingDirectory;
	bool				workingDirectoryOptional;
	mode_t				umask;
	bool				setNice;
	int					nice;
	std::string			oomScoreAdjust;		// "" to leave it
	std::vector<std::pair<int, struct rlimit> > limits;
	int					ioPriority;			// -1 to leave it
	int					schedulingPolicy;	// -1 to leave it
	int					schedulingPriority;
	bool				noNewPrivileges;

	StdioSpec			input;
	StdioSpec			output;
	StdioSpec			error;
	std::string			ttyPath;
	bool				ttyVHangup;
	bool				ttyForce;

	std::string			cgroupProcs;
		// cgroup.procs to join before exec, "" for none

						ExecRequest();
};


struct UserInfo {
	bool				known;
	std::string			name;
	uid_t				uid;
	gid_t				gid;
	std::string			home;
	std::string			shell;
	std::vector<gid_t>	groups;

						UserInfo() : known(false), uid(0), gid(0) {}
};


/*!	User=, Group=, SupplementaryGroups= (root without User=). */
bool resolve_user(const Unit& unit, UserInfo& user, std::string* error);

/*!	The environment the unit's processes get (before $VAR expansion of
	the command line): PATH, LANG, the user's, Environment=,
	EnvironmentFile=, PassEnvironment=, UnsetEnvironment=, \a extra.
*/
std::map<std::string, std::string> unit_environment(const Unit& unit,
	const UserInfo& user, const std::map<std::string, std::string>& extra,
	const std::string& root = "");

std::string find_program(const std::string& name);
	// the path of a command without "/" ("seatd")

/*!	Fills \a request for one command line of \a unit. */
bool prepare_exec(const Unit& unit, const ExecCommand& command,
	const UserInfo& user, const std::map<std::string, std::string>& environment,
	const std::string& logPath, const std::string& cgroupProcs,
	ExecRequest& request, std::string* error);

/*!	Forks and executes. Returns the pid, or -1 with \a error set; an exec
	failure is reported here (a status pipe), not as an exit. \a _pidfd gets
	a pidfd of the child (-1 if the kernel has none).
*/
pid_t spawn_process(const ExecRequest& request, int* _pidfd,
	std::string* error);

/*!	Waits for a child by its pidfd; false on timeout (microseconds,
	kInfinity). */
bool wait_child(int pidfd, pid_t pid, int64_t timeout, int& exitCode,
	int& exitSignal);

/*!	"KEY=value" words of one Environment= value, and the lines of an
	EnvironmentFile=. */
void parse_environment_assignments(const std::string& text,
	std::map<std::string, std::string>& environment);
void parse_environment_file(const std::string& text,
	std::map<std::string, std::string>& environment);

/*!	Directories of RuntimeDirectory= and friends, created and given to
	the user. */
bool create_unit_directories(const Unit& unit, const UserInfo& user,
	std::map<std::string, std::string>& environment, std::string* error,
	const std::string& root = "");
void remove_runtime_directories(const Unit& unit,
	const std::string& root = "");

int64_t monotonic_microseconds();


}	// namespace units


#endif	// LAUNCH_UNITS_SERVICE_EXEC_H
