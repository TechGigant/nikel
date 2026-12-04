/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <atomic>
#include <memory>
#include <string>
#include <vector>

#include <aidl/android/hardware/biometrics/fingerprint/ISessionCallback.h>

#include "TokenKey.h"

extern "C" {
#include "nfp_match.h"
#include "nfp_sensor.h"
}

namespace nikel::fingerprint {

using aidl::android::hardware::biometrics::fingerprint::ISessionCallback;

struct Cancel {
    Cancel();
    ~Cancel();
    void set();

    volatile int flag = 0;
    int fd; /* eventfd, readable once cancelled: for the waits that sleep in poll() */
};

/*
 * Sensor, templates and matching. Every method runs on the session's worker thread and blocks
 * until the operation is over; the sensor is polled only while one is running.
 */
class Engine {
  public:
    explicit Engine(TokenKey* key);

    void generateChallenge(ISessionCallback* cb);
    void revokeChallenge(ISessionCallback* cb, int64_t challenge);
    void enroll(ISessionCallback* cb, int userId, const HardwareAuthToken& hat, const Cancel* c);
    void authenticate(ISessionCallback* cb, int userId, int64_t operationId, const Cancel* c);
    void detectInteraction(ISessionCallback* cb, const Cancel* c);
    void enumerate(ISessionCallback* cb, int userId);
    void remove(ISessionCallback* cb, int userId, const std::vector<int32_t>& ids);
    void getAuthenticatorId(ISessionCallback* cb, int userId);
    void invalidateAuthenticatorId(ISessionCallback* cb, int userId);
    void resetLockout(ISessionCallback* cb, const HardwareAuthToken& hat);

    /* time left of a timed lockout, 0 if none; the session calls lockoutExpired() after it */
    int64_t timedLockoutLeft();
    void lockoutExpired(ISessionCallback* cb);

    /* sensor to sleep; the session calls it when an operation that used the sensor is over */
    void idle();

    /* for dumpsys; reads the worker's state without a lock, numbers only */
    void dump(int fd);

  private:
    struct Finger {
        int32_t id;
        std::vector<std::vector<int16_t>> touches;
        std::vector<nfp_ref*> refs;
    };

    void load(int userId);
    bool save();
    void unload();
    static std::string path(int userId);

    /* 0, or -errno with the error already reported to @cb */
    int prepareSensor(ISessionCallback* cb, const Cancel* c);
    /* one settled touch with enough contact in @diff; errors reported as above */
    int touch(ISessionCallback* cb, const Cancel* c, int timeoutMs, int16_t* diff,
              nfp_probe** probe);
    void lift(const Cancel* c);
    /*
     * Sleeps until the sensor's own finger detection fires (0), with a timed wake lock taken so
     * that the phone stays up for the capture; without the interrupt device returns at once and
     * touch() polls. Errors reported as above.
     */
    int waitFinger(ISessionCallback* cb, const Cancel* c, int timeoutMs);
    bool lockedOut(ISessionCallback* cb);

    TokenKey* mKey;
    nfp_sensor* mSensor = nullptr;
    int mIrqFd = -1;
    int mLastStatus = 0; /* interrupt status of the last detect event, for the log */

    int mUser = -1;
    int64_t mSid = 0;
    int64_t mAuthenticatorId = 0;
    std::vector<Finger> mFingers;

    int64_t mChallenge = 0;
    int mFailures = 0;      /* since the last success or timed lockout */
    int mTimedLockouts = 0; /* since the last success or reset */
    int64_t mLockedUntil = 0;
    bool mPermanent = false;
};

}  // namespace nikel::fingerprint
