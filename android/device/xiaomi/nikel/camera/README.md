# Camera provider

AOSP's external (V4L2) camera provider, copied from
`hardware/interfaces/camera/device/default` and `provider/default` of the LineageOS 24 tree
(hardware/interfaces at a0221f1124) with these changes, each marked `nikel:` in the code:

- `device/ExternalCameraDevice.cpp`: YUYV is an accepted capture format (AOSP: MJPEG and Z16
  only); lens facing is back or front according to the video node's name ("mt6797 rear camera",
  "mt6797 front camera") instead of always external, and the sensor orientation is 90 (rear) or
  270 (front) instead of one configured value.
- `device/ExternalCameraDevice.cpp`: a fixed frame-rate range (30-30) is reported next to 15-30;
  camera apps need it for video.
- `device/ExternalCameraDeviceSession.cpp`, `device/ExternalCameraOfflineSession.cpp`: YUYV frames
  are converted with libyuv's `YUY2ToI420`.
- `device/ExternalCameraUtils.cpp`: the configuration is `/vendor/etc/nikel_camera_config.xml` (the
  common layer ships a file under AOSP's name).
- `provider/ExternalCameraProvider.cpp`: only the kernel driver's self-contained camera nodes are
  used (card "MT6797 ...", no media-controller capability, YUYV first).

- `device/NikelControls.h` (new, ours) with hooks in the device, the session and the provider:
  Android's exposure mode, exposure time, sensitivity, exposure compensation, AE/AWB lock, focus
  mode, focus distance and focus trigger are applied to the node's V4L2 controls, the results
  report the sensor's real exposure and the focus state, and the rear camera's flash LED
  (`/sys/class/leds/white:flash`) serves as torch (also for the flashlight tile) and as photo
  flash: lit from the precapture sequence until the still frame.
