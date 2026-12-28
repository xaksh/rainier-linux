# Cameras

Both cameras take photos (2026-12-27). `camera` is the app with a live preview,
`photo` and `photo front` take one picture from the terminal. Pictures go to
`~/Pictures`.

| | Front | Rear |
| --- | --- | --- |
| Sensor | Aptina A2030, 2 MP (VERIFIED: ID `0x1501` at I2C `0x36`) | ST VB6955, 5 MP (VERIFIED: ID `0x03BB` at I2C `0x1B`) |
| Lens driver | fixed focus | DRV201 type (INFERRED: register layout) at I2C `0x0E`; moves from about 250 of 1023 |
| Reset (active low) | TLMM 54 | TLMM 76 |
| Receiver | CSIPHY1 / CSID1, 1 lane | CSIPHY0 / CSID0, 2 lanes |
| Settle count (177.78 MHz) | 14 | 29 (chosen, not BB10's value, which is UNKNOWN; error-free) |
| VFE clock | 76.8 MHz (PLL8) | NS `0x00FE0401`, MD `0x1FD` (PLL2), as in BB10 |
| Frame from the sensor | 1612x1208 | 2608x1952, or 1312x976 binned; the last 8 columns are not picture (12 when binned) |
| Black level (10 bit) | 42 | 66 |
| Colour order | GRBG | GRBG |

Shared (VERIFIED by reading the phone while BB10's Camera app ran each camera):
TLMM 2 and 3 high as power switches, TLMM 5 as CAMCLK0 (16 MHz), L16 at 2.80 V
(`0x00AAB980 0x0010012C`), L29 at 1.80 V (`0x009B7740 0x00100096`), I2C on TLMM
20/21, PLL2 at 800 MHz for the 177.78 MHz CSI clock. The I2C pull-ups are
powered with the camera: both lines read low while it is off.

## Install

    scripts/build-camera.sh        # in WSL: module and app
    scripts/extract-vb6955-patch.py libOsprey_VB6955_5M_Bayer.so rainier-vb6955.bin

The rear sensor needs a 662-byte patch and two small tables from BB10's own
library on the phone. They are ST's, so they are not in this repository: extract
them from your phone and put the file in `/lib/firmware`. The module goes to
`/lib/modules/$(uname -r)/extra` (then `depmod`), `camera` to `/usr/local/bin`
with a link `photo` to it.

## Driver

`kernel/rainier_cam.c` is a loadable module for bring-up, not a V4L2 driver. It
powers the camera for one command and puts pins, clocks and supplies back. The
receiver sequence and A2030 tables come from bb2droid (BlackBerry Classic); the
VB6955 register values are the ones BB10's library writes, found by running its
functions in an emulator.

    cd /sys/kernel/debug/rainier_cam
    echo "probe rear" > ctl                  # sensor ID
    echo "grab rear-half bars" > ctl         # test pattern
    echo "grab rear 5900 2048 420" > ctl     # lines (16.85 us), gain in 1/256, focus
    echo "grab front 8000 2000" > ctl        # lines (24.8 us), gain
    cat report; cat frame > photo.raw

Decode raw frames with bb2droid's `tools/camera-probe/raw2png.py --packing qcom10`.

The `live` file next to `ctl` keeps a camera running: open it, write `start
rear-half 1900 1024 420`, read whole raw frames, write `set LINES GAIN [FOCUS]`
or another `start`, close it to switch the camera off. This also happens when
the program dies. Measured: 30 frames/s, 7 ms of CPU to read a binned frame,
about 0.3 s to change to full size and get a frame. The frames are polled, there
is no interrupt.

Two things the hand-off leaves: PLL2 may already run (then the module uses it and
leaves it on), and both VFE SMMU contexts had BB10's translation on (the module
switches it off, otherwise the frame would go through stale page tables).

After a `q5-kexec` restart and suspends with the crystals off PLL2 was found
stopped. It has to be started out of reset first, then bypass off, as the 8960
tree does (bb2droid's patch 0122). VERIFIED on 2026-12-28 in that state: bypass
first never locked, reset first locked 54 times out of 54.

## App

`tools/camera` is written in Rust, without a toolkit. In Sway the GPU draws the preview
from the raw frame (`src/gl.rs`), in i3 the CPU does and shows it through X11.
`CAMERA_CPU=1` asks for the second way in Sway too.

| | Key | Touch |
| --- | --- | --- |
| Take a photo | space, enter | round button |
| Front or rear | f, arrows left and right, SYM + space | left button, swipe |
| Focus on a spot (rear) | | tap the picture |
| Brighter, darker | volume keys | |
| Last photo | v | right button |
| Close | q, backspace, escape | cross |

- Brightness: gain first in the preview, exposure time first in the photo, in
  steps of 10 ms against 100 Hz lamp flicker. The preview stays at 1/20 s or
  shorter and is brightened by software in the dark; a photo goes up to 1/8 s.
- Focus: at the start, on a tap, and when the middle of the picture changes a lot.
- Photos are developed in the background, about one per second can be taken.
- The camera is off while the phone sleeps or the app is on a hidden workspace.
- `CAMERA_FPS=1` shows the frame rate, `CAMERA_DEBUG=1` prints the focus values.

## Open

- Turning the picture when the phone is held sideways.
- The rear sensor's calibration memory (BB10 reads it), lens shading, flash.
- Noise reduction: photos in dim rooms are grainy.
- A V4L2 driver, needed for other camera applications.
