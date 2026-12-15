// The Keychain as the device key's store (src/link/device_key_store.h), on iOS and iPadOS: one generic-password item,
// by service and account, its data the key's private PEM.
//
// The item is kSecAttrAccessibleAfterFirstUnlockThisDeviceOnly and not synchronizable:
// - ThisDeviceOnly: never in iCloud Keychain, and never restored onto another device from a backup (an encrypted
//   backup carries it only for this same device; an unencrypted one not at all). The key stays this device's.
// - AfterFirstUnlock, not WhenUnlocked: the link's thread dials again by itself (src/link/client.h, sync/redial.h),
//   and that can fall while the device is locked: in the seconds the system gives an app it has just put in the
//   background, and on any later wake in the background. WhenUnlocked would make each of those a failure to read the
//   key until the person unlocks. The old file had iOS's default protection for an app's files,
//   CompleteUntilFirstUserAuthentication, which is the same class, so this protects the key no less than before
//   while taking it out of backups.
//
// Never written over: add uses SecItemAdd alone, which fails on an item already there (errSecDuplicateItem). Not unit
// tested (that would reach the real Keychain); the migration over it is, with a fake store.

#pragma once

#include <string>

#include "link/device_key_store.h"

namespace nexus::link {

class KeychainStore : public SecretStore {
public:
    KeychainStore(std::string service, std::string account)
        : service_(std::move(service)), account_(std::move(account)) {}
    Stored read(std::string* value, std::string* why) override;
    bool add(const std::string& value, std::string* why) override;

private:
    std::string service_;
    std::string account_;
};

// The device key's item in the app's Keychain.
extern const char kDeviceKeyService[];
extern const char kDeviceKeyAccount[];

} // namespace nexus::link
