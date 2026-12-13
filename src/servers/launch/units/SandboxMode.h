/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef LAUNCH_UNITS_SANDBOX_MODE_H
#define LAUNCH_UNITS_SANDBOX_MODE_H


//!	Which sandbox a start of a [Sandboxed] unit uses
//!	(docs/koan/LAUNCH-DAEMON-GVISOR.md, "Sandbox modes", phase G7):
//!	gVisor with KVM, gVisor with systrap, or none (the unit is refused).
//!	POSIX and Linux only: launch_unit_test runs it on the build host.


#include <functional>
#include <string>


namespace units {


enum SandboxMode {
	SANDBOX_NONE,			// runsc missing: the unit is refused
	SANDBOX_GVISOR_KVM,
	SANDBOX_GVISOR_SYSTRAP
};

const char* sandbox_mode_name(SandboxMode mode);
	// "gvisor-kvm", "gvisor-systrap", "none"
SandboxMode sandbox_mode(const std::string& name);
	// SANDBOX_NONE for an unknown name
const char* sandbox_mode_platform(SandboxMode mode);
	// runsc's --platform: "kvm", "systrap"; NULL for none

extern const char* const kKvmDevice;		// "/dev/kvm"
extern const char* const kNoSandboxError;	// "no sandbox available"


/*!	The checks behind the choice. KVM is checked only when runsc is
	installed. The host test replaces them.
*/
struct SandboxProbes {
	std::function<bool()> runscInstalled;
	std::function<bool(std::string* problem)> kvmUsable;
		// \a problem: why not, for the log and unitctl
};

/*!	Probes of this machine: runsc at \a runsc executable, kvm_usable() of
	\a kvmDevice. */
SandboxProbes system_sandbox_probes(const std::string& runsc,
	const std::string& kvmDevice = kKvmDevice);


struct SandboxChoice {
	SandboxMode			mode;
	std::string			fallback;
		// why a weaker mode than gvisor-kvm, "" for gvisor-kvm
	std::string			kvmProblem;
		// why KVM is not usable, "" when usable or not checked
	bool				runsc;
	bool				kvm;
	bool				kvmChecked;

						SandboxChoice();
};

/*!	The strongest mode the probes allow, in the order of the spec's
	table: gvisor-kvm, gvisor-systrap, none. */
SandboxChoice choose_sandbox_mode(const SandboxProbes& probes);


/*!	Whether \a device can be opened read-write and answers
	KVM_GET_API_VERSION with KVM_API_VERSION (the kernel's
	Documentation/virt/kvm/api.rst: other versions are not to be used).
	\a problem says why not.
*/
bool kvm_usable(const std::string& device, std::string* problem);


}	// namespace units


#endif	// LAUNCH_UNITS_SANDBOX_MODE_H
