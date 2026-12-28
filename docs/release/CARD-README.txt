Rainier Linux for the BlackBerry Q5 (SQR100-3)

This folder belongs to the Start Linux app in BB10.

rainier-boot.bundle   the kernel the app starts
wifi.txt              optional, you make it: line 1 the name of your Wi-Fi, line 2 the
                      password. Linux reads it once at its next start and deletes it.
authorized_keys       optional, you make it: your SSH public key, to log in as root
                      over USB or Wi-Fi. Read once and deleted, too.
bb10-*                Wi-Fi, Bluetooth and camera files the app copies from your own
                      phone's BB10. Do not pass them on.

Guide: https://github.com/xaksh/rainier-linux#install-it-on-your-q5
