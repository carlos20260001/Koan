/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "PathUnit.h"

#include <dirent.h>
#include <errno.h>
#include <glob.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>


namespace units {


static const mode_t kDefaultDirectoryMode = 0755;
static const int64_t kDefaultTriggerLimitInterval = 2000000LL;
static const int kDefaultTriggerLimitBurst = 200;

// the nearest existing directory on the way to a path: its entries
// appearing or going, and the directory itself going (inotify(7))
static const uint32_t kParentMask = IN_CREATE | IN_MOVED_TO | IN_DELETE
	| IN_MOVED_FROM | IN_DELETE_SELF | IN_MOVE_SELF | IN_ONLYDIR;
static const uint32_t kEntryEvents = IN_CREATE | IN_MOVED_TO | IN_DELETE
	| IN_MOVED_FROM;
static const uint32_t kGoneEvents = IN_IGNORED | IN_DELETE_SELF
	| IN_MOVE_SELF | IN_UNMOUNT;
static const int kArmAttempts = 32;


static bool
fail(std::string* error, const std::string& text)
{
	if (error != NULL)
		*error = text;
	return false;
}


/*!	What a watch of the path itself reports, by condition. PathChanged=:
	closed after being written, attributes, and (for a directory) entries
	created, deleted or moved; PathModified= also every write. The
	directory conditions: entries that appear.
*/
static uint32_t
self_mask(PathCondition::Kind kind)
{
	const uint32_t changed = IN_CLOSE_WRITE | IN_ATTRIB | IN_CREATE | IN_DELETE
		| IN_MOVED_FROM | IN_MOVED_TO | IN_DELETE_SELF | IN_MOVE_SELF;
	switch (kind) {
		case PathCondition::CHANGED:
			return changed;
		case PathCondition::MODIFIED:
			return changed | IN_MODIFY;
		case PathCondition::EXISTS_GLOB:
		case PathCondition::DIRECTORY_NOT_EMPTY:
			return IN_CREATE | IN_MOVED_TO | IN_DELETE_SELF | IN_MOVE_SELF;
		case PathCondition::EXISTS:
			break;
	}
	return 0;
}


static void
split_path(const std::string& path, std::vector<std::string>& parts)
{
	parts.clear();
	size_t start = 0;
	while (start < path.size()) {
		size_t slash = path.find('/', start);
		if (slash == std::string::npos)
			slash = path.size();
		if (slash > start)
			parts.push_back(path.substr(start, slash - start));
		start = slash + 1;
	}
}


static std::string
join_path(const std::vector<std::string>& parts, size_t count)
{
	if (count == 0)
		return "/";
	std::string path;
	for (size_t i = 0; i < count && i < parts.size(); i++)
		path += "/" + parts[i];
	return path;
}


/*!	"/a//b/" -> "/a/b"; false for a relative path. */
static bool
normalize_path(const std::string& text, std::string& path)
{
	if (text.empty() || text[0] != '/')
		return false;
	std::vector<std::string> parts;
	split_path(text, parts);
	path = join_path(parts, parts.size());
	return true;
}


/*!	The directories of a glob before its first component with wildcards
	("/run/a/x?.conf" -> "/run/a"); for a glob without any, its directory.
*/
static std::string
glob_directory(const std::string& pattern)
{
	std::vector<std::string> parts;
	split_path(pattern, parts);
	size_t count = parts.empty() ? 0 : parts.size() - 1;
	for (size_t i = 0; i < parts.size(); i++) {
		if (parts[i].find_first_of("*?[") != std::string::npos) {
			count = i;
			break;
		}
	}
	return join_path(parts, count);
}


/*!	Where a path stands: the nearest existing directory on the way to it
	(its parent when it exists) and the entry below that directory.
*/
struct PathLocation {
	std::string			parent;		// "" for "/" itself
	std::string			next;
	bool				nextIsTarget;
	bool				exists;
	bool				isDirectory;
	dev_t				device;
	ino_t				inode;

	PathLocation()
		:
		nextIsTarget(false),
		exists(false),
		isDirectory(false),
		device(0),
		inode(0)
	{
	}

	bool operator==(const PathLocation& other) const
	{
		return parent == other.parent && next == other.next
			&& exists == other.exists && isDirectory == other.isDirectory
			&& device == other.device && inode == other.inode;
	}
};


static PathLocation
locate(const std::vector<std::string>& parts)
{
	PathLocation location;
	struct stat st;
	if (parts.empty()) {
		if (stat("/", &st) == 0) {
			location.exists = true;
			location.isDirectory = true;
			location.device = st.st_dev;
			location.inode = st.st_ino;
		}
		return location;
	}

	std::string directory = "/";
	for (size_t i = 0; i < parts.size(); i++) {
		location.parent = directory;
		location.next = parts[i];
		location.nextIsTarget = i + 1 == parts.size();
		std::string candidate = join_path(parts, i + 1);
		if (stat(candidate.c_str(), &st) != 0)
			break;
		if (location.nextIsTarget) {
			location.exists = true;
			location.isDirectory = S_ISDIR(st.st_mode);
			location.device = st.st_dev;
			location.inode = st.st_ino;
			break;
		}
		if (!S_ISDIR(st.st_mode))
			break;
				// a file in the way: watched until it goes
		directory = candidate;
	}
	return location;
}


// #pragma mark - PathWatcher


PathWatcher::PathWatcher()
	:
	fFD(-1)
{
}


PathWatcher::~PathWatcher()
{
	if (fFD >= 0)
		close(fFD);
}


bool
PathWatcher::Init(std::string* error)
{
	if (fFD >= 0)
		return true;
	fFD = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	if (fFD < 0)
		return fail(error, std::string("inotify_init1: ") + strerror(errno));
	return true;
}


int
PathWatcher::Add(const std::string& path, uint32_t mask)
{
	if (fFD < 0) {
		errno = EBADF;
		return -1;
	}
	int wd = inotify_add_watch(fFD, path.c_str(), mask | IN_MASK_ADD);
	if (wd < 0)
		return -1;
	fUsers[wd]++;
	return wd;
}


void
PathWatcher::Remove(int wd)
{
	if (wd < 0)
		return;
	std::map<int, int>::iterator found = fUsers.find(wd);
	if (found == fUsers.end())
		return;
	if (--found->second > 0)
		return;
	fUsers.erase(found);
	inotify_rm_watch(fFD, wd);
}


void
PathWatcher::Read(std::vector<PathEvent>& events)
{
	events.clear();
	if (fFD < 0)
		return;
	char buffer[65536]
		__attribute__((aligned(__alignof__(struct inotify_event))));
	while (true) {
		ssize_t length = read(fFD, buffer, sizeof(buffer));
		if (length < 0 && errno == EINTR)
			continue;
		if (length <= 0)
			break;
		for (ssize_t offset = 0; offset + (ssize_t)sizeof(struct inotify_event)
				<= length;) {
			const struct inotify_event* raw
				= (const struct inotify_event*)(buffer + offset);
			PathEvent event;
			event.wd = raw->wd;
			event.mask = raw->mask;
			if (raw->len > 0)
				event.name = raw->name;
					// NUL padded
			if ((raw->mask & IN_IGNORED) != 0)
				fUsers.erase(raw->wd);
			events.push_back(event);
			offset += sizeof(struct inotify_event) + raw->len;
		}
	}
}


// #pragma mark - PathCondition


PathCondition::PathCondition()
	:
	kind(EXISTS),
	parentWd(-1),
	nextIsTarget(false),
	selfWd(-1),
	exists(false),
	device(0),
	inode(0)
{
}


std::string
PathCondition::Text() const
{
	const char* key = "PathExists";
	switch (kind) {
		case EXISTS: key = "PathExists"; break;
		case EXISTS_GLOB: key = "PathExistsGlob"; break;
		case CHANGED: key = "PathChanged"; break;
		case MODIFIED: key = "PathModified"; break;
		case DIRECTORY_NOT_EMPTY: key = "DirectoryNotEmpty"; break;
	}
	return std::string(key) + "=" + path;
}


// #pragma mark - PathUnit


PathUnit::PathUnit()
	:
	fMakeDirectory(false),
	fDirectoryMode(kDefaultDirectoryMode),
	fTriggerLimitInterval(kDefaultTriggerLimitInterval),
	fTriggerLimitBurst(kDefaultTriggerLimitBurst),
	fActive(false)
{
}


PathUnit::~PathUnit()
{
}


static bool
parse_mode(const std::string& text, mode_t& mode)
{
	if (text.empty() || text.size() > 4)
		return false;
	mode_t value = 0;
	for (size_t i = 0; i < text.size(); i++) {
		if (text[i] < '0' || text[i] > '7')
			return false;
		value = value * 8 + (text[i] - '0');
	}
	mode = value;
	return true;
}


bool
PathUnit::Configure(const Unit& unit, std::string* error,
	std::vector<std::string>* notes)
{
	const UnitFile& file = unit.file;
	fName = unit.name;
	fService = unit.triggers;
	if (fService.empty()) {
		fService = unit.prefix + (unit.instance.empty() ? ""
			: "@" + unit.instance) + ".service";
	}

	// the conditions in the order of their lines; an empty value resets
	// the conditions of its key
	fConditions.clear();
	std::vector<std::pair<std::string, std::string> > entries
		= file.Entries("Path");
	for (size_t i = 0; i < entries.size(); i++) {
		const std::string& key = entries[i].first;
		PathCondition condition;
		if (key == "PathExists")
			condition.kind = PathCondition::EXISTS;
		else if (key == "PathExistsGlob")
			condition.kind = PathCondition::EXISTS_GLOB;
		else if (key == "PathChanged")
			condition.kind = PathCondition::CHANGED;
		else if (key == "PathModified")
			condition.kind = PathCondition::MODIFIED;
		else if (key == "DirectoryNotEmpty")
			condition.kind = PathCondition::DIRECTORY_NOT_EMPTY;
		else
			continue;

		std::string value = trim(entries[i].second);
		if (value.empty()) {
			for (size_t j = fConditions.size(); j-- > 0;) {
				if (fConditions[j].kind == condition.kind)
					fConditions.erase(fConditions.begin() + j);
			}
			continue;
		}
		std::string expanded = expand_specifiers(value, unit.specifiers);
		if (!normalize_path(expanded, condition.path)) {
			return fail(error, key + "= needs an absolute path, not '"
				+ expanded + "'");
		}
		condition.target = condition.kind == PathCondition::EXISTS_GLOB
			? glob_directory(condition.path) : condition.path;
		fConditions.push_back(condition);
	}
	if (fConditions.empty()) {
		return fail(error, "no path to watch (PathExists=, PathExistsGlob=, "
			"PathChanged=, PathModified= or DirectoryNotEmpty=)");
	}

	std::string text = trim(file.Value("Path", "MakeDirectory"));
	fMakeDirectory = false;
	if (!text.empty() && !parse_bool(text, fMakeDirectory))
		return fail(error, "invalid MakeDirectory= value '" + text + "'");
	text = trim(file.Value("Path", "DirectoryMode"));
	fDirectoryMode = kDefaultDirectoryMode;
	if (!text.empty() && !parse_mode(text, fDirectoryMode))
		return fail(error, "invalid DirectoryMode= value '" + text + "'");

	text = trim(file.Value("Path", "TriggerLimitIntervalSec"));
	fTriggerLimitInterval = kDefaultTriggerLimitInterval;
	if (!text.empty() && !parse_time_span(text, fTriggerLimitInterval)) {
		return fail(error, "invalid TriggerLimitIntervalSec= value '" + text
			+ "'");
	}
	text = trim(file.Value("Path", "TriggerLimitBurst"));
	fTriggerLimitBurst = kDefaultTriggerLimitBurst;
	if (!text.empty()) {
		char* end;
		long value = strtol(text.c_str(), &end, 10);
		if (*end != '\0' || value < 0 || value > 0x7fffffff)
			return fail(error, "invalid TriggerLimitBurst= value '" + text + "'");
		fTriggerLimitBurst = (int)value;
	}

	if (notes != NULL && fMakeDirectory) {
		for (size_t i = 0; i < fConditions.size(); i++) {
			if (fConditions[i].kind == PathCondition::EXISTS_GLOB
				&& fConditions[i].target == "/") {
				notes->push_back(fName + ": MakeDirectory= creates nothing for "
					+ fConditions[i].Text());
			}
		}
	}
	return true;
}


/*!	Creates \a path and the missing directories above it with
	DirectoryMode=.
*/
bool
PathUnit::_MakeDirectories(const std::string& path, std::string* error)
{
	std::vector<std::string> parts;
	split_path(path, parts);
	for (size_t i = 1; i <= parts.size(); i++) {
		std::string part = join_path(parts, i);
		if (mkdir(part.c_str(), fDirectoryMode) == 0) {
			// mkdir(2) applies the umask
			chmod(part.c_str(), fDirectoryMode);
		} else if (errno != EEXIST)
			return fail(error, part + ": " + strerror(errno));
	}
	struct stat st;
	if (stat(path.c_str(), &st) != 0 || !S_ISDIR(st.st_mode))
		return fail(error, path + ": not a directory");
	return true;
}


/*!	Watches the nearest existing directory on the way to the condition's
	target and, once it exists, the target itself. The location is looked
	up again after the watches are added, as what changed before is not
	reported; it is retried until it is the same. \a changed is set when
	the target appeared, went, or is another file than before.
*/
bool
PathUnit::_Arm(PathWatcher& watcher, PathCondition& condition, bool& changed,
	std::string* error)
{
	std::vector<std::string> parts;
	split_path(condition.target, parts);
	uint32_t selfMask = self_mask(condition.kind);

	PathLocation location = locate(parts);
	int parentWd = -1;
	int selfWd = -1;
	int problem = 0;
	std::string failed;
	for (int attempt = 0; attempt < kArmAttempts; attempt++) {
		problem = 0;
		parentWd = -1;
		selfWd = -1;
		if (!location.parent.empty()) {
			parentWd = watcher.Add(location.parent, kParentMask);
			if (parentWd < 0) {
				problem = errno;
				failed = location.parent;
			}
		}
		bool watchSelf = location.exists && selfMask != 0
			&& (!condition.IsState() || location.isDirectory);
		if (problem == 0 && watchSelf) {
			selfWd = watcher.Add(condition.target, selfMask);
			if (selfWd < 0) {
				problem = errno;
				failed = condition.target;
			}
		}

		PathLocation now = locate(parts);
		bool stable = now == location;
		if (problem == 0 && (stable || attempt + 1 == kArmAttempts))
			break;
		watcher.Remove(parentWd);
		watcher.Remove(selfWd);
		parentWd = -1;
		selfWd = -1;
		if (problem != 0 && problem != ENOENT && problem != ENOTDIR)
			break;
		location = now;
	}

	watcher.Remove(condition.parentWd);
	watcher.Remove(condition.selfWd);
	condition.parentWd = parentWd;
	condition.selfWd = selfWd;
	condition.parentDirectory = location.parent;
	condition.next = location.next;
	condition.nextIsTarget = location.nextIsTarget;
	changed = condition.exists != location.exists
		|| (location.exists && (condition.device != location.device
			|| condition.inode != location.inode));
	condition.exists = location.exists;
	condition.device = location.device;
	condition.inode = location.inode;

	if (problem != 0) {
		return fail(error, condition.Text() + ": cannot watch " + failed + ": "
			+ strerror(problem));
	}
	return true;
}


void
PathUnit::_Disarm(PathWatcher& watcher, PathCondition& condition)
{
	watcher.Remove(condition.parentWd);
	watcher.Remove(condition.selfWd);
	condition.parentWd = -1;
	condition.selfWd = -1;
}


bool
PathUnit::Activate(PathWatcher& watcher, std::string* error)
{
	if (fActive)
		Deactivate(watcher);
	fWatchError.clear();
	fFired.clear();
	fTriggers.clear();

	if (fMakeDirectory) {
		for (size_t i = 0; i < fConditions.size(); i++) {
			const PathCondition& condition = fConditions[i];
			std::string directory;
			if (condition.kind == PathCondition::DIRECTORY_NOT_EMPTY
				|| condition.kind == PathCondition::EXISTS_GLOB)
				directory = condition.target;
			else {
				std::vector<std::string> parts;
				split_path(condition.path, parts);
				directory = join_path(parts,
					parts.empty() ? 0 : parts.size() - 1);
			}
			if (!_MakeDirectories(directory, error))
				return false;
		}
	}

	for (size_t i = 0; i < fConditions.size(); i++) {
		PathCondition& condition = fConditions[i];
		condition.exists = false;
		condition.device = 0;
		condition.inode = 0;
		bool changed;
		if (!_Arm(watcher, condition, changed, error)) {
			for (size_t j = 0; j <= i; j++)
				_Disarm(watcher, fConditions[j]);
			return false;
		}
	}
	fActive = true;
	return true;
}


void
PathUnit::Deactivate(PathWatcher& watcher)
{
	for (size_t i = 0; i < fConditions.size(); i++)
		_Disarm(watcher, fConditions[i]);
	fActive = false;
}


bool
PathUnit::Owns(int wd) const
{
	if (wd < 0)
		return false;
	for (size_t i = 0; i < fConditions.size(); i++) {
		if (fConditions[i].parentWd == wd || fConditions[i].selfWd == wd)
			return true;
	}
	return false;
}


bool
PathUnit::HandleEvent(PathWatcher& watcher, const PathEvent& event)
{
	if (!fActive || event.wd < 0)
		return false;
	bool fired = false;
	for (size_t i = 0; i < fConditions.size(); i++) {
		PathCondition& condition = fConditions[i];
		bool onParent = condition.parentWd == event.wd;
		bool onSelf = condition.selfWd == event.wd;
		if (!onParent && !onSelf)
			continue;

		bool rearm = false;
		bool check = false;
		bool fire = false;
		if (onParent) {
			if ((event.mask & kGoneEvents) != 0)
				rearm = true;
			else if ((event.mask & kEntryEvents) != 0
				&& event.name == condition.next) {
				// the target, or a directory on the way to it, appeared
				// or went
				rearm = true;
				if (condition.nextIsTarget && !condition.IsState())
					fire = true;
			}
		}
		if (onSelf) {
			if ((event.mask & kGoneEvents) != 0)
				rearm = true;
			else if (condition.IsState()) {
				if ((event.mask & (IN_CREATE | IN_MOVED_TO)) != 0)
					check = true;
			} else if ((event.mask & self_mask(condition.kind)) != 0)
				fire = true;
		}
		if (rearm) {
			bool changed = false;
			std::string error;
			if (!_Arm(watcher, condition, changed, &error))
				fWatchError = error;
			if (changed && !condition.IsState())
				fire = true;
			check = true;
		}
		if (check && condition.IsState() && _Holds(condition))
			fire = true;
		if (fire) {
			fFired = condition.Text();
			fired = true;
		}
	}
	return fired;
}


bool
PathUnit::Recheck(PathWatcher& watcher)
{
	if (!fActive)
		return false;
	bool fired = false;
	for (size_t i = 0; i < fConditions.size(); i++) {
		PathCondition& condition = fConditions[i];
		bool changed = false;
		std::string error;
		if (!_Arm(watcher, condition, changed, &error))
			fWatchError = error;
		if (condition.IsState() ? _Holds(condition) : changed) {
			fFired = condition.Text();
			fired = true;
		}
	}
	return fired;
}


bool
PathUnit::_Holds(const PathCondition& condition) const
{
	switch (condition.kind) {
		case PathCondition::EXISTS:
			return access(condition.path.c_str(), F_OK) == 0;
		case PathCondition::EXISTS_GLOB:
		{
			glob_t matches;
			int result = glob(condition.path.c_str(), GLOB_NOSORT, NULL,
				&matches);
			bool found = result == 0 && matches.gl_pathc > 0;
			globfree(&matches);
			return found;
		}
		case PathCondition::DIRECTORY_NOT_EMPTY:
		{
			DIR* directory = opendir(condition.path.c_str());
			if (directory == NULL)
				return false;
			bool found = false;
			while (struct dirent* entry = readdir(directory)) {
				if (strcmp(entry->d_name, ".") != 0
					&& strcmp(entry->d_name, "..") != 0) {
					found = true;
					break;
				}
			}
			closedir(directory);
			return found;
		}
		case PathCondition::CHANGED:
		case PathCondition::MODIFIED:
			break;
	}
	return false;
}


bool
PathUnit::StateHolds()
{
	for (size_t i = 0; i < fConditions.size(); i++) {
		if (fConditions[i].IsState() && _Holds(fConditions[i])) {
			fFired = fConditions[i].Text();
			return true;
		}
	}
	return false;
}


std::string
PathUnit::TakeWatchError()
{
	std::string error = fWatchError;
	fWatchError.clear();
	return error;
}


bool
PathUnit::Trigger(int64_t now)
{
	fTriggers.push_back(now);
	while (!fTriggers.empty() && fTriggerLimitInterval != kInfinity
		&& now - fTriggers.front() > fTriggerLimitInterval)
		fTriggers.pop_front();
	return !(fTriggerLimitInterval != 0 && fTriggerLimitBurst > 0
		&& (int)fTriggers.size() > fTriggerLimitBurst);
}


// #pragma mark -


void
dispatch_path_events(PathWatcher& watcher, const std::vector<PathUnit*>& units,
	std::set<PathUnit*>& fired, bool* overflow)
{
	std::vector<PathEvent> events;
	watcher.Read(events);
	bool overflowed = false;
	for (size_t i = 0; i < events.size(); i++) {
		const PathEvent& event = events[i];
		if (event.wd < 0) {
			if ((event.mask & IN_Q_OVERFLOW) != 0)
				overflowed = true;
			continue;
		}
		for (size_t j = 0; j < units.size(); j++) {
			PathUnit* unit = units[j];
			if (unit->Active() && unit->Owns(event.wd)
				&& unit->HandleEvent(watcher, event))
				fired.insert(unit);
		}
	}
	if (overflowed) {
		// events were lost: every path is looked at again
		for (size_t j = 0; j < units.size(); j++) {
			if (units[j]->Active() && units[j]->Recheck(watcher))
				fired.insert(units[j]);
		}
	}
	if (overflow != NULL)
		*overflow = overflowed;
}


}	// namespace units
