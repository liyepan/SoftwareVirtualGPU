#!/usr/bin/env bash
# svgpu - verify milestone M0 acceptance criteria on the host.
#
#   sudo bash scripts/verify-m0.sh          # A1 + A3 (host visible + IOMMU group)
#   sudo bash scripts/verify-m0.sh --vfio   # additionally bind to vfio-pci (A2/A3 path)
#
# Exits non-zero if a required check fails.
set -uo pipefail

WANT_VFIO=0
[ "${1:-}" = "--vfio" ] && WANT_VFIO=1

if [ "$(id -u)" -ne 0 ]; then
	exec sudo -E bash "$0" "$@"
fi

PASS=0
FAIL=0
ok()  { printf '  [pass] %s\n' "$*"; PASS=$((PASS + 1)); }
bad() { printf '  [FAIL] %s\n' "$*"; FAIL=$((FAIL + 1)); }

echo "== module =="
if grep -q '^svgpu ' /proc/modules 2>/dev/null; then
	ok "svgpu module loaded"
else
	bad "svgpu module is not loaded (run scripts/load.sh)"
	echo
	echo "verify-m0: aborted"
	exit 1
fi

DEV="$(lspci -D -d 5356: 2>/dev/null | awk '{print $1}' | head -n1)"
SYSDEV="/sys/bus/pci/devices/${DEV}"

echo
echo "== A1: display controller with BAR and MSI-X =="
if [ -z "$DEV" ]; then
	bad "no PCI device with vendor 0x5356 found (lspci -D -nn -d 5356:)"
else
	ok "device $DEV present"

	IDLINE="$(lspci -D -n -s "$DEV" 2>/dev/null)"
	case "$IDLINE" in
	*" 0300: "*) ok "class code 030000 (display controller): $IDLINE" ;;
	*" 0300:"*)  ok "class code 030000 (display controller): $IDLINE" ;;
	*" 0380:"*)  ok "class code 038000 (other display controller): $IDLINE" ;;
	*)           bad "unexpected class: $IDLINE" ;;
	esac

	VV="$(lspci -D -s "$DEV" -vv 2>/dev/null)"
	echo "$VV" | grep -q 'MSI-X' && ok "MSI-X capability advertised" || bad "no MSI-X capability"
	echo "$VV" | grep -qE 'Region 0: .*\[size=' && ok "BAR0 present" || bad "no BAR0"

	echo
	echo "  ---- lspci -vv ----"
	echo "$VV" | sed -n '1,30p' | sed 's/^/  /'
	echo "  -------------------"
fi

echo
echo "== A3: IOMMU group =="
if [ -z "$DEV" ]; then
	bad "no device, cannot check IOMMU group"
else
	if [ -L "$SYSDEV/iommu_group" ]; then
		GRPLINK="$(readlink -f "$SYSDEV/iommu_group")"
		GRP="$(basename "$GRPLINK")"
		ok "IOMMU group $GRP ($GRPLINK)"
		if [ -e "/sys/kernel/iommu_groups/$GRP/devices/$DEV" ]; then
			ok "device is a member of group $GRP"
		else
			bad "device missing from /sys/kernel/iommu_groups/$GRP/devices"
		fi
	else
		bad "no iommu_group link on $DEV"
	fi

	if [ -r /proc/iomem ] && grep -q svgpu /proc/iomem; then
		ok "BAR region claimed in /proc/iomem"
	else
		echo "  [info] /proc/iomem has no svgpu entry (not required before vfio binds)"
	fi
fi

echo
echo "== A2/A3: vfio-pci path =="
if [ "$WANT_VFIO" -eq 1 ] && [ -n "$DEV" ]; then
	GRP="$(basename "$(readlink -f "$SYSDEV/iommu_group")")"
	if ! grep -q '^vfio_pci ' /proc/modules 2>/dev/null; then
		modprobe vfio-pci || bad "modprobe vfio-pci failed"
	fi

	# Make sure nothing else owns the device right now.
	if [ -e "$SYSDEV/driver" ]; then
		DRV="$(basename "$(readlink -f "$SYSDEV/driver")")"
		echo "  [info] currently bound to $DRV, unbinding"
		echo "$DEV" > "/sys/bus/pci/drivers/$DRV/unbind" 2>/dev/null || true
	fi

	echo "vfio-pci" > "$SYSDEV/driver_override"
	if echo "$DEV" > /sys/bus/pci/drivers_probe 2>/dev/null; then
		sleep 1
		if [ -L "$SYSDEV/driver" ] &&
		   [ "$(basename "$(readlink -f "$SYSDEV/driver")")" = "vfio-pci" ]; then
			ok "device bound to vfio-pci"
		else
			bad "device did not bind to vfio-pci"
		fi
		if [ -e "/dev/vfio/$GRP" ]; then
			ok "VFIO group device /dev/vfio/$GRP exists"
		else
			bad "no /dev/vfio/$GRP"
		fi
	else
		bad "drivers_probe failed"
	fi

	# Leave the device unbound again so the next test starts clean.
	echo "$DEV" > /sys/bus/pci/drivers/vfio-pci/unbind 2>/dev/null || true
	echo "" > "$SYSDEV/driver_override" 2>/dev/null || true
else
	echo "  [skip] rerun with --vfio to exercise the vfio-pci binding path"
fi

echo
echo "== VFIO interrupt isolation =="
VFIOP=/sys/module/vfio_iommu_type1/parameters/allow_unsafe_interrupts
if [ -r "$VFIOP" ]; then
	if [ "$(cat "$VFIOP")" = "Y" ]; then
		ok "allow_unsafe_interrupts=Y (VFIO will attach a device without isolated MSI)"
	else
		echo "  [warn] allow_unsafe_interrupts=$(cat "$VFIOP")"
		echo "         starting a VM with this device fails with"
		echo "         'Failed to set iommu for container: Operation not permitted'"
		echo "         unless the host has interrupt remapping."
		echo "         fix: sudo bash scripts/vfio-allow-unsafe.sh"
	fi
fi

echo
echo "== summary =="
echo "  pass: $PASS   fail: $FAIL"
[ "$FAIL" -eq 0 ] && echo "verify-m0: OK" || echo "verify-m0: FAILED"
[ "$FAIL" -eq 0 ]
