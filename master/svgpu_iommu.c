// SPDX-License-Identifier: GPL-2.0
/*
 * svgpu - software IOMMU.
 *
 * VFIO and libvirt only hand a device to a guest when it lives in an IOMMU
 * group.  A virtual PCI device has no firmware-described IOMMU, so the module
 * registers a tiny IOMMU that claims exactly the devices on our fake PCI
 * domains and hands out one generic group per device.
 *
 * There is no DMA remapping here: the paging domain only records map/unmap
 * requests in an xarray so VFIO's map/unmap/IOVA walkers stay consistent.
 * This is a development fixture, not a security boundary.
 */

#include "svgpu.h"

struct iommu_device svgpu_iommu_dev;
struct platform_device *svgpu_iommu_pdev;

/*
 * Devices are matched to an IOMMU through their fwspec, which normally comes
 * from firmware (ACPI IORT / DT).  A virtual PCI device has no firmware
 * description, so the module carries its own software fwnode: the IOMMU is
 * registered against it and every fake PCI device gets a fwspec pointing at
 * it.  That makes ops selection deterministic instead of relying on the
 * "no fwspec -> the NULL-fwnode IOMMU" fallback, which only works when no
 * other IOMMU registered without a fwnode.
 */
static struct fwnode_handle *svgpu_iommu_fwnode;

/* Throwaway handle used once to make the IOMMU core re-probe our devices */
static struct iommu_device svgpu_iommu_replay_dev;

struct svgpu_iommu_domain {
	struct iommu_domain domain;
	struct xarray mappings;
};

static struct svgpu_iommu_domain *
svgpu_iommu_to_domain(struct iommu_domain *domain)
{
	return container_of(domain, struct svgpu_iommu_domain, domain);
}

#if SVGPU_IOMMU_NEW_API
static int svgpu_iommu_attach(struct iommu_domain *domain, struct device *dev,
			      struct iommu_domain *old)
#else
static int svgpu_iommu_attach(struct iommu_domain *domain, struct device *dev)
#endif
{
	dev_dbg(dev, "svgpu-iommu: attached domain type %u\n", domain->type);
	return 0;
}

static const struct iommu_domain_ops svgpu_blocking_domain_ops = {
	.attach_dev = svgpu_iommu_attach,
};

/* Always available, always attachable: parked between users */
static struct iommu_domain svgpu_blocking_domain = {
	.type = IOMMU_DOMAIN_BLOCKED,
	.ops = &svgpu_blocking_domain_ops,
};

static void svgpu_iommu_domain_free(struct iommu_domain *domain)
{
	struct svgpu_iommu_domain *svgpu_dom = svgpu_iommu_to_domain(domain);

	xa_destroy(&svgpu_dom->mappings);
	kfree(svgpu_dom);
}

static int svgpu_iommu_map_pages(struct iommu_domain *domain,
				 unsigned long iova, phys_addr_t paddr,
				 size_t pgsize, size_t pgcount, int prot,
				 gfp_t gfp, size_t *mapped)
{
	struct svgpu_iommu_domain *svgpu_dom = svgpu_iommu_to_domain(domain);
	unsigned long iova_pfn = iova >> PAGE_SHIFT;
	unsigned long pfn = paddr >> PAGE_SHIFT;
	size_t npages;
	size_t i;
	int ret;

	*mapped = 0;

	if (!IS_ALIGNED(iova, PAGE_SIZE) || !IS_ALIGNED(paddr, PAGE_SIZE) ||
	    !IS_ALIGNED(pgsize * pgcount, PAGE_SIZE))
		return -EINVAL;

	npages = (pgsize * pgcount) >> PAGE_SHIFT;

	for (i = 0; i < npages; i++) {
		if (xa_load(&svgpu_dom->mappings, iova_pfn + i)) {
			ret = -EBUSY;
			goto err_unmap;
		}

		ret = xa_err(xa_store(&svgpu_dom->mappings, iova_pfn + i,
				      xa_mk_value(pfn + i), gfp));
		if (ret)
			goto err_unmap;

		*mapped += PAGE_SIZE;
	}

	return 0;

err_unmap:
	while (i--)
		xa_erase(&svgpu_dom->mappings, iova_pfn + i);
	*mapped = 0;
	return ret;
}

static size_t svgpu_iommu_unmap_pages(struct iommu_domain *domain,
				      unsigned long iova, size_t pgsize,
				      size_t pgcount,
				      struct iommu_iotlb_gather *gather)
{
	struct svgpu_iommu_domain *svgpu_dom = svgpu_iommu_to_domain(domain);
	unsigned long iova_pfn = iova >> PAGE_SHIFT;
	size_t npages;
	size_t unmapped = 0;

	if (!IS_ALIGNED(iova, PAGE_SIZE) ||
	    !IS_ALIGNED(pgsize * pgcount, PAGE_SIZE))
		return 0;

	npages = (pgsize * pgcount) >> PAGE_SHIFT;

	while (unmapped < npages) {
		if (!xa_erase(&svgpu_dom->mappings, iova_pfn + unmapped))
			break;
		unmapped++;
	}

	return unmapped << PAGE_SHIFT;
}

static phys_addr_t svgpu_iommu_iova_to_phys(struct iommu_domain *domain,
					    dma_addr_t iova)
{
	struct svgpu_iommu_domain *svgpu_dom = svgpu_iommu_to_domain(domain);
	void *entry;

	entry = xa_load(&svgpu_dom->mappings, iova >> PAGE_SHIFT);
	if (!entry || !xa_is_value(entry))
		return 0;

	return ((phys_addr_t)xa_to_value(entry) << PAGE_SHIFT) |
	       (iova & ~PAGE_MASK);
}

static const struct iommu_domain_ops svgpu_paging_domain_ops = {
	.attach_dev = svgpu_iommu_attach,
	.free = svgpu_iommu_domain_free,
	.map_pages = svgpu_iommu_map_pages,
	.unmap_pages = svgpu_iommu_unmap_pages,
	.iova_to_phys = svgpu_iommu_iova_to_phys,
};

static struct iommu_domain *svgpu_iommu_domain_alloc_common(void)
{
	struct svgpu_iommu_domain *svgpu_dom;

	svgpu_dom = kzalloc(sizeof(*svgpu_dom), GFP_KERNEL);
	if (!svgpu_dom)
		return ERR_PTR(-ENOMEM);

	svgpu_dom->domain.type = IOMMU_DOMAIN_UNMANAGED;
	svgpu_dom->domain.ops = &svgpu_paging_domain_ops;
	svgpu_dom->domain.pgsize_bitmap = PAGE_SIZE;
	svgpu_dom->domain.geometry.aperture_start = 0;
	svgpu_dom->domain.geometry.aperture_end = ~0UL;
	svgpu_dom->domain.geometry.force_aperture = true;
	xa_init(&svgpu_dom->mappings);

	return &svgpu_dom->domain;
}

#if SVGPU_IOMMU_NEW_API
static struct iommu_domain *
svgpu_iommu_domain_alloc_flags(struct device *dev, u32 flags,
			       const struct iommu_user_data *user_data)
{
	if (flags & ~IOMMU_HWPT_ALLOC_PASID)
		return ERR_PTR(-EOPNOTSUPP);
	if (user_data)
		return ERR_PTR(-EOPNOTSUPP);

	return svgpu_iommu_domain_alloc_common();
}
#else
static struct iommu_domain *svgpu_iommu_domain_alloc_paging(struct device *dev)
{
	return svgpu_iommu_domain_alloc_common();
}
#endif

static bool svgpu_iommu_capable(struct device *dev, enum iommu_cap cap)
{
	switch (cap) {
	case IOMMU_CAP_CACHE_COHERENCY:
		return true;
	default:
		return false;
	}
}

static struct iommu_device *svgpu_iommu_probe_device(struct device *dev)
{
	struct svgpu_host *host;
	struct pci_dev *pdev;
	bool found = false;
	int domain;

	if (!dev_is_pci(dev))
		return ERR_PTR(-ENODEV);

	dev_dbg(dev, "svgpu-iommu: probe_device called\n");

	pdev = to_pci_dev(dev);
	domain = pci_domain_nr(pdev->bus);

	mutex_lock(&svgpu_hosts_lock);
	list_for_each_entry(host, &svgpu_hosts, list) {
		if (host->domain_nr == domain) {
			found = true;
			break;
		}
	}
	mutex_unlock(&svgpu_hosts_lock);

	if (!found)
		return ERR_PTR(-ENODEV);

	dev_info(dev, "svgpu-iommu: probed %04x:%02x:%02x.%d\n",
		 domain, pdev->bus->number, PCI_SLOT(pdev->devfn),
		 PCI_FUNC(pdev->devfn));

	return &svgpu_iommu_dev;
}

static void svgpu_iommu_release_device(struct device *dev)
{
	dev_dbg(dev, "svgpu-iommu: released device\n");
}

static struct iommu_group *svgpu_iommu_device_group(struct device *dev)
{
	return generic_device_group(dev);
}

const struct iommu_ops svgpu_iommu_ops = {
	.owner = THIS_MODULE,
	.default_domain = &svgpu_blocking_domain,
	.blocked_domain = &svgpu_blocking_domain,
	.capable = svgpu_iommu_capable,
	.probe_device = svgpu_iommu_probe_device,
	.release_device = svgpu_iommu_release_device,
	.device_group = svgpu_iommu_device_group,
#if SVGPU_IOMMU_NEW_API
	.domain_alloc_paging_flags = svgpu_iommu_domain_alloc_flags,
#else
	.domain_alloc_paging = svgpu_iommu_domain_alloc_paging,
#endif
};

int svgpu_iommu_setup(void)
{
	struct platform_device_info pdevinfo = {
		.name = "svgpu-iommu",
		.id = PLATFORM_DEVID_AUTO,
	};
	int err;

	svgpu_iommu_fwnode = fwnode_create_software_node(NULL, NULL);
	if (IS_ERR(svgpu_iommu_fwnode)) {
		err = PTR_ERR(svgpu_iommu_fwnode);
		svgpu_iommu_fwnode = NULL;
		pr_err("svgpu: cannot create IOMMU fwnode: %d\n", err);
		return err;
	}
	pdevinfo.fwnode = svgpu_iommu_fwnode;

	svgpu_iommu_pdev = platform_device_register_full(&pdevinfo);
	if (IS_ERR(svgpu_iommu_pdev)) {
		err = PTR_ERR(svgpu_iommu_pdev);
		svgpu_iommu_pdev = NULL;
		pr_err("svgpu: cannot create IOMMU platform device: %d\n", err);
		return err;
	}

	err = iommu_device_sysfs_add(&svgpu_iommu_dev, &svgpu_iommu_pdev->dev,
				     NULL, "svgpu-iommu");
	if (err) {
		pr_err("svgpu: cannot add IOMMU sysfs object: %d\n", err);
		goto err_pdev;
	}

	err = iommu_device_register(&svgpu_iommu_dev, &svgpu_iommu_ops,
				    &svgpu_iommu_pdev->dev);
	if (err) {
		pr_err("svgpu: cannot register software IOMMU: %d\n", err);
		goto err_sysfs;
	}

	pr_info("svgpu: software IOMMU registered (dedicated software fwnode)\n");
	return 0;

err_sysfs:
	iommu_device_sysfs_remove(&svgpu_iommu_dev);
err_pdev:
	platform_device_unregister(svgpu_iommu_pdev);
	svgpu_iommu_pdev = NULL;
	fwnode_handle_put(svgpu_iommu_fwnode);
	svgpu_iommu_fwnode = NULL;
	return err;
}

/*
 * Give every fake PCI function a fwspec that points at our software fwnode.
 * Must run after the devices exist and before the replay below.
 */
int svgpu_iommu_attach_devices(void)
{
	struct svgpu_host *host;
	int err = 0;

	if (!svgpu_iommu_fwnode)
		return -ENODEV;

	mutex_lock(&svgpu_hosts_lock);
	list_for_each_entry(host, &svgpu_hosts, list) {
		struct pci_bus *bus;
		struct pci_dev *pdev;

		if (!host->bridge || !host->bridge->bus)
			continue;
		bus = host->bridge->bus;

		list_for_each_entry(pdev, &bus->devices, bus_list) {
			int ret = iommu_fwspec_init(&pdev->dev,
						    svgpu_iommu_fwnode);

			if (ret) {
				dev_err(&pdev->dev,
					"svgpu-iommu: cannot attach fwspec: %d\n",
					ret);
				err = ret;
			} else {
				dev_info(&pdev->dev,
					 "svgpu-iommu: fwspec attached\n");
			}
		}
	}
	mutex_unlock(&svgpu_hosts_lock);

	return err;
}

/*
 * The core probed our devices when they were added, i.e. before the fwspec
 * existed.  Registering another IOMMU instance makes it walk every bus and
 * probe ungrouped devices again; this time the fwspec points at our ops.
 */
int svgpu_iommu_replay(void)
{
	int err;

	if (!svgpu_iommu_pdev)
		return -ENODEV;

	memset(&svgpu_iommu_replay_dev, 0, sizeof(svgpu_iommu_replay_dev));
	err = iommu_device_register(&svgpu_iommu_replay_dev, &svgpu_iommu_ops,
				    &svgpu_iommu_pdev->dev);
	if (err) {
		pr_err("svgpu: IOMMU probe replay failed at register: %d\n", err);
		return err;
	}

	iommu_device_unregister(&svgpu_iommu_replay_dev);
	pr_info("svgpu: IOMMU probe replay done\n");
	return 0;
}

void svgpu_iommu_teardown(void)
{
	iommu_device_unregister(&svgpu_iommu_dev);
	iommu_device_sysfs_remove(&svgpu_iommu_dev);
	if (svgpu_iommu_pdev) {
		platform_device_unregister(svgpu_iommu_pdev);
		svgpu_iommu_pdev = NULL;
	}
	if (svgpu_iommu_fwnode) {
		fwnode_handle_put(svgpu_iommu_fwnode);
		svgpu_iommu_fwnode = NULL;
	}
}