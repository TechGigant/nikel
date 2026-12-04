# gnss

The start of an open replacement for MediaTek's GPS library on the MT6797 (Xiaomi Redmi Note 4
MTK, "nikel"). Unfinished and experimental. It is not built into the system and there is no
Android HAL.

The GNSS part of the connectivity chip only measures. The host loads its firmware, tells it
every second what to search for, and computes the position. This library does the first two:
it boots the DSP, runs a cold-start search and decodes what comes back (per-channel
measurements and GPS/QZSS navigation subframes). On the phone it tracked up to four GPS
satellites. Reception is weaker than it should be and the cause is not known.

Missing: computing a position, ephemeris decoding, aided starts, GLONASS/BeiDou/Galileo
navigation data, NMEA output, saved state, sleep and wake.

    lib/     libnikelgnss (API: lib/nikel_gnss.h)
    tools/   nikel-gnss-cli, nikel-gnss-replay, extract_dsp_fw.py
    tests/   make check

## Build

The library is C11 and needs only libc and libm: no threads, no heap, no file descriptors. The
caller feeds bytes and its clock and gets callbacks. API: `lib/nikel_gnss.h`.

    make                                      # native build in build/native/
    make check                                # all tests, then again under ASan + UBSan
    make CROSS=aarch64-linux-gnu- STATIC=1    # for the phone, in build/aarch64-linux-gnu/ (static glibc)
    make CC="zig cc -target aarch64-linux-musl" STATIC=1 O=build/musl   # the same with musl

Fedora's `aarch64-linux-gnu-gcc` has no C library of its own; the Makefile then uses the one in
`/usr/aarch64-redhat-linux/sys-root` (`SYSROOT=` overrides). Where libubsan is missing, the
sanitizer build traps on undefined behaviour instead of printing a report.
`QEMU=qemu-aarch64-static make run-tests` runs a cross build.

The replay tests need recordings of the link (`CAPDIR=`). Recordings contain the receiver's
position and are not published, so these tests are skipped.

## Running

    nikel-gnss-cli [--seconds N] [--dump FILE] [--prns 1-32] [--device /dev/stpgps] [-v] FIRMWARE

It needs a kernel with `/dev/stpgps` (MediaTek's connectivity driver with the GPS character
device) and the GNSS antenna amplifier enabled; neither is part of this directory. Opening the
device powers the GNSS part up, closing it powers it down. The tool prints one line per epoch
(`G<prn> <C/N0> <tracking stage> <Doppler Hz>` per channel) and one per navigation subframe. On
exit it sends the stop command, reads for another 200 ms and closes.

`--dump` records every frame in both directions. Such a recording holds your position once
satellites are tracked: keep it private. `nikel-gnss-replay FILE` runs a recording through the
library offline.

## Firmware

The DSP firmware (61 KB) belongs to MediaTek and is not included. Extract it from your own copy
of `libmnl.so` (`/system/lib/libmnl.so` in the stock system image):

    python3 tools/extract_dsp_fw.py <libmnl.so>

and pass the MT6797 image (ending in "MT6797_DSP_0057_0126") to `nikel-gnss-cli`.

## Licence

Each file carries an SPDX line: BSD-2-Clause or Apache-2.0.
