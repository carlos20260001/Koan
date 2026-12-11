/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "ServiceExec.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <poll.h>
#include <pwd.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include <fstream>
#include <sstream>


#ifndef P_PIDFD
#	define P_PIDFD 3
#endif


namespace units {


static const char* const kDefaultPath
	= "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin";


ExecRequest::ExecRequest()
	:
	dropPrivileges(false),
	uid(0),
	gid(0),
	workingDirectoryOptional(false),
	umask(022),
	setNice(false),
	nice(0),
	ioPriority(-1),
	schedulingPolicy(-1),
	schedulingPriority(0),
	noNewPrivileges(false),
	ttyVHangup(false),
	ttyForce(false),
	setListenPid(false)
{
}


int64_t
monotonic_microseconds()
{
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	return (int64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000;
}


// #pragma mark - user and environment


static bool
lookup_group(const std::string& name, gid_t& gid)
{
	char* end;
	long number = strtol(name.c_str(), &end, 10);
	if (*end == '\0' && !name.empty()) {
		gid = (gid_t)number;
		return true;
	}
	struct group* group = getgrnam(name.c_str());
	if (group == NULL)
		return false;
	gid = group->gr_gid;
	return true;
}


bool
resolve_user(const Unit& unit, UserInfo& user, std::string* error)
{
	user = UserInfo();
	std::string name = expand_specifiers(unit.file.Value("Service", "User"),
		unit.specifiers);
	if (unit.file.Bool("Service", "DynamicUser", false)) {
		if (error != NULL)
			*error = "DynamicUser= is not supported";
		return false;
	}

	struct passwd* entry = NULL;
	if (name.empty())
		entry = getpwuid(0);
	else {
		char* end;
		long number = strtol(name.c_str(), &end, 10);
		entry = *end == '\0' ? getpwuid((uid_t)number)
			: getpwnam(name.c_str());
	}
	if (entry == NULL) {
		if (error != NULL)
			*error = "unknown user \"" + name + "\"";
		return false;
	}
	user.known = !name.empty();
	user.name = entry->pw_name;
	user.uid = entry->pw_uid;
	user.gid = entry->pw_gid;
	user.home = entry->pw_dir != NULL ? entry->pw_dir : "/";
	user.shell = entry->pw_shell != NULL ? entry->pw_shell : "/bin/sh";

	std::string group = expand_specifiers(unit.file.Value("Service", "Group"),
		unit.specifiers);
	if (!group.empty() && !lookup_group(group, user.gid)) {
		if (error != NULL)
			*error = "unknown group \"" + group + "\"";
		return false;
	}

	if (user.known) {
		int count = 64;
		std::vector<gid_t> groups(count);
		if (getgrouplist(user.name.c_str(), user.gid, &groups[0], &count) < 0) {
			groups.resize(count);
			getgrouplist(user.name.c_str(), user.gid, &groups[0], &count);
		}
		groups.resize(count);
		user.groups = groups;
	}
	std::vector<std::string> supplementary = unit.file.Words("Service",
		"SupplementaryGroups");
	for (size_t i = 0; i < supplementary.size(); i++) {
		gid_t gid;
		if (!lookup_group(supplementary[i], gid)) {
			if (error != NULL)
				*error = "unknown group \"" + supplementary[i] + "\"";
			return false;
		}
		user.groups.push_back(gid);
	}
	return true;
}


static std::string
unquote(const std::string& value)
{
	std::vector<std::string> words = split_words(value);
	if (words.size() == 1)
		return words[0];
	return value;
}


void
parse_environment_assignments(const std::string& text,
	std::map<std::string, std::string>& environment)
{
	std::vector<std::string> words = split_words(text);
	for (size_t i = 0; i < words.size(); i++) {
		size_t equals = words[i].find('=');
		if (equals == std::string::npos || equals == 0)
			continue;
		environment[words[i].substr(0, equals)] = words[i].substr(equals + 1);
	}
}


void
parse_environment_file(const std::string& text,
	std::map<std::string, std::string>& environment)
{
	std::istringstream stream(text);
	std::string line;
	std::string pending;
	while (std::getline(stream, line)) {
		if (!line.empty() && line[line.size() - 1] == '\\') {
			pending += line.substr(0, line.size() - 1);
			continue;
		}
		line = trim(pending + line);
		pending.clear();
		if (line.empty() || line[0] == '#' || line[0] == ';')
			continue;
		if (line.compare(0, 7, "export ") == 0)
			line = trim(line.substr(7));
		size_t equals = line.find('=');
		if (equals == std::string::npos || equals == 0)
			continue;
		environment[trim(line.substr(0, equals))]
			= unquote(trim(line.substr(equals + 1)));
	}
}


static std::string
read_text(const std::string& path, bool& found)
{
	std::ifstream stream(path.c_str());
	found = (bool)stream;
	std::stringstream buffer;
	if (stream)
		buffer << stream.rdbuf();
	return buffer.str();
}


std::map<std::string, std::string>
unit_environment(const Unit& unit, const UserInfo& user,
	const std::map<std::string, std::string>& extra, const std::string& root)
{
	std::map<std::string, std::string> environment;
	environment["PATH"] = kDefaultPath;

	// The system locale, as systemd's manager has it.
	bool found;
	std::string locale = read_text(root + "/etc/default/locale", found);
	if (!found)
		locale = read_text(root + "/etc/locale.conf", found);
	if (found) {
		std::map<std::string, std::string> localeVariables;
		parse_environment_file(locale, localeVariables);
		for (std::map<std::string, std::string>::const_iterator iterator
				= localeVariables.begin(); iterator != localeVariables.end();
				iterator++) {
			if (iterator->first.compare(0, 2, "LC") == 0
				|| iterator->first == "LANG" || iterator->first == "LANGUAGE")
				environment[iterator->first] = iterator->second;
		}
	}

	if (user.known) {
		environment["USER"] = user.name;
		environment["LOGNAME"] = user.name;
		environment["HOME"] = user.home;
		environment["SHELL"] = user.shell;
	}

	std::vector<std::string> values = unit.file.Values("Service",
		"Environment");
	for (size_t i = 0; i < values.size(); i++) {
		parse_environment_assignments(
			expand_specifiers(values[i], unit.specifiers), environment);
	}

	values = unit.file.Values("Service", "EnvironmentFile");
	for (size_t i = 0; i < values.size(); i++) {
		std::string path = expand_specifiers(trim(values[i]), unit.specifiers);
		if (!path.empty() && path[0] == '-')
			path = path.substr(1);
		std::string text = read_text(root + path, found);
		if (found)
			parse_environment_file(text, environment);
	}

	std::vector<std::string> pass = unit.file.Words("Service",
		"PassEnvironment");
	for (size_t i = 0; i < pass.size(); i++) {
		const char* value = getenv(pass[i].c_str());
		if (value != NULL)
			environment[pass[i]] = value;
	}

	for (std::map<std::string, std::string>::const_iterator iterator
			= extra.begin(); iterator != extra.end(); iterator++) {
		environment[iterator->first] = iterator->second;
	}

	std::vector<std::string> unset = unit.file.Words("Service",
		"UnsetEnvironment");
	for (size_t i = 0; i < unset.size(); i++) {
		size_t equals = unset[i].find('=');
		if (equals == std::string::npos)
			environment.erase(unset[i]);
		else {
			std::map<std::string, std::string>::iterator found
				= environment.find(unset[i].substr(0, equals));
			if (found != environment.end()
				&& found->second == unset[i].substr(equals + 1))
				environment.erase(found);
		}
	}
	return environment;
}


std::string
find_program(const std::string& name)
{
	if (name.find('/') != std::string::npos)
		return name;
	std::istringstream path(kDefaultPath);
	std::string directory;
	while (std::getline(path, directory, ':')) {
		std::string candidate = directory + "/" + name;
		if (access(candidate.c_str(), X_OK) == 0)
			return candidate;
	}
	return name;
}


// #pragma mark - preparing a command


static bool
parse_stdio(const std::string& value, StdioSpec& spec, const Unit& unit,
	const std::string& logPath, bool isInput)
{
	std::string text = expand_specifiers(value, unit.specifiers);
	if (text.empty())
		return false;
	if (text == "null")
		spec.kind = StdioSpec::NONE;
	else if (text == "inherit")
		spec.kind = isInput ? StdioSpec::NONE : StdioSpec::INHERIT;
	else if (text == "tty" || text == "tty-force" || text == "tty-fail")
		spec.kind = StdioSpec::TTY;
	else if (text == "kmsg" || text == "journal+console"
		|| text == "kmsg+console")
		spec.kind = isInput ? StdioSpec::NONE : StdioSpec::KMSG;
	else if (text == "journal" || text == "syslog"
		|| text == "syslog+console") {
		spec.kind = isInput ? StdioSpec::NONE : StdioSpec::FILE_APPEND;
		spec.path = logPath;
	} else if (text.compare(0, 5, "file:") == 0) {
		spec.kind = isInput ? StdioSpec::NONE : StdioSpec::FILE_WRITE;
		spec.path = text.substr(5);
	} else if (text.compare(0, 7, "append:") == 0) {
		spec.kind = StdioSpec::FILE_APPEND;
		spec.path = text.substr(7);
	} else if (text.compare(0, 9, "truncate:") == 0) {
		spec.kind = StdioSpec::FILE_TRUNCATE;
		spec.path = text.substr(9);
	} else
		return false;
	return true;
}


static const struct {
	const char*	key;
	int			resource;
} kLimits[] = {
	{ "LimitCPU", RLIMIT_CPU },
	{ "LimitFSIZE", RLIMIT_FSIZE },
	{ "LimitDATA", RLIMIT_DATA },
	{ "LimitSTACK", RLIMIT_STACK },
	{ "LimitCORE", RLIMIT_CORE },
	{ "LimitRSS", RLIMIT_RSS },
	{ "LimitNOFILE", RLIMIT_NOFILE },
	{ "LimitAS", RLIMIT_AS },
	{ "LimitNPROC", RLIMIT_NPROC },
	{ "LimitMEMLOCK", RLIMIT_MEMLOCK },
	{ "LimitLOCKS", RLIMIT_LOCKS },
	{ "LimitSIGPENDING", RLIMIT_SIGPENDING },
	{ "LimitMSGQUEUE", RLIMIT_MSGQUEUE },
	{ "LimitNICE", RLIMIT_NICE },
	{ "LimitRTPRIO", RLIMIT_RTPRIO },
	{ "LimitRTTIME", RLIMIT_RTTIME },
	{ NULL, 0 }
};


static bool
parse_limit_value(const std::string& text, rlim_t& value)
{
	if (text == "infinity") {
		value = RLIM_INFINITY;
		return true;
	}
	char* end;
	unsigned long long number = strtoull(text.c_str(), &end, 10);
	if (end == text.c_str())
		return false;
	switch (*end) {
		case 'K': number *= 1024ULL; break;
		case 'M': number *= 1024ULL * 1024; break;
		case 'G': number *= 1024ULL * 1024 * 1024; break;
		case 'T': number *= 1024ULL * 1024 * 1024 * 1024; break;
		default: break;
	}
	value = (rlim_t)number;
	return true;
}


static void
add_limits(const Unit& unit, ExecRequest& request)
{
	for (int i = 0; kLimits[i].key != NULL; i++) {
		std::string value = unit.file.Value("Service", kLimits[i].key);
		if (value.empty())
			continue;
		struct rlimit limit;
		size_t colon = value.find(':');
		rlim_t soft, hard;
		if (colon == std::string::npos) {
			if (!parse_limit_value(value, soft))
				continue;
			hard = soft;
		} else if (!parse_limit_value(value.substr(0, colon), soft)
			|| !parse_limit_value(value.substr(colon + 1), hard))
			continue;
		limit.rlim_cur = soft;
		limit.rlim_max = hard;
		request.limits.push_back(std::make_pair(kLimits[i].resource, limit));
	}
}


bool
prepare_exec(const Unit& unit, const ExecCommand& command,
	const UserInfo& user, const std::map<std::string, std::string>& environment,
	const std::string& logPath, const std::string& cgroupProcs,
	ExecRequest& request, std::string* error)
{
	request = ExecRequest();
	const UnitFile& file = unit.file;

	std::vector<std::string> arguments;
	for (size_t i = 0; i < command.arguments.size(); i++) {
		arguments.push_back(expand_specifiers(command.arguments[i],
			unit.specifiers));
	}
	if (!command.noExpansion)
		arguments = expand_variables(arguments, environment);
	if (arguments.empty()) {
		if (error != NULL)
			*error = "empty command line";
		return false;
	}
	request.path = find_program(arguments[0]);
	if (!command.argv0.empty())
		arguments[0] = expand_specifiers(command.argv0, unit.specifiers);
	request.arguments = arguments;

	for (std::map<std::string, std::string>::const_iterator iterator
			= environment.begin(); iterator != environment.end(); iterator++) {
		request.environment.push_back(iterator->first + "="
			+ iterator->second);
	}

	request.dropPrivileges = user.known && !command.privileged;
	request.uid = user.uid;
	request.gid = user.gid;
	request.groups = user.groups;

	std::string directory = expand_specifiers(
		file.Value("Service", "WorkingDirectory"), unit.specifiers);
	if (!directory.empty() && directory[0] == '-') {
		request.workingDirectoryOptional = true;
		directory = directory.substr(1);
	}
	if (directory == "~")
		directory = user.known ? user.home : "/root";
	request.workingDirectory = directory.empty() ? "/" : directory;

	std::string umaskText = file.Value("Service", "UMask");
	if (!umaskText.empty())
		request.umask = (mode_t)strtol(umaskText.c_str(), NULL, 8);

	std::string nice = file.Value("Service", "Nice");
	if (!nice.empty()) {
		request.setNice = true;
		request.nice = atoi(nice.c_str());
	}
	request.oomScoreAdjust = file.Value("Service", "OOMScoreAdjust");

	std::string ioClass = file.Value("Service", "IOSchedulingClass");
	if (!ioClass.empty()) {
		int classValue = ioClass == "realtime" || ioClass == "1" ? 1
			: ioClass == "idle" || ioClass == "3" ? 3 : 2;
		int priority = atoi(file.Value("Service", "IOSchedulingPriority",
			"4").c_str());
		request.ioPriority = (classValue << 13) | (priority & 7);
	}
	std::string policy = file.Value("Service", "CPUSchedulingPolicy");
	if (!policy.empty()) {
		request.schedulingPolicy = policy == "fifo" ? SCHED_FIFO
			: policy == "rr" ? SCHED_RR : policy == "batch" ? SCHED_BATCH
			: policy == "idle" ? SCHED_IDLE : SCHED_OTHER;
		request.schedulingPriority = atoi(file.Value("Service",
			"CPUSchedulingPriority", "0").c_str());
	}
	add_limits(unit, request);
	request.noNewPrivileges = file.Bool("Service", "NoNewPrivileges", false);

	// Standard input/output: null in, the unit's log out, errors with out.
	request.output.kind = StdioSpec::FILE_APPEND;
	request.output.path = logPath;
	request.error.kind = StdioSpec::INHERIT;
	parse_stdio(file.Value("Service", "StandardInput"), request.input, unit,
		logPath, true);
	parse_stdio(file.Value("Service", "StandardOutput"), request.output, unit,
		logPath, false);
	parse_stdio(file.Value("Service", "StandardError"), request.error, unit,
		logPath, false);
	request.ttyForce = file.Value("Service", "StandardInput") == "tty-force";
	request.ttyPath = expand_specifiers(file.Value("Service", "TTYPath",
		"/dev/console"), unit.specifiers);
	request.ttyVHangup = file.Bool("Service", "TTYVHangup", false);

	request.cgroupProcs = cgroupProcs;
	return true;
}


// #pragma mark - directories


static const struct {
	const char*	key;
	const char*	base;
	const char*	variable;
	bool		owned;
} kDirectories[] = {
	{ "RuntimeDirectory", "/run", "RUNTIME_DIRECTORY", true },
	{ "StateDirectory", "/var/lib", "STATE_DIRECTORY", true },
	{ "CacheDirectory", "/var/cache", "CACHE_DIRECTORY", true },
	{ "LogsDirectory", "/var/log", "LOGS_DIRECTORY", true },
	{ "ConfigurationDirectory", "/etc", "CONFIGURATION_DIRECTORY", false },
	{ NULL, NULL, NULL, false }
};


static bool
make_directories(const std::string& path, mode_t mode)
{
	for (size_t slash = path.find('/', 1); ; slash = path.find('/', slash + 1)) {
		std::string part = slash == std::string::npos ? path
			: path.substr(0, slash);
		if (mkdir(part.c_str(), slash == std::string::npos ? mode : 0755) != 0
			&& errno != EEXIST)
			return false;
		if (slash == std::string::npos)
			return true;
	}
}


bool
create_unit_directories(const Unit& unit, const UserInfo& user,
	std::map<std::string, std::string>& environment, std::string* error,
	const std::string& root)
{
	for (int i = 0; kDirectories[i].key != NULL; i++) {
		std::vector<std::string> names = unit.file.Words("Service",
			kDirectories[i].key);
		if (names.empty())
			continue;
		std::string modeText = unit.file.Value("Service",
			std::string(kDirectories[i].key) + "Mode", "0755");
		mode_t mode = (mode_t)strtol(modeText.c_str(), NULL, 8);

		std::string paths;
		for (size_t n = 0; n < names.size(); n++) {
			std::string name = expand_specifiers(names[n], unit.specifiers);
			size_t colon = name.find(':');
				// "name:symlink" is systemd 256; the link is not made
			if (colon != std::string::npos)
				name = name.substr(0, colon);
			std::string path = std::string(kDirectories[i].base) + "/" + name;
			if (!make_directories(root + path, mode)) {
				if (error != NULL)
					*error = path + ": " + strerror(errno);
				return false;
			}
			chmod((root + path).c_str(), mode);
			if (kDirectories[i].owned && user.known) {
				if (chown((root + path).c_str(), user.uid, user.gid) != 0) {
					if (error != NULL)
						*error = path + ": " + strerror(errno);
					return false;
				}
			}
			if (!paths.empty())
				paths += ":";
			paths += path;
		}
		environment[kDirectories[i].variable] = paths;
	}
	return true;
}


void
remove_runtime_directories(const Unit& unit, const std::string& root)
{
	std::string preserve = unit.file.Value("Service",
		"RuntimeDirectoryPreserve", "no");
	bool keep;
	if (preserve == "restart" || (parse_bool(preserve, keep) && keep))
		return;
	std::vector<std::string> names = unit.file.Words("Service",
		"RuntimeDirectory");
	for (size_t i = 0; i < names.size(); i++) {
		std::string name = expand_specifiers(names[i], unit.specifiers);
		if (name.empty() || name.find("..") != std::string::npos)
			continue;
		std::string command = "rm -rf -- '" + root + "/run/" + name + "'";
		if (system(command.c_str()) != 0) {
			// left behind; the next start reuses it
		}
	}
}


// #pragma mark - running


void
pass_descriptors(ExecRequest& request, const std::vector<int>& fds,
	const std::vector<std::string>& names)
{
	std::vector<std::string>& environment = request.environment;
	for (size_t i = 0; i < environment.size();) {
		const std::string& entry = environment[i];
		if (entry.compare(0, 11, "LISTEN_FDS=") == 0
			|| entry.compare(0, 15, "LISTEN_FDNAMES=") == 0
			|| entry.compare(0, 11, "LISTEN_PID=") == 0)
			environment.erase(environment.begin() + i);
		else
			i++;
	}
	request.passDescriptors = fds;
	request.setListenPid = !fds.empty();
	if (fds.empty())
		return;

	char count[32];
	snprintf(count, sizeof(count), "LISTEN_FDS=%zu", fds.size());
	environment.push_back(count);
	std::string joined = "LISTEN_FDNAMES=";
	for (size_t i = 0; i < fds.size(); i++) {
		if (i > 0)
			joined += ":";
		if (i < names.size())
			joined += names[i];
	}
	environment.push_back(joined);
}


static int
open_stdio(const StdioSpec& spec, int flags)
{
	switch (spec.kind) {
		case StdioSpec::NONE:
			return open("/dev/null", flags);
		case StdioSpec::KMSG:
			return open("/dev/kmsg", O_WRONLY | O_NOCTTY);
		case StdioSpec::FILE_WRITE:
			return open(spec.path.c_str(), O_WRONLY | O_CREAT | O_NOCTTY, 0644);
		case StdioSpec::FILE_APPEND:
			return open(spec.path.c_str(),
				O_WRONLY | O_CREAT | O_APPEND | O_NOCTTY, 0644);
		case StdioSpec::FILE_TRUNCATE:
			return open(spec.path.c_str(),
				O_WRONLY | O_CREAT | O_TRUNC | O_NOCTTY, 0644);
		default:
			return -1;
	}
}


/*!	The child, after clone(): system calls only, no allocation (other
	threads may have held the allocator's locks). Reports a failure as an
	errno on \a statusFd and exits 203, systemd's EXIT_EXEC.
*/
static void __attribute__((noreturn))
child_exec(const ExecRequest& request, char* const* argv, char* const* envp,
	int statusFd, int* moved, char* listenPid)
{
	sigset_t all;
	sigfillset(&all);
	sigprocmask(SIG_UNBLOCK, &all, NULL);
	struct sigaction action;
	memset(&action, 0, sizeof(action));
	action.sa_handler = SIG_DFL;
	for (int sig = 1; sig < NSIG; sig++)
		sigaction(sig, &action, NULL);

	int failure = 0;

	if (!request.cgroupProcs.empty()) {
		int fd = open(request.cgroupProcs.c_str(), O_WRONLY | O_CLOEXEC);
		if (fd >= 0) {
			// "0" moves the writer
			if (write(fd, "0", 1) != 1) {
				// stays in the launch_daemon's cgroup
			}
			close(fd);
		}
	}

	setsid();

	bool needTty = request.input.kind == StdioSpec::TTY
		|| request.output.kind == StdioSpec::TTY
		|| request.error.kind == StdioSpec::TTY;
	int tty = -1;

	// Socket activation: the descriptors to pass and the status pipe go
	// above 2 + count first, so placing them at 3, 4, ... (below) cannot
	// overwrite one that is still to be placed, and the standard
	// descriptors cannot overwrite them.
	size_t passCount = request.passDescriptors.size();
	if (passCount > 0) {
		int base = 3 + (int)passCount;
		int status = fcntl(statusFd, F_DUPFD_CLOEXEC, base);
		if (status < 0) {
			failure = errno;
			goto fail;
		}
		statusFd = status;
		for (size_t i = 0; i < passCount; i++) {
			moved[i] = fcntl(request.passDescriptors[i], F_DUPFD_CLOEXEC,
				base);
			if (moved[i] < 0) {
				failure = errno;
				goto fail;
			}
		}
	}
	if (listenPid != NULL) {
		// "LISTEN_PID=" is followed by room for the digits
		char digits[16];
		int length = 0;
		unsigned long pid = (unsigned long)syscall(SYS_getpid);
		do {
			digits[length++] = (char)('0' + pid % 10);
			pid /= 10;
		} while (pid != 0 && length < (int)sizeof(digits));
		char* end = listenPid + 11;
		while (length > 0)
			*end++ = digits[--length];
		*end = '\0';
	}

	if (needTty) {
		if (request.ttyVHangup) {
			// vhangup() hangs up our own new session too: SIGHUP is
			// ignored meanwhile, as systemd does.
			struct sigaction ignore;
			memset(&ignore, 0, sizeof(ignore));
			ignore.sa_handler = SIG_IGN;
			sigaction(SIGHUP, &ignore, NULL);
			int fd = open(request.ttyPath.c_str(), O_RDWR | O_NOCTTY | O_CLOEXEC);
			if (fd >= 0) {
				ioctl(fd, TIOCSCTTY, 1);
				vhangup();
				close(fd);
			}
			ignore.sa_handler = SIG_DFL;
			sigaction(SIGHUP, &ignore, NULL);
		}
		tty = open(request.ttyPath.c_str(), O_RDWR);
			// the session's first tty opened without O_NOCTTY controls it
		if (tty < 0) {
			failure = errno;
			goto fail;
		}
		ioctl(tty, TIOCSCTTY, request.ttyForce ? 1 : 0);
	}

	{
		int in = request.input.kind == StdioSpec::TTY ? dup(tty)
			: open_stdio(request.input, O_RDONLY);
		int out = request.output.kind == StdioSpec::TTY ? dup(tty)
			: request.output.kind == StdioSpec::INHERIT ? dup(in)
			: open_stdio(request.output, O_WRONLY);
		if (in < 0 || out < 0) {
			failure = errno;
			goto fail;
		}
		int err = request.error.kind == StdioSpec::TTY ? dup(tty)
			: request.error.kind == StdioSpec::INHERIT ? dup(out)
			: open_stdio(request.error, O_WRONLY);
		if (err < 0) {
			failure = errno;
			goto fail;
		}
		// Above 2 first, so the dup2()s below cannot overwrite each other.
		int moved[3] = { fcntl(in, F_DUPFD_CLOEXEC, 3),
			fcntl(out, F_DUPFD_CLOEXEC, 3), fcntl(err, F_DUPFD_CLOEXEC, 3) };
		close(in);
		close(out);
		close(err);
		for (int i = 0; i < 3; i++) {
			if (moved[i] < 0 || dup2(moved[i], i) < 0) {
				failure = errno;
				goto fail;
			}
			close(moved[i]);
		}
		if (tty >= 0)
			close(tty);
	}

	// Nothing of the launch_daemon's own leaks into the service. Marked
	// close-on-exec rather than closed: statusFd must last until execve().
	syscall(SYS_close_range, 3, ~0U, 4 /* CLOSE_RANGE_CLOEXEC */);

	// dup2(2) clears FD_CLOEXEC of the new descriptor.
	for (size_t i = 0; i < passCount; i++) {
		if (dup2(moved[i], 3 + (int)i) < 0) {
			failure = errno;
			goto fail;
		}
	}

	for (size_t i = 0; i < request.limits.size(); i++)
		setrlimit(request.limits[i].first, &request.limits[i].second);
	if (request.setNice)
		setpriority(PRIO_PROCESS, 0, request.nice);
	if (!request.oomScoreAdjust.empty()) {
		int fd = open("/proc/self/oom_score_adj", O_WRONLY | O_CLOEXEC);
		if (fd >= 0) {
			if (write(fd, request.oomScoreAdjust.c_str(),
					request.oomScoreAdjust.size()) < 0) {
				// the kernel refused the value
			}
			close(fd);
		}
	}
	if (request.ioPriority >= 0)
		syscall(SYS_ioprio_set, 1 /* IOPRIO_WHO_PROCESS */, 0,
			request.ioPriority);
	if (request.schedulingPolicy >= 0) {
		struct sched_param parameter;
		parameter.sched_priority = request.schedulingPriority;
		sched_setscheduler(0, request.schedulingPolicy, &parameter);
	}
	umask(request.umask);

	if (request.dropPrivileges) {
		if (setgroups(request.groups.size(),
				request.groups.empty() ? NULL : &request.groups[0]) != 0
			|| setgid(request.gid) != 0 || setuid(request.uid) != 0) {
			failure = errno;
			goto fail;
		}
	}
	if (chdir(request.workingDirectory.c_str()) != 0
		&& !request.workingDirectoryOptional) {
		failure = errno;
		goto fail;
	}
	if (request.noNewPrivileges)
		prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);

	execve(request.path.c_str(), argv, envp);
	failure = errno;

fail:
	if (write(statusFd, &failure, sizeof(failure)) < 0) {
		// the parent sees the exit code
	}
	_exit(203);
}


pid_t
spawn_process(const ExecRequest& request, int* _pidfd, std::string* error)
{
	if (_pidfd != NULL)
		*_pidfd = -1;

	std::vector<char*> argv;
	for (size_t i = 0; i < request.arguments.size(); i++)
		argv.push_back(const_cast<char*>(request.arguments[i].c_str()));
	argv.push_back(NULL);
	std::vector<char*> envp;
	for (size_t i = 0; i < request.environment.size(); i++)
		envp.push_back(const_cast<char*>(request.environment[i].c_str()));
	// LISTEN_PID: the child writes its PID into this, its own copy
	char listenPid[32] = "LISTEN_PID=";
	if (request.setListenPid)
		envp.push_back(listenPid);
	envp.push_back(NULL);
	// room for the passed descriptors' temporary numbers, allocated here:
	// the child must not allocate
	std::vector<int> moved(request.passDescriptors.size() + 1, -1);

	int status[2];
	if (pipe2(status, O_CLOEXEC) != 0) {
		if (error != NULL)
			*error = std::string("pipe: ") + strerror(errno);
		return -1;
	}

	// A raw clone(): fork() would run the pthread_atfork() handlers, and
	// libroot's reinitialise a whole team in the child.
	pid_t pid = (pid_t)syscall(SYS_clone, SIGCHLD, 0, NULL, NULL, 0);
	if (pid == 0) {
		close(status[0]);
		child_exec(request, &argv[0], &envp[0], status[1], &moved[0],
			request.setListenPid ? listenPid : NULL);
	}
	close(status[1]);
	if (pid < 0) {
		close(status[0]);
		if (error != NULL)
			*error = std::string("clone: ") + strerror(errno);
		return -1;
	}

	int pidfd = (int)syscall(SYS_pidfd_open, pid, 0);

	int failure = 0;
	ssize_t bytes;
	do {
		bytes = read(status[0], &failure, sizeof(failure));
	} while (bytes < 0 && errno == EINTR);
	close(status[0]);
	if (bytes == (ssize_t)sizeof(failure)) {
		// exec failed: collect the child, it exits 203
		int exitCode, exitSignal;
		wait_child(pidfd, pid, kInfinity, exitCode, exitSignal);
		if (pidfd >= 0)
			close(pidfd);
		if (error != NULL)
			*error = request.path + ": " + strerror(failure);
		return -1;
	}

	if (_pidfd != NULL)
		*_pidfd = pidfd;
	else if (pidfd >= 0)
		close(pidfd);
	return pid;
}


bool
wait_child(int pidfd, pid_t pid, int64_t timeout, int& exitCode,
	int& exitSignal)
{
	exitCode = -1;
	exitSignal = 0;
	if (pidfd >= 0 && timeout != kInfinity) {
		struct pollfd pfd = { pidfd, POLLIN, 0 };
		int64_t deadline = monotonic_microseconds() + timeout;
		while (true) {
			int64_t left = deadline - monotonic_microseconds();
			if (left <= 0)
				return false;
			int result = poll(&pfd, 1, (int)((left + 999) / 1000));
			if (result > 0)
				break;
			if (result < 0 && errno != EINTR)
				break;
		}
	} else if (pidfd < 0 && timeout != kInfinity) {
		int64_t deadline = monotonic_microseconds() + timeout;
		while (true) {
			int status;
			pid_t result = waitpid(pid, &status, WNOHANG);
			if (result == pid) {
				if (WIFEXITED(status))
					exitCode = WEXITSTATUS(status);
				else if (WIFSIGNALED(status))
					exitSignal = WTERMSIG(status);
				return true;
			}
			if (result < 0 || monotonic_microseconds() > deadline)
				return result < 0;
			usleep(10000);
		}
	}

	siginfo_t info;
	memset(&info, 0, sizeof(info));
	int result;
	do {
		result = pidfd >= 0
			? waitid((idtype_t)P_PIDFD, (id_t)pidfd, &info, WEXITED)
			: waitid(P_PID, (id_t)pid, &info, WEXITED);
	} while (result < 0 && errno == EINTR);
	if (result != 0)
		return true;
			// not our child, or already collected: gone, status unknown
	if (info.si_code == CLD_EXITED)
		exitCode = info.si_status;
	else
		exitSignal = info.si_status;
	return true;
}


// #pragma mark - command lists


bool
run_exec_lines(const Unit& unit, const char* key,
	const std::vector<std::string>& lines, const UserInfo& user,
	const std::map<std::string, std::string>& environment,
	const std::string& logPath, const std::string& cgroupProcs,
	int64_t timeout, int64_t deadline, std::string* failure)
{
	std::string error;
	for (size_t i = 0; i < lines.size(); i++) {
		ExecCommand command;
		if (!parse_exec_line(lines[i], command, &error)) {
			if (failure != NULL)
				*failure = std::string(key) + ": " + error;
			return false;
		}
		ExecRequest request;
		if (!prepare_exec(unit, command, user, environment, logPath,
				cgroupProcs, request, &error)) {
			if (failure != NULL)
				*failure = std::string(key) + ": " + error;
			return false;
		}
		int pidfd;
		pid_t pid = spawn_process(request, &pidfd, &error);
		if (pid < 0) {
			if (command.ignoreFailure)
				continue;
			if (failure != NULL)
				*failure = std::string(key) + ": " + error;
			return false;
		}

		int64_t wait = timeout;
		if (deadline != kInfinity) {
			int64_t left = deadline - monotonic_microseconds();
			if (left < 0)
				left = 0;
			if (wait == kInfinity || left < wait)
				wait = left;
		}
		int exitCode, exitSignal;
		if (!wait_child(pidfd, pid, wait, exitCode, exitSignal)) {
			kill(pid, SIGKILL);
			wait_child(pidfd, pid, kInfinity, exitCode, exitSignal);
			if (pidfd >= 0)
				close(pidfd);
			if (command.ignoreFailure)
				continue;
			if (failure != NULL)
				*failure = std::string(key) + " timed out";
			return false;
		}
		if (pidfd >= 0)
			close(pidfd);
		bool success = exitSignal == 0 && exitCode == 0;
		if (!success && !command.ignoreFailure) {
			char reason[128];
			if (exitSignal != 0) {
				snprintf(reason, sizeof(reason), "%s killed by signal %d",
					key, exitSignal);
			} else {
				snprintf(reason, sizeof(reason), "%s exited %d", key,
					exitCode);
			}
			if (failure != NULL)
				*failure = reason;
			return false;
		}
	}
	return true;
}


int
parse_signal(const std::string& text)
{
	static const struct { const char* name; int number; } kSignals[] = {
		{ "HUP", SIGHUP }, { "INT", SIGINT }, { "QUIT", SIGQUIT },
		{ "ILL", SIGILL }, { "TRAP", SIGTRAP }, { "ABRT", SIGABRT },
		{ "IOT", SIGIOT }, { "BUS", SIGBUS }, { "FPE", SIGFPE },
		{ "KILL", SIGKILL }, { "USR1", SIGUSR1 }, { "SEGV", SIGSEGV },
		{ "USR2", SIGUSR2 }, { "PIPE", SIGPIPE }, { "ALRM", SIGALRM },
		{ "TERM", SIGTERM },
#ifdef SIGSTKFLT
		{ "STKFLT", SIGSTKFLT },
#endif
		{ "CHLD", SIGCHLD }, { "CONT", SIGCONT }, { "STOP", SIGSTOP },
		{ "TSTP", SIGTSTP }, { "TTIN", SIGTTIN }, { "TTOU", SIGTTOU },
		{ "URG", SIGURG }, { "XCPU", SIGXCPU }, { "XFSZ", SIGXFSZ },
		{ "VTALRM", SIGVTALRM }, { "PROF", SIGPROF }, { "WINCH", SIGWINCH },
		{ "IO", SIGIO }, { "POLL", SIGPOLL },
#ifdef SIGPWR
		{ "PWR", SIGPWR },
#endif
		{ "SYS", SIGSYS }, { NULL, 0 }
	};

	std::string name = trim(text);
	if (name.empty())
		return -1;
	if (isdigit((unsigned char)name[0])) {
		if (name.size() > 3)
			return -1;
		for (size_t i = 0; i < name.size(); i++) {
			if (!isdigit((unsigned char)name[i]))
				return -1;
		}
		int number = atoi(name.c_str());
		return number >= 1 && number <= SIGRTMAX ? number : -1;
	}
	if (name.compare(0, 3, "SIG") == 0)
		name.erase(0, 3);
	for (int i = 0; kSignals[i].name != NULL; i++) {
		if (name == kSignals[i].name)
			return kSignals[i].number;
	}
	// RTMIN, RTMIN+n, RTMAX, RTMAX-n
	int base;
	int sign;
	if (name.compare(0, 5, "RTMIN") == 0) {
		base = SIGRTMIN;
		sign = 1;
	} else if (name.compare(0, 5, "RTMAX") == 0) {
		base = SIGRTMAX;
		sign = -1;
	} else
		return -1;
	if (name.size() == 5)
		return base;
	if (name[5] != (sign > 0 ? '+' : '-') || name.size() == 6
		|| name.size() > 8)
		return -1;
	for (size_t i = 6; i < name.size(); i++) {
		if (!isdigit((unsigned char)name[i]))
			return -1;
	}
	int number = base + sign * atoi(name.c_str() + 6);
	return number >= SIGRTMIN && number <= SIGRTMAX ? number : -1;
}


std::vector<std::string>
unapplied_keys(const Unit& unit)
{
	// sandboxing and resource control (LAUNCH-DAEMON-UNITS.md, "Execution
	// environment"): parsed, not applied outside a sandbox
	static const char* const kPrefixes[] = { "Protect", "Private",
		"Restrict", "SystemCall", "IPAddress", NULL };
	static const char* const kKeys[] = { "CapabilityBoundingSet",
		"AmbientCapabilities", "DeviceAllow", "DevicePolicy",
		"ReadWritePaths", "ReadOnlyPaths", "InaccessiblePaths", "ExecPaths",
		"NoExecPaths", "BindPaths", "BindReadOnlyPaths",
		"TemporaryFileSystem", "LockPersonality", "MemoryDenyWriteExecute",
		"KeyringMode", "RemoveIPC", "MemoryMax", "MemoryHigh", "CPUQuota",
		"CPUWeight", "IOWeight", "TasksMax", NULL };

	std::vector<std::string> keys;
	if (!unit.IsService())
		return keys;
	std::vector<std::string> present = unit.file.Keys("Service");
	for (size_t i = 0; i < present.size(); i++) {
		const std::string& key = present[i];
		std::vector<std::string> values = unit.file.Values("Service", key);
		if (values.empty())
			continue;
				// reset by an empty assignment
		bool enabled;
		if (parse_bool(values.back(), enabled) && !enabled)
			continue;
				// "PrivateTmp=no" asks for nothing
		bool listed = false;
		for (int p = 0; kPrefixes[p] != NULL && !listed; p++)
			listed = key.compare(0, strlen(kPrefixes[p]), kPrefixes[p]) == 0;
		for (int k = 0; kKeys[k] != NULL && !listed; k++)
			listed = key == kKeys[k];
		if (listed)
			keys.push_back(key + "=");
	}
	return keys;
}


}	// namespace units
