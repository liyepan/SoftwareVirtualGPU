#!/usr/bin/env bash
# svgpu - dump the kernel API surface the module depends on.
#
#   bash scripts/probe-kernel.sh
#
# The output goes to stdout (copy/paste it back) and to master/build/probe.txt.
# It is used to adapt svgpu.ko to the exact kernel that is installed here.
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
KREL="$(uname -r)"
KDIR="/lib/modules/$KREL/build"
INC="$KDIR/include"
OUT="$ROOT/build/probe.txt"

mkdir -p "$ROOT/build"
exec > >(tee "$OUT") 2>&1

echo "### svgpu kernel probe"
uname -a
echo
echo "### kernel version header"
sed -n '/#define LINUX_VERSION_CODE/p;/#define KERNEL_VERSION(/p' "$INC/generated/uapi/linux/version.h" 2>/dev/null
echo
echo "### uname -r: $KREL"
echo
echo "### config options"
CFG=""
[ -r "/boot/config-$KREL" ] && CFG="/boot/config-$KREL"
if [ -n "$CFG" ]; then
	grep -E '^CONFIG_(PCI|PCI_DOMAINS|IOMMU|VFIO|PCI_MSI)' "$CFG" | head -n 40
else
	echo "(no /boot/config-$KREL)"
fi
echo
echo "### struct iommu_ops"
sed -n '/^struct iommu_ops {/,/^};/p' "$INC/linux/iommu.h"
echo
echo "### struct iommu_device"
sed -n '/^struct iommu_device {/,/^};/p' "$INC/linux/iommu.h"
echo
echo "### struct iommu_domain_ops"
sed -n '/^struct iommu_domain_ops {/,/^};/p' "$INC/linux/iommu.h"
echo
echo "### iommu helper prototypes"
grep -nE 'iommu_device_sysfs_add|iommu_device_sysfs_remove|iommu_device_register\(|iommu_device_unregister\(|generic_device_group|iommu_group_alloc' "$INC/linux/iommu.h"
echo
echo "### struct pci_ops"
sed -n '/^struct pci_ops {/,/^};/p' "$INC/linux/pci.h"
echo
echo "### host bridge prototypes"
grep -nE 'pci_alloc_host_bridge|pci_free_host_bridge|pci_host_probe|pci_add_resource|pci_set_host_bridge_release|pci_stop_root_bus|pci_remove_root_bus' "$INC/linux/pci.h"
echo
echo "### struct pci_sysdata (x86)"
sed -n '/^struct pci_sysdata {/,/^};/p' "$KDIR/arch/x86/include/asm/pci.h" 2>/dev/null
echo
echo "### struct pci_host_bridge"
sed -n '/^struct pci_host_bridge {/,/^};/p' "$INC/linux/pci.h"
echo
echo "### probe done: $OUT"
