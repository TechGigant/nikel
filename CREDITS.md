# Credits

- SHIFT (SHIFTPHONES) published the GPL kernel source of their MT6797 phones. The
  Wi-Fi/Bluetooth driver here is ported from it.
- Ryan Brue wrote two MediaTek fixes that the kernel series carries unchanged under his name
  (`usb: mtu3: fix system suspend in gadget mode after soft disconnect`,
  `clocksource/drivers/timer-mediatek: Enable the GPT irq before registering`).
- LineageOS, and its common device layer for mainline kernels, which this device
  configuration builds on.
- AOSP's external camera provider is the base of the camera provider here.
- Mesa and Panfrost, and the author of Mesa merge request 46050.
- MediaTek's published MT6797 sources (3.18 kernel, Android 6.0 platform code), the nikel
  kernel tree by Ruben1863 and the Vernee Apollo Lite tree by MediatekAndroidDevelopers were
  read for hardware facts: addresses, pins, clocks, init sequences.
- The authors of the mainline MediaTek drivers.
