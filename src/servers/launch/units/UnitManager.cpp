/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "UnitManager.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <fstream>
#include <sstream>

#include <systemd/sd-bus.h>

#include "ServiceExec.h"


using BSupportKit::BJob;
using BSupportKit::BPrivate::JobQueue;


namespace units {


static const char* const kRunDirectory = "/run/launch_daemon";
static const char* const kStatusPath = "/run/launch_daemon/units";
static const char* const kNotifyPath = "/run/launch_daemon/notify";
static const char* const kLogDirectory = "/var/log/units";
static const char* const kCgroupBase = "/sys/fs/cgroup/launch_daemon";
static const char* const kConfiguration = "/system/data/launch_units.conf";

static const int64_t kDefaultTimeout = 90000000LL;
static const int64_t kShutdownStopCap = 20000000LL;


const char*
unit_state_name(UnitState state)
{
	switch (state) {
		case UNIT_INACTIVE: return "inactive";
		case UNIT_STARTING: return "starting";
		case UNIT_ACTIVE: return "active";
		case UNIT_EXITED: return "exited";
		case UNIT_SKIPPED: return "skipped";
		case UNIT_FAILED: return "failed";
		case UNIT_PROVIDED: return "provided";
		case UNIT_STOPPING: return "stopping";
		case UNIT_STOPPED: return "stopped";
	}
	return "?";
}


UnitRuntime::UnitRuntime()
	:
	unit(NULL),
	state(UNIT_INACTIVE),
	mainPid(-1),
	mainPidfd(-1),
	mainIsChild(false),
	mainExited(true),
	exitCode(-1),
	exitSignal(0),
	ready(false),
	stopRequested(false),
	startedAt(0)
{
}


/*!	One unit's start, run by a worker of the launch_daemon's queue. It
	always succeeds for the queue: After= only orders, so a failure must not
	abort the jobs that wait for it (the queue would); the unit keeps its
	own result for Requires=.
*/
class UnitStartJob : public BJob {
public:
	UnitStartJob(UnitManager* manager, UnitRuntime* runtime)
		:
		BJob(runtime->unit->name.c_str()),
		fManager(manager),
		fRuntime(runtime)
	{
	}

protected:
	virtual status_t Execute()
	{
		fManager->StartUnit(fRuntime);
		return B_OK;
	}

private:
	UnitManager*	fManager;
	UnitRuntime*	fRuntime;
};


static bool
command_line_has(const std::string& commandLine, const std::string& option)
{
	std::istringstream stream(commandLine);
	std::string word;
	while (stream >> word) {
		if (word == option)
			return true;
	}
	return false;
}


static std::string
random_id()
{
	unsigned char bytes[16];
	int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
	if (fd < 0 || read(fd, bytes, sizeof(bytes)) != (ssize_t)sizeof(bytes)) {
		for (size_t i = 0; i < sizeof(bytes); i++)
			bytes[i] = (unsigned char)(rand() & 0xff);
	}
	if (fd >= 0)
		close(fd);
	char text[33];
	for (size_t i = 0; i < sizeof(bytes); i++)
		snprintf(text + i * 2, 3, "%02x", bytes[i]);
	return text;
}


static std::vector<pid_t>
cgroup_processes(const std::string& cgroup)
{
	std::vector<pid_t> pids;
	if (cgroup.empty())
		return pids;
	std::ifstream stream((cgroup + "/cgroup.procs").c_str());
	pid_t pid;
	while (stream >> pid)
		pids.push_back(pid);
	return pids;
}


// #pragma mark - UnitManager


UnitManager::UnitManager(JobQueue& queue)
	:
	fQueue(queue),
	fNotifySocket(-1),
	fWakeFd(-1),
	fQuitting(false),
	fMonitorStop(false),
	fVerbose(false),
	fBus(NULL)
{
}


UnitManager::~UnitManager()
{
	{
		std::lock_guard<std::mutex> locker(fLock);
		fQuitting = true;
		fMonitorStop = true;
	}
	_Wake();
	if (fMonitor.joinable())
		fMonitor.join();
	if (fBus != NULL)
		sd_bus_flush_close_unref((sd_bus*)fBus);
	for (size_t i = 0; i < fJobs.size(); i++)
		delete fJobs[i];
	for (std::map<std::string, UnitRuntime*>::iterator iterator
			= fRuntimes.begin(); iterator != fRuntimes.end(); iterator++) {
		delete iterator->second;
	}
	if (fNotifySocket >= 0)
		close(fNotifySocket);
	if (fWakeFd >= 0)
		close(fWakeFd);
}


void
UnitManager::_Log(const char* format, ...)
{
	char buffer[1024];
	va_list args;
	va_start(args, format);
	vsnprintf(buffer, sizeof(buffer), format, args);
	va_end(args);
	printf("launch_daemon: %s\n", buffer);
	fflush(stdout);
}


bool
UnitManager::Start(const std::string& commandLine)
{
	if (command_line_has(commandLine, "launch.units=0")) {
		_Log("unit files disabled (launch.units=0)");
		return false;
	}
	fVerbose = command_line_has(commandLine, "launch.verbose");

	fContext.Detect();
	fLoader.ReadConfiguration(kConfiguration);

	std::string target = fLoader.StartTarget(commandLine);
	std::vector<std::string> log;
	std::vector<Unit*> transaction = fLoader.Transaction(target, &log);
	fOrdering = fLoader.Ordering(transaction, &log);
	for (size_t i = 0; i < log.size(); i++) {
		if (fVerbose || log[i].find("cycle") != std::string::npos)
			_Log("%s", log[i].c_str());
	}
	if (transaction.empty()) {
		_Log("no units for %s", target.c_str());
		return false;
	}

	mkdir(kRunDirectory, 0755);
	mkdir(kLogDirectory, 0755);
	if (mkdir(kCgroupBase, 0755) != 0 && errno != EEXIST)
		_Log("no cgroup for units (%s): KillMode= acts on main processes",
			strerror(errno));

	// The notify socket (sd_notify(3)): any process may send, the sender's
	// cgroup says which unit it speaks for.
	fNotifySocket = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK,
		0);
	if (fNotifySocket >= 0) {
		struct sockaddr_un address;
		memset(&address, 0, sizeof(address));
		address.sun_family = AF_UNIX;
		snprintf(address.sun_path, sizeof(address.sun_path), "%s",
			kNotifyPath);
		unlink(kNotifyPath);
		int one = 1;
		if (bind(fNotifySocket, (struct sockaddr*)&address, sizeof(address))
				!= 0
			|| setsockopt(fNotifySocket, SOL_SOCKET, SO_PASSCRED, &one,
				sizeof(one)) != 0) {
			_Log("notify socket: %s", strerror(errno));
			close(fNotifySocket);
			fNotifySocket = -1;
		} else
			chmod(kNotifyPath, 0666);
	}
	fWakeFd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);

	std::map<std::string, UnitStartJob*> jobs;
	for (size_t i = 0; i < transaction.size(); i++) {
		UnitRuntime* runtime = new UnitRuntime;
		runtime->unit = transaction[i];
		fRuntimes[transaction[i]->name] = runtime;
		if (transaction[i]->provided) {
			runtime->state = UNIT_PROVIDED;
			continue;
		}
		UnitStartJob* job = new UnitStartJob(this, runtime);
		jobs[transaction[i]->name] = job;
		fJobs.push_back(job);
	}

	for (std::map<std::string, UnitStartJob*>::iterator iterator
			= jobs.begin(); iterator != jobs.end(); iterator++) {
		const std::set<std::string>& waits = fOrdering[iterator->first];
		for (std::set<std::string>::const_iterator wait = waits.begin();
				wait != waits.end(); wait++) {
			std::map<std::string, UnitStartJob*>::iterator other
				= jobs.find(*wait);
			if (other != jobs.end())
				iterator->second->AddDependency(other->second);
		}
	}

	fMonitor = std::thread(&UnitManager::_MonitorThread, this);

	_Log("starting %s: %zu units, %zu jobs", target.c_str(),
		transaction.size(), jobs.size());
	_WriteStatus();
	for (std::map<std::string, UnitStartJob*>::iterator iterator
			= jobs.begin(); iterator != jobs.end(); iterator++) {
		fQueue.AddJob(iterator->second);
	}
	return true;
}


void
UnitManager::_SetState(UnitRuntime* runtime, UnitState state,
	const std::string& reason)
{
	{
		std::lock_guard<std::mutex> locker(fLock);
		if (runtime->state == state && runtime->reason == reason)
			return;
		runtime->state = state;
		runtime->reason = reason;
		if (state == UNIT_STARTING) {
			runtime->startedAt = monotonic_microseconds();
			bool known = false;
			for (size_t i = 0; i < fStartOrder.size(); i++) {
				if (fStartOrder[i] == runtime) {
					known = true;
					break;
				}
			}
			if (!known)
				fStartOrder.push_back(runtime);
		}
	}
	fChanged.notify_all();

	if (fVerbose || state == UNIT_FAILED) {
		_Log("%s: %s%s%s", runtime->unit->name.c_str(),
			unit_state_name(state), reason.empty() ? "" : ": ",
			reason.c_str());
	}
	_WriteStatus();
}


void
UnitManager::_WriteStatus()
{
	std::string text;
	{
		std::lock_guard<std::mutex> locker(fLock);
		int64_t now = monotonic_microseconds();
		for (std::map<std::string, UnitRuntime*>::const_iterator iterator
				= fRuntimes.begin(); iterator != fRuntimes.end(); iterator++) {
			const UnitRuntime* runtime = iterator->second;
			char line[512];
			char pid[16] = "-";
			if (runtime->mainPid > 0 && !runtime->mainExited)
				snprintf(pid, sizeof(pid), "%d", (int)runtime->mainPid);
			char since[24] = "-";
			if (runtime->startedAt > 0) {
				snprintf(since, sizeof(since), "%.3fs ago",
					(now - runtime->startedAt) / 1000000.0);
			}
			snprintf(line, sizeof(line), "%-44s %-9s %7s %-14s %s\n",
				iterator->first.c_str(), unit_state_name(runtime->state), pid,
				since, runtime->reason.c_str());
			text += line;
		}
	}

	std::string temporary = std::string(kStatusPath) + ".tmp";
	FILE* file = fopen(temporary.c_str(), "we");
	if (file == NULL)
		return;
	fputs("# unit state main-pid started reason\n", file);
	fputs(text.c_str(), file);
	fclose(file);
	rename(temporary.c_str(), kStatusPath);
}


void
UnitManager::StartUnit(UnitRuntime* runtime)
{
	Unit* unit = runtime->unit;
	{
		std::lock_guard<std::mutex> locker(fLock);
		if (fQuitting || runtime->stopRequested)
			return;
	}

	// Requires=: a required unit that already failed fails this one.
	std::string failedRequirement;
	{
		std::lock_guard<std::mutex> locker(fLock);
		for (std::set<std::string>::const_iterator iterator
				= unit->requirements.begin();
				iterator != unit->requirements.end(); iterator++) {
			std::map<std::string, UnitRuntime*>::const_iterator found
				= fRuntimes.find(fLoader.Canonical(*iterator));
			if (found != fRuntimes.end()
				&& found->second->state == UNIT_FAILED) {
				failedRequirement = *iterator;
				break;
			}
		}
	}
	if (!failedRequirement.empty()) {
		_SetState(runtime, UNIT_FAILED,
			"dependency " + failedRequirement + " failed");
		return;
	}

	// Conflicts=: the unit stays out when what it conflicts with is part
	// of the transaction and not out itself.
	for (std::set<std::string>::const_iterator iterator
			= unit->conflicts.begin(); iterator != unit->conflicts.end();
			iterator++) {
		UnitState otherState = UNIT_INACTIVE;
		bool present = false;
		{
			std::lock_guard<std::mutex> locker(fLock);
			std::map<std::string, UnitRuntime*>::const_iterator found
				= fRuntimes.find(fLoader.Canonical(*iterator));
			if (found != fRuntimes.end() && found->second != runtime) {
				present = true;
				otherState = found->second->state;
			}
		}
		if (present && otherState != UNIT_SKIPPED && otherState != UNIT_FAILED
			&& otherState != UNIT_PROVIDED) {
			_SetState(runtime, UNIT_SKIPPED, "conflicts with " + *iterator);
			return;
		}
	}

	ConditionResult conditions = check_conditions(*unit, fContext);
	for (size_t i = 0; i < conditions.unknown.size(); i++) {
		_Log("%s: %s not understood, taken as true", unit->name.c_str(),
			conditions.unknown[i].c_str());
	}
	if (conditions.outcome == ConditionResult::SKIP) {
		_SetState(runtime, UNIT_SKIPPED, conditions.reason);
		return;
	}
	if (conditions.outcome == ConditionResult::FAIL) {
		_SetState(runtime, UNIT_FAILED, "assertion " + conditions.reason);
		_StartOnFailure(runtime);
		return;
	}

	if (!unit->IsService() && !unit->IsTarget()) {
		_SetState(runtime, UNIT_SKIPPED,
			"." + unit->type + " units are not supported yet");
		return;
	}

	_SetState(runtime, UNIT_STARTING);
	if (unit->IsTarget()) {
		_SetState(runtime, UNIT_ACTIVE);
		return;
	}

	if (!_StartService(runtime)) {
		_Cleanup(runtime);
		_StartOnFailure(runtime);
	}
}


/*!	Runs the commands of \a key one after the other and waits for each. */
bool
UnitManager::_RunSynchronous(UnitRuntime* runtime, const char* key,
	bool stopping)
{
	Unit* unit = runtime->unit;
	std::vector<std::string> lines = unit->file.Values("Service", key);
	if (lines.empty())
		return true;

	UserInfo user;
	std::string error;
	if (!resolve_user(*unit, user, &error)) {
		_SetState(runtime, UNIT_FAILED, error);
		return false;
	}
	std::map<std::string, std::string> extra;
	extra["INVOCATION_ID"] = runtime->invocationId;
	if (runtime->mainPid > 0) {
		char pid[16];
		snprintf(pid, sizeof(pid), "%d", (int)runtime->mainPid);
		extra["MAINPID"] = pid;
	}
	std::map<std::string, std::string> environment = unit_environment(*unit,
		user, extra);
	create_unit_directories(*unit, user, environment, NULL);

	int64_t timeout = stopping
		? unit->file.TimeSpan("Service", "TimeoutStopSec",
			unit->file.TimeSpan("Service", "TimeoutSec", kDefaultTimeout))
		: unit->file.TimeSpan("Service", "TimeoutStartSec",
			unit->file.TimeSpan("Service", "TimeoutSec", kDefaultTimeout));
	if (stopping && fQuitting && (timeout == kInfinity
			|| timeout > kShutdownStopCap))
		timeout = kShutdownStopCap;

	std::string logPath = std::string(kLogDirectory) + "/" + unit->name
		+ ".log";
	std::string procs = runtime->cgroup.empty() ? ""
		: runtime->cgroup + "/cgroup.procs";

	for (size_t i = 0; i < lines.size(); i++) {
		ExecCommand command;
		if (!parse_exec_line(lines[i], command, &error)) {
			_SetState(runtime, UNIT_FAILED, std::string(key) + ": " + error);
			return false;
		}
		ExecRequest request;
		if (!prepare_exec(*unit, command, user, environment, logPath, procs,
				request, &error)) {
			_SetState(runtime, UNIT_FAILED, std::string(key) + ": " + error);
			return false;
		}
		int pidfd;
		pid_t pid = spawn_process(request, &pidfd, &error);
		if (pid < 0) {
			if (command.ignoreFailure)
				continue;
			_SetState(runtime, UNIT_FAILED, std::string(key) + ": " + error);
			return false;
		}
		int exitCode, exitSignal;
		if (!wait_child(pidfd, pid, timeout, exitCode, exitSignal)) {
			kill(pid, SIGKILL);
			wait_child(pidfd, pid, kInfinity, exitCode, exitSignal);
			if (pidfd >= 0)
				close(pidfd);
			if (command.ignoreFailure)
				continue;
			_SetState(runtime, UNIT_FAILED, std::string(key) + " timed out");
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
			_SetState(runtime, UNIT_FAILED, reason);
			return false;
		}
	}
	return true;
}


static bool
exit_is_success(const Unit& unit, int exitCode, int exitSignal,
	bool cleanSignals)
{
	if (exitSignal == 0 && exitCode == 0)
		return true;
	if (cleanSignals && (exitSignal == SIGHUP || exitSignal == SIGINT
			|| exitSignal == SIGTERM || exitSignal == SIGPIPE))
		return true;
	std::vector<std::string> success = unit.file.Words("Service",
		"SuccessExitStatus");
	for (size_t i = 0; i < success.size(); i++) {
		if (exitSignal == 0 && atoi(success[i].c_str()) == exitCode
			&& isdigit((unsigned char)success[i][0]))
			return true;
		if (exitSignal != 0 && success[i] == strsignal(exitSignal))
			return true;
		static const struct { const char* name; int number; } kSignals[] = {
			{ "SIGHUP", SIGHUP }, { "SIGINT", SIGINT }, { "SIGTERM", SIGTERM },
			{ "SIGKILL", SIGKILL }, { "SIGPIPE", SIGPIPE },
			{ "SIGUSR1", SIGUSR1 }, { "SIGUSR2", SIGUSR2 }, { NULL, 0 }
		};
		for (int s = 0; kSignals[s].name != NULL; s++) {
			if (exitSignal == kSignals[s].number
				&& (success[i] == kSignals[s].name
					|| success[i] == kSignals[s].name + 3))
				return true;
		}
	}
	return false;
}


bool
UnitManager::_StartService(UnitRuntime* runtime)
{
	Unit* unit = runtime->unit;
	const UnitFile& file = unit->file;
	std::string type = file.Value("Service", "Type", "simple");

	{
		std::lock_guard<std::mutex> locker(fLock);
		runtime->invocationId = random_id();
		runtime->mainPid = -1;
		runtime->mainExited = true;
		runtime->ready = false;
		runtime->exitCode = -1;
		runtime->exitSignal = 0;
	}

	UserInfo user;
	std::string error;
	if (!resolve_user(*unit, user, &error)) {
		_SetState(runtime, UNIT_FAILED, error);
		return false;
	}

	std::map<std::string, std::string> extra;
	extra["INVOCATION_ID"] = runtime->invocationId;
	if ((type == "notify" || type == "notify-reload") && fNotifySocket >= 0)
		extra["NOTIFY_SOCKET"] = kNotifyPath;
	std::map<std::string, std::string> environment = unit_environment(*unit,
		user, extra);
	std::string input = file.Value("Service", "StandardInput");
	if (input.compare(0, 3, "tty") == 0 && environment.find("TERM")
			== environment.end())
		environment["TERM"] = "linux";
	if (!create_unit_directories(*unit, user, environment, &error)) {
		_SetState(runtime, UNIT_FAILED, error);
		return false;
	}

	// A cgroup of its own: KillMode=, and the processes of a forking
	// daemon stay known.
	std::string cgroup = std::string(kCgroupBase) + "/" + unit->name;
	if (mkdir(cgroup.c_str(), 0755) == 0 || errno == EEXIST)
		runtime->cgroup = cgroup;
	else
		runtime->cgroup.clear();

	if (!_RunSynchronous(runtime, "ExecStartPre"))
		return false;

	int64_t timeout = file.TimeSpan("Service", "TimeoutStartSec",
		file.TimeSpan("Service", "TimeoutSec",
			type == "oneshot" ? kInfinity : kDefaultTimeout));

	std::vector<std::string> lines = file.Values("Service", "ExecStart");
	if (lines.empty() && type != "oneshot") {
		_SetState(runtime, UNIT_FAILED, "no ExecStart=");
		return false;
	}
	if (type != "oneshot" && lines.size() > 1)
		lines.erase(lines.begin(), lines.end() - 1);

	std::string logPath = std::string(kLogDirectory) + "/" + unit->name
		+ ".log";
	std::string procs = runtime->cgroup.empty() ? ""
		: runtime->cgroup + "/cgroup.procs";

	for (size_t i = 0; i < lines.size(); i++) {
		ExecCommand command;
		ExecRequest request;
		if (!parse_exec_line(lines[i], command, &error)
			|| !prepare_exec(*unit, command, user, environment, logPath, procs,
				request, &error)) {
			_SetState(runtime, UNIT_FAILED, "ExecStart: " + error);
			return false;
		}
		int pidfd;
		pid_t pid = spawn_process(request, &pidfd, &error);
		if (pid < 0) {
			_SetState(runtime, UNIT_FAILED, "ExecStart: " + error);
			return false;
		}

		if (type == "oneshot" || type == "forking") {
			int exitCode, exitSignal;
			if (!wait_child(pidfd, pid, timeout, exitCode, exitSignal)) {
				kill(pid, SIGKILL);
				wait_child(pidfd, pid, kInfinity, exitCode, exitSignal);
				if (pidfd >= 0)
					close(pidfd);
				_SetState(runtime, UNIT_FAILED, "start timed out");
				return false;
			}
			if (pidfd >= 0)
				close(pidfd);
			if (!exit_is_success(*unit, exitCode, exitSignal, false)
				&& !command.ignoreFailure) {
				char reason[96];
				if (exitSignal != 0)
					snprintf(reason, sizeof(reason), "killed by signal %d",
						exitSignal);
				else
					snprintf(reason, sizeof(reason), "exited %d", exitCode);
				_SetState(runtime, UNIT_FAILED, reason);
				return false;
			}
			if (type == "oneshot")
				continue;

			// forking: the daemon is the process the first one left behind
			std::string pidFile = expand_specifiers(
				file.Value("Service", "PIDFile"), unit->specifiers);
			pid_t main = -1;
			int64_t deadline = monotonic_microseconds()
				+ (timeout == kInfinity ? kDefaultTimeout : timeout);
			if (!pidFile.empty()) {
				while (main <= 0 && monotonic_microseconds() < deadline) {
					std::ifstream stream(pidFile.c_str());
					if (!(stream >> main) || kill(main, 0) != 0) {
						main = -1;
						usleep(20000);
					}
				}
			} else {
				std::vector<pid_t> pids = cgroup_processes(runtime->cgroup);
				if (pids.size() == 1)
					main = pids[0];
			}
			if (main > 0) {
				int mainPidfd = (int)syscall(SYS_pidfd_open, main, 0);
				_WatchMain(runtime, main, mainPidfd, false);
			}
			continue;
		}

		_WatchMain(runtime, pid, pidfd, true);
		if (!_WaitStarted(runtime, type, timeout))
			return false;
	}

	if (!_RunSynchronous(runtime, "ExecStartPost"))
		return false;

	if (type == "oneshot" && !file.Bool("Service", "RemainAfterExit", false)) {
		_SetState(runtime, UNIT_EXITED);
		_Cleanup(runtime);
	} else
		_SetState(runtime, UNIT_ACTIVE);
	return true;
}


void
UnitManager::_WatchMain(UnitRuntime* runtime, pid_t pid, int pidfd,
	bool child)
{
	{
		std::lock_guard<std::mutex> locker(fLock);
		if (runtime->mainPidfd >= 0 && runtime->mainPidfd != pidfd)
			close(runtime->mainPidfd);
		runtime->mainPid = pid;
		runtime->mainPidfd = pidfd;
		runtime->mainIsChild = child;
		runtime->mainExited = false;
		runtime->exitCode = -1;
		runtime->exitSignal = 0;
	}
	_Wake();
}


bool
UnitManager::_WaitStarted(UnitRuntime* runtime, const std::string& type,
	int64_t timeout)
{
	bool notify = type == "notify" || type == "notify-reload";
	bool bus = type == "dbus";
	std::string busName = runtime->unit->file.Value("Service", "BusName");
	if (!notify && !(bus && !busName.empty()))
		return true;
	int64_t deadline = timeout == kInfinity ? INT64_MAX
		: monotonic_microseconds() + timeout;

	while (true) {
		{
			std::unique_lock<std::mutex> locker(fLock);
			if (runtime->ready)
				return true;
			if (runtime->mainExited) {
				char reason[96];
				snprintf(reason, sizeof(reason),
					"exited (%d, signal %d) before it was ready",
					runtime->exitCode, runtime->exitSignal);
				locker.unlock();
				_SetState(runtime, UNIT_FAILED, reason);
				return false;
			}
			if (fQuitting || runtime->stopRequested)
				return false;
			fChanged.wait_for(locker, std::chrono::milliseconds(100));
		}
		if (bus && _BusNameHasOwner(busName))
			return true;
		if (monotonic_microseconds() > deadline) {
			_KillUnit(runtime, SIGTERM, true);
			_SetState(runtime, UNIT_FAILED, "start timed out");
			return false;
		}
	}
}


bool
UnitManager::_BusNameHasOwner(const std::string& name)
{
	std::lock_guard<std::mutex> locker(fBusLock);
	sd_bus* bus = (sd_bus*)fBus;
	if (bus == NULL) {
		if (sd_bus_open_system(&bus) < 0)
			return false;
		fBus = bus;
	}
	sd_bus_error error = SD_BUS_ERROR_NULL;
	sd_bus_message* reply = NULL;
	int result = sd_bus_call_method(bus, "org.freedesktop.DBus",
		"/org/freedesktop/DBus", "org.freedesktop.DBus", "NameHasOwner",
		&error, &reply, "s", name.c_str());
	int owned = 0;
	if (result >= 0)
		sd_bus_message_read(reply, "b", &owned);
	else {
		// the bus went away: reconnect next time
		sd_bus_flush_close_unref(bus);
		fBus = NULL;
	}
	sd_bus_error_free(&error);
	sd_bus_message_unref(reply);
	return owned != 0;
}


// #pragma mark - after the start


void
UnitManager::_MainExited(UnitRuntime* runtime)
{
	Unit* unit = runtime->unit;
	const UnitFile& file = unit->file;
	int exitCode, exitSignal;
	{
		std::lock_guard<std::mutex> locker(fLock);
		exitCode = runtime->exitCode;
		exitSignal = runtime->exitSignal;
	}
	bool success = exit_is_success(*unit, exitCode, exitSignal, true);

	_RunSynchronous(runtime, "ExecStopPost", true);
	// Leftovers of a control-group service go with its main process.
	std::string killMode = file.Value("Service", "KillMode", "control-group");
	if (killMode == "control-group" || killMode == "mixed")
		_KillUnit(runtime, SIGKILL, true);

	std::string restart = file.Value("Service", "Restart", "no");
	bool clean = exitSignal == 0 || exitSignal == SIGHUP
		|| exitSignal == SIGINT || exitSignal == SIGTERM
		|| exitSignal == SIGPIPE;
	bool again = restart == "always"
		|| (restart == "on-success" && success)
		|| (restart == "on-failure" && !success)
		|| ((restart == "on-abnormal" || restart == "on-watchdog")
			&& exitSignal != 0 && !clean)
		|| (restart == "on-abort" && exitSignal != 0 && !clean);

	std::vector<std::string> prevent = file.Words("Service",
		"RestartPreventExitStatus");
	for (size_t i = 0; i < prevent.size() && again; i++) {
		if (exitSignal == 0 && atoi(prevent[i].c_str()) == exitCode)
			again = false;
	}

	char reason[96];
	if (exitSignal != 0)
		snprintf(reason, sizeof(reason), "killed by signal %d", exitSignal);
	else
		snprintf(reason, sizeof(reason), "exited %d", exitCode);

	{
		std::lock_guard<std::mutex> locker(fLock);
		if (fQuitting || runtime->stopRequested)
			again = false;
	}

	if (again) {
		int64_t interval = file.TimeSpan("Unit", "StartLimitIntervalSec",
			10000000LL);
		int burst = atoi(file.Value("Unit", "StartLimitBurst", "5").c_str());
		int64_t now = monotonic_microseconds();
		bool limited = false;
		{
			std::lock_guard<std::mutex> locker(fLock);
			std::vector<int64_t>& restarts = runtime->restarts;
			restarts.push_back(now);
			while (!restarts.empty() && interval != kInfinity
				&& now - restarts.front() > interval)
				restarts.erase(restarts.begin());
			limited = interval != 0 && burst > 0
				&& (int)restarts.size() > burst;
		}
		if (limited) {
			_SetState(runtime, UNIT_FAILED,
				std::string(reason) + ", start limit hit");
			_Cleanup(runtime);
			_StartOnFailure(runtime);
			return;
		}
		int64_t delay = file.TimeSpan("Service", "RestartSec", 100000);
		_SetState(runtime, UNIT_STARTING,
			std::string(reason) + ", restarting");
		if (delay > 0)
			usleep((useconds_t)std::min<int64_t>(delay, 3600000000LL));
		{
			std::lock_guard<std::mutex> locker(fLock);
			if (fQuitting || runtime->stopRequested)
				return;
		}
		if (!_StartService(runtime)) {
			_Cleanup(runtime);
			_StartOnFailure(runtime);
		}
		return;
	}

	_Cleanup(runtime);
	if (success)
		_SetState(runtime, UNIT_INACTIVE, reason);
	else {
		_SetState(runtime, UNIT_FAILED, reason);
		_StartOnFailure(runtime);
	}
}


void
UnitManager::_StartOnFailure(UnitRuntime* runtime)
{
	const std::set<std::string>& names = runtime->unit->onFailure;
	for (std::set<std::string>::const_iterator iterator = names.begin();
			iterator != names.end(); iterator++) {
		UnitRuntime* other = NULL;
		{
			std::lock_guard<std::mutex> locker(fLock);
			std::map<std::string, UnitRuntime*>::const_iterator found
				= fRuntimes.find(fLoader.Canonical(*iterator));
			if (found != fRuntimes.end())
				other = found->second;
		}
		if (other == NULL) {
			_Log("%s: OnFailure=%s is not part of the boot",
				runtime->unit->name.c_str(), iterator->c_str());
			continue;
		}
		if (other->state == UNIT_ACTIVE || other->state == UNIT_STARTING)
			continue;
		std::thread(&UnitManager::StartUnit, this, other).detach();
	}
}


bool
UnitManager::_CgroupEmpty(UnitRuntime* runtime)
{
	if (!runtime->cgroup.empty())
		return cgroup_processes(runtime->cgroup).empty();
	std::lock_guard<std::mutex> locker(fLock);
	return runtime->mainExited;
}


void
UnitManager::_KillUnit(UnitRuntime* runtime, int signal, bool wholeGroup)
{
	pid_t main;
	bool exited;
	{
		std::lock_guard<std::mutex> locker(fLock);
		main = runtime->mainPid;
		exited = runtime->mainExited;
	}
	if (wholeGroup && !runtime->cgroup.empty()) {
		std::vector<pid_t> pids = cgroup_processes(runtime->cgroup);
		for (size_t i = 0; i < pids.size(); i++)
			kill(pids[i], signal);
	}
	if (main > 0 && !exited)
		kill(main, signal);
}


void
UnitManager::_Cleanup(UnitRuntime* runtime)
{
	remove_runtime_directories(*runtime->unit);
	if (!runtime->cgroup.empty()) {
		std::string killMode = runtime->unit->file.Value("Service",
			"KillMode", "control-group");
		if (killMode != "none" && killMode != "process")
			_KillUnit(runtime, SIGKILL, true);
		for (int i = 0; i < 50 && !_CgroupEmpty(runtime); i++)
			usleep(10000);
		rmdir(runtime->cgroup.c_str());
	}
}


void
UnitManager::_StopUnit(UnitRuntime* runtime)
{
	Unit* unit = runtime->unit;
	UnitState state;
	{
		std::lock_guard<std::mutex> locker(fLock);
		runtime->stopRequested = true;
		state = runtime->state;
	}
	if (!unit->IsService() || (state != UNIT_ACTIVE && state != UNIT_STARTING)) {
		if (state == UNIT_ACTIVE)
			_SetState(runtime, UNIT_STOPPED);
		return;
	}

	_SetState(runtime, UNIT_STOPPING);
	const UnitFile& file = unit->file;
	int64_t timeout = file.TimeSpan("Service", "TimeoutStopSec",
		file.TimeSpan("Service", "TimeoutSec", kDefaultTimeout));
	if (timeout == kInfinity || timeout > kShutdownStopCap)
		timeout = kShutdownStopCap;

	_RunSynchronous(runtime, "ExecStop", true);

	std::string killMode = file.Value("Service", "KillMode", "control-group");
	int killSignal = SIGTERM;
	std::string signalName = file.Value("Service", "KillSignal");
	if (signalName == "SIGINT" || signalName == "INT")
		killSignal = SIGINT;
	else if (signalName == "SIGHUP" || signalName == "HUP")
		killSignal = SIGHUP;
	else if (signalName == "SIGQUIT" || signalName == "QUIT")
		killSignal = SIGQUIT;
	else if (signalName == "SIGKILL" || signalName == "KILL")
		killSignal = SIGKILL;

	if (killMode != "none") {
		bool whole = killMode == "control-group";
		_KillUnit(runtime, killSignal, whole);
		if (whole && file.Bool("Service", "SendSIGHUP", false))
			_KillUnit(runtime, SIGHUP, true);
		// SIGCONT, so stopped processes see the signal
		_KillUnit(runtime, SIGCONT, whole);

		int64_t deadline = monotonic_microseconds() + timeout;
		while (monotonic_microseconds() < deadline) {
			bool done;
			{
				std::lock_guard<std::mutex> locker(fLock);
				done = runtime->mainExited;
			}
			if (done && (killMode != "control-group" || _CgroupEmpty(runtime)))
				break;
			usleep(20000);
		}
		_KillUnit(runtime, SIGKILL, killMode != "process");
	}

	_RunSynchronous(runtime, "ExecStopPost", true);
	_Cleanup(runtime);
	_SetState(runtime, UNIT_STOPPED);
}


void
UnitManager::StopAll()
{
	std::vector<UnitRuntime*> units;
	{
		std::lock_guard<std::mutex> locker(fLock);
		fQuitting = true;
		units = fStartOrder;
	}
	fChanged.notify_all();
	_Log("stopping %zu units", units.size());

	// A unit stops once every unit that started after it is stopped.
	std::map<UnitRuntime*, std::set<UnitRuntime*> > waitFor;
	for (size_t i = 0; i < units.size(); i++) {
		const std::set<std::string>& before
			= fOrdering[units[i]->unit->name];
		for (size_t j = 0; j < units.size(); j++) {
			if (before.find(units[j]->unit->name) != before.end())
				waitFor[units[j]].insert(units[i]);
		}
	}

	std::set<UnitRuntime*> stopped;
	std::vector<std::thread> threads;
	for (size_t i = 0; i < units.size(); i++) {
		UnitRuntime* runtime = units[i];
		threads.push_back(std::thread([this, runtime, &waitFor, &stopped]() {
			{
				std::unique_lock<std::mutex> locker(fLock);
				const std::set<UnitRuntime*>& others = waitFor[runtime];
				while (true) {
					bool ready = true;
					for (std::set<UnitRuntime*>::const_iterator iterator
							= others.begin(); iterator != others.end();
							iterator++) {
						if (stopped.find(*iterator) == stopped.end()) {
							ready = false;
							break;
						}
					}
					if (ready)
						break;
					fChanged.wait(locker);
				}
			}
			_StopUnit(runtime);
			{
				std::lock_guard<std::mutex> locker(fLock);
				stopped.insert(runtime);
			}
			fChanged.notify_all();
		}));
	}
	for (size_t i = 0; i < threads.size(); i++)
		threads[i].join();
	_Log("units stopped");
}


// #pragma mark - monitor


void
UnitManager::_Wake()
{
	if (fWakeFd >= 0) {
		uint64_t one = 1;
		if (write(fWakeFd, &one, sizeof(one)) < 0) {
			// already pending
		}
	}
}


static std::string
cgroup_of(pid_t pid)
{
	char path[64];
	snprintf(path, sizeof(path), "/proc/%d/cgroup", (int)pid);
	std::ifstream stream(path);
	std::string line;
	while (std::getline(stream, line)) {
		if (line.compare(0, 3, "0::") == 0)
			return line.substr(3);
	}
	return "";
}


void
UnitManager::_HandleNotify()
{
	while (true) {
		char buffer[4096];
		char control[CMSG_SPACE(sizeof(struct ucred))];
		struct iovec vector = { buffer, sizeof(buffer) - 1 };
		struct msghdr message;
		memset(&message, 0, sizeof(message));
		message.msg_iov = &vector;
		message.msg_iovlen = 1;
		message.msg_control = control;
		message.msg_controllen = sizeof(control);
		ssize_t bytes = recvmsg(fNotifySocket, &message,
			MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
		if (bytes < 0)
			return;
		buffer[bytes] = '\0';

		struct ucred* credentials = NULL;
		for (struct cmsghdr* header = CMSG_FIRSTHDR(&message); header != NULL;
				header = CMSG_NXTHDR(&message, header)) {
			if (header->cmsg_level == SOL_SOCKET
				&& header->cmsg_type == SCM_CREDENTIALS)
				credentials = (struct ucred*)CMSG_DATA(header);
			else if (header->cmsg_level == SOL_SOCKET
				&& header->cmsg_type == SCM_RIGHTS) {
				// file descriptor store: not kept
				int* fds = (int*)CMSG_DATA(header);
				int count = (header->cmsg_len - CMSG_LEN(0)) / sizeof(int);
				for (int i = 0; i < count; i++)
					close(fds[i]);
			}
		}
		if (credentials == NULL)
			continue;

		// The sender speaks for the unit whose cgroup it is in (or whose
		// main process it is, without cgroups); NotifyAccess=main allows
		// that unit's processes, as the unit's cgroup holds only them.
		std::string group = cgroup_of(credentials->pid);
		UnitRuntime* runtime = NULL;
		{
			std::lock_guard<std::mutex> locker(fLock);
			for (std::map<std::string, UnitRuntime*>::iterator iterator
					= fRuntimes.begin(); iterator != fRuntimes.end();
					iterator++) {
				UnitRuntime* candidate = iterator->second;
				if (candidate->mainPid == credentials->pid
					|| (!candidate->cgroup.empty() && !group.empty()
						&& "/sys/fs/cgroup" + group == candidate->cgroup)) {
					runtime = candidate;
					break;
				}
			}
		}
		if (runtime == NULL)
			continue;

		std::istringstream lines(buffer);
		std::string line;
		bool changed = false;
		while (std::getline(lines, line)) {
			if (line == "READY=1") {
				std::lock_guard<std::mutex> locker(fLock);
				runtime->ready = true;
				changed = true;
			} else if (line.compare(0, 8, "MAINPID=") == 0) {
				pid_t pid = atoi(line.c_str() + 8);
				bool fromMain;
				{
					std::lock_guard<std::mutex> locker(fLock);
					fromMain = credentials->pid == runtime->mainPid
						|| credentials->uid == 0;
				}
				if (pid > 0 && fromMain) {
					int pidfd = (int)syscall(SYS_pidfd_open, pid, 0);
					_WatchMain(runtime, pid, pidfd, false);
					changed = true;
				}
			} else if (line.compare(0, 7, "STATUS=") == 0 && fVerbose) {
				_Log("%s: %s", runtime->unit->name.c_str(),
					line.c_str() + 7);
			}
		}
		if (changed)
			fChanged.notify_all();
	}
}


void
UnitManager::_MonitorThread()
{
	while (true) {
		std::vector<struct pollfd> fds;
		std::vector<UnitRuntime*> watched;
		{
			std::lock_guard<std::mutex> locker(fLock);
			if (fMonitorStop)
				return;
			struct pollfd wake = { fWakeFd, POLLIN, 0 };
			fds.push_back(wake);
			struct pollfd notify = { fNotifySocket, POLLIN, 0 };
			fds.push_back(notify);
			for (std::map<std::string, UnitRuntime*>::iterator iterator
					= fRuntimes.begin(); iterator != fRuntimes.end();
					iterator++) {
				UnitRuntime* runtime = iterator->second;
				if (runtime->mainPidfd >= 0 && !runtime->mainExited) {
					struct pollfd pfd = { runtime->mainPidfd, POLLIN, 0 };
					fds.push_back(pfd);
					watched.push_back(runtime);
				}
			}
		}

		int result = poll(&fds[0], fds.size(), 1000);
		if (result < 0 && errno != EINTR)
			usleep(100000);
		if (result <= 0)
			continue;

		if (fds[0].revents != 0) {
			uint64_t value;
			if (read(fWakeFd, &value, sizeof(value)) < 0) {
				// nothing pending
			}
		}
		if (fNotifySocket >= 0 && fds[1].revents != 0)
			_HandleNotify();

		for (size_t i = 2; i < fds.size(); i++) {
			if (fds[i].revents == 0)
				continue;
			UnitRuntime* runtime = watched[i - 2];
			int exitCode = -1;
			int exitSignal = 0;
			pid_t pid;
			int pidfd;
			bool child;
			{
				std::lock_guard<std::mutex> locker(fLock);
				if (runtime->mainPidfd != fds[i].fd)
					continue;
				pid = runtime->mainPid;
				pidfd = runtime->mainPidfd;
				child = runtime->mainIsChild;
			}
			if (child)
				wait_child(pidfd, pid, kInfinity, exitCode, exitSignal);
			close(pidfd);

			UnitState state;
			bool stopping;
			{
				std::lock_guard<std::mutex> locker(fLock);
				runtime->mainPidfd = -1;
				runtime->mainExited = true;
				runtime->exitCode = exitCode;
				runtime->exitSignal = exitSignal;
				state = runtime->state;
				stopping = runtime->stopRequested || fQuitting;
			}
			fChanged.notify_all();
			if (fVerbose) {
				_Log("%s: main process %d exited (%d, signal %d)",
					runtime->unit->name.c_str(), (int)pid, exitCode,
					exitSignal);
			}
			if (state == UNIT_ACTIVE && !stopping)
				std::thread(&UnitManager::_MainExited, this, runtime).detach();
		}
	}
}


}	// namespace units
