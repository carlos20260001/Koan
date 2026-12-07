/*
 * Copyright 2026, Koan contributors. All rights reserved.
 * Distributed under the terms of the MIT License.
 */

/*!	PID 1 for booting Linux with the launch_daemon instead of systemd.

	On Haiku the kernel mounts the boot volume and /dev and then starts the
	launch_daemon as the first userland team. On Linux this program plays
	that part: the kernel runs it as init (GRUB's "launch_daemon" entry
	passes init=/system/servers/launch_init), it prepares what the
	launch_daemon needs and starts it, then stays behind as PID 1.

	It cannot be the launch_daemon itself: every program linked against
	libroot2 opens /dev/nexus in a constructor and exits when the Nexus
	module is not loaded yet, and loading it is part of this stage. So this
	file uses libc only.

	Order:
	 1. API file systems (/proc, /sys, /dev, /dev/pts, /dev/shm, /run,
	    cgroup2, efivarfs), the /dev/fd links, hostname, fstab, swap, lo.
	 2. Kernel modules from modules-load.d (Nexus among them).
	 3. udev: systemd-udevd as a daemon, coldplug, settle.
	 4. The D-Bus system bus.
	 5. /system/servers/launch_daemon, which reads /system/data/launch and
	    starts the login session (LaunchDaemon.cpp, _StartAutologinSession).

	PID 1 then reaps orphans and restarts the launch_daemon if it dies.
	Signals (the same as BusyBox init, so its tools work):
	  SIGUSR2, SIGPWR  power off      SIGTERM, SIGINT  reboot
	  SIGUSR1          halt           (Ctrl-Alt-Del sends SIGINT)
	libroot2's _kern_shutdown() sends them when systemd is not running.

	The boot splash (src/system/boot_splash) gets the stages systemd's units
	give it (data/boot_splash/systemd): the initramfs lights 1 and 2, this
	file 3 to 6, the janus job 7, and app_server ends it after its first
	mode set. Only with "splash" on the command line, as there.

	Kernel command line:
	  launch.verbose  launch_daemon output goes to the console, not to
	                  /var/log/launch_daemon.log
	  launch.shell    start a root shell on the console instead of the
	                  launch_daemon (rescue)
*/

#ifndef _GNU_SOURCE
#	define _GNU_SOURCE
#endif

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>


#define LAUNCH_DAEMON_PATH	"/system/servers/launch_daemon"
#define LAUNCH_DAEMON_LOG	"/var/log/launch_daemon.log"

static const char* const kDefaultPath
	= "/system/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin";

static char sCommandLine[4096];
static pid_t sDaemon = -1;
static bool sShuttingDown = false;


static void
say(const char* format, ...)
{
	char buffer[512];
	va_list args;
	va_start(args, format);
	vsnprintf(buffer, sizeof(buffer), format, args);
	va_end(args);

	// The console may be a serial line: one write per line.
	dprintf(STDERR_FILENO, "launch_init: %s\n", buffer);
}


static bool
command_line_has(const char* option)
{
	size_t length = strlen(option);
	const char* position = sCommandLine;
	while ((position = strstr(position, option)) != NULL) {
		bool startOK = position == sCommandLine || position[-1] == ' ';
		char end = position[length];
		if (startOK && (end == '\0' || end == ' ' || end == '\n'
				|| end == '='))
			return true;
		position += length;
	}
	return false;
}


static void
read_command_line(void)
{
	int fd = open("/proc/cmdline", O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return;
	ssize_t bytes = read(fd, sCommandLine, sizeof(sCommandLine) - 1);
	close(fd);
	if (bytes > 0)
		sCommandLine[bytes] = '\0';
}


// #pragma mark - file systems


static bool
is_mount_point(const char* path)
{
	struct stat st;
	struct stat parent;
	char parentPath[512];
	snprintf(parentPath, sizeof(parentPath), "%s/..", path);
	if (stat(path, &st) != 0 || stat(parentPath, &parent) != 0)
		return false;
	return st.st_dev != parent.st_dev || st.st_ino == parent.st_ino;
}


static void
mount_api(const char* source, const char* target, const char* type,
	unsigned long flags, const char* options)
{
	mkdir(target, 0755);
	if (is_mount_point(target))
		return;
	if (mount(source, target, type, flags, options) != 0
		&& errno != EBUSY) {
		say("mount %s on %s: %s", type, target, strerror(errno));
	}
}


static void
mount_api_file_systems(void)
{
	const unsigned long kSecure = MS_NOSUID | MS_NODEV | MS_NOEXEC;

	// The initramfs moves /dev, /proc, /sys and /run into the root; these
	// only cover a boot without one.
	mount_api("devtmpfs", "/dev", "devtmpfs", MS_NOSUID, "mode=0755");
	mount_api("proc", "/proc", "proc", kSecure, NULL);
	mount_api("sysfs", "/sys", "sysfs", kSecure, NULL);
	mount_api("tmpfs", "/run", "tmpfs", MS_NOSUID | MS_NODEV, "mode=0755");

	mount_api("devpts", "/dev/pts", "devpts", MS_NOSUID | MS_NOEXEC,
		"gid=5,mode=0620,ptmxmode=0666");
	mount_api("tmpfs", "/dev/shm", "tmpfs", MS_NOSUID | MS_NODEV,
		"mode=1777");
	mount_api("cgroup2", "/sys/fs/cgroup", "cgroup2", kSecure,
		"nsdelegate");
	if (access("/sys/firmware/efi", F_OK) == 0) {
		mount_api("efivarfs", "/sys/firmware/efi/efivars", "efivarfs",
			kSecure, NULL);
	}

	// devtmpfs leaves these to the init system.
	symlink("/proc/self/fd", "/dev/fd");
	symlink("/proc/self/fd/0", "/dev/stdin");
	symlink("/proc/self/fd/1", "/dev/stdout");
	symlink("/proc/self/fd/2", "/dev/stderr");
	symlink("/proc/kcore", "/dev/core");

	mkdir("/run/lock", 01777);
	chmod("/run/lock", 01777);
	mkdir("/run/user", 0755);
	mkdir("/run/vos", 0755);
	mkdir("/run/dbus", 0755);
	// Tells programs that check for it (_kern_shutdown, tools) who is init.
	int fd = open("/run/launch_init.pid", O_WRONLY | O_CREAT | O_TRUNC
		| O_CLOEXEC, 0644);
	if (fd >= 0) {
		dprintf(fd, "1\n");
		close(fd);
	}
}


static void
remount_root_writable(void)
{
	// The initramfs mounts root as the command line says; "ro" without a
	// later fsck run would leave it read-only for good here.
	if (command_line_has("ro") && !command_line_has("rw"))
		return;
	if (mount(NULL, "/", NULL, MS_REMOUNT, NULL) != 0)
		say("remount / read-write: %s", strerror(errno));
}


static void
set_host_name(void)
{
	char name[256] = "";
	FILE* file = fopen("/etc/hostname", "re");
	if (file != NULL) {
		if (fgets(name, sizeof(name), file) == NULL)
			name[0] = '\0';
		fclose(file);
	}
	name[strcspn(name, " \t\r\n")] = '\0';
	if (name[0] == '\0')
		strcpy(name, "localhost");
	if (sethostname(name, strlen(name)) != 0)
		say("sethostname: %s", strerror(errno));
}


// #pragma mark - running programs


static void
reset_signals(void)
{
	sigset_t all;
	sigfillset(&all);
	sigprocmask(SIG_UNBLOCK, &all, NULL);
	for (int sig = 1; sig < NSIG; sig++)
		signal(sig, SIG_DFL);
}


/*!	Runs \a argv and waits for it. Returns its exit status, or -1. Orphans
	reaped meanwhile are lost to the caller, which is fine before the
	launch_daemon runs.
*/
static int
run(const char* const* argv)
{
	if (access(argv[0], X_OK) != 0)
		return -1;

	pid_t child = fork();
	if (child < 0) {
		say("fork for %s: %s", argv[0], strerror(errno));
		return -1;
	}
	if (child == 0) {
		reset_signals();
		execv(argv[0], (char* const*)argv);
		_exit(127);
	}

	int status;
	while (waitpid(child, &status, 0) < 0) {
		if (errno != EINTR)
			return -1;
	}
	return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}


static const char*
first_executable(const char* const* candidates)
{
	for (int i = 0; candidates[i] != NULL; i++) {
		if (access(candidates[i], X_OK) == 0)
			return candidates[i];
	}
	return NULL;
}


// #pragma mark - boot splash


#define SPLASH_PATH "/usr/libexec/vos-splash"

static bool sSplash = false;


static void
splash(const char* command, const char* argument)
{
	if (!sSplash)
		return;
	const char* argv[] = { SPLASH_PATH, command, argument, NULL };
	run(argv);
}


static void
start_splash(void)
{
	sSplash = command_line_has("splash") && !command_line_has("nosplash")
		&& access(SPLASH_PATH, X_OK) == 0;
	if (!sSplash)
		return;
	// Steps aside when the initramfs's daemon still serves the FIFO; else
	// draws (a boot whose initramfs had no frame buffer). It forks.
	const char* argv[] = { SPLASH_PATH, "--daemon", "--lit", "2", NULL };
	run(argv);
}


// #pragma mark - modules, udev, D-Bus


static void
load_modules_from(const char* path, const char* modprobe)
{
	FILE* file = fopen(path, "re");
	if (file == NULL)
		return;

	char line[256];
	while (fgets(line, sizeof(line), file) != NULL) {
		char* name = line + strspn(line, " \t");
		name[strcspn(name, " \t\r\n#;")] = '\0';
		if (name[0] == '\0')
			continue;
		const char* argv[] = { modprobe, "-b", "-q", name, NULL };
		if (run(argv) != 0)
			say("modprobe %s failed", name);
	}
	fclose(file);
}


static int
compare_strings(const void* a, const void* b)
{
	return strcmp(*(const char* const*)a, *(const char* const*)b);
}


static void
load_modules(void)
{
	static const char* const kModprobe[] = {
		"/usr/sbin/modprobe", "/sbin/modprobe", NULL
	};
	const char* modprobe = first_executable(kModprobe);
	if (modprobe == NULL) {
		say("no modprobe; kernel modules are not loaded");
		return;
	}

	// modules-load.d(5): a file name in an earlier directory hides the same
	// name in the later ones; files are read in name order.
	static const char* const kDirectories[] = {
		"/etc/modules-load.d", "/run/modules-load.d",
		"/usr/local/lib/modules-load.d", "/usr/lib/modules-load.d",
		"/lib/modules-load.d", NULL
	};
	char* names[256];
	char* paths[256];
	int count = 0;

	for (int i = 0; kDirectories[i] != NULL; i++) {
		DIR* directory = opendir(kDirectories[i]);
		if (directory == NULL)
			continue;
		struct dirent* entry;
		while ((entry = readdir(directory)) != NULL && count < 256) {
			size_t length = strlen(entry->d_name);
			if (length < 6
				|| strcmp(entry->d_name + length - 5, ".conf") != 0)
				continue;
			bool hidden = false;
			for (int j = 0; j < count; j++) {
				if (strcmp(names[j], entry->d_name) == 0) {
					hidden = true;
					break;
				}
			}
			if (hidden)
				continue;
			char path[512];
			snprintf(path, sizeof(path), "%s/%s", kDirectories[i],
				entry->d_name);
			names[count] = strdup(entry->d_name);
			paths[count] = strdup(path);
			count++;
		}
		closedir(directory);
	}

	// Sort the paths by file name: keep names[] and paths[] together.
	char* pairs[256];
	for (int i = 0; i < count; i++) {
		size_t size = strlen(names[i]) + strlen(paths[i]) + 2;
		pairs[i] = malloc(size);
		snprintf(pairs[i], size, "%s|%s", names[i], paths[i]);
		free(names[i]);
		free(paths[i]);
	}
	qsort(pairs, count, sizeof(char*), compare_strings);

	for (int i = 0; i < count; i++) {
		load_modules_from(strchr(pairs[i], '|') + 1, modprobe);
		free(pairs[i]);
	}
	load_modules_from("/etc/modules", modprobe);
}


static void
start_udev(void)
{
	static const char* const kUdevd[] = {
		"/usr/lib/systemd/systemd-udevd", "/lib/systemd/systemd-udevd",
		"/sbin/udevd", NULL
	};
	static const char* const kUdevadm[] = {
		"/usr/bin/udevadm", "/bin/udevadm", "/sbin/udevadm", NULL
	};
	const char* udevd = first_executable(kUdevd);
	const char* udevadm = first_executable(kUdevadm);
	if (udevd == NULL || udevadm == NULL) {
		say("no udev; devices keep their devtmpfs defaults");
		return;
	}

	const char* daemonArgs[] = { udevd, "--daemon", NULL };
	if (run(daemonArgs) != 0) {
		say("%s --daemon failed", udevd);
		return;
	}

	const char* subsystems[] = { udevadm, "trigger", "--type=subsystems",
		"--action=add", NULL };
	const char* devices[] = { udevadm, "trigger", "--type=devices",
		"--action=add", NULL };
	const char* settle[] = { udevadm, "settle", "--timeout=30", NULL };
	run(subsystems);
	run(devices);
	run(settle);
}


static bool
wait_for_nexus(void)
{
	for (int i = 0; i < 50; i++) {
		if (access("/dev/nexus", F_OK) == 0
			&& access("/dev/nexus_area", F_OK) == 0
			&& access("/dev/nexus_node_monitor", F_OK) == 0)
			return true;
		usleep(100000);
	}
	return false;
}


static void
start_system_bus(void)
{
	static const char* const kDaemon[] = {
		"/usr/bin/dbus-daemon", "/bin/dbus-daemon", NULL
	};
	const char* daemon = first_executable(kDaemon);
	if (daemon == NULL)
		return;

	const char* uuid[] = { "/usr/bin/dbus-uuidgen", "--ensure", NULL };
	run(uuid);

	// --fork: the parent returns once the bus socket accepts connections.
	const char* argv[] = { daemon, "--system", "--fork", NULL };
	if (run(argv) != 0)
		say("D-Bus system bus did not start");
}


// #pragma mark - launch_daemon


static void
redirect_output(int target, const char* path)
{
	int fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
	if (fd < 0)
		return;
	dup2(fd, target);
	close(fd);
}


static pid_t
start_launch_daemon(bool shell)
{
	pid_t child = fork();
	if (child < 0) {
		say("fork: %s", strerror(errno));
		return -1;
	}
	if (child != 0)
		return child;

	reset_signals();
	setsid();

	if (shell) {
		ioctl(STDIN_FILENO, TIOCSCTTY, 1);
		const char* argv[] = { "/bin/sh", "-l", NULL };
		execv(argv[0], (char* const*)argv);
		_exit(127);
	}

	if (!command_line_has("launch.verbose")) {
		redirect_output(STDOUT_FILENO, LAUNCH_DAEMON_LOG);
		redirect_output(STDERR_FILENO, LAUNCH_DAEMON_LOG);
	}

	// LaunchDaemon.cpp: keep this output, start the autologin session and
	// shut down through PID 1.
	setenv("VOS_LAUNCH_INIT", "1", 1);
	const char* argv[] = { LAUNCH_DAEMON_PATH, NULL };
	execv(argv[0], (char* const*)argv);
	dprintf(STDERR_FILENO, "launch_init: exec %s: %s\n", argv[0],
		strerror(errno));
	_exit(127);
}


// #pragma mark - shutdown


static void
reap_until(time_t deadline)
{
	sigset_t childSet;
	sigemptyset(&childSet);
	sigaddset(&childSet, SIGCHLD);

	while (time(NULL) < deadline) {
		while (waitpid(-1, NULL, WNOHANG) > 0)
			;
		if (kill(-1, 0) != 0 && errno == ESRCH)
			return;
		struct timespec timeout = { 0, 200000000 };
		sigtimedwait(&childSet, NULL, &timeout);
	}
}


static void
unmount_all(void)
{
	char* targets[256];
	int count = 0;

	FILE* mounts = fopen("/proc/self/mounts", "re");
	if (mounts != NULL) {
		char line[1024];
		while (fgets(line, sizeof(line), mounts) != NULL && count < 256) {
			char source[256];
			char target[512];
			if (sscanf(line, "%255s %511s", source, target) != 2)
				continue;
			targets[count++] = strdup(target);
		}
		fclose(mounts);
	}

	// Last mounted first; API file systems and / stay.
	for (int i = count - 1; i >= 0; i--) {
		const char* target = targets[i];
		bool keep = strcmp(target, "/") == 0
			|| strcmp(target, "/proc") == 0 || strcmp(target, "/sys") == 0
			|| strcmp(target, "/dev") == 0 || strcmp(target, "/run") == 0
			|| strncmp(target, "/run/live", 9) == 0;
		if (!keep && umount2(target, 0) != 0)
			umount2(target, MNT_DETACH);
		free(targets[i]);
	}

	sync();
	if (mount(NULL, "/", NULL, MS_REMOUNT | MS_RDONLY, NULL) != 0)
		say("remount / read-only: %s", strerror(errno));
}


static void
shut_down(int how)
{
	const char* what = how == RB_POWER_OFF ? "power off"
		: how == RB_AUTOBOOT ? "reboot" : "halt";
	say("%s", what);
	sShuttingDown = true;
	splash("--quit", NULL);

	// The launch_daemon first: it stops its units in order (each within
	// 20 s, in parallel where their order allows), then everyone else.
	if (sDaemon > 0) {
		kill(sDaemon, SIGTERM);
		time_t deadline = time(NULL) + 30;
		while (time(NULL) < deadline) {
			int status;
			pid_t pid = waitpid(-1, &status, WNOHANG);
			if (pid == sDaemon)
				break;
			if (pid > 0)
				continue;
			sigset_t childSet;
			sigemptyset(&childSet);
			sigaddset(&childSet, SIGCHLD);
			struct timespec timeout = { 0, 200000000 };
			sigtimedwait(&childSet, NULL, &timeout);
		}
		sDaemon = -1;
	}

	kill(-1, SIGTERM);
	reap_until(time(NULL) + 5);
	kill(-1, SIGKILL);
	reap_until(time(NULL) + 2);

	const char* swapoff[] = { "/sbin/swapoff", "-a", NULL };
	run(swapoff);

	sync();
	unmount_all();
	sync();

	reboot(how);
	say("reboot(%s): %s", what, strerror(errno));
	for (;;)
		pause();
}


// #pragma mark -


int
main(int argc, char** argv)
{
	(void)argc;
	(void)argv;

	if (getpid() != 1) {
		fprintf(stderr, "launch_init runs as PID 1 only "
			"(boot with init=/system/servers/launch_init).\n");
		return 1;
	}

	// All signals are taken synchronously by the loop below.
	sigset_t all;
	sigfillset(&all);
	sigprocmask(SIG_BLOCK, &all, NULL);

	umask(022);
	if (chdir("/") != 0)
		return 1;
	setsid();
	setenv("PATH", kDefaultPath, 1);
	if (getenv("TERM") == NULL)
		setenv("TERM", "linux", 1);

	mount_api_file_systems();

	int console = open("/dev/console", O_RDWR | O_NOCTTY | O_CLOEXEC);
	if (console >= 0) {
		dup2(console, STDIN_FILENO);
		dup2(console, STDOUT_FILENO);
		dup2(console, STDERR_FILENO);
		close(console);
	}

	read_command_line();
	say("starting (systemd is not running; this boot uses the "
		"launch_daemon)");

	remount_root_writable();
	set_host_name();
	const char* mountAll[] = { "/bin/mount", "-a", "-O", "no_netdev", NULL };
	run(mountAll);
	const char* swapon[] = { "/sbin/swapon", "-a", NULL };
	run(swapon);
	const char* loopback[] = { "/usr/sbin/ip", "link", "set", "lo", "up",
		NULL };
	run(loopback);

	// Ctrl-Alt-Del becomes SIGINT for us.
	reboot(RB_DISABLE_CAD);

	load_modules();
	start_udev();
	// After udev, as vos-splash.service: the GPU driver's card is there
	// when the initramfs had no frame buffer to start the splash on.
	start_splash();
	splash("--stage", "3");
	splash("--stage", "4");
	bool shell = command_line_has("launch.shell");
	if (!wait_for_nexus()) {
		say("/dev/nexus is missing (is the nexus module built for this "
			"kernel?); starting a shell instead");
		shell = true;
	}
	start_system_bus();
	splash("--stage", "5");

	// The rescue shell needs the console; the launch_daemon's jobs come
	// next (seatd, janus: stage 7 in data/launch/linux/system).
	if (shell)
		splash("--quit", NULL);
	else
		splash("--stage", "6");

	sDaemon = start_launch_daemon(shell);
	say("%s started, pid %d", shell ? "shell" : "launch_daemon",
		(int)sDaemon);

	time_t restarts[5] = { 0 };
	int restartIndex = 0;

	for (;;) {
		siginfo_t info;
		int sig = sigwaitinfo(&all, &info);
		if (sig < 0)
			continue;

		switch (sig) {
			case SIGCHLD:
			{
				int status;
				pid_t pid;
				while ((pid = waitpid(-1, &status, WNOHANG)) > 0) {
					if (pid != sDaemon || sShuttingDown)
						continue;

					say("%s exited (status 0x%x)",
						shell ? "shell" : "launch_daemon", status);
					sDaemon = -1;

					// Five restarts within a minute: give up and leave a
					// shell on the console.
					time_t now = time(NULL);
					bool tooMany = restarts[restartIndex] != 0
						&& now - restarts[restartIndex] < 60;
					restarts[restartIndex] = now;
					restartIndex = (restartIndex + 1) % 5;
					if (tooMany && !shell) {
						say("launch_daemon keeps failing; see "
							LAUNCH_DAEMON_LOG);
						shell = true;
						splash("--quit", NULL);
					}
					sleep(1);
					sDaemon = start_launch_daemon(shell);
				}
				break;
			}

			case SIGUSR2:
			case SIGPWR:
				shut_down(RB_POWER_OFF);
				break;
			case SIGTERM:
			case SIGINT:
				shut_down(RB_AUTOBOOT);
				break;
			case SIGUSR1:
				shut_down(RB_HALT_SYSTEM);
				break;

			default:
				break;
		}
	}
}
