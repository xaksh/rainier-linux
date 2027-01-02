# Auto-launch Rainier 5-second boot splash + Wi-Fi + Bluetooth + i3 on tty1 (once per boot)
if [ "$(tty 2>/dev/null)" = "/dev/tty1" ] && [ ! -f /run/q5-booted ]; then
    touch /run/q5-booted
    export HOME=/root
    cd /root
    hostname q5
    dmesg -n 1 2>/dev/null || true
    # Phase 4b: cut idle microSD writes (PIO-mode SDCC3: ~52 IRQ/s -> 0)
    mount -o remount,noatime,commit=60 / 2>/dev/null || true
    sysctl -q -w vm.dirty_writeback_centisecs=3000 vm.dirty_expire_centisecs=6000 2>/dev/null || true
    # this phone's own files, keys and Wi-Fi from the card's first partition
    /usr/local/bin/q5-card-setup >/run/q5-card-setup.log 2>&1
    # The kernel carries no Wi-Fi firmware and looks for it before this system is
    # there: then the Wi-Fi chip is started once more, now with the files at hand.
    if [ -e /sys/class/net/wlan0 ]; then
        /usr/local/bin/wifi-up >/run/wifi-up.log 2>&1 &
    elif [ -s /lib/firmware/brcm/brcmfmac4334-sdio.bin ]; then
        /usr/local/bin/sdio-reset >/run/wifi-up.log 2>&1 &
    fi
    setsid /usr/local/bin/wifi-watchdog </dev/null >/dev/null 2>&1 &
    # Boot #40: pocket sleep also puts the panel to sleep (DCS, -45 mW measured)
    echo 1 > /sys/module/rainier_fb/parameters/panel_sleep 2>/dev/null
    # the whole panel and its supply off in the pocket (docs/SUSPEND.md)
    echo 1 > /sys/module/rainier_fb/parameters/panel_off 2>/dev/null
    /usr/local/bin/bt-up >/run/bt-up.log 2>&1 &
    # the speaker and microphone paths and levels (play, rec, vol)
    # and then the sound server; in the background, so a fault holds nothing up
    { /usr/local/bin/q5-sound init; /usr/local/bin/q5-pulse start; } >/run/q5-sound.log 2>&1 </dev/null &
    /usr/local/bin/q5-splash
    exec /usr/local/bin/start-desktop >/run/startx.log 2>&1
fi
