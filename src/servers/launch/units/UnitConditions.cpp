/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "UnitConditions.h"

#include <dirent.h>
#include <fstream>
#include <glob.h>
#include <sstream>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/utsname.h>
#include <unistd.h>


namespace units {


static std::string
read_first_line(const std::string& path)
{
	std::ifstream stream(path.c_str());
	std::string line;
	if (stream)
		std::getline(stream, line);
	return trim(line);
}


static std::string
read_all(const std::string& path)
{
	std::ifstream stream(path.c_str());
	std::stringstream buffer;
	if (stream)
		buffer << stream.rdbuf();
	return buffer.str();
}


ConditionContext::ConditionContext()
{
}


void
ConditionContext::Detect()
{
	commandLine = trim(read_all(root + "/proc/cmdline"));

	struct utsname name;
	if (uname(&name) == 0) {
		std::string machine = name.machine;
		if (machine == "x86_64")
			architecture = "x86-64";
		else if (machine == "aarch64")
			architecture = "arm64";
		else if (machine == "riscv64")
			architecture = "riscv64";
		else
			architecture = machine;
		hostName = name.nodename;
	}

	// systemd-detect-virt, the parts this image can meet.
	std::string vendor = read_first_line(root + "/sys/class/dmi/id/sys_vendor");
	std::string product = read_first_line(
		root + "/sys/class/dmi/id/product_name");
	std::string cpuinfo = read_all(root + "/proc/cpuinfo");
	bool hypervisor = cpuinfo.find(" hypervisor") != std::string::npos;
	if (vendor == "QEMU" || product.find("KVM") != std::string::npos) {
		virtualization.insert("qemu");
		if (hypervisor)
			virtualization.insert("kvm");
	} else if (vendor.find("VMware") != std::string::npos)
		virtualization.insert("vmware");
	else if (vendor.find("Microsoft") != std::string::npos)
		virtualization.insert("microsoft");
	else if (vendor.find("innotek") != std::string::npos
		|| product.find("VirtualBox") != std::string::npos)
		virtualization.insert("oracle");
	else if (vendor.find("Xen") != std::string::npos
		|| access((root + "/proc/xen").c_str(), F_OK) == 0)
		virtualization.insert("xen");
	else if (vendor.find("Bochs") != std::string::npos)
		virtualization.insert("bochs");
	else if (vendor.find("Amazon") != std::string::npos)
		virtualization.insert("amazon");
	else if (hypervisor)
		virtualization.insert("vm-other");
	if (!virtualization.empty())
		virtualization.insert("vm");

	if (access((root + "/run/.containerenv").c_str(), F_OK) == 0
		|| access((root + "/.dockerenv").c_str(), F_OK) == 0) {
		virtualization.insert("container");
	}
}


// #pragma mark - single conditions


static bool
path_exists(const ConditionContext& context, const std::string& path)
{
	return access((context.root + path).c_str(), F_OK) == 0;
}


static bool
kernel_command_line_has(const std::string& commandLine,
	const std::string& value)
{
	std::istringstream stream(commandLine);
	std::string word;
	bool assignment = value.find('=') != std::string::npos;
	while (stream >> word) {
		if (word == value)
			return true;
		if (!assignment && word.compare(0, value.size() + 1, value + "=") == 0)
			return true;
	}
	return false;
}


static bool
is_mount_point(const ConditionContext& context, const std::string& path)
{
	std::string mounts = read_all(context.root + "/proc/self/mountinfo");
	std::istringstream stream(mounts);
	std::string line;
	while (std::getline(stream, line)) {
		std::istringstream fields(line);
		std::string id, parent, device, root, mountPoint;
		fields >> id >> parent >> device >> root >> mountPoint;
		if (mountPoint == path)
			return true;
	}
	return false;
}


static bool
needs_update(const ConditionContext& context, const std::string& directory)
{
	// systemd-update-done touches /etc/.updated and /var/.updated with
	// /usr's time; an update of /usr makes /usr newer.
	struct stat usr;
	struct stat updated;
	if (stat((context.root + "/usr").c_str(), &usr) != 0)
		return false;
	if (stat((context.root + directory + "/.updated").c_str(), &updated) != 0)
		return true;
	return usr.st_mtim.tv_sec > updated.st_mtim.tv_sec
		|| (usr.st_mtim.tv_sec == updated.st_mtim.tv_sec
			&& usr.st_mtim.tv_nsec > updated.st_mtim.tv_nsec);
}


static bool
security_enabled(const ConditionContext& context, const std::string& name)
{
	if (name == "selinux")
		return path_exists(context, "/sys/fs/selinux/enforce");
	if (name == "apparmor") {
		return read_first_line(context.root
			+ "/sys/module/apparmor/parameters/enabled") == "Y";
	}
	if (name == "smack")
		return path_exists(context, "/sys/fs/smackfs");
	if (name == "ima")
		return path_exists(context, "/sys/kernel/security/ima");
	if (name == "tomoyo")
		return path_exists(context, "/sys/kernel/security/tomoyo");
	if (name == "audit")
		return path_exists(context, "/proc/self/loginuid");
	if (name == "tpm2")
		return path_exists(context, "/sys/class/tpmrm/tpmrm0");
	return false;
}


static bool
on_ac_power(const ConditionContext& context)
{
	std::string base = context.root + "/sys/class/power_supply";
	DIR* directory = opendir(base.c_str());
	if (directory == NULL)
		return true;
	bool sawMains = false;
	bool online = false;
	while (struct dirent* entry = readdir(directory)) {
		if (entry->d_name[0] == '.')
			continue;
		std::string path = base + "/" + entry->d_name;
		if (read_first_line(path + "/type") != "Mains")
			continue;
		sawMains = true;
		if (read_first_line(path + "/online") == "1")
			online = true;
	}
	closedir(directory);
	return !sawMains || online;
}


/*!	-1: unknown condition name. */
static int
evaluate(const std::string& name, const std::string& value,
	const ConditionContext& context)
{
	if (name == "PathExists")
		return path_exists(context, value);
	if (name == "PathExistsGlob") {
		glob_t matches;
		int result = glob((context.root + value).c_str(), GLOB_NOSORT, NULL,
			&matches);
		bool found = result == 0 && matches.gl_pathc > 0;
		globfree(&matches);
		return found;
	}
	if (name == "PathIsDirectory") {
		struct stat st;
		return stat((context.root + value).c_str(), &st) == 0
			&& S_ISDIR(st.st_mode);
	}
	if (name == "PathIsSymbolicLink") {
		struct stat st;
		return lstat((context.root + value).c_str(), &st) == 0
			&& S_ISLNK(st.st_mode);
	}
	if (name == "PathIsMountPoint")
		return is_mount_point(context, value);
	if (name == "PathIsReadWrite") {
		struct statvfs info;
		return statvfs((context.root + value).c_str(), &info) == 0
			&& (info.f_flag & ST_RDONLY) == 0;
	}
	if (name == "DirectoryNotEmpty") {
		DIR* directory = opendir((context.root + value).c_str());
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
	if (name == "FileNotEmpty") {
		struct stat st;
		return stat((context.root + value).c_str(), &st) == 0
			&& S_ISREG(st.st_mode) && st.st_size > 0;
	}
	if (name == "FileIsExecutable") {
		struct stat st;
		return stat((context.root + value).c_str(), &st) == 0
			&& S_ISREG(st.st_mode) && (st.st_mode & 0111) != 0;
	}
	if (name == "KernelCommandLine")
		return kernel_command_line_has(context.commandLine, value);
	if (name == "Virtualization") {
		bool yes;
		if (parse_bool(value, yes))
			return yes != context.virtualization.empty();
		if (value == "private-users")
			return false;
		return context.virtualization.find(value)
			!= context.virtualization.end();
	}
	if (name == "Architecture")
		return value == context.architecture || value == "native";
	if (name == "Host") {
		return value == context.hostName
			|| value == read_first_line(context.root + "/etc/machine-id");
	}
	if (name == "FirstBoot") {
		bool yes;
		if (!parse_bool(value, yes))
			return -1;
		std::string id = read_first_line(context.root + "/etc/machine-id");
		bool first = !path_exists(context, "/etc/machine-id") || id.empty()
			|| id == "uninitialized";
		return first == yes;
	}
	if (name == "NeedsUpdate")
		return needs_update(context, value);
	if (name == "Capability") {
		// Units run as root with every capability.
		return true;
	}
	if (name == "Security")
		return security_enabled(context, value);
	if (name == "ACPower") {
		bool yes;
		if (!parse_bool(value, yes))
			return -1;
		return on_ac_power(context) == yes;
	}
	if (name == "Credential" || name == "Environment")
		return false;
	return -1;
}


// #pragma mark -


ConditionResult
check_conditions(const Unit& unit, const ConditionContext& context)
{
	ConditionResult result;
	std::vector<std::string> keys = unit.file.Keys("Unit");

	static const char* const kKinds[] = { "Condition", "Assert" };
	for (int kind = 0; kind < 2; kind++) {
		bool anyTriggering = false;
		bool triggeringMet = false;
		std::string triggeringReason;

		for (size_t k = 0; k < keys.size(); k++) {
			const std::string& key = keys[k];
			size_t length = strlen(kKinds[kind]);
			if (key.compare(0, length, kKinds[kind]) != 0)
				continue;
			std::string name = key.substr(length);

			std::vector<std::string> values = unit.file.Values("Unit", key);
			for (size_t v = 0; v < values.size(); v++) {
				std::string value = expand_specifiers(values[v],
					unit.specifiers);
				bool triggering = false;
				bool negate = false;
				size_t start = 0;
				while (start < value.size()
					&& (value[start] == '|' || value[start] == '!')) {
					if (value[start] == '|')
						triggering = true;
					else
						negate = !negate;
					start++;
				}
				value = value.substr(start);

				int met = evaluate(name, value, context);
				if (met < 0) {
					result.unknown.push_back(key);
					continue;
				}
				bool ok = negate ? !met : met != 0;

				std::string reason = key + "=" + values[v];
				if (triggering) {
					anyTriggering = true;
					if (ok)
						triggeringMet = true;
					else
						triggeringReason = reason;
					continue;
				}
				if (!ok) {
					result.outcome = kind == 0 ? ConditionResult::SKIP
						: ConditionResult::FAIL;
					result.reason = reason;
					return result;
				}
			}
		}
		if (anyTriggering && !triggeringMet) {
			result.outcome = kind == 0 ? ConditionResult::SKIP
				: ConditionResult::FAIL;
			result.reason = "none of the | conditions holds ("
				+ triggeringReason + ")";
			return result;
		}
	}
	return result;
}


}	// namespace units
