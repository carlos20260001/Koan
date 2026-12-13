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
#include <sys/inotify.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/timerfd.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <fstream>
#include <sstream>

#include "Calendar.h"
#include "GvisorBundle.h"
#include "PathUnit.h"
#include "ServiceExec.h"
#include "SocketUnit.h"
#include "TimerUnit.h"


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
static const int64_t kBusTimeout = 1000000LL;
	// one BusName= check, connecting included
static const int64_t kNotArmed = INT64_MIN;

// UnitRuntime::reloadPhase: a Type=notify-reload handshake
enum {
	kReloadNone,
	kReloadSignalled,	// ReloadSignal= sent, RELOADING=1 awaited
	kReloadNotified,	// RELOADING=1 came, READY=1 awaited
	kReloadDone
};
static const int64_t kFarFuture = 4102444800LL * 1000000;
	// 2100-01-01: the wall clock timer stays armed to see clock changes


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
	startedAt(0),
	hasJob(false),
	jobDone(false),
	inStart(false),
	triggerPending(false),
	timer(NULL),
	socket(NULL),
	socketService(NULL),
	path(NULL),
	pathService(NULL),
	pathCheck(false),
	exitClaimed(false),
	exitHandlers(0),
	acceptedBy(NULL),
	connectionFd(-1),
	nextUnit(NULL),
	stateSince(0),
	reloading(false),
	reloadPhase(kReloadNone),
	sandboxMode(SANDBOX_NONE),
	sandboxSince(0),
	sandboxOutputOffset(-1)
{
}


UnitRuntime::~UnitRuntime()
{
	delete timer;
	delete socket;
	delete path;
	if (connectionFd >= 0)
		close(connectionFd);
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
		fManager->_JobDone(fRuntime);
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
	fLoader(new UnitLoader),
	fNotifySocket(-1),
	fWakeFd(-1),
	fQuitting(false),
	fMonitorStop(false),
	fVerbose(false)
{
	fHasTimers = false;
	fStartup = TimerClock::Now().boottime;
	fTimerMonotonic = -1;
	fTimerRealtime = -1;
	fZoneWatch = -1;
	fPathWatcher = NULL;
	fArmedMonotonic = kNotArmed;
	fArmedRealtime = kNotArmed;
	fClockOffset = kNotArmed;
}


UnitManager::~UnitManager()
{
	{
		std::lock_guard<std::mutex> locker(fLock);
		fQuitting = true;
		fMonitorStop = true;
	}
	fChanged.notify_all();
	// waits for the commands being handled; they end on fQuitting
	fControl.Stop();
	_Wake();
	if (fMonitor.joinable())
		fMonitor.join();
	for (size_t i = 0; i < fJobs.size(); i++)
		delete fJobs[i];
	for (std::map<std::string, UnitRuntime*>::iterator iterator
			= fRuntimes.begin(); iterator != fRuntimes.end(); iterator++) {
		delete iterator->second;
	}
	for (size_t i = 0; i < fRetired.size(); i++)
		delete fRetired[i];
	if (fNotifySocket >= 0)
		close(fNotifySocket);
	if (fWakeFd >= 0)
		close(fWakeFd);
	if (fTimerMonotonic >= 0)
		close(fTimerMonotonic);
	if (fTimerRealtime >= 0)
		close(fTimerRealtime);
	if (fZoneWatch >= 0)
		close(fZoneWatch);
	delete fPathWatcher;
	delete fLoader;
	for (size_t i = 0; i < fOldLoaders.size(); i++)
		delete fOldLoaders[i];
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
	fLoader->ReadConfiguration(kConfiguration);
	// read once: getenv() is not safe once threads may change the
	// environment
	fBusPath = dbus_system_bus_path(getenv("DBUS_SYSTEM_BUS_ADDRESS"));

	std::string target = fLoader->StartTarget(commandLine);
	std::vector<std::string> log;
	std::vector<Unit*> transaction = fLoader->Transaction(target, &log);
	fOrdering = fLoader->Ordering(transaction, &log);
	for (size_t i = 0; i < log.size(); i++) {
		if (fVerbose || log[i].find("cycle") != std::string::npos
			|| log[i].find("[Sandboxed]") != std::string::npos)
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

	// The notify socket (READY=1 and the other messages): any process may
	// send, the sender's cgroup says which unit it speaks for.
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
		runtime->hasJob = true;
		jobs[transaction[i]->name] = job;
		fJobs.push_back(job);
	}

	_SetUpTriggers();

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
	_StartControl();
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
	bool wake = false;
	{
		std::lock_guard<std::mutex> locker(fLock);
		if (runtime->state == state && runtime->reason == reason)
			return;
		UnitState previous = runtime->state;
		runtime->state = state;
		runtime->reason = reason;
		if (previous != state)
			runtime->stateSince = monotonic_microseconds();

		// OnUnitActiveSec= and OnUnitInactiveSec= of the timers that
		// start this unit count from here.
		std::map<std::string, std::vector<UnitRuntime*> >::iterator timers
			= fTimersOf.find(runtime->unit->name);
		if (timers != fTimersOf.end() && previous != state) {
			int64_t now = TimerClock::Now().boottime;
			bool started = state == UNIT_STARTING;
			bool stopped = state == UNIT_INACTIVE || state == UNIT_EXITED
				|| state == UNIT_FAILED || state == UNIT_STOPPED
				|| state == UNIT_SKIPPED;
			for (size_t i = 0; i < timers->second.size(); i++) {
				TimerUnit* timer = timers->second[i]->timer;
				if (timer == NULL)
					continue;
				if (started)
					timer->ServiceStarted(now);
				else if (stopped)
					timer->ServiceStopped(now);
			}
			wake = started || stopped;
		}
		// the monitor stops or resumes watching this service's sockets
		if (previous != state
			&& fSocketsOf.find(runtime->unit->name) != fSocketsOf.end())
			wake = true;
		// the service stopped: the state conditions of its path units are
		// checked again
		std::map<std::string, std::vector<UnitRuntime*> >::iterator paths
			= fPathsOf.find(runtime->unit->name);
		if (paths != fPathsOf.end() && previous != state
			&& (state == UNIT_INACTIVE || state == UNIT_EXITED
				|| state == UNIT_FAILED || state == UNIT_STOPPED
				|| state == UNIT_SKIPPED)) {
			for (size_t i = 0; i < paths->second.size(); i++)
				paths->second[i]->pathCheck = true;
			wake = true;
		}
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
	if (wake)
		_Wake();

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
		TimerClock clock = TimerClock::Now();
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
			std::string reason = runtime->reason;
			if (runtime->timer != NULL && runtime->state == UNIT_ACTIVE) {
				int64_t next = runtime->timer->NextElapse(clock);
				if (next >= 0) {
					reason = "next " + format_utc(next)
						+ (reason.empty() ? "" : "; " + reason);
				}
			}
			snprintf(line, sizeof(line), "%-44s %-9s %7s %-14s %s\n",
				iterator->first.c_str(), _StateName(runtime), pid,
				since, reason.c_str());
			text += line;
		}
	}

	std::string temporary = std::string(kStatusPath) + ".tmp";
	FILE* file = fopen(temporary.c_str(), "we");
	if (file == NULL)
		return;
	fputs("# unit state main-pid started reason (timers: next elapse)\n",
		file);
	fputs(text.c_str(), file);
	fclose(file);
	rename(temporary.c_str(), kStatusPath);
}


/*!	Starts \a runtime's unit unless it is being started, or is active,
	already (a timer's elapse and the boot transaction can both reach it).
*/
void
UnitManager::StartUnit(UnitRuntime* runtime)
{
	{
		std::lock_guard<std::mutex> locker(fLock);
		if (fQuitting || runtime->stopRequested || runtime->inStart
			|| runtime->state == UNIT_STARTING
			|| runtime->state == UNIT_ACTIVE
			|| runtime->state == UNIT_STOPPING)
			return;
		// after a daemon-reload, a start uses the unit as its files are
		// now; nothing else of the launch_daemon runs for it at this point
		if (runtime->nextUnit != NULL && runtime->exitHandlers == 0) {
			runtime->unit = runtime->nextUnit;
			runtime->nextUnit = NULL;
		}
		runtime->inStart = true;
	}
	_StartUnit(runtime);
	{
		std::lock_guard<std::mutex> locker(fLock);
		runtime->inStart = false;
	}
	fChanged.notify_all();
}


void
UnitManager::_JobDone(UnitRuntime* runtime)
{
	{
		std::lock_guard<std::mutex> locker(fLock);
		runtime->jobDone = true;
	}
	fChanged.notify_all();
}


void
UnitManager::_StartUnit(UnitRuntime* runtime)
{
	Unit* unit = runtime->unit;

	// a unit whose files went, or that became provided, by a daemon-reload
	// (the boot transaction has neither)
	if (!unit->found || unit->masked) {
		_SetState(runtime, UNIT_FAILED,
			unit->masked ? "masked" : "unit file not found");
		return;
	}
	if (unit->provided) {
		_SetState(runtime, UNIT_PROVIDED);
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
				= fRuntimes.find(fLoader->Canonical(*iterator));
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
				= fRuntimes.find(fLoader->Canonical(*iterator));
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

	if (unit->IsTimer()) {
		_StartTimer(runtime);
		return;
	}
	if (unit->IsSocket()) {
		_StartSocket(runtime);
		return;
	}
	if (unit->IsPath()) {
		_StartPath(runtime);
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
	std::string failure;
	if (_RunCommands(runtime, key, stopping, kInfinity, failure))
		return true;
	_SetState(runtime, UNIT_FAILED, failure);
	return false;
}


/*!	Runs the commands of \a key, each bounded by the start or stop timeout,
	all by \a deadline (monotonic microseconds, kInfinity for none). False
	with \a failure when one fails; the unit's state is left alone.
*/
bool
UnitManager::_RunCommands(UnitRuntime* runtime, const char* key,
	bool stopping, int64_t deadline, std::string& failure)
{
	Unit* unit = runtime->unit;
	std::vector<std::string> lines = unit->file.Values("Service", key);
	if (lines.empty())
		return true;

	UserInfo user;
	if (!resolve_user(*unit, user, &failure))
		return false;
	std::map<std::string, std::string> extra;
	{
		std::lock_guard<std::mutex> locker(fLock);
		extra["INVOCATION_ID"] = runtime->invocationId;
		if (runtime->mainPid > 0) {
			char pid[16];
			snprintf(pid, sizeof(pid), "%d", (int)runtime->mainPid);
			extra["MAINPID"] = pid;
		}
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
	return run_exec_lines(*unit, key, lines, user, environment, logPath,
		procs, timeout, deadline, &failure);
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
	if (runtime->acceptedBy != NULL && !runtime->remoteAddress.empty()) {
		extra["REMOTE_ADDR"] = runtime->remoteAddress;
		extra["REMOTE_PORT"] = runtime->remotePort;
	}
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

	if (unit->sandboxed && _HasSockets(runtime)) {
		// passing descriptors into runsc is G5 (LAUNCH-DAEMON-GVISOR.md)
		_SetState(runtime, UNIT_FAILED,
			"socket activation is not supported for [Sandboxed] units yet");
		return false;
	}
	if (unit->sandboxed && !_CheckSandboxed(runtime, type))
		return false;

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
		const ExecRequest unsandboxed = request;
		int pidfd = -1;
		pid_t pid = -1;
		int exitCode = -1, exitSignal = 0;
		// a [Sandboxed] oneshot whose KVM start failed runs this once more
		for (int attempt = 0; attempt < 2; attempt++) {
			if (unit->sandboxed) {
				const char* platform;
				{
					std::lock_guard<std::mutex> locker(fLock);
					platform = sandbox_mode_platform(runtime->sandboxMode);
				}
				request = unsandboxed;
				// a container of an earlier run makes "runsc run" fail
				gvisor_delete(*unit, fGvisor);
				if (platform == NULL || !gvisor_prepare(*unit, fGvisor,
						request, &error, platform)) {
					_SetState(runtime, UNIT_FAILED,
						platform == NULL ? kNoSandboxError : error.c_str());
					return false;
				}
			}
			// socket activation: only ExecStart= gets the descriptors
			std::vector<int> passed;
			std::vector<std::string> names;
			_SocketDescriptors(runtime, passed, names);
			if (!passed.empty())
				pass_descriptors(request, passed, names);

			if (unit->sandboxed)
				_SandboxStarted(runtime, request);
			pid = spawn_process(request, &pidfd, &error);
			for (size_t p = 0; p < passed.size(); p++)
				close(passed[p]);
			if (pid < 0) {
				_SetState(runtime, UNIT_FAILED, "ExecStart: " + error);
				return false;
			}
			if (type != "oneshot" && type != "forking")
				break;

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
			if (!unit->sandboxed || attempt > 0
				|| !_KvmStartFailed(runtime, exitCode, exitSignal))
				break;
		}

		if (type == "oneshot" || type == "forking") {
			if (unit->sandboxed)
				gvisor_exit_status(exitCode, exitSignal);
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
	} else {
		_SetState(runtime, UNIT_ACTIVE);
		_ClaimLateExit(runtime);
	}
	return true;
}


/*!	A main process that exited while the unit was still starting (a short
	Type=simple process, say) was not handled by the monitor thread, which
	only handles exits of active units: it is handled here.
*/
void
UnitManager::_ClaimLateExit(UnitRuntime* runtime)
{
	{
		std::lock_guard<std::mutex> locker(fLock);
		if (runtime->state != UNIT_ACTIVE || runtime->mainPid <= 0
			|| !runtime->mainExited || runtime->exitClaimed
			|| runtime->stopRequested || fQuitting)
			return;
		runtime->exitClaimed = true;
		runtime->exitHandlers++;
	}
	std::thread(&UnitManager::_MainExited, this, runtime).detach();
}


/*!	A [Sandboxed] unit's main process is runsc (G2: Type=simple, exec
	and oneshot). Logs once per start what is not applied inside the
	sandbox yet.
*/
bool
UnitManager::_CheckSandboxed(UnitRuntime* runtime, const std::string& type)
{
	Unit* unit = runtime->unit;
	if (type != "simple" && type != "exec" && type != "oneshot") {
		_SetState(runtime, UNIT_FAILED,
			"Type=" + type + " is not supported for [Sandboxed] units yet");
		return false;
	}

	// the mode of this start (LAUNCH-DAEMON-GVISOR.md, "Sandbox modes")
	std::string retry;
	{
		std::lock_guard<std::mutex> locker(fLock);
		retry = runtime->sandboxRetry;
		runtime->sandboxRetry.clear();
	}
	SandboxChoice choice = _ChooseSandbox();
	if (!retry.empty() && choice.mode == SANDBOX_GVISOR_KVM) {
		// the one retry of a failed KVM start
		choice.mode = SANDBOX_GVISOR_SYSTRAP;
		choice.fallback = retry;
	}
	{
		std::lock_guard<std::mutex> locker(fLock);
		runtime->sandboxMode = choice.mode;
		runtime->sandboxFallback = choice.fallback;
		runtime->sandboxSince = 0;
	}
	if (choice.mode == SANDBOX_NONE) {
		_Log("%s: refused: %s (runsc: %s)", unit->name.c_str(),
			kNoSandboxError, fGvisor.runsc.c_str());
		_SetState(runtime, UNIT_FAILED, kNoSandboxError);
		return false;
	}
	_Log("%s: sandbox %s, %s%s%s", unit->name.c_str(),
		sandbox_mode_name(choice.mode),
		sandbox_mode_label(sandbox_mode_name(choice.mode)).c_str(),
		choice.fallback.empty() ? "" : "; ", choice.fallback.c_str());

	std::vector<std::string> lines = gvisor_unmapped_keys(*unit);
	for (size_t i = 0; i < lines.size(); i++)
		_Log("%s", lines[i].c_str());
	static const char* const kHostCommands[] = { "ExecStartPre",
		"ExecStartPost", "ExecReload", "ExecStop", "ExecStopPost", NULL };
	for (int i = 0; kHostCommands[i] != NULL; i++) {
		if (unit->file.Has("Service", kHostCommands[i])) {
			_Log("%s: %s= runs outside the sandbox", unit->name.c_str(),
				kHostCommands[i]);
		}
	}
	return true;
}


SandboxChoice
UnitManager::_ChooseSandbox() const
{
	return choose_sandbox_mode(system_sandbox_probes(fGvisor.runsc));
}


/*!	Before runsc is spawned: where its standard error goes, to find its
	own error if a KVM start fails (_KvmStartFailed()). */
void
UnitManager::_SandboxStarted(UnitRuntime* runtime, const ExecRequest& request)
{
	const StdioSpec& error = request.error.kind == StdioSpec::INHERIT
		? request.output : request.error;
	std::string path;
	int64_t offset = -1;
	if (error.kind == StdioSpec::FILE_APPEND
		|| error.kind == StdioSpec::FILE_WRITE
		|| error.kind == StdioSpec::FILE_TRUNCATE) {
		path = error.path;
		struct stat info;
		offset = error.kind == StdioSpec::FILE_APPEND
			&& stat(path.c_str(), &info) == 0 ? (int64_t)info.st_size : 0;
	}
	std::lock_guard<std::mutex> locker(fLock);
	runtime->sandboxOutput = path;
	runtime->sandboxOutputOffset = offset;
	runtime->sandboxSince = monotonic_microseconds();
}


/*!	Whether the runsc of \a runtime, started with --platform=kvm, failed
	before the service ran (gvisor_kvm_start_failed(), with what runsc's
	standard error got since the start). If so, the unit's mode becomes
	gvisor-systrap with the reason, for the one retry.
*/
bool
UnitManager::_KvmStartFailed(UnitRuntime* runtime, int exitCode,
	int exitSignal)
{
	std::string path;
	int64_t offset;
	{
		std::lock_guard<std::mutex> locker(fLock);
		if (runtime->sandboxMode != SANDBOX_GVISOR_KVM)
			return false;
		path = runtime->sandboxOutput;
		offset = runtime->sandboxOutputOffset;
	}
	if (path.empty() || offset < 0) {
		if (exitSignal == 0 && exitCode == 128) {
			_Log("%s: runsc exited 128 with --platform=kvm; its standard "
				"error is not a file, so a KVM failure cannot be told from "
				"the service's own exit", runtime->unit->name.c_str());
		}
		return false;
	}

	static const size_t kMaxOutput = 65536;
	std::string output;
	int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
	if (fd >= 0) {
		struct stat info;
		if (fstat(fd, &info) == 0 && info.st_size > offset) {
			int64_t start = std::max<int64_t>(offset,
				(int64_t)info.st_size - (int64_t)kMaxOutput);
			char buffer[4096];
			while (output.size() < kMaxOutput) {
				ssize_t bytes = pread(fd, buffer, sizeof(buffer),
					start + output.size());
				if (bytes < 0 && errno == EINTR)
					continue;
				if (bytes <= 0)
					break;
				output.append(buffer, bytes);
			}
		}
		close(fd);
	}
	if (!gvisor_kvm_start_failed(exitCode, exitSignal, output))
		return false;

	std::string reason = "KVM start failed: " + gvisor_run_error(output);
	_Log("%s: runsc failed with --platform=kvm before the service ran (%s); "
		"retrying once with --platform=systrap", runtime->unit->name.c_str(),
		gvisor_run_error(output).c_str());
	std::lock_guard<std::mutex> locker(fLock);
	runtime->sandboxMode = SANDBOX_GVISOR_SYSTRAP;
	runtime->sandboxFallback = reason;
	runtime->sandboxRetry = reason;
	return true;
}


/*!	Whether runsc of \a runtime runs. Called with the lock held. */
bool
UnitManager::_SandboxRunning(const UnitRuntime* runtime) const
{
	return runtime->unit->sandboxed && runtime->sandboxSince > 0
		&& runtime->sandboxMode != SANDBOX_NONE && runtime->mainPid > 0
		&& !runtime->mainExited;
}


/*!	sc-service and security-list of a [Sandboxed] \a runtime. Called with
	the lock held. */
SandboxStatus
UnitManager::_SandboxStatus(const UnitRuntime* runtime, int64_t monotonic,
	int64_t realtime) const
{
	SandboxStatus status;
	status.name = runtime->unit->name;
	status.member = runtime->unit->sandboxed;
	status.state = _StateName(runtime);
	if (!status.member)
		return status;
	if (_SandboxRunning(runtime)) {
		status.mode = sandbox_mode_name(runtime->sandboxMode);
		status.pid = runtime->mainPid;
		status.vpid = 1;
			// the sandbox's first process (measured in G2)
		status.since = realtime - (monotonic - runtime->sandboxSince);
		status.fallback = runtime->sandboxFallback;
	} else
		status.mode = sandbox_mode_name(_ChooseSandbox().mode);
	return status;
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
		runtime->exitClaimed = false;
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


/*!	Type=dbus: whether BusName= has an owner on the system bus
	(org.freedesktop.DBus.NameHasOwner, through DBusClient). The connection
	is kept and opened again after a failure; each check takes at most
	kBusTimeout.
*/
bool
UnitManager::_BusNameHasOwner(const std::string& name)
{
	std::lock_guard<std::mutex> locker(fBusLock);
	std::string error;
	if (!fBus.IsOpen() && !fBus.Open(fBusPath, kBusTimeout, &error)) {
		if (fVerbose)
			_Log("system bus: %s", error.c_str());
		return false;
	}
	int owned = fBus.NameHasOwner(name, kBusTimeout, &error);
	if (owned < 0 && fVerbose)
		_Log("NameHasOwner(%s): %s", name.c_str(), error.c_str());
	return owned == 1;
}


// #pragma mark - after the start


void
UnitManager::_MainExited(UnitRuntime* runtime)
{
	_HandleMainExit(runtime);
	{
		std::lock_guard<std::mutex> locker(fLock);
		runtime->exitHandlers--;
	}
	fChanged.notify_all();
}


void
UnitManager::_HandleMainExit(UnitRuntime* runtime)
{
	Unit* unit = runtime->unit;
	const UnitFile& file = unit->file;
	int exitCode, exitSignal;
	{
		std::lock_guard<std::mutex> locker(fLock);
		exitCode = runtime->exitCode;
		exitSignal = runtime->exitSignal;
	}
	if (unit->sandboxed && _KvmStartFailed(runtime, exitCode, exitSignal)) {
		// the one retry of a failed KVM start, with systrap
		bool stopping;
		{
			std::lock_guard<std::mutex> locker(fLock);
			stopping = fQuitting || runtime->stopRequested;
			if (stopping)
				runtime->sandboxRetry.clear();
		}
		if (!stopping) {
			_SetState(runtime, UNIT_STARTING,
				"KVM start failed, retrying with systrap");
			if (!_StartService(runtime)) {
				_Cleanup(runtime);
				_StartOnFailure(runtime);
			}
			return;
		}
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
				= fRuntimes.find(fLoader->Canonical(*iterator));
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
	if (runtime->unit->sandboxed) {
		// The main process is "runsc run": measured, it does not forward
		// SIGTERM, SIGHUP or SIGINT (it exits 255, or ignores SIGINT), so
		// signals go to the service through "runsc kill". SIGKILL also
		// takes runsc and its helpers below.
		if (main > 0 && !exited)
			gvisor_kill(*runtime->unit, fGvisor, signal, wholeGroup);
		if (signal != SIGKILL)
			return;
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
	// the sandbox goes first: it has the runtime directories bound
	if (runtime->unit->sandboxed) {
		gvisor_cleanup(*runtime->unit, fGvisor);
		std::lock_guard<std::mutex> locker(fLock);
		runtime->sandboxSince = 0;
	}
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
		if (runtime->timer != NULL) {
			// disarmed; the service it starts is not stopped by it
			std::lock_guard<std::mutex> locker(fLock);
			runtime->timer->Deactivate();
		}
		if (runtime->socket != NULL) {
			// the sockets close; a running service keeps its copies
			{
				std::lock_guard<std::mutex> locker(fLock);
				runtime->socket->Close();
			}
			_Wake();
		}
		if (runtime->path != NULL) {
			// unwatched; the service it starts is not stopped by it
			std::lock_guard<std::mutex> locker(fLock);
			if (fPathWatcher != NULL)
				runtime->path->Deactivate(*fPathWatcher);
		}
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


// #pragma mark - timers


static bool
socket_by_name(const UnitRuntime* a, const UnitRuntime* b)
{
	return a->unit->name < b->unit->name;
}


/*!	Gives every timer its TimerUnit and every socket unit its SocketUnit,
	and makes the service each starts known: that service, and what it
	pulls in, get a runtime (without a start job when they are not part of
	the boot transaction), so that an elapse or socket activity can start
	them as a unit start does. Accept=yes instances get their runtimes per
	connection.
*/
void
UnitManager::_SetUpTriggers()
{
	std::vector<UnitRuntime*> pending;
	for (std::map<std::string, UnitRuntime*>::iterator iterator
			= fRuntimes.begin(); iterator != fRuntimes.end(); iterator++) {
		Unit* unit = iterator->second->unit;
		if ((unit->IsTimer() || unit->IsSocket() || unit->IsPath())
			&& !unit->provided)
			pending.push_back(iterator->second);
	}

	for (size_t p = 0; p < pending.size(); p++) {
		UnitRuntime* runtime = pending[p];
		std::string serviceName;
		std::string* triggerError;
		std::string error;
		std::vector<std::string> notes;
		if (runtime->unit->IsTimer()) {
			TimerUnit* timer = new TimerUnit;
			runtime->timer = timer;
			fHasTimers = true;
			timer->SetStartup(fStartup);
			if (!timer->Configure(*runtime->unit, "", &error, &notes))
				runtime->timerError = error;
			serviceName = timer->Service();
			triggerError = &runtime->timerError;
		} else if (runtime->unit->IsPath()) {
			PathUnit* path = new PathUnit;
			runtime->path = path;
			if (!path->Configure(*runtime->unit, &error, &notes))
				runtime->pathError = error;
			serviceName = path->Service();
			triggerError = &runtime->pathError;
		} else {
			SocketUnit* socket = new SocketUnit;
			runtime->socket = socket;
			if (!socket->Configure(*runtime->unit, &error, &notes))
				runtime->socketError = error;
			serviceName = socket->Service();
			triggerError = &runtime->socketError;
		}
		for (size_t i = 0; i < notes.size(); i++)
			_Log("%s", notes[i].c_str());
		runtime->notes = notes;

		Unit* service = fLoader->Load(serviceName);
		if (service == NULL || !service->found || service->masked) {
			if (triggerError->empty()) {
				*triggerError = "service " + serviceName
					+ (service != NULL && service->masked ? " is masked"
						: " cannot be loaded");
			}
			continue;
		}
		if (runtime->socket != NULL) {
			if (service->provided) {
				// nothing would take the activity: it would trigger again
				// and again
				if (triggerError->empty()) {
					*triggerError = "service " + service->name
						+ " is provided, not started by the launch_daemon";
				}
				continue;
			}
			if (runtime->socket->Accept())
				continue;
			fSocketsOf[service->name].push_back(runtime);
		} else if (runtime->path != NULL)
			fPathsOf[service->name].push_back(runtime);
		else
			fTimersOf[service->name].push_back(runtime);

		if (fTriggerUnits.find(service->name) == fTriggerUnits.end()) {
			std::vector<std::string> log;
			std::vector<Unit*> closure = fLoader->Transaction(service->name,
				&log);
			std::vector<std::string>& names = fTriggerUnits[service->name];
			for (size_t i = 0; i < closure.size(); i++) {
				Unit* unit = closure[i];
				names.push_back(unit->name);
				if (fRuntimes.find(unit->name) != fRuntimes.end())
					continue;
				UnitRuntime* added = new UnitRuntime;
				added->unit = unit;
				if (unit->provided)
					added->state = UNIT_PROVIDED;
				fRuntimes[unit->name] = added;
				if ((unit->IsTimer() || unit->IsSocket() || unit->IsPath())
					&& !unit->provided)
					pending.push_back(added);
			}
			fTriggerOrdering[service->name] = fLoader->Ordering(closure, &log);
			for (size_t i = 0; i < log.size(); i++) {
				if (fVerbose || log[i].find("cycle") != std::string::npos) {
					_Log("%s: %s", runtime->unit->name.c_str(),
						log[i].c_str());
				}
			}
		}
		if (runtime->socket != NULL || runtime->path != NULL) {
			std::map<std::string, UnitRuntime*>::iterator found
				= fRuntimes.find(service->name);
			if (found != fRuntimes.end()) {
				if (runtime->socket != NULL)
					runtime->socketService = found->second;
				else
					runtime->pathService = found->second;
			}
		}
	}

	// one inotify instance watches the paths of every path unit
	bool hasPaths = false;
	for (std::map<std::string, UnitRuntime*>::iterator iterator
			= fRuntimes.begin(); iterator != fRuntimes.end(); iterator++) {
		if (iterator->second->path != NULL)
			hasPaths = true;
	}
	if (hasPaths) {
		fPathWatcher = new PathWatcher;
		if (!fPathWatcher->Init(&fPathWatcherError)) {
			_Log("path units: %s", fPathWatcherError.c_str());
			delete fPathWatcher;
			fPathWatcher = NULL;
		}
	}

	// descriptors are passed ordered by socket unit name
	for (std::map<std::string, std::vector<UnitRuntime*> >::iterator iterator
			= fSocketsOf.begin(); iterator != fSocketsOf.end(); iterator++) {
		std::sort(iterator->second.begin(), iterator->second.end(),
			socket_by_name);
	}

	if (!fHasTimers)
		return;
	fTimerMonotonic = timerfd_create(CLOCK_BOOTTIME,
		TFD_NONBLOCK | TFD_CLOEXEC);
	fTimerRealtime = timerfd_create(CLOCK_REALTIME,
		TFD_NONBLOCK | TFD_CLOEXEC);
	if (fTimerMonotonic < 0 || fTimerRealtime < 0)
		_Log("timerfd: %s; timers are checked once a second", strerror(errno));
	// a changed /etc/localtime changes local calendar times
	fZoneWatch = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	if (fZoneWatch >= 0 && inotify_add_watch(fZoneWatch, "/etc",
			IN_CREATE | IN_MOVED_TO | IN_CLOSE_WRITE | IN_DELETE) < 0) {
		close(fZoneWatch);
		fZoneWatch = -1;
	}
}


void
UnitManager::_StartTimer(UnitRuntime* runtime)
{
	_SetState(runtime, UNIT_STARTING);
	std::string error;
	{
		std::lock_guard<std::mutex> locker(fLock);
		if (runtime->timer == NULL)
			error = "the timer was not set up";
		else if (!runtime->timerError.empty())
			error = runtime->timerError;
		else
			runtime->timer->Activate(TimerClock::Now());
	}
	if (!error.empty()) {
		_SetState(runtime, UNIT_FAILED, error);
		_StartOnFailure(runtime);
		return;
	}
	_SetState(runtime, UNIT_ACTIVE);
	_Wake();
}


/*!	Run by the monitor thread on each turn: computes the active timers'
	next elapses, triggers the due ones and arms the two timerfds for
	the earliest. The TimerUnits are only touched under the lock; the
	services start in threads of their own, as a start blocks.
*/
void
UnitManager::_UpdateTimers()
{
	if (!fHasTimers)
		return;

	struct Change {
		UnitRuntime*	runtime;
		UnitState		state;
		std::string		reason;
	};
	std::vector<Change> changes;
	std::vector<UnitRuntime*> starts;
	bool statusChanged = false;
	int64_t monotonic = -1;
	int64_t realtime = -1;
	TimerClock now = TimerClock::Now();

	{
		std::lock_guard<std::mutex> locker(fLock);

		// A wall clock step the timerfd did not report (no timerfd):
		// the difference of the two clocks moved.
		int64_t offset = now.realtime - now.boottime;
		bool stepped = fClockOffset != kNotArmed
			&& (offset - fClockOffset > 1000000
				|| fClockOffset - offset > 1000000);
		fClockOffset = offset;

		for (std::map<std::string, UnitRuntime*>::iterator iterator
				= fRuntimes.begin(); iterator != fRuntimes.end() && !fQuitting;
				iterator++) {
			UnitRuntime* runtime = iterator->second;
			TimerUnit* timer = runtime->timer;
			if (timer == NULL || runtime->state != UNIT_ACTIVE
				|| !timer->Active())
				continue;
			if (stepped)
				timer->ClockChanged(now);
			timer->Update(now);

			if (timer->Due(now)) {
				statusChanged = true;
				if (!timer->Trigger(now)) {
					timer->Deactivate();
					Change change = { runtime, UNIT_FAILED,
						"trigger limit hit" };
					changes.push_back(change);
					continue;
				}

				std::map<std::string, UnitRuntime*>::iterator found
					= fRuntimes.find(fLoader->Canonical(timer->Service()));
				UnitRuntime* service = found != fRuntimes.end()
					? found->second : NULL;
				if (service == NULL || service->state == UNIT_PROVIDED) {
					if (fVerbose) {
						_Log("%s: elapsed, %s is not started by us",
							runtime->unit->name.c_str(),
							timer->Service().c_str());
					}
				} else if (service->state == UNIT_STARTING
					|| service->state == UNIT_ACTIVE
					|| service->state == UNIT_STOPPING
					|| service->inStart || service->triggerPending) {
					if (fVerbose) {
						_Log("%s: elapsed, %s is already %s",
							runtime->unit->name.c_str(),
							service->unit->name.c_str(),
							unit_state_name(service->state));
					}
				} else {
					if (fVerbose) {
						_Log("%s: elapsed, starting %s",
							runtime->unit->name.c_str(),
							service->unit->name.c_str());
					}
					service->triggerPending = true;
					starts.push_back(service);
				}

				timer->Update(now);
				if (!timer->HasFurtherElapse()) {
					Change change = { runtime, UNIT_ACTIVE, "elapsed" };
					if (!timer->RemainAfterElapse()) {
						timer->Deactivate();
						change.state = UNIT_INACTIVE;
					}
					changes.push_back(change);
				}
			}

			if (timer->NextMonotonic() >= 0 && (monotonic < 0
					|| timer->NextMonotonic() < monotonic))
				monotonic = timer->NextMonotonic();
			if (timer->NextRealtime() >= 0 && (realtime < 0
					|| timer->NextRealtime() < realtime))
				realtime = timer->NextRealtime();
		}
	}

	_ArmTimers(monotonic, realtime);

	for (size_t i = 0; i < changes.size(); i++)
		_SetState(changes[i].runtime, changes[i].state, changes[i].reason);
	for (size_t i = 0; i < starts.size(); i++)
		std::thread(&UnitManager::_TriggerService, this, starts[i]).detach();
	if (statusChanged)
		_WriteStatus();
}


static void
set_timer(int fd, int64_t microseconds, int flags)
{
	struct itimerspec value;
	memset(&value, 0, sizeof(value));
	if (microseconds >= 0) {
		value.it_value.tv_sec = microseconds / 1000000;
		value.it_value.tv_nsec = microseconds % 1000000 * 1000;
		if (value.it_value.tv_sec == 0 && value.it_value.tv_nsec == 0)
			value.it_value.tv_nsec = 1;
				// zero would disarm it
	}
	timerfd_settime(fd, flags, &value, NULL);
}


/*!	Arms the CLOCK_BOOTTIME timerfd for the earliest monotonic elapse and
	the CLOCK_REALTIME one for the earliest calendar elapse (or far ahead).
	The latter has TFD_TIMER_CANCEL_ON_SET, so a step of the wall clock
	wakes the monitor (timerfd_create(2)).
*/
void
UnitManager::_ArmTimers(int64_t monotonic, int64_t realtime)
{
	if (fTimerMonotonic >= 0 && monotonic != fArmedMonotonic) {
		set_timer(fTimerMonotonic, monotonic, TFD_TIMER_ABSTIME);
		fArmedMonotonic = monotonic;
	}
	if (fTimerRealtime >= 0 && realtime != fArmedRealtime) {
		set_timer(fTimerRealtime, realtime >= 0 ? realtime : kFarFuture,
			TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET);
		fArmedRealtime = realtime;
	}
}


void
UnitManager::_HandleTimerEvents(bool monotonic, bool realtime, bool zone)
{
	bool changed = false;
	uint64_t expirations;
	if (monotonic) {
		if (read(fTimerMonotonic, &expirations, sizeof(expirations)) < 0) {
			// nothing pending
		}
		fArmedMonotonic = kNotArmed;
	}
	if (realtime) {
		if (read(fTimerRealtime, &expirations, sizeof(expirations)) < 0
			&& errno == ECANCELED) {
			changed = true;
			if (fVerbose)
				_Log("the wall clock changed");
		}
		fArmedRealtime = kNotArmed;
	}
	if (zone) {
		char buffer[4096]
			__attribute__((aligned(__alignof__(struct inotify_event))));
		ssize_t length;
		while ((length = read(fZoneWatch, buffer, sizeof(buffer))) > 0) {
			for (ssize_t offset = 0; offset < length;) {
				const struct inotify_event* event
					= (const struct inotify_event*)(buffer + offset);
				if (event->len > 0 && strcmp(event->name, "localtime") == 0)
					changed = true;
				offset += sizeof(struct inotify_event) + event->len;
			}
		}
		if (changed && fVerbose)
			_Log("the time zone changed");
	}
	if (!changed)
		return;

	TimerClock now = TimerClock::Now();
	std::lock_guard<std::mutex> locker(fLock);
	for (std::map<std::string, UnitRuntime*>::iterator iterator
			= fRuntimes.begin(); iterator != fRuntimes.end(); iterator++) {
		if (iterator->second->timer != NULL)
			iterator->second->timer->ClockChanged(now);
	}
}


/*!	A timer elapsed for \a service: starts it as a unit start does, after
	the units it pulls in. Those of the boot transaction are left to
	their start jobs and waited for; the others are started here once,
	in their order.
*/
void
UnitManager::_TriggerService(UnitRuntime* service)
{
	const std::string name = service->unit->name;
	{
		std::lock_guard<std::mutex> locker(fLock);
		int64_t now = TimerClock::Now().boottime;
		std::map<std::string, std::vector<UnitRuntime*> >::iterator timers
			= fTimersOf.find(name);
		for (size_t i = 0; timers != fTimersOf.end()
				&& i < timers->second.size(); i++) {
			if (timers->second[i]->timer != NULL)
				timers->second[i]->timer->ServiceStarted(now);
		}
	}

	std::vector<std::string> names;
	std::map<std::string, std::vector<std::string> >::const_iterator closure
		= fTriggerUnits.find(name);
	if (closure != fTriggerUnits.end())
		names = closure->second;
	else
		names.push_back(name);
	std::map<std::string, std::set<std::string> > ordering;
	std::map<std::string, std::map<std::string, std::set<std::string> > >
		::const_iterator found = fTriggerOrdering.find(name);
	if (found != fTriggerOrdering.end())
		ordering = found->second;

	_StartInOrder(service, names, ordering, false);

	{
		std::lock_guard<std::mutex> locker(fLock);
		service->triggerPending = false;
		// the start is done: path units check their state conditions
		// again once the service is no longer active
		std::map<std::string, std::vector<UnitRuntime*> >::iterator paths
			= fPathsOf.find(name);
		for (size_t i = 0; paths != fPathsOf.end()
				&& i < paths->second.size(); i++)
			paths->second[i]->pathCheck = true;
	}
	_Wake();
}


/*!	Starts \a target after the units it pulls in (\a names, ordered by
	\a ordering). Units with a start job of the boot transaction that has
	not run, and units being started, are waited for. A trigger
	(\a explicitStart false) starts the others that never ran and the
	target unless it is active or stopping; unitctl also starts again
	those that stopped or failed, and clears a finished stop.
*/
void
UnitManager::_StartInOrder(UnitRuntime* target,
	const std::vector<std::string>& names,
	std::map<std::string, std::set<std::string> > ordering,
	bool explicitStart)
{
	std::set<std::string> done;
	bool quitting = false;
	while (done.size() < names.size() && !quitting) {
		// the first unit whose units to start after are done
		std::string next;
		for (size_t i = 0; i < names.size() && next.empty(); i++) {
			if (done.find(names[i]) != done.end())
				continue;
			const std::set<std::string>& waits = ordering[names[i]];
			bool ready = true;
			for (std::set<std::string>::const_iterator wait = waits.begin();
					wait != waits.end(); wait++) {
				if (done.find(*wait) == done.end()) {
					ready = false;
					break;
				}
			}
			if (ready)
				next = names[i];
		}
		if (next.empty())
			break;
		done.insert(next);

		UnitRuntime* runtime = NULL;
		bool start = false;
		{
			std::unique_lock<std::mutex> locker(fLock);
			std::map<std::string, UnitRuntime*>::iterator known
				= fRuntimes.find(next);
			if (known == fRuntimes.end() || known->second->unit->provided
				|| known->second->state == UNIT_PROVIDED)
				continue;
			runtime = known->second;
			while (!fQuitting && ((runtime->hasJob && !runtime->jobDone)
					|| runtime->inStart || runtime->state == UNIT_STARTING
					|| (explicitStart && runtime->state == UNIT_STOPPING)))
				fChanged.wait_for(locker, std::chrono::milliseconds(100));
			quitting = fQuitting;
			if (runtime == target) {
				start = runtime->state != UNIT_ACTIVE
					&& runtime->state != UNIT_STOPPING;
			} else if (explicitStart) {
				start = runtime->state == UNIT_INACTIVE
					|| runtime->state == UNIT_STOPPED
					|| runtime->state == UNIT_FAILED;
			} else
				start = runtime->state == UNIT_INACTIVE && !runtime->hasJob;
			if (start && explicitStart && runtime->exitHandlers == 0)
				runtime->stopRequested = false;
		}
		if (start && !quitting)
			StartUnit(runtime);
	}
}


// #pragma mark - sockets


/*!	Opens the socket unit's sockets; a bind failure fails it. */
void
UnitManager::_StartSocket(UnitRuntime* runtime)
{
	_SetState(runtime, UNIT_STARTING);
	std::string error;
	std::vector<std::string> notes;
	{
		std::lock_guard<std::mutex> locker(fLock);
		if (runtime->socket == NULL)
			error = "the socket unit was not set up";
		else if (!runtime->socketError.empty())
			error = runtime->socketError;
		else if (!runtime->socket->Open(&error, &notes) && error.empty())
			error = "the sockets cannot be opened";
	}
	for (size_t i = 0; i < notes.size(); i++)
		_Log("%s", notes[i].c_str());
	if (!error.empty()) {
		_SetState(runtime, UNIT_FAILED, error);
		_StartOnFailure(runtime);
		return;
	}
	_SetState(runtime, UNIT_ACTIVE);
	_Wake();
}


/*!	Whether the monitor thread watches the active socket unit  runtime:
	Accept=yes ones always, Accept=no ones while their service is neither
	starting, active nor stopping. Called with the lock held.
*/
bool
UnitManager::_SocketWatched(const UnitRuntime* runtime) const
{
	if (runtime->socket == NULL || runtime->state != UNIT_ACTIVE
		|| !runtime->socket->IsOpen())
		return false;
	if (runtime->socket->Accept())
		return true;
	const UnitRuntime* service = runtime->socketService;
	if (service == NULL || service->state == UNIT_PROVIDED)
		return false;
	return service->state != UNIT_STARTING && service->state != UNIT_ACTIVE
		&& service->state != UNIT_STOPPING && !service->inStart
		&& !service->triggerPending;
}


/*!	Accept=no: activity on \a fd starts the service. */
void
UnitManager::_SocketActivity(UnitRuntime* runtime, int fd)
{
	UnitRuntime* service = NULL;
	bool limited = false;
	{
		std::lock_guard<std::mutex> locker(fLock);
		if (fQuitting || !_SocketWatched(runtime)
			|| !runtime->socket->Owns(fd))
			return;
		if (!runtime->socket->Trigger(TimerClock::Now().boottime)) {
			runtime->socket->Close();
			limited = true;
		} else {
			service = runtime->socketService;
			service->triggerPending = true;
		}
	}
	if (limited) {
		_SetState(runtime, UNIT_FAILED, "trigger limit hit");
		_StartOnFailure(runtime);
		return;
	}
	if (fVerbose) {
		_Log("%s: activity, starting %s", runtime->unit->name.c_str(),
			service->unit->name.c_str());
	}
	std::thread(&UnitManager::_TriggerService, this, service).detach();
}


/*!	Accept=yes: every pending connection of \a fd starts an instance of
	the template service, within MaxConnections= and the trigger limit.
*/
void
UnitManager::_AcceptConnections(UnitRuntime* runtime, int fd)
{
	while (true) {
		SocketConnection connection;
		SocketUnit::AcceptResult result;
		UnitRuntime* instance = NULL;
		std::string problem;
		{
			std::lock_guard<std::mutex> locker(fLock);
			if (fQuitting || !_SocketWatched(runtime)
				|| !runtime->socket->Owns(fd))
				return;
			result = runtime->socket->AcceptConnection(fd,
				TimerClock::Now().boottime, connection);
			if (result == SocketUnit::ACCEPT_LIMIT)
				runtime->socket->Close();
			else if (result == SocketUnit::ACCEPT_INSTANCE) {
				Unit* unit = fLoader->Load(connection.instance);
				if (unit == NULL || !unit->found || unit->masked)
					problem = connection.instance + " cannot be loaded";
				else if (unit->provided)
					problem = unit->name + " is provided";
				else if (fRuntimes.find(unit->name) != fRuntimes.end())
					problem = unit->name + " exists already";
				if (!problem.empty()) {
					close(connection.fd);
					runtime->socket->ConnectionClosed();
				} else {
					instance = new UnitRuntime;
					instance->unit = unit;
					instance->acceptedBy = runtime;
					instance->connectionFd = connection.fd;
					instance->remoteAddress = connection.remoteAddress;
					instance->remotePort = connection.remotePort;
					fRuntimes[unit->name] = instance;
				}
			}
		}

		switch (result) {
			case SocketUnit::ACCEPT_NONE:
				return;
			case SocketUnit::ACCEPT_LIMIT:
				_SetState(runtime, UNIT_FAILED, "trigger limit hit");
				_StartOnFailure(runtime);
				return;
			case SocketUnit::ACCEPT_REFUSED:
				if (fVerbose) {
					_Log("%s: MaxConnections=%d reached, connection closed",
						runtime->unit->name.c_str(),
						runtime->socket->MaxConnections());
				}
				continue;
			case SocketUnit::ACCEPT_INSTANCE:
				break;
		}
		if (instance == NULL) {
			_Log("%s: connection closed: %s", runtime->unit->name.c_str(),
				problem.c_str());
			continue;
		}
		if (fVerbose) {
			_Log("%s: connection, starting %s", runtime->unit->name.c_str(),
				instance->unit->name.c_str());
		}
		std::thread(&UnitManager::_RunInstance, this, instance).detach();
	}
}


/*!	Starts an Accept=yes instance and, once it stopped, removes its
	runtime (the monitor thread deletes it). At shutdown StopAll() stops
	it instead and it stays until the manager is deleted.
*/
void
UnitManager::_RunInstance(UnitRuntime* instance)
{
	StartUnit(instance);
	{
		// the main process has its copy: the connection closes when it
		// does
		std::lock_guard<std::mutex> locker(fLock);
		if (instance->connectionFd >= 0) {
			close(instance->connectionFd);
			instance->connectionFd = -1;
		}
	}
	_WriteStatus();

	{
		std::unique_lock<std::mutex> locker(fLock);
		while (!fQuitting && (instance->inStart || instance->exitHandlers > 0
				|| instance->state == UNIT_STARTING
				|| instance->state == UNIT_ACTIVE
				|| instance->state == UNIT_STOPPING))
			fChanged.wait_for(locker, std::chrono::milliseconds(100));
		if (fQuitting)
			return;

		fRuntimes.erase(instance->unit->name);
		std::vector<UnitRuntime*>::iterator found = std::find(
			fStartOrder.begin(), fStartOrder.end(), instance);
		if (found != fStartOrder.end())
			fStartOrder.erase(found);
		if (instance->acceptedBy->socket != NULL)
			instance->acceptedBy->socket->ConnectionClosed();
		fRetired.push_back(instance);
	}
	if (fVerbose)
		_Log("%s: removed", instance->unit->name.c_str());
	_WriteStatus();
	_Wake();
}


/*!	Whether \a service gets descriptors from socket units. */
bool
UnitManager::_HasSockets(const UnitRuntime* service) const
{
	return service->acceptedBy != NULL
		|| fSocketsOf.find(service->unit->name) != fSocketsOf.end();
}


/*!	Copies (close-on-exec, to be closed after the spawn) of the
	descriptors \a service's main process gets: an Accept=yes instance its
	connection, any other service the sockets of its active socket units,
	by socket unit name and Listen*= order.
*/
void
UnitManager::_SocketDescriptors(UnitRuntime* service, std::vector<int>& fds,
	std::vector<std::string>& names)
{
	fds.clear();
	names.clear();
	std::lock_guard<std::mutex> locker(fLock);
	std::vector<int> original;
	if (service->acceptedBy != NULL) {
		if (service->connectionFd >= 0 && service->acceptedBy->socket != NULL) {
			original.push_back(service->connectionFd);
			names.push_back(service->acceptedBy->socket->DescriptorName());
		}
	} else {
		std::map<std::string, std::vector<UnitRuntime*> >::const_iterator
			found = fSocketsOf.find(service->unit->name);
		if (found == fSocketsOf.end())
			return;
		std::vector<const SocketUnit*> sockets;
		for (size_t i = 0; i < found->second.size(); i++) {
			const UnitRuntime* socket = found->second[i];
			if (socket->state == UNIT_ACTIVE && socket->socket != NULL)
				sockets.push_back(socket->socket);
		}
		collect_descriptors(sockets, original, names);
	}
	for (size_t i = 0; i < original.size(); i++) {
		int copy = fcntl(original[i], F_DUPFD_CLOEXEC, 3);
		if (copy < 0) {
			_Log("%s: descriptor %zu not passed: %s",
				service->unit->name.c_str(), i, strerror(errno));
			for (size_t j = 0; j < fds.size(); j++)
				close(fds[j]);
			fds.clear();
			names.clear();
			return;
		}
		fds.push_back(copy);
	}
}


// #pragma mark - paths


/*!	Watches the path unit's paths (MakeDirectory= first); the monitor
	thread then checks its state conditions.
*/
void
UnitManager::_StartPath(UnitRuntime* runtime)
{
	_SetState(runtime, UNIT_STARTING);
	std::string error;
	{
		std::lock_guard<std::mutex> locker(fLock);
		if (runtime->path == NULL)
			error = "the path unit was not set up";
		else if (!runtime->pathError.empty())
			error = runtime->pathError;
		else if (fPathWatcher == NULL)
			error = "no inotify instance: " + fPathWatcherError;
		else if (!runtime->path->Activate(*fPathWatcher, &error)
			&& error.empty())
			error = "the paths cannot be watched";
	}
	if (!error.empty()) {
		_SetState(runtime, UNIT_FAILED, error);
		_StartOnFailure(runtime);
		return;
	}
	_SetState(runtime, UNIT_ACTIVE);
	{
		std::lock_guard<std::mutex> locker(fLock);
		runtime->pathCheck = true;
	}
	_Wake();
}


/*!	Whether \a service is starting, active or stopping, or a trigger is
	starting it. Called with the lock held.
*/
bool
UnitManager::_ServiceBusy(const UnitRuntime* service) const
{
	return service->state == UNIT_STARTING || service->state == UNIT_ACTIVE
		|| service->state == UNIT_STOPPING || service->inStart
		|| service->triggerPending;
}


/*!	A condition of the path unit \a runtime fired: its service is to be
	started (added to \a starts), unless it is starting or active already;
	beyond the trigger limit the path unit is to fail (\a limited). Called
	with the lock held.
*/
void
UnitManager::_FirePath(UnitRuntime* runtime, std::vector<UnitRuntime*>& starts,
	std::vector<UnitRuntime*>& limited)
{
	PathUnit* path = runtime->path;
	UnitRuntime* service = runtime->pathService;
	if (service == NULL || service->state == UNIT_PROVIDED) {
		if (fVerbose) {
			_Log("%s: %s, %s is not started by us",
				runtime->unit->name.c_str(), path->Fired().c_str(),
				path->Service().c_str());
		}
		return;
	}
	if (_ServiceBusy(service))
		return;
	if (!path->Trigger(TimerClock::Now().boottime)) {
		if (fPathWatcher != NULL)
			path->Deactivate(*fPathWatcher);
		limited.push_back(runtime);
		return;
	}
	if (fVerbose) {
		_Log("%s: %s, starting %s", runtime->unit->name.c_str(),
			path->Fired().c_str(), service->unit->name.c_str());
	}
	service->triggerPending = true;
	starts.push_back(service);
}


/*!	Run by the monitor thread on each turn: hands the inotify events (when
	\a readable) to the active path units, checks the state conditions of
	those marked for it whose service is idle, and starts the services of
	the conditions that fired.
*/
void
UnitManager::_HandlePaths(bool readable)
{
	if (fPathWatcher == NULL)
		return;

	std::vector<UnitRuntime*> starts;
	std::vector<UnitRuntime*> limited;
	std::vector<std::string> problems;
	bool overflow = false;
	{
		std::lock_guard<std::mutex> locker(fLock);
		if (fQuitting)
			return;
		std::vector<PathUnit*> units;
		std::map<PathUnit*, UnitRuntime*> runtimes;
		for (std::map<std::string, UnitRuntime*>::iterator iterator
				= fRuntimes.begin(); iterator != fRuntimes.end(); iterator++) {
			UnitRuntime* runtime = iterator->second;
			if (runtime->path == NULL || runtime->state != UNIT_ACTIVE
				|| !runtime->path->Active())
				continue;
			units.push_back(runtime->path);
			runtimes[runtime->path] = runtime;
		}

		std::set<PathUnit*> fired;
		if (readable)
			dispatch_path_events(*fPathWatcher, units, fired, &overflow);

		for (size_t i = 0; i < units.size(); i++) {
			UnitRuntime* runtime = runtimes[units[i]];
			if (!runtime->pathCheck)
				continue;
			if (runtime->pathService != NULL
				&& runtime->pathService->state != UNIT_PROVIDED
				&& _ServiceBusy(runtime->pathService))
				continue;
					// checked once it is done
			runtime->pathCheck = false;
			if (units[i]->StateHolds())
				fired.insert(units[i]);
		}

		for (size_t i = 0; i < units.size(); i++) {
			std::string problem = units[i]->TakeWatchError();
			if (!problem.empty())
				problems.push_back(units[i]->Name() + ": " + problem);
			if (fired.find(units[i]) != fired.end())
				_FirePath(runtimes[units[i]], starts, limited);
		}
	}

	if (overflow)
		_Log("inotify queue overflow: every path unit checked again");
	for (size_t i = 0; i < problems.size(); i++)
		_Log("%s", problems[i].c_str());
	for (size_t i = 0; i < limited.size(); i++) {
		_SetState(limited[i], UNIT_FAILED, "trigger limit hit");
		_StartOnFailure(limited[i]);
	}
	for (size_t i = 0; i < starts.size(); i++)
		std::thread(&UnitManager::_TriggerService, this, starts[i]).detach();
}


// #pragma mark - unitctl


/*!	The control socket (docs/koan/LAUNCH-DAEMON-TRIGGERS.md, "unitctl"):
	mode 0600, the launch_daemon's (root's); commands that change units
	are refused to other users.
*/
void
UnitManager::_StartControl()
{
	std::string error;
	fControl.SetPrivilegedUser(0);
	if (!fControl.Listen(kControlSocketPath, 0600, &error)
		|| !fControl.Start(
			[this](const ControlRequest& request, const ControlPeer& peer) {
				return _HandleControl(request, peer);
			}, &error)) {
		_Log("control socket: %s; unitctl cannot reach the launch_daemon",
			error.c_str());
	}
}


ControlReply
UnitManager::_HandleControl(const ControlRequest& request,
	const ControlPeer& peer)
{
	if (control_command_changes_units(request.command)) {
		_Log("unitctl (pid %d): %s%s%s%s", (int)peer.pid,
			control_command_name(request.command),
			request.unit.empty() ? "" : " ", request.unit.c_str(),
			request.noBlock ? " (no-block)" : "");
	}
	{
		std::lock_guard<std::mutex> locker(fLock);
		if (fQuitting)
			return ControlReply::Error("the launch_daemon is shutting down");
	}

	switch (request.command) {
		case CONTROL_LIST:
			return _ControlList();
		case CONTROL_STATUS:
			return _ControlStatus(request.unit);
		case CONTROL_START:
			return _ControlStart(request.unit, request.noBlock);
		case CONTROL_STOP:
			return _ControlStop(request.unit, request.noBlock);
		case CONTROL_RESTART:
			return _ControlRestart(request.unit, request.noBlock);
		case CONTROL_RELOAD:
			return _ControlReload(request.unit, request.noBlock);
		case CONTROL_DAEMON_RELOAD:
		{
			std::string message;
			if (DaemonReload(&message))
				return ControlReply::Ok(message);
			return ControlReply::Error(message);
		}
		case CONTROL_SECURITY_STATUS:
			return _ControlSecurityStatus();
		case CONTROL_SECURITY_LIST:
			return _ControlSecurityList();
		case CONTROL_SC_SERVICE:
			return _ControlSandboxService(request.unit);
		case CONTROL_INVALID:
			break;
	}
	return ControlReply::Error("unknown command");
}


/*!	The state shown for \a runtime: "reloading" while a reload of the
	active unit runs. Called with the lock held.
*/
const char*
UnitManager::_StateName(const UnitRuntime* runtime) const
{
	if (runtime->reloading && runtime->state == UNIT_ACTIVE)
		return "reloading";
	return unit_state_name(runtime->state);
}


static std::string
without_unit_prefix(const std::string& line, const std::string& name)
{
	std::string prefix = name + ": ";
	if (line.compare(0, prefix.size(), prefix) == 0)
		return line.substr(prefix.size());
	return line;
}


/*!	What status reports of \a runtime. Called with the lock held;
	\a monotonic is CLOCK_MONOTONIC now, \a clock the timers' clocks now.
*/
UnitStatus
UnitManager::_Status(const UnitRuntime* runtime, int64_t monotonic,
	const TimerClock& clock) const
{
	const Unit* unit = runtime->unit;
	UnitStatus status;
	status.name = unit->name;
	status.state = _StateName(runtime);
	if (runtime->mainPid > 0 && !runtime->mainExited)
		status.mainPid = runtime->mainPid;
	if (runtime->stateSince > 0)
		status.since = clock.realtime - (monotonic - runtime->stateSince);
	status.reason = runtime->reason;
	if (runtime->timer != NULL && runtime->state == UNIT_ACTIVE)
		status.nextElapse = runtime->timer->NextElapse(clock);
	status.fragmentPath = unit->fragmentPath;
	status.triggers = unit->triggers;

	if (unit->IsService() && unit->sandboxed) {
		status.securityRunning = _SandboxRunning(runtime);
		status.securityMode = sandbox_mode_name(status.securityRunning
			? runtime->sandboxMode : _ChooseSandbox().mode);
		std::vector<std::string> lines = gvisor_unmapped_keys(*unit);
		for (size_t i = 0; i < lines.size(); i++) {
			if (lines[i].find("not applied") != std::string::npos) {
				status.notApplied.push_back(
					without_unit_prefix(lines[i], unit->name));
			}
		}
	} else
		status.notApplied = unapplied_keys(*unit);
	for (size_t i = 0; i < runtime->notes.size(); i++) {
		status.notApplied.push_back(
			without_unit_prefix(runtime->notes[i], unit->name));
	}
	return status;
}


ControlReply
UnitManager::_ControlList()
{
	ControlReply reply = ControlReply::Ok("");
	std::lock_guard<std::mutex> locker(fLock);
	int64_t monotonic = monotonic_microseconds();
	TimerClock clock = TimerClock::Now();
	for (std::map<std::string, UnitRuntime*>::const_iterator iterator
			= fRuntimes.begin(); iterator != fRuntimes.end(); iterator++) {
		const UnitRuntime* runtime = iterator->second;
		UnitStatus status;
		status.name = iterator->first;
		status.state = _StateName(runtime);
		if (runtime->mainPid > 0 && !runtime->mainExited)
			status.mainPid = runtime->mainPid;
		if (runtime->stateSince > 0)
			status.since = clock.realtime - (monotonic - runtime->stateSince);
		reply.units.push_back(status);
	}
	return reply;
}


ControlReply
UnitManager::_ControlStatus(const std::string& name)
{
	std::lock_guard<std::mutex> locker(fLock);
	int64_t monotonic = monotonic_microseconds();
	TimerClock clock = TimerClock::Now();
	std::map<std::string, UnitRuntime*>::const_iterator found
		= fRuntimes.find(fLoader->Canonical(name));
	if (found == fRuntimes.end())
		found = fRuntimes.find(name);
	ControlReply reply = ControlReply::Ok("");
	if (found != fRuntimes.end()) {
		reply.units.push_back(_Status(found->second, monotonic, clock));
		return reply;
	}

	// not part of the boot, nor started since: its file tells the rest
	Unit* unit = fLoader->Load(name);
	if (unit == NULL || (!unit->found && !unit->masked)) {
		if (unit != NULL)
			fLoader->Forget(name);
		return ControlReply::Error("unit " + name + " not found");
	}
	UnitStatus status;
	status.name = unit->name;
	status.state = unit->provided ? unit_state_name(UNIT_PROVIDED)
		: unit_state_name(UNIT_INACTIVE);
	if (unit->masked)
		status.reason = "masked";
	status.fragmentPath = unit->fragmentPath;
	status.triggers = unit->triggers;
	status.notApplied = unapplied_keys(*unit);
	if (unit->sandboxed && unit->IsService())
		status.securityMode = sandbox_mode_name(_ChooseSandbox().mode);
	reply.units.push_back(status);
	return reply;
}


/*!	unitctl security status: the machine, and the running [Sandboxed]
	units per mode. */
ControlReply
UnitManager::_ControlSecurityStatus()
{
	ControlReply reply = ControlReply::Ok("");
	SecurityStatus& machine = reply.machine;
	machine.known = true;
	machine.runscVersion = gvisor_version(fGvisor);
		// runs runsc: not under the lock
	SandboxChoice choice = _ChooseSandbox();
	machine.runsc = choice.runsc;
	machine.kvm = kvm_usable(kKvmDevice, &machine.kvmProblem);
	machine.mode = sandbox_mode_name(choice.mode);

	static const SandboxMode kModes[] = { SANDBOX_GVISOR_KVM,
		SANDBOX_GVISOR_SYSTRAP };
	std::lock_guard<std::mutex> locker(fLock);
	for (size_t m = 0; m < sizeof(kModes) / sizeof(kModes[0]); m++) {
		int count = 0;
		for (std::map<std::string, UnitRuntime*>::const_iterator iterator
				= fRuntimes.begin(); iterator != fRuntimes.end(); iterator++) {
			if (_SandboxRunning(iterator->second)
				&& iterator->second->sandboxMode == kModes[m])
				count++;
		}
		machine.running.push_back(std::make_pair(
			std::string(sandbox_mode_name(kModes[m])), count));
	}
	return reply;
}


/*!	unitctl security list: the running [Sandboxed] units. */
ControlReply
UnitManager::_ControlSecurityList()
{
	ControlReply reply = ControlReply::Ok("");
	std::lock_guard<std::mutex> locker(fLock);
	int64_t monotonic = monotonic_microseconds();
	int64_t realtime = TimerClock::Now().realtime;
	for (std::map<std::string, UnitRuntime*>::const_iterator iterator
			= fRuntimes.begin(); iterator != fRuntimes.end(); iterator++) {
		if (_SandboxRunning(iterator->second)) {
			reply.sandboxes.push_back(_SandboxStatus(iterator->second,
				monotonic, realtime));
		}
	}
	return reply;
}


/*!	unitctl sc-service: one unit's sandbox. */
ControlReply
UnitManager::_ControlSandboxService(const std::string& name)
{
	std::lock_guard<std::mutex> locker(fLock);
	int64_t monotonic = monotonic_microseconds();
	int64_t realtime = TimerClock::Now().realtime;
	ControlReply reply = ControlReply::Ok("");
	std::map<std::string, UnitRuntime*>::const_iterator found
		= fRuntimes.find(fLoader->Canonical(name));
	if (found == fRuntimes.end())
		found = fRuntimes.find(name);
	if (found != fRuntimes.end()) {
		reply.sandboxes.push_back(_SandboxStatus(found->second, monotonic,
			realtime));
		return reply;
	}

	// not part of the boot, nor started since
	Unit* unit = fLoader->Load(name);
	if (unit == NULL || (!unit->found && !unit->masked)) {
		if (unit != NULL)
			fLoader->Forget(name);
		return ControlReply::Error("unit " + name + " not found");
	}
	SandboxStatus status;
	status.name = unit->name;
	status.member = unit->sandboxed;
	status.state = unit->provided ? unit_state_name(UNIT_PROVIDED)
		: unit_state_name(UNIT_INACTIVE);
	if (status.member)
		status.mode = sandbox_mode_name(_ChooseSandbox().mode);
	reply.sandboxes.push_back(status);
	return reply;
}


/*!	Loads \a name and the units it pulls in (as the boot transaction
	does) and gives those without one a runtime. Returns the unit's
	runtime, or NULL with \a error. Called with the lock held.
*/
UnitRuntime*
UnitManager::_PrepareStart(const std::string& name,
	std::vector<std::string>& names,
	std::map<std::string, std::set<std::string> >& ordering,
	std::string& error)
{
	Unit* unit = fLoader->Load(name);
	if (unit == NULL || !unit->found) {
		if (unit != NULL && !unit->masked
			&& fRuntimes.find(unit->name) == fRuntimes.end())
			fLoader->Forget(name);
		if (unit == NULL || !unit->masked) {
			error = "unit " + name + " not found";
			return NULL;
		}
	}
	if (unit->masked) {
		error = "unit " + unit->name + " is masked";
		return NULL;
	}
	if (unit->provided) {
		error = unit->name + " is provided, not started by the "
			"launch_daemon";
		return NULL;
	}

	std::vector<std::string> log;
	std::vector<Unit*> closure = fLoader->Transaction(unit->name, &log);
	ordering = fLoader->Ordering(closure, &log);
	for (size_t i = 0; i < log.size(); i++) {
		if (fVerbose || log[i].find("cycle") != std::string::npos)
			_Log("%s: %s", unit->name.c_str(), log[i].c_str());
	}
	names.clear();
	for (size_t i = 0; i < closure.size(); i++) {
		Unit* member = closure[i];
		names.push_back(member->name);
		std::map<std::string, UnitRuntime*>::iterator known
			= fRuntimes.find(member->name);
		if (known == fRuntimes.end()) {
			UnitRuntime* added = new UnitRuntime;
			added->unit = member;
			if (member->provided)
				added->state = UNIT_PROVIDED;
			fRuntimes[member->name] = added;
		} else if (known->second->state == UNIT_PROVIDED
			&& !member->provided && known->second->unit != member) {
			// provided before a daemon-reload, not any more
			known->second->state = UNIT_INACTIVE;
			known->second->nextUnit = member;
		}
	}
	std::map<std::string, UnitRuntime*>::iterator target
		= fRuntimes.find(unit->name);
	if (target == fRuntimes.end()) {
		error = "unit " + unit->name + " cannot be started";
		return NULL;
	}
	return target->second;
}


ControlReply
UnitManager::_StartResult(UnitRuntime* target, bool wasActive)
{
	std::lock_guard<std::mutex> locker(fLock);
	const std::string& name = target->unit->name;
	if (fQuitting)
		return ControlReply::Error("the launch_daemon is shutting down");
	switch (target->state) {
		case UNIT_ACTIVE:
			return ControlReply::Ok(name + (wasActive ? " is active already"
				: " started"));
		case UNIT_EXITED:
			return ControlReply::Ok(name + " ran and exited");
		case UNIT_SKIPPED:
			return ControlReply::Ok(name + " skipped: " + target->reason);
		case UNIT_FAILED:
			return ControlReply::Error(name + " failed: " + target->reason);
		default:
			return ControlReply::Error(name + " was not started ("
				+ unit_state_name(target->state) + ")");
	}
}


ControlReply
UnitManager::_ControlStart(const std::string& name, bool noBlock)
{
	std::vector<std::string> names;
	std::map<std::string, std::set<std::string> > ordering;
	std::string error;
	UnitRuntime* target;
	bool wasActive;
	{
		std::lock_guard<std::mutex> locker(fLock);
		target = _PrepareStart(name, names, ordering, error);
		if (target == NULL)
			return ControlReply::Error(error);
		wasActive = target->state == UNIT_ACTIVE;
	}
	_WriteStatus();
	if (wasActive)
		return _StartResult(target, true);

	if (noBlock) {
		std::thread([this, target, names, ordering]() {
			_StartInOrder(target, names, ordering, true);
		}).detach();
		return ControlReply::Ok("start of " + target->unit->name + " queued");
	}
	_StartInOrder(target, names, ordering, true);
	return _StartResult(target, false);
}


/*!	\a runtime and, recursively, the units that require it (Requires=,
	BindsTo=, Requisite=) or are part of it (PartOf=), in the order to
	stop them: the reverse of the start order, \a runtime last. Called with
	the lock held.
*/
std::vector<UnitRuntime*>
UnitManager::_StopSet(UnitRuntime* runtime)
{
	std::set<UnitRuntime*> members;
	std::vector<UnitRuntime*> queue;
	members.insert(runtime);
	queue.push_back(runtime);
	for (size_t q = 0; q < queue.size(); q++) {
		const std::string& name = queue[q]->unit->name;
		for (std::map<std::string, UnitRuntime*>::iterator iterator
				= fRuntimes.begin(); iterator != fRuntimes.end(); iterator++) {
			UnitRuntime* other = iterator->second;
			if (members.find(other) != members.end()
				|| other->state == UNIT_PROVIDED)
				continue;
			const Unit* unit = other->unit;
			bool depends = false;
			for (std::set<std::string>::const_iterator dependency
					= unit->requirements.begin();
					dependency != unit->requirements.end() && !depends;
					dependency++)
				depends = fLoader->Canonical(*dependency) == name;
			for (std::set<std::string>::const_iterator part
					= unit->partOf.begin();
					part != unit->partOf.end() && !depends; part++)
				depends = fLoader->Canonical(*part) == name;
			if (depends) {
				members.insert(other);
				queue.push_back(other);
			}
		}
	}

	std::vector<UnitRuntime*> order;
	std::set<UnitRuntime*> placed;
	for (size_t i = fStartOrder.size(); i-- > 0;) {
		UnitRuntime* member = fStartOrder[i];
		if (member != runtime && members.find(member) != members.end()
			&& placed.insert(member).second)
			order.push_back(member);
	}
	for (size_t i = 1; i < queue.size(); i++) {
		if (placed.insert(queue[i]).second)
			order.push_back(queue[i]);
	}
	order.push_back(runtime);
	return order;
}


/*!	Stops \a units one after the other (the explicit stop of Phase 1),
	waits until each is done and makes it startable again.
*/
void
UnitManager::_StopUnits(const std::vector<UnitRuntime*>& units)
{
	for (size_t i = 0; i < units.size(); i++) {
		UnitRuntime* runtime = units[i];
		{
			std::lock_guard<std::mutex> locker(fLock);
			if (fQuitting)
				return;
		}
		_StopUnit(runtime);
		std::unique_lock<std::mutex> locker(fLock);
		while (!fQuitting && (runtime->inStart
				|| runtime->state == UNIT_STOPPING
				|| runtime->exitHandlers > 0))
			fChanged.wait_for(locker, std::chrono::milliseconds(100));
		if (!fQuitting)
			runtime->stopRequested = false;
	}
}


ControlReply
UnitManager::_ControlStop(const std::string& name, bool noBlock)
{
	std::vector<UnitRuntime*> units;
	std::string canonical;
	{
		std::lock_guard<std::mutex> locker(fLock);
		std::map<std::string, UnitRuntime*>::iterator found
			= fRuntimes.find(fLoader->Canonical(name));
		if (found == fRuntimes.end())
			found = fRuntimes.find(name);
		if (found == fRuntimes.end()) {
			Unit* unit = fLoader->Load(name);
			if (unit == NULL || (!unit->found && !unit->masked)) {
				if (unit != NULL)
					fLoader->Forget(name);
				return ControlReply::Error("unit " + name + " not found");
			}
			return ControlReply::Ok(unit->name + " is not active");
		}
		if (found->second->state == UNIT_PROVIDED) {
			return ControlReply::Error(found->first
				+ " is provided, not run by the launch_daemon");
		}
		canonical = found->first;
		units = _StopSet(found->second);
	}

	char text[64];
	snprintf(text, sizeof(text), " (and %zu units that need it)",
		units.size() - 1);
	std::string others = units.size() > 1 ? text : "";
	if (noBlock) {
		std::thread([this, units]() { _StopUnits(units); }).detach();
		return ControlReply::Ok("stop of " + canonical + others + " queued");
	}
	_StopUnits(units);
	{
		std::lock_guard<std::mutex> locker(fLock);
		if (fQuitting)
			return ControlReply::Error("the launch_daemon is shutting down");
	}
	return ControlReply::Ok(canonical + " stopped" + others);
}


ControlReply
UnitManager::_ControlRestart(const std::string& name, bool noBlock)
{
	struct Start {
		UnitRuntime*	target;
		std::vector<std::string> names;
		std::map<std::string, std::set<std::string> > ordering;
	};
	std::vector<UnitRuntime*> stop;
	std::vector<Start> starts;
	std::string error;
	{
		std::lock_guard<std::mutex> locker(fLock);
		std::map<std::string, UnitRuntime*>::iterator found
			= fRuntimes.find(fLoader->Canonical(name));
		if (found == fRuntimes.end())
			found = fRuntimes.find(name);
		if (found != fRuntimes.end())
			stop = _StopSet(found->second);

		Start start;
		start.target = _PrepareStart(name, start.names, start.ordering,
			error);
		if (start.target == NULL)
			return ControlReply::Error(error);
		starts.push_back(start);

		// the units that need it and ran are started again after it
		for (size_t i = 0; i + 1 < stop.size(); i++) {
			UnitRuntime* other = stop[i];
			if (other->state != UNIT_ACTIVE && other->state != UNIT_STARTING)
				continue;
			Start again;
			std::string ignored;
			again.target = _PrepareStart(other->unit->name, again.names,
				again.ordering, ignored);
			if (again.target != NULL)
				starts.push_back(again);
		}
	}
	_WriteStatus();

	std::string target = starts[0].target->unit->name;
	if (noBlock) {
		std::thread([this, stop, starts]() {
			_StopUnits(stop);
			for (size_t i = 0; i < starts.size(); i++) {
				_StartInOrder(starts[i].target, starts[i].names,
					starts[i].ordering, true);
			}
		}).detach();
		return ControlReply::Ok("restart of " + target + " queued");
	}
	_StopUnits(stop);
	for (size_t i = 0; i < starts.size(); i++) {
		_StartInOrder(starts[i].target, starts[i].names, starts[i].ordering,
			true);
	}
	ControlReply reply = _StartResult(starts[0].target, false);
	if (reply.success)
		reply.message = target + " restarted";
	return reply;
}


ControlReply
UnitManager::_ControlReload(const std::string& name, bool noBlock)
{
	UnitRuntime* runtime;
	{
		std::lock_guard<std::mutex> locker(fLock);
		std::map<std::string, UnitRuntime*>::iterator found
			= fRuntimes.find(fLoader->Canonical(name));
		if (found == fRuntimes.end())
			found = fRuntimes.find(name);
		if (found == fRuntimes.end()) {
			Unit* unit = fLoader->Load(name);
			if (unit == NULL || (!unit->found && !unit->masked)) {
				if (unit != NULL)
					fLoader->Forget(name);
				return ControlReply::Error("unit " + name + " not found");
			}
			return ControlReply::Error(unit->name + " is not active");
		}
		runtime = found->second;
		const Unit* unit = runtime->unit;
		if (runtime->state == UNIT_PROVIDED) {
			return ControlReply::Error(unit->name
				+ " is provided, not run by the launch_daemon");
		}
		if (!unit->IsService()) {
			return ControlReply::Error(unit->name
				+ " cannot be reloaded: only services can");
		}
		bool commands = !unit->file.Values("Service", "ExecReload").empty();
		bool signal = unit->file.Value("Service", "Type", "simple")
			== "notify-reload";
		if (!commands && !signal) {
			return ControlReply::Error(unit->name + " cannot be reloaded: "
				"no ExecReload= and not Type=notify-reload");
		}
		if (runtime->state != UNIT_ACTIVE)
			return ControlReply::Error(unit->name + " is not active");
		if (runtime->reloading)
			return ControlReply::Error(unit->name + " is reloading already");
		runtime->reloading = true;
	}
	_WriteStatus();

	std::string unitName = runtime->unit->name;
	if (noBlock) {
		std::thread([this, runtime]() {
			std::string error;
			_Reload(runtime, error);
		}).detach();
		return ControlReply::Ok("reload of " + unitName + " queued");
	}
	std::string error;
	if (!_Reload(runtime, error))
		return ControlReply::Error("reload of " + unitName + " failed: " + error);
	return ControlReply::Ok(unitName + " reloaded");
}


/*!	Reloads the active service \a runtime (its reloading flag set):
	Type=notify-reload sends ReloadSignal= to the main process and waits
	for RELOADING=1, then READY=1; then the ExecReload= commands run in
	order, with $MAINPID. TimeoutStartSec= bounds the whole. A failure
	fails the reload, not the unit.
*/
bool
UnitManager::_Reload(UnitRuntime* runtime, std::string& error)
{
	const Unit* unit = runtime->unit;
	const UnitFile& file = unit->file;
	int64_t timeout = file.TimeSpan("Service", "TimeoutStartSec",
		file.TimeSpan("Service", "TimeoutSec", kDefaultTimeout));
	int64_t deadline = timeout == kInfinity ? kInfinity
		: monotonic_microseconds() + timeout;

	bool success = true;
	if (file.Value("Service", "Type", "simple") == "notify-reload") {
		std::string signalName = file.Value("Service", "ReloadSignal",
			"SIGHUP");
		int signal = parse_signal(signalName);
		if (signal <= 0) {
			error = "invalid ReloadSignal=" + signalName;
			success = false;
		} else {
			{
				std::lock_guard<std::mutex> locker(fLock);
				runtime->reloadPhase = kReloadSignalled;
			}
			// [Sandboxed]: through "runsc kill" (_KillUnit())
			_KillUnit(runtime, signal, false);
			std::unique_lock<std::mutex> locker(fLock);
			while (runtime->reloadPhase != kReloadDone) {
				if (runtime->mainExited) {
					error = "the main process exited";
					success = false;
					break;
				}
				if (fQuitting || runtime->stopRequested
					|| runtime->state != UNIT_ACTIVE) {
					error = "the unit is stopping";
					success = false;
					break;
				}
				if (deadline != kInfinity
					&& monotonic_microseconds() >= deadline) {
					error = runtime->reloadPhase == kReloadSignalled
						? "timed out waiting for RELOADING=1"
						: "timed out waiting for READY=1";
					success = false;
					break;
				}
				fChanged.wait_for(locker, std::chrono::milliseconds(100));
			}
			runtime->reloadPhase = kReloadNone;
		}
	}
	if (success)
		success = _RunCommands(runtime, "ExecReload", false, deadline, error);

	{
		std::lock_guard<std::mutex> locker(fLock);
		runtime->reloading = false;
	}
	fChanged.notify_all();
	if (success)
		_Log("%s: reloaded", unit->name.c_str());
	else
		_Log("%s: reload failed: %s", unit->name.c_str(), error.c_str());
	_WriteStatus();
	return success;
}


bool
UnitManager::DaemonReload(std::string* message)
{
	UnitLoader* loader = new UnitLoader;
	loader->ReadConfiguration(kConfiguration);

	// the units that take the new files at their next start: not the
	// trigger units (set up at boot) or Accept=yes instances
	struct Eligible {
		static bool Test(const UnitRuntime* runtime)
		{
			const Unit* unit = runtime->unit;
			return runtime->acceptedBy == NULL && runtime->timer == NULL
				&& runtime->socket == NULL && runtime->path == NULL
				&& !unit->IsTimer() && !unit->IsSocket() && !unit->IsPath();
		}
	};

	std::vector<std::string> names;
	{
		std::lock_guard<std::mutex> locker(fLock);
		for (std::map<std::string, UnitRuntime*>::const_iterator iterator
				= fRuntimes.begin(); iterator != fRuntimes.end(); iterator++) {
			if (Eligible::Test(iterator->second))
				names.push_back(iterator->first);
		}
	}
	// the files are read outside the lock: the loader is not shared yet
	std::map<std::string, Unit*> fresh;
	for (size_t i = 0; i < names.size(); i++)
		fresh[names[i]] = loader->Load(names[i]);

	size_t updated = 0;
	{
		std::lock_guard<std::mutex> locker(fLock);
		if (fQuitting) {
			delete loader;
			if (message != NULL)
				*message = "the launch_daemon is shutting down";
			return false;
		}
		// running units keep their Unit: the old loader stays
		fOldLoaders.push_back(fLoader);
		fLoader = loader;
		for (std::map<std::string, UnitRuntime*>::iterator iterator
				= fRuntimes.begin(); iterator != fRuntimes.end(); iterator++) {
			UnitRuntime* runtime = iterator->second;
			if (!Eligible::Test(runtime))
				continue;
			std::map<std::string, Unit*>::iterator found
				= fresh.find(iterator->first);
			Unit* unit = found != fresh.end() ? found->second
				: fLoader->Load(iterator->first);
			if (unit == NULL || unit->name != iterator->first)
				continue;
					// now an alias of another unit: kept as it is
			runtime->nextUnit = unit;
			updated++;
		}
	}
	char text[128];
	snprintf(text, sizeof(text), "unit files read again; %zu units use them "
		"from their next start", updated);
	_Log("%s", text);
	if (message != NULL)
		*message = text;
	return true;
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
				if (runtime->reloadPhase == kReloadNotified)
					runtime->reloadPhase = kReloadDone;
				changed = true;
			} else if (line == "RELOADING=1") {
				// Type=notify-reload: the reload _Reload() asked for began
				std::lock_guard<std::mutex> locker(fLock);
				if (runtime->reloadPhase == kReloadSignalled)
					runtime->reloadPhase = kReloadNotified;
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
	// poll() slots before the main processes' pidfds; a negative fd is
	// not polled
	enum {
		kWakeSlot,
		kNotifySlot,
		kMonotonicSlot,
		kRealtimeSlot,
		kZoneSlot,
		kPathSlot,
		kFirstPidSlot
	};

	while (true) {
		_UpdateTimers();
		_HandlePaths(false);

		std::vector<struct pollfd> fds;
		std::vector<UnitRuntime*> watched;
		std::vector<UnitRuntime*> sockets;
			// the socket unit of each slot after the pidfds
		{
			std::lock_guard<std::mutex> locker(fLock);
			if (fMonitorStop)
				return;
			// stopped instances: nothing refers to them any more (the
			// notify handler runs on this thread)
			for (size_t i = 0; i < fRetired.size(); i++) {
				std::string name = fRetired[i]->unit->name;
				delete fRetired[i];
				fLoader->Forget(name);
			}
			fRetired.clear();
			struct pollfd wake = { fWakeFd, POLLIN, 0 };
			fds.push_back(wake);
			struct pollfd notify = { fNotifySocket, POLLIN, 0 };
			fds.push_back(notify);
			struct pollfd monotonic = { fTimerMonotonic, POLLIN, 0 };
			fds.push_back(monotonic);
			struct pollfd realtime = { fTimerRealtime, POLLIN, 0 };
			fds.push_back(realtime);
			struct pollfd zone = { fZoneWatch, POLLIN, 0 };
			fds.push_back(zone);
			struct pollfd paths = { fPathWatcher != NULL
				? fPathWatcher->FD() : -1, POLLIN, 0 };
			fds.push_back(paths);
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
			for (std::map<std::string, UnitRuntime*>::iterator iterator
					= fRuntimes.begin(); iterator != fRuntimes.end();
					iterator++) {
				UnitRuntime* runtime = iterator->second;
				if (!_SocketWatched(runtime))
					continue;
				const std::vector<int>& descriptors
					= runtime->socket->Descriptors();
				for (size_t i = 0; i < descriptors.size(); i++) {
					struct pollfd pfd = { descriptors[i], POLLIN, 0 };
					fds.push_back(pfd);
					sockets.push_back(runtime);
				}
			}
		}
		size_t firstSocketSlot = kFirstPidSlot + watched.size();

		int result = poll(&fds[0], fds.size(), 1000);
		if (result < 0 && errno != EINTR)
			usleep(100000);
		if (result <= 0)
			continue;

		if (fds[kWakeSlot].revents != 0) {
			uint64_t value;
			if (read(fWakeFd, &value, sizeof(value)) < 0) {
				// nothing pending
			}
		}
		if (fNotifySocket >= 0 && fds[kNotifySlot].revents != 0)
			_HandleNotify();
		_HandleTimerEvents(fds[kMonotonicSlot].revents != 0,
			fds[kRealtimeSlot].revents != 0, fds[kZoneSlot].revents != 0);
		if (fds[kPathSlot].revents != 0)
			_HandlePaths(true);

		for (size_t i = kFirstPidSlot; i < firstSocketSlot; i++) {
			if (fds[i].revents == 0)
				continue;
			UnitRuntime* runtime = watched[i - kFirstPidSlot];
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
			if (child) {
				wait_child(pidfd, pid, kInfinity, exitCode, exitSignal);
				if (runtime->unit->sandboxed)
					gvisor_exit_status(exitCode, exitSignal);
			}
			close(pidfd);

			bool handle = false;
			{
				std::lock_guard<std::mutex> locker(fLock);
				runtime->mainPidfd = -1;
				runtime->mainExited = true;
				runtime->exitCode = exitCode;
				runtime->exitSignal = exitSignal;
				// a stop, or a start still running (_ClaimLateExit()),
				// handles it otherwise
				if (runtime->state == UNIT_ACTIVE && !runtime->stopRequested
					&& !fQuitting && !runtime->exitClaimed) {
					runtime->exitClaimed = true;
					runtime->exitHandlers++;
					handle = true;
				}
			}
			fChanged.notify_all();
			if (fVerbose) {
				_Log("%s: main process %d exited (%d, signal %d)",
					runtime->unit->name.c_str(), (int)pid, exitCode,
					exitSignal);
			}
			if (handle)
				std::thread(&UnitManager::_MainExited, this, runtime).detach();
		}

		// sockets with activity; an Accept=no unit triggers once per turn
		std::set<UnitRuntime*> triggered;
		for (size_t i = firstSocketSlot; i < fds.size(); i++) {
			if (fds[i].revents == 0)
				continue;
			UnitRuntime* runtime = sockets[i - firstSocketSlot];
			if (runtime->socket->Accept())
				_AcceptConnections(runtime, fds[i].fd);
			else if (triggered.insert(runtime).second)
				_SocketActivity(runtime, fds[i].fd);
		}
	}
}


}	// namespace units
