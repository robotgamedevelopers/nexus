// Unit tests of where the device's ssh key is kept (src/link/device_key_store.h): a fresh install makes its key into the
// store; a key file an older build left is moved into the store, the same key, and removed only once the store gives it
// back; a move cut short at every step, once or twice, ends with the same key and never a second one; a key already
// moved is kept; a store that cannot be read fails loud and never makes a key. Over a fake store, a fake file and fake
// crypto (the keys are names, not keys); the POSIX key file over a directory of the test's own, which is its argument.
// No time, no sockets, no network.
//
// Usage: device_key_unit DIR

#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <fstream>
#include <optional>
#include <string>

#include "link/device_key_store.h"

namespace {

using namespace nexus::link;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

// The app ended between two steps.
struct Crash {};

// Counts the steps the code takes (readkc, readfile, make, add, readback, remove) and ends the app before step crashAt.
struct Steps {
    int taken = 0;
    int crashAt = 0;   // 0: never
    void step() {
        ++taken;
        if (taken == crashAt) throw Crash{};
    }
};

class FakeStore : public SecretStore {
public:
    explicit FakeStore(Steps& steps) : steps_(steps) {}
    std::optional<std::string> item;
    bool up = true;          // false: locked, every call fails
    bool lossy = false;      // add says yes and keeps nothing
    bool refuses = false;    // add fails (a Keychain error), the store still readable
    int adds = 0;
    Stored read(std::string* value, std::string* why) override {
        steps_.step();
        if (!up) {
            *why = "locked";
            return Stored::Failed;
        }
        if (!item) return Stored::Missing;
        *value = *item;
        return Stored::Found;
    }
    bool add(const std::string& value, std::string* why) override {
        steps_.step();
        ++adds;
        if (!up || item || refuses) {
            *why = !up ? "locked" : item ? "an item is already there" : "refused";
            return false;
        }
        if (!lossy) item = value;
        return true;
    }

private:
    Steps& steps_;
};

class FakeFile : public KeyFile {
public:
    explicit FakeFile(Steps& steps) : steps_(steps) {}
    std::optional<std::string> bytes;
    bool unreadable = false;
    bool stuck = false;   // remove fails
    int removes = 0;
    Stored read(std::string* value, std::string* why) override {
        steps_.step();
        if (!bytes) return Stored::Missing;
        if (unreadable) {
            *why = "denied";
            return Stored::Failed;
        }
        *value = *bytes;
        return Stored::Found;
    }
    bool remove(std::string* why) override {
        steps_.step();
        ++removes;
        if (stuck) {
            *why = "busy";
            return false;
        }
        bytes.reset();
        return true;
    }

private:
    Steps& steps_;
};

// Keys are `key-<n>`; a key's public line is `pub <n>`; anything else does not read as a key.
struct FakeCrypto {
    Steps& steps;
    int next = 2;   // key-1 is the old file's
    int made = 0;
    KeyCrypto crypto() {
        KeyCrypto c;
        c.make = [this](std::string* pem, std::string*) {
            steps.step();
            ++made;
            *pem = "key-" + std::to_string(next++);
            return true;
        };
        c.publicLine = [](const std::string& pem, std::string* line, std::string* why) {
            if (pem.rfind("key-", 0) != 0) {
                *why = "not a key";
                return false;
            }
            *line = "pub " + pem.substr(4);
            return true;
        };
        return c;
    }
};

struct World {
    Steps steps;
    FakeStore store{steps};
    FakeFile file{steps};
    FakeCrypto crypto{steps};
    KeyCrypto c = crypto.crypto();

    // One pass; nullopt if the app ended in it.
    std::optional<bool> pass(KeptKey* out, std::string* why, int crashAt = 0) {
        steps.taken = 0;
        steps.crashAt = crashAt;
        try {
            const bool ok = keepDeviceKey(store, file, c, out, why);
            steps.crashAt = 0;
            return ok;
        } catch (const Crash&) {
            steps.crashAt = 0;
            return std::nullopt;
        }
    }
};

void fresh_install_makes_its_key_into_the_store() {
    World w;
    KeptKey k;
    std::string why;
    CHECK(w.pass(&k, &why) == true);
    CHECK(k.origin == KeyOrigin::Made);
    CHECK(k.privatePem == "key-2" && k.publicLine == "pub 2");
    CHECK(w.store.item == "key-2");
    CHECK(!w.file.bytes && w.file.removes == 0);
    CHECK(w.crypto.made == 1);

    // The next launch keeps it: no key is made again.
    KeptKey again;
    CHECK(w.pass(&again, &why) == true);
    CHECK(again.origin == KeyOrigin::Kept && again.privatePem == "key-2" && again.publicLine == "pub 2");
    CHECK(w.crypto.made == 1 && w.store.adds == 1);
}

void a_key_file_is_moved_the_same_key() {
    World w;
    w.file.bytes = "key-1";
    KeptKey k;
    std::string why;
    CHECK(w.pass(&k, &why) == true);
    CHECK(k.origin == KeyOrigin::Moved);
    CHECK(k.privatePem == "key-1" && k.publicLine == "pub 1");
    CHECK(w.store.item == "key-1");
    CHECK(!w.file.bytes);
    CHECK(w.crypto.made == 0);
    CHECK(k.warning.empty());
    // The steps of the move, in the model's order: readkc, readfile, add, readback, remove.
    CHECK(w.steps.taken == 5);
}

void already_moved_is_kept() {
    World w;
    w.store.item = "key-1";
    KeptKey k;
    std::string why;
    CHECK(w.pass(&k, &why) == true);
    CHECK(k.origin == KeyOrigin::Kept && k.privatePem == "key-1" && k.publicLine == "pub 1");
    CHECK(w.store.adds == 0 && w.file.removes == 0 && w.crypto.made == 0);
}

// A move cut short after the store took the key and before the file went: the next pass matches the two and removes
// the file, adding nothing.
void a_move_found_half_done_is_finished() {
    World w;
    w.file.bytes = "key-1";
    w.store.item = "key-1";
    KeptKey k;
    std::string why;
    CHECK(w.pass(&k, &why) == true);
    CHECK(k.origin == KeyOrigin::Moved && k.privatePem == "key-1");
    CHECK(w.store.adds == 0 && !w.file.bytes);
}

// The app ends before each step of a move in turn, and then before each step of the pass after it too; every pass
// after that is whole. Each time: the file is there until the store holds its key, no key is ever made, and the move
// ends with the file's key in the store and the file gone.
void a_move_cut_short_at_any_step_keeps_the_key() {
    for (int first = 1; first <= 5; ++first) {
        for (int second = 0; second <= 5; ++second) {
            World w;
            w.file.bytes = "key-1";
            KeptKey k;
            std::string why;
            CHECK(!w.pass(&k, &why, first).has_value());
            CHECK(w.file.bytes == "key-1" || w.store.item == "key-1");
            CHECK(!w.store.item || w.store.item == "key-1");
            if (second != 0) {
                const auto r = w.pass(&k, &why, second);
                CHECK(!r.has_value() || *r);
                CHECK(w.file.bytes == "key-1" || w.store.item == "key-1");
            }
            CHECK(w.pass(&k, &why) == true);
            CHECK(k.privatePem == "key-1" && k.publicLine == "pub 1");
            CHECK(w.store.item == "key-1" && !w.file.bytes);
            CHECK(w.crypto.made == 0);
        }
    }
}

// A fresh install cut short before each step: a key made but never kept is never used, so the next pass makes
// another; once one is in the store, it is the one kept.
void a_fresh_install_cut_short_makes_one_key_that_stays() {
    for (int at = 1; at <= 5; ++at) {
        World w;
        KeptKey k;
        std::string why;
        CHECK(!w.pass(&k, &why, at).has_value());
        const std::optional<std::string> held = w.store.item;
        CHECK(w.pass(&k, &why) == true);
        if (held) CHECK(k.privatePem == *held && k.origin == KeyOrigin::Kept);
        CHECK(w.store.item == k.privatePem);
        KeptKey again;
        CHECK(w.pass(&again, &why) == true);
        CHECK(again.privatePem == k.privatePem && again.origin == KeyOrigin::Kept);
    }
}

// A store that cannot be read (the Keychain locked, or any error) fails loud and makes no key, whatever is there.
void a_store_that_cannot_be_read_fails_loud_and_never_makes_a_key() {
    {
        World w;   // fresh, but the store fails: nothing is made, nothing added
        w.store.up = false;
        KeptKey k;
        std::string why;
        CHECK(w.pass(&k, &why) == false);
        CHECK(why.find("cannot read the device's ssh key from the Keychain: locked") != std::string::npos);
        CHECK(why.find("A new key is not made") != std::string::npos);
        CHECK(w.crypto.made == 0 && w.store.adds == 0);
    }
    {
        World w;   // moved before: the store fails, the key in it is left alone
        w.store.item = "key-1";
        w.store.up = false;
        KeptKey k;
        std::string why;
        CHECK(w.pass(&k, &why) == false);
        CHECK(w.crypto.made == 0 && w.store.adds == 0 && w.store.item == "key-1");
        w.store.up = true;
        CHECK(w.pass(&k, &why) == true);
        CHECK(k.privatePem == "key-1" && k.origin == KeyOrigin::Kept);
    }
    {
        World w;   // a file to move, and the store fails: the file stays
        w.file.bytes = "key-1";
        w.store.up = false;
        KeptKey k;
        std::string why;
        CHECK(w.pass(&k, &why) == false);
        CHECK(w.file.bytes == "key-1" && w.file.removes == 0 && w.crypto.made == 0);
    }
}

// The store can be read but will not take the key (a Keychain error on the add): the pass fails, and the old file is
// neither removed nor touched, so the key the servers know is kept; the next pass moves it.
void a_failed_add_leaves_the_file() {
    World w;
    w.file.bytes = "key-1";
    w.store.refuses = true;
    KeptKey k;
    std::string why;
    CHECK(w.pass(&k, &why) == false);
    CHECK(why.find("cannot keep the device's ssh key in the Keychain: refused") != std::string::npos);
    CHECK(why.find("old key file is kept") != std::string::npos);
    CHECK(w.file.bytes == "key-1" && w.file.removes == 0);
    CHECK(!w.store.item && w.crypto.made == 0);
    w.store.refuses = false;
    CHECK(w.pass(&k, &why) == true);
    CHECK(k.privatePem == "key-1" && w.store.item == "key-1" && !w.file.bytes);
}

// The store says it kept the key and then does not give it back, or gives back another, or holds another than the
// file's: the file stays.
void the_file_stays_until_the_store_gives_its_key_back() {
    {
        World w;
        w.file.bytes = "key-1";
        w.store.lossy = true;
        KeptKey k;
        std::string why;
        CHECK(w.pass(&k, &why) == false);
        CHECK(why.find("did not give back") != std::string::npos);
        CHECK(why.find("old key file is kept") != std::string::npos);
        CHECK(w.file.bytes == "key-1" && w.file.removes == 0);
        w.store.lossy = false;
        CHECK(w.pass(&k, &why) == true);
        CHECK(k.privatePem == "key-1" && w.store.item == "key-1" && !w.file.bytes);
    }
    {
        World w;   // the store holds another key than the file: the two do not match, and neither is removed
        w.file.bytes = "key-1";
        w.store.item = "key-9";
        KeptKey k;
        std::string why;
        CHECK(w.pass(&k, &why) == false);
        CHECK(why.find("is not the one in its old key file") != std::string::npos);
        CHECK(w.file.bytes == "key-1" && w.store.item == "key-9" && w.crypto.made == 0 && w.store.adds == 0);
    }
    {
        World w;
        w.file.bytes = "key-1";
        KeptKey k;
        std::string why;
        // The add keeps key-1, but the read back gives key-3 (a fake store that answers wrongly after the add).
        class Swapping : public SecretStore {
        public:
            int reads = 0;
            std::optional<std::string> item;
            Stored read(std::string* value, std::string*) override {
                if (++reads == 1 || !item) return Stored::Missing;
                *value = "key-3";
                return Stored::Found;
            }
            bool add(const std::string& value, std::string*) override {
                item = value;
                return true;
            }
        } swapping;
        CHECK(!keepDeviceKey(swapping, w.file, w.c, &k, &why));
        CHECK(why.find("gave back another key") != std::string::npos);
        CHECK(w.file.bytes == "key-1");
    }
}

void a_file_that_cannot_be_read_or_parsed_fails_loud() {
    {
        World w;
        w.file.bytes = "key-1";
        w.file.unreadable = true;
        KeptKey k;
        std::string why;
        CHECK(w.pass(&k, &why) == false);
        CHECK(why.find("cannot read the device's old ssh key file: denied") != std::string::npos);
        CHECK(w.crypto.made == 0 && w.store.adds == 0);
    }
    {
        World w;
        w.file.bytes = "not a key\n";
        KeptKey k;
        std::string why;
        CHECK(w.pass(&k, &why) == false);
        CHECK(why.find("does not read as a key") != std::string::npos);
        CHECK(w.crypto.made == 0 && w.store.adds == 0 && w.file.bytes == "not a key\n");
    }
    {
        World w;   // the store's item does not read as a key: loud, never replaced
        w.store.item = "garbage";
        KeptKey k;
        std::string why;
        CHECK(w.pass(&k, &why) == false);
        CHECK(why.find("in the Keychain does not read as a key") != std::string::npos);
        CHECK(w.crypto.made == 0 && w.store.item == "garbage");
    }
}

// The key is in the store and good, but the file will not go: the key is used, with a warning, and the next pass
// tries again.
void a_file_that_will_not_go_is_tried_again() {
    World w;
    w.file.bytes = "key-1";
    w.file.stuck = true;
    KeptKey k;
    std::string why;
    CHECK(w.pass(&k, &why) == true);
    CHECK(k.privatePem == "key-1" && !k.warning.empty() && k.warning.find("busy") != std::string::npos);
    CHECK(w.file.bytes == "key-1" && w.store.item == "key-1");
    w.file.stuck = false;
    CHECK(w.pass(&k, &why) == true);
    CHECK(k.warning.empty() && !w.file.bytes && w.store.adds == 1);
}

bool writeText(const std::string& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
    return bool(out);
}

bool exists(const std::string& path) {
    struct stat s{};
    return lstat(path.c_str(), &s) == 0;
}

void posix_key_file(const std::string& dir) {
    const std::string path = dir + "/ssh-key";
    unlink(path.c_str());
    unlink((path + ".new").c_str());
    PosixKeyFile file(path);
    std::string value;
    std::string why;

    // No file, and a stale .new beside it (a key the old writer never put in place): Missing, and the .new goes.
    CHECK(writeText(path + ".new", "half a key"));
    CHECK(file.read(&value, &why) == Stored::Missing);
    CHECK(!exists(path + ".new"));

    CHECK(writeText(path, "key-1"));
    CHECK(file.read(&value, &why) == Stored::Found && value == "key-1");
    CHECK(writeText(path + ".new", "half a key"));
    CHECK(file.remove(&why));
    CHECK(!exists(path) && !exists(path + ".new"));
    CHECK(file.remove(&why));   // gone already: still true

    // A link in the file's place is not followed: a loud failure, not a missing file.
    CHECK(writeText(dir + "/elsewhere", "key-1"));
    CHECK(symlink((dir + "/elsewhere").c_str(), path.c_str()) == 0);
    CHECK(file.read(&value, &why) == Stored::Failed);
    CHECK(why.find(path) != std::string::npos);
    unlink(path.c_str());
    unlink((dir + "/elsewhere").c_str());
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: device_key_unit DIR\n");
        return 2;
    }
    const std::string dir = argv[1];
    mkdir(dir.c_str(), 0700);
    fresh_install_makes_its_key_into_the_store();
    a_key_file_is_moved_the_same_key();
    already_moved_is_kept();
    a_move_found_half_done_is_finished();
    a_move_cut_short_at_any_step_keeps_the_key();
    a_fresh_install_cut_short_makes_one_key_that_stays();
    a_store_that_cannot_be_read_fails_loud_and_never_makes_a_key();
    a_failed_add_leaves_the_file();
    the_file_stays_until_the_store_gives_its_key_back();
    a_file_that_cannot_be_read_or_parsed_fails_loud();
    a_file_that_will_not_go_is_tried_again();
    posix_key_file(dir);
    if (failures != 0) {
        std::fprintf(stderr, "device_key_unit: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("device_key_unit: all passed\n");
    return 0;
}
