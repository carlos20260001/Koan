# Unit sandboxing with gVisor (plan)

Status: G1 (build) done; G2 (launch path) and G7 (sandbox modes)
implemented and host-tested, their QEMU acceptance not run yet; G3-G6
planned. Follows Phase 1 of
[LAUNCH-DAEMON-UNITS.md](LAUNCH-DAEMON-UNITS.md).

## Goal

Units named in a list run inside gVisor's `runsc`: the service gets
gVisor's own kernel (the Sentry) instead of the host's, and its isolation
comes from gVisor rather than from per-directive code in the
launch_daemon. Every other unit runs as in Phase 1: the sandboxing keys
are parsed, logged once and not applied.

## gVisor facts this plan relies on

Checked against gVisor's documentation and source on 2026-12-08.

| Fact | Source |
|------|--------|
| Apache-2.0; repository github.com/gvisor/gvisor (github.com/google/gvisor serves the same) | README, LICENSE |
| amd64 and arm64 only (no riscv64); Linux 5.6 or newer | gvisor.dev/docs/user_guide/install |
| Platforms: systrap (default, works inside a VM), KVM (`/dev/kvm`), ptrace (unsupported) | gvisor.dev/docs/architecture_guide/platforms |
| `runsc do` is for testing only; services use the OCI commands (`create`/`start`/`run`, `kill`, `delete`, `exec`) | runsc/cmd/do.go |
| `--pass-fd M:N` passes host fd M as guest fd N (repeatable) | runsc/cmd/create.go |
| Host Unix sockets: `--host-uds` none (default), open, create, all | runsc/config/flags.go |
| Network: `sandbox` (netstack, default), `host`, `none` | gvisor.dev/docs/user_guide/networking |
| No host device nodes beyond emulated ones (GPU/TPU proxies aside); other character devices fail with ENXIO | gvisor.dev/docs/user_guide/compatibility, flags.go |
| OCI `linux.seccomp` is applied inside the sandbox (`--oci-seccomp`, default on) | flags.go |
| `linux.resources` go to a host cgroup (fs driver by default); the systemd driver takes a caller-chosen `cgroupsPath`, the fs driver's handling of it is not stated | gvisor.dev/docs/user_guide/systemd |
| Root filesystem overlay: `--overlay2` (default `root:self`, writes kept in a file; `root:memory` keeps them in RAM) | gvisor.dev/docs/user_guide/filesystem |
| `runsc do` sets up a veth pair for `sandbox` networking itself; `runsc run` uses the network namespace the OCI spec names | runsc/cmd/do.go, gvisor.dev/docs/user_guide/networking |
| Release tarballs for x86_64 and aarch64: `releases/release/<name>/<arch>/gvisor.tar.bz2` with a `.sha512` beside it, holding `runsc`, `containerd-shim-runsc-v1` and `gvisor-bin/`; every binary is statically linked | gvisor.dev/docs/user_guide/install, the release bucket |
| `runsc` finds its helpers in `gvisor-bin/` beside itself and fails without them ("sidecar gvisor_sentry not usable") | measured, G1 |
| Source builds: Bazel in a build container (`make release-tarball`); the `go` branch builds but is unsupported for runsc | README |

Not stated in the documentation, to be measured before the code relies
on them:

| Unknown | Measured in | Result |
|---------|-------------|--------|
| Whether the fs cgroup driver honours a caller-chosen `linux.cgroupsPath` | G2 | Not settled (no root on the test host). Rootless, runsc took the path as given ("Installing cgroup path /sys/fs/cgroup/<cgroupsPath>") and then skipped cgroup setup ("Skipping cgroup configuration in rootless mode"). G2 uses the fallback: runsc joins the unit's cgroup before exec and gets `--ignore-cgroups` (`kRunscManagesCgroup` in `GvisorBundle.cpp`) |
| Whether `process.capabilities` is applied to the application | G3 | |
| How a bound `NOTIFY_SOCKET` reaches a service inside the sandbox | G4 | |
| The PID the service has inside the sandbox (expected 1), for `LISTEN_PID` and `$MAINPID` | G2 | 1 (`echo $$` in the service, and `runsc ps`) |

## Which units

`data/launch/linux/launch_units.conf` gets a `[Sandboxed]` section with
glob patterns, like `[Provided]`. The distro's unit files are not edited.
A unit matching both sections is provided (not started) and the overlap
is logged. The list starts empty; units are added one at a time, after
their acceptance test passes under gVisor.

Good candidates are services that need neither hardware nor the host's
D-Bus: time sync, small network daemons, file indexers, anything that
parses untrusted input. Services that talk to devices or the system bus
(NetworkManager, polkit, bluetooth, cups, udev, logind) stay outside.

## How a sandboxed unit starts

1. **Bundle.** Before `ExecStart=`, the launch_daemon writes an OCI bundle
   to `/run/launch_daemon/gvisor/<unit>/config.json`. The root is the host
   `/`, read-only, with gVisor's overlay on top so writes stay in the
   sandbox unless a path is bound writable. The overlay is kept in RAM
   (`--overlay2=root:memory`), not in a file (gVisor's default,
   `root:self`): those writes are scratch data that is thrown away with
   the sandbox, and a file-backed overlay would turn them into disk
   writes, wearing SSDs and slowing HDDs. A size cap
   (`--overlay2=root:memory,size=...`, default 64 MiB, changed per unit
   with `X-GvisorOverlaySize=` in a drop-in's `[Service]` section; systemd
   ignores `X-` keys) keeps a unit that writes a lot outside its bound directories
   from eating the boards' memory; past the cap its writes fail with
   ENOSPC.
2. **Run.** `runsc --root /run/launch_daemon/runsc --platform=systrap
   run --bundle <dir> --pid-file <file> <unit>` replaces the direct
   `execve()`. The launch_daemon supervises the `runsc` process as the
   unit's main process; its stdout and stderr go to the unit's log as
   today.
3. **Stop.** `KillSignal=` becomes `runsc kill <unit> <signal>`; after
   `TimeoutStopSec=`, `runsc kill <unit> KILL`; then `runsc delete`.
4. **Other commands.**
   - `ExecStartPost=` and `ExecStop=` run in the running sandbox
     (`runsc exec`), with `$MAINPID` set to the service's PID inside the
     sandbox, not the host PID of `runsc`.
   - `ExecReload=` runs the same way. The common
     `ExecReload=/bin/kill -HUP $MAINPID` (a `kill` with `$MAINPID` and
     nothing else) becomes `runsc kill <unit> <signal>` instead, which needs
     no process inside the sandbox.
   - `ExecStartPre=` and `ExecStopPost=` run in a short-lived sandbox with
     the same bundle. Only what they write to the writable bind mounts
     (`StateDirectory=`, `RuntimeDirectory=`, `ReadWritePaths=` ...) is
     kept; other writes go with that sandbox's overlay. This differs from
     systemd for units that prepare files elsewhere; such units are not
     added to `[Sandboxed]`, or get the path in `ReadWritePaths=` through
     a drop-in.
5. **Cleanup.** The bundle directory and gVisor's state under
   `/run/launch_daemon/runsc` are removed when the unit stops.

## Directives mapped into the bundle

| Unit keys | OCI `config.json` |
|-----------|-------------------|
| `ExecStart=` arguments, `Environment=`, `EnvironmentFile=`, `WorkingDirectory=`, `UMask=` | `process.args`, `process.env`, `process.cwd`, `process.user.umask` |
| `User=`, `Group=`, `SupplementaryGroups=` | `process.user` (uid, gid, additionalGids) |
| `Limit*=` | `process.rlimits` |
| `NoNewPrivileges=` | `process.noNewPrivileges` |
| `CapabilityBoundingSet=`, `AmbientCapabilities=` | `process.capabilities` (verify in G3) |
| `ReadWritePaths=`, `BindPaths=`, `RuntimeDirectory=`, `StateDirectory=`, `CacheDirectory=`, `LogsDirectory=` | writable bind `mounts` |
| `ReadOnlyPaths=`, `BindReadOnlyPaths=` | read-only bind `mounts` |
| `InaccessiblePaths=`, `TemporaryFileSystem=`, `PrivateTmp=` | `tmpfs` mounts over the path |
| `PrivateNetwork=` | `--network=none`; otherwise `--network=host` (see "Network") |
| `TasksMax=`, `MemoryMax=`, `CPUWeight=`, `CPUQuota=`, `IOWeight=` | `linux.resources`, `linux.cgroupsPath` under `/sys/fs/cgroup/launch_daemon/<unit>` if G2 shows the fs driver honours it; otherwise runsc is started inside that cgroup and its own cgroup handling is turned off (`--ignore-cgroups`), and the launch_daemon writes the limits to that cgroup's files itself |
| `SystemCallFilter=` | not mapped in the first cut (logged); the Sentry already stands between the service and the host kernel |
| `ProtectSystem=`, `ProtectHome=`, `ProtectKernel*=`, `PrivateDevices=`, `DeviceAllow=` | covered by the sandbox itself (read-only root, gVisor's own `/proc`, `/sys` and `/dev`); logged as covered |

Keys with no mapping are logged once per unit, as in Phase 1.

## Network

`runsc run` does not build networking for `sandbox` mode: it uses the
network namespace the OCI spec gives it, and an empty one has only
loopback. So the modes are:

- `host` (default): the service uses the host's network as it would
  outside the sandbox. File, process and kernel isolation still come
  from gVisor; network isolation does not.
- `none`: for `PrivateNetwork=yes`, loopback only.
- `sandbox` (gVisor's own network stack): later, not in G2-G6. It needs
  the launch_daemon to create a network namespace per unit with a veth
  pair, addresses, routes and NAT on the host side, which is a feature
  of its own.

## Notify and socket activation

- **`Type=notify`.** Each sandboxed unit gets its own notify socket,
  `/run/launch_daemon/gvisor/<unit>/notify`, bound into the sandbox at
  `/run/notify` with `--host-uds=open`, and `NOTIFY_SOCKET` set to it.
  The socket path identifies the unit, since a sender's PID from inside
  gVisor is not a host PID. Accepted messages as today: `READY=1`,
  `STATUS=`, `RELOADING=`, `STOPPING=`, `ERRNO=`; `MAINPID=` is ignored.
- **Socket activation** (with Phase 3's `.socket` units): the listening
  sockets go in with `--pass-fd <host>:<3+n>`, with `LISTEN_FDS=n` and
  `LISTEN_PID` set to the service's PID inside the sandbox. That PID must
  be known before the service starts; it is expected to be 1 (the first
  process of the sandbox), which G2 confirms. If it is not fixed, the
  bundle starts a small wrapper that sets `LISTEN_PID` to its own PID and
  then executes the service.

## Build: `VOS_GVISOR`

A CMake cache variable chooses where `runsc` comes from:

| `VOS_GVISOR` | What happens |
|--------------|--------------|
| `none` (default) | no runsc; `[Sandboxed]` units fail to start with "no sandbox available" (G7; "gVisor not installed" before it) |
| `prebuilt` | downloads the official release tarball for the target arch, checked against a pinned SHA-512 |
| `source` | builds runsc from a pinned gVisor commit with `make release-tarball` (needs Docker; meant for CI) |

The pins live in `build/gvisor.cmake`, one place: `VOS_GVISOR_RELEASE`
(the release name), `VOS_GVISOR_SHA512_AMD64`, `VOS_GVISOR_SHA512_ARM64`,
and for `source` `VOS_GVISOR_COMMIT` (the release tag's commit) with
`VOS_GVISOR_SOURCE_SHA256` (its source archive). gVisor's `LICENSE` is
pinned too (`VOS_GVISOR_LICENSE_SHA256`) and ships as the package's
`copyright` file. The downloads go to the build tree, never to the image
unchecked. `runsc` and its `gvisor-bin/` directory install into
`/usr/libexec/launch_daemon/gvisor/` in their own package component
(`gvisor`, package `vos-gvisor`), so an image without it is still
complete. `source` builds for the host's arch only (gVisor's build
container runs Bazel natively) and needs a `docker` CLI.
On riscv64 `VOS_GVISOR` is forced to `none` with a configure message.

Local test builds set `-DVOS_GVISOR=prebuilt`.

## Sandbox modes

Each start of a `[Sandboxed]` unit picks the strongest mode the machine
offers, in this order, and records which one it used:

| Mode | Used when | Label |
|------|-----------|-------|
| `gvisor-kvm` | runsc is installed and `/dev/kvm` can be opened read-write by the launch_daemon and answers the KVM API version query (`KVM_GET_API_VERSION`, see the kernel's Documentation/virt/kvm/api.rst) | Virtualized (gVisor, KVM): Hardware Secured |
| `gvisor-systrap` | runsc is installed, KVM is not usable | Sandboxed (gVisor, systrap): Software Secured |
| none | runsc is not installed | the unit is refused: it fails with "no sandbox available", and is never run unsandboxed |

- **gVisor modes:** as in "How a sandboxed unit starts", with
  `--platform=kvm` or `--platform=systrap`. The check runs at each start,
  so a machine that gains or loses `/dev/kvm` changes mode at the next
  start. If runsc fails to start the sandbox with `--platform=kvm` before
  the service runs (runsc exits with an error and the service never
  started), that start is retried once with `--platform=systrap` and the
  unit is recorded as `gvisor-systrap`, with the reason in the log.
  How a failed KVM start is told from a service that ran and failed is
  measured (G7): runsc exits 128 and its standard error, which is also
  the service's, has a line starting `running container: `
  (`kRunscOwnFailureStatus` in `GvisorBundle.cpp`).
- **PID and vPID:** for every running `[Sandboxed]` unit the launch_daemon
  knows the host PID of the process it supervises (runsc's) and the vPID,
  the service's main PID inside its own PID namespace (`1` in both gVisor
  modes, measured in G2).

### unitctl security

| Command | Shows |
|---------|-------|
| `unitctl security status` | the machine: whether runsc is installed (and its version), whether KVM is usable (and why not, if not), and the mode new `[Sandboxed]` starts would get now, with its label; plus how many `[Sandboxed]` units are running in each mode |
| `unitctl security list` | one line per running `[Sandboxed]` unit: name, mode, label, PID, vPID |
| `unitctl sc-service <unit>` | one unit: whether it is in `[Sandboxed]`; if running, its mode, label, PID, vPID, since when, and whether this start fell back (KVM not usable, or the KVM start failed) and why; if not running, the mode it would get now |

- These commands only read, so every user may run them where the control
  socket is readable to them (as `list` and `status`).
- Exit status as for the other commands; `sc-service` on a unit that is
  not in `[Sandboxed]` prints that and exits 0.
- `unitctl status <unit>` of a `[Sandboxed]` unit also gets one
  `Security:` line with the mode and label.

## Phases

- **G1, build (done).** `build/gvisor.cmake` with the three modes, the
  pins, the checksum check and the `gvisor` package component. Acceptance:
  a `prebuilt` configure on amd64 and on arm64 installs a runsc that prints
  its version; a wrong checksum fails the configure.
  Results (2026-12-08, release 20261130.0, a harness project including
  `build/gvisor.cmake` as `CMakeLists.txt` does):
  - amd64: `vos-gvisor` holds `runsc`, `gvisor-bin/` and the licence; the
    installed `runsc --version` prints `release-20261130.0`, and
    `runsc --rootless --network=none do /bin/echo` runs.
  - arm64: the same package contents, hash checked; not run (no arm64
    host or user-mode emulator).
  - A changed hash digit fails the configure ("HASH mismatch").
  - `none` and riscv64 (`prebuilt` taken as `none`) add nothing; an
    unknown `VOS_GVISOR` value fails the configure.
  - `source`: not run (no docker CLI here); to be run in CI.
  - Not yet run through the full tree's configure and `bake` image.
- **G2, launch path (implemented; QEMU acceptance not run).**
  `units/GvisorBundle.cpp` (bundle writer) and the
  start, stop and cleanup path in `UnitManager.cpp`, for `Type=simple`,
  `exec` and `oneshot`; the `[Sandboxed]` section in `UnitLoader`.
  Measures the two unknowns this phase owns: whether the fs cgroup driver
  honours `cgroupsPath` (which picks the resources row above) and the
  service's PID inside the sandbox.
  Acceptance: unit tests compare generated `config.json` files with
  expected ones; in QEMU a test unit in the list reports gVisor as its
  kernel (`dmesg` inside the sandbox), cannot see a host path that is not
  bound, reaches the network with `host` and only loopback with `none`,
  and its `MemoryMax=` is enforced on the host cgroup.
  Results (2026-12-09, runsc release-20261130.0 from the pinned amd64
  tarball, rootless on an amd64 host without root):
  - Code: `gvisor_prepare()` writes `config.json` for the command's
    prepared `ExecRequest` and rewrites the request to start
    `runsc --root=/run/launch_daemon/runsc --platform=systrap
    --network=host|none --overlay2=root:memory,size=<bytes>
    --ignore-cgroups run --bundle=<dir> --pid-file=<dir>/runsc.pid <id>`.
    The bundle carries args, env, cwd, umask, uid, gid, additional gids,
    rlimits, `noNewPrivileges` and the host name; the host process keeps
    stdio, nice, OOM score, I/O and CPU scheduling and the unit's cgroup.
    A missing runsc fails the unit with "gVisor not installed". Other
    types fail with "Type=... is not supported for [Sandboxed] units
    yet". `ExecStartPre=`, `ExecStartPost=`, `ExecStop=` and
    `ExecStopPost=` still run on the host, logged; the keys of later
    phases are logged per start.
  - `launch_unit_test`: `[Sandboxed]` parsing and the overlap with
    `[Provided]`, two golden `config.json` files compared byte for byte,
    the request rewrite, `X-GvisorOverlaySize=` (`128M`, `64MiB`, bytes;
    invalid values fail the unit), the missing runsc. 273 checks pass.
  - End to end (`LAUNCH_UNIT_TEST_RUNSC` set, `--rootless` added): a
    oneshot bundle exits 7 and runsc returns 7; inside, `$$` is 1, `dmesg`
    starts "Starting gVisor...", the host name is the one given,
    `/proc/<test's host PID>` does not exist, a write to `/tmp` succeeds
    and does not reach the host, a write to the bound `RuntimeDirectory=`
    does. A running unit stopped with `runsc kill <id> 15` ran its TERM
    trap and runsc returned its exit status 42; afterwards the container
    was gone and cleanup left nothing under `--root`. 300 checks pass.
  - Root filesystem: with `root.readonly` true runsc puts no overlay on
    the root and every write fails with EROFS; with it false and
    `--overlay2=root:memory` writes go to the overlay and not to the host.
    The bundle sets it false. Without a memory overlay (the default
    `root:self`) rootless runsc failed to create its filestore for a root
    of `/`.
  - Overlay size: `--overlay2=root:memory,size=1M` (also `1m`, `1048576`)
    let 1 MiB be written, then ENOSPC; `df /` showed 1.0M. The bundle
    passes bytes.
  - Bind mounts: runsc cannot create a missing mount point in the
    read-only host root (`mkdir ... permission denied`), so the writable
    directories are bound at their own path, which exists once the
    launch_daemon has created them.
  - Signals: `runsc run` does not forward them. SIGTERM or SIGHUP to it
    made it exit 255 without the service seeing the signal, and left the
    container in state "stopped" on disk; SIGINT was ignored. A later
    `runsc run` with the same ID then fails ("container already exists"),
    so the launch_daemon runs `runsc delete --force <id>` before each
    start (it exits 0 when there is no container). `runsc kill <id> <n>`
    (numbers accepted, `--all` for every process) reaches the service.
  - Exit and cleanup: `runsc run` exits with the service's status, 128+n
    when it was killed by signal n (137 after `runsc kill ... KILL`), and
    deletes its container when the service exits.
  - `--pid-file` holds the host PID of the sandbox process, not of the
    service.
  - Container IDs: runsc refused `a@b.service` ("invalid container id");
    the ID is the unit name with bytes outside `[A-Za-z0-9.-]` written as
    `_XX`.
  - Network: `--network=none` showed only `lo` in `/proc/net/dev`,
    `--network=host` the host's interfaces.
  - User settings: uid 1000, gid 1001, additional gids, umask 0077,
    `RLIMIT_NOFILE` 1024/4096 and `NoNewPrivs: 1` were all in effect inside.
  - Host name: without the OCI `hostname` field it was empty inside (with
    or without a uts namespace); the bundle sets the host's.
  - Known limits:
    - A service that exits with a status of 129 to 192 itself is taken
      as killed by signal (status - 128), since `runsc run` reports a
      signal death that way. This matters for `SuccessExitStatus=` and
      `Restart=`. Telling them apart needs the container's own exit
      record (to look at with `runsc wait`/`runsc state` in G3).
    - Arguments and environment values go into `config.json` as bytes;
      invalid UTF-8 in them is not rejected and would be altered by the
      JSON decoder.
  - Not measured: cgroup placement and limits as root (see the unknowns
    table), the root-only `/etc` writes through the overlay (rootless,
    `/etc` was not writable by the sandbox's root), arm64, and the QEMU
    acceptance above (network reachability, `MemoryMax=`).
- **G3, directives.** The mapping table above, measured one key at a
  time (including whether capabilities apply). Acceptance: one QEMU test
  unit per row.
- **G4, notify.** The per-unit notify socket. Acceptance: a
  `Type=notify` test unit reaches `active` only after `READY=1`.
- **G5, sockets.** With Phase 3's `.socket` units, `--pass-fd`.
  Acceptance: a socket-activated test unit answers on its port.
- **G6, real units.** Move the first distro units into `[Sandboxed]` one
  at a time, each with a boot test in QEMU and then on hardware.
- **G7, sandbox modes (implemented; QEMU acceptance not run).** The mode
  choice with fallback, PID/vPID, and `unitctl security status|list`,
  `unitctl sc-service` ("Sandbox modes" above). Acceptance: host tests for
  the choice (KVM usable or not, runsc present or not, the KVM start
  failure falling back) and for the three commands' output; in QEMU
  without nested KVM a unit runs as `gvisor-systrap`, and on a host with
  `/dev/kvm` as `gvisor-kvm`.
  Results (2026-12-13, runsc release-20261130.0 from the pinned amd64
  tarball, hash checked, rootless on an amd64 host with a usable
  `/dev/kvm`, without root):
  - Code: `units/SandboxMode.cpp` holds the choice,
    `choose_sandbox_mode()`, which takes the probes as functions (runsc
    installed; KVM usable, with the reason when not; KVM is asked only
    with runsc installed), and `kvm_usable()`, which opens the device
    read-write and asks `KVM_GET_API_VERSION` for `KVM_API_VERSION` (12).
    `UnitManager` chooses at each start in `_CheckSandboxed()`, logs the
    mode, label and reason, and fails the unit with "no sandbox available"
    without runsc; `gvisor_prepare()` takes the platform. `unitctl`
    gets the commands `security-status`, `security-list` and `sc-service`
    on the wire with the records `security`, `machine`, `running` and
    `sandbox` (`ControlProtocol.h`); they only read, so the control
    server lets every user run them.
  - The KVM failure signal, measured by running runsc under a seccomp
    filter that makes `KVM_CREATE_VM` or `KVM_GET_API_VERSION` fail with
    EPERM: runsc exits 128 and writes one line to its standard error,
    `running container: starting container: ... the sandbox exited before
    the container started (see the sandbox logs)` (through
    `setting up network` with `--network=none`, through `starting root
    container` with `host`); the service writes nothing. A service that
    exits 128 itself also makes runsc exit 128, without that line. The
    pid file is written in both cases, so it is no signal. The check is
    `gvisor_kvm_start_failed()`; the launch_daemon reads what was
    written to the unit's standard error file since the start. A oneshot
    is retried within its start; for `simple` and `exec` the exit is
    seen after the unit became active, and `_HandleMainExit()` runs the
    start again with systrap (`ExecStartPre=` included).
  - `launch_unit_test`: every probe combination, `kvm_usable()` on a
    missing path and on `/dev/null` (`KVM_GET_API_VERSION: Inappropriate
    ioctl for device`), the platform in runsc's command line, the measured
    runsc messages against the signal, the retry through a stand-in runsc
    that fails with `--platform=kvm`, the protocol records, command line,
    exit statuses and output of the three commands and the `Security:`
    line, and the client against the fake server. 1868 checks pass (1921
    with `LAUNCH_UNIT_TEST_RUNSC`), also with
    `-fsanitize=address,undefined`.
  - End to end with runsc (`LAUNCH_UNIT_TEST_RUNSC`, `--rootless`):
    with `--platform=kvm` a oneshot exits 7, `$$` is 1 and `dmesg` starts
    "Starting gVisor..."; the same bundle with KVM refused by the seccomp
    filter (the test runs itself with `--kvm-block`) gives the failure
    signal, and then runs with systrap. A running service under KVM
    stopped through `runsc kill`, given `--platform=systrap` like every
    `runsc kill`, ran its TERM trap and runsc returned 42.
    `runsc --version` printed `runsc version release-20261130.0`.
  - Known limits:
    - The signal needs the unit's standard error to be a file (the
      default, the unit's log); with a terminal or `null` a KVM failure
      is logged and handled as the service's exit.
    - runsc's own errors after the service started (a sandbox that dies
      later) would meet the signal too and restart the unit with systrap
      once.
    - A oneshot is not listed by `security list` while it runs: only
      units with a watched main process count as running.
  - Not measured: a machine without `/dev/kvm` or without access to it
    (the probe's reason was checked on stand-in paths only), runsc as
    root, arm64, and the QEMU acceptance above.

## Open questions

- **`sandbox` networking.** Whether to build the per-unit network
  namespace setup it needs (see "Network"), and for which units.
- **Kernel.** The boards' kernels must be 5.6 or newer (to check per
  board before G6).
