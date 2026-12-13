/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "SandboxMode.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/kvm.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>


namespace units {


const char* const kKvmDevice = "/dev/kvm";
const char* const kNoSandboxError = "no sandbox available";


static const struct {
	SandboxMode	mode;
	const char*	name;
	const char*	platform;
} kModes[] = {
	{ SANDBOX_GVISOR_KVM, "gvisor-kvm", "kvm" },
	{ SANDBOX_GVISOR_SYSTRAP, "gvisor-systrap", "systrap" },
	{ SANDBOX_NONE, "none", NULL },
	{ SANDBOX_NONE, NULL, NULL }
};


const char*
sandbox_mode_name(SandboxMode mode)
{
	for (int i = 0; kModes[i].name != NULL; i++) {
		if (kModes[i].mode == mode)
			return kModes[i].name;
	}
	return "none";
}


SandboxMode
sandbox_mode(const std::string& name)
{
	for (int i = 0; kModes[i].name != NULL; i++) {
		if (name == kModes[i].name)
			return kModes[i].mode;
	}
	return SANDBOX_NONE;
}


const char*
sandbox_mode_platform(SandboxMode mode)
{
	for (int i = 0; kModes[i].name != NULL; i++) {
		if (kModes[i].mode == mode)
			return kModes[i].platform;
	}
	return NULL;
}


SandboxChoice::SandboxChoice()
	:
	mode(SANDBOX_NONE),
	runsc(false),
	kvm(false),
	kvmChecked(false)
{
}


SandboxChoice
choose_sandbox_mode(const SandboxProbes& probes)
{
	SandboxChoice choice;
	choice.runsc = probes.runscInstalled && probes.runscInstalled();
	if (!choice.runsc) {
		choice.mode = SANDBOX_NONE;
		choice.fallback = kNoSandboxError;
		return choice;
	}

	std::string problem;
	choice.kvmChecked = true;
	choice.kvm = probes.kvmUsable && probes.kvmUsable(&problem);
	if (choice.kvm) {
		choice.mode = SANDBOX_GVISOR_KVM;
		return choice;
	}
	choice.kvmProblem = problem.empty() ? "not checked" : problem;
	choice.mode = SANDBOX_GVISOR_SYSTRAP;
	choice.fallback = "KVM not usable: " + choice.kvmProblem;
	return choice;
}


bool
kvm_usable(const std::string& device, std::string* problem)
{
	int fd = open(device.c_str(), O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		if (problem != NULL)
			*problem = device + ": " + strerror(errno);
		return false;
	}
	// KVM_GET_API_VERSION takes no argument and returns the version
	// (Documentation/virt/kvm/api.rst, "KVM_GET_API_VERSION").
	int version = ioctl(fd, KVM_GET_API_VERSION, 0);
	int error = errno;
	close(fd);
	if (version < 0) {
		if (problem != NULL)
			*problem = "KVM_GET_API_VERSION: " + std::string(strerror(error));
		return false;
	}
	if (version != KVM_API_VERSION) {
		if (problem != NULL) {
			char text[64];
			snprintf(text, sizeof(text), "KVM API version %d, not %d",
				version, KVM_API_VERSION);
			*problem = text;
		}
		return false;
	}
	return true;
}


SandboxProbes
system_sandbox_probes(const std::string& runsc, const std::string& kvmDevice)
{
	SandboxProbes probes;
	probes.runscInstalled = [runsc]() {
		return access(runsc.c_str(), X_OK) == 0;
	};
	probes.kvmUsable = [kvmDevice](std::string* problem) {
		return kvm_usable(kvmDevice, problem);
	};
	return probes;
}


}	// namespace units
