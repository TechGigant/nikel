<!-- SPDX-License-Identifier: Apache-2.0 -->
# Installer

`nikel-install` installs a release on the phone; `INSTALL.md` in the root of the repository
describes it. `sideload/update-binary` is the script inside the sideload zip.

# nikel-extract

The source release contains no files of Xiaomi or MediaTek. `nikel-extract` takes the few
the phone needs from Xiaomi's ROM on your PC (`nikel-install --rom` runs it for you):

- connectivity firmware (`WMT_SOC.cfg`, `ROMv3_patch_1_0_hdr.bin`, `ROMv3_patch_1_1_hdr.bin`,
  `WIFI_RAM_CODE_6797`) and the suspend microcode (`pcm_suspend.bin`), from the system image
- camera tuning (`mt6797-cam-rear.bin`, `mt6797-cam-front.bin`), computed from the tables in
  `libcameracustom.so`
- the stock device tree, from `boot.img`

It needs Linux, Python 3.7 or newer, e2fsprogs (`debugfs`, `mke2fs`), `brotli` for a recovery
ROM, and about 3 GB of disk space while it runs. No root; nothing is mounted.

    ./nikel-extract nikel_global_images_V10.2.1.0.MBFMIXM_..._6.0_global_....tgz -o out
    ./nikel-extract miui_HMNote4Global_V10.2.1.0.MBFMIXM_..._6.0.zip -o out

| Output | What |
|---|---|
| `out/firmware/` | the firmware and camera tuning files |
| `out/stock.dtb` | the stock device tree |
| `out/cust.img` | ext4 image (32 MiB) with `firmware/`, for the phone's `cust` partition |

Every file is checked against `nikel-blobs.txt` (size and SHA-256), made from MIUI
V10.2.1.0.MBFMIXM. If one differs the tool stops. `--allow-unpinned` goes on with a warning;
that is untested. `--keep` leaves the unpacked images in `out/tmp-*`, `--pins FILE` uses
another list.

The camera tuning is that of the O-film modules (sensor IDs 0x30c7 and 0x5e84). The ROM has
two more sets per camera; a line in `nikel-blobs.txt` selects the ID.
