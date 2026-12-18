# Runtime debugging in a headless VM

How an agent reproduces and fixes a runtime failure (black screen, app_server
crash, a Wayland client that never shows) without a human at the QEMU window.
The goal is a **tight**, **red-capable** loop: one command that shows the
user's exact symptom, runs unattended, and takes seconds to minutes.

Scripts live in `docker/debug/`; each one documents its options in its header.

## Pick the cheapest layer that goes red

| Layer | Command | Time | Catches |
|---|---|---|---|
| Host tests | wlroots-koan tests in the builder container (below) | seconds | Wayland protocol, adapter, queue logic |
| Packages | `docker/debug/build-debs.sh` + `docker/debug/vm-install-debs.sh` | ~1 min | anything in app_server, janus, kits |
| Image | full `./podman-compose up --build` ISO (root `AGENTS.md`) | ~10 min | image assembly, first boot |

Start at the top. Drop a layer only when the bug cannot show up in the one above.

## Memory budget

The VM takes 4 GiB. Check `free -g` first and keep at least 6 GiB available:
the user may have their own VM running, and VS Code's C/C++ extension
(`cpptools-srv2`) can take ~10 GiB indexing an on-disk build tree
(`generated.*/`). An OOM kills the desktop app and every VM. Ask the user to
exclude `generated.*` from indexing rather than stopping their processes.

## Steps: VM session

1. Boot in the background, then get a root shell on the serial console:

   ```sh
   export VOS_DBG_DIR=/tmp/vosdbg        # under 108 bytes: UNIX socket limit
   docker/debug/qemu-headless.sh &       # default ISO: generated.release/output/vos-uefi.iso
   docker/debug/vm-shell.sh              # appends systemd.debug_shell=ttyS0 at GRUB
   ```

   Done when `vm-shell.sh` prints `root shell ready on serial` (about
   30 s; it polls GRUB and the prompt, no fixed sleeps).

2. Drive it with `docker/debug/vmctl.py` (`vmctl.py help` lists every
   option). **Never sleep for a guessed time**: wait for the change you
   expect, so a step continues the moment the guest reacts and a slow one
   fails loudly (exit 3) instead of racing on:
   - `run 'COMMAND'` runs a shell command in the serial root shell and
     returns as soon as it finishes, with its output and exit status
     (`--timeout`, default 60 s; on a timeout it sends Ctrl-C);
   - `send 'TEXT' --until REGEX` types raw text (escapes such as `\r`,
     `\x03`) and returns on the first match; `--resend S` re-types it
     every S seconds while waiting (Enter until a prompt answers),
     `--idle S` returns once the console is quiet. `send TEXT SECONDS`
     alone still reads for a fixed time: avoid it;
   - `wait-serial REGEX` polls `serial.log`, `wait-up` polls QEMU;
   - `shot FILE.png` takes a screenshot (look at it, it is the user's
     view); `shot FILE.ppm` keeps one as a reference for `match` below;
   - `hmp "sendkey ret"` presses Enter on the guest display. On the
     first-boot screen that is **Try It Now**: it starts the live session
     (user `vos-live`, uid 995; the greeter runs as `vos_login`, uid 999);
   - `move X Y`, `click X Y`, `drag X1 Y1 X2 Y2 [qcode...]` drive the
     pointer in screen pixels. The guest mouse is an absolute VMware
     VMMouse, so HMP `mouse_move` (relative) does nothing;
   - keys: `key QCODE...` presses a chord (`key ctrl w`), or `hmp
     "sendkey ctrl-w"`, or modifiers held during a drag. QEMU's left
     modifiers are `ctrl`, `alt`, `shift`, `meta_l` (`ctrl_l` is
     rejected). In the live keymap Left Alt is Control, Left Ctrl is
     Command and AltGr (`alt_r`) or Right Win (`meta_r`) is Option, the
     Stack & Tile key. Stacking only takes when the drag moves in small
     steps (`drag` does): S&T probes the previous event's pointer
     position against the dragged title bar.

   Every input command (and `shot`) takes `--wait MODE`, polling the
   display every 0.1 s after the action until `--timeout` (default 10 s):
   - `change`: differs from the frame just before the action;
   - `stable`: held still for `--stable-for` (default 0.4 s);
   - `settle`: change, then stable. It only knows the screen stopped
     moving: a transition with a pause (greeter gone, desktop not drawn
     yet) settles early;
   - `match --ref FILE.ppm`: looks like the reference. Use it whenever
     the end state is known (a window closed, a dialog back).

   `--region X,Y,W,H` watches part of the screen (skip the Deskbar clock
   and text carets); changes of at most `--noise` pixels (default 48) are
   ignored. The guest draws the pointer into the frame: move it out of
   the region before taking a reference. `--retries N` repeats an action
   that is safe to repeat when its wait times out. Example:

   ```sh
   V=docker/debug/vmctl.py
   $V move 1270 790 && $V shot /tmp/vosdbg/desk.ppm   # reference, pointer parked
   $V click 595 55 && $V click 595 55 --wait settle   # open a folder
   $V key ctrl w --wait match --ref /tmp/vosdbg/desk.ppm --region 0,120,1100,680
   ```

   Every wait is logged with its duration to `$VOS_DBG_DIR/vmctl.log`;
   waits that used more than half their timeout are flagged `slow`. Read
   it when a run is slower than expected.

   Process names are rewritten at runtime, so `pgrep NAME` can miss a
   running server; check `/proc/<pid>` or `ps -eo pid,comm` before
   concluding it died.

3. Reproduce the symptom and capture evidence before forming a theory.

## Steps: package loop

1. Configure an on-disk tree once (the default build uses a tmpfs that
   vanishes):

   ```sh
   VOS_WITH_WLROOTS=ON VOS_CMAKE_EXTRA_OPTS="-DVOS_WITH_WLROOTS=ON" \
   VOS_BUILD_DIR=generated.release VOS_BUILD_TYPE=Release \
   VOS_TMPFS_BUILD=0 VOS_IMAGE_TYPES=none \
     ./podman-compose run -T --rm build ./docker/build.sh
   ```

   If configure fails on `gio-2.0`, `image_tree/chroot` is a stub: move it
   aside (`chroot.stub-backup-<date>`) and rerun so `setupenv.sh` builds it.

2. After each edit: `docker/debug/build-debs.sh` (incremental ninja + cpack;
   debs land in `generated.release/`, `VOS_IMAGE_TYPES=none` alone produces
   none), then `docker/debug/vm-install-debs.sh` (installs every VOS deb the
   guest already has, restarts janus, returns once the greeter holds
   still). Done when it prints `DPKG_EXIT=0` and one `app_server` (not
   `app_server is NOT running`). Then `hmp "sendkey ret" --wait settle` to
   re-enter the session.

## Steps: host tests

Build the wlroots-koan tests with the Layer 1 wrapper from
`src/add-ons/wlroots-koan/AGENTS.md`, adding `-DWLROOTS_KOAN_BUILD_TESTS=ON`,
and run `ctest --test-dir /tmp/wb --output-on-failure` in the same container.

A test counts only once you have watched it go **red**: bind-mount the old
file (`git show HEAD:path > copy`) or a deliberately broken copy over the
source with `-v copy:/vitruvian/path:ro`, see the failure, then green on the
real file.

## Steps: WLCS in the VM

With the VM from "Steps: VM session" running debs that contain
`koan_test_v1`, run `docker/wlcs/run-wlcs-vm.sh` (optionally
`-- --gtest_filter=...`). It enables test control in the guest
(`/run/koan-test-control`, root-owned), restarts the session, runs WLCS as
the session user and writes `wlcs.xml`, `wlcs.log` and `classified.txt` to
`generated.wlcs-vm/`. The full suite takes about two minutes. Test control
stays on in that guest until it reboots.

## Where the evidence is

- **app_server output**: `/var/log/app_server.log`. janus_session sends every
  server's stdout/stderr to `/var/log/<name>.log` and appends across
  restarts; the last `DrmHWInterface: janus-managed` line starts the current
  instance.
- **Crash loops**: `journalctl -b | grep janus_session`. After three
  `app_server died` within 60 s janus gives up: that is the black screen.
  `app_server.service` itself is skipped in greeter mode; janus_session
  starts the servers.
- **Aborts**: asserts are active in every build type (`NDEBUG` is never
  defined), so a wlroots assertion kills app_server with a "Guru Meditation"
  block and a glibc backtrace in its log.
- **Backtraces through libc**: the Guru backtrace stops at libc frames.
  `apt-get install -y gdb` in the guest (after `vm-install-debs.sh`, which
  keeps apt consistent) and attach `gdb -p $(pgrep -x app_server)` before
  triggering the bug; pass SIGTERM/SIGPIPE/SIGUSR* with `handle ... nostop`.
  The builder image has no gdb; debug host-test hangs with the host's gdb.
- **Wayland clients**: run them the way the desktop would, with Tracker's
  environment and the session user:

  ```sh
  T=$(pgrep -x Tracker); xargs -0 -a /proc/$T/environ sh -c \
    'exec setpriv --reuid=995 --regid=995 --init-groups env -i "$@" firefox-esr --new-instance about:blank' x &
  ```

  Add `WAYLAND_DEBUG=1` inside the `env` for the client's protocol trace.
  Guest `apt-get` works over QEMU user networking; installs vanish on reboot.
- **Probes**: app_server's wlr_log verbosity is `WLR_ERROR`, so `WLR_INFO`
  lines never show. Log temporary probes with
  `wlr_log(WLR_ERROR, "[DEBUG-xxxx] ...")` using one tag per session, and
  `grep -rn DEBUG-xxxx src/` to remove them all before finishing.
