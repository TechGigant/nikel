/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <mutex>
#include <vector>

#include <aidl/android/hardware/keymaster/HardwareAuthToken.h>
#include <aidl/android/hardware/security/sharedsecret/BnSharedSecret.h>

namespace nikel::fingerprint {

using aidl::android::hardware::keymaster::HardwareAuthToken;
using aidl::android::hardware::security::sharedsecret::SharedSecretParameters;

/*
 * The key that authenticates auth tokens. This phone's key services are the software ones
 * (KeyMint and Gatekeeper "nonsecure"); they agree on the key at every boot through ISharedSecret,
 * and we take part in that agreement the same way the software Gatekeeper does. No TEE is
 * involved anywhere, which is why the sensor is declared WEAK.
 */
class TokenKey : public aidl::android::hardware::security::sharedsecret::BnSharedSecret {
  public:
    ndk::ScopedAStatus getSharedSecretParameters(SharedSecretParameters* params) override;
    ndk::ScopedAStatus computeSharedSecret(const std::vector<SharedSecretParameters>& params,
                                           std::vector<uint8_t>* sharingCheck) override;

    bool verify(const HardwareAuthToken& hat);
    bool sign(HardwareAuthToken* hat);
    bool ready();

  private:
    bool mac(const HardwareAuthToken& hat, uint8_t out[32]);

    std::mutex mLock;
    std::vector<uint8_t> mNonce;
    std::vector<uint8_t> mKey;
};

}  // namespace nikel::fingerprint
