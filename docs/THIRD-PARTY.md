# What a release contains, and whose work it is

Scripts, documents and glue code of this project: MIT, `LICENSE`. Everything else keeps its own licence:

| Part | Where | Licence | Source |
| --- | --- | --- | --- |
| Linux 7.3.8 with the patches and drivers of `kernel/` | boot bundle, kernel modules | GPL-2.0-only | sources zip of the same release |
| BusyBox 1.37.0 | the small start system inside the kernel | GPL-2.0-only | sources zip of the same release, with its configuration |
| Debian 13 (trixie) packages, unchanged | card image | per package: `/usr/share/doc/PACKAGE/copyright` on the phone | `debian-packages-*.txt` in the sources zip has every package and version; [snapshot.debian.org](https://snapshot.debian.org) keeps the source of each |
| Mesa 25.0.7 with `mesa/patches/` | card image, `/opt/mesa-fd225*` | MIT | [mesa3d.org](https://archive.mesa3d.org/mesa-25.0.7.tar.xz), build steps in `docs/GPU.md` |
| Adreno 225 microcode `a225_pfp.fw`, `a225_pm4.fw` | card image, `/usr/lib/firmware/qcom` | Qualcomm's terms, `LICENSE.qcom` and `NOTICE.qcom` next to the files | linux-firmware |
| [bb2droid](https://github.com/meowingwhitey/bb2droid): hand-off tools and payload, parts of the Start Linux app | boot bundle, app | Apache-2.0, `NOTICE.txt` and `LICENSE-Apache-2.0.txt` in the app | the project itself, commit `17f6313`; changes in `bb10-app/` |
| DejaVu fonts, drawn into the app | app | `FONT-LICENSE.txt` in the app | dejavu-fonts.github.io |
| Rust crates of the camera app | card image, `/usr/local/bin/camera` | MIT, Apache-2.0, BSD or Zlib | names and versions in `tools/camera/Cargo.lock` |

**Not in any release:** the Wi-Fi firmware and settings, the Bluetooth firmware and the rear camera's
patch. They belong to Broadcom, BlackBerry and ST, who gave no permission to pass them on. The Start
Linux app copies them from the phone's own BB10 to the card, where Linux picks them up. For the same
reason do not share an image of a card you have used: it has these files, your keys and your Wi-Fi.
