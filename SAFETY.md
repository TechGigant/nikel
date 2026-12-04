# Safety

Installing erases the phone. This is one person's work, tested on one phone, with no
warranty: it can lose your data or leave the phone unusable.

## What is written

| Action | Partitions |
|---|---|
| Written | `cust` (firmware store), `recovery`, `boot`, and `system`, which becomes Android's "super" holding system, system_ext, product and vendor |
| Erased | `userdata`, `cache`, `metadata` (not with `--update`) |

Nothing else. The partition table, preloader, bootloader (`lk`), TEE, `nvram`, `nvdata`,
`proinfo`, `protect1/2`, `seccfg`, `logo` and the rest stay as Xiaomi shipped them, and the
installer refuses a phone whose partition table is not the stock one.

The kernels enforce this as well. The recovery's kernel refuses writes to any eMMC partition
other than `boot`, `recovery`, `system`, `cust`, `cache`, `metadata`, `userdata` and `para`;
the installed system's kernel allows only `userdata`, `cache`, `metadata` and `para`. (`para`
is where the bootloader reads its messages; Android uses it as "misc".)

## Backup

Before the first write the installer copies 17 partitions to the PC and compares each copy
with the phone: `proinfo`, `nvram`, `nvdata`, `nvcfg`, `protect1`, `protect2`, `seccfg`,
`para`, `lk`, `lk2`, `logo`, `tee1`, `tee2`, `keystore`, `oemkeystore`, `boot`, `recovery`.

It holds your IMEI and radio calibration. Keep it and keep it private. It is not a backup of
your data, and the installer has no restore function. The sideload zip makes no backup.

## What has been tested

On the author's phone the installer has run in all three modes (`--check-only`, `--update`,
full install on stock partitions), and the sideload zip both on a phone that already ran this
system and straight from MIUI. Going back to MIUI with the commands in INSTALL.md was done
twice, and MIUI started. Not tested: the installer on Windows beyond the first contact with
the phone, and continuing an interrupted run.

Do not interrupt a write or an erase. The bootloader reads part of `boot` even when it starts
an image from RAM, so a half-written `boot` may stop the recovery from starting that way.

## Security

Do not rely on this build for anything private.

- a `userdebug` build (signed with the author's own keys, not the public test keys)
- SELinux permissive
- unlocked bootloader, no verified boot
- file-based encryption with keys protected only by the lock-screen secret, in software
- preloader, bootloader, TEE and connectivity firmware are Xiaomi's from 2018
- the Wi-Fi/Bluetooth driver is a 2018 vendor driver without a security review
- Spectre-v2 is not mitigated on the two Cortex-A72 cores

## Battery

The battery is charged to 4.2 V, not Xiaomi's 4.4 V, to go easy on old cells; the gauge reads
100 % there. Charging stops at 45 C and below 0 C, and the phone powers off at 60 C.

## CPU voltages

The kernel uses one of the four voltage tables of MediaTek's reference kernel (the "M" set),
the one Xiaomi's kernel runs on the author's unit. MediaTek picks the set by a chip grade in
the e-fuses; this kernel does not read it. A unit that needs another set may be unstable
under load.

## Untested hardware

The Tianma panels and the FocalTech and Atmel touch controllers have never run this system.
With `--experimental` you may end up with a black screen or no touch. Camera tuning exists
only for the O-film camera modules.
