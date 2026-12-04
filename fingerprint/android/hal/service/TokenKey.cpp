// SPDX-License-Identifier: Apache-2.0
#define LOG_TAG "nikel-fingerprint"

#include "TokenKey.h"

#include <endian.h>
#include <string.h>

#include <android-base/logging.h>
#include <keymaster/android_keymaster_utils.h>
#include <keymaster/km_openssl/ckdf.h>
#include <openssl/hmac.h>
#include <openssl/mem.h>
#include <openssl/rand.h>

namespace nikel::fingerprint {

namespace {

/* ISharedSecret.aidl */
const char kAgreementLabel[] = "KeymasterSharedMac";
const char kCheckLabel[] = "Keymaster HMAC Verification";

/* hw_auth_token_t (hardware/hw_auth_token.h) without its hmac field */
struct __attribute__((__packed__)) TokenBody {
    uint8_t version;
    uint64_t challenge;
    uint64_t user_id;
    uint64_t authenticator_id;
    uint32_t authenticator_type; /* network order */
    uint64_t timestamp;          /* network order */
};

}  // namespace

ndk::ScopedAStatus TokenKey::getSharedSecretParameters(SharedSecretParameters* params) {
    std::lock_guard lock(mLock);
    if (mNonce.empty()) {
        mNonce.resize(32);
        RAND_bytes(mNonce.data(), mNonce.size());
    }
    params->seed.assign(32, 0);
    params->nonce = mNonce;
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus TokenKey::computeSharedSecret(const std::vector<SharedSecretParameters>& params,
                                                 std::vector<uint8_t>* sharingCheck) {
    std::lock_guard lock(mLock);
    /* all zeros: kFakeAgreementKey of the software KeyMint and Gatekeeper */
    keymaster::KeymasterKeyBlob kak;
    keymaster::KeymasterKeyBlob key;
    if (!kak.Reset(32) || !key.Reset(32)) return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_STATE);
    memset(kak.writable_data(), 0, 32);
    keymaster::KeymasterBlob label(reinterpret_cast<const uint8_t*>(kAgreementLabel),
                                   strlen(kAgreementLabel));

    std::vector<keymaster::KeymasterBlob> context;
    bool mine = false;
    for (const auto& p : params) {
        context.emplace_back(p.seed.data(), p.seed.size());
        context.emplace_back(p.nonce.data(), p.nonce.size());
        if (p.nonce == mNonce && p.seed == std::vector<uint8_t>(32, 0)) mine = true;
    }
    if (!mine) {
        LOG(ERROR) << "shared secret: our parameters are not in the list";
        return ndk::ScopedAStatus::fromServiceSpecificError(-38 /* INVALID_ARGUMENT */);
    }
    static_assert(sizeof(keymaster_blob_t) == sizeof(keymaster::KeymasterBlob));
    if (keymaster::ckdf(kak, label, reinterpret_cast<keymaster_blob_t*>(context.data()),
                        context.size(), &key) != KM_ERROR_OK) {
        LOG(ERROR) << "shared secret: key derivation failed";
        return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_STATE);
    }
    mKey.assign(key.key_material, key.key_material + key.key_material_size);

    sharingCheck->assign(32, 0);
    unsigned int len = 32;
    HMAC(EVP_sha256(), mKey.data(), mKey.size(), reinterpret_cast<const uint8_t*>(kCheckLabel),
         strlen(kCheckLabel), sharingCheck->data(), &len);
    LOG(INFO) << "shared secret agreed with " << params.size() << " parties";
    return ndk::ScopedAStatus::ok();
}

bool TokenKey::mac(const HardwareAuthToken& hat, uint8_t out[32]) {
    std::lock_guard lock(mLock);
    if (mKey.empty()) {
        LOG(ERROR) << "no token key yet (shared secret not negotiated)";
        return false;
    }
    TokenBody b = {
            .version = 0,
            .challenge = static_cast<uint64_t>(hat.challenge),
            .user_id = static_cast<uint64_t>(hat.userId),
            .authenticator_id = static_cast<uint64_t>(hat.authenticatorId),
            .authenticator_type = htobe32(static_cast<uint32_t>(hat.authenticatorType)),
            .timestamp = htobe64(static_cast<uint64_t>(hat.timestamp.milliSeconds)),
    };
    unsigned int len = 32;
    return HMAC(EVP_sha256(), mKey.data(), mKey.size(), reinterpret_cast<const uint8_t*>(&b),
                sizeof(b), out, &len) != nullptr;
}

bool TokenKey::ready() {
    std::lock_guard lock(mLock);
    return !mKey.empty();
}

bool TokenKey::verify(const HardwareAuthToken& hat) {
    uint8_t m[32];
    return hat.mac.size() == 32 && mac(hat, m) && CRYPTO_memcmp(m, hat.mac.data(), 32) == 0;
}

bool TokenKey::sign(HardwareAuthToken* hat) {
    uint8_t m[32];
    if (!mac(*hat, m)) return false;
    hat->mac.assign(m, m + 32);
    return true;
}

}  // namespace nikel::fingerprint
