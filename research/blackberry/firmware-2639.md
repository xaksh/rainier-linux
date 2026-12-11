# Q5/Q10 BB10 10.3.2.2639 archive inventory

The operator supplied `Q10_10.3.02.2639_SQN100-1-2-3-4-5.7z`. It contains one Windows executable, `Q10_10.3.02.2639_SQN100-1-2-3-4-5.exe`. The executable was extracted as data into ignored `artifacts/firmware-2639/` for offline examination. No device operation took place.

| File | Size in bytes | SHA-256 |
| --- | ---: | --- |
| 7-Zip archive | 1,582,274,407 | `8426f7ba194b96972375621fe551f48ab39535f256995dbbc6bfb01af32ef98d` |
| Autoloader executable | 3,069,064,696 | `aa36d3f64ee6302fc094fb59c259780774cfdf66cfc4b6c55bc74440554b9dc0` |
| OS component range | 3,029,271,480 | `73bdd160ceaf11c34164cc5ec9217455bfc0afd70e212cb49956fcfbdb2cab1e` |
| Radio component range | 30,540,608 | `a074222b0b5d7999fa05c5016ca71bd8fc2c595c4aa391a2702c5d023e499f45` |

The executable has a PE header, a BlackBerry autoloader offset table and two QCFM component ranges. The offsets are decimal byte offsets from the beginning of the executable. The offline decoder used the published Sachesi extractor's offset table layout and content markers. [Sachesi parser at the reviewed revision](https://github.com/xsacha/Sachesi/blob/465ad3627ef29ec527576d089f5ec4ee5ed98ce7/src/splitter.cpp)

| Observation | Executable offset | Evidence |
| --- | ---: | --- |
| OS component start | 9,252,608 | QCFM filesystem and OS records, including `fs-os` |
| Rainier HSPA Wi-Fi configuration lead | 20,477,447 | Filename `bcm_cfg_bcm4334_rainierHSPA_5.ini` occurs in the OS component |
| OS version | 36,274,941 | Embedded `10.3.2.2639` |
| OS build ID | 108,361,039 | Embedded `Build ID: 857461` |
| Q5 model string | 826,253,607 | `SQR100-3` in a block with `Q5DeviceDescriptor` and `Q5` |
| OS package family | 3,008,479,448 | `qc8960.factory_sfi` in the QNX package ID |
| Radio component start | 3,038,524,088 | Radio type marker and `fs-radio` |
| Radio version | 3,043,704,001 | Embedded `10.3.2.2640` |

The embedded OS, build and radio match the handset's About reading. The SQR100-3 string corroborates the historical Q5 package-family mapping. The Rainier HSPA filename makes BCM4334 a candidate for the detailed board inventory. The actual R094 selection, fitted Wi-Fi device and applicability of each firmware component remain open. [Handset identity](../../docs/hardware.md), [Historical compatibility map](https://forums.crackberry.com/blackberry-10-os-f269/blackberry-os-archive-943672/index12.html)

Windows reported the executable wrapper as `NotSigned` for Authenticode. No independently trusted checksum was found for the archive. The local hashes identify the supplied bytes. The authenticity of the embedded firmware, exact board compatibility and successful return to stock remain unverified. [Recovery status](../../docs/recovery.md)

## QNX startup inventory

The OS QCFM table's type-8 partition begins at executable offset `9253000` and spans `10682368` bytes. Its SHA-256 is `4e29b74415a1d47839b972dee3c58ea1676ff87b6e2027803a301dcb9b67937c`. The startup signature occurs once within that partition, at `9898700`. The startup size field is `672004`, which places the stored filesystem stream at `10570704`, within the same partition. [QCFM table parser](https://github.com/xsacha/Sachesi/blob/465ad3627ef29ec527576d089f5ec4ee5ed98ce7/src/splitter.cpp), [startup header parser](https://github.com/xsacha/Sachesi/blob/465ad3627ef29ec527576d089f5ec4ee5ed98ce7/src/fs/ifs.cpp)

| Executable offset | Observation | Scope |
| ---: | --- | --- |
| 10524018 | `R094` in a list containing several board labels, including `R092`, `R093` and Classic variants | Confirms R094 appears in the shared boot image. The board-specific selection remains open. |
| 10544528 | `startup-msm8960` beside a `ser8x60` option | Candidate startup and early-console evidence. Which controller and pins R094 uses remains open. |
| 13023737 | `sdcc3` near an SD/MMC driver fragment | Controller lead. Slot routing, card detection and power on R094 remain open. |

The [decoded IFS inventory](r094-ifs.md) traces the board configuration library alias and the console path to named records. Keep independent firmware provenance and recovery validation open in parallel.
