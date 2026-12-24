// The engine's link key (app/engine/engine.h: load_or_create_link_key, read_connect_file, check_link_bind_address):
// a unit test, so no sockets, no network and no real time; it writes only under its own working directory.
//   - the install's key is random, made once, kept 0600, the same on every later start;
//   - a key file of another size, or one group or others may read, is refused, never replaced;
//   - a client's NEXUS CONNECT file must be 0600;
//   - a client records the key it adopted, so its epoch file removed under that key is refused, never reset;
//   - the link binds loopback or a specific address, never a wildcard.
#include "app/engine/engine.h"
#include "core/link/link.h"
#include "core/platform/platform.h"
#include "tests/check.h"

#include <string>
#include <vector>
#if !defined(_WIN32)
#include <sys/stat.h>
#endif

namespace engine = nexus::app::engine;
namespace link = nexus::core::link;
namespace platform = nexus::core::platform;

namespace {

void test_key_made_once_kept_0600() {
    const std::string dir = "link-key";
    (void)platform::remove_tree(dir);
    CHECK(platform::durable_make_directory(dir).ok());
    std::vector<std::uint8_t> k1, k2, other;
    bool made = false;
    CHECK(engine::load_or_create_link_key(dir + "/link.key", k1, &made).ok());
    CHECK(k1.size() == link::kAes256KeyBytes && made);
    CHECK(engine::load_or_create_link_key(dir + "/link.key", k2, &made).ok());
    CHECK(k1 == k2 && !made);  // the same key on every later start, not a new one (the epoch store relies on it)
    CHECK(engine::load_or_create_link_key(dir + "/other.key", other).ok());
    CHECK(other.size() == link::kAes256KeyBytes && other != k1);  // random, not derived
#if !defined(_WIN32)
    struct stat st {};
    CHECK(::stat((dir + "/link.key").c_str(), &st) == 0 && (st.st_mode & 0777) == 0600);
    CHECK(::chmod((dir + "/link.key").c_str(), 0644) == 0);
    std::vector<std::uint8_t> refused;
    CHECK(!engine::load_or_create_link_key(dir + "/link.key", refused).ok() && refused.empty());
    CHECK(::chmod((dir + "/link.key").c_str(), 0600) == 0);
#endif
    const std::string short_key(16, 'x');
    CHECK(platform::durable_replace(dir + "/short.key", short_key.data(), short_key.size()).ok());
    std::vector<std::uint8_t> bad;
    CHECK(!engine::load_or_create_link_key(dir + "/short.key", bad).ok());
    std::string still;
    CHECK(platform::read_file(dir + "/short.key", 64, still).ok() && still == short_key);  // refused, not replaced
    (void)platform::remove_tree(dir);
}

void test_connect_file() {
    const std::string dir = "connect-file";
    (void)platform::remove_tree(dir);
    CHECK(platform::durable_make_directory(dir).ok());
    const std::vector<std::uint8_t> key(32, 0x61);
    const std::string line = link::format_connect_line(60123, key);
    CHECK(platform::durable_replace(dir + "/ready", line.data(), line.size()).ok());
    link::ConnectInfo ci;
    CHECK(engine::read_connect_file(dir + "/ready", ci).ok());
    CHECK(ci.port == 60123 && ci.key == key);
#if !defined(_WIN32)
    CHECK(::chmod((dir + "/ready").c_str(), 0640) == 0);
    link::ConnectInfo refused;
    CHECK(!engine::read_connect_file(dir + "/ready", refused).ok() && refused.key.empty());
#endif
    CHECK(!engine::read_connect_file(dir + "/missing", ci).ok());
    (void)platform::remove_tree(dir);
}

void test_client_epoch_store() {
    const std::string dir = "client-epochs";
    (void)platform::remove_tree(dir);
    CHECK(platform::durable_make_directory(dir).ok());
    const std::vector<std::uint8_t> key(32, 0x62), other(32, 0x63);
    const std::string epochs = dir + "/link-client.epochs", adopted = dir + "/link-client.adopted";
    std::uint64_t e = 0;
    {
        link::FileEpochStore st;  // first adoption: the record and the epoch file are made together
        CHECK(engine::open_client_epoch_store(dir, key, st).ok());
        CHECK(st.next_epoch(e).ok() && e == 1);
    }
    std::string record, text;
    CHECK(platform::read_file(adopted, 4096, record).ok() && !record.empty());
    CHECK(record.find(std::string(key.begin(), key.end())) == std::string::npos);  // a fingerprint, never the key
#if !defined(_WIN32)
    struct stat sb {};
    CHECK(::stat(adopted.c_str(), &sb) == 0 && (sb.st_mode & 0777) == 0600);
#endif
    {
        link::FileEpochStore st;  // a later start goes on from the store
        CHECK(engine::open_client_epoch_store(dir, key, st).ok());
        CHECK(st.next_epoch(e).ok() && e == 2);
    }
    CHECK(platform::remove_file(epochs).ok());
    {
        link::FileEpochStore st;  // the epoch file deleted, the record kept: refused, not restarted at 1
        const auto s = engine::open_client_epoch_store(dir, key, st);
        CHECK(!s.ok() && s.what.find("never reset") != std::string::npos);
    }
    CHECK(!platform::read_file(epochs, 4096, text).ok());  // and nothing was made in its place
    {
        link::FileEpochStore st;  // a record of another key: refused, like a key change on the server
        CHECK(!engine::open_client_epoch_store(dir, other, st).ok());
    }
    CHECK(platform::read_file(adopted, 4096, text).ok() && text == record);
    (void)platform::remove_tree(dir);
}

void test_bind_address() {
    for (const char* wild : {"0.0.0.0", "::", "[::]", "", "*", "0"}) CHECK(!engine::check_link_bind_address(wild).ok());
    for (const char* ok : {"127.0.0.1", "::1", "100.101.102.103", "fd7a:115c:a1e0::1"}) CHECK(engine::check_link_bind_address(ok).ok());
    CHECK(!engine::check_link_bind_address("example.com").ok());
    // Every spelling of the unspecified address is a wildcard too, not just the literal strings.
    for (const char* wild : {"::0", "0::0", "0:0:0:0:0:0:0:0", "0000::", "::0.0.0.0", "::ffff:0.0.0.0",
                             "::FFFF:0.0.0.0", "0:0:0:0:0:ffff:0.0.0.0", "0000:0000:0000:0000:0000:0000:0000:0000"}) {
        const auto st = engine::check_link_bind_address(wild);
        CHECK(!st.ok() && st.what.find("never a wildcard") != std::string::npos);
    }
    // Loopback and the tailnet's ranges, at their edges and in other spellings.
    for (const char* ok : {"127.255.255.254", "0:0:0:0:0:0:0:1", "::ffff:127.0.0.1", "100.64.0.0", "100.127.255.255",
                           "::ffff:100.100.1.2", "FD7A:115C:A1E0:ab12::1", "fd7a:115c:a1e0:ffff:ffff:ffff:ffff:ffff"}) {
        CHECK(engine::check_link_bind_address(ok).ok());
    }
    // A public or other network's address is refused: just outside each range, LAN, link-local and public ones.
    for (const char* other : {"100.63.255.255", "100.128.0.0", "128.0.0.1", "10.0.0.5", "192.168.1.20", "172.16.0.1",
                              "169.254.1.1", "8.8.8.8", "0.0.0.1", "::2", "fd7a:115c:a1e1::1", "fd7a:115c:a0e0::1",
                              "fe80::1", "2606:4700::1111", "::ffff:8.8.8.8", "::ffff:100.128.0.1"}) {
        const auto st = engine::check_link_bind_address(other);
        CHECK(!st.ok() && st.what.find("never another network") != std::string::npos);
    }
    // A scoped address or a name is not an address literal the link binds, loopback's included.
    for (const char* unparsed : {"fe80::1%eth0", "::1%lo0", "localhost"}) {
        const auto st = engine::check_link_bind_address(unparsed);
        CHECK(!st.ok() && st.what.find("not an IPv4 or IPv6 address") != std::string::npos);
    }
}

}  // namespace

int main() {
    test_key_made_once_kept_0600();
    test_connect_file();
    test_client_epoch_store();
    test_bind_address();
    return check::finish("engine_link_key");
}
