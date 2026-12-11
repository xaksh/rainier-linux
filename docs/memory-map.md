# Memory evidence

BlackBerry specifies 2 GB RAM for the model. A later Q5 system-page capture now records the BB10 memory intervals for this handset. The [verification record](r094-verification.md#measured-ram-and-proposed-linux-ranges) distinguishes those measurements from the two proposed Linux ranges. Physical Linux runtime and the boot-time handling of firmware-owned regions remain open. [Product evidence](hardware.md)

| Required evidence | Acceptable source | Why it matters |
| --- | --- | --- |
| Bank base, length and attributes | Matching board startup configuration or authorized system-page observation | Establish the amount and layout of accessible RAM |
| Reserved memory, including radio, secure components and DMA | Matching board description plus independent corroboration | Inventory owners and exclusions |
| Kernel-visible memory and firmware-owned regions | Typed records with exact release and board association | Reconcile differences between installed capacity and usable RAM |
| Peripheral address space | Verified SoC documentation plus board selection evidence | Identify controller ranges and aliases |

For each future interval, record source artifact SHA-256, board/release, offset or symbol, address type, start, exclusive end, owner and confidence. Keep conflicting intervals visible until resolved. No address in a different board's DTS or emulator config establishes a Rainier interval.

## Offline trace of the matching startup image

The validated QNX startup region starts at executable offset `9898700` and is `672004` bytes. SHA-256 of this exact slice is `226279326936a909efdb521d92f30e0fe68fcde23af10cb9006f682eaf483c76`. It begins with an ARM startup header and an ARM entry point that transfers to Thumb code. The QNX header fields `ram_paddr` and `ram_size` describe where startup copies its code and how much memory the image occupies. [Partition evidence](../research/blackberry/firmware-2639.md), [QNX startup header specification](https://qnx.com/developers/docs/7.0.0/com.qnx.doc.neutrino.building/topic/ipl/ipl_startup_header.html)

| Finding | Offset from beginning of startup region | What the code establishes |
| --- | ---: | --- |
| Startup invokes the memory setup dispatcher | `810` | The dispatcher selects among several memory setup paths using a value returned by a runtime configuration lookup. |
| Memory setup dispatcher | `48644` | Different runtime configuration values lead to separate bank discovery routines. |
| Bank discovery examples | `49240`, `50012` | The routines load hardware state and use it to compute bank starts and lengths. They pass populated entries to the registration routine. |
| Bank registration and consolidation | `48372` | The routine accepts start and length as arguments, consolidates adjacent regions, and can cap the total before publishing usable memory. |
| Reservations | `48288` | The helper consumes its caller's base, length and name, then registers a typed interval. The final set depends on the selected configuration and runtime allocations. |

This trace establishes how factory BB10 obtains the values. The archive supplies the code that computes them, and the earlier USB capture supplies the machine label. The [cached R094 reference device tree](r094-verification.md#artifact-and-toolchain-identity) leaves the memory node absent. The later live capture supplies the measured ranges for evaluating a device build. [QNX startup memory routines](https://www.qnx.com/developers/docs/6.5.0SP1.update/com.qnx.doc.neutrino_building/startup.html)

## Stock developer diagnostics attempt

The matching IFS contains `proc/boot/pidin` with `syspage` and `asinfo` diagnostic strings. Its SHA-256 is `fe8bfb557c5364cf3c05b9758ba0e83c0539a7fbc0f7d8b939e591814b707e2b`. QNX documents `pidin syspage=asinfo` as a read of the system-page memory intervals. [QNX diagnostic utility](https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.utilities/topic/p/pidin.html)

After the operator reconnected the Q5 and enabled Developer Mode, stock USB discovery confirmed the same SQR100-3, R094 Rev 14 and BB10 10.3.2.2639, with `DeveloperModeEnabled=1`. BlackBerry Connect 1.2.0 authenticated the operator through a masked local prompt. The Q5 rejected the optional comment in the temporary RSA public-key file and accepted the same key in its two-field format. Windows OpenSSH used the handset's legacy RSA and HMAC settings for this USB session only. The stock `devuser` shell executed a control marker followed by `/proc/boot/pidin syspage=asinfo`. BB10 returned `can't display syspage! Operation not permitted` with zero memory records despite the shell's success exit status. The connector was closed and the temporary local key removed. [BlackBerry development connection](https://wiki.qt.io/BlackBerry_Hints_n_Tips)

The host runtime came from the Authenticode-verified BlackBerry Ltd. Momentics 2.1.2 x64 installer, SHA-256 `a651d6b830e51e8b46587a2223c75f6e3f36db05e254bcb397e908fda2d3ea0e`. `Connect.jar` and `jqconnDoor.jar` came from the archived 10.3.1 SDK host tools using ZIP directory records and per-member CRCs. [Momentics archive](https://archive.org/details/native-SDK-for-blackberry10), [SDK host tools archive](https://archive.org/details/bbdevtools)

This session produced no memory records. The later [operator capture](q5-root-findings.md) supplies the live Q5 data. The [RAM layout sketch](ram-layout-sketch.md) preserves the original offline hypotheses and the [verification record](r094-verification.md) records the current status.
