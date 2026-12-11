# Boot-chain evidence

The operator reached BB10 Settings on the SQR100-3 and identified its installed OS. Its stock USB discovery service independently reported the model, OS version and machine label. `BootromVersion` was empty. The project brief describes factory secure boot. The boot-stage inventory, signature policy for this unit and build, and any supported mechanism for entering another kernel are UNKNOWN. [Unit evidence](hardware.md)

A candidate handover design needs an authoritative execution contract, known CPU and peripheral state, memory regions whose ownership is established, a trustworthy early console and a validated return-to-stock procedure. Track each prerequisite against the actual firmware build. Public ARM kernel entry conventions document the receiving kernel, while the device-specific producer of that state remains unidentified. [ARM Linux boot protocol](https://docs.kernel.org/arch/arm/booting.html), [memory evidence](memory-map.md), [recovery gate](recovery.md)

## M5 validation

bb2droid provides a documented Classic precedent. Its supported-device scope and privileged prerequisites differ from the stock Q5. The [integration plan](bb2droid-integration.md) records the reusable host validation and the requirements for an independently supported Rainier handoff.

| Check | Evidence required for Rainier |
| --- | --- |
| Supported entry | A documented loader or development interface that applies to SQR100-3, R094 Rev 14 and BB10 10.3.3.3216 (current since the 2026-12-08 rooting upgrade, E36; pre-root 10.3.2.2639) |
| ARM entry state | Evidence that the loader supplies the required CPU mode, register values, interrupt and cache state, and quiesces DMA before Linux starts |
| Image placement | Verified usable RAM and ownership of reserved ranges, with room for the kernel, decompressor, device tree and initramfs |
| Observable progress | A board-specific console with independent kernel and shell markers |
| Return to BB10 | Matching OS and radio provenance and a validated return-to-stock procedure |

On 2026-12-07, a QEMU VExpress-A9 control used the same verified 6.12.27 kernel and DTB as the shell smoke test, with the initramfs omitted. The serial log contained the kernel banner and a root filesystem panic. The control never reached the BusyBox startup banner. With the initramfs present, the smoke test records a marker returned from a command in the serial shell. A kernel banner and an interactive shell are therefore distinct checkpoints in the bring-up record. [QEMU build and shell test](emulator.md)

For a first physical success, archive a scrubbed early kernel log identifying the board and build, an interactive BusyBox shell transcript, and evidence that the factory installation is recoverable. The QEMU console tests exercise only the guest environment. See [BlackBerry research](../research/blackberry/) for the limits of the Classic and PlayBook precedents.
