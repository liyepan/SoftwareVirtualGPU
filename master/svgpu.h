/* SPDX-License-Identifier: GPL-2.0 */
/*
 * svgpu - software-defined PCIe GPU (host side)
 *
 * Shared definitions for the out-of-tree kernel module.  M0 keeps the
 * surface deliberately small: one virtual PCI host bridge, one display
 * class function, one software IOMMU group.
 */
#ifndef _SVGPU_H
#define _SVGPU_H

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/pci.h>
#include <linux/pci_regs.h>
#include <linux/platform_device.h>
#include <linux/property.h>
#include <linux/iommu.h>
#include <linux/ioport.h>
#include <linux/list.h>
#include <linux/lockdep.h>
#include <linux/mutex.h>
#include <linux/sizes.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/unaligned.h>
#include <linux/workqueue.h>
#include <linux/xarray.h>

#include "svgpu_compat.h"

#ifdef CONFIG_X86
#include <asm/pci.h>
#elif defined(CONFIG_ACPI)
#include <linux/pci-ecam.h>
#endif

/* Device identity.  Deliberately not a real vendor ID: the guest should see
 * an unknown display controller until the WDDM driver is installed.
 */
#define SVGPU_VENDOR_ID		0x5356
#define SVGPU_DEVICE_ID		0x0001
#define SVGPU_SUBSYS_VENDOR_ID	0x5356
#define SVGPU_SUBSYS_ID		0x0001
#define SVGPU_REVISION		0x01

/* BAR0: control/register window */
#define SVGPU_BAR0_SIZE		SZ_4K
#define SVGPU_MSIX_TABLE_OFFSET	0x800
#define SVGPU_MSIX_PBA_OFFSET	0x900
#define SVGPU_MSIX_VECTORS	8

/* Capability offsets inside config space */
#define SVGPU_CAP_MSIX		0x40
#define SVGPU_CAP_PCIE		0x50

/* Memory window handed to the PCI core for BAR assignment */
#define SVGPU_MEM_WINDOW_SIZE	SZ_64K

#define SVGPU_CFG_SIZE		0x1000
#define SVGPU_MAX_HOSTS		8

#define SVGPU_VERSION		"0.1.0-M0"

/* One emulated PCI function: a plain config space image */
struct svgpu_pci_func {
	u8 config[SVGPU_CFG_SIZE];
	bool present;
};

/* One virtual host bridge */
struct svgpu_host {
	struct list_head list;
	struct pci_host_bridge *bridge;
	struct platform_device *pdev;
#ifdef CONFIG_X86
	struct pci_sysdata sysdata;
#elif defined(CONFIG_ACPI)
	struct pci_config_window sysdata;
#endif
	struct resource bus_resource;
	struct resource mem_resource;
	struct svgpu_pci_func func;
	int domain_nr;
};

/* svgpu_main.c */
extern struct list_head svgpu_hosts;
extern struct mutex svgpu_hosts_lock;

/* svgpu_cfg.c */
extern struct pci_ops svgpu_pci_ops;
void svgpu_init_config_space(struct svgpu_pci_func *func, u32 class_code);

/* svgpu_iommu.c */
extern struct iommu_device svgpu_iommu_dev;
extern const struct iommu_ops svgpu_iommu_ops;
extern struct platform_device *svgpu_iommu_pdev;
int svgpu_iommu_setup(void);
void svgpu_iommu_teardown(void);
int svgpu_iommu_attach_devices(void);
int svgpu_iommu_replay(void);

#endif /* _SVGPU_H */
