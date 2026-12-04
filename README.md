# nikel

LineageOS 24.0 (Android 17) on a mainline Linux kernel (v7.4-rc5) for the Xiaomi Redmi Note 4
with the MediaTek chip: "nikel", MT6797 (Helio X20).

This repository has the Android device configuration, the Wi-Fi/Bluetooth and suspend
modules, the installer and the build scripts. The kernel is at https://github.com/TechGigant/linux-nikel.

Unofficial, made by one person and tested on one phone. It is a developer preview: read
[SAFETY.md](SAFETY.md) before you install it.

It does not work on "mido", the Snapdragon Redmi Note 4.

## Supported units

Xiaomi built nikel with three panels and three touch controllers. One combination has run
this system:

| Part | Tested | In the kernel, never run |
|---|---|---|
| Panel | BOE NT35532 (`nt35532_fhd_boe_vdo_lcm`) | Tianma NT35596 (`nt35596_fhd_tianma_phantom`, `..._phantom_2`) |
| Touch | Goodix GT915L | FocalTech FT5346, Atmel maXTouch |

The installer stops on an untested panel or touch controller unless you pass
`--experimental`. To see what you have, on MIUI with USB debugging on:

    adb shell cat /proc/cmdline     # lcm=<panel name>
    adb shell cat /proc/tp_info     # touch controller

or run `./nikel-install --release <release> --check-only`, which writes nothing.

## Status

| Part | State | Notes |
|---|---|---|
| Display, GPU | works | Panfrost, OpenGL ES, no Vulkan |
| Touch, keys | works | double tap to wake |
| Wi-Fi | partial | client mode; no hotspot, Wi-Fi Direct or 802.11w |
| Bluetooth | partial | audio to a speaker works; no call audio |
| Cameras | partial | preview, photos up to 2104x1560, video, flash |
| Audio | partial | loudspeaker, earpiece, headphones, microphone; no headset microphone or buttons |
| Sensors | works | accelerometer, gyroscope, compass, light, proximity |
| Charging, battery gauge | works | charges to 4.2 V (see SAFETY) |
| Suspend | works | needs Xiaomi's suspend microcode, which the installer takes from the ROM |
| LED, key backlight, vibrator, IR | works | |
| USB | partial | adb; host mode untested |
| Recovery | works | LineageOS recovery |
| Encryption | works | file-based, software keys |
| SELinux | permissive | no device policy yet |

Not supported: mobile network (calls, SMS, data), GPS, fingerprint, FM radio, hardware video
codecs.

Known problems: the built-in browser stops YouTube after about a minute (Firefox is fine),
and now and then the phone is gone from USB after a wake-up until it is restarted.

## Unfinished work

Two directories hold work that is not built or installed, for anyone who wants to continue it:
`gnss/`, the start of an open replacement for MediaTek's GPS library, and `fingerprint/`, a
fingerprint service that works only when the kernel is started from RAM. Each has a README.

## Downloads

- Complete package: finished images and the installer. It contains files from Xiaomi's ROM
  (device tree, connectivity firmware, suspend microcode, camera tuning).
- Sideload zip: the same images for the recovery's "Apply update".
- Source release: images with nothing of Xiaomi's inside. The installer takes the files
  above from Xiaomi's ROM (MIUI V10.2.1.0.MBFMIXM), which you supply.

Wi-Fi calibration and the Wi-Fi and Bluetooth addresses are read from your phone at boot.
They are in no image.

## Documents

- [SAFETY.md](SAFETY.md): what is written to the phone, and the security state
- [INSTALL.md](INSTALL.md): installing, updating, going back to MIUI
- [BUILD.md](BUILD.md): building from source
- [HARDWARE.md](HARDWARE.md): each part and its driver
- [NOTICE](NOTICE), [CREDITS.md](CREDITS.md)

## Licence

Own code: Apache-2.0. Kernel and kernel modules: GPL-2.0. Files from AOSP keep Apache-2.0.
See [NOTICE](NOTICE). No warranty.
