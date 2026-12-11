# What HaRET and ARM kexec establish

Reviewed 2026-12-06. HaRET is a historical Windows CE loader for supported ARM handhelds. Both the HaRET organization and historical maintainer Kevin O'Connor publish source trees. O'Connor's tree includes the Windows CE build instructions, documentation, changelog and a GPLv2 COPYING file. Its changelog dates release 0.5.2 to 2008-09-28. The evidence supports a precedent on those platforms. A compatible QNX interface for Rainier remains UNKNOWN. [HaRET organization source](https://github.com/haret/haret), [maintainer source and COPYING](https://github.com/KevinOConnor/haret), [build instructions](https://github.com/KevinOConnor/haret/blob/master/INSTALL), [changelog](https://github.com/KevinOConnor/haret/blob/master/WHATSNEW)

Linux implements 32-bit ARM kexec inside the running kernel. The source deals with secondary CPUs and interrupt state and relies on Linux kernel facilities. A BB10 application would begin with a different operating-system contract. A documented, authorized interface able to meet the ARM boot protocol on the identified Q5 is still a prerequisite. [32-bit ARM source at a fixed revision](https://code.googlesource.com/linux/torvalds/linux/+/21e4675d9305f6ccd20b95d943882d607c8ae288/arch/arm/kernel/machine_kexec.c)

| ARM requirement | Evidence needed for Rainier |
| --- | --- |
| ARM kernel entry requires defined register, privilege, interrupt, MMU and cache state. | Documentation for the interface and silicon revision, including secondary-core state. |
| The kernel, DTB and initramfs require valid RAM placement across decompression. | Verified RAM banks and all firmware, modem, DMA, secure and other reservations. A total RAM count supplies no placement information. |
| DMA-capable devices must be quiescent. | Which components own active transfers, and which interface can safely quiesce them. |
| An early console makes boot observable. | A confirmed, recoverable, independent way to capture output and correlate it with the exact image. |

The Linux ARM protocol defines the consumer's requirements. QEMU can exercise the image, DTB and initramfs path for its virtual platform. The Q5-specific producer, physical memory ownership, early console and recovery route remain open. [Booting ARM Linux](https://docs.kernel.org/arch/arm/booting.html), [QEMU ARM platform documentation](https://www.qemu.org/docs/master/system/arm/virt.html)
