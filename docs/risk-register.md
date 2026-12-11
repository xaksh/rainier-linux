# Risk register

| Risk | Consequence | Control and closure evidence |
| --- | --- | --- |
| Confusing Q5 variants or misreading release vs OS | Incorrect firmware, board tree or silicon assumptions | Match SQR100-3 / RFT81UW, OS, radio and internal board identity. |
| Unverified recovery or obsolete services | Loss of BB10 installation or user data | Keep initial work host-side. Apply the [recovery gate](recovery.md) before a physical experiment. |
| Unknown ownership of RAM, peripherals or power rails | Corrupted state, data loss or thermal damage | Keep these fields UNKNOWN until matched source and independent evidence agree. |
| Reusing a PlayBook, Classic or QEMU result as Q5 proof | Misleading milestone and unsafe implementation | Archive distinct board IDs, images, logs and scope for each result. |
| Committing identifying material or vendor software | Privacy or licence breach | Collect fields by allowlist. Use ignored private directories or offline storage outside Git. Review every staged file. |
| Confusing a host network driver with a debug channel | Invalid boot plan | Record host interface class and Windows error separately from phone-side function. |

See [research log](research-log.md) for precedence and current blockers.
