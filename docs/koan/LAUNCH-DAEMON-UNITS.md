# systemd unit files in the launch_daemon

Status: Phase 1 implemented and run in QEMU (PORTING.md, M16; results at
the end).
Scope: the launch_daemon boot (`init=/system/servers/launch_init`,
GRUB entry "launch_daemon"). The default boot keeps systemd, and nothing in
it changes.

## Goal

The launch_daemon reads the system's systemd unit files natively, the way
M13 made `.desktop` files native applications: the files Debian packages
install are the configuration, nothing is converted, nothing is
hand-written per daemon. A package that ships `foo.service` and enables it
(`systemctl enable`, i.e. a symlink in a `*.wants/` directory) is started
on this boot too.

Units start in parallel on as many CPUs as there are, in the order their
dependencies give. A single-CPU machine boots the same units in the same
order.

Before this, `data/launch/linux/system` listed seatd, janus,
NetworkManager, polkit, udisks and a getty by hand, each wrapped in
`sh -c "exec ..."`. Those come from their unit files now.

## Method (from M13)

M13 made `.desktop` files native in four layers, each testable alone; units
follow the same split:

| M13 (desktop entries)            | This work (units)                                 |
|----------------------------------|---------------------------------------------------|
| `BPrivate::DesktopEntry` parser  | `UnitFile` parser (`src/servers/launch/units`)    |
| XDG precedence, file IDs         | `UnitLoader`: search path, aliases, masks, drop-ins, templates |
| `DesktopEntryManager` in registrar | `UnitManager` in the launch_daemon              |
| roster launches the Exec line    | `ServiceUnit` executes ExecStart and friends      |
| `desktop_entry_test`             | `launch_unit_test` (host, no Nexus needed)        |

The parser and the loader use the C++ standard library only, so the test
runs on the build host.

## Where units come from

System unit search path, first match wins (systemd's order):

1. `/etc/systemd/system`
2. `/run/systemd/system`
3. `/usr/local/lib/systemd/system`
4. `/usr/lib/systemd/system`
5. `/lib/systemd/system`

- **Alias**: a unit file that is a symlink to another unit file is that unit
  (`display-manager.service` → `janus.service`).
- **Mask**: a symlink to `/dev/null` hides the unit; it is never started.
- **Template**: `name@instance.type` uses `name@.type` when no
  instance file exists; `%i` and friends expand per instance.
- **Drop-ins**: `name.type.d/*.conf` from every directory of the search
  path, applied in file-name order (a later directory's file of the same
  name hides an earlier one's, as for the units); then the type's
  (`service.d/`) and the name prefixes' (`foo-.service.d/` for
  `foo-bar.service`), as systemd does. An empty assignment (`Key=`) resets
  a list.

## What starts

The **start target** is, first found:

1. `systemd.unit=` or `launch.unit=` on the kernel command line,
2. the target `default.target` links to,
3. `graphical.target`.

The **transaction** is the start target plus, recursively, every unit it
pulls in through `Wants=`, `Requires=`, `Requisite=`, `BindsTo=` and the
`name.wants/` and `name.requires/` directories (what `systemctl enable`
makes). Units that are masked, missing or "provided" (below) are left out;
a dependency on them counts as met.

`DefaultDependencies=yes` (the default) gives a service
`Requires=sysinit.target`, `After=sysinit.target basic.target` and
`Conflicts=shutdown.target`; a target gets `After=` on the units it
wants, as in systemd.

### Provided units

Some units are launch_init's own work or need systemd as PID 1. They are
listed in `/system/data/launch_units.conf` (`[Provided]`, glob patterns;
source `data/launch/linux/launch_units.conf`)
and are never started:

| Units | Why |
|-------|-----|
| `dbus.service`, `dbus.socket` | launch_init starts the system bus (dbus.service needs socket activation) |
| `systemd-udevd*`, `systemd-udev-*` | launch_init runs udev and coldplug |
| `systemd-modules-load.service` | launch_init loads modules-load.d |
| `systemd-journald*`, `systemd-journal-*` | no journald; output goes to log files |
| `systemd-logind.service` | logind needs systemd as PID 1; seatd gives the seat |
| `getty-static.service` | calls `systemctl` |
| `systemd-firstboot`, `systemd-pcr*`, `systemd-tpm2-*`, `systemd-hibernate-*` | need systemd's runtime |
| `systemd-remount-fs`, `systemd-fsck*`, `*.mount`, `*.automount`, `*.swap` | launch_init applies fstab |

Standalone systemd tools stay ordinary oneshots (`systemd-tmpfiles`,
`systemd-sysctl`, `systemd-binfmt`, `systemd-random-seed`,
`systemd-user-sessions`, `kmod static-nodes`).

## Unit types

| Type | Phase 1 |
|------|---------|
| `.service` | started (all below) |
| `.target` | synchronisation point, "active" when its dependencies are |
| `.timer` | armed when started; an elapse starts its service ([LAUNCH-DAEMON-TRIGGERS.md](LAUNCH-DAEMON-TRIGGERS.md), "Timers") |
| `.socket` | sockets opened when started; activity or a connection starts its service, which gets the descriptors ([LAUNCH-DAEMON-TRIGGERS.md](LAUNCH-DAEMON-TRIGGERS.md), "Sockets"); `dbus.socket` is provided |
| `.path` | watched with inotify when started; a condition that holds or fires starts its service ([LAUNCH-DAEMON-TRIGGERS.md](LAUNCH-DAEMON-TRIGGERS.md), "Paths"). D-Bus activates its services itself (dbus-daemon runs without `--systemd-activation`, so it uses the service files' `Exec=`) |
| `.mount`, `.automount`, `.swap`, `.slice`, `.scope`, `.device` | provided or ignored |

## Service semantics

### Start: `Type=`

| Type | The unit is **started** (its dependants may go) when |
|------|------------------------------------------------------|
| `simple` (default) | the process is forked |
| `exec` | `execve()` succeeded (CLOEXEC status pipe) |
| `forking` | the first process exits 0; main PID from `PIDFile=` if set |
| `oneshot` | every `ExecStart=` exited successfully; `RemainAfterExit=` keeps it active |
| `notify`, `notify-reload` | the process sends `READY=1` on `NOTIFY_SOCKET` |
| `dbus` | `BusName=` has an owner on the system bus (`NameHasOwner`, below) |
| `idle` | as `simple`, queued behind all other ready jobs |

`TimeoutStartSec=` (or `TimeoutSec=`, default 90 s, `infinity`) bounds
every wait; a timeout is a failure.

`Type=dbus` asks the system bus whether `BusName=` has an owner, about
every 100 ms until it has one. The launch_daemon has a D-Bus client of its
own for this (`DBusClient.{h,cpp}`, written from the D-Bus Specification;
it does not use libsystemd or any D-Bus library):

- It connects to `DBUS_SYSTEM_BUS_ADDRESS` (its first `unix:path=`
  address, read once at start) or `/run/dbus/system_bus_socket`.
- It authenticates with SASL `EXTERNAL` (the effective uid), sends
  `BEGIN` and `Hello`, then `org.freedesktop.DBus.NameHasOwner`.
- Every read, write and connect is non-blocking with `poll()`, and one
  check, connecting included, takes at most 1 s.
- The connection is kept between checks and opened again after a failure.
  An error reply counts as "no owner" and keeps the connection.
- Incoming messages are parsed in both byte orders, with alignment, nul
  padding, string terminators, field types and required fields checked.
  Messages over 1 MiB, header fields of container types and file
  descriptors are refused; such input closes the connection.
- The launch_daemon includes and links nothing from systemd.

### Exec lines

`ExecStartPre=`, `ExecStart=`, `ExecStartPost=`, `ExecStop=`,
`ExecStopPost=`, `ExecReload=` (run by `unitctl reload`, in order with
`$MAINPID`, bounded by `TimeoutStartSec=`; a failure fails the reload,
not the unit: [LAUNCH-DAEMON-TRIGGERS.md](LAUNCH-DAEMON-TRIGGERS.md),
"Reload"). Quoting and
`\` escapes as systemd: `"..."`, `'...'`, `$VAR` and `${VAR}` expansion
(`$VAR` as separate words), specifiers. Prefixes:

| Prefix | Meaning |
|--------|---------|
| `-` | a failing exit code is ignored |
| `@` | the second word is `argv[0]` |
| `:` | no variable expansion |
| `+`, `!`, `!!` | run with full privileges (no User=/Group=, no sandboxing) |

Without a `/`, the command is looked up in `/usr/local/sbin`,
`/usr/local/bin`, `/usr/sbin`, `/usr/bin`, `/sbin`, `/bin`.

### Execution environment (Phase 1)

`User=`, `Group=`, `SupplementaryGroups=`, `WorkingDirectory=` (`~`, `-`),
`RootDirectory=` (no), `UMask=`, `Nice=`, `OOMScoreAdjust=`,
`IOSchedulingClass=`, `IOSchedulingPriority=`, `CPUSchedulingPolicy=`,
`CPUSchedulingPriority=`, `Limit*=` (NOFILE, NPROC, MEMLOCK, CORE, STACK,
AS, DATA, FSIZE, RSS, NICE, RTPRIO, MSGQUEUE, LOCKS, SIGPENDING, CPU, RTTIME),
`Environment=`, `EnvironmentFile=` (`-` optional), `PassEnvironment=`,
`UnsetEnvironment=`, `NoNewPrivileges=`,
`RuntimeDirectory=`, `StateDirectory=`, `CacheDirectory=`,
`LogsDirectory=`, `ConfigurationDirectory=` (created, owned by User=,
`*DirectoryMode=`; runtime ones removed at stop unless
`RuntimeDirectoryPreserve=`), `PIDFile=`, `BusName=`,
`StandardInput=` (`null`, `tty`, `tty-force`, `tty-fail`),
`StandardOutput=`/`StandardError=` (`null`, `tty`, `inherit`, `kmsg`,
`file:`, `append:`, `truncate:`, `journal`/`syslog` = the unit's log,
`/var/log/units/<unit>.log`), `TTYPath=`, `TTYReset=`, `TTYVHangup=`.

The process gets the variables systemd gives services:
`INVOCATION_ID`, `NOTIFY_SOCKET` (notify types), `RUNTIME_DIRECTORY`,
`STATE_DIRECTORY`, ..., `PATH`, `LANG` from `/etc/default/locale`,
`TERM` for tty units, and nothing of the launch_daemon's own environment
(`VOS_LAUNCH_INIT` stays out).

**Sandboxing** (`Protect*=`, `Private*=`, `Restrict*=`,
`SystemCall*=`, `CapabilityBoundingSet=`, `AmbientCapabilities=`,
`DeviceAllow=`, `IPAddress*=`, `ReadWritePaths=`, ...) is parsed and
**not applied**: the service runs as it would without those lines
(`NoNewPrivileges=` is the exception). `unitctl status <unit>` lists the
keys a unit sets that are not applied, under "Not applied"; they are not
logged at start, except for `[Sandboxed]` units, whose keys not applied
inside the sandbox are logged at each start
([LAUNCH-DAEMON-GVISOR.md](LAUNCH-DAEMON-GVISOR.md)). This loosens
confinement compared with the systemd boot; see "Security".

### Conditions and assertions

`Condition*=` false skips the unit (it counts as started, like systemd);
`Assert*=` false fails it. `!` negates, `|` makes a condition one of a
group of which one must hold. Phase 1:
`PathExists`, `PathExistsGlob`, `PathIsDirectory`, `PathIsSymbolicLink`,
`PathIsMountPoint`, `PathIsReadWrite`, `DirectoryNotEmpty`,
`FileNotEmpty`, `FileIsExecutable`, `KernelCommandLine`,
`Virtualization` (DMI vendor, `/proc/cpuinfo` hypervisor flag, container
markers), `Architecture`, `Host`, `FirstBoot` (`/etc/machine-id`
missing or `uninitialized`), `NeedsUpdate` (`/etc/.updated`,
`/var/.updated` older than `/usr`), `Capability` (true: units run as root
with the full set), `Security` (`selinux`, `apparmor`, `smack`, `ima`,
`tomoyo` from `/sys/kernel/security`; else false), `ACPower`,
`Credential` (false). Unknown conditions are logged and taken as true.

### Dependencies and order

- `Requires=`, `BindsTo=`: if the required unit fails, this one is not
  started (dependency failure).
- `Requisite=`: as Requires, but the unit must be in the transaction.
- `Wants=`: pulls in, no effect on failure.
- `After=`/`Before=`: order only. A unit starts when every unit it is
  after has **finished starting** (started, skipped or failed).
- `Conflicts=`: a unit conflicting with one in the transaction is not
  started (`shutdown.target` is never in it).
- `PartOf=`: stopping a unit stops the units that are part of it.
- `OnFailure=`: the listed units start when this one fails.
- Ordering cycles are broken at the first edge found, as systemd does,
  and logged with the cycle.

## Parallel start (SMP) and single CPUs

Each unit of the transaction becomes one job in the launch_daemon's
existing `JobQueue`; `After=` edges (both directions of `Before=`) are job
dependencies. The launch_daemon's `MainWorker` already grows its worker
pool on demand up to `kWorkerCountPerCPU` (3) workers per online CPU, so:

- every unit whose `After=` units are done is runnable at once;
- blocking starts (oneshot, forking, notify, dbus waits) occupy a worker
  each, and other workers keep starting units meanwhile;
- on one CPU there are 3 workers: waits still overlap, CPU-bound
  start-up work takes turns, and the dependency order is the same;
- `launch.jobs=N` on the kernel command line caps the workers (1 = one
  unit at a time, for comparing and debugging).

The queue aborts the dependants of a failed job, which is `Requires=`
semantics. `After=` alone must only order, so a unit's start job always
finishes as done; it records its own result, and a dependant checks its
`Requires=`/`BindsTo=` results before starting.

Processes are watched with `pidfd_open()` (also forking daemons' main
processes, which are not the launch_daemon's children); one monitor
thread polls all pidfds and the notify socket (and the timers' timerfds and
the socket units' sockets).

## Runtime

- **Restart=**: `no`, `on-success`, `on-failure`, `on-abnormal`,
  `on-watchdog` (as on-abnormal), `on-abort`, `always`; `RestartSec=`
  (default 100 ms); `StartLimitIntervalSec=`/`StartLimitBurst=` (default
  10 s / 5): beyond it the unit stays failed. `SuccessExitStatus=` adds
  success codes and signals. `RestartPreventExitStatus=` stops restarts.
- **Stop** (shutdown): launch_init sends SIGTERM to the launch_daemon,
  which stops the units in reverse start order, in parallel where order
  allows: `ExecStop=` (with `$MAINPID`), then `KillSignal=` (SIGTERM) to the
  main process (`KillMode=`: `control-group`/`mixed` = its process group,
  `process` = main only, `none`), `SendSIGHUP=`, after
  `TimeoutStopSec=` (default 90 s, capped at 20 s on shutdown)
  `FinalKillSignal=` (SIGKILL); `ExecStopPost=`; runtime directories go.
  launch_init waits for the launch_daemon to exit (at most 30 s) before
  it signals everything else.
- **Status**: `/run/launch_daemon/units` lists every unit of the
  transaction with its state (`inactive`, `skipped`, `starting`,
  `active`, `exited`, `failed`, `provided`), main PID, start time and the
  reason of a failure, rewritten on each change (an active service being
  reloaded shows `reloading`); an armed timer's reason
  column starts with its next elapse (`next 2026-12-10 00:00:00 UTC`).
  Units that only a timer starts (and what they pull in) are listed too.
  `launch.verbose` also prints each change on the console.

## Control tool

`unitctl` (`/bin/unitctl` in the image, source `src/bin/unitctl.cpp`)
talks to the launch_daemon over `/run/launch_daemon/control`, a Unix
stream socket of mode 0600 owned by root: `list`, `status <unit>`,
`start`, `stop`, `restart`, `reload <unit>` and `daemon-reload`, waiting
for the job unless `--no-block` is given. The launch_daemon checks the
peer's credentials (`SO_PEERCRED`) and refuses commands that change units
to every user but root. `stop` is the explicit stop above, applied to the
unit and to the units that require it or are part of it. `daemon-reload`
(and SIGHUP to the launch_daemon) reads unit files, drop-ins and
`launch_units.conf` again for later starts; running services are not
touched. Exit status: 0 success, 1 failure (reason on stderr), 2 usage
error, 3 for `status` of a unit that is not active. Protocol and results:
[LAUNCH-DAEMON-TRIGGERS.md](LAUNCH-DAEMON-TRIGGERS.md), "unitctl" and
"Reload and unitctl: results".

## Kernel command line

| Option | Effect |
|--------|--------|
| `systemd.unit=X`, `launch.unit=X` | start target or unit |
| `launch.jobs=N` | at most N workers |
| `launch.units=0` | read no unit files (launch files only) |
| `launch.verbose` | unit state changes on the console |

## Security

- Unit files and drop-ins are trusted configuration, as for systemd: only
  root can write the search path (`/run/systemd/system` is root's).
- The notify socket (`/run/launch_daemon/notify`) accepts messages only
  from a unit's main PID or its children (`NotifyAccess=main`, the
  default; `all` accepts any process, checked with `SO_PASSCRED`), and only
  `READY=1`, `MAINPID=` (from the main process), `STATUS=`, `RELOADING=`,
  `STOPPING=`, `ERRNO=`.
- Sandboxing directives are not applied (above), except
  `NoNewPrivileges=`. Services that rely on them (logind, journald,
  timesyncd, ...) are provided or run with the privileges the plain process
  has. Isolation comes instead from gVisor for the units listed in
  `[Sandboxed]` ([LAUNCH-DAEMON-GVISOR.md](LAUNCH-DAEMON-GVISOR.md)); that
  list starts empty, and units join it one at a time after their test.
- The launch_daemon includes and links nothing from systemd; `Type=dbus`
  asks the system bus through its own D-Bus client (`units/DBusClient`).

## Phases

- **Phase 1** (this): parser, loader, transaction, conditions, service
  types, exec environment above, parallel start, restart, ordered stop,
  status file, launch_init's longer stop wait; `data/launch/linux/system`
  without its hand-written daemons.
- **Phase 2**: sandboxing through gVisor for the units that opt in
  ([LAUNCH-DAEMON-GVISOR.md](LAUNCH-DAEMON-GVISOR.md)); `ExecReload=` through
  `unitctl reload` (SIGHUP to the launch_daemon re-reads unit files and
  reloads no service; implemented, see LAUNCH-DAEMON-TRIGGERS.md); timers (`OnCalendar=`, `OnBootSec=`...; implemented,
  see LAUNCH-DAEMON-TRIGGERS.md).
- **Phase 3**: socket activation (`.socket`, `LISTEN_FDS`; implemented,
  see LAUNCH-DAEMON-TRIGGERS.md), `.path` (implemented, same document), a
  control tool (`unitctl`, through a Unix socket rather than the
  launch_daemon's port; implemented, same document).

## Implementation (Phase 1)

| File | Role |
|------|------|
| `src/servers/launch/units/UnitFile.{h,cpp}` | syntax, values, Exec lines, `$VAR`, specifiers (`%n %N %p %P %i %I %f %j %u %U %h %H %l %v %a %m %b %o %w %B %W %t %S %C %L %E %T %V %%`) |
| `src/servers/launch/units/UnitLoader.{h,cpp}` | search path, aliases, masks, templates, drop-ins, `.wants/`/`.requires/`, transaction, ordering, cycle cutting |
| `src/servers/launch/units/UnitConditions.{h,cpp}` | `Condition*=`/`Assert*=` |
| `src/servers/launch/units/ServiceExec.{h,cpp}` | environment, user, limits, stdio/tty, directories; `clone()` + `execve()` with an exec status pipe; pidfds |
| `src/servers/launch/units/UnitManager.{h,cpp}` | jobs on the launch_daemon's queue, `Type=` semantics (`Type=dbus` through `DBusClient`), notify socket, monitor thread, restarts, ordered stop, status file; arming and elapsing timers; socket units (watching, passing descriptors, `Accept=yes` instances); path units (the inotify slot, checks after the service stops) |
| `src/servers/launch/units/Calendar.{h,cpp}` | `OnCalendar=` expressions, time zones from TZif files (added with timers) |
| `src/servers/launch/units/TimerUnit.{h,cpp}` | a timer's `[Timer]` keys, next elapse, persistence, random delay, trigger limit (added with timers) |
| `src/servers/launch/units/SocketUnit.{h,cpp}` | a socket unit's `[Socket]` keys, addresses, opening and closing, `Accept=yes` connections, descriptor order, trigger limit (added with sockets) |
| `src/servers/launch/units/PathUnit.{h,cpp}` | a path unit's `[Path]` keys, the shared inotify instance, watches that follow the path, `MakeDirectory=`, trigger limit (added with paths) |
| `src/servers/launch/units/ControlProtocol.{h,cpp}` | unitctl's requests and replies, command line, exit statuses and output (added with unitctl) |
| `src/servers/launch/units/ControlServer.{h,cpp}` | the control socket: peer credentials, one thread per connection, deadlines (added with unitctl) |
| `src/servers/launch/units/DBusClient.{h,cpp}` | the `Type=dbus` check: a minimal system bus client (SASL `EXTERNAL`, `Hello`, `NameHasOwner`), replacing libsystemd's bus calls |
| `src/bin/unitctl.cpp` | the `unitctl` command |
| `src/servers/launch/Worker.cpp` | every worker grows the pool (not only the main one), the count drops when a worker quits, `launch.jobs=` |
| `data/launch/linux/launch_units.conf` | the provided units, installed as `/system/data/launch_units.conf` |

Units of other types in the transaction that are not provided are
marked skipped ("not supported yet"); `.timer` units are armed,
`.socket` units open their sockets and `.path` units watch their paths
(LAUNCH-DAEMON-TRIGGERS.md). `DynamicUser=yes`
fails the unit rather than running it as root. Each service runs in a
cgroup of its own, `/sys/fs/cgroup/launch_daemon/<unit>`: `KillMode=`
acts on it, a forking daemon without `PIDFile=` is found in it, and
`READY=1` is matched to its unit by the sender's cgroup.

## Tests

- `launch_unit_test` (host): parsing (continuations, comments, quoting,
  empty resets, booleans, time spans), drop-in order, specifiers,
  templates, aliases, masks, `.wants/` enablement, transaction closure,
  provided units, default dependencies, cycle breaking, conditions, exec
  line splitting and prefixes, and a scheduler run that checks every
  `After=` edge is respected with 1 and with 8 workers.
- QEMU, launch_daemon boot: the greeter comes up with the units of the
  image (seatd, janus with its splash drop-in, NetworkManager, polkit,
  ...); `/run/launch_daemon/units` shows no failed unit that the systemd
  boot starts; time to the greeter with `-smp 4` and `-smp 1`, against
  the systemd boot of the same image; shutdown stops units in order.

## Results (QEMU, 2026-12-07)

KVM, `-smp 4` unless noted, the live ISO of 2026-12-06 with the new
binaries layered in, `quiet splash`.

- `launch_unit_test`: 197 checks, 0 failed (host and `ctest`).
- The transaction of `graphical.target`: 103 units, 70 start jobs. Every
  service the systemd boot starts that is not provided comes up (seatd,
  janus, NetworkManager, ModemManager, polkit, avahi, cups,
  wpa_supplicant, timesyncd, strongswan, the getty on tty2, the tmpfiles,
  sysctl and sysusers oneshots, the splash stages); `app_server.service`
  and the other per-server units are skipped by their
  `ConditionPathExists=!/var/lib/vos/greeter-enabled`, as under systemd.
- Halt from the greeter: 45 units stop in reverse order (janus and the
  getty before `systemd-user-sessions`, wpa_supplicant before
  NetworkManager, the tmpfiles units last), then power off.
- Time from QEMU start to the login greeter on screen (two runs):
  systemd 15.2 / 15.2 s (4 CPUs), 16.2 / 18.8 s (1 CPU); launch_daemon
  13.4 / 13.7 s (4 CPUs), 14.7 / 14.7 s (1 CPU), 13.2 / 13.7 s with
  `launch.jobs=1`.
- Uptime when the greeter is ready / `graphical.target` is active:
  6.6 / 9.2 s and 6.1 / 8.4 s (4 CPUs), 6.2 / 9.1 s and 6.0 / 8.6 s
  (`launch.jobs=1`), 6.5 / 10.0 s and 6.5 / 9.7 s (1 CPU).

On this image the parallel start does not shorten the boot: janus
(`DefaultDependencies=no`, after seatd only) brings up the greeter early in
either mode, and the transaction's end is set by one chain
(NetworkManager, `nm-online`, `network-online.target`,
`multi-user.target`) that no number of workers shortens. The launch_daemon
boot reaches the greeter 1.5-2 s before the systemd boot on 4 CPUs and
1.5-4 s before it on one, because it does less: no journald, logind,
udev or D-Bus units, no sockets or timers. One CPU is 0.5-0.8 s slower to
`graphical.target` than four and keeps the same order and result.
