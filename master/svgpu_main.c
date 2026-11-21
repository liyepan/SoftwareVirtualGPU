// SPDX-License-Identifier: GPL-2.0
/*
 * svgpu - software-defined PCIe GPU, host side (M0)
 *
 * Publishes a virtual PCI host bridge carrying one display class function
 * (0x030000) with a 4 KiB 64-bit BAR0, a PCIe endpoint capability and MSI-X,
 * plus a software IOMMU group.  That is enough for:
 *
 *   - lspci to show a display controller with BARs and MSI-X   (A1)
 *   - virt-manager's "PCI Host Device" list to offer it        (A2)
 *   - libvirt to generate the hostdev XML                      (A3)
 *   - a Windows guest to report an unknown display controller  (A4)
 *
 * MMIO trapping, interrupt delivery, /dev/svgpu and the svgpud daemon are
 * milestone M1 and live in later revisions of this module.
 */

#include "svgpu.h"

static unsigned int num_hosts = 1;
module_param(num_hosts, uint, 0444);
MODULE_PARM_DESC(num_hosts,
		 "Number of virtual svgpu host bridges to create (default 1)");

static unsigned int class_code = 0x030000;
module_param(class_code, uint, 0444);
MODULE_PARM_DESC(class_code,
		 "PCI class code (default 0x030000 display/VGA; use 0x038000 for a plain display controller)");

static int domain_base = 1;
module_param(domain_base, int, 0444);
MODULE_PARM_DESC(domain_base,
		 "First PCI domain number used by the virtual host bridges");

LIST_HEAD(svgpu_hosts);
DEFINE_MUTEX(svgpu_hosts_lock);

/* sysdata: the PCI core hands this back to our pci_ops via the bus */
static void *svgpu_host_sysdata(struct svgpu_host *host)
{
#ifdef CONFIG_X86
	return &host->sysdata;
#elif defined(CONFIG_ACPI)
	return &host->sysdata;
#else
	return NULL;
#endif
}

static void svgpu_host_init_sysdata(struct svgpu_host *host)
{
#ifdef CONFIG_X86
	host->sysdata.domain = host->domain_nr;
	host->sysdata.node = NUMA_NO_NODE;
#elif defined(CONFIG_ACPI)
	host->sysdata.priv = host;
#endif
}

static void svgpu_release_host_bridge(struct pci_host_bridge *bridge)
{
	pr_info("svgpu: releasing host bridge\n");
}

static int svgpu_map_irq(const struct pci_dev *dev, u8 slot, u8 pin)
{
	/* No INTx routing: the device is expected to use MSI-X (M1) */
	return -1;
}

/*
 * Find a free MMIO range for the bridge window.
 *
 * allocate_resource() both finds a gap that does not collide with System RAM,
 * firmware windows or other devices, and temporarily reserves it.  We release
 * the reservation immediately and hand the range to the PCI core as the bus
 * window instead: the BARs claimed inside it are then requested from
 * iomem_resource by name and stay visible in /proc/iomem.  Keeping the window
 * itself busy would make those BAR requests fail with -EBUSY.
 */
static int svgpu_probe_mem_window(resource_size_t size, resource_size_t *base)
{
	static const struct {
		resource_size_t start;
		resource_size_t end;
		const char *name;
	} regions[] = {
		{ 0xd0000000ULL, 0xffffffffULL, "32-bit high" },
		{ 0xc0000000ULL, 0xcfffffffULL, "32-bit mid" },
		{ 0x80000000ULL, 0xbfffffffULL, "32-bit low" },
#ifdef CONFIG_64BIT
		{ 0x100000000ULL, (resource_size_t)-1, "64-bit" },
#endif
	};
	struct resource probe;
	int i, ret = -EBUSY;

	for (i = 0; i < ARRAY_SIZE(regions); i++) {
		memset(&probe, 0, sizeof(probe));
		probe.name = "svgpu-window-probe";
		probe.flags = IORESOURCE_MEM;

		ret = allocate_resource(&iomem_resource, &probe, size,
					regions[i].start, regions[i].end,
					size, NULL, NULL);
		if (ret)
			continue;

		*base = probe.start;
		release_resource(&probe);
		pr_info("svgpu: %s MMIO window at %#llx-%#llx\n",
			regions[i].name, (unsigned long long)probe.start,
			(unsigned long long)(probe.start + size - 1));
		return 0;
	}

	pr_err("svgpu: no free %#llx-byte MMIO window found\n",
	       (unsigned long long)size);
	return ret;
}

static int svgpu_host_create(unsigned int index)
{
	struct platform_device_info pdevinfo = {
		.name = "svgpu-host",
		.id = PLATFORM_DEVID_AUTO,
	};
	struct pci_host_bridge *bridge;
	struct svgpu_host *host;
	resource_size_t base;
	int err;

	host = kzalloc(sizeof(*host), GFP_KERNEL);
	if (!host)
		return -ENOMEM;

	INIT_LIST_HEAD(&host->list);
	host->domain_nr = domain_base + index;
	svgpu_host_init_sysdata(host);

	host->bus_resource.name = "svgpu_bus";
	host->bus_resource.flags = IORESOURCE_BUS;

	err = svgpu_probe_mem_window(SVGPU_MEM_WINDOW_SIZE, &base);
	if (err)
		goto err_free_host;

	host->mem_resource.name = "svgpu_mem";
	host->mem_resource.flags = IORESOURCE_MEM;
	host->mem_resource.start = base;
	host->mem_resource.end = base + SVGPU_MEM_WINDOW_SIZE - 1;

	svgpu_init_config_space(&host->func, class_code);

	host->pdev = platform_device_register_full(&pdevinfo);
	if (IS_ERR(host->pdev)) {
		err = PTR_ERR(host->pdev);
		host->pdev = NULL;
		pr_err("svgpu: cannot create host platform device: %d\n", err);
		goto err_free_host;
	}

	bridge = pci_alloc_host_bridge(0);
	if (!bridge) {
		err = -ENOMEM;
		goto err_pdev;
	}
	host->bridge = bridge;

	bridge->sysdata = svgpu_host_sysdata(host);
	bridge->ops = &svgpu_pci_ops;
	bridge->map_irq = svgpu_map_irq;
	bridge->busnr = 0;
	bridge->dev.parent = &host->pdev->dev;
	bridge->domain_nr = host->domain_nr;

	pci_set_host_bridge_release(bridge, svgpu_release_host_bridge, NULL);

	pci_add_resource(&bridge->windows, &host->bus_resource);
	pci_add_resource(&bridge->windows, &host->mem_resource);

	mutex_lock(&svgpu_hosts_lock);
	list_add_tail(&host->list, &svgpu_hosts);
	mutex_unlock(&svgpu_hosts_lock);

	err = pci_host_probe(bridge);
	if (err) {
		pr_err("svgpu: pci_host_probe failed on domain %04x: %d (domain already in use? try domain_base=<other>)\n",
		       host->domain_nr, err);
		mutex_lock(&svgpu_hosts_lock);
		list_del_init(&host->list);
		mutex_unlock(&svgpu_hosts_lock);
		pci_free_host_bridge(bridge);
		host->bridge = NULL;
		goto err_pdev;
	}

	pr_info("svgpu: %04x:00:00.0 display controller ready\n",
		host->domain_nr);
	return 0;

err_pdev:
	platform_device_unregister(host->pdev);
	host->pdev = NULL;
err_free_host:
	kfree(host);
	return err;
}

static void svgpu_host_destroy(struct svgpu_host *host)
{
	if (host->bridge && host->bridge->bus) {
		pci_lock_rescan_remove();
		pci_stop_root_bus(host->bridge->bus);
		pci_remove_root_bus(host->bridge->bus);
		pci_unlock_rescan_remove();
	} else if (host->bridge) {
		pci_free_host_bridge(host->bridge);
	}
	host->bridge = NULL;

	mutex_lock(&svgpu_hosts_lock);
	list_del_init(&host->list);
	mutex_unlock(&svgpu_hosts_lock);

	if (host->pdev)
		platform_device_unregister(host->pdev);

	kfree(host);
}

static void svgpu_destroy_all_hosts(void)
{
	struct svgpu_host *host, *tmp;

	list_for_each_entry_safe_reverse(host, tmp, &svgpu_hosts, list)
		svgpu_host_destroy(host);
}

/*
 * The IOMMU core takes a module reference for every device it probed with our
 * ops, so as long as a fake PCI function exists 'rmmod svgpu' is refused with
 * "Module svgpu is in use".  Writing 1 here tears the devices and the software
 * IOMMU down from outside module_exit, which drops those references; 'rmmod'
 * then works.  A running VM that owns the device must be stopped first.
 */
static bool svgpu_stopped;
static struct work_struct svgpu_stop_work;

static void svgpu_stop_worker(struct work_struct *work)
{
	pr_info("svgpu: stop requested, removing virtual devices\n");
	svgpu_destroy_all_hosts();
	svgpu_iommu_teardown();
	smp_store_release(&svgpu_stopped, true);
	pr_info("svgpu: torn down - 'rmmod svgpu' now succeeds\n");
}

static int svgpu_stop_set(const char *val, const struct kernel_param *kp)
{
	bool enable;
	int ret;

	ret = kstrtobool(val, &enable);
	if (ret)
		return ret;
	if (!enable)
		return 0;
	if (READ_ONCE(svgpu_stopped))
		return 0;

	schedule_work(&svgpu_stop_work);
	return 0;
}

static int svgpu_stop_get(char *buffer, const struct kernel_param *kp)
{
	return sysfs_emit(buffer, "%d\n", READ_ONCE(svgpu_stopped) ? 1 : 0);
}

static const struct kernel_param_ops svgpu_stop_ops = {
	.set = svgpu_stop_set,
	.get = svgpu_stop_get,
};
module_param_cb(stop, &svgpu_stop_ops, NULL, 0644);
MODULE_PARM_DESC(stop,
		 "write 1 to remove the virtual devices and unregister the IOMMU before rmmod");

/* After the replay: tell explicitly whether each fake function got a group */
static void svgpu_report_groups(void)
{
	struct svgpu_host *host;

	mutex_lock(&svgpu_hosts_lock);
	list_for_each_entry(host, &svgpu_hosts, list) {
		struct pci_bus *bus;
		struct pci_dev *pdev;

		if (!host->bridge || !host->bridge->bus)
			continue;
		bus = host->bridge->bus;

		list_for_each_entry(pdev, &bus->devices, bus_list) {
			if (pdev->dev.iommu_group)
				pr_info("svgpu: %s is in an IOMMU group\n",
					pci_name(pdev));
			else
				pr_err("svgpu: %s has NO IOMMU group\n",
				       pci_name(pdev));
		}
	}
	mutex_unlock(&svgpu_hosts_lock);
}

static int __init svgpu_init(void)
{
	unsigned int i;
	int err;

	pr_info("svgpu: loading %s (num_hosts=%u, domain_base=%d)\n",
		SVGPU_VERSION, num_hosts, domain_base);

	INIT_WORK(&svgpu_stop_work, svgpu_stop_worker);

	if (!num_hosts || num_hosts > SVGPU_MAX_HOSTS) {
		pr_err("svgpu: num_hosts must be 1..%d\n", SVGPU_MAX_HOSTS);
		return -EINVAL;
	}

	/*
	 * The software IOMMU must exist before the first fake PCI device is
	 * probed, otherwise those devices would end up without a group.
	 */
	err = svgpu_iommu_setup();
	if (err)
		return err;

	for (i = 0; i < num_hosts; i++) {
		err = svgpu_host_create(i);
		if (err)
			goto err_hosts;
	}

	/*
	 * The devices were discovered before they knew about our IOMMU.  Attach
	 * the fwspec now and make the core probe them once more so they end up
	 * in an IOMMU group - without it libvirt/VFIO refuse the device.
	 */
	err = svgpu_iommu_attach_devices();
	if (err)
		pr_warn("svgpu: some devices could not be attached to the IOMMU: %d\n",
			err);

	err = svgpu_iommu_replay();
	if (err)
		pr_warn("svgpu: IOMMU probe replay failed: %d\n", err);

	svgpu_report_groups();

	pr_info("svgpu: ready (%u host bridge(s))\n", num_hosts);
	return 0;

err_hosts:
	svgpu_destroy_all_hosts();
	svgpu_iommu_teardown();
	return err;
}

static void __exit svgpu_exit(void)
{
	pr_info("svgpu: unloading\n");
	if (!READ_ONCE(svgpu_stopped)) {
		svgpu_destroy_all_hosts();
		svgpu_iommu_teardown();
	}
	pr_info("svgpu: unloaded\n");
}

module_init(svgpu_init);
module_exit(svgpu_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("SoftwareVirtualGPU project");
MODULE_DESCRIPTION("Software-defined virtual PCIe GPU: virtual PCI host bridge (M0)");
MODULE_VERSION("0.1.0-M0");
