# Hardware

Each part of the phone, the kernel driver behind it and its state on the author's unit.
"Local" means the driver or the MT6797 support comes from this project's kernel series.

## SoC and power

| Part | Driver | State |
|---|---|---|
| MT6797 (Helio X20): 4+4 Cortex-A53, 2 Cortex-A72 | arm64, PSCI | all ten cores start |
| CPU frequency scaling | `mediatek-cpufreq` with local changes; schedutil | A53 clusters up to 1391 and 1846 MHz, A72 pair 304-2106 MHz; vendor default voltage tables |
| A72 cluster power | `mt6797-big-cluster` (local) | works; the pair is taken offline for suspend |
| CCI bus clock | devfreq, passive (local MT6797 data) | 286-923 MHz, follows the CPUs |
| CPU supply | DA9214 buck regulator | works |
| MT6351 PMIC: regulators, RTC, keys, AUXADC | MT6351 mfd and cell drivers, partly local | works; power key and RTC alarm wake the phone |
| Thermal | MediaTek `auxadc_thermal` with local changes, local CPU offlining cooling device; board thermistors on the SoC AUXADC | throttling from 70 C, core offlining from 80 C, power-off at 105 C |
| Suspend | out-of-tree module `nikel_spm_suspend` (this repository) with the stock SPM microcode | deep suspend works; without the microcode file the phone is left with plain suspend, which draws several times more |
| Watchdog, restart, power-off | `mtk-wdt`, PMIC | works |
| Crash log | ramoops on the vendor's console zone | works |

## Storage

| Part | Driver | State |
|---|---|---|
| eMMC | `mtk-sd` with local tuning values | works; HS200 in the Android and recovery kernels (HS400 at 192 MHz ran in tests) |
| eMMC write guard | local: the kernel refuses writes outside a list of partitions in the device tree | works |
| microSD | `mtk-sd` | UHS-I SDR104, about 70 MB/s read; under LineageOS as removable storage: untested |

## Display and graphics

| Part | Driver | State |
|---|---|---|
| Display path (OVL, COLOR, CCORR, AAL, GAMMA, OD, DITHER, RDMA, DSI) | mediatek-drm, MT6797 support local | works; six planes, colour matrix, gamma table; planes cannot scale; no IOMMU, scanout buffers come from CMA |
| Panel BOE NT35532, 1080x1920, 63 Hz | `panel-novatek-nt35532` with local additions | works; backlight through the panel; CABC switchable |
| Panels Tianma NT35596 (two variants) | same driver, local additions | experimental, never run |
| GPU Mali-T880 MP4 | Panfrost | works, 301.5-700 MHz; OpenGL ES through Mesa; no Vulkan |
| GPU supply | RT5735 buck (local driver) | works |

## Input

| Part | Driver | State |
|---|---|---|
| Touch Goodix GT915L | `goodix`, found by a local prober | works; keys below the screen (Menu, Home, Back); double tap to wake (local) |
| Touch FocalTech FT5346 | edt-ft5x06 family, found by the same prober | experimental, never run |
| Touch Atmel maXTouch | `atmel_mxt_ts`, found by the same prober | experimental, never run |
| Power and volume keys | `mtk-pmic-keys`, SoC keypad | works |
| Hall (cover) sensor | `gpio-keys` (`SW_LID`) | works |

## Connectivity

| Part | Driver | State |
|---|---|---|
| Wi-Fi (MT6797 built-in connectivity) | out-of-tree `wlan_gen3`, `mtk_wmt`, `mtk_btif` from `vendor-modules-gpl/` (MediaTek's driver from SHIFT's GPL kernel release, ported) | client mode works; hotspot, Wi-Fi Direct, TDLS off; no 802.11w |
| Bluetooth | out-of-tree `btmtk_stp` (own HCI bridge on the same stack) | works with the kernel's Bluetooth core |
| USB device | `mtu3`, MediaTek T-PHY (small local changes) | works (adb) |
| USB host (OTG) | `mtu3` dual role | in the kernel, untested |
| IR LED | `gpio-ir-tx` | works |

## Audio

| Part | Driver | State |
|---|---|---|
| Sound card `mt6797-mt6351` | MT6797 AFE and MT6351 codec (mainline, local fixes) | playback and capture work |
| Loudspeaker amplifier | GPIO switched by a mixer control | works |
| Earpiece, headphones | codec paths | work; headphone plug detection by GPIO |

Android uses a UCM profile from this repository (`audio/ucm2`).

## Cameras

| Part | Driver | State |
|---|---|---|
| Sensor interface, CAMSV, ISP pass 1 and 2 | `mt6797-seninf` (local) | works; exposure, white balance and autofocus run in the driver; plain V4L2 YUYV nodes |
| Rear sensor Samsung S5K3L8 | local sensor driver | 2104x1560 through the ISP; 4208x3120 raw only |
| Front sensor Samsung S5K5E8 | local sensor driver | up to 1296x972 |
| Lens actuator | `dw9719` | works |
| Flash LM3643 | local LED flash driver | works (flash and torch) |
| Rear EEPROM | `at24` | readable; its calibration is not used yet |
| Tuning | file loaded by the driver, made by the installer from the ROM's `libcameracustom.so` | O-film modules only; without the file built-in reference values are used |

## Sensors (I2C)

| Part | Driver | State |
|---|---|---|
| Accelerometer/gyroscope BMI120 | `bmi160` | works |
| Compass YAS537 | `yamaha-yas530` | works |
| Light and proximity LTR-579 | `ltrf216a` with local LTR-579 and proximity support | works |

## Charging and battery

| Part | Driver | State |
|---|---|---|
| Charger BQ24296 | `bq24190-charger` | works; 4.208 V, 2048 mA, steps for cold |
| Charger type detection (PMIC) | `mt6351-charger-type` (local) | works: SDP 500 mA, CDP 1.5 A, DCP 2 A input |
| Fuel gauge CW2015 | `cw2015_battery`, local scaling property | works |
| Battery thermistor | PMIC AUXADC thermal zone | no charging from 45 C, shutdown at 60 C |

## Small parts

| Part | Driver | State |
|---|---|---|
| Notification LED (red, green, blue) | `leds-mt6351` (local) | works |
| Key backlight | `gpio-leds` | works |
| Vibrator | `regulator-haptic` | works |

## Boot chain

Xiaomi's preloader, LK bootloader, ARM Trusted Firmware and TEE are untouched. Facts the
images depend on:

- Android boot image header version 0, page size 2048, base 0x40000000: kernel at 0x40080000,
  tags at 0x44000000, ramdisk at 0x45000000.
- The kernel is a gzip stream with one device tree appended.
- LK unpacks the kernel into a buffer of 0x1C00000 bytes (28 MiB). A larger kernel hangs it.
- The header's command line must contain `bootopt=64S3,32N2,64N2`. From a partition LK passes
  only its first 99 characters, so the images carry little else there (`keepsplash`, which
  keeps the bootloader's logo on screen); the real parameters are in the kernel's built-in
  device tree.
- LK reports a start for power-off charging in the device tree it hands over
  (`/firmware/android`, `mode`); the kernel passes it on as `androidboot.mode=charger`.
- From a partition LK insists on a device tree it can patch. The kernel's own tree does not
  pass, so the images carry the stock tree (from the ROM) behind the kernel. The kernel then
  replaces it with its built-in tree and takes only memory, command line and ramdisk from LK.
- `boot` and `recovery` are 16 MiB each.
