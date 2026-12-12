# SPDX-License-Identifier: MIT
# Out-of-tree build against the cached rainier-sysadmin 7.3.8 tree:
#   make KDIR=~/.cache/rainier-linux/rainier-kernel-sysadmin-7.3.8
obj-m := krait_wfi_enable.o
KDIR ?= $(HOME)/.cache/rainier-linux/rainier-kernel-sysadmin-7.3.8

all:
	$(MAKE) -C $(KDIR) M=$(CURDIR) ARCH=arm CROSS_COMPILE=arm-linux-gnueabihf- modules

clean:
	$(MAKE) -C $(KDIR) M=$(CURDIR) ARCH=arm CROSS_COMPILE=arm-linux-gnueabihf- clean
