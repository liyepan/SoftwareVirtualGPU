# SPDX-License-Identifier: GPL-2.0
#
# Out-of-tree build for the svgpu host kernel module.
#
#   make            build svgpu.ko against the running kernel
#   make KDIR=...   build against another kernel tree
#   make clean
#
obj-m += svgpu.o
svgpu-y := svgpu_main.o svgpu_cfg.o svgpu_iommu.o

KDIR ?= /lib/modules/$(shell uname -r)/build
PWD  := $(CURDIR)

.PHONY: all modules clean install

all: modules

modules:
	$(MAKE) -C $(KDIR) M=$(PWD) modules

clean:
	$(MAKE) -C $(KDIR) M=$(PWD) clean

install: modules
	$(MAKE) -C $(KDIR) M=$(PWD) modules_install
	depmod -a
