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
- `external/mesa/0002`: `gbm_dri_bo_map()` and `gbm_dri_bo_unmap()` share one `dri->context`
  across all callers on a `gbm_device` but only held `dri->mutex` while lazily creating it,
  not while calling `dri2_map_image()`, `dri2_unmap_image()`, and `dri_flush()`. Under
  concurrent Binder requests in `android.hardware.graphics.allocator-service.minigbm_upstream`,
  two threads raced inside Panfrost (`panfrost_batch_cleanup()` zeroing a batch slot while
  another thread was in `panfrost_batch_init()` -> `panfrost_bo_create(NULL, ...)` SIGSEGV),
  killing the allocator and triggering an Android soft reboot. Keep `dri->mutex` held across
  the context calls.
- `packages/modules/Wifi/0001`: the Wi-Fi service asks only a vendor HAL for the factory MAC
  address, and this device has none. It now takes the interface's address from sysfs while
  the kernel marks it permanent.
- `hardware/mainline/common/0001`: the vibrator HAL claims amplitude control and composed
  effects for every device. This phone's motor is on or off, and the volume slider's stream
  of soft ticks came out as a long buzz. Two properties, `vendor.vibrator.amplitude_control`
  and `vendor.vibrator.compose`, switch the claims off; `vendor.prop` sets both to false.
- `frameworks/base/0001`: `UsbService` only starts `UsbDeviceManager` when legacy
  `/sys/class/android_usb` exists, which pristine mainline Linux does not create. Check
  `/sys/class/udc` as well (paired with `config_enableUdcSysfsUsbStateUpdate` in the overlay)
  and skip the legacy `STATE_PATH` read when UDC sysfs monitoring is enabled.
- `hardware/google/pixel/0001`, `hardware/mainline/common/0002`: `libpixelusb` and the
  mainline USB gadget HAL write `"none"` to `/config/usb_gadget/g1/UDC` to unbind the gadget,
  an Android Common Kernel extension. Mainline `configfs.c` only unbinds on an empty string
  (`"\n"`), otherwise returning `-ENODEV`/`-EBUSY` and breaking function switches.
- `bootable/recovery/0001`, `system/core/0001`: same mainline configfs UDC unbind (`"\n"`
  instead of `"none"`) in recovery's `init.rc` and `init.usb.configfs.rc`, and make
  `RecoveryUI::IsUsbConnected()` fall back to `/sys/class/udc/<controller>/state` when legacy
  `/sys/class/android_usb/android0/state` is absent.
