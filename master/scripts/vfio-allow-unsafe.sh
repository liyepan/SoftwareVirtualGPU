#!/usr/bin/env bash
# svgpu - let VFIO attach a device on a host without interrupt remapping.
#
#   sudo bash master/scripts/vfio-allow-unsafe.sh
#
# VFIO type1 refuses to attach a group when msi_device_has_isolated_msi() is
# false, which is the case for our software-IOMMU device (it has no MSI irq
# domain) on hosts without VT-d/AMD-Vi interrupt remapping:
#
#   vfio 0001:00:00.0: failed to setup container for group 33:
#   Failed to set iommu for container: Operation not permitted
#
# allow_unsafe_interrupts=1 relaxes that check.  It is a host-wide setting and
# weakens VFIO's MSI isolation hardening, so treat it as a dev-machine measure;
# enabling interrupt remapping in firmware is the clean alternative.
set -uo pipefail

if [ "$(id -u)" -ne 0 ]; then
	exec sudo -E bash "$0" "$@"
fi

PARAM=/sys/module/vfio_iommu_type1/parameters/allow_unsafe_interrupts
CONF=/etc/modprobe.d/svgpu-vfio-noiommu.conf

if [ ! -e "$PARAM" ]; then
	echo "vfio-allow-unsafe: vfio_iommu_type1 is not loaded, loading it"
	modprobe vfio_iommu_type1 || exit 1
fi

CUR="$(cat "$PARAM" 2>/dev/null || echo '?')"
echo "vfio-allow-unsafe: allow_unsafe_interrupts = $CUR"

if [ "$CUR" = "Y" ]; then
	echo "vfio-allow-unsafe: already enabled for this boot"
else
	if echo 1 > "$PARAM" 2>/dev/null; then
		echo "vfio-allow-unsafe: enabled for this boot"
	else
		echo "vfio-allow-unsafe: cannot write $PARAM (vfio_iommu_type1 built-in?)"
		exit 1
	fi
fi

if [ ! -f "$CONF" ]; then
	echo "options vfio_iommu_type1 allow_unsafe_interrupts=1" > "$CONF" &&
		echo "vfio-allow-unsafe: persisted in $CONF"
	echo "vfio-allow-unsafe: delete that file once the host has interrupt remapping"
fi
