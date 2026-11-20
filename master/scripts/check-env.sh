#!/usr/bin/env bash
# svgpu - check that this host can build and load the kernel module.
#
#   bash scripts/check-env.sh
#
# Prints PASS/FAIL for every requirement and exits non-zero if something
# needed for M0 is missing.
set -uo pipefail

FAIL=0
ok()   { printf '  [ ok ] %s\n' "$*"; }
bad()  { printf '  [fail] %s\n' "$*"; FAIL=$((FAIL + 1)); }
warn() { printf '  [warn] %s\n' "$*"; }

KREL="$(uname -r)"
KDIR="/lib/modules/$KREL/build"

echo "== system =="
echo "  kernel : $KREL"
echo "  arch   : $(uname -m)"
if [ -r /etc/os-release ]; then
	# shellcheck disable=SC1091
	. /etc/os-release
	echo "  distro : ${PRETTY_NAME:-unknown}"
fi
echo "  root   : $([ "$(id -u)" -eq 0 ] && echo yes || echo 'no (build is fine, load needs root)')"
echo

echo "== toolchain =="
for tool in gcc make ld insmod modprobe; do
	if command -v "$tool" >/dev/null 2>&1; then
		ok "$tool ($(command -v "$tool"))"
	else
		bad "$tool not found"
	fi
done
echo

echo "== kernel headers =="
if [ -r "$KDIR/Makefile" ]; then
	ok "build tree $KDIR"
else
	bad "no build tree at $KDIR  (dnf install kernel-devel kernel-headers)"
fi
echo

echo "== kernel config =="
CFG=""
if [ -r "/boot/config-$KREL" ]; then
	CFG="/boot/config-$KREL"
elif [ -r /proc/config.gz ]; then
	CFG="$(mktemp)"
	zcat /proc/config.gz > "$CFG"
fi

if [ -z "$CFG" ]; then
	warn "no kernel config found (need /boot/config-$KREL or /proc/config.gz) - skipping option checks"
else
	for opt in CONFIG_PCI CONFIG_PCI_DOMAINS CONFIG_IOMMU_SUPPORT CONFIG_IOMMU_API CONFIG_PCI_MSI CONFIG_VFIO CONFIG_VFIO_PCI; do
		if grep -qE "^$opt=y" "$CFG"; then
			ok "$opt=y"
		elif grep -qE "^$opt=m" "$CFG"; then
			ok "$opt=m"
		else
			bad "$opt is not enabled"
		fi
	done
fi
echo

echo "== module loading =="
if [ -r /sys/kernel/security/lockdown ]; then
	LOCKDOWN="$(cat /sys/kernel/security/lockdown)"
	case "$LOCKDOWN" in
	*"[none]"*) ok "lockdown: $LOCKDOWN" ;;
	*)          bad  "lockdown active: $LOCKDOWN  (unsigned modules are refused; sign with master/scripts/sign-module.sh or boot with lockdown=none)" ;;
	esac
fi

if command -v mokutil >/dev/null 2>&1; then
	SB="$(mokutil --sb-state 2>&1 | tr '\n' ' ')"
	case "$SB" in
	*"SecureBoot enabled"*) bad "Secure Boot enabled: svgpu.ko must be signed - run: sudo bash master/scripts/sign-module.sh (or disable Secure Boot for this test host)" ;;
	*)                      ok "Secure Boot: $SB" ;;
	esac
fi

if [ -f /proc/sys/kernel/modules_disabled ]; then
	if [ "$(cat /proc/sys/kernel/modules_disabled)" = "1" ]; then
		bad "kernel.modules_disabled=1"
	else
		ok "modules_disabled=0"
	fi
fi
echo

if [ "$FAIL" -eq 0 ]; then
	echo "check-env: all required checks passed"
	exit 0
fi

echo "check-env: $FAIL required check(s) failed"
exit 1
