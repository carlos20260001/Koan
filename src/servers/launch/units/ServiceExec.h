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

	std::vector<int>	passDescriptors;
		// socket activation: become descriptors 3, 4, ... of the
		// process, with FD_CLOEXEC clear
	bool				setListenPid;
		// adds LISTEN_PID=<the process's own PID> to the environment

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

/*!	Socket activation (docs/koan/LAUNCH-DAEMON-TRIGGERS.md, "Sockets"):
	\a fds become descriptors 3, 4, ... of the process, and the
	environment gets LISTEN_FDS, LISTEN_FDNAMES (\a names joined with ':')
	and LISTEN_PID, replacing any of them it had. Nothing is passed for an
	empty \a fds; the variables are removed then.
*/
void pass_descriptors(ExecRequest& request, const std::vector<int>& fds,
	const std::vector<std::string>& names);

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

/*!	Runs the command lines \a lines of \a unit's \a key (ExecStartPost=,
	ExecReload=, ...) one after the other, waiting for each: at most
	\a timeout (microseconds, kInfinity) per command and until \a deadline
	(monotonic microseconds, kInfinity for none) for all. A command that
	fails, or is killed when its time is up, ends the run with \a failure
	("ExecReload exited 1"), unless it has the "-" prefix.
*/
bool run_exec_lines(const Unit& unit, const char* key,
	const std::vector<std::string>& lines, const UserInfo& user,
	const std::map<std::string, std::string>& environment,
	const std::string& logPath, const std::string& cgroupProcs,
	int64_t timeout, int64_t deadline, std::string* failure);

/*!	A signal by name ("SIGHUP", "HUP", "SIGRTMIN+2") or number; -1 when
	it is none. */
int parse_signal(const std::string& text);

/*!	The [Service] keys of \a unit that are accepted and not applied
	outside a sandbox (sandboxing and resource control), as "Key=". */
std::vector<std::string> unapplied_keys(const Unit& unit);

int64_t monotonic_microseconds();


}	// namespace units


#endif	// LAUNCH_UNITS_SERVICE_EXEC_H
