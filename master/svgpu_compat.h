/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Kernel API compatibility gates for svgpu.
 *
 * The IOMMU callback tables changed in 6.15 (attach_dev grew the old-domain
 * argument, domain allocation moved to domain_alloc_paging_flags).  Keep every
 * version decision in this file so the rest of the module stays readable.
 */
#ifndef _SVGPU_COMPAT_H
#define _SVGPU_COMPAT_H

#include <linux/version.h>

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 15, 0)
#define SVGPU_IOMMU_NEW_API	1
#elif defined(RHEL_RELEASE_CODE)
#if RHEL_RELEASE_VERSION(10, 3) <= RHEL_RELEASE_CODE
#define SVGPU_IOMMU_NEW_API	1
#else
#define SVGPU_IOMMU_NEW_API	0
#endif
#else
#define SVGPU_IOMMU_NEW_API	0
#endif

#endif /* _SVGPU_COMPAT_H */
