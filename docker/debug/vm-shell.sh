#!/bin/sh
# Turn a VM booted by qemu-headless.sh into one with a root shell on the
# serial console: catch the GRUB menu, append systemd.debug_shell=ttyS0 to
# the default "Vitruvian Live" entry and boot it. Run right after starting
# qemu-headless.sh; returns once the shell prompt answers.
#
# Every step polls for what it waits on (vmctl.py --until/--idle) and gives
# up after a hard limit; VM_SHELL_TIMEOUT (seconds, default 240) bounds the
# boot to the prompt.

set -eu

VMCTL="python3 -I $(dirname "$0")/vmctl.py"
BOOT_TIMEOUT=${VM_SHELL_TIMEOUT:-240}

$VMCTL wait-up --timeout 30 ||
	{ echo "error: QEMU monitor not answering" >&2; exit 1; }
$VMCTL wait-serial 'highlighted entry' --timeout 120 >/dev/null ||
	{ echo "error: GRUB menu not seen" >&2; exit 1; }

# Each keystroke returns once GRUB has redrawn (the console went quiet).
$VMCTL send '\x1b[B\x1b[A' --idle 0.3 --timeout 3 >/dev/null  # stop the countdown
$VMCTL send 'e' --idle 0.5 --timeout 5 >/dev/null             # edit the entry
# Ctrl-N twice reaches the "linux" line, Ctrl-E its end.
$VMCTL send '\x0e\x0e\x05 systemd.debug_shell=ttyS0' --idle 0.3 --timeout 5 >/dev/null
$VMCTL send '\x18' --idle 0.3 --timeout 3 >/dev/null          # Ctrl-X boots

# Press Enter every 2 s until the debug shell prompts.
$VMCTL send '\r' --until 'root@' --resend 2 --timeout "$BOOT_TIMEOUT" >/dev/null ||
	{ echo "error: no root shell on serial" >&2; exit 1; }
echo "root shell ready on serial"
