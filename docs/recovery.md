# Recovery status

**Status: unverified for the operator's unit.** BB10 boots today. The installed model, software release, OS, build and radio version have been recorded in the [unit manifest](hardware.md). A compatible recovery package, its provenance, and a tested restoration method remain outstanding.

The installed OS changed on 2026-12-08: the operator's rooting procedure upgraded the handset to **10.3.3.3216** (live discovery, [E36](research-log.md); [capture](../research/blackberry/bb10-discovery-2026-12-08.json)). The supplied [10.3.2.2639 firmware candidate](../research/blackberry/firmware-2639.md) therefore no longer matches the installed OS, and an external source reports stock anti-rollback blocks a downgrade to 10.3.2 without a rooted NVRAM tool (UNVERIFIED). The recovery candidate is now the on-disk 10.3.3.3216 autoloader archive (`artifacts/firmware-3216`, gitignored; startup IFS decoded in E31, carrying bb2droid's profiled TZ binaries bit-for-bit) — with one open flag: the radio component's provenance (the expected radio version string was not found by raw grep; an external source attributes that to LZO compression of the radio payload and points to a bb10mt container inspection as the definitive check — UNVERIFIED). The operator confirms the flash used the stock archive and the installed radio is 10.3.3.3217 (E37); the handset boots healthy, so the bb10mt radio-container inspection remains a recovery-documentation verification, not a gate. Restoration validation is still open.

Before considering any privileged experiment:

1. Identify an original recovery source explicitly covering SQR100-3 / RFT81UW and this release. Record OS and radio component identities, checksums and vendor provenance independently. A filename or download mirror supplies only a lead.
2. Establish what the procedure erases, how user data can be backed up and restored, and which utilities and legacy services it requires. BlackBerry ended support for legacy BB10 services in 2022. [BlackBerry service notice](https://www.blackberry.com/en/secure-communications/support/end-of-life)
3. Validate the recovery path independently on compatible spare hardware or through equivalent model- and release-specific recovery evidence. Record observations, recovery artifacts, prerequisites, and the limits of validation.
4. Review the expected loss modes with the operator and obtain separate approval for the specific experiment.

M0/M1 host observations need no recovery operation. Do not test a recovery image on this handset to complete the checklist.
