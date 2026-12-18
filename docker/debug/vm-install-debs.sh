#!/bin/sh
# Install freshly built debs into the running debug VM without rebuilding
# the ISO, then restart janus so the new servers are used.
#
#   docker/debug/vm-install-debs.sh [DEB_DIR]
#
# DEB_DIR defaults to generated.release (where build-debs.sh leaves them).
# Every VOS-*-Linux-*.deb there is offered; the guest installs the ones
# whose package it already has. The VOS packages depend on each other's
# exact version (and Break older ones), so they go in together with
# --auto-deconfigure; updating only some of them breaks apt in the guest.
#
# Needs the serial root shell from vm-shell.sh. The host serves DEB_DIR on
# 127.0.0.1:8765, which QEMU user networking exposes to the guest as
# 10.0.2.2:8765.
#
# Nothing here sleeps for a guessed time: the guest steps poll (session
# gone, app_server up) with hard limits, the host returns the moment the
# guest is done (vmctl.py run) and then waits for the display to hold
# still. VM_INSTALL_TIMEOUT (seconds, default 300) bounds the guest part.

set -eu

SRC_DIR=$(cd "$(dirname "$0")/../.." && pwd)
DEB_DIR=${1:-$SRC_DIR/generated.release}
VMCTL="python3 -I $(dirname "$0")/vmctl.py"
PORT=8765
TIMEOUT=${VM_INSTALL_TIMEOUT:-300}

debs=$(cd "$DEB_DIR" && ls VOS-*-Linux-*.deb 2>/dev/null || true)
[ -n "$debs" ] || { echo "error: no VOS-*-Linux-*.deb in $DEB_DIR" >&2; exit 1; }

python3 -I -m http.server "$PORT" --bind 127.0.0.1 --directory "$DEB_DIR" \
	>/dev/null 2>&1 &
HTTP_PID=$!
trap 'kill $HTTP_PID 2>/dev/null' EXIT
i=0
until python3 -I -c "import urllib.request; urllib.request.urlopen('http://127.0.0.1:$PORT/', timeout=1)" 2>/dev/null; do
	i=$((i + 1))
	[ "$i" -le 50 ] || { echo "error: HTTP server on $PORT did not start" >&2; exit 1; }
	sleep 0.1
done

fetch=""
for deb in $debs; do
	fetch="$fetch curl -fsS -O http://10.0.2.2:$PORT/$deb &&"
done

# Keep only debs whose package is installed in the guest.
select='sel=""; for d in *.deb; do dpkg -s "$(dpkg-deb -f $d Package)" >/dev/null 2>&1 && sel="$sel $d"; done; echo INSTALLING:$sel'

# Restart janus, then make sure no old session survives before starting
# it again: janus_session and its servers live in the user's logind
# session scope, not in janus.service's cgroup, so a janus that died
# without stopping its session (killed, crashed) leaves a second session
# holding DRM. Terminating the session users' logind sessions clears them.
# Wait (up to 10 s) for their processes to go before starting janus again,
# then (up to 30 s) for app_server to come up.
restart='systemctl stop janus.service; loginctl terminate-user vos_login 2>/dev/null; loginctl terminate-user vos-live 2>/dev/null; i=0; while pgrep -u vos_login,vos-live >/dev/null 2>&1 && [ $i -lt 50 ]; do sleep 0.2; i=$((i+1)); done; systemctl start janus.service; i=0; until pgrep app_server >/dev/null || [ $i -ge 150 ]; do sleep 0.2; i=$((i+1)); done'

$VMCTL run "mkdir -p /tmp/debs && cd /tmp/debs && rm -f *.deb &&$fetch true; $select; dpkg -i --auto-deconfigure \$sel > /tmp/dpkg.log 2>&1; echo DPKG_EXIT=\$?; tail -3 /tmp/dpkg.log; md5sum /system/servers/app_server; $restart; pgrep -a app_server || echo 'app_server is NOT running'; cd /" --timeout "$TIMEOUT" ||
	{ echo "error: guest install did not finish (exit $?)" >&2; exit 1; }
# Return once the greeter is drawn and holding still.
$VMCTL wait-screen stable --stable-for 1 --timeout 30 ||
	echo "warning: display still changing 30 s after the restart" >&2
