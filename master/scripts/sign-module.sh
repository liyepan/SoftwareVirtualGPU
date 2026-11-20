#!/usr/bin/env bash
# svgpu - sign svgpu.ko so a Secure Boot host will load it.
#
#   sudo bash master/scripts/sign-module.sh
#
# First run generates a Machine Owner Key (MOK) in master/keys/ and tells you
# to enroll it once:
#
#   sudo mokutil --import master/keys/svgpu-mok.der
#   sudo reboot     # blue MokManager screen: Enroll MOK -> Continue -> password
#
# After the reboot run this script again; it signs svgpu.ko with the enrolled
# key and verifies the signature.
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
MOD="$ROOT/svgpu.ko"
KEYS="$ROOT/keys"
PRIV="$KEYS/svgpu-mok.key"
DER="$KEYS/svgpu-mok.der"
PEM="$KEYS/svgpu-mok.pem"
KREL="$(uname -r)"
SIGN_FILE="/usr/src/kernels/$KREL/scripts/sign-file"

if [ "$(id -u)" -ne 0 ]; then
	exec sudo -E bash "$0" "$@"
fi

if [ ! -f "$MOD" ]; then
	echo "sign: $MOD not found - run scripts/build.sh first"
	exit 1
fi

echo "sign: Secure Boot state"
if command -v mokutil >/dev/null 2>&1; then
	mokutil --sb-state 2>&1 | sed 's/^/  /'
else
	echo "  (mokutil not installed, cannot query)"
fi

mkdir -p "$KEYS"
chmod 700 "$KEYS"

if [ ! -f "$PRIV" ] || [ ! -f "$DER" ]; then
	echo "sign: generating MOK key pair in $KEYS"
	openssl req -new -x509 -newkey rsa:2048 -nodes -days 36500 \
		-subj "/CN=svgpu module signing/" \
		-keyout "$PRIV" -outform DER -out "$DER" || exit 1
	chmod 600 "$PRIV"
	openssl x509 -inform DER -in "$DER" -out "$PEM" 2>/dev/null || true
	echo "sign: key pair created"
fi

if command -v mokutil >/dev/null 2>&1; then
	if mokutil --test-key "$DER" 2>/dev/null | grep -qi 'already enrolled'; then
		echo "sign: MOK key is enrolled"
	else
		cat <<EOF

sign: the MOK key is NOT enrolled yet - enroll it once, then re-run this script:

  sudo mokutil --import $DER
  sudo reboot

  At the blue "MokManager" screen after reboot choose:
    Enroll MOK -> Continue -> Yes -> enter the password you just set -> reboot

  Then:
    sudo bash master/scripts/sign-module.sh

EOF
		exit 2
	fi
fi

echo "sign: signing $MOD"
if command -v kmodsign >/dev/null 2>&1; then
	KERNELVER="$KREL" kmodsign sha256 "$PRIV" "$DER" "$MOD" || exit 1
elif [ -x "$SIGN_FILE" ]; then
	"$SIGN_FILE" sha256 "$PRIV" "$DER" "$MOD" || exit 1
else
	echo "sign: no signer available."
	echo "sign: install one of:  sudo dnf install -y kmod   (provides kmodsign)"
	echo "sign:      or check  $SIGN_FILE"
	exit 1
fi

SIGLEN="$(modinfo -F signature "$MOD" 2>/dev/null | wc -c)"
if [ "$SIGLEN" -gt 1 ]; then
	echo "sign: ok, signature present ($SIGLEN hex chars)"
else
	echo "sign: FAILED - module still has no signature"
	exit 1
fi
echo "sign: now load it with:  sudo bash master/scripts/load.sh"
