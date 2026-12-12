#include "link/device_key_store.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

namespace nexus::link {

namespace {

const char kNoNewKey[] = " A new key is not made in its place: every server that took this device's public line would "
                         "refuse it.";

bool fail(std::string* why, std::string text) {
    *why = std::move(text);
    return false;
}

} // namespace

bool keepDeviceKey(SecretStore& store, KeyFile& file, const KeyCrypto& crypto, KeptKey* out, std::string* why) {
    // readkc
    std::string kept;
    std::string error;
    const Stored inStore = store.read(&kept, &error);
    if (inStore == Stored::Failed)
        return fail(why, "cannot read the device's ssh key from the Keychain: " + error + "." + kNoNewKey);

    // readfile
    std::string old;
    const Stored inFile = file.read(&old, &error);
    if (inFile == Stored::Failed)
        return fail(why, "cannot read the device's old ssh key file: " + error + "." + kNoNewKey);

    KeptKey key;
    std::string wanted;   // the public line the store's item must have, after an add
    if (inFile == Stored::Found) {
        if (!crypto.publicLine(old, &wanted, &error))
            return fail(why, "the device's old ssh key file does not read as a key: " + error + "." + kNoNewKey);
        if (inStore == Stored::Found) {
            // A pass before this one added it and was cut short before the file went: the two must be one key.
            std::string line;
            if (!crypto.publicLine(kept, &line, &error))
                return fail(why, "the device's ssh key in the Keychain does not read as a key: " + error + "." +
                    kNoNewKey);
            if (line != wanted)
                return fail(why, "the device's ssh key in the Keychain (" + line + ") is not the one in its old key "
                    "file (" + wanted + "); neither is removed. Deleting the app removes the file and keeps the "
                    "Keychain's key, which is then the one used: give its line to the servers that know only the "
                    "file's.");
            key.privatePem = std::move(kept);
            key.publicLine = std::move(line);
        } else {
            key.privatePem = old;   // add, then readback, below
        }
        key.origin = KeyOrigin::Moved;
    } else if (inStore == Stored::Found) {
        if (!crypto.publicLine(kept, &key.publicLine, &error))
            return fail(why, "the device's ssh key in the Keychain does not read as a key: " + error + "." + kNoNewKey);
        key.privatePem = std::move(kept);
        key.origin = KeyOrigin::Kept;
        *out = std::move(key);
        return true;
    } else {
        // make: the store has none and there is no file, so no server knows a key of this device's.
        if (!crypto.make(&key.privatePem, &error)) return fail(why, "making the device's ssh key failed: " + error);
        if (!crypto.publicLine(key.privatePem, &wanted, &error))
            return fail(why, "the device's new ssh key does not read as a key: " + error);
        key.origin = KeyOrigin::Made;
    }

    if (inStore == Stored::Missing) {
        // add
        if (!store.add(key.privatePem, &error))
            return fail(why, "cannot keep the device's ssh key in the Keychain: " + error +
                (inFile == Stored::Found ? " (its old key file is kept)" : ""));
        // readback: the store gives back the key it was given, or the file stays.
        std::string back;
        if (store.read(&back, &error) != Stored::Found)
            return fail(why, "the Keychain did not give back the device's ssh key just kept in it" +
                (error.empty() ? std::string() : ": " + error) + (inFile == Stored::Found ? " (its old key file is kept)" : ""));
        std::string line;
        if (!crypto.publicLine(back, &line, &error) || line != wanted)
            return fail(why, "the Keychain gave back another key than the device's ssh key just kept in it" +
                std::string(inFile == Stored::Found ? " (its old key file is kept)" : ""));
        key.privatePem = std::move(back);
        key.publicLine = std::move(line);
    }

    // remove: the store's copy matched the file's, so the file can go.
    if (inFile == Stored::Found && !file.remove(&error))
        key.warning = "the device's ssh key is in the Keychain, but its old key file could not be removed (tried "
            "again next time): " + error;
    *out = std::move(key);
    return true;
}

Stored PosixKeyFile::read(std::string* value, std::string* why) {
    const int fd = open(path_.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
        if (errno == ENOENT) {
            // A `.new` left with no file is a key the old writer never renamed into place, never used: it goes.
            unlink((path_ + ".new").c_str());
            return Stored::Missing;
        }
        *why = path_ + ": " + std::strerror(errno);
        return Stored::Failed;
    }
    std::string bytes;
    char buffer[4096];
    for (;;) {
        const ssize_t n = ::read(fd, buffer, sizeof buffer);
        if (n == 0) break;
        if (n < 0) {
            if (errno == EINTR) continue;
            *why = path_ + ": " + std::strerror(errno);
            close(fd);
            return Stored::Failed;
        }
        bytes.append(buffer, std::size_t(n));
    }
    close(fd);
    *value = std::move(bytes);
    return Stored::Found;
}

bool PosixKeyFile::remove(std::string* why) {
    unlink((path_ + ".new").c_str());
    if (unlink(path_.c_str()) != 0 && errno != ENOENT) {
        *why = "cannot remove " + path_ + ": " + std::strerror(errno);
        return false;
    }
    return true;
}

} // namespace nexus::link
