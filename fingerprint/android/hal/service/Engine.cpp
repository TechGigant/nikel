// SPDX-License-Identifier: Apache-2.0
#define LOG_TAG "nikel-fingerprint"

#include "Engine.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

#include <thread>

#include <android-base/file.h>
#include <android-base/logging.h>
#include <android-base/properties.h>
#include <android-base/stringprintf.h>
#include <openssl/rand.h>

namespace nikel::fingerprint {

using aidl::android::hardware::biometrics::fingerprint::AcquiredInfo;
using aidl::android::hardware::biometrics::fingerprint::Error;
using aidl::android::hardware::keymaster::HardwareAuthenticatorType;

namespace {

const char kDevice[] = "/dev/spidev0.0";
const unsigned int kSpeedHz = 8000000;

/*
 * From two capture sessions on one phone: at 0.76 no false accept
 * in 150 impostor touches, 6-8 % of genuine touches refused. More touches per finger than the
 * 20 asked for here gained little.
 */
const float kThreshold = 0.76f;
const int kEnrollTouches = 20;
const float kMinCoverageEnroll = 0.45f;
const float kMinCoverageAuth = 0.25f;
/* below this a "touch" has no ridges at all: the background has drifted */
const float kNoFinger = 0.03f;
const int kEnrollTimeoutMs = 60000;
const int kMatchThreads = 4;

const int kFailuresPerLockout = 5;
const int kLockoutMs = 30000;
const int kTimedLockoutsMax = 4;

const uint32_t kMagic = 0x3150464e; /* "NFP1" */

int64_t bootMs() {
    struct timespec ts;
    clock_gettime(CLOCK_BOOTTIME, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}

int64_t randomId() {
    int64_t v = 0;
    while (v == 0) RAND_bytes(reinterpret_cast<uint8_t*>(&v), sizeof(v));
    return v;
}

/* the gpio-keys device that carries the sensor's interrupt line as KEY_PROG4 (device tree) */
bool testKey(int fd, unsigned long request) {
    unsigned long bits[KEY_CNT / (8 * sizeof(long)) + 1] = {};
    return ioctl(fd, request, bits) >= 0 &&
           ((bits[KEY_PROG4 / (8 * sizeof(long))] >> (KEY_PROG4 % (8 * sizeof(long)))) & 1);
}

int openIrqDevice() {
    for (int i = 0; i < 32; i++) {
        std::string path = "/dev/input/event" + std::to_string(i);
        int fd = open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        if (testKey(fd, EVIOCGBIT(EV_KEY, KEY_CNT / 8 + sizeof(long)))) {
            LOG(INFO) << "sensor interrupt on " << path;
            return fd;
        }
        close(fd);
    }
    LOG(WARNING) << "no input device with the sensor's interrupt: polling the sensor instead";
    return -1;
}

}  // namespace

Cancel::Cancel() : fd(eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK)) {}

Cancel::~Cancel() {
    close(fd);
}

void Cancel::set() {
    flag = 1;
    uint64_t one = 1;
    if (write(fd, &one, sizeof(one)) < 0) PLOG(ERROR) << "eventfd";
}

Engine::Engine(TokenKey* key) : mKey(key), mIrqFd(openIrqDevice()) {}

std::string Engine::path(int userId) {
    return android::base::StringPrintf("/data/vendor_de/%d/fpdata/nikel_fp.bin", userId);
}

void Engine::unload() {
    for (auto& f : mFingers)
        for (auto* r : f.refs) nfp_ref_free(r);
    mFingers.clear();
    mSid = 0;
    mAuthenticatorId = 0;
    mUser = -1;
}

/*
 * File: magic, secure user id, authenticator id, finger count; per finger its id, the number of
 * touches and the touches as raw difference images. The spectra the matcher wants are made at
 * load time (they are sixty times the size).
 */
void Engine::load(int userId) {
    if (mUser == userId) return;
    unload();
    mUser = userId;

    std::string data;
    if (!android::base::ReadFileToString(path(userId), &data)) return;
    const char* p = data.data();
    const char* end = p + data.size();
    auto get = [&](void* out, size_t n) {
        if (static_cast<size_t>(end - p) < n) return false;
        memcpy(out, p, n);
        p += n;
        return true;
    };
    uint32_t magic, count;
    if (!get(&magic, 4) || magic != kMagic || !get(&mSid, 8) || !get(&mAuthenticatorId, 8) ||
        !get(&count, 4) || count > 64) {
        LOG(ERROR) << "template file of user " << userId << " is damaged, ignoring it";
        mSid = mAuthenticatorId = 0;
        return;
    }
    for (uint32_t i = 0; i < count; i++) {
        Finger f;
        uint32_t n;
        if (!get(&f.id, 4) || !get(&n, 4) || n > 256) break;
        bool ok = true;
        for (uint32_t k = 0; k < n && ok; k++) {
            std::vector<int16_t> t(NFP_PIXELS);
            ok = get(t.data(), NFP_PIXELS * sizeof(int16_t));
            if (ok) {
                f.refs.push_back(nfp_ref_new(t.data()));
                f.touches.push_back(std::move(t));
            }
        }
        if (!ok) {
            for (auto* r : f.refs) nfp_ref_free(r);
            break;
        }
        mFingers.push_back(std::move(f));
    }
    LOG(INFO) << "user " << userId << ": " << mFingers.size() << " fingers";
}

bool Engine::save() {
    std::string data;
    auto put = [&](const void* v, size_t n) { data.append(static_cast<const char*>(v), n); };
    uint32_t count = mFingers.size();
    put(&kMagic, 4);
    put(&mSid, 8);
    put(&mAuthenticatorId, 8);
    put(&count, 4);
    for (const auto& f : mFingers) {
        uint32_t n = f.touches.size();
        put(&f.id, 4);
        put(&n, 4);
        for (const auto& t : f.touches) put(t.data(), NFP_PIXELS * sizeof(int16_t));
    }
    std::string tmp = path(mUser) + ".tmp";
    if (!android::base::WriteStringToFile(data, tmp, 0600, getuid(), getgid()) ||
        rename(tmp.c_str(), path(mUser).c_str())) {
        PLOG(ERROR) << "cannot write " << path(mUser);
        unlink(tmp.c_str());
        return false;
    }
    return true;
}

int Engine::prepareSensor(ISessionCallback* cb, const Cancel* c) {
    int ret;

    if (!mSensor) {
        ret = nfp_sensor_open(&mSensor, kDevice, kSpeedHz);
        if (ret) {
            LOG(ERROR) << "sensor: " << strerror(-ret);
            mSensor = nullptr;
            cb->onError(Error::HW_UNAVAILABLE, 0);
            return ret;
        }
        /* the first background has nothing to be compared with */
        while ((ret = nfp_sensor_calibrate_once(mSensor, 1)) == -EBUSY) {
            if (c && c->flag) {
                cb->onError(Error::CANCELED, 0);
                return -ECANCELED;
            }
            usleep(200000);
        }
    } else {
        /* a finger already resting on the sensor: keep the background we have */
        ret = nfp_sensor_calibrate_once(mSensor, 0);
        if (ret == -EBUSY) ret = 0;
    }
    if (ret) {
        LOG(ERROR) << "sensor calibration: " << strerror(-ret);
        nfp_sensor_close(mSensor);
        mSensor = nullptr;
        cb->onError(Error::HW_UNAVAILABLE, 0);
    }
    return ret;
}

int Engine::touch(ISessionCallback* cb, const Cancel* c, int timeoutMs, int16_t* diff,
                  nfp_probe** probe) {
    for (;;) {
        int ret;
        if (mIrqFd >= 0) {
            int64_t t0 = bootMs();
            if ((ret = waitFinger(cb, c, timeoutMs))) return ret;
            int64_t t1 = bootMs();
            if ((mLastStatus & 0x82) == 0x80) {
                /* the finger that was on the sensor when it was armed has left: it is empty */
                nfp_sensor_calibrate_once(mSensor, 1);
                LOG(INFO) << "event after " << t1 - t0 << " ms: finger gone";
                continue;
            }
            ret = nfp_sensor_touch(mSensor, diff, 500, &c->flag);
            LOG(INFO) << "event after " << t1 - t0 << " ms, status 0x" << std::hex << mLastStatus
                      << std::dec << ", frame: " << (ret ? strerror(-ret) : "finger") << " after "
                      << bootMs() - t1 << " ms";
            if (ret == -ETIMEDOUT) {
                /* an event without a finger: one has left, or the empty sensor has drifted */
                nfp_sensor_calibrate_once(mSensor, 0);
                continue;
            }
        } else {
            ret = nfp_sensor_touch(mSensor, diff, timeoutMs, &c->flag);
        }
        if (ret == -ECANCELED) {
            cb->onError(Error::CANCELED, 0);
            return ret;
        }
        if (ret == -ETIMEDOUT) {
            cb->onError(Error::TIMEOUT, 0);
            return ret;
        }
        if (ret) {
            LOG(ERROR) << "sensor read: " << strerror(-ret);
            nfp_sensor_close(mSensor);
            mSensor = nullptr;
            cb->onError(Error::HW_UNAVAILABLE, 0);
            return ret;
        }
        *probe = nfp_probe_new(diff);
        if (nfp_probe_coverage(*probe) >= kNoFinger) return 0;
        nfp_probe_free(*probe);
        *probe = nullptr;
        LOG(INFO) << "contact without ridges: taking a new background";
        nfp_sensor_calibrate_once(mSensor, 1);
    }
}

void Engine::lift(const Cancel* c) {
    /* a finger that stays is left to the chip's detection: it reports the change when it goes */
    if (!mSensor) return;
    int64_t t0 = bootMs();
    int ret = nfp_sensor_lift(mSensor, mIrqFd >= 0 ? 3000 : 10000, &c->flag);
    LOG(INFO) << "lift: " << (ret ? strerror(-ret) : "gone") << " after " << bootMs() - t0 << " ms";
}

int Engine::waitFinger(ISessionCallback* cb, const Cancel* c, int timeoutMs) {
    if (mIrqFd < 0) return 0;
    int64_t end = bootMs() + timeoutMs;
    struct input_event ev;
    while (read(mIrqFd, &ev, sizeof(ev)) == sizeof(ev)) {
    }
    int ret = nfp_sensor_arm(mSensor);
    if (ret) {
        LOG(ERROR) << "arming finger detection: " << strerror(-ret);
        nfp_sensor_close(mSensor);
        mSensor = nullptr;
        cb->onError(Error::HW_UNAVAILABLE, 0);
        return ret;
    }
    for (bool fired = false; !fired;) {
        /* the key is pressed and released at once on the line's rising edge */
        while (read(mIrqFd, &ev, sizeof(ev)) == sizeof(ev))
            if (ev.type == EV_KEY && ev.code == KEY_PROG4 && ev.value) fired = true;
        if (fired) break;
        struct pollfd p[2] = {{mIrqFd, POLLIN, 0}, {c->fd, POLLIN, 0}};
        int left = timeoutMs < 0 ? -1 : static_cast<int>(std::max<int64_t>(0, end - bootMs()));
        int n = poll(p, 2, left);
        if (c->flag) {
            nfp_sensor_disarm(mSensor, 0);
            cb->onError(Error::CANCELED, 0);
            return -ECANCELED;
        }
        if (n == 0) {
            nfp_sensor_disarm(mSensor, 0);
            cb->onError(Error::TIMEOUT, 0);
            return -ETIMEDOUT;
        }
    }
    /* the event may have woken the phone: keep it up for capture, match and the callback */
    android::base::WriteStringToFile("nikel-fingerprint 3000000000", "/sys/power/wake_lock");
    mLastStatus = nfp_sensor_disarm(mSensor, 1);
    return 0;
}

void Engine::idle() {
    if (mSensor) nfp_sensor_sleep(mSensor);
}

void Engine::generateChallenge(ISessionCallback* cb) {
    mChallenge = randomId();
    cb->onChallengeGenerated(mChallenge);
}

void Engine::revokeChallenge(ISessionCallback* cb, int64_t challenge) {
    if (challenge == mChallenge) mChallenge = 0;
    cb->onChallengeRevoked(challenge);
}

void Engine::enroll(ISessionCallback* cb, int userId, const HardwareAuthToken& hat,
                    const Cancel* c) {
    /* the token is Gatekeeper's proof that the user just entered the PIN for our challenge */
    if (!mChallenge || hat.challenge != mChallenge || !mKey->verify(hat)) {
        LOG(ERROR) << "enroll: auth token refused";
        cb->onError(Error::UNABLE_TO_PROCESS, 0);
        return;
    }
    load(userId);
    if (prepareSensor(cb, c)) return;

    Finger f;
    f.id = 1;
    for (bool again = true; again;) {
        again = false;
        for (const auto& o : mFingers)
            if (o.id == f.id) {
                f.id++;
                again = true;
            }
    }

    std::vector<int16_t> diff(NFP_PIXELS);
    while (static_cast<int>(f.touches.size()) < kEnrollTouches) {
        nfp_probe* probe = nullptr;
        if (touch(cb, c, kEnrollTimeoutMs, diff.data(), &probe)) return;
        float coverage = nfp_probe_coverage(probe);
        nfp_probe_free(probe);
        if (coverage < kMinCoverageEnroll) {
            cb->onAcquired(AcquiredInfo::PARTIAL, 0);
            lift(c);
            continue;
        }
        cb->onAcquired(AcquiredInfo::GOOD, 0);
        f.touches.push_back(diff);
        int left = kEnrollTouches - f.touches.size();
        if (left == 0) break;
        cb->onEnrollmentProgress(f.id, left);
        lift(c);
    }

    for (const auto& t : f.touches) f.refs.push_back(nfp_ref_new(t.data()));
    int32_t id = f.id;
    mFingers.push_back(std::move(f));
    int64_t oldSid = mSid, oldId = mAuthenticatorId;
    mSid = hat.userId;
    mAuthenticatorId = randomId();
    if (!save()) {
        for (auto* r : mFingers.back().refs) nfp_ref_free(r);
        mFingers.pop_back();
        mSid = oldSid;
        mAuthenticatorId = oldId;
        cb->onError(Error::NO_SPACE, 0);
        return;
    }
    LOG(INFO) << "enrolled finger " << id << " of user " << userId;
    cb->onEnrollmentProgress(id, 0);
}

bool Engine::lockedOut(ISessionCallback* cb) {
    if (mPermanent) {
        cb->onLockoutPermanent();
        return true;
    }
    int64_t left = mLockedUntil - bootMs();
    if (left > 0) {
        cb->onLockoutTimed(left);
        return true;
    }
    return false;
}

void Engine::authenticate(ISessionCallback* cb, int userId, int64_t operationId,
                          const Cancel* c) {
    load(userId);
    if (lockedOut(cb)) return;
    if (prepareSensor(cb, c)) return;

    std::vector<nfp_ref*> refs;
    std::vector<int32_t> owner;
    for (const auto& f : mFingers)
        for (auto* r : f.refs) {
            refs.push_back(r);
            owner.push_back(f.id);
        }

    std::vector<int16_t> diff(NFP_PIXELS);
    for (;;) {
        nfp_probe* probe = nullptr;
        if (touch(cb, c, -1, diff.data(), &probe)) return;
        if (nfp_probe_coverage(probe) < kMinCoverageAuth) {
            nfp_probe_free(probe);
            cb->onAcquired(AcquiredInfo::PARTIAL, 0);
            lift(c);
            continue;
        }
        cb->onAcquired(AcquiredInfo::GOOD, 0);

        int best = -1;
        int64_t t0 = bootMs();
        float score = refs.empty() ? 0
                                   : nfp_search(probe, refs.data(), refs.size(), kThreshold,
                                                kMatchThreads, &best);
        nfp_probe_free(probe);
        LOG(INFO) << "touch: score " << android::base::StringPrintf("%.3f", score) << " in "
                  << bootMs() - t0 << " ms";

        if (score >= kThreshold && best >= 0) {
            HardwareAuthToken hat;
            hat.challenge = operationId;
            hat.userId = mSid;
            hat.authenticatorId = mAuthenticatorId;
            hat.authenticatorType = HardwareAuthenticatorType::FINGERPRINT;
            hat.timestamp.milliSeconds = bootMs();
            if (!mKey->sign(&hat)) hat = HardwareAuthToken();
            mFailures = 0;
            mTimedLockouts = 0;
            cb->onAuthenticationSucceeded(owner[best], hat);
            return;
        }

        cb->onAuthenticationFailed();
        if (++mFailures >= kFailuresPerLockout) {
            mFailures = 0;
            if (++mTimedLockouts >= kTimedLockoutsMax) {
                mPermanent = true;
                cb->onLockoutPermanent();
            } else {
                mLockedUntil = bootMs() + kLockoutMs;
                cb->onLockoutTimed(kLockoutMs);
            }
            return;
        }
        lift(c);
    }
}

void Engine::detectInteraction(ISessionCallback* cb, const Cancel* c) {
    if (prepareSensor(cb, c)) return;
    std::vector<int16_t> diff(NFP_PIXELS);
    nfp_probe* probe = nullptr;
    if (touch(cb, c, -1, diff.data(), &probe)) return;
    nfp_probe_free(probe);
    cb->onInteractionDetected();
}

void Engine::enumerate(ISessionCallback* cb, int userId) {
    load(userId);
    std::vector<int32_t> ids;
    for (const auto& f : mFingers) ids.push_back(f.id);
    cb->onEnrollmentsEnumerated(ids);
}

void Engine::remove(ISessionCallback* cb, int userId, const std::vector<int32_t>& ids) {
    load(userId);
    std::vector<int32_t> removed;
    for (auto it = mFingers.begin(); it != mFingers.end();) {
        if (std::find(ids.begin(), ids.end(), it->id) != ids.end()) {
            for (auto* r : it->refs) nfp_ref_free(r);
            removed.push_back(it->id);
            it = mFingers.erase(it);
        } else {
            ++it;
        }
    }
    if (mFingers.empty()) {
        mAuthenticatorId = 0;
        unlink(path(userId).c_str());
    } else if (!save()) {
        cb->onError(Error::UNABLE_TO_REMOVE, 0);
        mUser = -1; /* read the file again next time */
        return;
    }
    cb->onEnrollmentsRemoved(removed);
}

void Engine::getAuthenticatorId(ISessionCallback* cb, int userId) {
    load(userId);
    cb->onAuthenticatorIdRetrieved(mFingers.empty() ? 0 : mAuthenticatorId);
}

void Engine::invalidateAuthenticatorId(ISessionCallback* cb, int userId) {
    load(userId);
    if (!mFingers.empty()) {
        mAuthenticatorId = randomId();
        save();
    }
    cb->onAuthenticatorIdInvalidated(mFingers.empty() ? 0 : mAuthenticatorId);
}

int64_t Engine::timedLockoutLeft() {
    int64_t left = mLockedUntil - bootMs();
    return mPermanent || left < 0 ? 0 : left;
}

void Engine::lockoutExpired(ISessionCallback* cb) {
    if (mPermanent || !mLockedUntil || mLockedUntil > bootMs()) return;
    mLockedUntil = 0;
    cb->onLockoutCleared();
}

void Engine::dump(int fd) {
    dprintf(fd, "token key agreed: %s\n", mKey->ready() ? "yes" : "NO");
    dprintf(fd, "sensor: %s, finger detection by %s\n", mSensor ? "open" : "not opened yet",
            mIrqFd >= 0 ? "interrupt" : "polling");
    dprintf(fd, "user loaded: %d, fingers: %zu\n", mUser, mFingers.size());
    dprintf(fd, "failures: %d, timed lockouts: %d, permanent: %d\n", mFailures, mTimedLockouts,
            mPermanent);
    dprintf(fd, "threshold %.2f, %d touches per finger\n", kThreshold, kEnrollTouches);
}

void Engine::resetLockout(ISessionCallback* cb, const HardwareAuthToken& hat) {
    if (!mKey->verify(hat)) {
        LOG(ERROR) << "resetLockout: auth token refused";
        cb->onError(Error::UNABLE_TO_PROCESS, 0);
        return;
    }
    mFailures = 0;
    mTimedLockouts = 0;
    mLockedUntil = 0;
    mPermanent = false;
    cb->onLockoutCleared();
}

}  // namespace nikel::fingerprint
