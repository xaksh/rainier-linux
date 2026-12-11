# ADR 0001 · Build the emulated baseline and defer the phone kernel decision

**Status** Accepted for the emulator, 2026-12-06. [ADR 0002](0002-rainier-kernel-baseline.md) resolves the deferred Rainier kernel decision.

**Context.** Windows exposes a running BlackBerry USB configuration. The exact retail variant is known. Silicon sources disagree in scope, and a verified way to load another kernel on this unit remains unknown. [Hardware evidence](../hardware.md), [kernel comparison](../../research/qualcomm/silicon-and-boards.md)

**Decision.** Use a pinned Buildroot build for the VExpress-A9 and its upstream DTB to validate the ARMv7 Linux userspace, kernel packaging and shell test. Do not choose a Rainier kernel fork or publish a board DTS yet. Compare upstream, community Qualcomm and historical downstream support against identified silicon and early-console dependencies when the [five open questions](../research-log.md) have sufficient evidence.

**Consequence.** The emulator build can advance while offline research continues. Changing the target board later requires board configuration, its own validation and independent boot evidence. No emulator DTB, peripheral address or load layout is a default for the handset.
