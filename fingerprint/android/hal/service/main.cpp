// SPDX-License-Identifier: Apache-2.0
/*
 * Fingerprint service for the Goodix GF3208 on the back of the phone: the AIDL interface on top
 * of our own capture and matching code (../core). There is no TEE on this port; images and
 * templates are handled by this process, so the sensor is declared WEAK (screen unlock only, no
 * keystore keys, no payments).
 */
#define LOG_TAG "nikel-fingerprint"

#include <aidl/android/hardware/biometrics/fingerprint/BnFingerprint.h>
#include <android-base/logging.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>

#include "Session.h"

namespace nikel::fingerprint {

using namespace aidl::android::hardware::biometrics::fingerprint;

class Fingerprint : public BnFingerprint {
  public:
    explicit Fingerprint(TokenKey* key) : mEngine(key), mWorker(8) {}

    ndk::ScopedAStatus getSensorProps(std::vector<SensorProps>* out) override {
        SensorProps p;
        p.commonProps.sensorId = 0;
        p.commonProps.sensorStrength = common::SensorStrength::WEAK;
        p.commonProps.maxEnrollmentsPerUser = 5;
        p.commonProps.componentInfo = {
                {"fingerprintSensor", "Goodix GF3208", "", "", ""},
                {"matchingAlgorithm", "", "", "", "nikel masked correlation 1"}};
        p.sensorType = FingerprintSensorType::REAR;
        p.sensorLocations = {SensorLocation()};
        p.supportsNavigationGestures = false;
        p.supportsDetectInteraction = true;
        p.halHandlesDisplayTouches = false;
        p.halControlsIllumination = false;
        *out = {p};
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus createSession(int32_t, int32_t userId,
                                     const std::shared_ptr<ISessionCallback>& cb,
                                     std::shared_ptr<ISession>* out) override {
        if (mSession && !mSession->isClosed()) mSession->close();
        mSession = ndk::SharedRefBase::make<Session>(userId, cb, &mEngine, &mWorker);
        mSession->linkToDeath(cb->asBinder().get());
        *out = mSession;
        return ndk::ScopedAStatus::ok();
    }

    binder_status_t dump(int fd, const char**, uint32_t) override {
        mEngine.dump(fd);
        return STATUS_OK;
    }

  private:
    Engine mEngine;
    WorkerThread mWorker;
    std::shared_ptr<Session> mSession;
};

}  // namespace nikel::fingerprint

int main(int, char** argv) {
    using nikel::fingerprint::Fingerprint;
    using nikel::fingerprint::TokenKey;

    android::base::InitLogging(argv, android::base::LogdLogger());
    android::base::SetDefaultTag("nikel-fingerprint");
    LOG(INFO) << "starting";

    ABinderProcess_setThreadPoolMaxThreadCount(1);
    ABinderProcess_startThreadPool();

    auto key = ndk::SharedRefBase::make<TokenKey>();
    std::string name = std::string(TokenKey::descriptor) + "/fingerprint";
    CHECK_EQ(AServiceManager_addService(key->asBinder().get(), name.c_str()), STATUS_OK);

    auto hal = ndk::SharedRefBase::make<Fingerprint>(key.get());
    name = std::string(Fingerprint::descriptor) + "/default";
    CHECK_EQ(AServiceManager_addService(hal->asBinder().get(), name.c_str()), STATUS_OK);

    ABinderProcess_joinThreadPool();
    return 1;
}
