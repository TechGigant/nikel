// SPDX-License-Identifier: Apache-2.0
#define LOG_TAG "nikel-fingerprint"

#include "Session.h"

#include <unistd.h>

#include <thread>

#include <aidl/android/hardware/biometrics/common/BnCancellationSignal.h>
#include <android-base/logging.h>

namespace nikel::fingerprint {

using aidl::android::hardware::biometrics::Callable;

namespace {

class CancelSignal : public common::BnCancellationSignal {
  public:
    explicit CancelSignal(std::shared_ptr<Cancel> c) : mCancel(std::move(c)) {}
    ndk::ScopedAStatus cancel() override {
        mCancel->set();
        return ndk::ScopedAStatus::ok();
    }

  private:
    std::shared_ptr<Cancel> mCancel;
};

void onClientDeath(void* cookie) {
    LOG(INFO) << "the framework's fingerprint service died";
    auto* session = static_cast<Session*>(cookie);
    if (session && !session->isClosed()) session->close();
}

}  // namespace

Session::Session(int userId, std::shared_ptr<ISessionCallback> cb, Engine* engine,
                 WorkerThread* worker)
    : mUserId(userId), mCb(std::move(cb)), mEngine(engine), mWorker(worker) {
    mDeathRecipient = AIBinder_DeathRecipient_new(onClientDeath);
}

void Session::linkToDeath(AIBinder* binder) {
    AIBinder_linkToDeath(binder, mDeathRecipient, this);
}

template <typename F>
void Session::run(F f) {
    /* the queue is short; a refused task would leave the framework waiting for its callback */
    while (!mWorker->schedule(Callable::from(f))) usleep(10000);
}

std::shared_ptr<common::ICancellationSignal> Session::newCancel(std::shared_ptr<Cancel>* c) {
    *c = std::make_shared<Cancel>();
    std::lock_guard lock(mLock);
    mRunning = *c;
    return ndk::SharedRefBase::make<CancelSignal>(*c);
}

ndk::ScopedAStatus Session::generateChallenge() {
    run([this] { mEngine->generateChallenge(mCb.get()); });
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::revokeChallenge(int64_t challenge) {
    run([this, challenge] { mEngine->revokeChallenge(mCb.get(), challenge); });
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::enroll(const HardwareAuthToken& hat,
                                   std::shared_ptr<common::ICancellationSignal>* out) {
    std::shared_ptr<Cancel> c;
    *out = newCancel(&c);
    run([this, hat, c] {
        mEngine->enroll(mCb.get(), mUserId, hat, c.get());
        mEngine->idle();
    });
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::authenticate(int64_t operationId,
                                         std::shared_ptr<common::ICancellationSignal>* out) {
    std::shared_ptr<Cancel> c;
    *out = newCancel(&c);
    run([this, operationId, c] {
        mEngine->authenticate(mCb.get(), mUserId, operationId, c.get());
        mEngine->idle();
        int64_t left = mEngine->timedLockoutLeft();
        if (left <= 0) return;
        /* the framework waits to be told when a timed lockout is over */
        std::thread([self = ref<Session>(), left] {
            usleep(left * 1000 + 100000);
            if (!self->mClosed) self->run([self] { self->mEngine->lockoutExpired(self->mCb.get()); });
        }).detach();
    });
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::detectInteraction(std::shared_ptr<common::ICancellationSignal>* out) {
    std::shared_ptr<Cancel> c;
    *out = newCancel(&c);
    run([this, c] {
        mEngine->detectInteraction(mCb.get(), c.get());
        mEngine->idle();
    });
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::enumerateEnrollments() {
    run([this] { mEngine->enumerate(mCb.get(), mUserId); });
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::removeEnrollments(const std::vector<int32_t>& ids) {
    run([this, ids] { mEngine->remove(mCb.get(), mUserId, ids); });
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::getAuthenticatorId() {
    run([this] { mEngine->getAuthenticatorId(mCb.get(), mUserId); });
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::invalidateAuthenticatorId() {
    run([this] { mEngine->invalidateAuthenticatorId(mCb.get(), mUserId); });
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::resetLockout(const HardwareAuthToken& hat) {
    run([this, hat] { mEngine->resetLockout(mCb.get(), hat); });
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::close() {
    {
        std::lock_guard lock(mLock);
        if (mRunning) mRunning->set();
    }
    mClosed = true;
    mCb->onSessionClosed();
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus Session::authenticateWithContext(
        int64_t operationId, const common::OperationContext&,
        std::shared_ptr<common::ICancellationSignal>* out) {
    return authenticate(operationId, out);
}

ndk::ScopedAStatus Session::enrollWithContext(const HardwareAuthToken& hat,
                                              const common::OperationContext&,
                                              std::shared_ptr<common::ICancellationSignal>* out) {
    return enroll(hat, out);
}

ndk::ScopedAStatus Session::detectInteractionWithContext(
        const common::OperationContext&, std::shared_ptr<common::ICancellationSignal>* out) {
    return detectInteraction(out);
}

/* the rest is for sensors under the display */
ndk::ScopedAStatus Session::onPointerDown(int32_t, int32_t, int32_t, float, float) {
    return ndk::ScopedAStatus::ok();
}
ndk::ScopedAStatus Session::onPointerUp(int32_t) {
    return ndk::ScopedAStatus::ok();
}
ndk::ScopedAStatus Session::onUiReady() {
    return ndk::ScopedAStatus::ok();
}
ndk::ScopedAStatus Session::onPointerDownWithContext(const PointerContext&) {
    return ndk::ScopedAStatus::ok();
}
ndk::ScopedAStatus Session::onPointerUpWithContext(const PointerContext&) {
    return ndk::ScopedAStatus::ok();
}
ndk::ScopedAStatus Session::onContextChanged(const common::OperationContext&) {
    return ndk::ScopedAStatus::ok();
}
ndk::ScopedAStatus Session::onPointerCancelWithContext(const PointerContext&) {
    return ndk::ScopedAStatus::ok();
}
ndk::ScopedAStatus Session::setIgnoreDisplayTouches(bool) {
    return ndk::ScopedAStatus::ok();
}

}  // namespace nikel::fingerprint
