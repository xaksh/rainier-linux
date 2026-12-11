# Architecture and current scope

Project Rainier targets native ARM Linux on the original SQR100-3. BB10 identifies the connected unit as MSM8960 v3 with board label R094 Rev 14. The handset kernel baseline is upstream stable Linux 7.3.8. The VExpress-A9 emulator retains its separate Buildroot configuration. [Hardware evidence](hardware.md), [platform decision](decisions/0002-rainier-kernel-baseline.md)

| Execution environment | Responsibility | Evidence of success |
| --- | --- | --- |
| Windows host | Read current PnP metadata and stock BB10 discovery | Sanitized composite and interface records, OS-reported model and board |
| Ubuntu build host | Cross-build and hash the emulator images | Pinned source inputs, versions, image hashes |
| Ubuntu build host | Compile Qualcomm upstream references | ARM image, MSM8960 reference DTBs, A2xx catalog and checksums |
| QEMU VExpress-A9 | Exercise kernel, initramfs and shell | Guest serial transcript with the runtime checks |
| Original Q5 | Eventual native boot | Independently observed kernel log, a BusyBox shell and demonstrated BB10 recoverability |

Keep host, emulator and phone evidence independently attributable. The Rainier board description depends on a board-specific memory map, usable console and evidence for each controller binding. The handover mechanism, kernel load address and Rainier device tree remain open. [Hardware manifest](hardware.md), [boot chain](boot-chain.md)
