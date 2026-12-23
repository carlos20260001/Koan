# Porting VitruvianOS onto the air/OS tree

Branch: `airos-haiku-master` (air/OS `master` at `12ad0480dc`, 15 Nov 2026).
Sources: VitruvianOS `upstream/master` = `4d8c5ed719`, Koan `master` =
`c7bbbdb3ed`, Nexus = `0730b1cbed`.

Goal: the air/OS userland (Haiku R1/beta6 + air/OS) hosted on the Linux
kernel the way VitruvianOS does it: Nexus kernel modules for ports, sems and
node monitoring, `libroot2` as the libroot, evdev/libinput input add-ons,
Debian packages and ISO/RAW images built by VitruvianOS's CMake + bake
pipeline inside Koan's Podman container.

## Rules

- **Layout: in place.** VitruvianOS paths are kept verbatim so later
  `git cherry-pick -x <sha>` from `upstream/master` applies directly. Where a
  Haiku file already exists (keyboard/mouse add-ons, three `libroot/posix`
  files, shared headers) the VitruvianOS change is applied as a three-way
  merge onto the air/OS version.
- **CMake replaces Jam, directory by directory.** Every directory that is
  ported gets a `CMakeLists.txt` (VitruvianOS's where it has one, written new
  otherwise). Decision of 2026-11-16: the target is Linux + Nexus only, so a
  directory's Jamfile is deleted as soon as CMake builds its replacement, and
  the parent Jamfile stops including it. Directories whose CMake side does
  not build yet keep their Jamfile until it does.
- **No Haiku kernel.** `src/system/kernel` holds only Nexus and its
  `CMakeLists.txt` (2026-11-16). Jam targets that compiled kernel sources
  (boot loader, runtime loader, kernel add-ons/drivers, some tests) no longer
  build; what to do with them is decision D1 below.
- **Authorship.** A port is a commit whose git Author is the VitruvianOS
  author. Single commits: `git cherry-pick -x`. Snapshots (first landing of a
  component): Author = the dominant upstream author, message says
  `Ported from VitruvianOS/Vitruvian <sha>` and which paths. Every port
  carries the trailers
  `Co-Authored-By: carlos20260001 <carlosforgithub2026@outlook.com>` and
  `Co-Authored-By: Claude <model> <noreply@anthropic.com>`.
  Adaptation work (CMake trimming, merge glue) goes in separate commits of
  our own.
- **Licence.** GPL-2.0 appendix in `License.md`; the GPL text is already in
  `data/system/data/licenses/GNU GPL v2`.
- Nothing here is verified on hardware. "Builds" means the stated command was
  run and its result observed; it is written next to each checkbox.

## Milestones

### M0 - Branch, licence, tracker
- [x] `airos-haiku-master` created from `airos/master` (`12ad0480dc`)
- [x] `License.md`: GPL-2.0 appendix for VitruvianOS/Koan/Nexus code
- [x] `PORTING.md` (this file)
- [x] `ReadMe.md`: mention the appendix in the licence paragraph
- [x] Nexus submodule at `src/system/kernel/nexus` (`Numerio/Nexus` @ `0730b1cbed`);
      since 2026-11-17 the Koan fork `carlos20260001/Nexus`, branch `koan` (see M3)

### M1 - Debian builder (from VitruvianOS `upstream/master`)
Files: `CMakeLists.txt` (root), `configure`, `bake`, `build/*.cmake`,
`build/cross/`, `build/profiles/`, `build/scripts/bake.sh`,
`build/scripts/lib/*.sh`, `build/scripts/{runkvm,setupenv,vm-boot-recovery}.sh`,
`data/debian/`, `vos.pc.in`, `src/CMakeLists.txt`, `src/tools` (buildtools:
`rc`, `xres`, `resattr`), `.dockerignore`.
- [x] Import the files above (snapshot, Author Numerio) — `a13fa8401a`; VitruvianOS's
      `configure` lives as `vos-configure` (Haiku's Jam `configure` keeps its name);
      always call `vos-configure` directly, from inside the build dir. The
      dispatcher in Haiku's `configure` (`cc1673711d`) was reverted in `f1ac7fa3c6`
- [x] `src/CMakeLists.txt` and `build/profiles/*.cmake` trimmed to directories
      that exist in this tree; `src/system/CMakeLists.txt` adds `kernel`,
      `libroot`, `libroot2` only — `94c1b676c4` (guards marked "ported subset")
- [x] `build/deps.cmake` keeps only the dependencies the ported subset needs
      (udev, blkid, zlib, evdev, libinput, xkbcommon); the rest stays behind
      the same `find_package` guards it has upstream
- [x] `./vos-configure --build-buildtools` builds `rc`/`xres`/`resattr` — fixed by M9 W1-K1; was FAIL:
      buildtools mode compiles 8 libroot2 files (M4), 26 `src/kits` files and 25
      shared files that differ from air/OS (`headers/build/*`, `src/bin/rc`,
      `src/build/lib{be,root}`, `src/tools/locale`); host also lacks bison/flex
- [x] `cd generated.amd64 && ../vos-configure --buildtools=<Koan buildtools> --arch=amd64 --build-type=Release`
      → "Configured correctly!"; in the `vitruvian_build` container `ninja` and
      `ninja nexus` pass (host lacks `attr`, debhelper, dkms)
- [x] `bake` packaging produces a `vos` deb — done in the M9 W4 ISO run (the debs and `vos-uefi.iso`); was not run; `cpack -G DEB` in the
      container already emits `VOS-0.6.3-Linux-{runtime,data,dev,buildtools}.deb`
      (runtime is empty until M4)

### M2 - Docker builder (from Koan `master`)
Files: `docker/Dockerfile`, `docker/build.sh`, `docker/run-qemu.sh`,
`docker/README.md`, `docker/debug/*`, `docker/wlcs/*` (kept, unused),
`docker-compose.yml`, `podman-compose`, `.dockerignore`, plus Koan's deltas to
`build/scripts/lib/{chroot,common,image}.sh`, `build/scripts/bake.sh`,
`build/profiles/*.cmake`, `configure` (rootless Podman, tmpfs build, ccache,
`VOS_WITH_WLROOTS` passthrough).
- [x] Import `docker/`, `docker-compose.yml`, `podman-compose` — `e0f128dc98`; the
      service is `container_name: vitruvian-airos-build` so it never starts Koan's
      `vitruvian-build` container
- [x] Apply Koan's `build/scripts` and `configure` deltas on top of M1 — `0243fdf7ee`
      (applied to `vos-configure`); `e90c04cf62` makes `docker/build.sh` call
      `vos-configure`, adds `VOS_BUILDTOOLS_DIR` and a clear stop while the
      buildtools cannot be built (M4); `VOS_WITH_WLROOTS` is inert here
- [x] `./podman-compose build` → `localhost/airos-port-docker_build` (all layers from Koan's cache)
- [ ] `VOS_IMAGE_TYPES=none ./podman-compose up --build` runs configure in
      the container — as given it stops at the buildtools step with the M4 message.
      With `VOS_BUILDTOOLS_DIR=prebuilt-buildtools VOS_TMPFS_BUILD=0
      VOS_BUILD_DIR=generated.release` (Koan's rc/xres/resattr copied in) it
      debootstraps trixie, `vos-configure` says "Configured correctly!", `ninja`
      runs its 2 attr steps, exit 0. `data/keys/` imported afterwards so
      `VOS_REPO_KEY` is no longer needed. Git is unusable inside the container for a
      worktree (`.git` is a file), so versions read `git0.unknown`
- [x] `docs/koan/BUILDING.md`: how to build this tree with the container — `10f1726d76`

### M3 - Nexus
- [x] Submodule added and initialised (M0)
- [x] `src/system/kernel/CMakeLists.txt` from VitruvianOS (dkms packaging) — in `a13fa8401a`
- [x] `nexus-dkms` deb builds inside the container — `ninja nexus` in
      `vitruvian_build` → `nexus-dkms_0.3.0+git0.0730b1c_all.deb`
- [x] Module builds against the container's `linux-headers` (`make -C src/system/kernel/nexus/nexus`)
      — Debian 6.12.117 `rt-amd64` and `amd64`: `nexus.ko`, `area.ko`,
      `nexus_node_monitor.ko`, 0 warnings, before and after the fork's patch
- [x] **Fork** (user decision, 2026-11-17): `carlos20260001/Nexus`; `main` mirrors
      `Numerio/Nexus`, `koan` = main + Koan patches, merged from upstream before the
      pointer moves. Patch `71e5929`: `NEXUS_THREAD_WAITFOR` honours `flags`/`timeout`
      (`calculate_timeout()`, boottime clock; a zeroed request waits as before).
      Submodule switched in `7c67bf5ea3`
- [ ] Runtime test of the timed wait with the module loaded (QEMU)

### M4 - libroot and libroot2 (from VitruvianOS `upstream/master`)
Files: `src/system/libroot2/` (73 files, new), `src/system/libroot/CMakeLists.txt`,
`src/system/libroot/posix/CMakeLists.txt`, VitruvianOS versions of
`libroot/posix/{send_signal.c,stat.c,user_group_common.cpp}` (exist in Haiku
at `posix/signal/`, `posix/sys/`, `posix/`), `headers/private/system`,
`headers/private/kernel` deltas, `headers/os/kernel/OS.h` and other shared
headers libroot2 compiles against (`syscalls.h`, `VRefCache.h`,
`MountInfo.h`, `fs_volume.h`, `locks.h`, `util/KMessage.h`, ...).
- [x] Snapshot import of `src/system/libroot2/` (Author Numerio) — `e5d7ee766a`
- [x] `src/system/libroot/{,posix/}CMakeLists.txt`; the three posix files —
      `4c197f871e`, `4c60665ee7`: `send_signal.c` (identical to Haiku's) and
      `stat.c` (Linux rewrite) placed at `libroot/posix/`, Haiku's copies untouched;
      `user_group_common.cpp` merged under `__VOS__` (registrar port by `find_port`)
- [x] VitruvianOS-only private headers imported (`fc3e2d248d`, `ae9bc680d3`);
      29 shared headers/sources merged under `__VOS__` (`6e9e18da96`): `OS.h`,
      `Errors.h` (host errno table), `SupportDefs.h`, `Message.h`, `Roster.h`,
      `Entry/Node/Statable/StorageDefs.h`, `Locker.h` + `Locker.cpp` (BLocker on a
      user_sem), `syscalls.h`, `KMessage.h`, `directories.h`, ... `gcc -E` without
      `__VOS__` is identical to air/OS for all 29. `build/defs.cmake` defines
      `__VOS__=1` globally; `headers/posix` (Haiku libc) is replaced on the include
      path by a 7-file overlay of VitruvianOS's posix headers (`22e59bfe34`).
      Merge bases were the closest Haiku revisions (histories share no commit)
- [x] `ninja root` links `libroot.so` — `[70/70] Linking CXX shared library
      src/system/libroot.so` in `vitruvian_build` (host lacks libudev headers);
      undefined symbols only glibc/libstdc++/udev/blkid. Links against a
      `be_bootstrap` subset (List, PointerList, String, StringList, Flattenable,
      Locker, UserSemaphore) in new `src/kits/{,support/}CMakeLists.txt` (`dadf6629b1`)
- [ ] libroot tests — upstream has none for libroot2; `src/tests/system/libroot/os/system_watching_test`
      hand-linked against `libroot.so` runs to "Can't open Nexus IPC" (needs nexus.ko;
      its `Test()` macro needs `be`)
- [ ] Remaining libroot2 commits after the snapshot listed here as they are
      cherry-picked — none yet (snapshot is at `4d8c5ed719`)
- [x] Buildtools build since M9 W1-K1 (the `packages.cmake` posix-subset part is still open); was failing at
      `src/build/libbe/storage` (`src/kits/storage/sniffer/CharStream.cpp` missing);
      `packages.cmake` still installs all of `headers/` (needs the 7-file posix subset)

### M5 - evdev input add-ons (from VitruvianOS `upstream/master`)
43 commits touch `src/add-ons/input_server/devices/{keyboard,mouse}`,
`devices/LinuxEvdevShim.h`, `devices/UdevDeviceName.h` (list:
`git log --oneline upstream/master -- src/add-ons/input_server/devices/keyboard src/add-ons/input_server/devices/mouse`).
air/OS has 229 of its own commits on the same add-ons (touchpad gestures,
scroll phases), so this is a three-way merge, not a copy.
- [x] `devices/LinuxEvdevShim.h`, `devices/UdevDeviceName.h`, `devices/CMakeLists.txt` imported — `665ba4e11c`
- [x] `keyboard/`: evdev + xkbcommon backend merged into the air/OS
      `KeyboardInputDevice`, `LinuxKeycodeMap.h` imported, `CMakeLists.txt` — `a2078d6b88`
- [x] `mouse/`: evdev/libinput backend merged into the air/OS
      `MouseInputDevice` (keep air/OS's `movement_maker` gestures), `CMakeLists.txt` — `9e98c0ec6b`.
      Merge shape: base is VitruvianOS's 2019 import `49ecebd96d`; every air/OS change
      since is either already in VitruvianOS or Haiku-driver specific, so each file is
      the air/OS text and the VitruvianOS text interleaved under `#ifdef __VOS__`
      (`-D__VOS__` reduces byte-for-byte to `upstream/master`, without it to air/OS).
      Follow-up: split the two backends into separate source files
- [x] `src/kits/shared/PointerControlCore.cpp` (used by the mouse add-on) imported, plus
      `headers/private/input/{PointerControlCore,XVitruvianInputProtocol}.h`,
      `headers/private/interface/PanelOrientationTransform.h`
- [x] Both add-ons compile under CMake: `libkeyboard.so` and `libmouse.so` build
      with the kits; `input_server`'s device and filter add-ons in `f2b3ddfdcb`
      (keyboard and mouse work in QEMU). History of the block, when the kits were
      not on CMake yet: Missing targets: `be`, `shared`,
      `localestub`, `input_server`; no `src/add-ons/CMakeLists.txt` chain yet. Missing
      header deltas (each an observed error against this tree's headers):
      `headers/build/LinuxBuildCompatibility.h` (defines `__VOS__`),
      `InputServerDevice.h` (`B_GET_DEVICE_DESCRIPTION`, `UDEV_ROLE_*`...),
      `AppDefs.h` (`B_SEAT_ENABLED`...), `InterfaceDefs.h` (`B_F13_KEY`..`B_F24_KEY`),
      `private/shared/Keymap.h` (xkb lookups), `LaunchDaemonDefs.h` (`B_JANUS_SWITCH_VT`),
      `private/system/syscalls.h` (`fd_set` vs glibc). Hazard: VitruvianOS's
      `private/input/keyboard_mouse_driver.h` redefines `KEY_*` as evdev codes; must
      come with the kits under `__VOS__`. Syntax check with `-D__VOS__` against
      VitruvianOS's headers: 0 errors in all 6 files
- Jam build of the two add-ons — moot: their Jamfiles were retired in M6
      (`c96ff2222f`). Signatures follow the tree-wide `x-vnd.vos-*` rename (M6)

### M6 - Retire Haiku-only code (decision 2026-11-16)
- [x] Haiku kernel sources deleted (612 files), `src/system/kernel` keeps
      `CMakeLists.txt` + `nexus` — `564cc23cd0`
- [x] Jamfiles retired where CMake builds the replacement: all 78 under
      `src/system/libroot`, `devices/keyboard`, `devices/mouse`; parents updated — `c96ff2222f`
- [x] After both: `vos-configure` "Configured correctly!", `ninja root` →
      `libroot.so`, `ninja nexus` → `nexus-dkms_*.deb` (container)
- Kept for now (CMake side not building yet): `src/bin/rc`, `src/build/*`,
  `src/tools/locale`, `src/kits/support` Jamfiles
- [x] Call `./vos-configure` directly; Haiku `configure` dispatcher reverted — `f1ac7fa3c6`
- [x] Adopt VitruvianOS `25ceefa95a`: every `x-vnd.Haiku`/`x-vnd.haiku` token →
      `x-vnd.vos` in 5421 files, six `mime_db/application/x-vnd.haiku-*` types
      renamed — `4385f4ca1b`. `x-vnd.Be-*` untouched; the two `.patch` files for
      external trees left as they are; no length-based prefix checks found;
      `libroot.so` still builds. No install migration (`vos-signature-migrate`
      not ported: no existing installs)
- [x] D1: Haiku-kernel-only trees deleted, each replaced by its Linux/VitruvianOS
      equivalent — `d61de85d04`: `src/system/boot` (→ GRUB + bake images),
      `runtime_loader` (→ glibc `ld.so`), `glue` + `ldscripts` (→ glibc crt,
      toolchain link scripts), Haiku libroot sources (→ libroot2; only
      VitruvianOS's 5 files remain under `src/system/libroot`),
      `src/add-ons/kernel` (→ Linux + Nexus). **Kept untouched:**
      `src/add-ons/kernel/drivers/graphics` (GPU drivers, ported Linux DRM pieces)
      and `src/add-ons/accelerants`. Splash sources moved to
      `src/system/boot_splash/` for M7
- [x] D2: keyboard/mouse keep only the Linux path — `252ff7be13`; the 8 files and
      `libroot/posix/user_group_common.cpp` are byte-identical to VitruvianOS
      `4d8c5ed719`; `movement_maker.*` and its `touchpad_scroll_test` deleted
- Userland that M6 deleted with `src/add-ons/kernel` before the "port userland"
  rule (2026-11-16), to restore when its Linux counterpart is ported: the PPP
  userland library `network/ppp/shared/libppp` (ppp_up/pppconfig; →
  ModemManager/pppd), the userlandfs server and netfs server/shared code (→ FUSE).
  All recoverable from `d61de85d04^`
- Known fallout (Jam only, nothing CMake builds): 73 userland files include
  kernel add-on sources/headers (BFS tools, disk systems, network bits). They
  are replaced when VitruvianOS's versions of those directories are ported.
- Resolved in M9 W1-K1: the `#ifdef __VOS__` branches M4 added to shared headers
  (`OS.h`, `Errors.h`, `SupportDefs.h`, ...) keep their Haiku halves. They can
  be resolved the same way once nothing builds the Haiku side

### M7 - air/OS boot splash on Linux (replaces Plymouth)
Port the original Haiku splash code, not a Plymouth theme. VitruvianOS
images install no Plymouth: GRUB passes `quiet splash` and nothing draws
until app_server starts. This milestone fills that gap.

Sources (kept in `src/system/boot_splash/`, see its README): the boot loader's
`video_splash.cpp` (decompress images, draw logo and empty icon row) and the
kernel's `boot_splash.cpp` (light one icon per stage); headers in
`headers/private/kernel/` (`boot_splash.h`, `boot/platform/generic/video_splash.h`,
`video_blitter.h`); image headers from `src/tools/generate_boot_screen.cpp`.

**Artwork** (2026-11-20): the Koan wordmark (`data/artwork/boot_splash/koan_splash_logo.svg`)
above air/OS's stage icons, `headers/private/kernel/boot/images-koan.h`, the default
`VOS_SPLASH_IMAGES` (`cff8afefe1`); regenerate with
`src/system/boot_splash/tools/make-koan-images.sh` (rsvg-convert + the opt-in
`generate_boot_screen` target). air/OS's `images-airos.h` still builds.
**Trademarks:** only Koan and air/OS artwork. The Haiku logo images
(`splash_logo*`, `images-tm*.h`) are Haiku trademarks and must never ship.

Merged in `b92bdc0170` (`port/splash`).

- [x] `vos-splash` — `389ac07399`: static binary (~860 KB, `ldd`: not dynamic), the
      original placement, blitter and zlib decoding with their copyright headers;
      platform layer = DRM dumb buffer through raw ioctls (no libdrm) with `DIRTYFB`
      flushes, `/dev/fb0` fallback (8-32 bpp), clean exit 0 when neither exists.
      Trademark guard: `VOS_SPLASH_IMAGES` defaults to `images-airos.h`; configure
      stops on `images.h`, `images-tm*.h`, `images-sans-tm.h` (checked)
- [x] Stage control — `196d2de0b1`: daemon on `/run/vos-splash.fifo`,
      `--stage N`, `--quit`, `--lit N`; seven Linux boot points
- [ ] initramfs-tools hook + `init-top`/`init-bottom` and systemd stage units —
      `b407da8963`: files, drop-ins and install rules (`build/profiles/splash.cmake`)
      in place; `systemd-analyze verify` and `sh -n` clean; not yet run under real
      `mkinitramfs` and systemd
- [ ] Handoff: app_server side done in W3-A (`quit` to the FIFO after the first CRTC
      set); not yet run end to end. Shown in QEMU (`SET_MASTER` EBUSY before stage 7, succeeds after,
      picture kept). The daemon keeps running across the root switch like plymouthd
      (directory fds for `/dev` and `/run`), reopens when efifb/simpledrm is
      replaced by the GPU driver, and a `vos-splash.service --lit 2` fallback covers
      boots where the initramfs had no frame buffer. app_server side still to do:
      after its first `drmModeSetCrtc` it runs `/usr/libexec/vos-splash --quit`
      (W3). Flicker-free hand-off not checked on a real boot
- [x] Packaging: install rules checked with `cmake --install` (runtime + data);
      `bake` not run
- [ ] Verify: host tests `vos_splash_test` 56 checks, 0 failed (`ctest` 1/1); manual
      QEMU (KVM, OVMF, `virtio-vga` and `virtio-gpu-pci`, busybox initramfs,
      `switch_root`) drew the splash and all seven stages. Not done: full image
      boot via `docker/run-qemu.sh`, `nomodeset`, a real GPU
- Known limits: first connected connector only, no HiDPI scaling, fbdev 32 bpp
  assumes XRGB, no LUKS password prompt; the Debian initramfs has no GPU drivers,
  so BIOS boots without a VESA mode show the splash only from the real root

### M8 - VitruvianOS partitioner (DriveSetup) and installer
The air/OS DriveSetup/Installer drove Haiku's kernel disk device manager and
installed a package-based BFS system; neither exists on Linux. They are
replaced by VitruvianOS's versions (`upstream/master` `4d8c5ed719`), which plan
partition changes in the storage kit and apply them through root helpers.
Merged in `b563cfb440` (`port/installer`).

- [x] Backend (no libbe) — `f2fa21dd71`: `data/libexec/{vos-drivesetup-helper,
      vos-drivesetup-query,vos-install-helper,vos-partition-lib.sh,vos-firstboot-commit}`,
      polkit `org.vitruvian.{drivesetup,drivesetup-query,installer}.policy` +
      `49-vitruvian-installer.rules`, `data/etc/default/grub`, `data/etc/grub.d/15_vos`,
      `data/etc/installer/excludes.list`, `data/share/vos/user-default-groups`.
      Install rules active without the rest of `data.cmake` (`fff162b85b`);
      `cmake --install` puts every file where upstream does. `sh -n`/`bash -n` and
      `xmllint` clean; shellcheck: only benign warnings
- [ ] Simulated install harness `src/apps/installer/tests/sim/` — 101 pass, 5 fail;
      the 5 also fail upstream: VitruvianOS `36ce11e906` lets the helper replace a
      fallback loader carrying its own `installed-by-vos` marker, the older harness
      still expects a refusal. `fuzz.py`: 54 cases, 0 failures. `docker/Dockerfile`
      gained `xfsprogs btrfs-progs grub2-common` (`a699a52d77`)
- [x] libroot2 disk layer (`fs/disk_device.cpp`, `disk_monitor.cpp`) — M4
- [x] Storage kit `src/kits/storage/disk_device/` (+ `jobs/`, `PartitionPlanBuilder`)
      is VitruvianOS's — `2d9c4ef3c3`; `headers/private/storage/{DiskDevice,
      MutablePartition,Partition}.h` replaced (source-compatible additions); 28/28
      files syntax-clean. Its `CMakeLists.txt` waits for the `be` target
- [x] `src/apps/drivesetup`, `src/apps/installer` are VitruvianOS's — `cf30dd9ff9`,
      catalogs `4edb366ddc`, `src/apps/CMakeLists.txt` with per-app target guards
      (`23a3491234`), Jamfiles retired (`9cb2f55635`), note in
      `docs/airos/INSTALLER.md` (`837190118b`). Trademark: DriveSetup keeps air/OS's
      `kLeaf` boot marker instead of VitruvianOS's Haiku-leaf drawing.
      Dropped air/OS-only features: whole-disk GPT+ESP+BFS install and its disk menu
      (`39ee76cd20`), retrying partitioning (`61b9f68707`), `*.starting` marker skip
      (`2bf484d225`), air/OS logo in the Installer window (`23a002ea9e`), the
      `UninitializeContents()` crash fix (`70f9d2cb37`, its source is gone); also
      Haiku 2025-26 DriveSetup/Installer features merged into air/OS (disk image menu,
      type change, EFI loader install/copy, optional packages)
- [x] polkit agent `src/apps/vos-polkit-agent`, `vos-polkit-grant-helper` +
      `data/systemd/vos-polkit-agent.service` — `6a1e42973c`
- [x] Apps link: DriveSetup and Installer build since the kits are on CMake (M9).
      History of the block: Syntax check: DriveSetup 13/15, Installer 7/8 clean;
      the rest need upstream deltas in `Bitmap.h` (`<cstddef>`), `RosterPrivate.h`
      (`LogOut`, 4-arg `_ShutDown`), `private/shared/Keymap.h` (xkb lookups, also M5),
      `LaunchDaemonDefs.h` (`B_JANUS_SESSION_LOCKED`); the grant helper needs
      `libpam0g-dev` from the chroot sysroot
- Notes: `build/packages.cmake` now gates `data.cmake` on `data/systemd/janus.service`
  (the directory exists for the agent unit alone). Jam leftovers:
  `src/kits/storage/Jamfile` lists deleted `disk_device` sources;
  `src/tests/apps/installer/Jamfile` was already broken

### M9 - Whole tree on CMake, no Jamfile left (decision 2026-11-16)
Every one of the 924 Jamfiles goes. Policy decided by the user:
- **Directories both trees have (215: kits, servers, most apps/preferences):**
  merge air/OS into VitruvianOS. VitruvianOS's Linux-hosted sources are the base;
  air/OS's changes since the common Haiku ancestor are merged on top (features
  kept, Linux mechanics from VitruvianOS). CMakeLists is VitruvianOS's, extended
  for air/OS sources.
- **Haiku-kernel-only air/OS directories:** only Haiku kernel modules and
  drivers are deleted, except `src/add-ons/accelerants` and
  `src/add-ons/kernel/drivers/graphics`, which get CMakeLists behind an option
  that defaults to OFF (sources untouched).
- **Userland that talks to Haiku kernel stacks is ported, not deleted** (user,
  2026-11-16): `src/add-ons/disk_systems` (→ blkid/libfdisk/mkfs),
  `src/add-ons/network_settings` and `src/bin/network/*` (→ netlink /
  NetworkManager), net-stack and bluetooth-stack userland (→ Linux sockets,
  BlueZ), `src/bin/makebootable` and `src/tools/makebootable` (→ GRUB/EFI).
- **Other air/OS-only directories** (apps, add-ons, kits that are userland):
  CMakeLists written new; ported to Linux.
- **Tests:** port those that build on Linux (CTest); delete tests of deleted code;
  record the rest.

Merge method (per file in a shared directory): base = the Haiku revision the
VitruvianOS file started from (blob match in this tree's Haiku history, else the
closest), with the `x-vnd.vos` rename applied to the base; air/OS unchanged since
base → VitruvianOS's file; VitruvianOS unchanged → air/OS's file; otherwise
`git merge-file` and hand resolution. Merge commits carry the VitruvianOS
author, list the air/OS commits kept, and both trailers.

Waves (each on its own `port/*` branch, merged here when green):
- [x] W1-K1 — merged `3d55d7c27b` (`port/kits-core`): 280 headers in scope (76 imported,
      124 air/OS, 56 VitruvianOS, 23 merged, incl. `OS.h`, `SupportDefs.h`,
      `Screen.h`, `Window.h`, `Bitmap.h`, `InterfaceDefs.h`, `ServerProtocol.h`,
      `PrivateScreen.h`, `syscalls.h`); the M4 `__VOS__` halves resolved (283 → 5
      uses, all VitruvianOS's own). Display API kept air/OS's (`DeviceScale`,
      `WaitForOutputRetrace`, scan timing; VitruvianOS rotation/temperature/connector
      codes appended to `ServerProtocol.h`, no renumbering). support, app, storage
      kits merged (`b8bc382c82`, `9177f8562f`, `23ebf4e18d`); real `be_bootstrap`;
      buildtools merged (`73d3399c11`), attributes `user.beos.*` as libroot2/Nexus.
      Integrated check on the merged tree (container): `./vos-configure
      --build-buildtools` → this tree's `rc`/`xres`/`resattr`/`linkcatkeys`;
      configure with them → "Configured correctly!"; `ninja root be` →
      `libroot.so`, partial `libbe.so` (84 undefined symbols, all W2 interface/
      locale/icon); `ninja nexus` → deb. TODO(air/OS merge) spots: `OS.h`
      (`debug_printf`), `syscalls.h`, `PrivateScreen.h` (`BaseAddress`/`BytesPerRow`),
      `cpu_type.h`, `LooperList.cpp` (no `__rw_lock_*` in libroot2),
      `ServerMemoryAllocator.cpp` (no `_kern_unreserve_address_range`); air/OS's
      `wait_for_thread_etc()` declared but not in libroot2 (done in `7e4fd44e54`). Not done: kit unit tests
      (cppunit not in tree; standalone ones need W2). 65 differing headers left for
      W2+ (media, midi, bluetooth, net, game, device, print, tracker, agg, cppunit)
- [x] W1-C: cleanup — merged `c774b58282` (`port/cleanup`). **No userland deleted**
      (user rule); every candidate kept for a later wave with its Linux counterpart:
      `disk_systems` → blkid/libfdisk/mkfs via `PartitionPlanBuilder`;
      `network_settings`, `servers/net`, `bin/network/*` → NetworkManager
      (VitruvianOS `libnetapi/NMBackend`, ModemManager), iproute2/netlink;
      `system/libnetwork` → glibc + nss-mdns; `libs/compat` → nl80211/OpenSSL;
      bluetooth server/add-ons/tools → BlueZ (VitruvianOS `BlueZBackend`);
      makebootable/bootmanager/writembr → GRUB/EFI; debugger/debug kit/debug_server →
      ptrace, `/proc`, perf; bfs/fat shells → FUSE; `libs/nvmm` → KVM; Haiku image and
      hpkg tools → bake/Debian. GPU: `VOS_WITH_HAIKU_GPU_DRIVERS` (OFF) in
      `src/add-ons/CMakeLists.txt` + `HaikuGpu.cmake`; all 55 accelerant/graphics
      directories have CMakeLists, Jamfiles gone, no source changed (`340df28d89`,
      `d06a6a13ae`). OFF: configure + `ninja root` green. ON: configure green; 8
      accelerants and `amdcopytest` compile, kernel drivers cannot (no Haiku kernel);
      7 accelerants wait for `be`; `intel_extreme/kernel_cpp.cpp` came from the
      deleted kernel. Tests of kernel code deleted (`0817ae4a6e`: system
      boot/runtime_loader/glue, add-ons/kernel except `graphics/dp_sink`, kernel
      net-stack shells, kernel tests VitruvianOS lacks); the libroot userspace tests
      were restored (`b30650969d`). Jamfiles: 923 → 766
- [x] W2: `src/kits/{interface,locale,translation,shared,tracker,...}`, `localestub`;
      `be`, `tracker`, `translation`, `shared`, `localestub` link
      - [x] W2-A merged `2d885506c7`: interface kit merged (air/OS DeviceScale,
            WaitForOutputRetrace, scan timing, multi-monitor kept; VitruvianOS rotation,
            reflection, temperature, connector, change-confirm, grabs, fire-and-forget
            MoveTo/ResizeTo on top; no air/OS feature dropped), locale (system ICU),
            libicon (VitruvianOS supersampling + air/OS density icons), agg, linprog,
            alm; `localestub` defined; libbe embeds air/OS `Icons.rdef`. `be` links;
            left undefined: 5 libshared symbols (HSL, EmojiTables, DragTrackingFilter).
            CTest 2/2. `src/CMakeLists.txt` adds userland dirs only where a CMakeLists
            exists; new `VOS_BUILD_TESTS` option. For W3: app_server must not reply to
            AS_WINDOW_MOVE/RESIZE and must handle AS_ACQUIRE/RELEASE_POINTER/KEYBOARD_GRAB
      - [x] W2-B merged `159105bf61`: shared, tracker, translation merged;
            textencoding VitruvianOS's (glibc iconv); screensaver sources identical.
            Tracker: VitruvianOS base (vref model, XDG trash, DisksWindow, statx) with
            all air/OS features (tabs, sidebar, details pane, breadcrumb/search, Quick
            Look and thumbnails, tags, grouping, folder sizes, batch rename, network
            shares, per-monitor background, scaling fixes, air/OS artwork; 31 jmgasper
            commits). Merge bases capped at VitruvianOS's last Tracker sync (~hrev59405)
            because "closest blob" silently dropped air/OS changes. `KeyCommandMap.cpp`
            taken from VitruvianOS for libtracker (`0b84da96fc`; KeyInfos waits for W4);
            build image gained libssl-dev. Not checked at runtime: air/OS network-share
            mounting still talks to Haiku's mount server
      - [x] W2-C merged `9aa147d50c`: VitruvianOS has no classic Media Kit (media2 on
            PipeWire/GStreamer/fluidsynth is a different API), so both live side by
            side: air/OS's classic `libmedia` (unchanged API, Nexus ports/areas to
            media_server) for its hardware decoders, MediaConverter, audio device
            choice, A2DP, UVC; VitruvianOS's `libmedia2` imported verbatim, used by
            game, midi, midi2. 1009 clashing symbols separated by version nodes
            (`MEDIA_1`, `MEDIA2_1`; CTest `media_symbol_versions`); `UseMediaKit()`
            puts the classic headers first. game merged (BDirectWindow: air/OS
            device_scale/drawing bits + VitruvianOS shared-event handshake; evdev
            Joystick, termios SerialPort); midi/midi2 VitruvianOS's (+ air/OS
            `MidiSettings`); opengl, hwaccel imported; media_controls, neural (air/OS)
            on CMake. Integrated: `libmedia`, `libneural`, `libhwaccel`,
            `libmedia_controls` link; `libmedia2` waits for `shared` (W2-B); libgame for
            the merged `Joystick.h` (W2-D). Later: a PipeWire node add-on for
            media_server (replaces `hmulti_audio`, W3/W4); midi_server redundant;
            consider putting `headers/os/media` (not media2) on the global path in W4
            and prefixing the ~9 unprefixed media2 includes. libroot2 lacks
            `wait_for_thread_etc` (libneural). Build image gained media2/GL dev packages
      - [x] W2-D merged `333350f20b`: network merged on VitruvianOS's NetworkManager/
            ModemManager backends (air/OS LinkSpeed, CA-bundle fallback,
            `BNetworkRoute` from `/proc/net/*route`, AutoConfigure via NM kept;
            route add/remove and `AddPersistentNetwork(password)` TODO(linux backend));
            Bluetooth: air/OS API kept on BlueZ (`GetBluetoothAddress()` → `bdaddr_t`,
            VitruvianOS's string form renamed `GetBluetoothAddressString()`), AES from
            OpenSSL; TODO(linux backend): friendly name, authentication, controller
            properties, ATT/LE pairing, A2DP AVDTP, LE HID (BlueZ HOG + uhid covers it);
            device: VitruvianOS USB kit (libusb/udev) + air/OS A2D/D2A/DigitalPort/
            AuxDisplay, isochronous stubs; package: both kits (`libvpackage` apt,
            `libpackage` hpkg as target `bpackage`; libsolv add-on skipped, Debian has no
            `repo_haiku`); print utilities on CMake (`pr_server.h` constants kept);
            quicklook, mail ported; debug/debugger on CMake behind `VOS_WITH_DEBUG_KIT`/
            `VOS_WITH_DEBUGGER_KIT` (OFF, ptrace port pending); accounts, location,
            telephony, web and libs backlight, kdbx, libscan, outputaddon, prefs,
            printcups, xclient imported. CTest backlight 2/2. Follow-ups done here:
            build image deps (`f9e259f415`), air/OS rumble/device-ID API on evdev
            (`8baad50179`), duplicate device Joystick/SerialPort dropped (`c3c748229a`),
            `BPrivate::SHA256` restored into libroot (`985d5b8116`)
      - **W2 integrated result** (container, full `ninja -k 0`): no failed target;
            24 shared libraries, all 0 undefined symbols except libneural (1:
            `wait_for_thread_etc`, fixed in `7e4fd44e54` on the Nexus fork: now all
            24 link with 0 undefined symbols). Jamfiles: 712
      - Integrated check after A+B+C (`c87706e750`, container): configure green;
            `libroot`, `libbe`, `libmedia`, `libmedia2`, `libmidi`, `libmidi2`,
            `libtranslation`, `libtextencoding`, `libhwaccel`, `libalm` link with 0
            undefined symbols. Waiting: libgame (merged `Joystick.h`, W2-D) and through
            it libtracker, libscreensaver, libopengl; libneural has 1 undefined symbol,
            `wait_for_thread_etc`: fixed — Nexus fork patch `71e5929` (timed
            `NEXUS_THREAD_WAITFOR`) + libroot2 `7e4fd44e54` (relative → one deadline,
            `B_CAN_INTERRUPT`, timed pidfd fallback for other teams)
- [x] W3: `src/servers/app` on a new Linux display backend (design below),
      registrar, input_server, the other servers
      - [x] W3-B merged `15f4ad3df0`: KMS/GBM/Mesa backend in
            `drawing/interface/linux/kms/` (new, Koan, MIT), plugged in through W3-A's
            `create_kms_hw_interface()` (NULL → drm → fbdev). See the design section below
            for what is done. Unit tests 8780 checks, 0 failed (modes, EDID, layouts, no
            seams at 1.0/1.25/1.5/1.75, cursor hot spot, damage, CPU resample). QEMU, two
            virtio-gpu heads (`kms_harness`, 40/40 each): CPU dumb/GBM/legacy/double-
            buffered, GPU pass on llvmpipe and on virgl. Finding kept from air/OS: at a
            1:1 fractional scale a region overlaps its neighbour by ≤1 column, never a gap.
            Runtime switches `VOS_KMS_GPU/BUFFERS/ATOMIC/SLOTS/PLANE_SCALING/SEAT/DEVICE`.
      - **Wave 3 integrated** (container, `VOS_BUILD_TESTS=ON`): full `ninja -k 0` exit
            0; 33 server/test binaries and 26 shared objects, 0 undefined symbols;
            app_server links libdrm, gbm, EGL, GLESv2, udev, seat; ctest 9 passed, 1
            skipped (`pipewire_graph`, no PipeWire in the container). Not yet run:
            app_server on any display (next: QEMU smoke test)
      - [x] W3-A merged `7e3d6143e8`: app_server merged (251 shared files: 162
            identical, 19 VitruvianOS, 38 air/OS, 32 by hand; bases capped at ~hrev59405).
            air/OS kept: ScreenManager/VirtualScreen/DisplayLayout/MultiLocker (on
            libshared's BRWLocker), render scale, `display_output` API, per-output retrace
            and flush threads, ScaledReadback, colour glyphs, ligatures, fractional/grey-AA
            text, Painter exact-pixel, decorators, DirectWindow device pixels. VitruvianOS
            on top: DRM/fbdev/evdev backends, DisplayChangeTracker, VirtualOutput,
            OutputAddonManager, PowerManager, rotation/reflection/temperature/connector,
            grabs. ScreenRelayout runs inside air/OS's `_MoveWindowsWithDisplays`. No reply
            to AS_WINDOW_MOVE/RESIZE; `"display_frames"` sent to input_server. Interim
            DRM/fbdev got Koan's `rework/scaling` render-scale commits (one output, id 0).
            Backend choice `ScreenManager::_CreateLinuxHWInterface()`: kms → drm → fbdev,
            `VOS_DISPLAY_BACKEND` overrides; KMS plugs in via `create_kms_hw_interface()`
            and `kms/CMakeLists.txt` (`APP_SERVER_KMS_SRCS`). Splash handoff: `quit` to
            `/run/vos-splash.fifo` after the first CRTC set (M7). TODO(air/OS merge):
            in-place growth of client memory (a8b31c4d09). Accelerant/remote interfaces not
            built (sources kept). Not run on a display yet
      - Integrated (`7e3d6143e8` + root CTest fix): full `ninja -k 0` exit 0; 11 server
            binaries and 25 libraries, all 0 undefined symbols; ctest 8/8 passed
            (`VOS_BUILD_TESTS=ON`). Jamfiles: 698
      - [x] W3-D merged `b59b7785d9`: all 20 air/OS servers on CMake, none deleted.
            media_server + media_addon_server (classic Media Kit) with a new PipeWire
            node add-on (`src/add-ons/media/media-add-ons/pipewire`: default and
            per-device sinks/sources as BBufferConsumer/Producer over `pw_stream`; not
            a time source yet; CTest `pipewire_graph`, skips without PipeWire; smoke
            test on the host played 24000 frames through a null sink). bluetooth_server
            = BlueZ `org.bluez.Agent1` pairing agent (HCI/SDP/HID host built, not
            started); net_server keeps saved networks/auto-join/services on
            NetworkManager (configure-interface/resolver/service-order
            B_NOT_SUPPORTED); power_daemon on UPower + logind inhibitor locks +
            power-profiles-daemon; print_server on CUPS (queues as spool folders);
            syslog_daemon reads the journal; debug_server shows crash dialogs from
            systemd-coredump; location_server asks GeoClue first; mdns_server binds
            5353 with SO_REUSEPORT beside Avahi; accessibility_server stays resident;
            index, mail, mcp, osd, quick_look, print_addon, media_controls ported;
            midi_server and package_daemon build, unused. TODO(linux backend): AT-SPI,
            MPRIS, ptrace debugging, RTC wake-ups. Must run: media, media_addon,
            bluetooth, syslog, debug, print servers (systemd/janus_session start still
            to wire). Runtime deps: pipewire, wireplumber; optional coredump, UPower,
            power-profiles-daemon, GeoClue. Not yet checked in the container: the last
            accessibility_server edit and `ldd -r` (host podman broke 20:22-~21:00 after a
            system update's AppArmor reload; fixed by reloading the podman profile).
            `src/servers/Jamfile` retired. Jamfiles: 677
      - Integrated after A+C+D (`16c4e9f0e4`, container, `VOS_BUILD_TESTS=ON`): full
            `ninja -k 0` exit 0; 31 server binaries and 26 shared objects (incl. the
            PipeWire add-on) all 0 undefined symbols; ctest 8 passed, 1 skipped
            (`pipewire_graph`: no PipeWire in the build container; passed on the host)
      - [x] W3-C merged `3a9c5062bf`: registrar merged (VitruvianOS logind/sleep,
            legacy-signature alias, X/Qt roster + air/OS quit-user-apps, sync per
            phase); input_server merged (VitruvianOS seat/udev, orientation, no reply
            to `IS_SCREEN_BOUNDS_UPDATED` + air/OS `_ConstrainToDisplays`, which needs
            app_server's `"display_frames"`); mount_server merged (udev/libmount +
            air/OS NetworkShares, SMB through `mount.cifs`, password via `$PASSWD`; not
            run against a server); notification merged (D-Bus bridge + air/OS views);
            keystore VitruvianOS's; janus/janus_session imported; air/OS launch_daemon
            builds but is not installed (janus answers its port). janus_session starts
            air/OS's media_controls, osd, quick_look, accessibility, location, mdns,
            power and mcp servers at login (no on-demand start). systemd units for
            janus and the core servers in `data/systemd`, installed by a
            `packages.cmake` fallback (`data.cmake` still names 78 missing files).
            All 8 server binaries link with 0 undefined symbols (after libroot2's
            `get_driver_settings_string` signature fix `967edb6e52`); they stop at
            "Can't open Nexus IPC" without the module. Registrar test programs built,
            not run. Runtime deps to add: cifs-utils (Recommends)
- [ ] W4: `src/apps`, `src/preferences`, `src/add-ons`, `src/bin`, `src/libs`,
      **Exception (user, 2026-11-20): Deskbar and the Tracker app/add-ons use no
      VitruvianOS source** — air/OS's code ported to Linux by hand (VitruvianOS read
      only as a reference for mechanisms), committed under our authorship.
      - [x] data port merged (`port/w4-data`): VitruvianOS's session, systemd, PAM,
            helpers, /etc fragments and /system/boot imported; welcome,
            makefile-engine, profile, SetupEnvironment merged; mime_db merged (189
            types, air/OS's 19 extra kept; Summit stays preferred browser) and built by
            CMake; keymaps compiled by a new host `keymap` tool; `data.cmake` active again
            (ported-subset fallback gone; licenses still ship); kits that installed to
            `/system/lib` (mail, package, quicklook, web) now install to `/lib`, and
            postinst copies a real `/system/lib` before relinking it (a first install
            deleted them); first_login unpacks the E-mail provider infos; postinst names
            air/OS's Office/Media/Developer/Utilities folders. **Release ISO builds**:
            `vos-uefi.iso`, 1.3 GB (sha256 `3fdf8117db88…`), `vos` configures with no
            postinst skips, Nexus DKMS module for 6.12.117-rt in the image. Not
            installed yet: classic `libmedia.so` (media_server needs it), Wi-Fi firmware,
            Haiku `data/settings`, Mail dictionaries; janus starts the greeter path, which
            needs FirstBootPrompt / a login app (not ported yet). Not booted yet
      - **Apps (user, 2026-11-21): the 63 remaining apps use air/OS sources only**, like
            Deskbar/Tracker/preferences; `src/apps/CMakeLists.txt` adds every app
            directory with a CMakeLists
      - [x] **All 63 remaining apps on CMake** (air/OS sources only, six parallel ports,
            merged 2026-11-21): applets (10), menu programs (22), demos (10, + Cortex's
            add-ons), system apps (19). Integrated: 96 app/preference binaries, 0
            undefined symbols; ctest 10/10; 60 apps in `/system/apps`, 67 Deskbar menu
            links, none broken; `src/apps` Jamfile-free. Skipped behind guards:
            Debugger/DebugAnalyzer (ptrace back end), WebPositive (HaikuWebKit). Login is
            janus's `vitruvian-login` through a `/system/servers` link; FirstBootPrompt
            is janus's first-boot frontend. Back ends: PowerStatus → UPower, Devices →
            sysfs/libudev, Terminal → Linux ptys, ProcessController power saving →
            power-profiles-daemon, MediaConverter → FFmpeg + VA-API/MPP. Open
            TODO(linux backend): BootManager install (GRUB helper), Devices "disable
            driver" (modprobe blacklist helper), Pulse CPU toggle (root helper),
            package install/update (libsolv add-on + package_daemon), Mail live queries
            (libroot2 B_QUERY_UPDATE), camera input (V4L2 media add-on), Iris/Cedar/NVENC
            encoders, `debug_thread()`; WebPositive bookmarks first-login unpack;
            branding strings "Welcome to Haiku"/"Quit Haiku" in Login/FirstBootPrompt
      - [x] Tracker app + 8 add-ons (`bd442cd7d5`), Deskbar + menu data
            (`f01071d9b2`), all 26 preference panels (P1 `port/w4-prefs-ui`, P2
            `port/w4-prefs-sys`, `17be2fda96`), air/OS sources only; VitruvianOS-only
            panels (accounts, camera, hardware, location, user) left out (user,
            2026-11-21). Integrated: full build exit 0, apps and panels 0 undefined
            symbols, ctest 10/10, 26 panels in `/system/preferences`, 25 Deskbar
            Preferences links, none broken. Linux back ends: Time → timedated,
            VirtualMemory → `/proc/swaps`, WiFi → wireless-extension ioctls, Network →
            primary interface by UDP-socket source address, Joysticks → evdev nodes,
            E-mail → `/etc/resolv.conf`, ScreenSaver → libxcrypt. Open:
            `BNetworkDevice::GetNetworks()/GetNetwork()` still stubs in libnetapi (WiFi
            list empty); VirtualMemory `Apply()` needs a polkit root helper; nl80211
            details (MCS, width); Joysticks links named after `eventN` (not stable);
            nothing run on a display yet
      - [x] Translators merged (`9cc7bcbb11`, `port/translators`): 19 of air/OS's image
            translators (AVIF BMP GIF HVIF ICNS ICO JPEG PCX PNG PPM PSD RAW RTF SGI
            STXT TGA TIFF WEBP Wonderbrush) + `shared` on VitruvianOS's CMakeLists, air/OS
            sources, installed to `/system/add-ons/Translators` (B_SYSTEM_ADDONS_DIRECTORY);
            Debian codecs (libpng, libjpeg-turbo, libtiff, libwebp, libavif, libicns, zlib;
            RAW on LibRaw 0.21 via `USES_LIBRAW`, new `RAW` dep / libraw23t64). Left out:
            JPEG2000Translator (libjasper not in Debian 13; port to OpenJPEG open; its
            Jamfile kept). Compile-only Release build: ninja exit 0, `ldd -r` of the 19
            add-ons against the chroot 0 not found/0 undefined, ctest 10 passed, 2 skipped
            (`translation_decode_png_jpeg_gif` needs nexus.ko: built, not run). Jamfiles: 510
      - [x] Screen savers merged (`3f33dbb851`, `port/savers`): the 13 savers of this tree
            (butterfly debugnow flurry glife gravity icons ifs message nebula shelf
            simpleclock slideshowsaver spider) from air/OS sources on VitruvianOS's CMakeLists
            (`cd1e3b99dbd4`), installed to `/system/add-ons/Screen Savers`, each linking
            libscreensaver. flurry/glife/gravity link `GL-hgl` (BGLView and GL from Mesa hgl),
            no GLU: `gluPerspective`/`gluOrtho2D`/`gluBuild2DMipmaps` done with
            `glFrustum`/`glOrtho`/a box-filtered mipmap chain. Left out: leaves (air/OS
            dropped it, no sources). Compile-only Release build: ninja exit 0, SCREEN_SAVERS
            no longer left out, `ldd -r` 13/13 0 not found/0 undefined in the chroot, ctest
            10 passed, 2 skipped. Open: `screen_blanker` (BIN_DIRECTORY) is not built yet, so
            nothing runs the savers except the ScreenSaver panel's preview; not run on a
            display. Jamfiles: 496
      - [x] Media add-ons merged (`f85e2c7233`, `port/media`): `src/add-ons/media`
            classified (table below). Classic plugins to `/system/add-ons/media/plugins`
            (new `MEDIA_PLUGINS`), node add-ons and the media2 units to
            `/system/add-ons/media` (`MEDIA_ADDONS`), all through `MediaKitAddOn()`
            (bare file name, classic headers first, `--no-undefined`). ffmpeg plugin on
            Debian FFmpeg 7.1 with one change (const AVIO write hook, libavformat 61).
            New deps: `libva-dev`, `libdvdnav-dev` (`LIBVA`, `LIBDVDNAV`; installed into
            the existing chroot by hand). Compile-only Release build: ninja exit 0,
            MEDIA_ADDONS/MEDIA_PLUGINS not left out, `ldd -r` 18/18 0 not found/0
            undefined in the chroot, ctest 12 passed, 2 skipped (new:
            `media_{plugins,node_addons}_entry_points`). Nothing run on a system yet.
            Jamfiles: 474

            | Directory | Class | Result |
            | --- | --- | --- |
            | plugins/ffmpeg | (a) | ported; Debian FFmpeg 7.1 |
            | plugins/amdgpu_va | (a) | ported as `amduvd`; Debian libva + shared FFmpeg (was static libavcodec) |
            | plugins/au_reader, raw_decoder | (a) | ported |
            | plugins/http_streamer | (a) | ported; BHttpRequest is in libbe |
            | plugins/dvd_streamer | (a) | ported on libdvdnav; plugin glue fixed (used a non-existent codec-kit API) |
            | plugins/ape_reader (+MAClib, LibMonkeysAudio) | (a), open | not built: MAClib 3.99 carries no licence header and the current BSD-3 licence of Monkey's Audio does not say it covers old releases; `Assembly.nasm` is 32-bit x86 only (needs a C fallback for amd64/arm64). FFmpeg plugin reads APE meanwhile |
            | plugins/rtsp_streamer | (a), open | not built: live555 (`liblivemedia-dev`) is not in Debian 13; port to libavformat's RTSP demuxer or vendor live555 |
            | media-add-ons/mixer, equalizer, esound_sink, reader, writer, tone_producer_demo, video_mixer, video_producer_demo, videowindow, vst_host | (a) | ported |
            | media-add-ons/demultiplexer | (a), open | not built: disabled in air/OS too; incomplete (functions without return values, iterator-in-int32 cookies) |
            | media-add-ons/pipewire | (a) | already on CMake (W3-D) |
            | equalizer, plugin_adapter (media2) | (a) | VitruvianOS units imported (`787e1bdd01`) |
            | media-add-ons/multi_audio, opensound | (b) | deleted; replaced by `pipewire.media_addon` |
            | plugins/nvdec, rpi_hevc, rpi_mmal, sunxi_cedar; qcom_video decoder (IrisDecoder, IrisPlugin) | (b) | deleted; replaced by the ffmpeg plugin (software) + `amduvd` (VA-API). SoC hardware decode via V4L2 (stateless/m2m) is not wired into the plugins |
            | encoders/nvenc | (b) | deleted; MediaConverter's FFmpeg/VA-API encoders remain |
            | plugins/qcom_video (IrisDevice/Session/Encoder), encoders/sunxi_venc | (c) | kept, compiled into MediaConverter; need a V4L2 stateful encoder (qcom) / a Linux Cedar VE encoder interface (none in mainline) |
            | media-add-ons/usb_webcam, usb_vision, finepix_webcam | (c) | left; need V4L2 (uvcvideo/usbvision) |
            | media-add-ons/dvb | (c) | left; needs the Linux DVB API (`linux/dvb/frontend.h`, `dmx.h`) |
            | media-add-ons/firewire_dv | (c) | left; needs firewire-core `/dev/fw*` (libraw1394/libiec61883) |
            | media-add-ons/bluetooth_audio | (c) | left; needs BlueZ A2DP (PipeWire's bluez5 sinks may already cover it through the PipeWire node) |
            | media-add-ons/radeon | (c) | left; video capture needs V4L2 (no mainline driver for this capture chip) |
      - [x] Input, print and mail add-ons merged (`ad30c6701c`, `port/addons2`): the rest of
            `src/add-ons/input_server`, `src/add-ons/print` (+ `src/libs/print/libprint`)
            and `src/add-ons/mail_daemon` classified (table below); air/OS sources,
            new CMakeLists (no VitruvianOS sources: it has no print or mail add-ons, and
            its input add-ons are the evdev ones already merged). Installed to
            `/system/add-ons/input_server/filters`, `/system/add-ons/Print`,
            `/system/add-ons/Print/transport` and `/system/add-ons/mail_daemon/<kind>`;
            print and mail add-ons are named by file name (no `lib`/`.so`), as their
            loaders look them up. New dep `libgutenprint-dev` (`GUTENPRINT`, runtime
            `libgutenprint9`; Dockerfile + the 4 dev lists; installed into the existing
            chroot by hand to iterate). Source changes for Linux: the parallel/serial
            transports open `/dev/lp*` and `/dev/ttyS*|ttyUSB*|ttyACM*`, the USB
            transport is rewritten on usblp (`/dev/usb/lp*`, name from the IEEE 1284
            device ID); `__linux__` takes the `<sys/socket.h>` branch in the IPP/LPR
            socket code; IMAP/MatchHeader use the `entry_ref`/`node_ref` accessors and
            `__get_vos_revision()`; `strtoul` for libroot's `atoul`; `<cmath>` in the
            Gutenprint driver. Compile-only Release build: ninja exit 0, the new image
            lists not left out, `ldd -r` 27/27 0 not found (print/mail 0 undefined;
            input add-ons' undefined symbols all exported by `input_server`), ctest 19
            passed, 2 skipped (new: `print_{drivers,transports}_entry_points`,
            `print_transports_list_ports`, `mail_daemon_*_entry_points`,
            `input_server_addons_entry_points`). Nothing run on a system yet: the
            add-ons need `print_server`, `print_addon_server` and `mail_daemon`, which
            build but are not in `SYSTEM_SERVERS` or started by janus_session yet.
            Jamfiles: 428

            | Directory | Class | Result |
            | --- | --- | --- |
            | input_server/filters/accessibility_keys, padblocker | (a) | ported; in `INPUT_SERVER_FILTERS` (padblocker reads the Input preference's keyboard lock delay) |
            | input_server/methods/pen, t9 | (a) | ported, built, not in the image: air/OS ships an empty `methods`, and the method menu's Deskbar replicant cannot load from this input_server (`src/servers/input/CMakeLists.txt` TODO) |
            | input_server/devices/virtualkeyboard | (a) | ported (Keymap preference sources, `-iquote`), not in the image: it opens its window at every input_server start; air/OS does not ship it either |
            | input_server/devices/tablet, wacom | (c), open, kept | restored (`ad30c6701c` had deleted them); Jamfile kept. Linux path: kernel tablet drivers + libinput tablet support in the mouse add-on already deliver these devices, so a port would be settings/pressure mapping on top of evdev |
            | input_server/devices/virtio | (c), open, kept | restored; Jamfile kept. Linux path: the kernel's virtio_input exposes evdev nodes the keyboard/mouse add-ons already read; port only if a virtio-specific feature is needed |
            | input_server/devices/bluetooth_le_mouse | (c), open, kept | restored; Jamfile kept. Linux path: BlueZ HID-over-GATT + uhid gives an evdev node for the mouse add-on; a port would add pairing/settings through BlueZ |
            | input_server/devices/serial_mouse | (c), open, kept | restored; Jamfile kept. Linux path: kernel `sermouse` attached with `inputattach` gives an evdev node; a port would wrap `inputattach` setup for a chosen serial port |
            | input_server/devices/easypen | (c), open | left with its Jamfile: no Linux serio driver for this tablet protocol; it builds on libgame's termios `BSerialPort`, but blind-probes every serial port at input_server start (writes to the serial console); needs an opt-in port setting or a serio driver |
            | input_server/filters/shortcut_catcher | - | unchanged: builds, still out of `INPUT_SERVER_FILTERS` (not wired up) |
            | libs/print/libprint | (a) | ported as static `libprint` (target name; `print.a`) |
            | print/drivers/canon_lips (lips3, lips4), pcl5, pcl6, postscript, preview | (a) | ported; in `PRINT_DRIVERS` |
            | print/drivers/gutenprint | (a) | ported on Debian libgutenprint 5.3.4 |
            | print/drivers/lpstyl | (a) | ported, built, not in the image (not in air/OS's either); its Jamfile named a `Lpstyl.rdef` that was never committed |
            | print/transports/hp_jetdirect, ipp, lpr, print_to_file, shared | (a) | ported; shared's socket code compiled into IPP and LPR |
            | print/transports/parallel_port, serial_port | (a) | ported on `/dev/lp*` and `/dev/ttyS*`, `ttyUSB*`, `ttyACM*` (node access needs the `lp`/`dialout` group) |
            | print/transports/usb_port | (a) | ported on usblp (`/dev/usb/lp*`): the USB kit (libusb) does not claim interfaces and usblp owns printer interfaces; port id is the node name (not stable across re-plugging) |
            | mail_daemon/inbound_protocols/imap, pop3; outbound_protocols/smtp | (a) | ported |
            | mail_daemon/inbound_filters/match_header, notifier, spam_filter; outbound_filters/fortune | (a) | ported. Runtime gaps: Fortune runs `/bin/fortune`, which the image does not have (`fortune_vos` is not built yet); SpamFilter launches the `spamdbm` server from `src/bin/mail_utils`, not on CMake yet |
      - [x] Remaining add-on groups merged (`2257750e6b`, `port/addons3`): `src/add-ons/{locale,index_server,
            quick_look,neural,network_settings,disk_systems,bluetooth}` classified (table
            below; nothing deleted but the Jamfiles of ported directories); air/OS
            sources with new CMakeLists, except locale (VitruvianOS's
            CMakeLists and its `entry_ref` accessor change in `Catalog.cpp`). Installed to
            `/system/add-ons/locale/catalogs`, `/system/add-ons/index_server`,
            `/system/add-ons/quick_look`, `/system/add-ons/neural` and
            `/system/add-ons/Network Settings` (new `INDEX_SERVER_ADDONS`,
            `QUICK_LOOK_ADDONS`, `NEURAL_BACKENDS`, `NETWORK_SETTINGS_ADDONS`). New deps
            `TAGLIB` (libtag-dev / libtag2), `CLUCENE` (libclucene-dev /
            libclucene-core1t64), `MUPDF` (libmupdf-dev / libmupdf25.1), `VULKAN`
            (libvulkan-dev, already in the build image / libvulkan1); dev packages in
            `docker/Dockerfile` and the 4 dev lists; installed into the existing chroot by
            hand to iterate. Source changes for Linux: amdxdna finds its node as the
            `/dev/accel/accel<N>` bound to the amdxdna driver (sysfs), maps buffers with
            `mmap()` at `map_offset`, drops the root-only check, waits on a
            `CLOCK_MONOTONIC` deadline; the Vulkan back end dlopen()s the loader without the
            library-path probe; Hostname calls systemd-hostnamed's `SetStaticHostname`
            (GIO); the Network executable exports its symbols (`ENABLE_EXPORTS`).
            Compile-only Release build: ninja exit 0, the new image lists not left out,
            `ldd -r` 9/9 0 not found (8 with 0 undefined; Hostname's 13 undefined symbols
            all exported by `Network`), ctest 23 passed, 2 skipped (new:
            `index_server_addons_entry_points`, `quick_look_addons_entry_points`,
            `neural_backends_entry_points`, `network_settings_addons_entry_points`).
            Not run on a system: index_server, quick_look_server and net_server are built
            but not in `SYSTEM_SERVERS`; no NPU or Vulkan device tested. The other
            `src/add-ons` Jamfiles (easypen, the driver-bound media add-ons, ape_reader,
            rtsp_streamer, demultiplexer, JPEG2000) keep the classification of the earlier
            waves; `kernel/drivers/graphics` and `accelerants` untouched.
            Jamfiles: 414

            | Directory | Class | Result |
            | --- | --- | --- |
            | locale/catalogs/plaintext | (a) | ported (VitruvianOS CMakeLists); was already in `CATALOG_ADDONS` |
            | index_server/audiotags | (a) | ported on TagLib 2.0 (`AudioTagAnalyser`) |
            | index_server/fulltext | (a) | ported on CLucene 2.3.3.4 (`FullTextAnalyser`) |
            | quick_look/image, text | (a) | ported (`ImagePreview`, `TextPreview`; BColumnListView is in libbe) |
            | quick_look/pdf | (a) | ported on MuPDF 1.25 (`PDFPreview`); Debian's `mupdf.pc` is broken (misspelt prefix), so `-lmupdf` directly |
            | neural/vulkan | (a) | ported (`vulkan.neural`); dlopen()s libvulkan1, own Khronos headers, precompiled shaders |
            | neural/amdxdna | (a) | ported to Linux's amdxdna DRM accel driver (x86_64 only). Runtime gap: the driver is in mainline since Linux 6.14; Debian 13's 6.12 kernel does not have it, and Linux's driver needs an IOMMU (the air/OS driver did not) |
            | neural/rk3588_npu | (c), open | left with its Jamfile: drives air/OS's own RK3588 NPU kernel driver (`rk3588_npu.h`, deleted with the kernel). Linux's driver for this NPU is Rocket (DRM accel, Linux 6.18, `drm/rocket_accel.h`, not in Debian 13's headers); `Device.cpp` needs rewriting onto its BO/submit ioctls |
            | network_settings/hostname | (a) | ported on systemd-hostnamed (`SetStaticHostname`, polkit); reading stays `gethostname()` |
            | network_settings/ipv4 | (c), open | `InterfaceAddressView` writes `BNetworkSettings` (`interfaces`), which net_server ignores on Linux (`kMsgInterfaceSettingsUpdated`/`kMsgConfigureInterface` are stubs). The backend exists (`NMBackend::GetDeviceConnectionProfilesAsync`, `GetConnectionIP4ConfigAsync`, `SetStaticIPConfigAsync`), but net_server (or the add-on) needs the read-modify-write chain onto the active NetworkManager profile |
            | network_settings/ipv6 | (c), open | as ipv4, and NMBackend has no IPv6 write (NM `ipv6.method`/`addresses`) |
            | network_settings/dnsclient | (c), open | writes a `resolv.conf` under the system settings; on Linux the resolver is NetworkManager's: `ipv4.dns`/`ipv6.dns` of the active profile (same NMBackend chain as ipv4; `kMsgConfigureResolver` is a stub) |
            | network_settings/ftpd, telnetd | (c), open | enable inetd-style entries that net_server's `Services.cpp` (built on Linux) runs, but the daemons (`src/bin/network/{ftpd,telnetd}`) are still on Jam, net_server is not in the image, and its session-user process cannot bind ports 21/23 |
            | network_settings/sshd | (c), open | creates the `sshd` user through the registrar and runs `/bin/sshd`; on Linux this is openssh-server (not in the image) and its `ssh.socket`/`ssh.service` toggled through systemd's D-Bus API with polkit |
            | network_settings/dialup | (c), open | PPP/PPPoE on the old kernel PPP stack (`libppp`, kernel ppp headers gone); needs NetworkManager PPPoE/modem connections (`NMSettingPppoe`) in NMBackend |
            | network_settings/vpn | (c), open: kept | an unfinished interface page (one fixed list item, no settings; not in air/OS's image). Needs NetworkManager VPN profiles through NMBackend (`GetVPNConnections`, `ConnectVPN`/`DisconnectVPN`, `ImportVPNAsync`, `RemoveVPNAsync`), which have no UI caller yet |
            | disk_systems/gpt, intel | (c), open: kept | no disk-system add-on host here: the storage kit's `PartitionPlanBuilder` + `vos-drivesetup-helper`/`vos-partition-lib.sh` write GPT and MBR tables with sfdisk without them. Porting needs a `BDiskSystemAddOn` host in the storage kit backed by libblkid/libfdisk or by those helpers |
            | disk_systems/fat, btrfs | (c), open: kept | same host needed; their initialize/resize operations map onto `mkfs.fat`/`mkfs.btrfs`/`btrfs filesystem resize` in the `vos-install-helper` tiers |
            | disk_systems/bfs | (c), open: kept | same host needed, and the helpers have no BFS tier: needs a Linux BFS initializer (e.g. a `mkbfs` from the bfs userland shell) |
            | disk_systems/ntfs | (c), open: kept | same host needed, and an NTFS tier in `vos-install-helper` (`mkntfs`, `ntfsresize`, `ntfslabel` from ntfs-3g) |
            | bluetooth/ResetLocalDevice | (c), open: kept | not included by any Jamfile, and nothing loads `LocalDeviceAddOn` (no host in bluetooth_server or the Bluetooth preference); `EXPORT_LOCAL_DEVICE_ADDON` uses `__declspec`. Needs an add-on host, and the reset through the BlueZ mgmt API (`MGMT_OP_SET_POWERED` off/on on the management socket) or HCI_Reset on a raw HCI socket instead of bluetooth_server's simple-request path |
      - [x] Command-line tools on CMake (`port/bin`): `src/bin` is built in the normal pass
            (after kits and libs). CMakeLists written from air/OS's Jamfiles (one
            `BinCommands()` group per Jamfile group); air/OS sources, plus upstream's Linux
            fixes for 15 tools (`7ce2dc379e`, Numerio) and upstream-only `jam`, `seticon`,
            `setapptype`, `xclientsig` (`05d3d59feb`). `BIN_DIRECTORY` builds every entry but
            `vos-signature-migrate` (not ported: no existing installs, M6) and
            `screenshot_cli` (installed by apps.cmake as `/system/bin/screenshot`); the other
            ported commands go to `/bin` through a new `BIN_COMMANDS` list, the hpkg tool as
            `/bin/package`. Mail's Fortune filter now runs `/bin/fortune_vos`. No new
            dependency. Compile-only Release build: full ninja exit 0, `ldd -r` 110/110
            binaries under `src/bin` 0 not found/0 undefined, ctest 23 passed, 2 skipped.
            Nothing run on a system. Jamfiles in `src/bin`: 65 → 47

            | Directory / tool | Class | Result |
            | --- | --- | --- |
            | single tools (Jamfile groups) | (a) | ported: catarea chop driveinfo error finddir fortune(→`fortune_vos`) get_driver_settings hd listarea listimage listport listsem lsindex prio release rmattr rmindex system_time unchop beep catattr clipboard diskimage dpms draggers ffm iroster isvolume listattr listfont listres message mkindex modifiers mvattr quit roster setversion trash version WindowShade alert hey reindex resattr screeninfo setcontrollook setdecor settype spybmessage urlwrapper copyattr diff_zip mimeset mountvolume setmime sysinfo xres open waitfor launch_roster dstcheck translate notify checkitout filepanel installsound setvolume mediakey findpaths setusbconfig bt_dev_info bt_discovery bt_le bt_a2dp; upstream-only seticon setapptype. driveinfo on `BLKGETSIZE64`/`HDIO_GETGEO`/sysfs; diskimage on libroot2's loop devices; listarea/listport/listsem on Nexus |
            | getarch | (c), open | needs `get_architectures()`/`get_secondary_architectures()` in libroot2 (`uname` machine / dpkg architecture) |
            | ps, top, watch, df, mount, unmount, clear, pidof, logger, renice, vmstat, shutdown, badblocks, setarch, fstrim, eject | (c), open | Debian's procps/util-linux/coreutils/ncurses/systemd own these names in the image; the sources read kernel team/VM/device info (`get_next_team_info`, `B_TRIM_DEVICE`, ...). A port needs `/proc`, `FITRIM`, `CDROMEJECT` and a non-colliding name |
            | fdinfo, safemode, rescan, ramdisk, resizefs, checkfs, boot_process_done, autologin | (c), open | old-kernel interfaces: `/proc/<pid>/fd`, kernel command line, udev trigger, `brd`/zram, `resize2fs`-style helpers, fsck, launch_daemon targets → systemd, display-manager autologin |
            | comm, id, logname, printenv, tty | (c), open | not in air/OS's Jamfile either; coreutils provides them |
            | addattr, keystore, locale, pc, query, jam | (a) | ported (xclientsig removed 2026-11-28, M12); `locale` built, not installed (libc-bin owns it) |
            | bfs_tools (+lib) | (a) | ported: bfsinfo chkindex bfswhich recover read a BFS image/device with file I/O |
            | desklink, media_client | (a) | ported on the classic `libmedia`; desklink is a RunnableAddOn so Deskbar loads its volume replicant (2026-12-14, on koan-devkit); media_client built, not installed (a test client) |
            | keymap | (a) | ported (target `keymap_cli`; `keymap` is the host compiler) |
            | listdev | (a) | ported on the Devices app's `dm_wrapper_linux.cpp` (sysfs/libudev); `dm_wrapper.c` kept unbuilt |
            | listusb | (a) | ported on the USB kit (libusb/udev) |
            | mail_utils | (a) | ported: mail mail2mbox mbox2mail spamdbm (SpamFilter's server) |
            | neural, package, package_repo | (a) | ported (neural kit; hpkg kit `bpackage`) |
            | screen_blanker, screenmode | (a) | ported; screen_blanker links libxcrypt; screenmode takes the Screen panel's mode and CVT code |
            | cddb_lookup | (c), open | `B_SCSI_GET_TOC` on the old CD driver; needs `CDROMREADTOCHDR`/`CDROMREADTOCENTRY` |
            | consoled | (c), open | old `/dev/console` + keyboard driver ioctls (`KB_READ`); Linux VTs/kbd do this |
            | acpi_call, i2c, fwcontrol, pcmcia-cs, hid_decode, bt_firmware | (c), open | Linux `acpi_call` module, `i2c-dev` ioctls, firewire cdev, pcmciautils, hidraw/uhid (the HID parser came from the deleted usb_hid driver), libusb for the firmware loaders |
            | mkfs | (c), open | needs the disk-system add-on host (blkid/libfdisk/`mkfs.*`), as the disk_systems rows above |
            | makebootable (6 platforms), writembr | (c), open | GRUB/EFI install through the installer helpers; `mbr.S` boot code |
            | multiuser | (c), open | login/su/passwd/user and group tools collide with Debian's shadow/login; PAM + shadow instead |
            | pkgman | (c), open | needs the libsolv solver add-on (Debian has no `repo_haiku`) |
            | unzip | (c), open | holds the sources of `src/tools/unzip`; Debian's unzip in the image |
            | debug (ltrace, profile, scheduling_recorder, strace, time_stats, kernel_debugger) | (c), open | need the debug kit on ptrace/perf (`VOS_WITH_DEBUG_KIT`, OFF) |
            | network/wakeonlan | (a) | ported (sockets) |
            | network/wifiautojoin | (c), open | NetworkManager autoconnects; `BNetworkDevice::GetNetworks()` is a stub |
            | network/arp, ifconfig, route, netstat, ping | (c), open | net-tools/iputils own the names in the image; libnetapi (NMBackend, `/proc/net`) would back a renamed port |
            | network/traceroute, traceroute6 | (c), open | BSD `sa_len`/`sin6_len`, `netinet/ip_var.h`; Linux raw-socket layout |
            | network/telnet, telnetd, ftpd | (c), open | libtelnet/libutil BSD ports, ptys and utmp on glibc |
            | network/mount_nfs | (c), open | nfs4 add-on of the old kernel; nfs-common `mount.nfs` |
            | network/ppp_up, pppconfig | (c), open | libppp deleted with the kernel PPP stack; NetworkManager PPP/modem profiles |
      `src/data`, `data/`, remaining tests
- [ ] W5: `Jamrules`, `Jamfile`, `build/jam`, Haiku `configure`, Haiku-only
      `build/scripts` deleted; `git ls-files | grep -c Jamfile` = 0; full `ninja`,
      `bake` ISO, QEMU boot to the desktop

### M9-W3 design - Linux display backend for app_server (decision 2026-11-16)
VitruvianOS's display code (`drawing/interface/linux/{drm,fbdev}`) drives one
screen, has no fractional scaling and no GPU acceleration. It is **not** the
base for app_server's display side. air/OS's architecture is: `ScreenManager`,
`VirtualScreen`, `DisplayLayout` (several monitors in one desktop, mirroring,
hot-plug), one `HWInterface` per monitor, per-monitor `RenderScale` (100-250 %,
scaling only at rasterisation, app_server/input_server logical; see
`docs/airos/SCALING.md`), flushes at each output's vertical blank
(`docs/airos/RETRACE.md`). A custom backend wires that to the Linux
counterparts and Mesa:

- [x] **KMS device** (`drawing/interface/linux/kms/`, new): one per `/dev/dri/cardN`;
      DRM master through the session (reuse VitruvianOS's VT/logind/seat handling);
      atomic modesetting; enumerates connectors, CRTCs and planes; udev hot-plug
      events feed `ScreenManager` add/remove the way air/OS's monitor hot-plug does
- [x] **KMS output = HWInterface** per connector (as built: one HWInterface per card, every
      connector a `display_output`, air/OS's accelerant model): modes from the connector, EDID
      through `decode_edid` into air/OS's monitor info; `SetRenderScale`;
      `WaitForRetrace` and tear-free flushes from page-flip events; hardware cursor
      on the cursor plane at the render scale; per-output gamma/brightness where KMS
      offers it. Reuse VitruvianOS's `DrmBuffer`, `BufferAgeTracker`,
      `DrmFlipPolicy` and Koan's `rework/scaling` work on `DrmHWInterface`
      (render scale, cursor plane at render scale, refuse software scale) instead of
      rewriting them
- [x] **Scan-out buffers:** GBM buffer objects (`libgbm`), dumb buffers as fallback;
      fbdev stays only as a last-resort single-screen fallback
- [x] **GPU acceleration through Mesa** (EGL on GBM, GLES2/3) — composition/upload and
      fractional resample done (display-engine scaling first, then GLES, then CPU);
      still open: `BGLView` zero-copy dmabuf import, fill/blit hooks (HWInterface has none):
      - composition/flush: damaged regions of the CPU (`Painter`/AGG) back buffer
        uploaded and drawn to the scan-out BO by GLES, which also does the
        fractional-scale resample; CPU path kept when EGL is unavailable;
      - accelerant-style 2D hooks (fill, blit, scaled blit) on GLES;
      - OpenGL kit: `BGLView` renders with Mesa EGL on the render node
        (`/dev/dri/renderD*`) into dmabuf-backed buffers that app_server imports
        (texture or overlay plane), zero-copy, replacing VitruvianOS's
        `mesa_surfaceless` read-back (kept as fallback); GPU choice through
        VitruvianOS's `GlDeviceSelect`/hwaccel settings;
      - VA-API video decode for air/OS's media add-ons belongs to W4
- [x] Build deps: `libgbm-dev`, `libegl-dev`, `libgles-dev`, `libdrm-dev` (container
      and chroot); Mesa from Debian; all optional at configure time with the CPU
      path as fallback
- [ ] Tests: QEMU two heads done for the backend (40/40 x6); open: app_server on it,
      udev hot-plug event (QEMU sent none; re-probe works), VT switch/resume, a real GPU.
      Originally: QEMU with two heads (`virtio-gpu-gl`/`virtio-vga-gl`, `max_outputs=2`,
      virgl) and a llvmpipe/no-GPU run; scales 1.0/1.25/1.5/1.75 with hit-test and
      seam checks (AGENTS.md); hot-plug add/remove; mirroring; VT switch and resume
- Koan's Wayland server (`VOS_WITH_WLROOTS`) and the DRM display layout it needs
  come after this, on the same KMS device

### M10 - Desktop completeness — pending (user, 2026-11-21; after the running W4 tasks)
The Deskbar menu (`build/profiles/deskbar.cmake`, air/OS's lists) links only programs
this tree builds, so its folders fill as ports land.
- [ ] **Applications, Utilities, Demos, Preferences:** port the remaining programs the
      menu lists (`deskbar.cmake`): Applications (DeskCalc, StyledEdit, Terminal,
      HaikuDepot, Icon-O-Matic, Mail, MediaConverter, MidiPlayer, People,
      SoftwareUpdater, SoundRecorder, System Updater), Utilities (CharacterMap,
      Debugger, Devices, DiskProbe, DiskUsage, Expander, CodyCam, Magnify, PoorMan,
      SerialConnect; DriveSetup done), Demos (Chart, Clock, Cortex, FontDemo, GLTeapot,
      Lookout, Mandelbrot, OverlayImage, Pairs, PatchBay, Playground, Pulse, Sudoku);
      Preferences are running (P1/P2)
- [ ] **Desktop applets:** port the Deskbar status applets `src/apps/{wifistatus,
      bluetoothstatus,networkstatus,powerstatus,processcontroller,workspaces,autoraise,
      launchbox,switcher,screenreader}`, Pulse's `DeskbarPulseView`, `src/bin/desklink`
      (volume: done 2026-12-14, see the log), the KeymapSwitcher (`src/preferences/keymap`), and the media-controls and
      notification replicants (`src/servers/{media_controls,notification}`). Deskbar runs
      without them; `first_login/default_deskbar_items.sh` adds the installed ones
- [ ] **Office, Media, Developer:** air/OS fills these from external packages: its image
      pulls prebuilt `.hpkg` packages from HaikuPorts (`build/jam/repositories/HaikuPorts`),
      and each package supplies its own menu link (`build/jam/packages/Haiku`: "Office,
      Media and Developer applications supply their links in their own packages").
      Plan: add the recipe sources as git submodule(s) (HaikuPorts recipes and/or the
      `airos-works/*` forks, to be chosen), and a **bypass** in the build so those recipes
      produce **Debian `.deb` packages, not `.hpkg`**, built in the container/chroot,
      each installing its menu link under `/system/data/deskbar/menu/{Office,Media,
      Developer}` and published through the vos apt repository. To decide: which
      repository and which packages per folder
- [ ] Also open from the shell ports: `src/preferences/deskbar` link name (`Deskbar_prefs`)
      and `Tracker_prefs` must match the preferences ports; the `menu_entries` type
      attribute on the system file comes from `postinst`

### M10 - air/OS Mesa (hgl + Zink) (user, 2026-11-22)
`BGLView` gets air/OS's hardware route instead of VitruvianOS's `mesa_egl`/
`mesa_surfaceless`: Mesa's Haiku platform (hgl) with air/OS's Zink renderer add-on,
built on Linux and run on Debian's Vulkan drivers (RADV, ANV, NVK; lavapipe on the
CPU). The kernel side stays Linux DRM; nothing here touches DRM or accelerants.

**Source (5).** air/OS's series (`docs/x399-workstation/patches/mesa-hgl/0001..0016`,
already in this tree) is documented as applying to "X547/mesa's Haiku branch at
`71177f7`". That commit is not published: X547/mesa has no such object (GitHub API
422, `git fetch` of the short sha fails), nor does freedesktop Mesa; air/OS's commit
`f28f179972` says one of the two trees "has no remote at all". The series' base is
Mesa **22.0.5** (`docs/x399-workstation/STATUS.md`, 2026-09-18: the add-on is built
"from that same release" as Haiku's mesa package, 22.0.5; patch 0001's
`src/gallium/meson.build` preimage `a678dc0` is exactly 22.0.5's blob), and all 16
patches apply with `git am` onto the `mesa-22.0.5` tag commit `18f91b5895af`, which
X547/mesa does serve. So `3rdparty/mesa` is a shallow submodule of
`https://github.com/X547/mesa.git` pinned at `18f91b5895af` (= upstream
`mesa-22.0.5`); nothing is forked or pushed. The build copies it (no `.git`) into
the build tree and applies air/OS's series, then Koan's
(`docs/x399-workstation/patches/mesa-hgl-koan/0001..0003`) with `patch -p1`.

**Haiku-specific pieces and what they need (1).**

| Mesa piece | Needs from the OS | Here |
| --- | --- | --- |
| `src/hgl` -> libGL (BGLView, BGLRenderer, GLRendererRoster, GL entry points through glapi) | libbe (BView, BWindow, BDirectory, BPath, find_directory), libroot (load_add_on, get_image_symbol, `_kern_get_safemode_option`, get_system_info), `DirectWindowPrivate.h`, `safemode_defs.h` | all present (libroot.so exports them; headers in `headers/private`) |
| `include/HaikuGL` GLView.h / GLRenderer.h / OpenGLKit.h | - | Mesa's own copies are the only ones: the `GL-hgl` interface target puts the patched copy (`<build>/src/add-ons/opengl/mesa/src/include/HaikuGL`) on the include path of every target linking it. VitruvianOS's `headers/os/opengl` and `headers/private/opengl` (a different `BGLRenderer` ABI) are removed |
| `frontends/hgl` (st_api glue, bitmap_wrapper) | BBitmap, translation kit | libbe, libtranslation |
| `winsys/sw/hgl` | BBitmap; with air/OS's 0006+ the direct-window scan-out target | libbe |
| `targets/haiku-zink` (air/OS 0001-0016) -> add-on `Zink` | BGLView private `fClipInfo` (member-pointer trick), BDirectWindow incl. air/OS's `MarkDrawingBitsStale`, `direct_buffer_info::device_scale`, `DIRECT_BUFFER_INFO_AREA_SIZE`, BScreen (`ColorSpace`, `WaitForRetrace`), ColorConversion.h, libgame | all present (air/OS headers; `ldd -r` of the probe's `libzinkpipe.so`: no undefined symbol); `WaitForRetrace` is served by the KMS backend's retrace semaphore (`KmsHWInterface::RetraceSemaphore`) |
| `drivers/zink` + air/OS 0004/0005 (GPU copy into the window system's memory via `VK_EXT_external_memory_host`) | a Vulkan driver | Debian `libvulkan1` + `mesa-vulkan-drivers` |
| `drivers/zink` + air/OS 0006-0015 scan-out (`VkImportScanoutMemoryHAIKU`, `hgl_scanout_target`) | NVK on Haiku's nvrm publishing the accelerant frame buffer | missing on Linux, compiled out (`__HAIKU__`) |

**meson gate and the Linux-host patch (2).** The platform is chosen with
`-Dplatforms=haiku` (`with_platform_haiku`), not by `host_machine.system()`, so it
configures on Linux; what breaks is the SDK lookup (`find_library('be'/'game'/
'translation'/'network')`, hard-coded `/boot/system/develop/headers/private`) and
name clashes with Koan's headers. Koan's series, applied after air/OS's:
- `0001 meson: build the Haiku platform on a non-Haiku host` - options
  `haiku-sdk-args`/`haiku-sdk-link-args` (our include dirs, `-D__VOS__=1`,
  `-include LinuxBuildCompatibility.h`; `-lbe -lgame -ltranslation -lroot`), no
  libnetwork, and `haiku-lib-suffix` (`-hgl`) for libGL/libglapi; Haiku keeps the
  old lookups;
- `0002 util, hgl: build against the BeAPI headers of Koan` - `u_debug.h` takes
  Haiku's `debug_printf` branch under `__VOS__`, Mesa's `thread_id` becomes
  `util_thread_id` (4 uses), Koan's `node_ref::node()` accessor;
- `0003 zink: no frame buffer to present into outside Haiku` - a
  `zink_represent_into_scanout()` that returns false when `__HAIKU__` is unset.
Total 13 files, about 90 lines: a modest series, so the checkpoint did not stop here.
Probe (scratch, before wiring): `meson setup -Dplatforms=haiku
-Dgallium-drivers=zink,swrast ...` + `ninja` in the `airos-haiku-master_build`
image against this tree's headers and `generated.release` libraries: PASS
(923 ninja steps); `libGL-hgl.so.1`, `libglapi-hgl.so.0`, `libzinkpipe.so` and
`libswpipe.so` link, and `ldd -r` of `libGL-hgl` and `libzinkpipe` reports nothing
undefined. Mesa 22.0.5 builds with Debian 13's
gcc 14, Python 3.13, meson 1.7.

**Library names (3).** Decision: **Mesa's hgl libGL provides `BGLView` and the
renderer roster**, exactly the ABI air/OS's add-on was written for, as on Haiku and
air/OS. It installs as `/lib/libGL-hgl.so.1` (+ `/lib/libglapi-hgl.so.0`), so it
never shares a soname with Debian's glvnd `libGL.so.1` (X11/Wayland clients, the
app_server's EGL/GLES compositor) and they never meet in one process unless a
BeAPI program also loads glvnd. BeAPI programs link `GL-hgl` (CMake interface
target), which gives them `BGLView` *and* the GL entry points, so `glClear` in
GLTeapot or Terminal-OpenGL dispatches into Mesa 22's glapi, not glvnd's (which
would have no context). The renderer add-on installs as
`/system/add-ons/opengl/Zink` (air/OS's name; `GLRendererRoster` looks in
`<add-ons>/opengl` from `find_directory`). It is the only one installed:
the roster instantiates the first add-on it lists, directory order is undefined on
Linux, and the Zink add-on already falls back to softpipe inside itself
(`HGL_NO_ZINK`, or no Vulkan device). This is the only GL stack: VitruvianOS's
OpenGL kit (`src/kits/opengl`: `libopengl`, its `BGLView` and renderer loader,
`GlDeviceSelect`), its headers, the GL renderer chooser of the hwaccel kit
(`GLRendererSelect`, `GLRendererPriority`; the kit keeps `Overclock`) and the
`fake_renderer` test are removed (user, 2026-11-23); its loader would have called
the Zink add-on with the other `BGLRenderer` ABI. GLTeapot, Terminal-OpenGL and
the GL savers link `GL-hgl` only and compile against Mesa's `HaikuGL` headers;
Mesa itself is configured without any `-I` to VitruvianOS GL headers
(`mesa-hgl.sh` configures again when the SDK arguments change).
`mesa_egl`/`mesa_surfaceless` are not ported. Packaging: component `mesa-hgl` ->
`vos-mesa-hgl` .deb (Depends: `vos (= version)`, `libvulkan1`,
`mesa-vulkan-drivers`, `libdrm2`, `libexpat1`, `zlib1g`, `libzstd1`, libc/libstdc++);
bake installs every .deb of the build, so the image gets it. Risk kept: a BeAPI
program that also loads glvnd's libGL gets two GL dispatchers; Mesa 22's glapi
symbols are `-Bsymbolic` inside libGL-hgl/libglapi-hgl, but this is untested.

**Present paths (4).** Kept on Linux: frame into a BBitmap and `DrawBitmap`
(winsys), and air/OS 0004/0005's GPU copy into the window system's memory through
`VK_EXT_external_memory_host` where the Vulkan driver offers it (RADV/ANV/NVK do;
whether app_server's shared bitmap memory imports on Linux is untested), else the
CPU copy. Haiku-only, compiled out with a false-returning stub: air/OS 0006-0015's
"present a direct window into the screen itself" (`VkImportScanoutMemoryHAIKU`,
NVK on nvrm importing the accelerant frame buffer; `hgl_scanout_target`; 0008 frame
buffer replacement; 0010/0012 display waits and moving windows; 0015 scaled
scan-out). Those would need a Linux counterpart (dmabuf of the KMS scan-out BO or an
overlay plane from app_server), which is follow-up work. vsync through
`BScreen::WaitForRetrace` is kept and reaches the KMS backend's retrace semaphore.

- [x] Design (this section)
- [x] Submodule, series, build step, `vos-mesa-hgl` .deb (merged `0f159065ab`). Builds:
      `VOS_TMPFS_BUILD=0 VOS_BUILD_DIR=generated.release VOS_BUILD_TYPE=Release
      VOS_IMAGE_TYPES=none ./podman-compose up --build` in the `port/opengl` worktree
      exits 0 (6491 ninja steps, "Mesa hgl: ON (Mesa 22.0.5, 19 patches)", no
      `OPENGL_RENDERERS` drop line); `LC_ALL=C.UTF-8 cpack -G DEB` writes
      `VOS-0.6.3-Linux-mesa-hgl.deb` (`vos-mesa-hgl`: `/lib/libGL-hgl.so.1`,
      `/lib/libglapi-hgl.so.0`, `/system/add-ons/opengl/Zink`); every NEEDED of those,
      GLTeapot and Terminal-OpenGL is in the chroot or a vos/vos-mesa-hgl library, and
      `ldd -r` reports none unresolved; ctest 1 passed, 1 skipped (pipewire_graph),
      1 not run (vos_splash_test, not built in Release). After a checkout:
      `git submodule update --init 3rdparty/mesa`, else the build leaves Mesa hgl out
- [x] VitruvianOS's GL kit and renderer chooser removed, Mesa hgl the only GL
      stack (`port/gl-cleanup`, see the Log)
- [ ] Runtime: GLTeapot on RADV/ANV/NVK hardware, and on QEMU (virtio-gpu has no
      Vulkan, so lavapipe or softpipe)

### M11 - GPU profiles: Vulkan only, through Zink (user, 2026-11-23)

Decision: GL applications (BGLView) run **only through Vulkan, with Zink** — air/OS's
route (Mesa hgl `libGL-hgl` + the `Zink` renderer add-on). No hardware Gallium
drivers are added to the hgl frontend; a GPU without a Vulkan driver gets the
software profile. VitruvianOS's GL kit and renderer chooser are gone (`32fc3a8480`).
app_server keeps air/OS's ScreenManager/RenderScale/retrace design on the KMS backend;
VitruvianOS's `drm`/`fbdev` backends stay as fallbacks (user, 2026-11-22).

| Profile | Displays (app_server) | GL apps (Zink on) | Who gets it |
|---|---|---|---|
| **mesa** | KMS backend, GLES compositing through Mesa's GBM/EGL | Mesa Vulkan: RADV, ANV/hasvk, NVK, turnip, v3dv, Venus (VMs) | any GPU with a Mesa Vulkan driver |
| **nvidia** | KMS backend on `nvidia-drm` (modeset=1), NVIDIA's GBM backend and EGL | NVIDIA's proprietary Vulkan ICD (GL bridged to Vulkan by Zink; Vulkan apps direct) | NVIDIA GPUs with the proprietary driver installed |
| **software** | KMS dumb buffers with CPU compositing; fbdev as the last resort | lavapipe (Debian's llvmpipe-based Vulkan); softpipe if no Vulkan instance can be made | no usable Vulkan device, or the GPU path failed |

- [ ] **P0 — GL frames land in the wrong place.** GLTeapot renders (Zink on Venus,
      Radeon 890M host) but the direct-mode copy puts the frame above the view
      (`BGLView::_CallDirectConnected`, view frame + `window_bounds`); the view stays
      black. Fix before anything else so every profile can be seen working.
- [ ] **P1 — Selector.** One place decides the profile: app_server at start (PCI
      vendor, loaded kernel driver, Vulkan device probe) and the GL renderer roster in
      `libGL-hgl` (Zink's Vulkan device choice). Overrides: `VOS_DISPLAY_BACKEND`
      (exists), `VOS_GPU_PROFILE=mesa|nvidia|software`, and Zink's
      `MESA_VK_DEVICE_SELECT`. Runtime fallback: EGL init failure → CPU compositing;
      no Vulkan device → lavapipe → softpipe, logged once.
- [ ] **P2 — mesa profile on real hardware** (AMD laptop first): GLES compositing,
      Zink on RADV, GL screen savers, vertical sync through the retrace semaphore.
- [ ] **P3 — nvidia profile:** optional package (`vos-gpu-nvidia`, non-free, not in the
      default ISO) depending on Debian's `nvidia-driver`, `nvidia-vulkan-icd`,
      `nvidia-kernel-dkms`; sets `nvidia-drm.modeset=1 fbdev=1`; checks NVIDIA's GBM
      backend is present. Needs an NVIDIA test machine.
- [ ] **P4 — software profile:** CPU compositing path forced and tested in QEMU without
      `--gpu`; Zink on lavapipe as the default there; softpipe kept as the floor.
- [ ] **P6 — Vulkan as a Be API** (user, 2026-11-23): programs use Vulkan directly,
      in their own windows, with **no foreign display server**.
      - [x] **Surface API: RenkuOS's `VK_RENKU_surface`** (user, 2026-11-29; tag and
        extension 735 registered with Khronos), so RenkuOS programs build here
        unchanged — `headers/os/vulkan/vulkan_renku.h`. Built on standard Vulkan so
        the **unmodified Debian loader and Mesa** work: the extension name is
        `VK_EXT_headless_surface`'s, and `vkCreateSurfaceRENKU()` makes a headless
        surface with `VkSurfaceCreateInfoRENKU` (the BView) chained to it. A private
        instance extension was dropped: loader 1.4.309 rejects any name not compiled
        into it (`LOADER_INSTANCE_EXTENSIONS`) before looking at layers.
      - [x] **Implicit layer `VK_LAYER_VOS_view_surface`**
        (`src/add-ons/vulkan/view_surface`, `/lib/libVkLayer_vos_view_surface.so`,
        manifest in `/usr/share/vulkan/implicit_layer.d`): the swapchain is the
        driver's own; the layer reports the view's size, adds `TRANSFER_SRC`, and on
        present waits on the program's semaphores, copies the image to a
        host-visible buffer, shows it, then forwards the present behind its own
        semaphore. libbe only through `libvos_view_present.so`, opened on the first
        view surface. Presentation after RenkuOS's design: two bitmaps as the view
        bitmap (`SetViewBitmap` + `Sync`), 100 ms lock timeouts dropping frames,
        unknown size as `UINT32_MAX`, FIFO paced to the screen's refresh, last frame
        kept across swapchains. Disable with `VOS_DISABLE_VIEW_SURFACE_LAYER=1`.
      - [x] **VkTeapot** (`src/apps/vkteapot`, Deskbar Demos): GLTeapot's model
        (shared as `src/apps/glteapot/teapot_data.rdef`) and its look — red material,
        white and blue eye-fixed lights, black background, UNORM (GL writes no sRGB).
        `VKTEAPOT_PRESENT_MODE=immediate|mailbox|fifo`.
      - [x] **Profiled** (2026-11-29, `VOS_VIEW_SURFACE_STATS=1` per-stage timing in
        the layer, gdb stack sampling): presents were serialised behind a 3.5 ms CPU
        read of the mapped staging buffer (Venus maps it from the host GPU) and the
        show, all on the program's thread. Now a worker thread per swapchain with two
        staging slots waits for the copy, copies into the bitmap and shows it, so
        rendering overlaps it; the layer offers FIFO/MAILBOX/IMMEDIATE itself (Venus's
        headless surface has FIFO only). Venus, AMD 890M, 640x480: IMMEDIATE 74 → 292
        presents/s; FIFO 74 at the screen's 75 Hz. SSE4.1 streaming loads were tried
        and made the read slower (12 ms): the mapping is not write-combined.
      - [x] QEMU, lavapipe and Venus: draws, zoom recreates the swapchain, close exits
        cleanly; yserver (also Vulkan) unaffected by the layer.
      - [ ] GPU drivers (RADV, ANV, NVK; NVIDIA's ICD) on hardware.
      - [ ] The copy: import the bitmap with `VK_EXT_external_memory_host` (as Zink
        does), direct mode once P0 is fixed, vsync from the retrace semaphore.
      - [ ] A `BVulkanView` convenience class, if wanted.
      - Foreign Vulkan programs (DXVK/Wine, Chromium, SDL, `vkcube`) use
        `VK_KHR_xcb_surface` on yserver (M12) with vanilla Mesa; not tested yet.
- [ ] **P5 — Mesa base:** Mesa 22.0.5 is pinned because air/OS's patch series targets
      it. Newer GPUs and NVIDIA's driver work better with a current Zink; rebasing the
      air/OS + Koan series onto a current Mesa is its own task.
- [ ] Leftovers of the old GL kit: `data/system/data/opengl/zink_quirks` (nothing
      reads it), `-I/system/develop/headers/os/opengl` in `data/develop/vos.specs`.
- Open decisions: what happens to the Haiku-kernel accelerants and GPU drivers
  (`src/add-ons/accelerants`, `kernel/drivers/graphics`, built only with
  `VOS_WITH_HAIKU_GPU_DRIVERS`), which no Linux profile uses.

### M12 - X11 through yserver, rootless, as an app_server add-on (user, 2026-11-28)

Decision: X11 programs are served by [yserver](https://github.com/joske/yserver)
(MIT, Rust) running **rootless**: every X top-level window is its own native
BWindow, the way yserver already does it on its other desktop hosts. None of
VitruvianOS's X11 code stays: the X client attach library (`src/libs/xclient`,
`libvos_x_client`) and `xclientsig` are removed (this commit), so X programs get
no roster registration and `vos-desktop-sync` launchers no computed signature
until M13.

- [x] **P0 — Toolchain:** Rust 1.99.1 pinned in `docker/Dockerfile` (rustup-init
      checked against its published digest; `RUSTUP_TOOLCHAIN` overrides yserver's
      `rust-toolchain.toml`, which names `stable`), clippy, `glslc`, `libxshmfence-dev`,
      `libfontconfig-dev`. Crates vendored in the fork (`vendor/`, Linux x86_64/aarch64
      only, `cargo vendor-filterer`, 119 MB) with an offline cargo config. Option
      `VOS_WITH_YSERVER` (default `OFF`, `src/servers/x_host/CMakeLists.txt`); pass it
      with `VOS_CMAKE_EXTRA_OPTS="-DVOS_WITH_YSERVER=ON"`. Native builds only.
- [x] **P1 — Source:** fork `carlos20260001/yserver` as the `3rdparty/yserver`
      submodule, branch `koan` (upstream master + vendored crates); the host work on
      `feat/native-host`.
- [x] **P2 — Socket host** (Rust, the fork's
      `crates/yserver/src/rootless/socket_host.rs`, spec
      `docs/superpowers/specs/2026-11-28-socket-host-design.md`): yserver `--host-fd N`
      runs card-less and rootless with no DRM card, console or libinput; a
      `DisplayHost` over one `SOCK_SEQPACKET` socket; CPU frames through a sealed memfd
      of two slots per top-level; input as evdev codes. Protocol:
      `src/servers/x_host/HostProtocol.h` (version 1). 7 unit tests over a real socket
      pair; clippy `--all-targets -D warnings` clean.
- [x] **P3 — Native shell** (`src/servers/x_host`, `/system/servers/x_host`):
      BApplication, one BWindow + BView per X top-level, frames copied into a
      BBitmap, pointer/buttons/wheel/keys (key codes through the keyboard add-on's
      evdev table, modifiers from the active keymap's physical keys), move/resize
      with serials (stale answers dropped), activate, minimise, zoom, close through
      the client, cursors, override-redirect popups as borderless windows, and
      windows X maps at the origin cascaded below the title tabs. Since 2026-11-29:
      the clipboard both ways (CLIPBOARD as UTF-8 text through yserver's clipboard
      bridge, `HOST_CLIPBOARD`/`SERVER_CLIPBOARD` with a sealed memfd, fork
      `feat/native-host-p3`), client-requested move/resize (`_NET_WM_MOVERESIZE`:
      the window follows the pointer until the buttons go up) and client raises
      applied natively (the window below goes behind the raised one). Missing:
      PRIMARY and non-text clipboard data, shapes (`Reshaped` is not on the wire;
      the native window system has no window shapes), X lowering to the bottom,
      native stacking reported to X, scale factors other than 1.
- [x] **P4 — Start and detection:** `janus_session` starts `x_host` with the login
      (fan-out list; non-essential, skipped when not installed). `x_host` uses an X
      server already serving `DISPLAY` or a live `/tmp/.X11-unix/X*`, else starts
      yserver (`-displayfd`), and publishes the display in
      `$XDG_RUNTIME_DIR/vos-x-display`, read by
      `/system/data/profile.d/vos-x-display.sh` for shells. Programs launched later
      (Deskbar, Tracker, `open`) get it from `BRoster`, which adds `DISPLAY` from that
      file to a launch environment without one (2026-11-29). x_host removes the file
      when it quits normally; killed by a signal it leaves it behind.
- [ ] **P5 — GPU:** yserver renders through Vulkan only. `x_host` sets
      `YSERVER_ALLOW_SOFTWARE_VULKAN=1` when there is no render node; mesa/nvidia
      profiles use their ICD. Native Vulkan surfaces on BViews come with M11 P6
      (user, 2026-11-28: later). QEMU with Venus (`virtio-vga-gl`, host AMD 890M),
      2026-11-29: yserver opens `/dev/dri/renderD128` for DRI3 and advertises DRI3,
      Present and GLX; `vkcube` (xcb WSI, Venus) renders and animates, 200 frames
      within 10 s, its swapchain images passed as descriptors (`SCM_RIGHTS` on the
      X socket, strace). GL: Mesa's default `virgl` driver fails,
      `xcb_dri3_pixmap_from_buffer[s] failed` / X error 11 (BadAlloc) on every
      buffer and a black window, so the import of virgl buffers into yserver's
      Vulkan device is refused; with `MESA_LOADER_DRIVER_OVERRIDE=zink` (zink on
      Venus) `glxgears` draws at 47-59 FPS. Open: virgl buffers, or zink as the
      session's GL driver under Venus.
- [ ] **P6 — Tests:** QEMU (headless, virtio-vga without a render node, yserver on
      lavapipe), 2026-11-28, Release ISO with `-DVOS_WITH_YSERVER=ON`: x_host starts
      with the login and serves `:0`; xclock, xeyes and xterm map as native windows
      at the placed positions (X agrees, `xwininfo`); typing incl. Shift, Ctrl+C;
      pointer tracking (xeyes); native drag-move and zoom reach X; X-side move/resize
      (`xdotool`) moves the native window; close button closes the client; xterm's
      Ctrl-click menu shows as a popup at the right place. 2026-11-29 (Release ISO
      `generated.x11`, Venus): `open /usr/bin/xclock` from an environment without
      `DISPLAY` maps xclock with `DISPLAY=:0` in its environment; `gtk3-demo` (GTK 3)
      maps and draws, a header-bar drag moves the window (X agrees, `xwininfo`);
      `qt6ct` (Qt 6, xcb after the native platform plugin is not found) maps, its
      combo box popup opens at the right place; clipboard: `xclip` text read by
      `clipboard -p`, `clipboard -c` text read by `xclip -o`, UTF-8 intact both ways,
      and the X owner keeps CLIPBOARD after x_host stores its text (TARGETS still
      the client's); `_NET_WM_MOVERESIZE` sent with the left button held: move
      (-100,+100), bottom-right and top-left resizes follow the pointer (X geometry
      matches, xterm's size increments applied), no stray selection in the client;
      `xdotool windowraise` puts the raised window natively over the other one;
      native border drags move X windows. Not yet: native corner-drag resize
      (one attempt changed the height the wrong way, others did not hit the
      corner: to look at with a real pointer), scaling at 1.25/1.5/1.75, real
      hardware.
- Not wanted: Xorg or Xwayland. (A Wayland server in app_server was also on this
  list; reversed 2026-11-30 for smithay-koan, M14.)

### M13 - Native freedesktop `.desktop` support (user, 2026-11-28)

Replaces the shell workaround `data/libexec/vos-desktop-sync` (removed with its
unit, dpkg trigger and install lines; postinst deletes the launchers it made
and the attributes it wrote on `/usr/bin` programs). Each application entry is
an application of its own: signature `application/x-vnd.xdg-<desktop file ID>`,
app hint = the `.desktop` file. SVG icons are native next to HVIF (user,
2026-11-29: "native svg support with the hvif path alongside without
converting to hvif"; storage chosen: inline + file reference).

- [x] **P1 — SVG icons** (`src/libs/icon/svg`, in libbe): icon data
      (`BEOS:ICON`, `META:ICON`, type `VICN`) is HVIF, an SVG document (plain
      or gzip, `.svgz`), or a `file://` reference to an `.svg`/`.svgz` file;
      `BIconUtils::GetVectorIcon()` tells them apart by content and renders SVG
      directly at the bitmap's size (nanosvg parser, moved here from
      Icon-O-Matic; AGG rasteriser with HVIF's gamma and premultiplied
      output). References exist because ext4 is formatted `^ea_inode`: all of a
      file's attributes share ~4 KB. Fills (non-zero/even-odd), strokes with
      joins, caps, dashes, linear/radial gradients with pad/reflect/repeat,
      opacity; what nanosvg drops (text, filters, masks, clip paths) is not
      drawn. Test `svg_icon_test` (skips without nexus.ko).
- [x] **P2 — `BPrivate::DesktopEntry`** (`src/kits/storage`, header
      `headers/private/storage/DesktopEntry.h`): Desktop Entry Spec 1.5
      groups, escapes, localized keys (LC_ALL/LC_MESSAGES/LANG), lists, Exec
      quoting and field codes (%f %F %u %U %i %c %k %%, one command line per
      file for %f/%u), actions, visibility (Hidden, NoDisplay,
      OnlyShowIn/NotShowIn against `XDG_CURRENT_DESKTOP`, which the session
      sets to `vos` — the script matched `Vitruvian`), TryExec, desktop file
      IDs and XDG precedence over `$XDG_DATA_HOME` + `$XDG_DATA_DIRS` + flatpak
      exports, icon theme lookup (hicolor first, scalable/SVG over the
      largest PNG, both theme layouts, pixmaps). Test `desktop_entry_test`.
- [x] **P3 — Registrar** (`DesktopEntryManager`, a handler in the MIME
      manager's looper): scans the applications directories on a thread,
      installs one type per application entry (name, comment, supported
      types = MimeType, app hint, icon: SVG as a `file://` reference, PNG as
      32/16 CMAP8 bitmaps through the Translation Kit), skips unchanged types
      by a stamp attribute, deletes the types of removed entries, and node
      monitors the directories (parents of missing ones only for that child).
- [x] **P4 — Roster**: a `.desktop` file is the application itself
      (`_TranslateRef`, `_ResolveApp`); `_LaunchApp` runs the Exec line with
      the refs/document/arguments in its field codes, `Path=` through
      `/bin/sh -c 'cd …&& exec'` (same team), `Terminal=true` through
      Terminal's own signature (`-t Name [-w Path]`), flags `B_ARGV_ONLY` +
      `B_MULTIPLE_LAUNCH` (`B_SINGLE_LAUNCH` with SingleMainWindow); the app
      hint is never removed on a failed exec.
- [x] **P5 — Tracker/Deskbar**: type `application/x-desktop` (extension and
      sniffer rule) in the MIME database; Model names a `.desktop` file by
      its localized Name= (and so does not rename it), IconCache draws the
      entry signature's icon; virtual directories take `mount <subdir>
      <path>...`, and Deskbar's generated menu definition mounts the
      applications directories on Applications; their listings show only
      entries `ShouldShow()` allows.
- [x] **P6 — Tests in QEMU** (2026-11-30, Release ISO with
      `VOS_SSHDEBUG=1`, live session; libbe, libtracker and registrar of the
      final sources copied in over SSH): `svg_icon_test`,
      `desktop_entry_test` and `virtual_directory_mount_test` pass in the
      guest (CTest skips them without nexus.ko; B_CMAP8 output needs
      app_server's palette and is skipped from a shell). The session's
      registrar installs `x-vnd.xdg-*` types for the entries of
      `/usr/share/applications` and `$XDG_DATA_HOME/applications`
      (`~/config/data/applications` in a session) — name, comment, app hint,
      supported types, the SVG icon as a 75-byte `file://` reference — skips
      `vim.desktop` (TryExec not installed), and picks up
      `~/config/data/applications` created after login (parent watch).
      Launching by signature, opening the `.desktop` file and opening a
      document of an entry's MimeType through Tracker run the Exec line with
      the file in `%F`; `Terminal=true` runs in Terminal titled with Name=,
      in `Path=`. Tracker names `.desktop` files by Name= and draws the
      entry's SVG icon (root-owned entries without a type attribute too).
      Deskbar's Applications listing checked through its code path
      (VirtualDirectoryEntryList) by the test, not on screen: QEMU's monitor
      pointer does not reach the guest.
      Fixed on the way: nanosvg read objectBoundingBox gradient coordinates
      as pixels; virtual subdirectories never resolved on Linux (node_refs
      made of `lstat()` devices instead of libroot's), so Deskbar's menu
      subfolders were not merged across the menu directories; SSH-debug
      images could not be baked (the MCP server is not ported: SSH only now).
      Open then: Tracker windows of virtual directories listed nothing
      (fixed in P7a); X windows still belong to x_host (P7b).
- [x] **P7a — Tracker and menus** (2026-11-30): Tracker windows of virtual
      directories list their entries again (AddPosesTask made every Model
      with the definition file as parent; now each entry's real parent);
      dropping files on a `.desktop` pose launches it with them when its Exec
      takes files and MimeType= matches (`text/*` as the supertype; no
      MimeType= takes any file); the entry's `[Desktop Action]`s follow Open
      in Tracker's File and context menus (BRoster runs the action's Exec
      line, `DesktopEntry::kLaunchActionMessage`). QEMU: Deskbar's menu
      folder window lists its 8 folders, its Applications 16 items with the
      desktop entries (SVG icon, NoDisplay left out); the Deskbar
      Applications menu shows and launches them; "Second Action" in the
      context menu runs the action; dragging a `text/x-koan-test` file onto
      the entry launches it with the file. `desktop_entry_model_test` passes
      in the guest. (QEMU input: the relative PS/2 mouse works, scaled 4/3;
      the absolute tablets do not reach the pointer.)
- [x] **P7b — X windows to their programs** (2026-11-30): x_host registers
      each X client process with the roster (`XClients`): by the desktop
      entry that matches it (StartupWMClass, then the WM_CLASS against the
      desktop file ID, then the program) or `application/x-vnd.x11-<class>`;
      a roster launch's pre-registration is completed instead. A looper of
      x_host's is the client's port (not `B_ARGV_ONLY`, which BMessengers
      refuse), so Quit/"Close all" in Deskbar closes its windows. Its windows
      are presented as its team (`_set_window_team_()`, app_server's
      `AS_SET_WINDOW_TEAM`), and app_server reports the presented team as
      the active application. yserver (fork `feat/native-host` `1b3932c3`)
      takes the pid from the client's peer credentials when there is no
      `_NET_WM_PID` (Xt). Deskbar names `.desktop` refs by Name= and lists
      an entry's `[Desktop Action]`s in the running application's menu.
      QEMU: xterm (launched from its entry and from a shell) shows as
      "XTerm", xclock and xeyes as themselves, a test entry matched by
      StartupWMClass as "Koan Eyes" with its SVG icon; Deskbar's window list,
      activation (keys reach the X window), "Close all" (the client exits,
      the entry goes) and the "Open a Clock" action work. Also fixed: the
      registrar missed entries created between a directory's first scan and
      its watch. Open: Deskbar caches a team's icon when it starts, so an
      entry installed after the program started shows a generic icon until
      then; xterm's `mini.xterm` icon is XPM (not read).

### M14 - smithay-koan: Wayland server on Smithay, inside app_server (user, 2026-11-30)

Koan's wlroots-koan architecture with Smithay as the protocol library and the
Koan layer in Rust, written to yserver's coding rules. Design:
`src/add-ons/smithay-koan/ARCHITECTURE.md`. Smithay pinned at `840be4e6`
(2026-11-29).
- [x] Architecture written; D1 decided: the native side is app_server's
      Wayland bridge, as in wlroots-koan (user, 2026-11-30)
- [x] Crate workspace, Smithay in `third_party/smithay`, C headers (`koan_*.h`),
      queue and frame pool with a C layout test (2026-12-01): 7 tests pass on the
      host and in the build container, clippy `-D warnings` and nightly fmt clean.
      crates.io dependencies pinned by `Cargo.lock`, not vendored (70 MB; open)
- [x] Server, adapter, compose, output; wayland-client tests (`7b35674430`,
      2026-12-01): 9 client tests; GNOME Calculator (GTK 4) through the example
      host at 100% and 150% on the build host
- [x] `VOS_WITH_SMITHAY_KOAN` (default `OFF`) and app_server's
      `WaylandWindowBridge` ported from Koan (2026-12-02): Release tree and ISO
      build with it on (`generated.amd64`, yserver on too)
- [x] QEMU (2026-12-02, Release ISO, 2D framebuffer, 1280x800, yserver and
      x_host running): app_server listens on `/run/user/995/wayland-0` in the
      live session. Clients started without `DISPLAY` (`env -u DISPLAY`,
      `GDK_BACKEND=wayland`); each one's socket is peered with app_server's
      `wayland-0` (`ss -xp`) and has no X11 socket:
      - `wl_probe` (smithay-koan example, links libc only): native titled
        window with its pixels, Deskbar entry, output mode 1280x800@75 from
        the bridge, click (pointer enter at the right content position,
        BTN_LEFT), key `a`, zoom (maximized configure 1270x767, redrawn),
        close button -> `xdg_toplevel.close`, window and Deskbar entry gone
      - `gtk3-widget-factory` (Debian `gtk-3-examples`, installed in the live
        session): draws in a native window with the native decorator (GTK
        takes server-side decorations), the combo box popup opens as a
        native window and its item is picked, typing into an entry, close
        button. Evidence: `generated.logs/m14-vm-20261202/`
- [x] Session programs get `WAYLAND_DISPLAY=wayland-0` from janus_session in
      builds with the switch (user, 2026-12-02). QEMU: gtk3-widget-factory
      launched through `BRoster` (`open`) with Tracker's environment has both
      `DISPLAY=:0` and `WAYLAND_DISPLAY`, and connects to app_server's
      `wayland-0` only (its other sockets are D-Bus, none to yserver)
- [x] Wayland clients in Deskbar like X clients (user report, 2026-12-02: a
      graphical program launched from the desktop did not show its team). The
      bridge only called AddApplication(), which fails for a team a BRoster
      launch pre-registered. Now, as x_host: a pre-registration is completed
      with a looper of the bridge as the port (`B_ARGV_ONLY` cleared, Quit and
      "Close all" close the client's toplevels), other clients are registered
      by their desktop entry, else `x-vnd.wayland.<app_id>`. The entry
      matching moved from x_host to libbe as `DesktopEntry::FindForClient()`
      (the app_id plays the window class). QEMU: Galculator launched from
      Deskbar's Applications menu and from the graphical Terminal, and
      Mousepad started from a shell, show in Deskbar by their entries' names
      and icons on app_server's `wayland-0`; "Close all" quits Galculator and
      its entry goes; xeyes (X) is still registered by x_host. The desktop
      entries of installed programs are in Deskbar's Applications menu (GTK's
      demos are `NoDisplay=true` and correctly not). Also: `run-qemu.sh`
      booted the old `generated.release` image instead of the new one
      (fixed, `52eaaaf5f9`)
- [ ] Open: a Qt client (none in the image); GTK 4; windows bigger than the
      screen are placed partly off it (gtk3-widget-factory); the first
      boot of the new ISO hit a guest kernel double fault (idle task,
      `exc_page_fault` recursion, tainted by the out-of-tree module) 56 s in,
      the second boot did not: not investigated

### M15 - launch_daemon as init, beside systemd (user, 2026-12-06)
air/OS's launch_daemon boots the system without systemd from its own GRUB
entry ("Vitruvian (launch_daemon)", raw image, live ISO and `15_vos`, with
`quiet splash`); the default entry keeps systemd. Design:
`launch_init` (`src/servers/launch/linux/launch_init.c`, libc only) is PID 1
and does what Haiku's kernel does before its first team: API file systems,
fstab, swap, hostname, `modules-load.d` (Nexus), udev coldplug, the D-Bus
system bus; then it starts the launch_daemon with `VOS_LAUNCH_INIT=1`,
reaps orphans, restarts it (shell after 5 failures a minute) and powers off
or reboots on BusyBox init's signals. It cannot be the launch_daemon: every
libroot2 program exits in a constructor until `/dev/nexus` exists.
The launch_daemon reads `data/launch/linux/system`: seatd (`-g video`),
janus, NetworkManager, udisks, polkit, a getty on tty2. **janus runs the
sessions as under systemd** (user, 2026-12-07): it answers
`B_LAUNCH_DAEMON_PORT_NAME`, so the launch_daemon names its own port
`system:launch_init_jobs`; greeter, PAM login, logout, screen lock and
shutdown are janus's. Without logind, seatd hands out the seat (libseat
falls back to it) and janus_session makes what pam_systemd would:
`/run/user/<uid>`, the session bus, and a cgroup of its own
(`/sys/fs/cgroup/vos-session.<pid>`) for the logout sweep.
- [x] air/OS's newer launch_daemon commits cherry-picked (`5368071aff`,
      `cecc15ce6f`, launch part of `d744c6824f`, `f60adf48ee`)
- [x] libbe: BApplication exempts the launch_daemon signature from
      registering (it starts before any registrar)
- [x] `_kern_shutdown()` signals PID 1 when `/run/systemd/system` is missing
- [x] janus_session: `kill_session_cgroup()` refuses the root cgroup. Before
      the own cgroup, a logout without logind sent SIGTERM to every process
      of the system (seen in QEMU, fixed)
- [x] Boot splash: launch_init starts `vos-splash --daemon --lit 2` after
      udev (as `vos-splash.service`) and lights 3-6, the janus job 7;
      `--quit` before a rescue shell and at shutdown
- [x] QEMU (KVM, virtio-vga, `generated.amd64` live ISO of 2026-12-06 with
      the new binaries layered as `/live/zz-launch.squashfs`, direct kernel
      boot with `init=/system/servers/launch_init quiet splash`): Koan
      splash from about 4.5 s, stage 7 lit, app_server takes over at about
      11 s; first-boot greeter, "Try air/OS" switches to `vos-live`; with a
      test user (uid 1000, password, `first-boot-done`) the login greeter,
      PAM login, lock, a wrong password refused, the right one unlocks,
      logout back to the greeter, Halt powers off; Restart and Shut down
      from Deskbar; system daemons survive logins and logouts; a killed
      service is restarted by the launch_daemon. Same image with the
      default command line (systemd): greeter, PAM login, desktop
- [ ] Not done: the GRUB entries themselves were not booted (the test used
      `-kernel`; `sh -n`/`bash -n` and a host run of `15_vos` only); no
      raw/installed image, no real hardware; `fsck` of root is left to the
      initramfs; VT switching through seatd not tried. The launch_daemon's
      own port has no client (`launch_roster` talks to janus)
- [x] Splash FIFO: app_server writes `quit` as the session user; the FIFO
      now takes the display device's group (video) with mode 0620, set
      again when commands arrive (the initramfs daemon may see the device
      still root's). QEMU: `root:video prw--w----`, daemon gone 6.7 s after
      stage 7 (it was the 15 s timeout, with `Permission denied`)
- [ ] Open: BRoster
      appends a signature-less program's path to its arguments (Linux
      daemons are started through `sh -c "exec ..."`). The login greeter's
      window title reads "Welcome to Haiku" (vitruvian-login)

### M16 - systemd unit files in the launch_daemon, started in parallel (user, 2026-12-07)
Specification: `docs/koan/LAUNCH-DAEMON-UNITS.md` (method of M13: parser,
loader, manager, host test). The launch_daemon boot starts the units the
packages install and enable, from `graphical.target`, on the launch_daemon's
job queue and workers (3 per CPU; `launch.jobs=N` caps them);
`data/launch/linux/system` lists no daemons any more.
- [x] P1 `UnitFile`: syntax, values, Exec lines, `$VAR`, specifiers
- [x] P2 `UnitLoader`: search path, aliases, masks, templates, drop-ins,
      `.wants/`, transaction from the start target, provided units
      (`/system/data/launch_units.conf`), ordering, cycle cutting
- [x] P3 conditions and assertions
- [x] P4 `ServiceExec` and `UnitManager`: Type= simple/exec/forking/oneshot/
      notify/notify-reload/dbus/idle, Exec prefixes, environment, user,
      limits, stdio/tty, directories, a cgroup per unit, notify socket,
      restarts with start limits, OnFailure=, ordered stop at shutdown
      (launch_init waits up to 30 s), `/run/launch_daemon/units`
- [x] Worker pool: every worker grows it, and the count of running workers
      drops when one quits (it never did, so the pool stopped growing after
      its first peak)
- [x] Tests: `launch_unit_test` 197 checks, 0 failed; QEMU: the whole
      transaction comes up, greeter, ordered stop and power off; timings
      in the specification (greeter 1.5-2 s before systemd's on 4 CPUs;
      parallel start no faster than one at a time on this image)
- [x] Phase 2-3 of the specification (`2bdc329a20`, `215b2d6f4d`,
      `bc9551563c`, `fa22d820e3`): units listed in `[Sandboxed]` run inside
      gVisor's runsc (KVM platform when `/dev/kvm` works, else the trap
      platform, never unsandboxed; `VOS_GVISOR` packages runsc as
      `vos-gvisor`); `.timer`, `.socket` (`LISTEN_FDS`, `Accept=yes`) and
      `.path` units; `unitctl` (status, start/stop/restart/reload, `security`)
      over a root-only socket, `ExecReload=`, re-read on SIGHUP; `Type=dbus`
      through the launch_daemon's own D-Bus client; a dependant checks its
      `Requires=`/`BindsTo=` results before starting. `launch_unit_test` 1868
      checks (1921 with a real runsc), also under the sanitizers. The boot
      menu labels the launch_daemon entries "Beta" (`807bb29d85`)
- [ ] Open: none of the Phase 2-3 daemon side has run in an image (QEMU,
      root, arm64 not tried); the `[Sandboxed]` list is empty, units join it
      one at a time after their test; `Protect*=`/`Restrict*=`/... stay
      parsed and not applied by design (isolation is gVisor's), see
      `docs/koan/LAUNCH-DAEMON-UNITS.md` "Security"

### M17 - Summit, air/OS's web browser, native (user, 2026-12-23)
Summit (`airos-works/summit`, MIT, by jmgasper) is a submodule at
`3rdparty/airos-apps/internet/summit`, tracking `carlos20260001/summit`
branch `koan` (= `main` + Koan patches; merge `main` into `koan` before
moving the pointer, as with Nexus). The user chose its native interface
(`src/ui`, `src/main.cpp`: 270 Be API files) on WebKit's Haiku port
(`engine/patches/0001-haiku-port.patch`, 2798 files, against upstream
WebKit `0a0eae4697` and haikuwebkit `295ca3199a`), built on Linux against
libbe/libroot2 with CMake, not Summit's Linux build (WPE + GTK/Qt, which
would need X11 through yserver). `src/core` (browser logic, 260 files) is
plain C++20 shared with every platform.
- [x] P0 submodule, fork, this plan
- [x] P1 `summit_core` and its unit tests build and pass in the build
      container (OpenSSL, C++20; the Linux tests of the top `CMakeLists.txt`):
      unchanged `koan` = `main` `8940d12`, Release, ctest 96/96 passed
      (2026-12-23; not yet wired into Koan's CMake)
- [ ] P2 engine: `tools/prepare-webkit.py` source tree in the build tree;
      `PORT=Haiku` on Linux: WTF/JSC first (`OS(LINUX)` is set, not
      `OS(HAIKU)`: split each `OS(HAIKU)` into what needs the Haiku kernel
      (areas, `get_system_info`, `system_time`: libroot2 has most) and what is
      the Be API), then WebCore (Curl network, Cairo/Skia, Media Kit media),
      then WebKit2 (its IPC over Haiku ports/BMessenger runs on Nexus ports)
  - [x] P2a WTF, bmalloc and JavaScriptCore compile on Linux against Koan's
        headers (branch `summit-engine`, 2026-12-23, cloud container, GCC 13.3,
        CMake 3.28, ICU 74, 4 cores). `build/scripts/summit/configure-webkit.sh
        --build` prepares WebKit `0a0eae4697` with the Haiku patch
        (sha256 `43ed795a…`) in Summit's ignored `.cache/WebKit`, applies
        Summit's `engine/patches/linux/0001-be-api-on-a-linux-kernel.patch`,
        configures `PORT=Haiku` JSC-only (WebCore/WebKit off, WebRTC/media
        stream off) with `-D__VOS__=1`, `-include LinuxBuildCompatibility.h`
        and Koan's header directories after the system ones (`-idirafter`),
        and compiles 550/550 objects (WTF 179, bmalloc 173, JSC 198 unified)
        with no errors; the build-time helpers `LLIntSettingsExtractor` and
        `LLIntOffsetsExtractor` link and run (they generate the LLInt
        offsets). The Be API sources (`RunLoopHaiku` on BLooper/BHandler,
        `LanguageHaiku`, `TimeZoneHaiku` on BLocaleRoster, `FileSystemHaiku`
        on BPath) compile against `headers/os` (ninja deps checked).
        The split (`OS(HAIKU)` = the original kernel and libroot, compiled out
        on Linux, where WTF's `OS(LINUX)` code is the right one;
        `PLATFORM(HAIKU)` = the Be API, kept): CMake only, plus one header.
        Memory status and footprint from `/proc` (`linux/`) instead of areas,
        `linux/HighPriorityThreads.cpp`, no libgnu/libexecinfo/libbsd/
        libnetwork (glibc), libbe/libroot from `BE_API_LINUX_LIBRARY_DIR`;
        `Assertions.h` includes `<kernel/OS.h>` for `PLATFORM(HAIKU)` since
        `CRASH()` calls `debugger()`. Summit commit `06bd7d6` is on the fork's
        `koan-engine` (pushed 2026-12-23 from the user's machine; the cloud
        session had no GitHub access to the fork); the same change is kept as
        `build/scripts/airos-ports/patches/summit/0001-engine-build-the-port-on-a-linux-kernel.patch`.
        The submodule pointer still tracks `koan` `8940d12`: merge
        `koan-engine` into `koan` before moving it
  - [ ] P2b link: `libJavaScriptCore.so` fails only on 91 undefined Be API
        symbols (BLooper 33, BHandler 17, BMessage 10, BMessenger,
        BLocaleRoster, BTimeZone, BPath, BString, BArchivable, BApplication,
        `be_app`, `debugger`, `find_thread`, `rename_thread`,
        `find_directory`), all from the four Be API sources above and all
        provided by libbe/libroot2; list in
        `build/scripts/summit/webkit-be-api-symbols.txt`. Next: in the build
        container, `KOAN_LIB_DIR=<build>/lib configure-webkit.sh --build all`,
        then run `jsc` and `tools/test-jsc-in-vm.sh`'s checks on Koan
  - Not verified: linking against libbe/libroot, running jsc, anything in
    QEMU; `ENABLE_WEB_RTC` and `ENABLE_MEDIA_STREAM` are off for P2a
    (libevent/libwebrtc come with WebCore)
- [ ] P3 the browser: `Summit` against libbe on CMake (`src/ui` uses
      `WebKitView`, `WebKitContext`, `WebKitEmbedding`, `WebKitInfo`,
      `WebKitDiagnostics`, `WebKitInspector`, `WebKitExtensionPermission`),
      installed with its resources, Deskbar entry, default browser
- [ ] P4 QEMU: pages, video, WebGL through Zink (M11), high-density screens
- Constraints: the WebKit build needs ~40 GB and hours per arch (the host
  had 30 GB free on 2026-12-23); air/OS-only bits (`B_DIRECT_DEVICE_PIXELS`,
  NVDEC/MPP decoders, BLE) come after P4

### Not started (later milestones)
- WebKit (HaikuWebKit, for WebPositive; skipped behind a guard in M9 W4) and
  Koan's decorators (the Wayland server is M14, on Smithay)
- Done since this list was written: the kits and `input_server` on CMake (M9;
  M5's add-ons link), app_server on DRM/KMS (M9-W3), registrar and the rest
  of the userland that M9 lists

## Log

| Date | Commit | What |
| --- | --- | --- |
| 2026-11-15 | `0ff2aa2a09` | M0: branch, licence appendix, tracker |
| 2026-11-15 | `654269f633` | M1: CMake/Debian pipeline merged (`port/debian-builder`); buildtools blocked on M4 |
| 2026-11-15 | `d31169c430` | M5: evdev add-ons merged (`port/evdev`); CMake link blocked on the kits |
| 2026-11-15 | `ce44a5947b` | M2: Podman build container merged (`port/docker-builder`); pipeline reaches configure with prebuilt buildtools |
| 2026-11-15 | `3a28f25a0b` | M4: libroot2 merged (`port/libroot2`); `libroot.so` links in the container |
| 2026-11-15 | | Integrated check on the merged tree (`vitruvian_build` container, Koan buildtools mounted): `vos-configure` "Configured correctly!", `ninja root` → `libroot.so` (620680 bytes), `ninja nexus` → `nexus-dkms_0.3.0+git0.unknown_all.deb` |
| 2026-11-16 | `c96ff2222f` | M6: Haiku kernel and the replaced Jamfiles deleted; root + nexus still build |
| 2026-11-16 | `4385f4ca1b` | Dispatcher reverted (`vos-configure` only); signatures renamed to `x-vnd.vos-*` |
| 2026-11-16 | `252ff7be13` | D1: Haiku-kernel-only trees deleted (graphics drivers, accelerants kept); D2: Linux-only input add-ons; M7 splash planned |
| 2026-11-16 | `b563cfb440` | M8: VitruvianOS DriveSetup, Installer, backend and polkit agent merged; apps wait for the kits |
| 2026-11-16 | `b92bdc0170` | M7: original splash on Linux (DRM/fbdev, initramfs, systemd stages) merged |
| 2026-11-16 | `c774b58282` | M9 W1-C: GPU trees on CMake behind an OFF option; userland kept; kernel tests removed |
| 2026-11-16 | `3d55d7c27b` | M9 W1-K1: headers, support/app/storage kits, buildtools merged; libbe (partial) links, buildtools from this tree |
| 2026-11-16 | `2d885506c7` | M9 W2-A: interface/locale kits merged, be complete except libshared |
| 2026-11-16 | `9aa147d50c` | M9 W2-C: classic Media Kit + media2 side by side; game, MIDI, GL, hwaccel, neural kits |
| 2026-11-17 | `159105bf61` | M9 W2-B: shared, Tracker, translation, textencoding, screensaver merged |
| 2026-11-17 | `333350f20b` | M9 W2-D merged; W2 complete: all kits on CMake, 24 libraries link |
| 2026-11-17 | `7c67bf5ea3` | Nexus forked (`carlos20260001/Nexus` `koan`), timed thread wait; `wait_for_thread_etc` in libroot2; libneural links |
| 2026-11-20 | `3a9c5062bf` | M9 W3-C: registrar, input_server, mount, notification, keystore, janus; launch_daemon links |
| 2026-11-20 | `7e3d6143e8` | M9 W3-A: app_server merged on interim DRM/fbdev; full tree builds, ctest 8/8 |
| 2026-11-20 | `b59b7785d9` | M9 W3-D: the other 20 servers on Linux backends, PipeWire media add-on; integrated build green (31 servers, 26 libs, ctest 8+1 skipped) |
| 2026-11-20 | `72f99e7e6b` | License audit of the 1183 VitruvianOS-derived files: all license/copyright headers kept; license texts now installed; License.md appendix corrected |
| 2026-11-20 | `15f4ad3df0` | M9 W3-B: KMS/GBM/Mesa display backend merged; wave 3 code complete, integrated build green, ctest 9+1 skipped |
| 2026-11-20 | `cff8afefe1` | Splash shows the Koan wordmark (images-koan.h, generator on CMake) |
| 2026-11-21 | `1c42a01c50` | Release ISO: chroot-only compile fixes (`<utility>` in netservices2, `std::isnan`/`isfinite` in app_server); postinst skips missing data |
| 2026-11-21 | `bd442cd7d5` | W4: Tracker app + 8 add-ons from air/OS sources (no VitruvianOS code) |
| 2026-11-21 | `f01071d9b2` | W4: Deskbar + its menu data from air/OS sources; logind suspend/hibernate, lock, log out |
| 2026-11-21 | `17be2fda96` | W4: all 26 preference panels from air/OS sources; src/preferences Jamfile-free |
| 2026-11-21 | `84a0729c50` | W4: all 63 remaining apps on CMake from air/OS sources; 96 binaries 0 undefined; src/apps Jamfile-free |
| 2026-11-21 | `41fda17b21` | **Release ISO with every app**: vos-uefi.iso 1.38 GB (sha256 `2815a423fb3b…`), 60 apps, 26 panels, Deskbar, Tracker, Login (vitruvian-login link), FirstBootPrompt, splash, Nexus area/nexus/nexus_node_monitor for 6.12.117-rt; vos configures cleanly. Not booted yet |
| 2026-11-21 | `594475e1b6` | W4: data/ and src/data ported, data.cmake active; **Release ISO builds** (vos-uefi.iso, 1.3 GB) |
| 2026-11-22 | `0f159065ab` | M10: air/OS's Mesa route merged (`port/opengl`): Mesa 22.0.5 + air/OS Zink series + Koan series -> `vos-mesa-hgl` (libGL-hgl, Zink add-on on Debian Vulkan); compile-only Release build and cpack green; not run on a display |
| 2026-11-22 | `7ad58622d7` | Decorators and control looks on CMake (`port/decor`): Be/Flat/Mac/Win decorators and Be/Flat control looks from air/OS sources + VitruvianOS CMake, Koan's ModernDecorator and KoiPopControlLook (dark mode from the system); KoiPopDecorator/ModernTabDecorator open; Jamfiles of decorators, control_look, input_server devices/filters removed. Compile-only Release build: ninja exit 0, `ldd -r` of the 8 add-ons 0 unresolved (decorators against app_server's exports), ctest 10 passed, 1 skipped; not run on a display |
| 2026-11-22 | `9cc7bcbb11` | Translators on CMake (`port/translators`): 19 translators + shared helper from air/OS sources on Debian codec libraries, in `/system/add-ons/Translators`; JPEG2000 left out (no libjasper in Debian 13). Compile-only Release build: ninja exit 0, `ldd -r` 19/19 resolved in the chroot, ctest 10 passed, 2 skipped (PNG/JPEG/GIF decode test needs nexus.ko) |
| 2026-11-22 | `3f33dbb851` | Screen savers on CMake (`port/savers`): 13 savers from air/OS sources in `/system/add-ons/Screen Savers`; GL savers on `GL-hgl` without GLU; leaves left out (dropped by air/OS). Compile-only Release build: ninja exit 0, `ldd -r` 13/13 resolved in the chroot, ctest 10 passed, 2 skipped; `screen_blanker` not built yet |
| 2026-11-22 | `f85e2c7233` | Media add-ons on CMake (`port/media`): ffmpeg plugin (Debian FFmpeg 7.1), VA-API decoder, au/raw/http/dvd plugins, 10 node add-ons, media2 units; multi_audio/opensound and the hardware codec add-ons deleted (PipeWire node, FFmpeg + VA-API); driver-bound add-ons left with their Jamfiles; ape_reader, rtsp_streamer, demultiplexer open. Compile-only Release build: ninja exit 0, `ldd -r` 18/18 resolved in the chroot, ctest 12 passed, 2 skipped |
| 2026-11-22 | `ad30c6701c` | Input, print and mail add-ons on CMake (`port/addons2`): accessibility_keys/padblocker filters, pen/t9 methods and virtualkeyboard (last three built, not installed); tablet/wacom/virtio/serial_mouse/LE-mouse devices deleted (evdev/libinput), easypen open; libprint + 8 printer drivers (Gutenprint on Debian libgutenprint) + 7 transports (parallel/serial/USB on `/dev/lp*`, ttys, usblp); IMAP/POP3/SMTP + 4 mail filters. Compile-only Release build: ninja exit 0, `ldd -r` 27/27 resolved (input add-ons against input_server's exports), ctest 19 passed, 2 skipped. Jamfiles: 428 |
| 2026-11-22 | `2257750e6b` | Locale, index_server, quick_look, neural and network settings add-ons on CMake (`port/addons3`): plaintext catalog, AudioTagAnalyser (TagLib) + FullTextAnalyser (CLucene), Image/PDF (MuPDF)/Text previewers, vulkan.neural + amdxdna.neural (Linux DRM accel), Hostname on systemd-hostnamed. Kept open, nothing deleted: rk3588_npu, network_settings ipv4/ipv6/dnsclient/ftpd/telnetd/sshd/dialup/vpn, all disk_systems, bluetooth ResetLocalDevice. Compile-only Release build: ninja exit 0, `ldd -r` 9/9 0 not found (Hostname's undefined symbols exported by Network), ctest 23 passed, 2 skipped. Jamfiles: 414 |
| 2026-11-22 | (this commit) | Restored the tablet, wacom, virtio, serial_mouse and LE-mouse input device add-ons that `ad30c6701c` deleted (25 files, Jamfiles included): user rule, userland code is ported or kept open, never deleted. Classified (c) open, kept; their Jamfiles have no parent including them, like easypen's |
| 2026-11-22 | `1daa73351d` | Command-line tools on CMake (`port/bin`): `src/bin` built in the normal pass from CMakeLists written off air/OS's Jamfiles; upstream's Linux fixes for 15 tools and its jam/seticon/setapptype/xclientsig; driveinfo on block ioctls + sysfs, listdev on the Devices sysfs/udev wrapper, Mail's Fortune filter on `/bin/fortune_vos`. BIN_DIRECTORY builds all but vos-signature-migrate (and screenshot_cli, installed by apps.cmake); 30 more commands in BIN_COMMANDS. Kept open, nothing deleted: getarch, Debian-colliding tools, old-kernel tools, cddb_lookup, consoled, hardware tools, mkfs, makebootable, writembr, multiuser, pkgman, unzip, debug, network tools but wakeonlan. Compile-only Release build: ninja exit 0, `ldd -r` 110/110 0 not found/0 undefined, ctest 23 passed, 2 skipped; pipeline (`VOS_IMAGE_TYPES=none`) exit 0. Jamfiles: 391 |
| 2026-11-23 | `e3875218cd` | VitruvianOS's GL kit and renderer chooser removed (`port/gl-cleanup`): `src/kits/opengl`, `headers/os/opengl`, `headers/private/opengl`, hwaccel's `GLRendererSelect`/`GLRendererPriority` (hwaccel keeps `Overclock`), `fake_renderer` test; air/OS's Mesa hgl (`libGL-hgl` + Zink add-on, `vos-mesa-hgl`) is the only GL stack. `GL-hgl` gives Mesa's patched `HaikuGL` headers to GLTeapot, Terminal-OpenGL and the GL savers; Mesa configured again without the removed include dirs. Compile-only Release build (`VOS_BUILD_TESTS=ON`): pipeline exit 0, "Mesa hgl: ON", ninja no-op rerun exit 0, `ldd -r` of libGL-hgl, Zink, GLTeapot, Terminal-OpenGL, flurry/glife/gravity 0 not found/0 undefined (chroot loader), ninja deps show Mesa's `HaikuGL/GLView.h`, ctest 23 passed, 2 skipped. Kept, open: `data/system/data/opengl/zink_quirks`, `src/tests/kits/opengl`, `src/tests/add-ons/opengl/Jamfile`, `-I…/headers/os/opengl` in `data/develop/vos.specs` |
| 2026-11-28 | `3efa37f3d1` | VitruvianOS's X11 code removed: `src/libs/xclient` (`libvos_x_client`), `src/bin/xclientsig`, their profile/list entries and `vos-desktop-sync`'s signature call. X11 to come from yserver (M12); native `.desktop` support is M13 |
| 2026-11-28 | `a5d7c12a30` | M12 started: yserver fork `carlos20260001/yserver` as `3rdparty/yserver` (branch `koan`: vendored crates; `feat/native-host`: `--host-fd` socket host), pinned Rust 1.99.1 + glslc in the build image, `VOS_WITH_YSERVER` (default OFF), `src/servers/x_host` (protocol header, native window host), janus_session fan-out, `vos-x-display.sh`. Compile-only Release pipeline with `-DVOS_WITH_YSERVER=ON` exit 0; socket host tests 7/7, clippy clean; not run in QEMU |
| 2026-11-28 | `f34ac6470f` | M12 in QEMU (Release ISO, lavapipe): x_host autostarts from janus_session's fan-out list, X windows map, draw, type, move, zoom, close and pop up menus. Fixes from the run: fan-out entry, placement of windows X maps at the origin, global coordinate policy for the socket host (fork `71b289ed`), modifiers from the active keymap's physical keys, stale configure answers and zoom resizes |
| 2026-11-29 | `dafafb4eda` | M11 P6: Vulkan in a BView — `vulkan_renku.h` (RenkuOS's VK_RENKU_surface over VK_EXT_headless_surface), implicit layer `VK_LAYER_VOS_view_surface` + `libvos_view_present`, VkTeapot. Unmodified Debian loader and Mesa; QEMU lavapipe: VkTeapot draws at 72 fps, resizes, closes |
| 2026-11-29 | `3f3a4eb017` | VkTeapot (GLTeapot's scene and look, shared model data) and the profiling: worker thread per swapchain, layer-implemented present modes; Venus/AMD 890M unpaced 74 → 292 presents/s, FIFO at 75 Hz. `VOS_VM_GPU=venus` headless VM (`2869ccaf0e`) |
| 2026-11-29 | `7c0405b4ca` | Overlays in the KMS GPU pass: area-backed buffers exported through udmabuf, EGL dma-buf import with an upload fallback, key-colour compositing; client maps the area. QEMU Venus (virgl): OverlayTest at ~120 frames/s, verified by GPU frame read-back; virgl cannot import udmabufs, so it uploads; zero-copy import untested on native GPUs |
| 2026-11-29 | (this commit) | M12 P3-P6 (`m12-x11-pending`): DISPLAY for programs launched through BRoster, clipboard both ways (fork `feat/native-host` `bdbb2421`), client move/resize, client raises, vendored files the fork's ignore rules had dropped (fork `koan` `134659e9`); verified in QEMU with Venus incl. vkcube (DRI3) and glxgears (zink only) |
| 2026-11-30 | (this commit) | M13: native `.desktop` support — `DesktopEntry` in libbe, registrar `DesktopEntryManager`, roster launches Exec lines, Tracker/Deskbar names, icons and Applications mount; SVG icons beside HVIF in libbe; `vos-desktop-sync` removed. Full Release build, ctest 22 passed + 5 skipped; QEMU tests above |
| 2026-11-30 | (this commit) | M13 P7a: virtual directory windows list their entries again, drops on `.desktop` poses, Desktop Actions in Tracker menus; checked in QEMU (Deskbar menu, context menu action, drag and drop) |
| 2026-11-30 | (this commit) | M13 P7b: X clients as applications — x_host registers them (desktop entry or WM_CLASS), presents their windows as their teams, Quit/activation/actions from Deskbar; yserver pid from peer credentials (fork `1b3932c3`); checked in QEMU with xterm, xclock, xeyes |
| 2026-12-02 | (this commit) | M14: smithay-koan inside app_server — `WaylandWindowBridge` ported from Koan `74118dddbf` (`src/servers/app/WaylandWindow.{h,cpp}`), `VOS_WITH_SMITHAY_KOAN` (default OFF). Release ISO with it on, in QEMU: `wl_probe` and `gtk3-widget-factory` without `DISPLAY` connect to app_server's `wayland-0` (no X11 socket), map as native windows, take clicks, keys, zoom, popups and close |
| 2026-12-02 | (this commit) | M14: janus_session gives session programs `WAYLAND_DISPLAY=wayland-0` when built with `VOS_WITH_SMITHAY_KOAN`; in QEMU a GTK program launched from the session with both `DISPLAY` and `WAYLAND_DISPLAY` uses app_server's Wayland server |
| 2026-12-02 | (this commit) | M14: Wayland clients registered with the roster as X clients are (completed pre-registration, desktop entry, Quit); `DesktopEntry::FindForClient()` in libbe shared with x_host; checked in QEMU from Deskbar's menu, the graphical Terminal and a shell |
| 2026-12-03 | `ca570dd83b`..`021da2a024` | i18n and scale for Linux programs: keyboard layout follows the keymap live on Wayland (smithay-koan `set_xkb_config`) and X (host protocol 2, `HOST_KEYBOARD_LAYOUT`, fork `feat/native-host` `23fd7469`); X screen scale live (X pixels = native × device scale, XSETTINGS + `Xft.dpi`, GTK window scale pinned at the first value); LANG/LC_*/LANGUAGE from the Locale preferences for BRoster launches, the session and each new Terminal shell; KMS mode-set deadlock with timed blanks fixed; never-shown windows get `B_SCREEN_CHANGED`. QEMU: X and Wayland Mousepad switched es→al and es→us without restart; X Mousepad from Terminal in Spanish, then German from a new tab after the change; X Mousepad 640×480 → 960×720 (144 dpi) → 1280×960 (192 dpi) → 640×480 across 150/200/100% |
| 2026-12-07 | `d75f7a7100`..`12f238db17` | M15: launch_daemon as init beside systemd — `launch_init` PID 1, shutdown/reboot through PID 1, GRUB "launch_daemon" entries |
| 2026-12-07 | (this commit) | M15: janus runs the sessions in the launch_daemon boot (seatd, runtime dir, session bus, own cgroup; root-cgroup guard), boot splash stages; QEMU: splash, greeters, PAM login, lock/unlock, logout, Halt; systemd boot unchanged |
| 2026-12-07 | (this commit) | Boot splash FIFO shared with the display device's group, so app_server ends the splash as the session user |
| 2026-12-07 | (this commit) | M16: systemd unit files in the launch_daemon (parser, loader, conditions, exec, parallel start on the job queue, ordered stop); worker pool fixes; QEMU: graphical.target from the image's units, timings against systemd |
| 2026-12-08 | `2bdc329a20` | M16: runsc (gVisor) as the sandbox runtime for launch_daemon units, `VOS_GVISOR` = none, prebuilt or source, pinned in `build/gvisor.cmake`, packaged as `vos-gvisor` (Apache-2.0) |
| 2026-12-11 | `215b2d6f4d` | M16 Phase 2-3: `[Sandboxed]` units run in runsc (OCI bundle per command), `.timer`/`.socket`/`.path` units, `unitctl`, `ExecReload=`, re-read on SIGHUP, own D-Bus client for `Type=dbus`; `launch_unit_test` 1647 checks; daemon side not run in an image |
| 2026-12-12 | `807bb29d85`, `bc9551563c` | Boot menus label the launch_daemon entries "Beta"; `BindIPv6Only=` takes a boolean |
| 2026-12-13 | `fa22d820e3` | M16: sandbox modes (KVM platform, else trap platform, never unsandboxed; one retry on the trap platform), `unitctl security status/list`, `unitctl sc-service`; 1868 checks (1921 with runsc); not run as root, on arm64 or in QEMU |
| 2026-12-14 | `15529b7c52` | M10 volume applet: `desklink` as a RunnableAddOn (Deskbar's `load_add_on()` + `instantiate_deskbar_item`); classic Media Kit in the image (`libmedia`, `media_server`, `media_addon_server`; janus_session starts `media_server` at login); media_addon_server opens add-ons through the directory's virtual ref; `xfer_entry_ref` carries a path between teams; libroot2 `strdup`/`strndup` keep their NULL test (GCC deleted it); writer add-on heap overflow fixed; `esound_sink` left out of the image as in air/OS; postinst makes `/system/bin` a link to `/bin` again (it was a directory holding `bin -> /bin`). Verified on koan-devkit (hand-deployed binaries): Media Kit lists PipeWire's outputs and inputs, the mixer plays into PipeWire, `desklink --add-volume` puts the speaker in the Deskbar tray, `setvolume` moves the mixer gain. Not verified: janus_session's start of `media_server` at login and the postinst link (need a new package/image and a fresh login) |
| 2026-12-14 | (this commit) | Follow-ups to the volume applet: index_server opens its analyser add-ons through the directory's virtual ref (as media_addon_server and input_server); libroot2's fatal-signal handler no longer allocates (`backtrace_symbols_fd`, libgcc_s loaded at start) and arms a 10 s `alarm()` unless `VOS_DEBUGGER_ACTION` is `gdb`/`wait`, so a crash on a corrupted heap ends the team instead of hanging on the malloc lock; Debug builds still print libbacktrace's file:line after the raw trace. Verified on koan-devkit: a threaded heap-overflow test hung for good with the old libroot and now prints its stack and exits at once; `wait` still waits; the fixed index_server (run by hand, it is not in the image) loads AudioTagAnalyser and FullTextAnalyser |
| 2026-12-14 | (this commit) | M14 Wayland GPU clients: smithay-koan advertises `zwp_linux_dmabuf_v1` v4, its feedback naming the render node (`VOS_WAYLAND_RENDER_NODE` or the first `/dev/dri/renderD*`), ARGB/XRGB/ABGR/XBGR8888 linear; Mesa picks the hardware driver (EGL was llvmpipe, hardware Vulkan swapchains failed). Zero copy: a toplevel that is one dmabuf surface goes to app_server as that buffer (`set_dmabuf` callback, `koan_cmd_set_buffer.dmabuf_fd`), shown as a keyed overlay the KMS GLES pass samples (`HWInterface::ImportOverlayBuffer`, `BitmapManager::CreateImportedOverlayBitmap`, KmsOverlay fourcc/offset); subsurfaces, popups and other buffers are composed as before, and a dmabuf the pass cannot take is copied through a mapping. `Overlay::TakeOverToken` now moves the channel. `VOS_WAYLAND_ZERO_COPY=0` turns it off. Display modes: the `displays` settings keep each output's exact timing and `SetScreenMode` stores them, so a mode the monitor does not list (1366x768@59.95 on a 1360x768 monitor) comes back at the next start. Verified on koan-devkit (Intel HD 4600): `eglinfo -p wayland` reports the Intel driver, es2gears (GLES) and vkcube (Vulkan) on Wayland, the GPU frame dump (`/tmp/vos-kms-dump-request`) shows both from their own buffers with correct overlap; 1366x768@59.95 back after a session restart. smithay-koan tests 20/20. Not done: no explicit sync (a client may reuse a released buffer while the pass still samples it), screenshots of zero-copy windows show the key colour (they read the CPU frame buffer) |
| 2026-12-23 | (this commit) | M17 P2a: Summit engine (`PORT=Haiku`, WebKit `0a0eae4697`) on Linux against Koan's headers, `build/scripts/summit/configure-webkit.sh`: WTF, bmalloc and JavaScriptCore compile, 550/550 objects (GCC 13.3, cloud container); `libJavaScriptCore.so` links but for 91 Be API symbols of libbe/libroot (no Koan libraries there). Summit change on the fork's `koan-engine` (`06bd7d6`) and as `build/scripts/airos-ports/patches/summit/0001-*.patch` |
