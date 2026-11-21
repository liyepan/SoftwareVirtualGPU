// SPDX-License-Identifier: GPL-2.0
/*
 * svgpu - PCI config space emulation for the virtual display function.
 *
 * The PCI core only ever sees this in-memory image, reached through our
 * pci_ops.  Everything the guest enumerates later (class, BARs, MSI-X) comes
 * from here.  BAR sizing writes are answered locally, exactly like a real
 * device would.
 */

#include "svgpu.h"

struct svgpu_bar_desc {
	u16 offset;
	u64 size;
	u32 flags;
	bool is_64;
};

static const struct svgpu_bar_desc svgpu_bars[] = {
	{
		.offset = PCI_BASE_ADDRESS_0,
		.size = SVGPU_BAR0_SIZE,
		.flags = PCI_BASE_ADDRESS_MEM_TYPE_64,
		.is_64 = true,
	},
};

/* Little endian config space accessors */

static u16 cfg_read16(const u8 *cfg, int where)
{
	return get_unaligned_le16(cfg + where);
}

static u32 cfg_read32(const u8 *cfg, int where)
{
	return get_unaligned_le32(cfg + where);
}

static void cfg_write16(u8 *cfg, int where, u16 val)
{
	put_unaligned_le16(val, cfg + where);
}

static void cfg_write32(u8 *cfg, int where, u32 val)
{
	put_unaligned_le32(val, cfg + where);
}

/* Read-only regions of the config space: writes are silently dropped */
static bool svgpu_cfg_write_ignored(int where, int size)
{
	static const struct {
		int start;
		int end;
	} ro[] = {
		{ PCI_VENDOR_ID, PCI_DEVICE_ID + 1 },		/* 0x00-0x03 */
		{ PCI_STATUS, PCI_STATUS + 1 },			/* 0x06-0x07 */
		{ PCI_REVISION_ID, PCI_CLASS_DEVICE + 1 },	/* 0x08-0x0b */
		{ PCI_HEADER_TYPE, PCI_HEADER_TYPE },		/* 0x0e */
		{ PCI_BIST, PCI_BIST },				/* 0x0f */
		{ PCI_SUBSYSTEM_VENDOR_ID, PCI_SUBSYSTEM_ID + 1 },
		{ PCI_CAPABILITY_LIST, PCI_CAPABILITY_LIST },
	};
	int i;

	for (i = 0; i < ARRAY_SIZE(ro); i++)
		if (where >= ro[i].start && where + size - 1 <= ro[i].end)
			return true;

	return false;
}

static int svgpu_cfg_store(u8 *cfg, int where, int size, u32 val)
{
	switch (size) {
	case 1:
		cfg[where] = val;
		return PCIBIOS_SUCCESSFUL;
	case 2:
		cfg_write16(cfg, where, val);
		return PCIBIOS_SUCCESSFUL;
	case 4:
		cfg_write32(cfg, where, val);
		return PCIBIOS_SUCCESSFUL;
	default:
		return PCIBIOS_BAD_REGISTER_NUMBER;
	}
}

static int svgpu_cfg_read(const u8 *cfg, int where, int size, u32 *val)
{
	switch (size) {
	case 1:
		*val = cfg[where];
		return PCIBIOS_SUCCESSFUL;
	case 2:
		*val = cfg_read16(cfg, where);
		return PCIBIOS_SUCCESSFUL;
	case 4:
		*val = cfg_read32(cfg, where);
		return PCIBIOS_SUCCESSFUL;
	default:
		*val = ~0;
		return PCIBIOS_BAD_REGISTER_NUMBER;
	}
}

/* BAR decoding: sizing probes and address writes */
static int svgpu_cfg_write_bar(u8 *cfg, int where, u32 val)
{
	const struct svgpu_bar_desc *bar;
	u32 mask, flags;
	int i;

	for (i = 0; i < ARRAY_SIZE(svgpu_bars); i++) {
		bar = &svgpu_bars[i];
		mask = (u32)~(bar->size - 1) & PCI_BASE_ADDRESS_MEM_MASK;
		flags = bar->flags;

		if (where == bar->offset) {
			if (val == 0xffffffff) {
				/* Sizing probe: report the size mask */
				cfg_write32(cfg, where, mask | flags);
				if (bar->is_64)
					cfg_write32(cfg, where + 4, 0xffffffff);
			} else {
				cfg_write32(cfg, where, (val & mask) | flags);
			}
			return 0;
		}

		if (bar->is_64 && where == bar->offset + 4) {
			/* Upper half: probe returns all ones, otherwise store */
			cfg_write32(cfg, where,
				    val == 0xffffffff ? 0xffffffff : val);
			return 0;
		}
	}

	return -ENOENT;
}

static int svgpu_cfg_write(u8 *cfg, int where, int size, u32 val)
{
	if (size == 4) {
		if (where == PCI_ROM_ADDRESS) {
			cfg_write32(cfg, where, 0);
			return PCIBIOS_SUCCESSFUL;
		}
		if (!svgpu_cfg_write_bar(cfg, where, val))
			return PCIBIOS_SUCCESSFUL;
	}

	if (svgpu_cfg_write_ignored(where, size))
		return PCIBIOS_SUCCESSFUL;

	return svgpu_cfg_store(cfg, where, size, val);
}

/* Capability construction */

static void svgpu_init_msix_cap(u8 *cfg)
{
	u8 *cap = cfg + SVGPU_CAP_MSIX;

	cap[PCI_CAP_LIST_ID] = PCI_CAP_ID_MSIX;
	cap[PCI_CAP_LIST_NEXT] = SVGPU_CAP_PCIE;
	cfg_write16(cap, PCI_MSIX_FLAGS, SVGPU_MSIX_VECTORS - 1);
	/* Table and PBA live in BAR0 (BIR 0) */
	cfg_write32(cap, PCI_MSIX_TABLE, SVGPU_MSIX_TABLE_OFFSET);
	cfg_write32(cap, PCI_MSIX_PBA, SVGPU_MSIX_PBA_OFFSET);
}

static void svgpu_init_pcie_cap(u8 *cfg)
{
	u8 *cap = cfg + SVGPU_CAP_PCIE;

	cap[PCI_CAP_LIST_ID] = PCI_CAP_ID_EXP;
	cap[PCI_CAP_LIST_NEXT] = 0;
	/* Version 1; PCI_EXP_FLAGS_VERS is the field mask, not the value */
	cfg_write16(cap, PCI_EXP_FLAGS,
		    (1 & PCI_EXP_FLAGS_VERS) | (PCI_EXP_TYPE_ENDPOINT << 4));
	cfg_write32(cap, PCI_EXP_DEVCAP, PCI_EXP_DEVCAP_FLR);
	cfg_write16(cap, PCI_EXP_DEVCTL, 0);
	cfg_write16(cap, PCI_EXP_DEVSTA, 0);
	cfg_write32(cap, PCI_EXP_LNKCAP, PCI_EXP_LNKCAP_SLS_2_5GB | (1 << 4));
	cfg_write16(cap, PCI_EXP_LNKSTA,
		    PCI_EXP_LNKSTA_CLS_2_5GB | PCI_EXP_LNKSTA_NLW_X1);
}

void svgpu_init_config_space(struct svgpu_pci_func *func, u32 class_code)
{
	u8 *cfg = func->config;

	memset(cfg, 0, SVGPU_CFG_SIZE);
	func->present = true;

	cfg_write16(cfg, PCI_VENDOR_ID, SVGPU_VENDOR_ID);
	cfg_write16(cfg, PCI_DEVICE_ID, SVGPU_DEVICE_ID);
	cfg_write16(cfg, PCI_COMMAND, PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER);
	cfg_write16(cfg, PCI_STATUS, PCI_STATUS_CAP_LIST);

	cfg[PCI_REVISION_ID] = SVGPU_REVISION;
	cfg[PCI_CLASS_PROG] = class_code & 0xff;
	cfg[PCI_CLASS_DEVICE] = (class_code >> 8) & 0xff;
	cfg[PCI_CLASS_DEVICE + 1] = (class_code >> 16) & 0xff;
	cfg[PCI_CACHE_LINE_SIZE] = 0x10;
	cfg[PCI_HEADER_TYPE] = PCI_HEADER_TYPE_NORMAL;

	cfg_write32(cfg, PCI_BASE_ADDRESS_0, PCI_BASE_ADDRESS_MEM_TYPE_64);
	cfg_write32(cfg, PCI_BASE_ADDRESS_0 + 4, 0);

	cfg_write16(cfg, PCI_SUBSYSTEM_VENDOR_ID, SVGPU_SUBSYS_VENDOR_ID);
	cfg_write16(cfg, PCI_SUBSYSTEM_ID, SVGPU_SUBSYS_ID);

	cfg[PCI_CAPABILITY_LIST] = SVGPU_CAP_MSIX;
	/*
	 * No INTx: the function is MSI-X only.  Advertising a pin without a
	 * GSI behind it just makes vfio-pci log "can't derive routing".
	 */
	cfg[PCI_INTERRUPT_LINE] = 0x00;
	cfg[PCI_INTERRUPT_PIN] = 0x00;

	svgpu_init_msix_cap(cfg);
	svgpu_init_pcie_cap(cfg);
}

/* pci_ops implementation */

static struct svgpu_host *svgpu_host_from_bus(struct pci_bus *bus)
{
	struct svgpu_host *host;
	int domain = pci_domain_nr(bus);

	lockdep_assert_held(&svgpu_hosts_lock);

	list_for_each_entry(host, &svgpu_hosts, list) {
		if (host->domain_nr == domain)
			return host;
	}

	return NULL;
}

static int svgpu_pci_read_config(struct pci_bus *bus, unsigned int devfn,
				 int where, int size, u32 *val)
{
	struct svgpu_host *host;
	int ret = PCIBIOS_DEVICE_NOT_FOUND;

	*val = ~0;

	if (bus->number != 0 || devfn != 0)
		return PCIBIOS_DEVICE_NOT_FOUND;

	mutex_lock(&svgpu_hosts_lock);
	host = svgpu_host_from_bus(bus);
	if (host && host->func.present && where >= 0 &&
	    where + size <= SVGPU_CFG_SIZE)
		ret = svgpu_cfg_read(host->func.config, where, size, val);
	else
		*val = ~0;
	mutex_unlock(&svgpu_hosts_lock);

	return ret;
}

static int svgpu_pci_write_config(struct pci_bus *bus, unsigned int devfn,
				  int where, int size, u32 val)
{
	struct svgpu_host *host;
	int ret = PCIBIOS_DEVICE_NOT_FOUND;

	if (bus->number != 0 || devfn != 0)
		return PCIBIOS_DEVICE_NOT_FOUND;

	mutex_lock(&svgpu_hosts_lock);
	host = svgpu_host_from_bus(bus);
	if (host && host->func.present && where >= 0 &&
	    where + size <= SVGPU_CFG_SIZE)
		ret = svgpu_cfg_write(host->func.config, where, size, val);
	mutex_unlock(&svgpu_hosts_lock);

	return ret;
}

struct pci_ops svgpu_pci_ops = {
	.read = svgpu_pci_read_config,
	.write = svgpu_pci_write_config,
};
