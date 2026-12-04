# Installing

Read [SAFETY.md](SAFETY.md) first. Installing erases the phone.

You need:

- a Redmi Note 4 with the MediaTek chip ("nikel") and an unlocked bootloader (Xiaomi's own
  procedure; not described here)
- a PC with Python 3, `adb` and `fastboot`
- a charged battery

Switch the phone off, hold Volume-Down and Power until the fastboot screen appears, and plug
it in. `fastboot devices` must list it. With several devices attached, add `--serial`.

## With the installer

Unpack the complete package and run:

    ./nikel-install --release .

The installer starts a recovery from RAM, checks the phone (model, partition table, panel,
touch controller), copies 17 partitions to the PC as a backup and asks you to type `install`.
Until then nothing has been written. It then writes `cust`, the system partitions, `recovery`
and `boot`, erases `userdata`, `cache` and `metadata`, reads back what it wrote and restarts
the phone. The first start takes about two minutes.

| Option | Meaning |
|---|---|
| `--release DIR` | the unpacked package or source release |
| `--rom FILE` | Xiaomi's ROM, for a source release |
| `--check-only` | check the phone and make the backup, write nothing |
| `--update` | keep data, on a phone that already runs this system |
| `--experimental` | go on with an untested panel or touch controller |
| `--boot-messages` | show kernel and system messages during start, not the logo |
| `--serial S` | pick one of several attached devices |
| `--work DIR`, `--backup DIR` | working and backup directories |
| `--allow-unpinned` | accept another ROM version (untested) |
| `--prepare-only` | build the images, do not contact the phone |
| `--make-package ZIP` | write a complete package from a source release and a ROM |

### Windows

Only the complete package works on Windows. Install Python 3 from python.org, unpack
Google's `platform-tools` into the package folder and start `install.bat`.

Windows needs a driver for each of the phone's modes. Google's USB driver covers the
recovery but not the bootloader's fastboot mode (USB ID 18d1:d00d): in the Device Manager
choose Update driver, pick from a list, Android Device, Android Bootloader Interface.

On Windows the installer has only been run up to its first contact with the phone.

### From the source release

    installer/nikel-install --rom <Xiaomi ROM> --release <unpacked release>

The ROM is MIUI V10.2.1.0.MBFMIXM (global), as fastboot ROM (`.tgz`) or recovery ROM
(`.zip`). The installer takes the firmware and the stock device tree out of it on your PC and
checks each file against `installer/nikel-blobs.txt`. This needs Linux with e2fsprogs, and
`brotli` for a recovery ROM.

## With the sideload zip

The zip makes no backup and does not check panel or touch controller.

1. Take `recovery.img` out of the zip and start it: `fastboot boot recovery.img`
2. On the phone choose Apply update, Apply from ADB. On the PC:
   `adb sideload <package>-sideload.zip`
3. Coming from MIUI: Factory reset, Format data. Then Reboot system now.

Coming from MIUI the recovery prints a few red lines about "logical partition metadata"
before the script starts. That is expected: MIUI's `system` partition has no such table yet.

## Updating

Bring the phone to fastboot mode and run the installer with `--update`, or sideload the new
zip without formatting data. There are no over-the-air updates.

## If the installer stops

Before you typed `install`, nothing was written: restart the phone.

If it stops while writing, do not restart the phone. Run the installer again with the same
arguments; when it finds the phone in the recovery's fastboot it writes everything again
(untested). If the phone was restarted anyway, bring it to the bootloader's fastboot mode
and start over.

## Back to MIUI

Xiaomi's fastboot ROM has the stock images. Its `flash_all.sh` also rewrites the bootloader,
TEE, modem and logo, which this project never touched. To restore only what was changed:

    fastboot flash system images/system.img
    fastboot flash cust images/cust.img
    fastboot flash recovery images/recovery.img
    fastboot flash boot images/boot.img
    fastboot flash cache images/cache.img
    fastboot flash userdata images/userdata.img
    fastboot erase metadata

The author went back this way twice, and MIUI started.
