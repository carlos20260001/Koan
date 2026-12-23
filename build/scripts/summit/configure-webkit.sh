#!/usr/bin/env bash
# Copyright 2026, Koan contributors.
# Distributed under the terms of the MIT License.
#
# Configure (and optionally build) Summit's engine, WebKit's Haiku port
# (PORT=Haiku), on Linux against Koan's libbe/libroot2 headers.
# M17 P2 in PORTING.md.
#
#   build/scripts/summit/configure-webkit.sh [--build] [--jobs N] [targets...]
#
# Steps:
#   1. tools/prepare-webkit.py materializes the WebKit tree pinned in Summit's
#      engine/sources.lock.json with engine/patches/0001-haiku-port.patch, in
#      Summit's .cache/WebKit (ignored by git; ~2 GB).
#   2. Summit's engine/patches/linux/*.patch (the Be API on a Linux kernel)
#      are applied on top, once.
#   3. CMake configures the JavaScriptCore-only part of the port (WTF,
#      bmalloc, JavaScriptCore; WebCore and WebKit off) with Koan's include
#      paths and defines, copied from build/headers.cmake and build/engine.cmake
#      (AddOn): -D__VOS__=1, -include LinuxBuildCompatibility.h, and the
#      public/private header directories, all after the system ones
#      (-idirafter) so that Koan's headers never shadow glibc's.
#   4. With --build, ninja -k 0 builds the given targets (default: every
#      object of WTF, bmalloc and JavaScriptCore, 550 at the pin). "all" also
#      links libJavaScriptCore.so and the jsc shell, which needs Koan's
#      libbe.so/libroot.so (KOAN_LIB_DIR), built in the privileged container
#      (docker/build.sh); without them the link lists the Be API symbols it
#      misses (webkit-be-api-symbols.txt next to this script).
#
# Environment:
#   KOAN_ROOT       Koan source tree (default: this script's tree)
#   SUMMIT_DIR      Summit source (default: 3rdparty/airos-apps/internet/summit)
#   WEBKIT_SRC      WebKit tree (default: $SUMMIT_DIR/.cache/WebKit)
#   WEBKIT_BUILD    build directory (default: $WEBKIT_SRC/WebKitBuild/KoanLinux)
#   KOAN_LIB_DIR    directory with Koan's libbe.so/libroot.so, for linking
#                   (optional; the build tree's lib directory of docker/build.sh)
#   CC, CXX         compilers (default gcc, g++; GCC 13 tested)
#
# Host packages (Debian/Ubuntu names): cmake ninja-build ruby perl python3
# gperf unifdef libicu-dev (>= 74), and, because OptionsHaiku.cmake looks for
# WebCore's libraries even when WebCore is off: libjpeg-dev libpng-dev
# libwebp-dev libgles-dev libegl-dev libavif-dev liblcms2-dev libwoff-dev
# libssl-dev zlib1g-dev libsqlite3-dev libxml2-dev libxslt1-dev.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
KOAN_ROOT="${KOAN_ROOT:-$(cd "$SCRIPT_DIR/../../.." && pwd)}"
SUMMIT_DIR="${SUMMIT_DIR:-$KOAN_ROOT/3rdparty/airos-apps/internet/summit}"
WEBKIT_SRC="${WEBKIT_SRC:-$SUMMIT_DIR/.cache/WebKit}"
WEBKIT_BUILD="${WEBKIT_BUILD:-$WEBKIT_SRC/WebKitBuild/KoanLinux}"
CC="${CC:-gcc}"
CXX="${CXX:-g++}"

# Pins (checked against Summit's lock file, which is authoritative).
WEBKIT_UPSTREAM_COMMIT=0a0eae469793b6a89dabcb68856965cd7c071fd7
HAIKU_PORT_PATCH_SHA256=43ed795adc9215ad17904aea507e1f54b9b125d67d60d6dec82fd74367e15127

BUILD=0
JOBS="$(nproc)"
TARGETS=()
while [[ $# -gt 0 ]]; do
	case "$1" in
		--build) BUILD=1 ;;
		--jobs) JOBS="$2"; shift ;;
		-h|--help) sed -n '2,45p' "$0"; exit 0 ;;
		*) TARGETS+=("$1") ;;
	esac
	shift
done

die() { echo "configure-webkit: $*" >&2; exit 1; }

[[ -f "$KOAN_ROOT/headers/build/LinuxBuildCompatibility.h" ]] \
	|| die "KOAN_ROOT=$KOAN_ROOT is not a Koan tree"
[[ -f "$SUMMIT_DIR/engine/sources.lock.json" ]] \
	|| die "Summit is missing: git submodule update --init $SUMMIT_DIR"

lock_commit="$(python3 -I -c 'import json,sys; print(json.load(open(sys.argv[1]))["upstream"]["commit"])' "$SUMMIT_DIR/engine/sources.lock.json")"
lock_sha="$(python3 -I -c 'import json,sys; print(json.load(open(sys.argv[1]))["patch"]["sha256"])' "$SUMMIT_DIR/engine/sources.lock.json")"
[[ "$lock_commit" == "$WEBKIT_UPSTREAM_COMMIT" && "$lock_sha" == "$HAIKU_PORT_PATCH_SHA256" ]] \
	|| die "Summit's engine pin moved ($lock_commit, $lock_sha); update the pins in $0 after checking the Linux patches still apply"

# 1-2. Source tree.
LINUX_PATCHES=("$SUMMIT_DIR"/engine/patches/linux/*.patch)
[[ -e "${LINUX_PATCHES[0]}" ]] \
	|| die "Summit has no engine/patches/linux (branch koan-engine); until the fork has it: git -C $SUMMIT_DIR am $KOAN_ROOT/build/scripts/airos-ports/patches/summit/0001-*.patch"

linux_patches_applied() {
	local p
	for p in "${LINUX_PATCHES[@]}"; do
		git -C "$WEBKIT_SRC" apply --reverse --check "$p" 2>/dev/null || return 1
	done
}

if [[ -d "$WEBKIT_SRC/.git" ]] && linux_patches_applied; then
	echo "configure-webkit: WebKit tree prepared, Linux patches applied: $WEBKIT_SRC"
else
	python3 "$SUMMIT_DIR/tools/prepare-webkit.py" --destination "$WEBKIT_SRC"
	for p in "${LINUX_PATCHES[@]}"; do
		echo "configure-webkit: applying $(basename "$p")"
		git -C "$WEBKIT_SRC" apply "$p"
	done
fi

# 3. Koan's include paths (build/headers.cmake: BUILD_HEADERS, PRIVATE_HEADERS,
# PUBLIC_HEADERS without headers/posix, which is the original libc and must not
# shadow glibc).
KOAN_INCLUDE_DIRS=(
	headers
	headers/build headers/build/config_headers headers/config
	headers/private headers/private/hwaccel headers/private/input
	headers/private/shared headers/private/storage
	headers/private/system headers/private/system/arch/x86
	headers/private/kernel/arch/x86 headers/private/libroot
	headers/os headers/os/app headers/os/drivers headers/os/kernel
	headers/os/support headers/os/storage headers/os/translation
	headers/os/config headers/os/arch/x86_64 headers/os/device
	headers/os/game headers/os/interface headers/os/locale
	headers/os/mail headers/os/media headers/os/midi headers/os/midi2
	headers/os/net headers/os/web headers/os/experimental
	headers/os/add-ons/input_server headers/os/add-ons/tracker
)
KOAN_FLAGS="-D__VOS__=1"
for d in "${KOAN_INCLUDE_DIRS[@]}"; do
	[[ -d "$KOAN_ROOT/$d" ]] && KOAN_FLAGS+=" -idirafter $KOAN_ROOT/$d"
done
KOAN_FLAGS+=" -include LinuxBuildCompatibility.h"

CMAKE_ARGS=(
	-S "$WEBKIT_SRC" -B "$WEBKIT_BUILD" -G Ninja
	-DPORT=Haiku
	-DCMAKE_BUILD_TYPE=Release
	-DCMAKE_C_COMPILER="$CC" -DCMAKE_CXX_COMPILER="$CXX"
	-DCMAKE_C_FLAGS="$KOAN_FLAGS"
	-DCMAKE_CXX_FLAGS="$KOAN_FLAGS"
	-DENABLE_WEBCORE=OFF
	-DENABLE_WEBKIT=OFF
	-DENABLE_WEBKIT_LEGACY=OFF
	-DENABLE_API_TESTS=OFF
	-DENABLE_LAYOUT_TESTS=OFF
	-DENABLE_TOOLS=OFF
	-DENABLE_WEB_RTC=OFF
	-DENABLE_MEDIA_STREAM=OFF
	-DSUMMIT_LTO_JAVASCRIPTCORE=OFF
)
[[ -n "${KOAN_LIB_DIR:-}" ]] && CMAKE_ARGS+=(-DBE_API_LINUX_LIBRARY_DIR="$KOAN_LIB_DIR")

cmake "${CMAKE_ARGS[@]}"

# 4. Build.
if [[ $BUILD == 1 ]]; then
	if [[ ${#TARGETS[@]} -eq 0 ]]; then
		# Every object of WTF, bmalloc and JavaScriptCore (no link step).
		mapfile -t TARGETS < <(ninja -C "$WEBKIT_BUILD" -t targets all \
			| sed -n 's/^\(Source\/\(WTF\|bmalloc\|JavaScriptCore\)\/[^:]*\.o\): .*/\1/p')
		echo "configure-webkit: ${#TARGETS[@]} objects"
	fi
	[[ "${TARGETS[*]}" == all ]] && TARGETS=()
	ninja -C "$WEBKIT_BUILD" -k 0 -j "$JOBS" "${TARGETS[@]}"
fi
