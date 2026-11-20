#!/usr/bin/env bash
# svgpu - build the kernel module.
#
#   bash scripts/build.sh
#
# Logs to master/build.log and prints the compiler errors in a paste-friendly
# form if the build fails.
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
LOG="$ROOT/build.log"
KREL="$(uname -r)"
KDIR="/lib/modules/$KREL/build"

cd "$ROOT" || exit 1

if [ ! -r "$KDIR/Makefile" ]; then
	echo "build: no kernel build tree at $KDIR"
	echo "build: install it with:  sudo dnf install kernel-devel-$KREL kernel-headers"
	exit 1
fi

make -C "$KDIR" M="$ROOT" clean >/dev/null 2>&1

echo "build: kernel $KREL"
make -C "$KDIR" M="$ROOT" modules 2>&1 | tee "$LOG"
rc=${PIPESTATUS[0]}

if [ "$rc" -ne 0 ]; then
	echo
	echo "build: FAILED (exit $rc)"
	echo "---- first errors ----"
	grep -nE 'error:|warning:' "$LOG" | head -n 40
	echo "----------------------"
	echo "build: full log in $LOG"
	exit "$rc"
fi

echo
echo "build: ok"
ls -l "$ROOT/svgpu.ko"
modinfo "$ROOT/svgpu.ko" 2>/dev/null | head -n 8
