/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "GvisorBundle.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <mutex>


namespace units {


const char* const kRunscPath = "/usr/libexec/launch_daemon/gvisor/runsc";
const uint64_t kDefaultOverlaySize = 64ULL * 1024 * 1024;

static const char* const kBundleBase = "/run/launch_daemon/gvisor";
static const char* const kStateRoot = "/run/launch_daemon/runsc";
static const char* const kCgroupMount = "/sys/fs/cgroup";
static const char* const kRunscPathVariable
	= "PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin";

static const int64_t kRunscCommandTimeout = 10000000LL;
	// runsc kill and delete, microseconds


/*!	Who places the sandbox in the unit's cgroup (G2 measurement, see
	"Unknowns" in docs/koan/LAUNCH-DAEMON-GVISOR.md).

	false: the launch_daemon moves runsc into the unit's cgroup before
	exec (ExecRequest::cgroupProcs, as for every unit) and runsc is told
	--ignore-cgroups. Resource limits are then written to that cgroup by
	the launch_daemon.
	true: config.json gets linux.cgroupsPath, the unit's cgroup below
	/sys/fs/cgroup, and runsc's cgroup driver places the sandbox.

	Measured rootless only: runsc took the caller's cgroupsPath as the path
	to install ("Installing cgroup path /sys/fs/cgroup/<cgroupsPath>") and
	then skipped cgroup configuration because it was rootless. Whether the
	driver applies it as root is not measured, so the launch_daemon keeps
	the placement it does for every unit.
*/
static const bool kRunscManagesCgroup = false;


GvisorSetup::GvisorSetup()
	:
	runsc(kRunscPath),
	bundleBase(kBundleBase),
	stateRoot(kStateRoot)
{
}


// #pragma mark - JSON


std::string
json_quote(const std::string& text)
{
	std::string quoted = "\"";
	for (size_t i = 0; i < text.size(); i++) {
		unsigned char c = (unsigned char)text[i];
		switch (c) {
			case '"': quoted += "\\\""; break;
			case '\\': quoted += "\\\\"; break;
			case '\b': quoted += "\\b"; break;
			case '\f': quoted += "\\f"; break;
			case '\n': quoted += "\\n"; break;
			case '\r': quoted += "\\r"; break;
			case '\t': quoted += "\\t"; break;
			default:
				if (c < 0x20 || c == 0x7f) {
					char escape[8];
					snprintf(escape, sizeof(escape), "\\u%04x", c);
					quoted += escape;
				} else
					quoted += (char)c;
						// other bytes as they are: JSON text is UTF-8
		}
	}
	return quoted + "\"";
}


/*!	Writes JSON with one member or element per line, indented by tabs. */
class JsonWriter {
public:
	JsonWriter() {}

	void BeginObject() { _Open('{'); }
	void EndObject() { _Close('}'); }
	void BeginArray() { _Open('['); }
	void EndArray() { _Close(']'); }

	void Key(const std::string& key)
	{
		_Element();
		fText += json_quote(key) + ": ";
		fAfterKey = true;
	}

	void String(const std::string& value)
	{
		_Element();
		fText += json_quote(value);
	}

	void Number(uint64_t value)
	{
		_Element();
		char text[24];
		snprintf(text, sizeof(text), "%llu", (unsigned long long)value);
		fText += text;
	}

	void Bool(bool value)
	{
		_Element();
		fText += value ? "true" : "false";
	}

	void Member(const std::string& key, const std::string& value)
		{ Key(key); String(value); }
	void Member(const std::string& key, uint64_t value)
		{ Key(key); Number(value); }
	void BoolMember(const std::string& key, bool value)
		{ Key(key); Bool(value); }

	const std::string& Text() const { return fText; }

private:
	void _Element()
	{
		if (fAfterKey) {
			fAfterKey = false;
			return;
		}
		if (fCounts.empty())
			return;
		if (fCounts.back()++ > 0)
			fText += ",";
		fText += "\n" + std::string(fCounts.size(), '\t');
	}

	void _Open(char bracket)
	{
		_Element();
		fText += bracket;
		fCounts.push_back(0);
	}

	void _Close(char bracket)
	{
		bool empty = fCounts.back() == 0;
		fCounts.pop_back();
		if (!empty)
			fText += "\n" + std::string(fCounts.size(), '\t');
		fText += bracket;
		if (fCounts.empty())
			fText += "\n";
	}

	std::string			fText;
	std::vector<int>	fCounts;	// elements so far, per open container
	bool				fAfterKey = false;
};


// #pragma mark - unit settings


bool
gvisor_overlay_size(const Unit& unit, uint64_t& bytes, std::string* error)
{
	bytes = kDefaultOverlaySize;
	std::string text = trim(unit.file.Value("Service", "X-GvisorOverlaySize"));
	if (text.empty())
		return true;

	char* end;
	errno = 0;
	unsigned long long number = strtoull(text.c_str(), &end, 10);
	bool valid = isdigit((unsigned char)text[0]) && errno == 0;
	uint64_t factor = 1;
	std::string suffix = end;
		// "64M", "64MiB", "64MB" or "67108864"
	if (!suffix.empty()) {
		switch (toupper((unsigned char)suffix[0])) {
			case 'K': factor = 1024ULL; break;
			case 'M': factor = 1024ULL * 1024; break;
			case 'G': factor = 1024ULL * 1024 * 1024; break;
			case 'T': factor = 1024ULL * 1024 * 1024 * 1024; break;
		}
		if (factor != 1) {
			suffix = suffix.substr(1);
			if (suffix == "iB")
				suffix.clear();
		}
		if (suffix == "B")
			suffix.clear();
		if (!suffix.empty())
			valid = false;
	}
	if (valid && (number == 0 || number > UINT64_MAX / factor))
		valid = false;
	if (!valid) {
		if (error != NULL)
			*error = "X-GvisorOverlaySize=" + text + ": not a size";
		return false;
	}
	bytes = number * factor;
	return true;
}


std::string
gvisor_container_id(const Unit& unit)
{
	std::string id;
	for (size_t i = 0; i < unit.name.size(); i++) {
		unsigned char c = (unsigned char)unit.name[i];
		if (isalnum(c) || c == '.' || c == '-')
			id += (char)c;
		else {
			char escape[4];
			snprintf(escape, sizeof(escape), "_%02x", c);
			id += escape;
		}
	}
	return id;
}


std::string
gvisor_bundle_directory(const Unit& unit, const GvisorSetup& setup)
{
	return setup.bundleBase + "/" + unit.name;
}


std::vector<std::string>
gvisor_writable_paths(const Unit& unit)
{
	// The directories create_unit_directories() makes and hands to the
	// unit's user.
	static const struct {
		const char*	key;
		const char*	base;
	} kDirectories[] = {
		{ "RuntimeDirectory", "/run" },
		{ "StateDirectory", "/var/lib" },
		{ "CacheDirectory", "/var/cache" },
		{ "LogsDirectory", "/var/log" },
		{ NULL, NULL }
	};

	std::vector<std::string> paths;
	for (int i = 0; kDirectories[i].key != NULL; i++) {
		std::vector<std::string> names = unit.file.Words("Service",
			kDirectories[i].key);
		for (size_t n = 0; n < names.size(); n++) {
			std::string name = expand_specifiers(names[n], unit.specifiers);
			size_t colon = name.find(':');
			if (colon != std::string::npos)
				name = name.substr(0, colon);
			if (name.empty() || name.find("..") != std::string::npos)
				continue;
			paths.push_back(std::string(kDirectories[i].base) + "/" + name);
		}
	}
	return paths;
}


std::vector<std::string>
gvisor_unmapped_keys(const Unit& unit)
{
	static const char* const kLater[] = {
		"ReadWritePaths", "BindPaths", "ReadOnlyPaths", "BindReadOnlyPaths",
		"InaccessiblePaths", "TemporaryFileSystem", "PrivateTmp",
		"CapabilityBoundingSet", "AmbientCapabilities", "TasksMax",
		"MemoryMax", "CPUWeight", "CPUQuota", "IOWeight", "SystemCallFilter",
		NULL
	};
	static const char* const kCovered[] = {
		"ProtectSystem", "ProtectHome", "ProtectKernelTunables",
		"ProtectKernelModules", "ProtectKernelLogs", "ProtectControlGroups",
		"ProtectClock", "ProtectHostname", "ProtectProc", "PrivateDevices",
		"DeviceAllow", NULL
	};

	std::vector<std::string> lines;
	for (int i = 0; kLater[i] != NULL; i++) {
		if (unit.file.Has("Service", kLater[i])) {
			lines.push_back(unit.name + ": " + kLater[i]
				+ "= not applied in the sandbox yet");
		}
	}
	for (int i = 0; kCovered[i] != NULL; i++) {
		if (unit.file.Has("Service", kCovered[i])) {
			lines.push_back(unit.name + ": " + kCovered[i]
				+ "= covered by the sandbox");
		}
	}
	return lines;
}


// #pragma mark - the bundle


static const char*
rlimit_name(int resource)
{
	switch (resource) {
		case RLIMIT_CPU: return "RLIMIT_CPU";
		case RLIMIT_FSIZE: return "RLIMIT_FSIZE";
		case RLIMIT_DATA: return "RLIMIT_DATA";
		case RLIMIT_STACK: return "RLIMIT_STACK";
		case RLIMIT_CORE: return "RLIMIT_CORE";
		case RLIMIT_RSS: return "RLIMIT_RSS";
		case RLIMIT_NOFILE: return "RLIMIT_NOFILE";
		case RLIMIT_AS: return "RLIMIT_AS";
		case RLIMIT_NPROC: return "RLIMIT_NPROC";
		case RLIMIT_MEMLOCK: return "RLIMIT_MEMLOCK";
		case RLIMIT_LOCKS: return "RLIMIT_LOCKS";
		case RLIMIT_SIGPENDING: return "RLIMIT_SIGPENDING";
		case RLIMIT_MSGQUEUE: return "RLIMIT_MSGQUEUE";
		case RLIMIT_NICE: return "RLIMIT_NICE";
		case RLIMIT_RTPRIO: return "RLIMIT_RTPRIO";
		case RLIMIT_RTTIME: return "RLIMIT_RTTIME";
	}
	return NULL;
}


static std::string
cgroup_path(const std::string& cgroupProcs)
{
	// ".../launch_daemon/<unit>/cgroup.procs" -> "/launch_daemon/<unit>"
	std::string path = cgroupProcs;
	size_t slash = path.rfind('/');
	if (slash != std::string::npos)
		path = path.substr(0, slash);
	size_t mount = strlen(kCgroupMount);
	if (path.compare(0, mount, kCgroupMount) == 0)
		path = path.substr(mount);
	return path;
}


/*!	The bundle follows the OCI runtime specification (config.md,
	config-linux.md). The root is the host's /: runsc's --overlay2 keeps the
	sandbox's writes in memory. root.readonly stays false: measured with
	runsc release-20261130.0, a read-only root has no overlay and every
	write fails with EROFS.
*/
std::string
gvisor_bundle_json(const Unit& unit, const ExecRequest& request)
{
	JsonWriter json;
	json.BeginObject();
	json.Member("ociVersion", "1.0.2");

	json.Key("process");
	json.BeginObject();
	json.BoolMember("terminal", false);

	json.Key("user");
	json.BeginObject();
	uid_t uid = request.dropPrivileges ? request.uid : 0;
	gid_t gid = request.dropPrivileges ? request.gid : 0;
	json.Member("uid", (uint64_t)uid);
	json.Member("gid", (uint64_t)gid);
	json.Member("umask", (uint64_t)request.umask);
	if (request.dropPrivileges && !request.groups.empty()) {
		json.Key("additionalGids");
		json.BeginArray();
		for (size_t i = 0; i < request.groups.size(); i++)
			json.Number((uint64_t)request.groups[i]);
		json.EndArray();
	}
	json.EndObject();

	// OCI has no argv[0] of its own: args[0] is what is executed.
	json.Key("args");
	json.BeginArray();
	for (size_t i = 0; i < request.arguments.size(); i++)
		json.String(i == 0 ? request.path : request.arguments[i]);
	json.EndArray();

	json.Key("env");
	json.BeginArray();
	for (size_t i = 0; i < request.environment.size(); i++)
		json.String(request.environment[i]);
	json.EndArray();

	json.Member("cwd", request.workingDirectory);

	if (!request.limits.empty()) {
		json.Key("rlimits");
		json.BeginArray();
		for (size_t i = 0; i < request.limits.size(); i++) {
			const char* name = rlimit_name(request.limits[i].first);
			if (name == NULL)
				continue;
			json.BeginObject();
			json.Member("type", name);
			json.Member("hard", (uint64_t)request.limits[i].second.rlim_max);
			json.Member("soft", (uint64_t)request.limits[i].second.rlim_cur);
			json.EndObject();
		}
		json.EndArray();
	}
	json.BoolMember("noNewPrivileges", request.noNewPrivileges);
	json.EndObject();

	// Measured: without it the service's hostname is empty (with or
	// without a uts namespace).
	if (!unit.specifiers.hostName.empty())
		json.Member("hostname", unit.specifiers.hostName);

	json.Key("root");
	json.BeginObject();
	json.Member("path", "/");
	json.BoolMember("readonly", false);
	json.EndObject();

	json.Key("mounts");
	json.BeginArray();
	json.BeginObject();
	json.Member("destination", "/proc");
	json.Member("type", "proc");
	json.Member("source", "proc");
	json.EndObject();
	json.BeginObject();
	json.Member("destination", "/sys");
	json.Member("type", "sysfs");
	json.Member("source", "sysfs");
	json.Key("options");
	json.BeginArray();
	json.String("nosuid");
	json.String("noexec");
	json.String("nodev");
	json.String("ro");
	json.EndArray();
	json.EndObject();
	std::vector<std::string> writable = gvisor_writable_paths(unit);
	for (size_t i = 0; i < writable.size(); i++) {
		// The same path inside: the root is the host's /, and runsc
		// cannot create a missing mount point in it.
		json.BeginObject();
		json.Member("destination", writable[i]);
		json.Member("type", "bind");
		json.Member("source", writable[i]);
		json.Key("options");
		json.BeginArray();
		json.String("rbind");
		json.String("rw");
		json.EndArray();
		json.EndObject();
	}
	json.EndArray();

	json.Key("linux");
	json.BeginObject();
	json.Key("namespaces");
	json.BeginArray();
	static const char* const kNamespaces[] = { "pid", "ipc", "uts", "mount",
		NULL };
	for (int i = 0; kNamespaces[i] != NULL; i++) {
		json.BeginObject();
		json.Member("type", kNamespaces[i]);
		json.EndObject();
	}
	json.EndArray();
	if (kRunscManagesCgroup && !request.cgroupProcs.empty())
		json.Member("cgroupsPath", cgroup_path(request.cgroupProcs));
	json.EndObject();

	json.EndObject();
	return json.Text();
}


std::vector<std::string>
gvisor_global_flags(const Unit& unit, const GvisorSetup& setup,
	uint64_t overlaySize, const char* platform)
{
	std::vector<std::string> flags;
	flags.push_back(setup.runsc);
	flags.push_back("--root=" + setup.stateRoot);
	flags.push_back(std::string("--platform=") + platform);
	flags.push_back(unit.file.Bool("Service", "PrivateNetwork", false)
		? "--network=none" : "--network=host");
	char overlay[64];
	snprintf(overlay, sizeof(overlay), "--overlay2=root:memory,size=%llu",
		(unsigned long long)overlaySize);
	flags.push_back(overlay);
	if (!kRunscManagesCgroup)
		flags.push_back("--ignore-cgroups");
	flags.insert(flags.end(), setup.extraFlags.begin(),
		setup.extraFlags.end());
	return flags;
}


static bool
make_directories(const std::string& path, mode_t mode)
{
	for (size_t slash = path.find('/', 1); ; slash = path.find('/', slash + 1)) {
		std::string part = slash == std::string::npos ? path
			: path.substr(0, slash);
		if (mkdir(part.c_str(), mode) != 0 && errno != EEXIST)
			return false;
		if (slash == std::string::npos)
			return true;
	}
}


static bool
write_text(const std::string& path, const std::string& text,
	std::string* error)
{
	std::string temporary = path + ".tmp";
	int fd = open(temporary.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC,
		0600);
	bool ok = fd >= 0;
	size_t done = 0;
	while (ok && done < text.size()) {
		ssize_t bytes = write(fd, text.data() + done, text.size() - done);
		if (bytes < 0 && errno == EINTR)
			continue;
		if (bytes <= 0)
			ok = false;
		else
			done += bytes;
	}
	if (fd >= 0 && close(fd) != 0)
		ok = false;
	if (ok && rename(temporary.c_str(), path.c_str()) != 0)
		ok = false;
	if (!ok) {
		if (error != NULL)
			*error = path + ": " + strerror(errno);
		unlink(temporary.c_str());
	}
	return ok;
}


bool
gvisor_prepare(const Unit& unit, const GvisorSetup& setup,
	ExecRequest& request, std::string* error, const char* platform)
{
	if (access(setup.runsc.c_str(), X_OK) != 0) {
		if (error != NULL)
			*error = "runsc not installed (" + setup.runsc + ")";
		return false;
	}
	uint64_t overlaySize;
	if (!gvisor_overlay_size(unit, overlaySize, error))
		return false;

	std::string directory = gvisor_bundle_directory(unit, setup);
	if (!make_directories(directory, 0700)
		|| !make_directories(setup.stateRoot, 0700)) {
		if (error != NULL)
			*error = directory + ": " + strerror(errno);
		return false;
	}
	if (!write_text(directory + "/config.json",
			gvisor_bundle_json(unit, request), error))
		return false;

	// From here on the request starts runsc; what config.json carries is
	// not applied to runsc as well.
	request.arguments = gvisor_global_flags(unit, setup, overlaySize,
		platform);
	request.arguments.push_back("run");
	request.arguments.push_back("--bundle=" + directory);
	request.arguments.push_back("--pid-file=" + directory + "/runsc.pid");
	request.arguments.push_back(gvisor_container_id(unit));
	request.path = setup.runsc;
	request.environment.clear();
	request.environment.push_back(kRunscPathVariable);
	request.dropPrivileges = false;
	request.uid = 0;
	request.gid = 0;
	request.groups.clear();
	request.workingDirectory = "/";
	request.workingDirectoryOptional = false;
	request.umask = 022;
	request.limits.clear();
	request.noNewPrivileges = false;
	if (kRunscManagesCgroup)
		request.cgroupProcs.clear();
	return true;
}


// #pragma mark - running containers


static bool
run_runsc(const Unit& unit, const GvisorSetup& setup,
	const std::vector<std::string>& command, std::string* error)
{
	ExecRequest request;
	request.path = setup.runsc;
	request.arguments = gvisor_global_flags(unit, setup, kDefaultOverlaySize);
	request.arguments.insert(request.arguments.end(), command.begin(),
		command.end());
	request.environment.push_back(kRunscPathVariable);
	request.workingDirectory = "/";
	request.output.kind = StdioSpec::NONE;
	request.error.kind = StdioSpec::NONE;

	int pidfd;
	pid_t pid = spawn_process(request, &pidfd, error);
	if (pid < 0)
		return false;
	int exitCode, exitSignal;
	bool done = wait_child(pidfd, pid, kRunscCommandTimeout, exitCode,
		exitSignal);
	if (!done) {
		kill(pid, SIGKILL);
		wait_child(pidfd, pid, kInfinity, exitCode, exitSignal);
	}
	if (pidfd >= 0)
		close(pidfd);
	if (!done || exitCode != 0 || exitSignal != 0) {
		if (error != NULL) {
			char reason[64];
			snprintf(reason, sizeof(reason), "runsc %s: exit %d, signal %d",
				command.empty() ? "" : command[0].c_str(), exitCode,
				exitSignal);
			*error = done ? reason : "runsc timed out";
		}
		return false;
	}
	return true;
}


bool
gvisor_kill(const Unit& unit, const GvisorSetup& setup, int signal, bool all,
	std::string* error)
{
	std::vector<std::string> command;
	command.push_back("kill");
	if (all)
		command.push_back("--all");
	command.push_back(gvisor_container_id(unit));
	char number[16];
	snprintf(number, sizeof(number), "%d", signal);
	command.push_back(number);
	return run_runsc(unit, setup, command, error);
}


void
gvisor_delete(const Unit& unit, const GvisorSetup& setup)
{
	if (access(setup.runsc.c_str(), X_OK) != 0)
		return;
	std::vector<std::string> command;
	command.push_back("delete");
	command.push_back("--force");
	command.push_back(gvisor_container_id(unit));
	run_runsc(unit, setup, command, NULL);
		// succeeds when there is no such container
}


void
gvisor_cleanup(const Unit& unit, const GvisorSetup& setup)
{
	gvisor_delete(unit, setup);
	std::string directory = gvisor_bundle_directory(unit, setup);
	unlink((directory + "/config.json").c_str());
	unlink((directory + "/config.json.tmp").c_str());
	unlink((directory + "/runsc.pid").c_str());
	rmdir(directory.c_str());
}


// #pragma mark - KVM start failures


/*!	How a "runsc run" with --platform=kvm that failed before the service
	ran is told from a service that ran and failed (G7, measured with runsc
	release-20261130.0, rootless, KVM_CREATE_VM or KVM_GET_API_VERSION made
	to fail with EPERM by a seccomp filter around runsc):

	- runsc exited with status 128 (not by a signal), and
	- its standard error, which is also the service's, has a line that
	  starts with "running container: ", runsc's own error for "run"
	  (with --network=none: "running container: starting container:
	  setting up network: ... the sandbox exited before the container
	  started", with host: "running container: starting container:
	  starting root container: ... the sandbox exited before the container
	  started").

	Neither alone is enough: a service can exit 128 itself (runsc then
	exits 128 and writes nothing), and runsc's pid file is written in both
	cases. A service that cannot be executed in the sandbox at all
	("running container: ... failed to load <path>") meets the signal too;
	its one retry with systrap then fails the same way.
*/
static const int kRunscOwnFailureStatus = 128;
static const char* const kRunscRunErrorPrefix = "running container: ";


std::string
gvisor_run_error(const std::string& output)
{
	size_t prefix = strlen(kRunscRunErrorPrefix);
	size_t start = 0;
	std::string found;
	while (start < output.size()) {
		size_t end = output.find('\n', start);
		if (end == std::string::npos)
			end = output.size();
		if (output.compare(start, prefix, kRunscRunErrorPrefix) == 0)
			found = output.substr(start, end - start);
		start = end + 1;
	}
	return found;
}


bool
gvisor_kvm_start_failed(int exitCode, int exitSignal,
	const std::string& output)
{
	return exitSignal == 0 && exitCode == kRunscOwnFailureStatus
		&& !gvisor_run_error(output).empty();
}


std::string
gvisor_version(const GvisorSetup& setup)
{
	static std::mutex sLock;
	static std::string sPath;
	static struct timespec sModified;
	static std::string sVersion;

	struct stat info;
	if (stat(setup.runsc.c_str(), &info) != 0
		|| access(setup.runsc.c_str(), X_OK) != 0)
		return "";
	{
		std::lock_guard<std::mutex> locker(sLock);
		if (sPath == setup.runsc && sModified.tv_sec == info.st_mtim.tv_sec
			&& sModified.tv_nsec == info.st_mtim.tv_nsec)
			return sVersion;
	}

	if (!make_directories(setup.stateRoot, 0700))
		return "";
	char name[64];
	snprintf(name, sizeof(name), "/version.%d", (int)getpid());
	std::string file = setup.stateRoot + name;
	ExecRequest request;
	request.path = setup.runsc;
	request.arguments.push_back(setup.runsc);
	request.arguments.push_back("--version");
	request.environment.push_back(kRunscPathVariable);
	request.workingDirectory = "/";
	request.output.kind = StdioSpec::FILE_TRUNCATE;
	request.output.path = file;
	request.error.kind = StdioSpec::NONE;

	std::string version;
	int pidfd;
	pid_t pid = spawn_process(request, &pidfd, NULL);
	if (pid > 0) {
		int exitCode, exitSignal;
		bool done = wait_child(pidfd, pid, kRunscCommandTimeout, exitCode,
			exitSignal);
		if (!done) {
			kill(pid, SIGKILL);
			wait_child(pidfd, pid, kInfinity, exitCode, exitSignal);
		}
		if (pidfd >= 0)
			close(pidfd);
		// "runsc version release-20261130.0" on the first line
		char line[256] = "";
		FILE* stream = fopen(file.c_str(), "re");
		if (stream != NULL) {
			if (fgets(line, sizeof(line), stream) == NULL)
				line[0] = '\0';
			fclose(stream);
		}
		std::string text = line;
		static const char* const kPrefix = "runsc version ";
		if (done && exitCode == 0
			&& text.compare(0, strlen(kPrefix), kPrefix) == 0) {
			version = trim(text.substr(strlen(kPrefix)));
		}
	}
	unlink(file.c_str());

	std::lock_guard<std::mutex> locker(sLock);
	sPath = setup.runsc;
	sModified = info.st_mtim;
	sVersion = version;
	return version;
}


void
gvisor_exit_status(int& exitCode, int& exitSignal)
{
	// Measured: a service killed by SIGKILL made "runsc run" exit 137.
	if (exitSignal == 0 && exitCode > 128 && exitCode < 128 + 65) {
		exitSignal = exitCode - 128;
		exitCode = -1;
	}
}


}	// namespace units
