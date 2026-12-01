#!/bin/sh
# Boot a VitruvianOS ISO headless for agent-driven debugging.
#
#   docker/debug/qemu-headless.sh [ISO]
#
# Default ISO: generated.release/output/vos-uefi.iso. Runs in the
# foreground until the VM powers off (start it in the background).
#
# The display's preferred mode is VOS_VM_XRES x VOS_VM_YRES (default
# 1280x800); e.g. VOS_VM_XRES=2560 VOS_VM_YRES=1440 for a 2K screen.
#
# In $VOS_DBG_DIR (default /tmp/vosdbg; keep it short, UNIX socket paths
# must stay under 108 bytes):
#   ser.sock    interactive serial console (docker/debug/vmctl.py send)
#   serial.log  everything the serial console printed
#   qmp.sock    QMP monitor (vmctl.py shot / hmp)
#
# VOS_VM_GPU=venus passes Vulkan to the host GPU (virtio-gpu Venus with blob
# resources, rendered through egl-headless): guest RAM becomes a shared memfd,
# as Venus maps it into host GPU allocations. Needs QEMU >= 9.2 and a
# virglrenderer with Venus. The default, none, is a 2D frame buffer.
#
# $VOS_VM_SHARED (default: shared/ in the source tree) is offered to the
# guest over virtio-9p as host_shared, which the image mounts at
# /mnt/host_shared, as with docker/run-qemu.sh.
#
# Differences from docker/run-qemu.sh: no display window, no audio, no
# host port forward, its own OVMF vars copy, so it can run next to a VM the
# user started with run-qemu.sh.

set -eu

SRC_DIR=$(cd "$(dirname "$0")/../.." && pwd)
ISO=${1:-$SRC_DIR/generated.release/output/vos-uefi.iso}
DBG_DIR=${VOS_DBG_DIR:-/tmp/vosdbg}
XRES=${VOS_VM_XRES:-1280}
GPU=${VOS_VM_GPU:-none}
YRES=${VOS_VM_YRES:-800}
SHARED=${VOS_VM_SHARED:-$SRC_DIR/shared}

[ -f "$ISO" ] || { echo "error: ISO not found: $ISO" >&2; exit 1; }
[ -f /usr/share/OVMF/OVMF_CODE_4M.fd ] || {
	echo "error: /usr/share/OVMF/OVMF_CODE_4M.fd not found (install ovmf)" >&2
	exit 1
}

mkdir -p "$DBG_DIR" "$SHARED"
cp -f /usr/share/OVMF/OVMF_VARS_4M.fd "$DBG_DIR/vars.fd"
rm -f "$DBG_DIR/serial.log" "$DBG_DIR/ser.sock" "$DBG_DIR/qmp.sock"

case "$GPU" in
	none)
		MEM_ARGS=""
		VGA_ARGS="-vga none -device virtio-vga,xres=$XRES,yres=$YRES,edid=on -display none"
		;;
	venus)
		MEM_ARGS="-object memory-backend-memfd,id=mem1,size=4G,share=on -machine memory-backend=mem1"
		VGA_ARGS="-vga none -device virtio-vga-gl,hostmem=4G,blob=true,venus=true,xres=$XRES,yres=$YRES,edid=on -display egl-headless,gl=on"
		;;
	*)
		echo "error: VOS_VM_GPU must be none or venus (got $GPU)" >&2
		exit 1
		;;
esac

# shellcheck disable=SC2086
exec qemu-system-x86_64 -m 4G -cpu host -smp 4 --enable-kvm $MEM_ARGS \
	-drive if=pflash,format=raw,readonly=on,file=/usr/share/OVMF/OVMF_CODE_4M.fd \
	-drive if=pflash,format=raw,file="$DBG_DIR/vars.fd" \
	-cdrom "$ISO" -boot order=dc \
	-netdev user,id=n0 -device virtio-net-pci,netdev=n0 \
	-virtfs local,path="$SHARED",mount_tag=host_shared,security_model=mapped-xattr,id=host_shared \
	$VGA_ARGS \
	-chardev socket,id=ser0,path="$DBG_DIR/ser.sock",server=on,wait=off,logfile="$DBG_DIR/serial.log" \
	-serial chardev:ser0 \
	-qmp unix:"$DBG_DIR/qmp.sock",server=on,wait=off
