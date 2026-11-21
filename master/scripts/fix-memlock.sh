#!/usr/bin/env bash
# svgpu - raise the memory-lock limit used by the QEMU process.
#
#   sudo bash master/scripts/fix-memlock.sh
#
# A VM that has a VFIO device assigned must pin its whole guest RAM.  When the
# QEMU process hits RLIMIT_MEMLOCK, VFIO fails the DMA mapping and QEMU exits:
#
#   vfio_pin_pages_remote: RLIMIT_MEMLOCK (9663676416) exceeded
#
# This writes a systemd drop-in with LimitMEMLOCK=infinity for the libvirt
# daemon that spawns QEMU and restarts it.
#
# NOTE: restarting the daemon disconnects virt-manager and may disrupt VMs
# that are currently running, so stop them first.
set -uo pipefail

if [ "$(id -u)" -ne 0 ]; then
	exec sudo -E bash "$0" "$@"
fi

SVC=""
for candidate in virtqemud libvirtd; do
	if systemctl list-unit-files --type=service "$candidate.service" >/dev/null 2>&1 &&
	   systemctl is-enabled --quiet "$candidate.service" 2>/dev/null; then
		SVC="$candidate"
		break
	fi
done
if [ -z "$SVC" ]; then
	if systemctl is-active --quiet virtqemud.service; then
		SVC=virtqemud
	else
		SVC=libvirtd
	fi
fi

DIR="/etc/systemd/system/$SVC.service.d"
echo "fix-memlock: using $SVC (drop-in in $DIR/memlock.conf)"

mkdir -p "$DIR"
printf '[Service]\nLimitMEMLOCK=infinity\n' > "$DIR/memlock.conf"

systemctl daemon-reload || exit 1
systemctl restart "$SVC" || exit 1
sleep 1

echo "fix-memlock: $SVC restarted"
POS="$(pgrep -x qemu-system-x86_64 | head -n1)"
if [ -n "$POS" ]; then
	echo "fix-memlock: running QEMU limit:"
	grep -i 'max locked memory' "/proc/$POS/limits"
else
	echo "fix-memlock: no QEMU running; the next domain start picks it up"
	echo "fix-memlock: verify with:  grep -i memlock /proc/<qemu-pid>/limits"
fi
