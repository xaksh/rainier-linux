# Peripheral evidence and bring-up order

Use the [component manifest](hardware.md) as the inventory. First identify a documented source for early boot output. Then resolve the interrupt controller, timers and microSD path. Screen, backlight, keyboard, touch and USB networking follow once their individual buses, regulators and interrupts are attributable to this board.

The [decoded R094 configuration](../research/blackberry/r094-ifs.md) identifies the stock serial routes and the board's logical regulator names. Use these records to correlate GSBI9, the conditional USB-ID console, and the SD rail with hardware evidence before enabling them in Linux.

The Windows NCM functions belong to the running BB10 configuration. A Linux port must separately identify the device-side controller, PHY and power resources. Windows reports MI_04 as vendor-specific and currently unbound with code 28. A verified historical BlackBerry RimUsb INF matches that interface. Its application protocol and ability to expose an early console remain UNKNOWN. [USB and driver evidence](../research/blackberry/usb-interfaces.md), [Windows problem codes](https://learn.microsoft.com/en-us/windows-hardware/drivers/debugger/device-manager-problem-codes)

Record driver and binding candidates alongside the board evidence. Before extended operation, identify battery monitoring, charging limits and thermal sensors. Audio and GPU follow basic power management. Cellular service and cameras are outside the first release.

The R094 DTS now names GSBI9 UARTDM as `serial0` and the stock USB-ID route, which is upstream's GSBI8 UARTDM at `0x1a040000`, as `serial1`. Both stay disabled. The MSM8960 pin controller offers the GSBI9 function only on GPIO 93–96. The DTS records GPIO 93/94 as an unreferenced candidate UART state, because R094 routing is UNKNOWN.
