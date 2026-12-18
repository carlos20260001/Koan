#!/bin/sh
# Copyright 2026, Koan contributors. All rights reserved.
# Distributed under the terms of the MIT License.
#
# build-ports.sh [APP...]
#
# Builds the air/OS applications in 3rdparty/airos-apps for Koan (all of
# the ones listed below when none is named). Run on the host, from the
# source tree, after `ninja` has built the kits in generated.amd64.
#
# The submodules stay at the commits airos-ci pins. For each application
# this takes a snapshot of that commit into
# generated.amd64/airos-ports/APP/src, a git repository of its own, and
# applies Koan's patches (build/scripts/airos-ports/patches/APP/*.patch, in
# order); a new pin or a changed patch makes a new snapshot. Then the build
# container compiles it (build-craft.sh) with the host's Rust toolchain
# (~/.rustup) and Cargo cache (~/.cargo).
#
# To change a patch: edit in generated.amd64/airos-ports/APP/src, then
# `git -C generated.amd64/airos-ports/APP/src diff > patches/APP/0001-....patch`
# (keeping its description at the top).
set -eu

cd "$(dirname "$0")/../../.."
B=${VOS_BUILD_DIR:-generated.amd64}

# APP BINARY
CRAFT_APPS="wordcraft WordCraft
deckcraft DeckCraft"

[ $# -gt 0 ] || set -- $(echo "$CRAFT_APPS" | awk '{print $1}')

binary_of()
{
	echo "$CRAFT_APPS" | awk -v app="$1" '$1 == app { print $2 }'
}

snapshot()
{
	app=$1
	dir=$(ls -d 3rdparty/airos-apps/*/"$app" 2>/dev/null | head -1)
	[ -n "$dir" ] && [ -e "$dir/.git" ] || {
		echo "build-ports: no 3rdparty/airos-apps/*/$app (git submodule update --init)" >&2
		exit 1
	}
	pin=$(git -C "$dir" rev-parse HEAD)
	patches=build/scripts/airos-ports/patches/$app
	work=$B/airos-ports/$app/src
	stamp="$pin $(cat "$patches"/*.patch 2>/dev/null | sha256sum | cut -d' ' -f1)"
	[ "$(cat "$work.stamp" 2>/dev/null)" = "$stamp" ] && return 0
	rm -rf "$work" "$work.stamp"
	mkdir -p "$work"
	git -C "$dir" archive "$pin" | tar -x -C "$work"
	# Its own repository: `git apply` takes the paths from here, and
	# `git diff` there shows the Koan changes.
	git -C "$work" init -q
	git -C "$work" add -A
	git -C "$work" -c user.name=koan -c user.email=koan@localhost \
		commit -q -m "airos-works/$app $pin"
	for patch in "$patches"/*.patch; do
		[ -f "$patch" ] || continue
		echo "build-ports: $app: $(basename "$patch")"
		git -C "$work" apply --whitespace=nowarn "$(pwd)/$patch"
	done
	echo "$stamp" > "$work.stamp"
}

for app in "$@"; do
	binary=$(binary_of "$app")
	[ -n "$binary" ] || { echo "build-ports: unknown application $app" >&2; exit 1; }
	snapshot "$app"
	./podman-compose run --rm \
		-v "$HOME/.cargo:/cargo" -v "$HOME/.rustup:/rustup:ro" \
		build sh build/scripts/airos-ports/build-craft.sh "$app" "$binary" \
		"/vitruvian/$B"
done
