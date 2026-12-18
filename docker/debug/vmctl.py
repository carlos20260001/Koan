#!/usr/bin/env python3
"""Drive a headless VitruvianOS VM started by qemu-headless.sh.

Serial console:
  vmctl.py send TEXT [SECONDS] [--until RE] [--idle S] [--resend S]
                                 type TEXT on the serial console and print
                                 what came back. Without --until/--idle it
                                 reads for SECONDS (default 2), a fixed
                                 wait: prefer the options below.
      --until RE                 return as soon as the output matches RE;
                                 SECONDS (or --timeout) is the hard limit
                                 and a miss exits 3
      --idle S                   return once the console was quiet S
                                 seconds (after at least one byte, or S
                                 seconds of silence from the start)
      --resend S                 with --until: type TEXT again every S
                                 seconds while waiting (e.g. '\\r' until a
                                 prompt answers)
  vmctl.py run CMD [--timeout S] run CMD in the serial root shell, return
                                 the moment it finishes, print its output
                                 and exit with its status (3 on timeout,
                                 after sending Ctrl-C to free the shell)
  vmctl.py wait-serial RE [--new]
                                 poll serial.log until RE appears; --new
                                 ignores what was logged before the call

Display and input:
  vmctl.py shot FILE.png         QMP screendump of the guest display
                                 (FILE.ppm: PPM, usable as a --ref)
  vmctl.py hmp "COMMAND"         HMP monitor command (e.g. "sendkey ret",
                                 "info status", "quit")
  vmctl.py move X Y              put the pointer at screen pixel X,Y
  vmctl.py click X Y [BUTTON]    move there and click (left, right, middle)
  vmctl.py drag X1 Y1 X2 Y2 [KEY...]
                                 left-drag, holding QEMU qcodes (e.g.
                                 meta_l, the Option key for Stack & Tile)
  vmctl.py key QCODE...          press the qcodes together (a chord) and
                                 release them (e.g. key ctrl q; QEMU's
                                 left modifiers are ctrl, alt, shift and
                                 meta_l)
  vmctl.py wait-screen MODE      poll the display: change (differs from the
                                 frame at the call), stable (no change for
                                 --stable-for), settle (change, then
                                 stable) or match (--region looks like
                                 the same region of --ref REF.ppm)
  vmctl.py wait-up               poll QMP until the VM answers and runs

shot, hmp, move, click, drag and key take --wait MODE (none, change,
stable, settle, match; default none): the display is polled after the
action until MODE holds, so the next step starts as soon as the guest
reacted instead of after a guessed sleep. change and settle compare
against the frame taken just before the action. shot waits first and
takes only stable or match.

settle only knows the screen stopped moving, not that it reached the
state you want: a transition with a pause in it (greeter gone, desktop
not drawn yet) settles early. When the end state is known, wait for it:
match against a reference (shot once with FILE.ppm, then --wait match
--ref FILE.ppm --region ...), wait-serial, or run with a shell loop.
The guest draws the pointer into the frame: move it out of the region
(e.g. to a corner) before taking a reference and before matching.

Wait options (all commands that wait):
  --timeout S       hard limit per wait (default 10; run: 60); a miss
                    prints why on stderr and exits 3
  --interval S      poll interval (default 0.1)
  --region X,Y,W,H  only watch this part of the screen (skip clocks,
                    carets and other things that change on their own)
  --noise PX        ignore changes whose bounding box covers at most PX
                    pixels (default 48: a blinking text caret)
  --stable-for S    how long the screen must hold still (default 0.4)
  --ref REF.ppm     reference frame for match
  --retries N       on a timeout, repeat the action and wait again, up to
                    N times (default 0; only for actions that are safe to
                    repeat)

Exit status: 0 done, 2 usage error, 3 a wait timed out. Every wait is
logged with its duration to $VOS_DBG_DIR/vmctl.log, and to stderr unless
VOS_DBG_QUIET=1; one that used more than half its timeout is flagged
"slow".

The guest's QEMU mouse is a VMware VMMouse, an absolute device: HMP
mouse_move (relative) does not move it, so move/click send absolute QMP
input events scaled from $VOS_DBG_SCREEN (default 1280x800).

TEXT understands \\r (Enter), \\n, \\t, \\\\ and \\xHH (e.g. \\x1b for Esc,
\\x05 for Ctrl-E). Everything else is sent literally, so shell code such as
"$@" needs no extra escaping. ANSI escape sequences are stripped from the
printed output.

Connecting to the sockets is retried a few times
($VOS_DBG_CONNECT_RETRIES, default 5) so a busy or just-started QEMU does
not fail a step. The sockets live in $VOS_DBG_DIR (default /tmp/vosdbg).
"""

import argparse
import json
import os
import re
import secrets
import socket
import sys
import time

DBG_DIR = os.environ.get("VOS_DBG_DIR", "/tmp/vosdbg")
SERIAL_SOCK = os.path.join(DBG_DIR, "ser.sock")
SERIAL_LOG = os.path.join(DBG_DIR, "serial.log")
QMP_SOCK = os.path.join(DBG_DIR, "qmp.sock")
LOG_FILE = os.path.join(DBG_DIR, "vmctl.log")
POLL_FRAME = os.path.join(DBG_DIR, "poll.ppm")
CONNECT_RETRIES = int(os.environ.get("VOS_DBG_CONNECT_RETRIES", "5"))

EXIT_TIMEOUT = 3

_ESCAPES = {"r": "\r", "n": "\n", "t": "\t", "\\": "\\"}
_ANSI = re.compile(rb"\x1b\[[0-9;?=]*[A-Za-z]")


class WaitTimeout(Exception):
    pass


def log(message, echo=True):
    line = "%s %s" % (time.strftime("%H:%M:%S"), message)
    try:
        with open(LOG_FILE, "a") as f:
            f.write(line + "\n")
    except OSError:
        pass
    if echo and os.environ.get("VOS_DBG_QUIET") != "1":
        print("vmctl: " + message, file=sys.stderr)


def report(what, started, timeout, detail=""):
    took = time.monotonic() - started
    slow = " slow" if took > timeout / 2 else ""
    log("%s: %.2fs of %gs%s%s" % (what, took, timeout, slow,
        (", " + detail) if detail else ""))


def short(text, limit=70):
    """A command for the log: long ones cut in the middle."""
    text = repr(text)
    if len(text) <= limit:
        return text
    return text[:limit // 2 - 2] + " .. " + text[-(limit // 2 - 2):]


def unescape(text):
    out = []
    i = 0
    while i < len(text):
        c = text[i]
        if c == "\\" and i + 1 < len(text):
            nxt = text[i + 1]
            if nxt in _ESCAPES:
                out.append(_ESCAPES[nxt])
                i += 2
                continue
            if nxt == "x" and re.fullmatch(r"[0-9a-fA-F]{2}", text[i + 2:i + 4]):
                out.append(chr(int(text[i + 2:i + 4], 16)))
                i += 4
                continue
        out.append(c)
        i += 1
    return "".join(out).encode("latin-1")


def clean(data):
    return _ANSI.sub(b"", data).decode("utf-8", "replace")


def connect(path):
    """Connect to a QEMU UNIX socket, retrying transient failures."""
    delay = 0.1
    for attempt in range(CONNECT_RETRIES + 1):
        s = socket.socket(socket.AF_UNIX)
        try:
            s.connect(path)
            return s
        except OSError as e:
            s.close()
            if attempt == CONNECT_RETRIES:
                raise
            log("connect %s: %s, retry %d/%d" % (os.path.basename(path), e,
                attempt + 1, CONNECT_RETRIES))
            time.sleep(delay)
            delay = min(delay * 2, 2.0)


# ---- serial ---------------------------------------------------------------

def _type(s, data):
    for byte in data:
        # The guest console drops characters when flooded.
        s.send(bytes([byte]))
        time.sleep(0.01)


def serial_exchange(text, seconds=2.0, until=None, idle=None, resend=None,
        interval=0.1):
    """Type text and read the console. Returns (output, match).

    With until, returns on the first match and raises WaitTimeout after
    seconds; with idle, returns once nothing arrived for idle seconds;
    otherwise reads for exactly seconds."""
    data = unescape(text)
    pattern = re.compile(until.encode("utf-8")) if until else None
    s = connect(SERIAL_SOCK)
    s.settimeout(min(interval, 0.3))
    started = time.monotonic()
    out = b""
    try:
        _type(s, data)
        last_byte = time.monotonic()
        last_send = last_byte
        while True:
            now = time.monotonic()
            if pattern:
                m = pattern.search(_ANSI.sub(b"", out))
                if m:
                    return out, m
                if now - started >= seconds:
                    raise WaitTimeout("no match for %r in %gs; last output: %r"
                        % (until, seconds, clean(out)[-200:]))
                if resend and now - last_send >= resend:
                    _type(s, data)
                    last_send = time.monotonic()
            elif idle is not None:
                if now - last_byte >= idle or now - started >= seconds:
                    return out, None
            elif now - started >= seconds:
                return out, None
            try:
                chunk = s.recv(65536)
                if chunk:
                    out += chunk
                    last_byte = time.monotonic()
            except socket.timeout:
                pass
    finally:
        s.close()


def cmd_send(a):
    timeout = a.timeout if a.timeout is not None else (
        a.seconds if a.seconds is not None else (10.0 if a.until else 2.0))
    started = time.monotonic()
    try:
        out, m = serial_exchange(a.text, timeout, a.until, a.idle, a.resend,
            a.interval)
    except WaitTimeout as e:
        log("send %s: %s" % (short(a.text), e))
        return EXIT_TIMEOUT
    if a.until:
        report("send %s until %r" % (short(a.text), a.until), started, timeout)
    elif a.idle is not None:
        report("send %s idle %.1fs" % (short(a.text), a.idle), started, timeout)
    print(clean(out))
    return 0


def cmd_run(a):
    token = secrets.token_hex(4)
    # The guest echoes what we type; the quotes split the marker there, so
    # only the echo command's output matches.
    marker = '"__VMCTL_%s""_$?__"' % token
    pattern = r"__VMCTL_%s_(\d+)__" % token
    text = "{ %s\n}; echo %s\r" % (a.command, marker)
    started = time.monotonic()
    try:
        out, m = serial_exchange(text, a.timeout, pattern,
            interval=a.interval)
    except WaitTimeout as e:
        log("run %s: %s; sent Ctrl-C" % (short(a.command), e))
        # Free the shell for the next step instead of leaving it busy.
        serial_exchange("\\x03", 0.3, idle=0.2)
        return EXIT_TIMEOUT
    status = int(m.group(1))
    report("run %s exit %d" % (short(a.command), status), started, a.timeout)
    body = clean(out)
    body = body[:body.rfind("__VMCTL_%s_" % token)]
    # Drop the echoed command line(s) up to the echo of the marker.
    echo_end = body.find('"__VMCTL_%s""' % token)
    if echo_end >= 0:
        nl = body.find("\n", echo_end)
        body = body[nl + 1:] if nl >= 0 else ""
    sys.stdout.write(body.replace("\r\n", "\n"))
    return status


def cmd_wait_serial(a):
    pattern = re.compile(a.regex.encode("utf-8"))
    start_at = 0
    if a.new:
        try:
            start_at = os.path.getsize(SERIAL_LOG)
        except OSError:
            pass
    started = time.monotonic()
    while True:
        try:
            with open(SERIAL_LOG, "rb") as f:
                f.seek(start_at)
                m = pattern.search(_ANSI.sub(b"", f.read()))
        except OSError:
            m = None
        if m:
            report("wait-serial %r" % a.regex, started, a.timeout)
            print(clean(m.group(0)))
            return 0
        if time.monotonic() - started >= a.timeout:
            log("wait-serial %r: not seen in %gs" % (a.regex, a.timeout))
            return EXIT_TIMEOUT
        time.sleep(a.interval)


# ---- QMP ------------------------------------------------------------------

def qmp(command, **arguments):
    s = connect(QMP_SOCK)
    f = s.makefile("rw")

    def reply():
        while True:
            line = f.readline()
            if not line:
                raise ConnectionError("QMP closed the connection")
            msg = json.loads(line)
            if "event" not in msg:
                return msg

    try:
        reply()  # greeting
        for cmd, args in (("qmp_capabilities", {}), (command, arguments)):
            req = {"execute": cmd}
            if args:
                req["arguments"] = args
            f.write(json.dumps(req) + "\n")
            f.flush()
            result = reply()
    finally:
        s.close()
    return result


def cmd_wait_up(a):
    started = time.monotonic()
    while True:
        try:
            status = qmp("query-status").get("return", {}).get("status")
        except (OSError, ValueError):
            status = None
        if status == "running":
            report("wait-up", started, a.timeout)
            return 0
        if time.monotonic() - started >= a.timeout:
            log("wait-up: VM not running after %gs (status %s)"
                % (a.timeout, status))
            return EXIT_TIMEOUT
        time.sleep(a.interval)


# ---- display polling --------------------------------------------------------

class Frame:
    def __init__(self, width, height, pixels):
        self.width, self.height, self.pixels = width, height, pixels


def grab():
    """Screendump to a PPM (no image library needed) and read it back."""
    result = qmp("screendump", filename=os.path.abspath(POLL_FRAME),
        format="ppm")
    if "error" in result:
        raise OSError(result["error"].get("desc", "screendump failed"))
    return read_ppm(POLL_FRAME)


def read_ppm(path):
    with open(path, "rb") as f:
        data = f.read()
    fields = []
    pos = 0
    while len(fields) < 4:
        m = re.compile(rb"\s*(#[^\n]*\n\s*)*(\S+)").match(data, pos)
        fields.append(m.group(2))
        pos = m.end()
    if fields[0] != b"P6" or fields[3] != b"255":
        raise OSError("%s: not a binary PPM (take it with shot FILE.ppm)"
            % path)
    w, h = int(fields[1]), int(fields[2])
    return Frame(w, h, data[pos + 1:pos + 1 + w * h * 3])


def _first_diff(a, b):
    lo, hi = 0, len(a)
    while hi - lo > 1:
        mid = (lo + hi) // 2
        if a[lo:mid] != b[lo:mid]:
            hi = mid
        else:
            lo = mid
    return lo


def _last_diff(a, b):
    lo, hi = 0, len(a)
    while hi - lo > 1:
        mid = (lo + hi) // 2
        if a[mid:hi] != b[mid:hi]:
            lo = mid
        else:
            hi = mid
    return lo


def diff_box(old, new, region):
    """Bounding box (x, y, w, h) of what changed inside region, or None."""
    if (old.width, old.height) != (new.width, new.height):
        return (0, 0, new.width, new.height)  # mode switch
    rx, ry, rw, rh = region or (0, 0, new.width, new.height)
    rx, ry = max(rx, 0), max(ry, 0)
    rw, rh = min(rw, new.width - rx), min(rh, new.height - ry)
    stride = new.width * 3
    x0 = y0 = None
    x1 = y1 = -1
    for y in range(ry, ry + rh):
        start = y * stride + rx * 3
        a = old.pixels[start:start + rw * 3]
        b = new.pixels[start:start + rw * 3]
        if a == b:
            continue
        lx = rx + _first_diff(a, b) // 3
        hx = rx + _last_diff(a, b) // 3
        x0 = lx if x0 is None else min(x0, lx)
        x1 = max(x1, hx)
        y0 = y if y0 is None else y0
        y1 = y
    if x0 is None:
        return None
    return (x0, y0, x1 - x0 + 1, y1 - y0 + 1)


def _changed(old, new, opts):
    box = diff_box(old, new, opts.region)
    if box and box[2] * box[3] > opts.noise:
        return box
    return None


def wait_screen(mode, opts, baseline=None, what="wait-screen"):
    """Poll until mode holds; raise WaitTimeout otherwise."""
    started = time.monotonic()
    deadline = started + opts.timeout
    polls = 0
    detail = []
    if mode == "match":
        ref = read_ppm(opts.ref)
        while True:
            cur = grab()
            polls += 1
            box = _changed(ref, cur, opts)
            if not box:
                break
            if time.monotonic() >= deadline:
                raise WaitTimeout("%s match %s: no match in %gs (%d polls), "
                    "last difference at %d,%d %dx%d" % ((what, opts.ref,
                    opts.timeout, polls) + box))
            time.sleep(opts.interval)
        report("%s match %s" % (what, opts.ref), started, opts.timeout,
            "%d polls" % polls)
        return
    prev = baseline if baseline is not None else grab()
    need_change = mode in ("change", "settle")
    still_since = time.monotonic()
    while True:
        if time.monotonic() >= deadline:
            raise WaitTimeout("%s %s: no %s in %gs (%d polls)%s" % (what,
                mode, "change" if need_change else "stable screen",
                opts.timeout, polls, ", " + ", ".join(detail) if detail else ""))
        time.sleep(opts.interval)
        cur = grab()
        polls += 1
        box = _changed(prev, cur, opts)
        if need_change:
            if box:
                detail.append("changed after %.2fs at %d,%d %dx%d"
                    % ((time.monotonic() - started,) + box))
                if mode == "change":
                    break
                need_change = False
                still_since = time.monotonic()
                prev = cur
            continue
        if box:
            still_since = time.monotonic()
            prev = cur
        elif time.monotonic() - still_since >= opts.stable_for:
            detail.append("stable after %.2fs" % (time.monotonic() - started))
            break
    report("%s %s" % (what, mode), started, opts.timeout,
        "%s, %d polls" % (", ".join(detail), polls))


def with_wait(what, action, opts, allowed=("none", "change", "stable",
        "settle", "match")):
    """Run action, then wait for opts.wait; retry on timeout."""
    mode = opts.wait
    if mode not in allowed:
        sys.exit("%s takes --wait %s" % (what, " or ".join(allowed)))
    if mode == "match" and not opts.ref:
        sys.exit("--wait match needs --ref REF.ppm")
    for attempt in range(opts.retries + 1):
        baseline = grab() if mode in ("change", "settle") else None
        result = action()
        if mode == "none":
            return result
        try:
            wait_screen(mode, opts, baseline, what)
            return result
        except WaitTimeout as e:
            if attempt == opts.retries:
                raise
            log("%s; retry %d/%d" % (e, attempt + 1, opts.retries))


# ---- input ------------------------------------------------------------------

class QmpError(Exception):
    pass


def send_input(events):
    """input-send-event; a rejected event (e.g. an unknown qcode such as
    ctrl_l: QEMU says ctrl, ctrl_r, alt, alt_r, shift, shift_r) is an
    error, not a silent no-op."""
    result = qmp("input-send-event", events=events)
    if "error" in result:
        raise QmpError(result["error"].get("desc", "input-send-event failed"))
    return result


def _abs_events(x, y):
    w, h = (int(v) for v in os.environ.get("VOS_DBG_SCREEN",
        "1280x800").split("x"))
    return [
        {"type": "abs", "data": {"axis": "x", "value": int(x * 32767 / (w - 1))}},
        {"type": "abs", "data": {"axis": "y", "value": int(y * 32767 / (h - 1))}},
    ]


def move(x, y):
    return send_input(_abs_events(x, y))


def _button(button, down):
    send_input([{"type": "btn", "data": {"button": button, "down": down}}])


def click(x, y, button="left"):
    # Input pacing, not a wait for the guest: QEMU's VMMouse delivers each
    # state, and the guest needs to see them as separate events.
    move(x, y)
    time.sleep(0.1)
    for down in (True, False):
        _button(button, down)
        time.sleep(0.1)


def _key(qcode, down):
    send_input([{"type": "key", "data": {"down": down,
        "key": {"type": "qcode", "data": qcode}}}])


def chord(keys):
    # Same pacing as HMP sendkey (100 ms hold): shorter chords get lost.
    for k in keys:
        _key(k, True)
        time.sleep(0.02)
    time.sleep(0.1)
    for k in reversed(keys):
        _key(k, False)
        time.sleep(0.02)


def drag(x1, y1, x2, y2, keys=(), hold=1.0):
    for k in keys:
        _key(k, True)
    move(x1, y1)
    time.sleep(hold)  # app_server picks up input lazily under load
    _button("left", True)
    # Small steps, like a real mouse: Stack & Tile reads the previous
    # event's position while the window already follows the new one, so
    # big jumps leave the probe outside the dragged title bar.
    steps = max(12, int(max(abs(x2 - x1), abs(y2 - y1)) / 4))
    for i in range(1, steps + 1):
        time.sleep(0.02)
        move(x1 + (x2 - x1) * i // steps, y1 + (y2 - y1) * i // steps)
    time.sleep(0.5)
    _button("left", False)
    for k in keys:
        _key(k, False)


def cmd_shot(a):
    def action():
        result = qmp("screendump", filename=os.path.abspath(a.file),
            format="ppm" if a.file.endswith(".ppm") else "png")
        if "error" in result:
            sys.exit(result["error"].get("desc", "screendump failed"))
    if a.wait in ("stable", "match"):
        # Wait first, then take the picture of the settled screen.
        wait_screen(a.wait, a, what="shot")
        a.wait = "none"
    with_wait("shot", action, a, allowed=("none",))
    return 0


def cmd_hmp(a):
    def action():
        return qmp("human-monitor-command", **{"command-line": a.command})
    result = with_wait("hmp %r" % a.command, action, a)
    print(result.get("return", result))
    return 0


def cmd_move(a):
    with_wait("move %d,%d" % (a.x, a.y), lambda: move(a.x, a.y), a)
    return 0


def cmd_click(a):
    with_wait("click %d,%d %s" % (a.x, a.y, a.button),
        lambda: click(a.x, a.y, a.button), a)
    return 0


def cmd_drag(a):
    with_wait("drag %d,%d-%d,%d" % (a.x1, a.y1, a.x2, a.y2),
        lambda: drag(a.x1, a.y1, a.x2, a.y2, a.keys, a.hold), a)
    return 0


def cmd_key(a):
    with_wait("key %s" % "+".join(a.qcodes), lambda: chord(a.qcodes), a)
    return 0


def cmd_wait_screen(a):
    if a.mode == "match" and not a.ref:
        sys.exit("wait-screen match needs --ref REF.ppm")
    wait_screen(a.mode, a)
    return 0


# ---- command line -------------------------------------------------------------

def _region(text):
    try:
        parts = [int(v) for v in text.split(",")]
    except ValueError:
        parts = []
    if len(parts) != 4 or parts[2] <= 0 or parts[3] <= 0:
        raise argparse.ArgumentTypeError("expected X,Y,W,H")
    return tuple(parts)


class _Parser(argparse.ArgumentParser):
    def error(self, message):
        sys.stderr.write("%s\n\n%s" % (message, __doc__))
        sys.exit(2)


def build_parser():
    p = _Parser(add_help=False)
    sub = p.add_subparsers(dest="cmd", parser_class=_Parser)

    def waits(sp, timeout=10.0, action=True):
        sp.add_argument("--timeout", type=float, default=timeout)
        sp.add_argument("--interval", type=float, default=0.1)
        if action:
            sp.add_argument("--wait", default="none",
                choices=("none", "change", "stable", "settle", "match"))
            sp.add_argument("--retries", type=int, default=0)
        sp.add_argument("--region", type=_region)
        sp.add_argument("--noise", type=int, default=48)
        sp.add_argument("--stable-for", type=float, default=0.4)
        sp.add_argument("--ref")
        return sp

    s = sub.add_parser("send")
    s.add_argument("text")
    s.add_argument("seconds", type=float, nargs="?")
    s.add_argument("--until")
    s.add_argument("--idle", type=float)
    s.add_argument("--resend", type=float)
    s.add_argument("--timeout", type=float)
    s.add_argument("--interval", type=float, default=0.1)
    s.set_defaults(func=cmd_send)

    s = sub.add_parser("run")
    s.add_argument("command")
    s.add_argument("--timeout", type=float, default=60.0)
    s.add_argument("--interval", type=float, default=0.1)
    s.set_defaults(func=cmd_run)

    s = sub.add_parser("wait-serial")
    s.add_argument("regex")
    s.add_argument("--new", action="store_true")
    s.add_argument("--timeout", type=float, default=10.0)
    s.add_argument("--interval", type=float, default=0.2)
    s.set_defaults(func=cmd_wait_serial)

    s = sub.add_parser("wait-up")
    s.add_argument("--timeout", type=float, default=30.0)
    s.add_argument("--interval", type=float, default=0.2)
    s.set_defaults(func=cmd_wait_up)

    s = waits(sub.add_parser("wait-screen"), action=False)
    s.add_argument("mode", choices=("change", "stable", "settle", "match"))
    s.set_defaults(func=cmd_wait_screen)

    s = waits(sub.add_parser("shot"))
    s.add_argument("file")
    s.set_defaults(func=cmd_shot)

    s = waits(sub.add_parser("hmp"))
    s.add_argument("command")
    s.set_defaults(func=cmd_hmp)

    s = waits(sub.add_parser("move"))
    s.add_argument("x", type=int)
    s.add_argument("y", type=int)
    s.set_defaults(func=cmd_move)

    s = waits(sub.add_parser("click"))
    s.add_argument("x", type=int)
    s.add_argument("y", type=int)
    s.add_argument("button", nargs="?", default="left",
        choices=("left", "right", "middle"))
    s.set_defaults(func=cmd_click)

    s = waits(sub.add_parser("drag"))
    for n in ("x1", "y1", "x2", "y2"):
        s.add_argument(n, type=int)
    s.add_argument("keys", nargs="*")
    s.add_argument("--hold", type=float, default=1.0,
        help="pause between reaching X1,Y1 and pressing the button")
    s.set_defaults(func=cmd_drag)

    s = waits(sub.add_parser("key"))
    s.add_argument("qcodes", nargs="+")
    s.set_defaults(func=cmd_key)
    return p


def main(argv):
    if not argv or argv[0] in ("-h", "--help", "help"):
        sys.exit(__doc__)
    a = build_parser().parse_args(argv)
    if not getattr(a, "func", None):
        sys.exit(__doc__)
    try:
        return a.func(a)
    except WaitTimeout as e:
        log(str(e))
        return EXIT_TIMEOUT
    except QmpError as e:
        sys.exit("vmctl: QMP: %s" % e)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
