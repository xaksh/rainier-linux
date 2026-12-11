# QNX documentation and the legacy BB10 SDK

Reviewed 2026-12-06.

| Source | Evidence | Relevance and licence |
| --- | --- | --- |
| QNX Neutrino 6.5.0 SP1 utilities and startup documentation | VERIFIED vendor reference for named syspage sections. This is a versioned documentation archive. [pidin utility](https://www.qnx.com/developers/docs/6.5.0SP1/neutrino/utilities/p/pidin.html) · [System page structure](https://www.qnx.com/developers/docs/6.5.0SP1.update/com.qnx.doc.neutrino_building/startup.html) | Vendor documentation. Cite the applicable edition. Exact BB10 ABI, diagnostic availability and access permissions on the Q5 are UNKNOWN. |
| BlackBerry 10 Native SDK and Momentics | VERIFIED historical vendor documentation describes the IDE and a cross-compilation SDK for BB10 applications. The current vendor notice marks BB10 unsupported and the old download service closed. [BlackBerry developer slides, pp. 8–9](https://developer.blackberry.com/files/webcasts/Developing_BlackBerry_10_apps_using_Qt.pdf) · [Download notice](https://www.blackberry.com/en/secure-communications/support/download-notice) | Vendor-distributed components with separate SDK terms. No public upstream repository or current, authenticated matching SDK installer was established. Preserve original licence and component notices for any operator-supplied SDK. |
| Community BlackBerry 10 cross-compilation toolchain | VERIFIED XIAZY's public project builds BB10 applications using a QNX-targeted linker, startup objects and libraries. Commit 2026-10-11. [Source tree](https://github.com/XIAZY/blackberry10-toolchain/tree/0384a8801ffe69162e548d58898d24d8e2a88426) | No repository-wide licence identified by GitHub. Relevant if a supported BB10-native diagnostic program becomes necessary. Buildroot and the ARM Linux guest use a Linux ABI. |

## Candidate read-only observations

Where an already authorised, ordinary BB10 shell is independently available, the historical QNX utilities describe these individual queries. Record the utility output version if available and preserve an access-denied or unsupported result. The documentation establishes the meaning of fields on its documented QNX release. Actual presence and permissions require observation on the specific handset.

| Observation | Candidate query | Interpretation |
| --- | --- | --- |
| CPU entries | `pidin syspage=cpuinfo` | Capture the number of entries and the exact CPU type, flags and speeds shown. A CPU-core type alone can be common to multiple Qualcomm parts. |
| Memory ownership | `pidin syspage=asinfo` | Preserve the hierarchy, names and inclusive bounds for visible RAM and reserved areas. Gaps or RAM labels alone cannot establish memory available for Linux. |
| Timer source | `pidin syspage=qtime` | Capture available frequency and timing fields with units. Derive a Linux timer selection only after confirming the controller and binding. |
| Interrupt topology | `pidin syspage=intrinfo` | Record the returned topology and interrupt ranges. Controller model and board wiring require corroboration. |

Use the emulator or documents while an ordinary shell is unavailable. Keep raw diagnostic output private and publish a hand-reviewed component summary. The SDK documents an application-development interface. Evidence for a supported stock-Q5 kernel handover remains UNKNOWN.

## Stock user-facing diagnostics

BlackBerry's Q5 user guide documents Virtual Expert for functional checks such as the screen, keyboard, audio and buttons. Its presence on this handset has not been established. The guide supplies no method for retrieving the application processor's part number or silicon revision with Virtual Expert. [BlackBerry Q5 user guide, Virtual Expert](https://files.customersaas.com/files/BlackBerry_Q5_Guia_de_usuario.pdf#page=44)

BlackBerry documented WebGL support in its browser. A self-contained page can ask the standard WebGL API for the graphics renderer. The debug extension, when provided by the browser, exposes the driver's string. A generic renderer or unavailable context supplies no hardware identification. [BlackBerry developer webcast](https://developer.blackberry.com/files/webcasts/webworks_webcast.pdf#page=3), [Khronos extension specification](https://registry.khronos.org/webgl/extensions/WEBGL_debug_renderer_info/)
