#!/usr/bin/env bash
# svgpu - load the module and show what the host discovered.
#
#   sudo bash scripts/load.sh
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
MOD="$ROOT/svgpu.ko"

if [ "$(id -u)" -ne 0 ]; then
	exec sudo -E bash "$0" "$@"
fi

if [ ! -f "$MOD" ]; then
	echo "load: $MOD not found - run scripts/build.sh first"
	exit 1
fi

# Read /proc/modules directly: lsmod | grep -q would trip pipefail via SIGPIPE
if grep -q '^svgpu ' /proc/modules 2>/dev/null; then
	echo "load: svgpu already loaded, unloading first"
	if ! rmmod svgpu 2>/dev/null; then
		echo "load: module is referenced by the IOMMU core, releasing it"
		if [ -e /sys/module/svgpu/parameters/stop ]; then
			echo 1 2>/dev/null > /sys/module/svgpu/parameters/stop || true
		else
			# Builds without the stop knob: removing the PCI function makes
			# the IOMMU core drop its module reference.
			for d in /sys/bus/pci/devices/*; do
				[ "$(cat "$d/vendor" 2>/dev/null)" = "0x5356" ] || continue
				echo "load: removing $(basename "$d") from the PCI bus"
				echo 1 2>/dev/null > "$d/remove" || true
			done
		fi
		sleep 1
		if ! rmmod svgpu; then
			echo "load: rmmod still failed - a VM that owns the device is probably running."
			echo "load: shut it down first (virt-manager, or: sudo virsh shutdown <vm>)"
			echo "load: check with: sudo virsh list --all"
			exit 1
		fi
	fi
fi

echo "load: insmod $MOD"
if ! OUT="$(insmod "$MOD" 2>&1)"; then
	echo "load: insmod failed: $OUT"
	case "$OUT" in
	*"Key was rejected"*|*"rejected by service"*|*"unsigned module"*|*"Loading of unsigned module"*)
		echo
		echo "load: Secure Boot refuses the unsigned module."
		echo "load: sign it once (MOK), then load again:"
		echo "load:   sudo bash $ROOT/scripts/sign-module.sh"
		echo
		;;
	esac
	dmesg | tail -n 30
	exit 1
fi

sleep 1

echo
echo "== dmesg =="
dmesg | grep -i svgpu | tail -n 30

echo
echo "== lspci =="
lspci -D -nn -d 5356: 2>/dev/null || echo "(no device with vendor 5356 yet)"

DEV="$(lspci -D -d 5356: 2>/dev/null | awk '{print $1}' | head -n1)"
if [ -n "$DEV" ]; then
	echo
	echo "== $DEV =="
	lspci -D -s "$DEV" -vv 2>/dev/null | head -n 40
	echo
	echo "== sysfs =="
	ls -l "/sys/bus/pci/devices/$DEV/" 2>/dev/null | grep -E 'iommu_group|resource|driver|vendor|class' || true
	echo
	echo "== iommu group =="
	if [ -L "/sys/bus/pci/devices/$DEV/iommu_group" ]; then
		GRP="$(basename "$(readlink -f "/sys/bus/pci/devices/$DEV/iommu_group")")"
		echo "group $GRP: /sys/kernel/iommu_groups/$GRP"
		ls "/sys/kernel/iommu_groups/$GRP/devices/" 2>/dev/null
	else
		echo "(none)"
	fi
fi

echo
echo "load: done"
