#!/usr/bin/env bash
# svgpu - unload the module.
#
#   sudo bash scripts/unload.sh
set -uo pipefail

if [ "$(id -u)" -ne 0 ]; then
	exec sudo -E bash "$0" "$@"
fi

# If the device was handed to vfio-pci by a test, detach it first.
for sysdev in /sys/bus/pci/devices/*; do
	case "$(cat "$sysdev/vendor" 2>/dev/null)" in
	0x5356)
		if [ -L "$sysdev/driver" ] &&
		   [ "$(basename "$(readlink -f "$sysdev/driver")")" = "vfio-pci" ]; then
			echo "unload: detaching $(basename "$sysdev") from vfio-pci"
			echo "$(basename "$sysdev")" > /sys/bus/pci/drivers/vfio-pci/unbind 2>/dev/null || true
			echo "" > "$sysdev/driver_override" 2>/dev/null || true
		fi
		;;
	esac
done

if grep -q '^svgpu ' /proc/modules 2>/dev/null; then
	echo "unload: releasing the virtual devices"
	if [ -e /sys/module/svgpu/parameters/stop ]; then
		echo 1 2>/dev/null > /sys/module/svgpu/parameters/stop || true
	else
		for sysdev in /sys/bus/pci/devices/*; do
			[ "$(cat "$sysdev/vendor" 2>/dev/null)" = "0x5356" ] || continue
			echo "unload: removing $(basename "$sysdev") from the PCI bus"
			echo 1 2>/dev/null > "$sysdev/remove" || true
		done
	fi
	sleep 1
	echo "unload: rmmod svgpu"
	if ! rmmod svgpu; then
		echo "unload: rmmod failed - shut down any VM that owns the device first"
		echo "unload: (sudo virsh list --all)"
		exit 1
	fi
else
	echo "unload: svgpu is not loaded"
fi

dmesg | grep -i svgpu | tail -n 10
