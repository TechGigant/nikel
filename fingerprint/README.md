# fingerprint

An attempt to make the fingerprint sensor of the Xiaomi Redmi Note 4 MTK ("nikel") work under
mainline Linux and LineageOS. It was stopped before it was usable. Nothing here is built into
the kernel or the system, and none of it is supported.

The phone it was written on has a Goodix GF3208 on the SoC's SPI1 controller. The service
enrolled fingers and unlocked the phone, but only with a kernel started by `fastboot boot`. On
a normal start the stock bootloader hands the SPI1 controller to the secure world and the
kernel cannot reach it. Bit-banging the same pins as GPIOs works (`kernel/0007`) but takes
about 290 ms per frame, which is too slow. `kernel/0009` is an unfinished faster bit-bang
driver.

| Path | What |
|---|---|
| `android/hal/` | AIDL fingerprint service, sensor code and matcher |
| `android/sepolicy/vendor/` | its SELinux rules |
| `android/device-integration.patch` | the lines for `android/device/xiaomi/nikel` |
| `android/pffft/` | a visibility patch for LineageOS's `external/pffft`, the matcher's FFT |
| `kernel/0001`-`0007` | the kernel commits that added the sensor |
| `kernel/0008` | the commit that removed it again |
| `kernel/0009` | the unfinished bit-bang driver, a plain diff |
| `variants/` | drafts for the FPC1022 and Leadcore sensors other units have; never run on hardware |
| `tools/` | Python tools for capture and matcher tests on a plain Linux system |

The sensor delivers images of real fingers. Keep captures out of any repository.

## Putting it back

`kernel/0001`-`0007` no longer apply to the public kernel branch. The removal commit applies
in reverse and restores the same state:

    cd linux
    git apply -R ../fingerprint/kernel/0008-LOCAL-nikel-remove-the-fingerprint-sensor.patch
    git apply --exclude=config/nikel.config ../fingerprint/kernel/0009-wip-mt6797-spi-gpio-fast-bitbang.patch   # optional

Add `CONFIG_SPI_GPIO=m` (or `CONFIG_SPI_MT6797_GPIO=m` with `0009`) to `config/nikel.config`
and `CONFIG_SPI_SPIDEV=y` to `config/nikel-android.config`. Then, from this repository's root:

    git apply fingerprint/android/device-integration.patch
    cp -r fingerprint/android/hal android/device/xiaomi/nikel/fingerprint
    cp -r fingerprint/android/sepolicy android/device/xiaomi/nikel/sepolicy
    mkdir -p android/patches/external/pffft
    cp fingerprint/android/pffft/*.patch android/patches/external/pffft/

The patches were checked with `git apply --check`. The result was never built in this form.

## Licence

Apache-2.0, except the kernel patches, which carry the licences of the files they change.
