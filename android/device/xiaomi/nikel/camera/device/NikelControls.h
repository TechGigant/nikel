/*
 * Camera controls and flash for the MT6797 camera nodes (nikel). Not part of AOSP's external
 * camera provider: this file maps Android's per-request controls onto the V4L2 controls of the
 * kernel's "mt6797 rear camera" / "mt6797 front camera" nodes, and drives the flash LED.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <CameraMetadata.h>
#include <linux/videodev2.h>
#include <log/log.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>

#include <algorithm>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <string>

namespace nikel {

using ::android::hardware::camera::common::V1_0::helper::CameraMetadata;

// The lens: calibrated range of this module, infinity to about 10 cm
constexpr int kLensInfinity = 300;
constexpr int kLensMacro = 500;
constexpr float kMinFocusDiopters = 10.0f;
// The flash LED (LM3643, white channel): torch levels 0-63
constexpr int kLedTorch = 16;
constexpr int kLedFlash = 63;
constexpr int kIsoMin = 100;
constexpr int kIsoMax = 1600;
constexpr int64_t kExposureMinNs = 100000;     // 100 us
constexpr int64_t kExposureMaxNs = 33300000;   // one frame period
// Above this sensitivity in automatic exposure the scene counts as dark (auto flash)
constexpr int kDarkIso = 800;

inline std::string nodeNameOfPath(const std::string& devPath) {
    std::string name;
    std::string::size_type slash = devPath.rfind('/');
    std::ifstream f("/sys/class/video4linux/" +
                    (slash == std::string::npos ? devPath : devPath.substr(slash + 1)) + "/name");
    std::getline(f, name);
    return name;
}

inline std::string nodeNameOfFd(int fd) {
    struct stat st;
    std::string name;
    if (fstat(fd, &st) == 0) {
        std::ifstream f("/sys/dev/char/" + std::to_string(major(st.st_rdev)) + ":" +
                        std::to_string(minor(st.st_rdev)) + "/name");
        std::getline(f, name);
    }
    return name;
}

inline bool isRearName(const std::string& name) {
    return name.find("rear") != std::string::npos;
}

inline void setLed(int level) {
    std::ofstream f("/sys/class/leds/white:flash/brightness");
    f << level;
    if (!f.good()) {
        ALOGW("nikel: cannot set the flash LED");
    }
}

// The flashlight (torch API) and who is told about its state: 0 not available (camera in
// use), 1 available and off, 2 available and on
struct Torch {
    std::mutex lock;
    bool on = false;
    std::function<void(int)> notify;
    static Torch& get() {
        static Torch t;
        return t;
    }
    void report(int state) {
        if (notify) {
            notify(state);
        }
    }
};

class Controls {
  public:
    void open(int fd) {
        mFd = fd;
        mRear = isRearName(nodeNameOfFd(fd));
        mLast.clear();
        mLed = 0;
        if (mRear) {
            Torch& t = Torch::get();
            std::lock_guard<std::mutex> lk(t.lock);
            t.on = false;
            setLed(0);
            t.report(0);
        }
    }

    void close() {
        if (mFd < 0) {
            return;
        }
        // Back to what a plain V4L2 user expects
        set(V4L2_CID_EXPOSURE_AUTO, V4L2_EXPOSURE_AUTO);
        set(V4L2_CID_AUTO_EXPOSURE_BIAS, 4);
        set(V4L2_CID_3A_LOCK, 0);
        set(V4L2_CID_FOCUS_AUTO, 1);
        if (mRear) {
            setLed(0);
            Torch::get().report(1);
        }
        mFd = -1;
    }

    // The settings of a request, in the order the requests arrive
    void apply(const CameraMetadata& s) {
        if (mFd < 0) {
            return;
        }
        mAeMode = u8(s, ANDROID_CONTROL_AE_MODE, ANDROID_CONTROL_AE_MODE_ON);
        if (u8(s, ANDROID_CONTROL_MODE, ANDROID_CONTROL_MODE_AUTO) == ANDROID_CONTROL_MODE_OFF) {
            mAeMode = ANDROID_CONTROL_AE_MODE_OFF;
        }
        if (mAeMode == ANDROID_CONTROL_AE_MODE_OFF) {
            set(V4L2_CID_EXPOSURE_AUTO, V4L2_EXPOSURE_MANUAL);
            if (s.exists(ANDROID_SENSOR_EXPOSURE_TIME)) {
                int64_t ns = s.find(ANDROID_SENSOR_EXPOSURE_TIME).data.i64[0];
                set(V4L2_CID_EXPOSURE_ABSOLUTE,
                    std::clamp<int64_t>(ns / 100000, 1, kExposureMaxNs / 100000));
            }
            if (s.exists(ANDROID_SENSOR_SENSITIVITY)) {
                set(V4L2_CID_GAIN, std::clamp(s.find(ANDROID_SENSOR_SENSITIVITY).data.i32[0],
                                              kIsoMin, kIsoMax));
            }
        } else {
            set(V4L2_CID_EXPOSURE_AUTO, V4L2_EXPOSURE_AUTO);
            // Forget the manual values: the kernel reads them back as the current ones
            mLast.erase(V4L2_CID_EXPOSURE_ABSOLUTE);
            mLast.erase(V4L2_CID_GAIN);
        }
        // Half stops, -2 to +2: the kernel's menu index 0 to 8
        int32_t comp = s.exists(ANDROID_CONTROL_AE_EXPOSURE_COMPENSATION)
                               ? s.find(ANDROID_CONTROL_AE_EXPOSURE_COMPENSATION).data.i32[0]
                               : 0;
        set(V4L2_CID_AUTO_EXPOSURE_BIAS, std::clamp(comp + 4, 0, 8));

        mAeLock = u8(s, ANDROID_CONTROL_AE_LOCK, ANDROID_CONTROL_AE_LOCK_OFF) ==
                  ANDROID_CONTROL_AE_LOCK_ON;
        mAwbLock = u8(s, ANDROID_CONTROL_AWB_LOCK, ANDROID_CONTROL_AWB_LOCK_OFF) ==
                   ANDROID_CONTROL_AWB_LOCK_ON;
        set(V4L2_CID_3A_LOCK, (mAeLock ? V4L2_LOCK_EXPOSURE : 0) |
                                      (mAwbLock ? V4L2_LOCK_WHITE_BALANCE : 0));

        if (!mRear) {
            return;
        }

        uint8_t afMode = u8(s, ANDROID_CONTROL_AF_MODE, ANDROID_CONTROL_AF_MODE_CONTINUOUS_PICTURE);
        if (afMode != mAfMode) {
            // Entering manual focus: write the distance even if it is the last one written
            mLast.erase(V4L2_CID_FOCUS_ABSOLUTE);
        }
        mAfMode = afMode;
        switch (mAfMode) {
            case ANDROID_CONTROL_AF_MODE_OFF:
                set(V4L2_CID_FOCUS_AUTO, 0);
                if (s.exists(ANDROID_LENS_FOCUS_DISTANCE)) {
                    float d = std::clamp(s.find(ANDROID_LENS_FOCUS_DISTANCE).data.f[0], 0.0f,
                                         kMinFocusDiopters);
                    set(V4L2_CID_FOCUS_ABSOLUTE,
                        kLensInfinity +
                                (int)(d * (kLensMacro - kLensInfinity) / kMinFocusDiopters));
                }
                break;
            case ANDROID_CONTROL_AF_MODE_CONTINUOUS_PICTURE:
            case ANDROID_CONTROL_AF_MODE_CONTINUOUS_VIDEO:
                set(V4L2_CID_FOCUS_AUTO, 1);
                break;
            default:
                set(V4L2_CID_FOCUS_AUTO, 0);
                break;
        }
        switch (u8(s, ANDROID_CONTROL_AF_TRIGGER, ANDROID_CONTROL_AF_TRIGGER_IDLE)) {
            case ANDROID_CONTROL_AF_TRIGGER_START:
                if (mAfMode != ANDROID_CONTROL_AF_MODE_OFF) {
                    force(V4L2_CID_AUTO_FOCUS_START, 1);
                    mAfTriggered = true;
                    mAfSearching = true;
                }
                break;
            case ANDROID_CONTROL_AF_TRIGGER_CANCEL:
                mAfTriggered = false;
                break;
        }

        // Flash: a torch on request; for a photo the LED is lit from the precapture sequence
        // (so exposure settles with it) until the still frame is taken
        uint8_t flashMode = u8(s, ANDROID_FLASH_MODE, ANDROID_FLASH_MODE_OFF);
        bool wantFlash = mAeMode == ANDROID_CONTROL_AE_MODE_ON_ALWAYS_FLASH ||
                         (mAeMode == ANDROID_CONTROL_AE_MODE_ON_AUTO_FLASH && mDark) ||
                         ((mAeMode == ANDROID_CONTROL_AE_MODE_ON ||
                           mAeMode == ANDROID_CONTROL_AE_MODE_OFF) &&
                          flashMode == ANDROID_FLASH_MODE_SINGLE);
        bool still = u8(s, ANDROID_CONTROL_CAPTURE_INTENT,
                        ANDROID_CONTROL_CAPTURE_INTENT_PREVIEW) ==
                     ANDROID_CONTROL_CAPTURE_INTENT_STILL_CAPTURE;
        if (u8(s, ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER,
               ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER_IDLE) ==
            ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER_START) {
            mPrecapture = wantFlash ? 24 : 2;
            mFlashHold = wantFlash ? 120 : 0;
        }
        if (still && wantFlash) {
            mFlashHold = 4;
            mFired = true;
        } else if (mFlashHold > 0) {
            mFlashHold--;
            mFired = false;
        } else {
            mFired = false;
        }
        int led = mFlashHold > 0 ? kLedFlash
                                 : (flashMode == ANDROID_FLASH_MODE_TORCH ? kLedTorch : 0);
        if (led != mLed) {
            mLed = led;
            setLed(led);
        }
    }

    // What the result of that request reports
    void fill(CameraMetadata& md) {
        if (mFd < 0) {
            return;
        }
        int32_t exp = get(V4L2_CID_EXPOSURE_ABSOLUTE, 100);
        int32_t iso = get(V4L2_CID_GAIN, kIsoMin);
        int64_t expNs = (int64_t)exp * 100000;
        md.update(ANDROID_SENSOR_EXPOSURE_TIME, &expNs, 1);
        md.update(ANDROID_SENSOR_SENSITIVITY, &iso, 1);
        mDark = iso >= kDarkIso;

        uint8_t aeState;
        if (mAeMode == ANDROID_CONTROL_AE_MODE_OFF) {
            aeState = ANDROID_CONTROL_AE_STATE_INACTIVE;
        } else if (mPrecapture > 0) {
            mPrecapture--;
            aeState = ANDROID_CONTROL_AE_STATE_PRECAPTURE;
        } else if (mAeLock) {
            aeState = ANDROID_CONTROL_AE_STATE_LOCKED;
        } else if (mRear && mDark && mLed == 0 &&
                   mAeMode != ANDROID_CONTROL_AE_MODE_ON) {
            aeState = ANDROID_CONTROL_AE_STATE_FLASH_REQUIRED;
        } else {
            aeState = ANDROID_CONTROL_AE_STATE_CONVERGED;
        }
        md.update(ANDROID_CONTROL_AE_STATE, &aeState, 1);

        uint8_t awbState = mAwbLock ? ANDROID_CONTROL_AWB_STATE_LOCKED
                                    : ANDROID_CONTROL_AWB_STATE_CONVERGED;
        md.update(ANDROID_CONTROL_AWB_STATE, &awbState, 1);

        uint8_t afState = ANDROID_CONTROL_AF_STATE_INACTIVE;
        uint8_t flashState = ANDROID_FLASH_STATE_UNAVAILABLE;
        if (mRear) {
            bool busy = get(V4L2_CID_AUTO_FOCUS_STATUS, 0) & V4L2_AUTO_FOCUS_STATUS_BUSY;
            if (!busy) {
                mAfSearching = false;
            }
            if (mAfMode == ANDROID_CONTROL_AF_MODE_OFF) {
                afState = ANDROID_CONTROL_AF_STATE_INACTIVE;
            } else if (mAfTriggered) {
                afState = (busy || mAfSearching) ? ANDROID_CONTROL_AF_STATE_ACTIVE_SCAN
                                                 : ANDROID_CONTROL_AF_STATE_FOCUSED_LOCKED;
            } else if (mAfMode == ANDROID_CONTROL_AF_MODE_CONTINUOUS_PICTURE ||
                       mAfMode == ANDROID_CONTROL_AF_MODE_CONTINUOUS_VIDEO) {
                afState = busy ? ANDROID_CONTROL_AF_STATE_PASSIVE_SCAN
                               : ANDROID_CONTROL_AF_STATE_PASSIVE_FOCUSED;
            }
            flashState = mFired ? ANDROID_FLASH_STATE_FIRED : ANDROID_FLASH_STATE_READY;
        }
        md.update(ANDROID_CONTROL_AF_STATE, &afState, 1);
        md.update(ANDROID_FLASH_STATE, &flashState, 1);
    }

  private:
    static uint8_t u8(const CameraMetadata& s, uint32_t tag, uint8_t def) {
        return s.exists(tag) ? s.find(tag).data.u8[0] : def;
    }
    void force(uint32_t id, int32_t value) {
        struct v4l2_control c = {.id = id, .value = value};
        if (ioctl(mFd, VIDIOC_S_CTRL, &c) < 0) {
            ALOGV("nikel: control %#x = %d refused", id, value);
        }
    }
    void set(uint32_t id, int32_t value) {
        auto it = mLast.find(id);
        if (it != mLast.end() && it->second == value) {
            return;
        }
        mLast[id] = value;
        force(id, value);
    }
    int32_t get(uint32_t id, int32_t def) {
        struct v4l2_control c = {.id = id, .value = 0};
        return ioctl(mFd, VIDIOC_G_CTRL, &c) < 0 ? def : c.value;
    }

    int mFd = -1;
    bool mRear = false;
    std::map<uint32_t, int32_t> mLast;
    uint8_t mAeMode = ANDROID_CONTROL_AE_MODE_ON;
    uint8_t mAfMode = ANDROID_CONTROL_AF_MODE_OFF;
    bool mAeLock = false, mAwbLock = false;
    bool mAfTriggered = false, mAfSearching = false;
    bool mDark = false, mFired = false;
    int mPrecapture = 0, mFlashHold = 0, mLed = 0;
};

}  // namespace nikel
