// A seeded random walk of where the device's ssh key is kept (src/link/device_key_store.h, keepDeviceKey), written as a
// trace for TLC to check against models/DeviceKeyMigration.tla (DeviceKeyMigrationTrace.tla):
//
//   device_key_walk <seed> <steps> <out.tla> [--faulty-regenerate]
//
// The walk runs the real keepDeviceKey, pass after pass, over a fake Keychain, a fake key file and fake crypto (keys
// are numbers), and plays the world around it: before any step of a pass it may end the app (a crash), lock or unlock
// the Keychain, and the Keychain may refuse or lose an add, or the file refuse to go. Each step the code takes is
// recorded (readkc, readfile, make, add, readback, remove), with the pass's start and end (done, with the key it gave,
// or fail), and the state after it: the file's key, the store's, whether the store is unlocked, and every key a pass
// has given.
//
//   --faulty-regenerate  the fake Keychain answers "no item" when it is locked, as a wrapper that maps every error to
//                        not-found would: the code goes on as if the store were empty, and with no file makes a key
//                        while the store may hold one. The spec stops the pass at a store it cannot read, so no step
//                        of it follows (a deadlock).

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <optional>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "link/device_key_store.h"

namespace {

using namespace nexus::link;

struct Crash {};

int keyNumber(const std::optional<std::string>& pem) {
    return pem ? std::atoi(pem->c_str() + 4) : 0;
}

class Walk;

class WalkStore : public SecretStore {
public:
    explicit WalkStore(Walk& w) : w_(w) {}
    Stored read(std::string* value, std::string* why) override;
    bool add(const std::string& value, std::string* why) override;

private:
    Walk& w_;
    bool readBefore_ = false;
};

class WalkFile : public KeyFile {
public:
    explicit WalkFile(Walk& w) : w_(w) {}
    Stored read(std::string* value, std::string* why) override;
    bool remove(std::string* why) override;

private:
    Walk& w_;
};

class Walk {
public:
    Walk(std::uint64_t seed, bool faulty) : faulty_(faulty), rng_(seed) {
        // An older build's key file to move, but on every fourth seed, which starts as a fresh install.
        if (seed % 4 != 0) {
            file = "key-1";
            pinned_.insert(1);
        }
        crypto_.make = [this](std::string* pem, std::string*) {
            before();
            *pem = "key-" + std::to_string(next_++);
            record("make");
            return true;
        };
        crypto_.publicLine = [](const std::string& pem, std::string* line, std::string* why) {
            if (pem.rfind("key-", 0) != 0) {
                *why = "not a key";
                return false;
            }
            *line = "pub " + pem.substr(4);
            return true;
        };
        record("init");
    }

    // One pass, or a lock or unlock between passes.
    void pass() {
        // The person unlocks soon after a lock, so that passes run unlocked as often as not.
        if ((!up && chance(2)) || chance(6)) {
            toggle();
            return;
        }
        record("start");
        WalkStore store(*this);
        WalkFile keyFile(*this);
        KeptKey key;
        std::string why;
        try {
            const bool ok = keepDeviceKey(store, keyFile, crypto_, &key, &why);
            before();
            if (ok) {
                pinned_.insert(keyNumber(key.privatePem));
                record("done", keyNumber(key.privatePem));
            } else {
                record("fail");
            }
        } catch (const Crash&) {
            record("crash");
        }
    }

    std::size_t size() const { return trace_.size(); }
    bool faultFired() const { return faultFired_; }

    void write(const char* path, std::uint64_t seed) const {
        std::ofstream out(path);
        out << "---- MODULE DeviceKeyMigrationTraceData ----\n"
            << "\\* Written by tests/model/device_key_walk.cpp, seed " << seed
            << (faulty_ ? ", --faulty-regenerate" : "") << ".\nEXTENDS Naturals, Sequences\nTraceMaxKey == " << next_
            << "\nTrace == <<\n";
        for (std::size_t i = 0; i < trace_.size(); ++i) out << trace_[i] << (i + 1 < trace_.size() ? ",\n" : "\n");
        out << ">>\n====\n";
    }

    // Before each step of the code: the app may end, or the Keychain lock or unlock.
    void before() {
        if (chance(25)) throw Crash{};
        if (chance(30)) toggle();
    }

    bool chance(int in) { return std::uniform_int_distribution<int>(1, in)(rng_) == 1; }

    void toggle() {
        up = !up;
        record(up ? "unlock" : "lock");
    }

    void record(const char* op, int key = 0, bool ok = true) {
        std::ostringstream st;
        st << "[op |-> \"" << op << "\", file |-> " << keyNumber(file) << ", kc |-> " << keyNumber(kc)
           << ", up |-> " << (up ? "TRUE" : "FALSE") << ", pinned |-> {";
        bool first = true;
        for (const int p : pinned_) {
            st << (first ? "" : ", ") << p;
            first = false;
        }
        st << "}, key |-> " << key << ", ok |-> " << (ok ? "TRUE" : "FALSE") << "]";
        trace_.push_back(st.str());
    }

    std::optional<std::string> file;
    std::optional<std::string> kc;
    bool up = true;
    bool faulty_;
    bool faultFired_ = false;
    int refusedWithFile = 0;

private:
    std::mt19937_64 rng_;
    KeyCrypto crypto_;
    int next_ = 2;
    std::set<int> pinned_;
    std::vector<std::string> trace_;
};

Stored WalkStore::read(std::string* value, std::string* why) {
    w_.before();
    Stored r;
    if (!w_.up) {
        if (w_.faulty_ && !readBefore_) w_.faultFired_ = true;
        r = w_.faulty_ ? Stored::Missing : Stored::Failed;
        *why = "locked";
    } else if (w_.kc) {
        *value = *w_.kc;
        r = Stored::Found;
    } else {
        r = Stored::Missing;
    }
    // The first read of a pass is readkc; one after an add is readback.
    w_.record(readBefore_ ? "readback" : "readkc");
    readBefore_ = true;
    return r;
}

bool WalkStore::add(const std::string& value, std::string* why) {
    w_.before();
    bool ok = true;
    // The first three adds with a file to move are refused (a Keychain error), so that every walk that starts with
    // a file checks what the code does to the file then: a code that removed it (the review's mutant M4) takes a
    // step no branch of the spec takes, on every such seed, not by chance.
    const bool forced = w_.file && w_.refusedWithFile < 3;
    if (forced) ++w_.refusedWithFile;
    if (!w_.up || w_.kc || forced || w_.chance(4)) {
        *why = "refused";   // locked, an item there, or another Keychain error
        ok = false;
    } else if (!w_.chance(6)) {
        w_.kc = value;   // else: lost, though it says yes
    }
    w_.record("add", 0, ok);
    return ok;
}

Stored WalkFile::read(std::string* value, std::string*) {
    w_.before();
    w_.record("readfile");
    if (!w_.file) return Stored::Missing;
    *value = *w_.file;
    return Stored::Found;
}

bool WalkFile::remove(std::string* why) {
    w_.before();
    const bool gone = !w_.chance(6);
    if (gone)
        w_.file.reset();
    else
        *why = "busy";
    w_.record("remove");
    return gone;
}

} // namespace

int main(int argc, char** argv) {
    const bool faulty = argc == 5 && std::strcmp(argv[4], "--faulty-regenerate") == 0;
    if (argc != 4 && !faulty) {
        std::fprintf(stderr, "usage: device_key_walk <seed> <steps> <out.tla> [--faulty-regenerate]\n");
        return 2;
    }
    const std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    const std::size_t steps = std::strtoull(argv[2], nullptr, 10);
    Walk walk(seed, faulty);
    while (walk.size() < steps) walk.pass();
    if (faulty && !walk.faultFired()) {
        std::fprintf(stderr, "device_key_walk: the fault never fired in %zu steps\n", steps);
        return 1;
    }
    walk.write(argv[3], seed);
    return 0;
}
