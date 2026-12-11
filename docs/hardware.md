# SQR100-3 hardware manifest

## Unit and firmware identity

On 2026-12-06 the operator transcribed the following from the connected handset's Settings → About. The [stock BB10 discovery capture](../research/blackberry/bb10-discovery-2026-12-06.json) independently returned the model and OS version over the USB network link.

| Field | Displayed value |
| --- | --- |
| Model number | SQR100-3 (transcribed as SQR 100-3) |
| Software release | 10.3.2.2474 |
| OS version | 10.3.2.2639 |
| Build ID | 857461 |
| Radio version | 10.3.2.2640 |

> **Update (2026-12-08, E36):** the operator rooted the handset and the rooting
> procedure upgraded the OS — a live discovery re-run reports PlatformVersion
> **10.3.3.3216** (SystemVersion 2018-02-21-10:54:19EST, DeveloperModeEnabled 0;
> [capture](../research/blackberry/bb10-discovery-2026-12-08.json)). The table
> above is the pre-root 10.3.2.2639 readout. The operator confirms (E37): the
> installed radio is **10.3.3.3217**, the upgrade used the **stock** 3216
> archive, and root was established with **AutoRoot V4**.

BlackBerry maps this model to regulatory type **RFT81UW**, FCC ID **L6ARFT80UW**. These identify a product type. They can be used to find the correct board photographs without publishing a unique handset identifier. [BlackBerry product information MAT-55306-001](https://fccid.io/m/85201822edb6d71be2c82c77d510b95652dd6c6f0d66678ed045846375dd37dc.pdf), [BlackBerry's FCC exhibits](https://fccid.io/L6ARFT80UW)

## Component inventory

Evidence keys: **A** is the operator's About reading above. **B** is the [sanitized PnP capture](../research/blackberry/usb-2026-12-06.json) plus the Windows device-description query in the [research log](research-log.md). **C** is the manufacturer product sheet linked above. **D** is the [source review](../research/qualcomm/). **E** denotes a target characteristic supplied in the project brief. **F** is the [live BB10 USB discovery capture](../research/blackberry/bb10-discovery-2026-12-06.json).

| Component | Identifier / observation | Evidence and confidence | Linux driver or subsystem | Limitation and next evidence |
| --- | --- | --- | --- | --- |
| Board | SQR100-3 / RFT81UW. BB10 machine label includes `R094_Rev:14` and configuration `factory_sfi` | A + C + F, VERIFIED for model and BB10 fields | Board DTS pending | Match the reported revision to the physical assembly and wiring. A [community model table](https://forums.crackberry.com/general-blackberry-news-discussion-rumors-f2/updated-model-numbers-names-828586/) associates R094 with RainierHSPA. |
| SoC, stepping, cores | BB10 `SystemMachine` reports `MSM8960_V3.2.1.1_F_R094_Rev:14` | F, VERIFIED stock OS report | ARM Qualcomm MSM8960 support selected in [ADR 0002](decisions/0002-rainier-kernel-baseline.md) | Independent numeric silicon ID, interpretation of the full vendor suffix and CPU topology remain unknown. |
| GPU | Browser reports WebGL 1.0 and OpenGL ES 2.0 2644020, 4 vertex texture units and 8 varying vectors | [Graphics observations E16–E17 and E19](research-log.md), VERIFIED browser output | msm DRM candidate, [revision-dependent A225 entry](../research/qualcomm/msm8960-reference.md) | Version and limit comparisons favor Adreno 225. Exact GPU identity remains UNKNOWN. |
| RAM | 2 GB installed capacity per product sheet | C, VERIFIED model spec | ARM memory subsystem | Physical banks and carve-outs unknown. See [memory map](memory-map.md). |
| Internal storage | 8 GB flash per product sheet. BB10 `FlashSize` reports `6341771264`. | C + F, VERIFIED for each source | MMC/SD candidate | Physical capacity, controller, media identity and partition layout require board evidence. |
| External storage | microSD slot | C, VERIFIED model spec | MMC/SD candidate | Controller, rails and card detection unknown. |
| USB presentation | 0fca:8017, USB device revision 0240, composite + MI_00/02/04 | B and [expanded USB evidence](../research/blackberry/usb-interfaces.md), VERIFIED on host | cdc_ncm is a Linux host-side candidate for NCM | Device-side controller unknown. MI_04 is vendor-specific and matches BlackBerry's historical RimUsb driver. |
| Device information / diagnostics | Stock HTTP discovery over USB NCM. BB10 reports `DeveloperModeEnabled` as `0`. | F, VERIFIED | Windows USB NCM used for collection | Access to startup logs, registers or a debug console remains UNKNOWN. |
| Interrupt controller / timers | Unidentified on this unit | D, UNKNOWN | irqchip / clocksource | Identify from matching board startup or QNX system-page records. |
| Display / backlight | 720 × 720 reported by BB10 | F, VERIFIED OS fields | DRM panel / backlight | Obtain panel model, transport, power sequence, backlight controller. |
| Physical keyboard / touch | QWERTY keyboard and touchscreen described in brief | E, INFERRED product characteristics | Linux input | Find actual bus, matrix/controller, interrupts and compatible IDs. |
| PMIC, regulators, charging, thermal | Parts unknown | No board record, UNKNOWN | regulator, power_supply, thermal | Identify PMIC and sensors before prolonged active use. |
| Wi-Fi / Bluetooth | Product features documented | C, VERIFIED features | WLAN / Bluetooth, chip driver unknown | Identify combo chip, bus and firmware requirements. |
| Battery | Product sheet describes rechargeable battery | C, VERIFIED feature | power_supply | Gauge, thermistor and charging limits unknown. |
| Radio firmware | 10.3.2.2640 | A, VERIFIED as displayed | Outside first release | Match this version for firmware provenance and memory reservations. |

## Remaining read-only collection

Match the R094 revision to original board or startup records, then seek CPU count and IDs, RAM banks and reserved ranges, interrupt/timer descriptions, and names and versions of board startup and peripheral drivers. The discovery response had no `BootromVersion` value. Use matched firmware where the stock interface lacks a field. Record the tool and OS build for each observation and redact identifying fields at collection.
