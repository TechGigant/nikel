/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <atomic>

#include <aidl/android/hardware/biometrics/fingerprint/BnSession.h>

#include "Engine.h"
#include "thread/WorkerThread.h"

namespace nikel::fingerprint {

namespace common = aidl::android::hardware::biometrics::common;
using aidl::android::hardware::biometrics::WorkerThread;
using aidl::android::hardware::biometrics::fingerprint::PointerContext;

/* Binder calls are queued for the worker thread, which runs them one at a time in the engine. */
class Session : public aidl::android::hardware::biometrics::fingerprint::BnSession {
  public:
    Session(int userId, std::shared_ptr<ISessionCallback> cb, Engine* engine,
            WorkerThread* worker);

    ndk::ScopedAStatus generateChallenge() override;
    ndk::ScopedAStatus revokeChallenge(int64_t challenge) override;
    ndk::ScopedAStatus enroll(const HardwareAuthToken& hat,
                              std::shared_ptr<common::ICancellationSignal>* out) override;
    ndk::ScopedAStatus authenticate(int64_t operationId,
                                    std::shared_ptr<common::ICancellationSignal>* out) override;
    ndk::ScopedAStatus detectInteraction(
            std::shared_ptr<common::ICancellationSignal>* out) override;
    ndk::ScopedAStatus enumerateEnrollments() override;
    ndk::ScopedAStatus removeEnrollments(const std::vector<int32_t>& ids) override;
    ndk::ScopedAStatus getAuthenticatorId() override;
    ndk::ScopedAStatus invalidateAuthenticatorId() override;
    ndk::ScopedAStatus resetLockout(const HardwareAuthToken& hat) override;
    ndk::ScopedAStatus close() override;

    ndk::ScopedAStatus onPointerDown(int32_t, int32_t, int32_t, float, float) override;
    ndk::ScopedAStatus onPointerUp(int32_t) override;
    ndk::ScopedAStatus onUiReady() override;
    ndk::ScopedAStatus authenticateWithContext(
            int64_t operationId, const common::OperationContext& context,
            std::shared_ptr<common::ICancellationSignal>* out) override;
    ndk::ScopedAStatus enrollWithContext(
            const HardwareAuthToken& hat, const common::OperationContext& context,
            std::shared_ptr<common::ICancellationSignal>* out) override;
    ndk::ScopedAStatus detectInteractionWithContext(
            const common::OperationContext& context,
            std::shared_ptr<common::ICancellationSignal>* out) override;
    ndk::ScopedAStatus onPointerDownWithContext(const PointerContext&) override;
    ndk::ScopedAStatus onPointerUpWithContext(const PointerContext&) override;
    ndk::ScopedAStatus onContextChanged(const common::OperationContext&) override;
    ndk::ScopedAStatus onPointerCancelWithContext(const PointerContext&) override;
    ndk::ScopedAStatus setIgnoreDisplayTouches(bool) override;

    bool isClosed() const { return mClosed; }
    void linkToDeath(AIBinder* binder);

  private:
    template <typename F>
    void run(F f);
    /* the operation the framework is about to replace must stop polling */
    std::shared_ptr<common::ICancellationSignal> newCancel(std::shared_ptr<Cancel>* c);

    int mUserId;
    std::shared_ptr<ISessionCallback> mCb;
    Engine* mEngine;
    WorkerThread* mWorker;
    std::atomic<bool> mClosed{false};
    std::mutex mLock;
    std::shared_ptr<Cancel> mRunning;
    AIBinder_DeathRecipient* mDeathRecipient;
};

}  // namespace nikel::fingerprint
