First release: Debian 13 with Linux 7.3.8 on the BlackBerry Q5, started from the phone itself. BB10 stays installed.

**Only for the SQR100-3 with BB10 10.3.3.3216, rooted with AutoRoot v4.** Follow the [how-to in the README](https://github.com/xaksh/rainier-linux#install-it-on-your-q5). Rooting erases the phone, and flashing the card erases the card, so back up first.

| File | What it is |
| --- | --- |
| `rainier-linux-v0.1-sdcard.zip` | The system. Write it to a microSD card of 4 GB or more, without unzipping |
| `rainier-linux-v0.1-start-linux-app.zip` | The BB10 app that starts Linux, with an installer for Windows, macOS and Linux |
| `rainier-linux-v0.1-kernel.zip` | Kernel and modules alone, to update a card later. New users do not need it |
| `rainier-linux-v0.1-sources.zip` | Sources of the kernel and BusyBox, build scripts, list of Debian packages |
| `SHA256SUMS.txt` | Checksums |

### Tested
On one SQR100-3: the app installed with the included Windows installer, started this kernel from BB10. The card's system ran on the same phone with both desktops, Wi-Fi, SSH, apt and both cameras; sound and Bluetooth start.

### Not tested
- **Starting from a blank card written with this image.** The image was started in an emulator, and its system on the phone from a folder of another card. If you try it, please open an issue and say how it went.
- The installer on macOS and Linux.
- Any other Q5 model. The app stops there.

### Good to know
- No calls, no texts, **no emergency calls** while Linux runs.
- No lock screen and no password on the phone itself. SSH only accepts your own key.
- Wi-Fi, Bluetooth and camera files are not included. They belong to their makers, so the app copies them from your own phone.
- No warranty. You do this at your own risk.

Built on [bb2droid](https://github.com/meowingwhitey/bb2droid) (Apache-2.0). Licences: [THIRD-PARTY.md](https://github.com/xaksh/rainier-linux/blob/main/docs/THIRD-PARTY.md).
