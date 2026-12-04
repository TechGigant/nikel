# Changes to LineageOS's own code

Small fixes the device needs outside `device/xiaomi/nikel`, as plain `git diff` patches, one
directory per repository of the LineageOS tree. `scripts/android-sync.sh` applies those that
are not applied yet.

- `external/minigbm-upstream/0001`: the Mesa backend allocates a one-line R8 buffer (Android's
  BLOB format, used for every JPEG) as a 4096-wide texture but imported and mapped it as one
  line, which Panfrost refuses. Camera apps crashed reading their photo.
- `packages/apps/Launcher3/0001`: with `ro.launcher.unscaled_window_anim=true` an app window
  is not scaled while it opens or closes; it is revealed by its crop. The display planes
  cannot scale, so the scaled window had to be composed by the GPU and frames were dropped.
- `external/mesa/0001`: Mesa merge request 46050, a fix for the Midgard compiler (Mesa issue
  16052). Without it Firefox draws rounded boxes with their corners cut. To be dropped once a
  Mesa release has it.
- `packages/modules/Wifi/0001`: the Wi-Fi service asks only a vendor HAL for the factory MAC
  address, and this device has none. It now takes the interface's address from sysfs while
  the kernel marks it permanent.
- `hardware/mainline/common/0001`: the vibrator HAL claims amplitude control and composed
  effects for every device. This phone's motor is on or off, and the volume slider's stream
  of soft ticks came out as a long buzz. Two properties, `vendor.vibrator.amplitude_control`
  and `vendor.vibrator.compose`, switch the claims off; `vendor.prop` sets both to false.
