Kernel for the BlackBerry Q5 (SQR100-3), for a card that already has Rainier Linux.
A new card does not need this: the card image has the same kernel.

Kernel and modules have to come from the same release, so do both steps:

1. In Linux on the phone, as root:
      tar xzf modules-7.3.8.tar.gz -C /usr && depmod 7.3.8
2. Copy rainier-boot.bundle over the one in the folder "linux" of the card's first
   partition, go back to BB10 and start Linux again.

linux.config is the configuration. The source is in the sources zip of the release.
