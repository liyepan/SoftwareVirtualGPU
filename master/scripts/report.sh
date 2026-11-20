#!/usr/bin/env bash
# svgpu - collect everything needed for a bug report / remote debugging.
#
#   sudo bash scripts/report.sh
#
# Writes master/build/report-<timestamp>.txt and prints the path.
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TS="$(date +%Y%m%d-%H%M%S)"
OUT="$ROOT/build/report-$TS.txt"
mkdir -p "$ROOT/build"

run() { echo; echo "### $*"; "$@" 2>&1 || true; }

{
	echo "### svgpu report $TS"
	run uname -a
	run cat /etc/os-release

	echo
	echo "### lsmod (svgpu/vfio/iommu)"
	lsmod 2>/dev/null | grep -E 'svgpu|vfio|iommu' || true

	echo
	echo "### lspci -nn -d 5356:"
	lspci -D -nn -d 5356: 2>&1 || true

	DEV="$(lspci -D -d 5356: 2>/dev/null | awk '{print $1}' | head -n1)"
	if [ -n "$DEV" ]; then
		echo
		echo "### lspci -vv -s $DEV"
		lspci -D -s "$DEV" -vv 2>&1 || true

		echo
		echo "### sysfs $DEV"
		for f in vendor device class revision driver_override iommu_group; do
			printf '%s: ' "$f"
			if [ -L "/sys/bus/pci/devices/$DEV/$f" ]; then
				readlink -f "/sys/bus/pci/devices/$DEV/$f" 2>/dev/null ||
					echo "(n/a)"
			else
				cat "/sys/bus/pci/devices/$DEV/$f" 2>/dev/null ||
					echo "(n/a)"
			fi
		done
		echo "resources:"
		cat "/sys/bus/pci/devices/$DEV/resource" 2>/dev/null || true
	fi

	echo
	echo "### iommu groups"
	ls /sys/kernel/iommu_groups 2>/dev/null | head -n 40

	echo
	echo "### /proc/iomem (svgpu + pci)"
	grep -iE 'svgpu|pci' /proc/iomem 2>/dev/null | head -n 40

	echo
	echo "### dmesg (svgpu/pci/iommu)"
	dmesg 2>/dev/null | grep -iE 'svgpu|pci|iommu' | tail -n 120

	echo
	echo "### script output"
	bash "$ROOT/scripts/check-env.sh" 2>&1 || true
} > "$OUT" 2>&1

echo "report: $OUT"
echo "report: $(wc -l < "$OUT") lines - paste this file back"
