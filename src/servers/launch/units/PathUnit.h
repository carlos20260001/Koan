/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef LAUNCH_UNITS_PATH_UNIT_H
#define LAUNCH_UNITS_PATH_UNIT_H


//!	The [Path] section of a .path unit, and watching its paths with
//!	inotify(7) (docs/koan/LAUNCH-DAEMON-TRIGGERS.md, "Paths").
//!	POSIX and Linux only: launch_unit_test runs it on the build host. Not
//!	locked: the UnitManager calls it under its lock.


#include <deque>
#include <map>
#include <set>
#include <stdint.h>
#include <string>
#include <sys/types.h>
#include <vector>

#include "UnitLoader.h"


namespace units {


/*!	One event read from the inotify descriptor. An overflow of the
	kernel's queue is an event with wd -1 and IN_Q_OVERFLOW.
*/
struct PathEvent {
	int					wd;
	uint32_t			mask;
	std::string			name;	// the entry of a watched directory, or ""
};


/*!	One inotify instance for every path unit. inotify gives each inode one
	watch descriptor per instance, so watches of the same inode by several
	conditions share it: the masks are merged (IN_MASK_ADD) and the watch
	is removed when its last user drops it.
*/
class PathWatcher {
public:
								PathWatcher();
								~PathWatcher();

			bool				Init(std::string* error);
			int					FD() const { return fFD; }

			/*!	Watches \a path (following symbolic links) for \a mask and
				counts one more user of the watch. -1 with errno set on
				failure.
			*/
			int					Add(const std::string& path, uint32_t mask);
			/*!	Drops one user of \a wd; the last one removes the watch.
				A watch the kernel removed already (IN_IGNORED) is
				ignored. */
			void				Remove(int wd);

			/*!	Reads every pending event without blocking. IN_IGNORED
				events are returned too, after the watch was forgotten.
			*/
			void				Read(std::vector<PathEvent>& events);

			size_t				Watches() const { return fUsers.size(); }
				// for the test

private:
			int					fFD;
			std::map<int, int>	fUsers;		// wd -> users
};


/*!	One condition line of a [Path] section, and how it is watched. */
struct PathCondition {
	enum Kind {
		EXISTS,					// PathExists=
		EXISTS_GLOB,			// PathExistsGlob=
		CHANGED,				// PathChanged=
		MODIFIED,				// PathModified=
		DIRECTORY_NOT_EMPTY		// DirectoryNotEmpty=
	};

	Kind				kind;
	std::string			path;
		// as configured (absolute, without "//" and a trailing "/")
	std::string			target;
		// what is watched: the path, or for a glob the directories before
		// its first component with wildcards

	// the watches: the nearest existing directory on the way to the
	// target (its parent once the target exists), and the target itself
	int					parentWd;
	std::string			parentDirectory;
	std::string			next;			// the entry below parentDirectory
	bool				nextIsTarget;
	int					selfWd;
	bool				exists;
	dev_t				device;
	ino_t				inode;

						PathCondition();

			bool		IsState() const
							{ return kind == EXISTS || kind == EXISTS_GLOB
								|| kind == DIRECTORY_NOT_EMPTY; }
			std::string	Text() const;
				// "PathExists=/run/x", for the log
};


class PathUnit {
public:
								PathUnit();
								~PathUnit();

			/*!	Reads the unit's [Path] section. An invalid value fails
				with \a error; \a notes gets what is accepted and not
				applied.
			*/
			bool				Configure(const Unit& unit,
									std::string* error,
									std::vector<std::string>* notes = NULL);

			const std::string&	Name() const { return fName; }
			const std::string&	Service() const { return fService; }
				// the unit it starts
			const std::vector<PathCondition>& Conditions() const
									{ return fConditions; }
			bool				MakeDirectory() const
									{ return fMakeDirectory; }
			mode_t				DirectoryMode() const
									{ return fDirectoryMode; }

			/*!	The path unit started: with MakeDirectory= creates the
				watched directories, then watches every condition's path.
				The state conditions are not checked here (StateHolds()).
				On failure nothing stays watched.
			*/
			bool				Activate(PathWatcher& watcher,
									std::string* error);
			void				Deactivate(PathWatcher& watcher);
			bool				Active() const { return fActive; }

			bool				Owns(int wd) const;
			/*!	An event of one of its watches: the watches follow the
				path down or up. True when a condition fires.
			*/
			bool				HandleEvent(PathWatcher& watcher,
									const PathEvent& event);
			/*!	Watches every path again (after the kernel's queue
				overflowed). True when a state condition holds, or the
				path of a PathChanged=/PathModified= condition appeared,
				disappeared or is another file than before.
			*/
			bool				Recheck(PathWatcher& watcher);

			/*!	Whether one of PathExists=, PathExistsGlob= and
				DirectoryNotEmpty= holds now.
			*/
			bool				StateHolds();
			const std::string&	Fired() const { return fFired; }
				// the condition that fired last, for the log
			std::string			TakeWatchError();
				// a watch that could not be added since the last call

			/*!	Records a trigger at \a now (microseconds of a monotonic
				clock). False when it exceeds TriggerLimitBurst= within
				TriggerLimitIntervalSec=.
			*/
			bool				Trigger(int64_t now);

private:
			bool				_Arm(PathWatcher& watcher,
									PathCondition& condition, bool& changed,
									std::string* error);
			void				_Disarm(PathWatcher& watcher,
									PathCondition& condition);
			bool				_Holds(const PathCondition& condition) const;
			bool				_MakeDirectories(const std::string& path,
									std::string* error);

			std::string			fName;
			std::string			fService;
			std::vector<PathCondition> fConditions;
			bool				fMakeDirectory;
			mode_t				fDirectoryMode;
			int64_t				fTriggerLimitInterval;
			int					fTriggerLimitBurst;
			std::deque<int64_t>	fTriggers;

			bool				fActive;
			std::string			fFired;
			std::string			fWatchError;
};


/*!	Reads the watcher's pending events and gives each to the active units
	that watch with it; the units for which a condition fired are added
	to \a fired. On an overflow of the kernel's queue every active unit is
	re-checked (PathUnit::Recheck()).
*/
void dispatch_path_events(PathWatcher& watcher,
	const std::vector<PathUnit*>& units, std::set<PathUnit*>& fired,
	bool* overflow = NULL);


}	// namespace units


#endif	// LAUNCH_UNITS_PATH_UNIT_H
