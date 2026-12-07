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

						UnitRuntime();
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

private:
	friend class UnitStartJob;

			void				_SetState(UnitRuntime* runtime,
									UnitState state,
									const std::string& reason = "");
			void				_WriteStatus();
			void				_Log(const char* format, ...)
									__attribute__((format(printf, 2, 3)));

			bool				_StartService(UnitRuntime* runtime);
			bool				_RunSynchronous(UnitRuntime* runtime,
									const char* key, bool stopping = false);
			void				_WatchMain(UnitRuntime* runtime, pid_t pid,
									int pidfd, bool child);
			bool				_WaitStarted(UnitRuntime* runtime,
									const std::string& type, int64_t timeout);
			bool				_BusNameHasOwner(const std::string& name);
			void				_MainExited(UnitRuntime* runtime);
			void				_StopUnit(UnitRuntime* runtime);
			void				_KillUnit(UnitRuntime* runtime, int signal,
									bool wholeGroup);
			bool				_CgroupEmpty(UnitRuntime* runtime);
			void				_Cleanup(UnitRuntime* runtime);
			void				_StartOnFailure(UnitRuntime* runtime);

			void				_MonitorThread();
			void				_HandleNotify();
			void				_Wake();

			BSupportKit::BPrivate::JobQueue& fQueue;
			UnitLoader			fLoader;
			ConditionContext	fContext;

			std::mutex			fLock;
			std::condition_variable fChanged;
			std::map<std::string, UnitRuntime*> fRuntimes;
			std::vector<UnitRuntime*> fStartOrder;
				// order units reached ACTIVE/STARTING; stop goes backwards
			std::map<std::string, std::set<std::string> > fOrdering;
			std::vector<BSupportKit::BJob*> fJobs;

			int					fNotifySocket;
			int					fWakeFd;
			std::thread			fMonitor;
			bool				fQuitting;
			bool				fMonitorStop;
			bool				fVerbose;
			void*				fBus;	// sd_bus*, guarded by fBusLock
			std::mutex			fBusLock;
};


}	// namespace units


#endif	// LAUNCH_UNITS_UNIT_MANAGER_H
