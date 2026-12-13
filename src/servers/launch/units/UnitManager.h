/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef LAUNCH_UNITS_UNIT_MANAGER_H
#define LAUNCH_UNITS_UNIT_MANAGER_H


//!	Runs the systemd units of the launch_daemon boot
//!	(docs/koan/LAUNCH-DAEMON-UNITS.md).


#include <condition_variable>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <Job.h>
#include <JobQueue.h>

#include "ControlServer.h"
#include "DBusClient.h"
#include "GvisorBundle.h"
#include "PathUnit.h"
#include "SandboxMode.h"
#include "SocketUnit.h"
#include "TimerUnit.h"
#include "UnitConditions.h"
#include "UnitLoader.h"


namespace units {


class UnitManager;


enum UnitState {
	UNIT_INACTIVE,
	UNIT_STARTING,
	UNIT_ACTIVE,
	UNIT_EXITED,		// oneshot done (RemainAfterExit= keeps ACTIVE)
	UNIT_SKIPPED,		// a condition is false, or a conflict
	UNIT_FAILED,
	UNIT_PROVIDED,
	UNIT_STOPPING,
	UNIT_STOPPED
};

const char* unit_state_name(UnitState state);


/*!	Runtime state of one unit of the transaction. Guarded by the
	manager's lock.
*/
struct UnitRuntime {
	Unit*				unit;
	UnitState			state;
	std::string			reason;
		// why it failed or was skipped
	pid_t				mainPid;
	int					mainPidfd;
	bool				mainIsChild;
	bool				mainExited;
	int					exitCode;	// exit status, or -1
	int					exitSignal;	// 0 if it exited
	bool				ready;		// READY=1 for notify types
	bool				stopRequested;
	std::string			cgroup;		// below /sys/fs/cgroup
	int64_t				startedAt;	// CLOCK_MONOTONIC, microseconds
	std::vector<int64_t> restarts;	// recent start times, start limit
	std::string			invocationId;

	bool				hasJob;		// a start job of the boot transaction
	bool				jobDone;	// ... that has run
	bool				inStart;	// StartUnit() is running for it
	bool				triggerPending;
		// a timer's elapse is starting it
	TimerUnit*			timer;		// .timer units
	std::string			timerError;
		// why the timer cannot be armed; it fails when started
	SocketUnit*			socket;		// .socket units
	std::string			socketError;
		// why the socket unit cannot start; it fails when started
	UnitRuntime*		socketService;
		// Accept=no: the service its sockets start
	PathUnit*			path;		// .path units
	std::string			pathError;
		// why the path unit cannot start; it fails when started
	UnitRuntime*		pathService;	// the service it starts
	bool				pathCheck;
		// its state conditions are to be checked once the service is
		// neither starting, active nor stopping
	bool				exitClaimed;
		// the exit of the current main process is being handled
	int					exitHandlers;
		// _MainExited() calls running for it

	// Accept=yes instances (created per connection, removed when stopped)
	UnitRuntime*		acceptedBy;	// the socket unit, NULL for others
	int					connectionFd;
		// until the main process started
	std::string			remoteAddress;
	std::string			remotePort;

	// unitctl (docs/koan/LAUNCH-DAEMON-TRIGGERS.md, "Reload", "unitctl")
	Unit*				nextUnit;
		// after a daemon-reload: the unit as its files are now, taken over
		// by the next start
	int64_t				stateSince;
		// CLOCK_MONOTONIC microseconds of the last change of state
	bool				reloading;
		// a reload runs: "reloading" in the status file
	int					reloadPhase;
		// Type=notify-reload: the signal sent, RELOADING=1, READY=1
	std::vector<std::string> notes;
		// keys accepted and not applied, of trigger units

	// [Sandboxed] units (docs/koan/LAUNCH-DAEMON-GVISOR.md, "Sandbox modes")
	SandboxMode			sandboxMode;
		// of the current or last start
	std::string			sandboxFallback;
		// why that start got a weaker mode than gvisor-kvm
	int64_t				sandboxSince;
		// CLOCK_MONOTONIC microseconds runsc was started, 0 when not
	std::string			sandboxRetry;
		// set: the next start is the retry of a failed KVM start, with
		// systrap; the reason
	std::string			sandboxOutput;
	int64_t				sandboxOutputOffset;
		// the file runsc's standard error goes to, -1 offset for none, and
		// its size at the start: where runsc's own error is looked for

						UnitRuntime();
						~UnitRuntime();
};


class UnitManager {
public:
								UnitManager(
									BSupportKit::BPrivate::JobQueue& queue);
								~UnitManager();

			/*!	Loads the start target's transaction and queues one job per
				unit. Returns false when unit support is off
				(launch.units=0) or nothing could be loaded.
			*/
			bool				Start(const std::string& commandLine);

			/*!	Stops every unit, in the reverse of the start order (units
				that waited for others stop first), and waits for them. */
			void				StopAll();

			// called by the queue's workers through UnitStartJob
			void				StartUnit(UnitRuntime* runtime);

			/*!	daemon-reload and SIGHUP: reads the unit files, drop-ins
				and launch_units.conf again. Later starts (also by triggers)
				use them; running services are not touched. */
			bool				DaemonReload(std::string* message = NULL);

private:
	friend class UnitStartJob;

			void				_StartUnit(UnitRuntime* runtime);
			void				_JobDone(UnitRuntime* runtime);
			void				_SetState(UnitRuntime* runtime,
									UnitState state,
									const std::string& reason = "");
			void				_WriteStatus();
			void				_Log(const char* format, ...)
									__attribute__((format(printf, 2, 3)));

			bool				_StartService(UnitRuntime* runtime);
			bool				_CheckSandboxed(UnitRuntime* runtime,
									const std::string& type);
			void				_SandboxStarted(UnitRuntime* runtime,
									const ExecRequest& request);
			bool				_KvmStartFailed(UnitRuntime* runtime,
									int exitCode, int exitSignal);
			SandboxChoice		_ChooseSandbox() const;
			bool				_SandboxRunning(const UnitRuntime* runtime)
									const;
			SandboxStatus		_SandboxStatus(const UnitRuntime* runtime,
									int64_t monotonic, int64_t realtime) const;
			bool				_RunSynchronous(UnitRuntime* runtime,
									const char* key, bool stopping = false);
			void				_WatchMain(UnitRuntime* runtime, pid_t pid,
									int pidfd, bool child);
			bool				_WaitStarted(UnitRuntime* runtime,
									const std::string& type, int64_t timeout);
			bool				_BusNameHasOwner(const std::string& name);
			void				_MainExited(UnitRuntime* runtime);
			void				_HandleMainExit(UnitRuntime* runtime);
			void				_ClaimLateExit(UnitRuntime* runtime);
			void				_StopUnit(UnitRuntime* runtime);
			void				_KillUnit(UnitRuntime* runtime, int signal,
									bool wholeGroup);
			bool				_CgroupEmpty(UnitRuntime* runtime);
			void				_Cleanup(UnitRuntime* runtime);
			void				_StartOnFailure(UnitRuntime* runtime);

			// timers, sockets and paths
			// (docs/koan/LAUNCH-DAEMON-TRIGGERS.md)
			void				_SetUpTriggers();
			void				_StartTimer(UnitRuntime* runtime);
			void				_UpdateTimers();
			void				_ArmTimers(int64_t monotonic,
									int64_t realtime);
			void				_HandleTimerEvents(bool monotonic,
									bool realtime, bool zone);
			void				_TriggerService(UnitRuntime* service);

			void				_StartSocket(UnitRuntime* runtime);
			bool				_SocketWatched(const UnitRuntime* runtime)
									const;
			void				_SocketActivity(UnitRuntime* runtime, int fd);
			void				_AcceptConnections(UnitRuntime* runtime,
									int fd);
			void				_RunInstance(UnitRuntime* instance);
			bool				_HasSockets(const UnitRuntime* service) const;
			void				_SocketDescriptors(UnitRuntime* service,
									std::vector<int>& fds,
									std::vector<std::string>& names);

			void				_StartPath(UnitRuntime* runtime);
			bool				_ServiceBusy(const UnitRuntime* service)
									const;
			void				_FirePath(UnitRuntime* runtime,
									std::vector<UnitRuntime*>& starts,
									std::vector<UnitRuntime*>& limited);
			void				_HandlePaths(bool readable);

			// unitctl (docs/koan/LAUNCH-DAEMON-TRIGGERS.md, "unitctl")
			void				_StartControl();
			ControlReply		_HandleControl(const ControlRequest& request,
									const ControlPeer& peer);
			ControlReply		_ControlList();
			ControlReply		_ControlStatus(const std::string& name);
			ControlReply		_ControlStart(const std::string& name,
									bool noBlock);
			ControlReply		_ControlStop(const std::string& name,
									bool noBlock);
			ControlReply		_ControlRestart(const std::string& name,
									bool noBlock);
			ControlReply		_ControlReload(const std::string& name,
									bool noBlock);
			ControlReply		_ControlSecurityStatus();
			ControlReply		_ControlSecurityList();
			ControlReply		_ControlSandboxService(
									const std::string& name);
			UnitRuntime*		_PrepareStart(const std::string& name,
									std::vector<std::string>& names,
									std::map<std::string,
										std::set<std::string> >& ordering,
									std::string& error);
			void				_StartInOrder(UnitRuntime* target,
									const std::vector<std::string>& names,
									std::map<std::string,
										std::set<std::string> > ordering,
									bool explicitStart);
			ControlReply		_StartResult(UnitRuntime* target,
									bool wasActive);
			std::vector<UnitRuntime*> _StopSet(UnitRuntime* runtime);
			void				_StopUnits(
									const std::vector<UnitRuntime*>& units);
			bool				_Reload(UnitRuntime* runtime,
									std::string& error);
			UnitStatus			_Status(const UnitRuntime* runtime,
									int64_t monotonic,
									const TimerClock& clock) const;
			const char*			_StateName(const UnitRuntime* runtime)
									const;
			bool				_RunCommands(UnitRuntime* runtime,
									const char* key, bool stopping,
									int64_t deadline, std::string& failure);

			void				_MonitorThread();
			void				_HandleNotify();
			void				_Wake();

			BSupportKit::BPrivate::JobQueue& fQueue;
			UnitLoader*			fLoader;
				// used under fLock once the units started; replaced by
				// DaemonReload()
			std::vector<UnitLoader*> fOldLoaders;
				// earlier loaders: their units may still be in use
			GvisorSetup			fGvisor;
			ConditionContext	fContext;

			std::mutex			fLock;
			std::condition_variable fChanged;
			std::map<std::string, UnitRuntime*> fRuntimes;
			std::vector<UnitRuntime*> fStartOrder;
				// order units reached ACTIVE/STARTING; stop goes backwards
			std::map<std::string, std::set<std::string> > fOrdering;
			std::vector<BSupportKit::BJob*> fJobs;

			// timers: set up by Start(), read-only afterwards
			std::map<std::string, std::vector<UnitRuntime*> > fTimersOf;
				// service -> the timers that start it
			std::map<std::string, std::vector<std::string> > fTriggerUnits;
				// service -> it and what it pulls in, as Transaction()
			std::map<std::string, std::map<std::string,
				std::set<std::string> > > fTriggerOrdering;
				// service -> Ordering() of those units
			std::map<std::string, std::vector<UnitRuntime*> > fSocketsOf;
				// service -> the Accept=no socket units that name it, by
				// name
			std::map<std::string, std::vector<UnitRuntime*> > fPathsOf;
				// service -> the path units that start it
			PathWatcher*		fPathWatcher;
				// the inotify instance of every path unit, NULL without
				// path units; set up by Start(), used under fLock
			std::string			fPathWatcherError;
			bool				fHasTimers;
			int64_t				fStartup;	// CLOCK_BOOTTIME
			int					fTimerMonotonic;	// timerfd, CLOCK_BOOTTIME
			int					fTimerRealtime;		// timerfd, CLOCK_REALTIME
			int					fZoneWatch;			// inotify on /etc
			std::vector<UnitRuntime*> fRetired;
				// stopped Accept=yes instances, deleted by the monitor
				// thread (guarded by fLock)
			// used by the monitor thread only
			int64_t				fArmedMonotonic;
			int64_t				fArmedRealtime;
			int64_t				fClockOffset;

			int					fNotifySocket;
			int					fWakeFd;
			std::thread			fMonitor;
			bool				fQuitting;
			bool				fMonitorStop;
			bool				fVerbose;
			DBusConnection		fBus;
				// to the system bus for Type=dbus, reopened after a
				// failure; guarded by fBusLock
			std::string			fBusPath;	// its socket, set by Start()
			std::mutex			fBusLock;
			ControlServer		fControl;
};


}	// namespace units


#endif	// LAUNCH_UNITS_UNIT_MANAGER_H
