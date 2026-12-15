// Where the device's ssh key is kept (docs/ios.md, "The device's key"; roadmap t-edge-4): in a secret store (the
// Keychain on iOS, this device only and never synchronized: src/link/keychain_store.h), and no longer in the plain file
// `ssh-key` in the client home, which goes into the device's backups.
//
// A device that already has the file keeps the SAME key: every server that took this device's public line has pinned
// it, and a new key would be refused by each one. So the file is moved, not replaced: read, added to the store, read
// back from the store and compared by its public line, and only then removed. keepDeviceKey does one pass of that, and
// every pass is the same (idempotent): a pass cut short at any step (the app ended, the store failed) leaves the file in
// place until the store's copy has been read back and matched, and the next pass carries on from what it finds.
//
// The store is never written over and never asked to forget: `add` adds an item that is not there, and fails if one is.
// A store that cannot be read (the Keychain locked, or any other error) is a loud failure, never taken for an empty one:
// making a new key there would lose the one the servers know. A key is made only when the store says it has none and
// there is no file.
//
// The model is models/DeviceKeyMigration.tla, bound to this code by tests/model/device_key_walk.cpp's traces
// (DeviceKeyMigrationTrace.tla). The steps, in the order this code takes them and the model names them:
//
//   readkc    the store's item: Found, Missing or Failed (Failed: stop, loud)
//   readfile  the old file: Found, Missing or Failed (Failed: stop, loud)
//   make      only with neither: a new key
//   add       the file's key, or the new one, into the store (only when the store had none)
//   readback  the store's item again, which must be the key just added (by its public line)
//   remove    the old file, only once the store's copy matched it
//
// Pure: no OS, no crypto, no time. The store, the file and the crypto are passed in (the unit tests and the walk pass
// fakes; src/link/inapp_ssh.cpp passes the Keychain, the client home's file and OpenSSL).

#pragma once

#include <functional>
#include <string>

namespace nexus::link {

enum class Stored { Found, Missing, Failed };

// The secret store that keeps the device's key: one item, its value the key's private PEM.
class SecretStore {
public:
    virtual ~SecretStore() = default;
    // Found, with the value; Missing if there is no item; Failed, with why, for anything else (locked, denied).
    virtual Stored read(std::string* value, std::string* why) = 0;
    // Adds the item. False, with why, if it could not, or if an item is already there (it is never written over).
    virtual bool add(const std::string& value, std::string* why) = 0;
};

// The key's old place, the file `ssh-key` in the client home.
class KeyFile {
public:
    virtual ~KeyFile() = default;
    // Found, with its bytes; Missing if there is no file; Failed, with why, if it is there but cannot be read.
    virtual Stored read(std::string* value, std::string* why) = 0;
    // Removes it. False, with why, if it is still there.
    virtual bool remove(std::string* why) = 0;
};

struct KeyCrypto {
    // A new private key, as PEM. False, with why.
    std::function<bool(std::string* pem, std::string* why)> make;
    // The authorized_keys line of the key in `pem` (the public half). False, with why, if it does not read as a key.
    std::function<bool(const std::string& pem, std::string* line, std::string* why)> publicLine;
};

// Where the key that keepDeviceKey gave came from, this pass.
enum class KeyOrigin {
    Kept,    // the store had it, and there was no file
    Moved,   // the file's key, now in the store (added this pass, or found there matching the file); the file removed
    Made,    // neither had one: a new key, in the store
};

struct KeptKey {
    std::string privatePem;
    std::string publicLine;
    KeyOrigin origin = KeyOrigin::Kept;
    std::string warning;   // set when the key is good but the old file could not be removed (tried again next pass)
};

// One pass, above. True with the key; false, with why, and nothing removed or written over.
bool keepDeviceKey(SecretStore& store, KeyFile& file, const KeyCrypto& crypto, KeptKey* out, std::string* why);

// The key file `path` on a POSIX file system. A stale `<path>.new` (a key the old writer never put in place, so never
// used) is removed with the file, and on a read that finds no file.
class PosixKeyFile : public KeyFile {
public:
    explicit PosixKeyFile(std::string path) : path_(std::move(path)) {}
    Stored read(std::string* value, std::string* why) override;
    bool remove(std::string* why) override;

private:
    std::string path_;
};

} // namespace nexus::link
