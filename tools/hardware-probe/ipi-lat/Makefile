obj-m := ipi_lat.o
KDIR ?= $(HOME)/.cache/rainier-linux/rainier-kernel-sysadmin-7.3.8
all:
	$(MAKE) -C $(KDIR) M=$(CURDIR) ARCH=arm CROSS_COMPILE=arm-linux-gnueabihf- modules
clean:
	$(MAKE) -C $(KDIR) M=$(CURDIR) ARCH=arm CROSS_COMPILE=arm-linux-gnueabihf- clean
