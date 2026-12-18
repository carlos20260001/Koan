#!/bin/sh
# Copyright 2026, Koan contributors. All rights reserved.
# Distributed under the terms of the MIT License.
#
# build-craft.sh APP BINARY [BUILD_DIR]
#
# Builds the air/OS native front end of a craft app (3rdparty/airos-apps/*/APP,
# crate APP-haiku, binary BINARY) for Koan: the same Be API host air/OS
# ships, compiled for Linux with `--cfg koan` against this tree's headers and
# linked with its libbe, libgame and libtracker. Runs inside the build
# container (docker/), after `ninja` has built the kits; the Rust toolchain
# and Cargo's cache come in as /rustup and /cargo (see build-ports.sh).
#
# It builds BUILD_DIR/airos-ports/APP/src, the snapshot build-ports.sh made
# of the pinned submodule with Koan's patches applied.
set -eu

APP=${1:?usage: build-craft.sh APP BINARY [BUILD_DIR]}
BINARY=${2:?binary name}
SRC=${VOS_SRC_DIR:-/vitruvian}
B=${3:-$SRC/generated.amd64}
CHROOT=$B/image_tree/chroot


TOOLCHAIN=${RUST_TOOLCHAIN_DIR:-/rustup/toolchains/stable-x86_64-unknown-linux-gnu}
export PATH="$TOOLCHAIN/bin:$PATH"
export CARGO_HOME=${CARGO_HOME:-/cargo}
export CARGO_TARGET_DIR="$B/airos-ports/$APP/target"

WORK=$B/airos-ports/$APP/src
[ -f "$WORK.stamp" ] || {
	echo "build-craft: no snapshot of $APP; run build/scripts/airos-ports/build-ports.sh" >&2
	exit 1
}
PIN=$(cut -d' ' -f1 "$WORK.stamp")
# The tree's flags for a Be API program (desklink's compile line), without
# its -std: the hosts need C++17.
H=$SRC/headers
I=""
for d in "" build build/config_headers config private private/hwaccel \
	private/input private/shared private/storage private/system/arch/x86 \
	private/kernel/arch/x86 libs/agg libs/linprog os os/account os/app \
	os/drivers os/kernel os/support os/storage os/translation os/config \
	os/add-ons/file_system os/add-ons/graphics os/add-ons/registrar \
	os/add-ons/network_settings os/arch/x86_64 os/device os/drivers/bus \
	os/game os/interface os/locale os/location os/locale/tools os/mail \
	os/net os/telephony os/posix/compat/sys os/add-ons/input_server \
	os/add-ons/tracker os/web os/midi os/midi2 os/experimental \
	os/experimental/package private/app private/interface private/locale \
	private/tracker os/vulkan; do
	I="$I -I$H/$d"
done
CXX_KOAN="-D__VOS__=1 $I -I$SRC/src/kits/tracker -I$B/vos-posix-overlay \
	-isystem $CHROOT/usr/include/x86_64-linux-gnu -isystem $CHROOT/usr/include \
	-Wno-multichar -fPIC -fpermissive -Wno-deprecated -march=x86-64 \
	-mtune=generic -U_FORTIFY_SOURCE -include LinuxBuildCompatibility.h"
export CXXFLAGS_x86_64_unknown_linux_gnu="$CXX_KOAN"
export CFLAGS_x86_64_unknown_linux_gnu="-D__VOS__=1 -isystem $CHROOT/usr/include/x86_64-linux-gnu -isystem $CHROOT/usr/include"

LIBS="$B/src/kits $B/src/kits/game $B/src/kits/tracker $B/src/system"
RF="--cfg koan"
RPL=""
for l in $LIBS; do
	RF="$RF -L $l"
	RPL="$RPL:$l"
done
RPL="$RPL:$CHROOT/usr/lib/x86_64-linux-gnu:$CHROOT/lib/x86_64-linux-gnu"
# libroot is implicit on Haiku; here the hosts' TLS and OS calls need it named.
RF="$RF -l dylib=root -C link-arg=-Wl,-rpath-link=${RPL#:} -C link-arg=-Wl,--no-as-needed"
export RUSTFLAGS="$RF"

UPPER=$(echo "$APP" | tr '[:lower:]-' '[:upper:]_')
export "${UPPER}_BUILD_SHA=$PIN"
case $APP in
figcraft|lightcraft|photocraft|vectorcraft|filmcraft)
	export CRAFT_FONTS_DIR="$SRC/3rdparty/airos-apps/craft-fonts" CRAFT_FONTS_REQUIRED=1 ;;
esac

cd "$WORK"
# An explicit --target keeps RUSTFLAGS (Koan's libraries, --cfg koan) off the
# build scripts and proc macros, which run on the build machine.
TARGET=x86_64-unknown-linux-gnu
cargo build --release --locked --target "$TARGET" -p "$APP-haiku" --bin "$BINARY"
ls -l "$CARGO_TARGET_DIR/$TARGET/release/$BINARY"
