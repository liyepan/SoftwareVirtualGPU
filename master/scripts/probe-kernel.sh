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
echo "### VFIO config"
if [ -n "$CFG" ]; then
	grep -E '^CONFIG_VFIO' "$CFG"
fi
echo
echo "### struct vfio_device_ops"
sed -n '/^struct vfio_device_ops {/,/^};/p' "$INC/linux/vfio.h"
echo
echo "### struct vfio_device (head)"
sed -n '/^struct vfio_device {/,/^};/p' "$INC/linux/vfio.h" | head -n 40
echo
echo "### vfio-pci-core prototypes"
grep -nE 'vfio_pci_core_(register_device|unregister_device|enable|finish_enable|read\b|write\b|mmap|ioctl|request|match|init_dev|release_dev|err_handlers)' "$INC/linux/vfio_pci_core.h"
echo
echo "### struct vfio_pci_core_device"
sed -n '/^struct vfio_pci_core_device {/,/^};/p' "$INC/linux/vfio_pci_core.h"
echo
echo "### vfio_alloc_device / vfio_put_device"
grep -nE 'vfio_alloc_device|vfio_put_device|vfio_iommufd_physical_bind|vfio_iommufd_physical_unbind' "$INC/linux/vfio.h"
echo
echo "### VFIO_REGION / IRQ helpers"
grep -nE 'VFIO_PCI_(BAR0|CONFIG)_REGION_INDEX|VFIO_PCI_OFFSET_TO_INDEX|VFIO_PCI_INDEX_TO_OFFSET|VFIO_REGION_INFO_FLAG_MMAP' "$INC/linux/vfio_pci_core.h" "$INC/uapi/linux/vfio.h" 2>/dev/null | head -n 20
echo
echo "### probe done: $OUT"
