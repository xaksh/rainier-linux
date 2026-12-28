# Notification LED

The light above the screen is three LEDs, red, green and blue, on the RGB outputs of the
PM8922. State 2026-12-28, kernel #32.

| Part | State |
|---|---|
| `kernel/rainier_led.c` | VERIFIED by eye: red, green, blue, white and orange |
| Charging light in `q5-powerd` | VERIFIED by eye: green when full, dark after unplugging, green again after plugging in. The change from orange to green in a real charge is not seen yet |
| Light around a suspend | the driver switches it off for suspend; after 7 suspends (kernel #33) it is set to green again (VERIFIED from the driver, not by eye) |
| After a restart | VERIFIED: `q5-powerd` loads the driver and sets the light |
| Messages | nothing uses the light for them yet |

## Use

    echo 255 > /sys/class/leds/red:status/brightness      # also green:status, blue:status; 0-255

`q5-powerd` shows orange while charging, green when full (from 98 %, until below 95 %) and
nothing on battery.

- `touch /run/q5-led-hold`: `q5-powerd` leaves the light to other programs until the file is gone.
- `touch /etc/rainier/led-off`: no charging light at all.

## Build and install

Built with the kernel since #33 (`CONFIG_RAINIER_LED=m`); `q5-powerd` loads it. To build only the
driver: `bash scripts/build-led.sh` in WSL.
`insmod rainier_led.ko probe_only=1` only logs the registers.

## What the hardware wants

The registers come from bb2droid's driver for the Classic (patch 0142, GPL-2.0-only), which got
them from BB10's own driver. On the Q5 they were found in the same state after the handoff.

| Item | Value |
|---|---|
| LPG bank and gate bit in `0x12D` | red 5 / bit 2, green 4 / bit 1, blue 3 / bit 0 |
| Clock, `0x140` | `0x40` (32 kHz). BB10's `0x6A` (19.2 MHz) stays dark after the handoff on the Classic; not tried on the Q5 |
| Order | start the bank (`0x13C` bits 3:2), then the value (`0x13F`), then the gate |
| Values at full | red `0x36`, green `0x20`, blue `0x19`: white by eye. The Classic's `36`/`26`/`26` looked cyan |

**Wait after a bank.** Without a pause, setting up red and then green 0.16 ms later left red
dark, although the driver had set it to full (VERIFIED by eye). With 5 ms after the start of the
bank and 5 ms after its value, the same steps gave orange. The likely reason is that the value
was not taken over from the slow clock yet when the next bank was selected (INFERRED).

Looked at from straight above, the three colours can be seen separately; they mix from a distance.
