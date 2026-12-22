// Unit tests of the in-app ssh (src/link/inapp_ssh.h): reading the link's ssh commands, the device key's public line
// (against one OpenSSH's ssh-keygen wrote), the known-hosts decision, the device key kept in a directory, the device
// key moved from that file into a store (a fake Keychain) the same key, with real throwaway keys, the post-quantum
// device key's wire blob and signature (also throwaway keys, no connection), the key exchange offered (post-quantum
// alone, and in this build's libssh2), the handshake's failure line, and the runner's answers that need no connection.
// No sockets and no network: the one address resolved is numeric, which getaddrinfo answers without asking anyone. Run
// on a simulator device; its one argument is a directory of its own, under the build tree, that the test empties and uses.
//
// Usage: ios_ssh_unit DIR

#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include <libssh2.h>

#include "link/bootstrap.h"
#include "link/inapp_ssh.h"

namespace {

using namespace nexus;
using namespace nexus::link;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

std::vector<std::uint8_t> fromHex(const std::string& hex) {
    std::vector<std::uint8_t> out;
    for (std::size_t i = 0; i + 1 < hex.size(); i += 2)
        out.push_back(std::uint8_t(std::stoul(hex.substr(i, 2), nullptr, 16)));
    return out;
}

void reads_the_links_commands() {
    Bootstrap b;
    b.host = "me@mac";
    b.client = "window-0123456789abcdef";
    const Command run = bootstrapCommand(b);
    SshCall call;
    std::string why;
    CHECK(parseSshCall(run, &call, &why));
    CHECK(call.kind == SshCall::Kind::Run);
    CHECK(call.user == "me" && call.host == "mac");
    CHECK(call.line == run.arguments.back());
    CHECK(call.line.find("nexus-server") != std::string::npos);

    CHECK(parseSshCall(Command{"/usr/bin/ssh", {"-G", "--", "me@mac"}, "ssh -G -- me@mac"}, &call, &why));
    CHECK(call.kind == SshCall::Kind::Resolve && call.user == "me" && call.host == "mac");
    CHECK(parseSshCall(Command{"/usr/bin/ssh", {"-G", "--", "mac"}, "ssh -G -- mac"}, &call, &why));
    CHECK(call.user.empty() && call.host == "mac");

    // Anything else is refused, not guessed at.
    CHECK(!parseSshCall(Command{"/usr/bin/ssh", {"-L", "1:2:3", "mac"}, "ssh -L"}, &call, &why));
    CHECK(why.find("only the link's own commands") != std::string::npos);
    CHECK(!parseSshCall(Command{"/usr/bin/ssh", {"--", "ls"}, "ssh -- ls"}, &call, &why));
    CHECK(!parseSshCall(Command{"/usr/bin/ssh", {"-T", "--", "mac", "a", "b"}, "ssh -T -- mac a b"}, &call, &why));
    CHECK(!parseSshCall(Command{"/usr/bin/ssh", {"-T", "--", "-oX", "a"}, "ssh -T -- -oX a"}, &call, &why));
    CHECK(!parseSshCall(Command{"/usr/bin/ssh", {"-G", "mac"}, "ssh -G mac"}, &call, &why));
    CHECK(!parseSshCall(Command{"/usr/bin/ssh", {"-G", "--", "me@"}, "ssh -G -- me@"}, &call, &why));
}

void public_line_matches_openssh() {
    // The public half of a P-256 key ssh-keygen made (its private half was not kept), and the line it wrote.
    const auto point = fromHex("044cba1bdca843c885cfbce76895c6dc44b0658632763370f4a143f6249c703339dcb0d8eff342453adcbb"
                               "0d286778126a657c0257e89451b5e186ee7e3ea2d71a");
    CHECK(ecdsaPublicLine(point, "vector") ==
          "ecdsa-sha2-nistp256 AAAAE2VjZHNhLXNoYTItbmlzdHAyNTYAAAAIbmlzdHAyNTYAAABBBEy6G9yoQ8iFz7znaJXG3ESwZYYydjNw9KFD"
          "9iSccDM53LDY7/NCRTrcuw0oZ3gSamV8AlfolFG14Ybufj6i1xo= vector");
    auto compressed = point;
    compressed[0] = 0x02;
    CHECK(ecdsaPublicLine(compressed, "vector").empty());
    CHECK(ecdsaPublicLine(std::vector<std::uint8_t>(point.begin(), point.end() - 1), "vector").empty());
}

void known_hosts_trust_on_first_use() {
    const std::string line = knownHostLine("mac", "ecdsa-sha2-nistp256", "AAAAkey");
    CHECK(line == "mac ecdsa-sha2-nistp256 AAAAkey");
    CHECK(checkHostKey("", "mac", "ecdsa-sha2-nistp256", "AAAAkey") == HostKeyCheck::New);
    CHECK(checkHostKey(line + "\n", "mac", "ecdsa-sha2-nistp256", "AAAAkey") == HostKeyCheck::Known);
    CHECK(checkHostKey(line + "\n", "mac", "ecdsa-sha2-nistp256", "AAAAother") == HostKeyCheck::Changed);
    // Only a new host (or a different port) gets first use. A new algorithm still has to match a saved pin.
    CHECK(checkHostKey(line + "\n", "space", "ecdsa-sha2-nistp256", "AAAAother") == HostKeyCheck::New);
    CHECK(checkHostKey(line, "[mac]:2222", "ssh-rsa", "AAAAother") == HostKeyCheck::New);
    CHECK(checkHostKey(line, "mac", "ssh-rsa", "AAAAother") == HostKeyCheck::Changed);
    CHECK(checkHostKey(line, "mac", "ssh-rsa", "AAAAkey") == HostKeyCheck::Changed);
    // Hosts named together, comments and blank lines.
    const std::string text = "# kept\n\nspace,mac ecdsa-sha2-nistp256 AAAAkey\n";
    CHECK(checkHostKey(text, "mac", "ecdsa-sha2-nistp256", "AAAAkey") == HostKeyCheck::Known);
    CHECK(checkHostKey(text, "mac", "ecdsa-sha2-nistp256", "AAAAnew") == HostKeyCheck::Changed);
    CHECK(checkHostKey(text, "stud", "ecdsa-sha2-nistp256", "AAAAnew") == HostKeyCheck::New);
    CHECK(checkHostKey(text, "mac", "ssh-rsa", "AAAAother") == HostKeyCheck::Changed);
    // Existing files may already list multiple pins. An exact match anywhere still counts.
    const std::string both = text + "mac ssh-rsa AAAAother\n";
    CHECK(checkHostKey(both, "mac", "ssh-rsa", "AAAAother") == HostKeyCheck::Known);
    CHECK(checkHostKey(both, "mac", "ssh-rsa", "AAAAkey") == HostKeyCheck::Changed);
}

void device_key_is_made_once_and_kept(const std::string& dir) {
    unlink((dir + "/ssh-key").c_str());
    unlink((dir + "/ssh-key.pub").c_str());
    DeviceKey first;
    DeviceKey again;
    std::string why;
    CHECK(deviceKey(dir, "nexus-ios", &first, &why));
    CHECK(first.privatePem.find("BEGIN EC PRIVATE KEY") != std::string::npos);
    CHECK(first.publicLine.rfind("ecdsa-sha2-nistp256 AAAAE2VjZHNhLXNoYTItbmlzdHAyNTYAAAAIbmlzdHAyNTYAAABB", 0) == 0);
    CHECK(first.publicLine.size() > 20 && first.publicLine.substr(first.publicLine.size() - 10) == " nexus-ios");
    struct stat s{};
    CHECK(stat((dir + "/ssh-key").c_str(), &s) == 0 && (s.st_mode & 0777) == 0600);
    CHECK(deviceKey(dir, "nexus-ios", &again, &why));
    CHECK(again.privatePem == first.privatePem && again.publicLine == first.publicLine);

    // A key that does not read is said so, never replaced: the server may hold its public half.
    FILE* f = std::fopen((dir + "/ssh-key").c_str(), "w");
    if (f != nullptr) {
        std::fputs("not a key\n", f);
        std::fclose(f);
    }
    CHECK(!deviceKey(dir, "nexus-ios", &again, &why));
    CHECK(why.find("ssh-key") != std::string::npos);
    unlink((dir + "/ssh-key").c_str());
}

// A fake Keychain: one item, and a lock.
class FakeKeychain : public SecretStore {
public:
    std::optional<std::string> item;
    bool locked = false;
    Stored read(std::string* value, std::string* why) override {
        if (locked) {
            *why = "locked";
            return Stored::Failed;
        }
        if (!item) return Stored::Missing;
        *value = *item;
        return Stored::Found;
    }
    bool add(const std::string& value, std::string* why) override {
        if (locked || item) {
            *why = "refused";
            return false;
        }
        item = value;
        return true;
    }
};

bool exists(const std::string& path) {
    struct stat s{};
    return stat(path.c_str(), &s) == 0;
}

// With a store, the device's key is kept there: a key file an older build made is moved, the same key, so no server
// pins another; a fresh device makes its key straight into the store; a store that cannot be read makes no key. Real
// P-256 keys, made for the test and thrown away; none is printed.
void device_key_moves_into_the_store(const std::string& dir) {
    const std::string path = dir + "/ssh-key";
    unlink(path.c_str());
    unlink((path + ".pub").c_str());
    DeviceKey old;
    std::string why;
    CHECK(deviceKey(dir, "nexus-ios", &old, &why));   // the older build's file
    CHECK(exists(path));

    FakeKeychain keychain;
    keychain.locked = true;
    DeviceKey moved;
    CHECK(!deviceKey(dir, "nexus-ios", &keychain, &moved, &why));   // locked: loud, the file kept, nothing made
    CHECK(why.find("A new key is not made") != std::string::npos);
    CHECK(exists(path) && !keychain.item);

    keychain.locked = false;
    CHECK(deviceKey(dir, "nexus-ios", &keychain, &moved, &why));
    CHECK(moved.publicLine == old.publicLine && moved.privatePem == old.privatePem);
    CHECK(keychain.item == old.privatePem);
    CHECK(!exists(path) && !exists(path + ".new"));
    CHECK(exists(path + ".pub"));   // the public line stays where the person reads it

    DeviceKey again;
    CHECK(deviceKey(dir, "nexus-ios", &keychain, &again, &why));
    CHECK(again.publicLine == old.publicLine);
    CHECK(!exists(path));

    // A fresh device: the key is made in the store, never as a file.
    FakeKeychain fresh;
    DeviceKey made;
    CHECK(deviceKey(dir, "nexus-ios", &fresh, &made, &why));
    CHECK(fresh.item == made.privatePem && made.publicLine != old.publicLine);
    CHECK(made.publicLine.rfind("ecdsa-sha2-nistp256 ", 0) == 0);
    CHECK(!exists(path));
    unlink((path + ".pub").c_str());
}

// The runner offers the post-quantum hybrid alone, and this build's libssh2 has it (a session made, no connection).
void offers_post_quantum_key_exchange_only() {
    CHECK(std::string(kInAppSshKex) == "mlkem768x25519-sha256");
    for (const char* classical : {"curve25519", "ecdh-sha2", "diffie-hellman"})
        CHECK(std::string(kInAppSshKex).find(classical) == std::string::npos);
    CHECK(std::string(kInAppSshHostKeys).rfind("ecdsa-sha2-nistp256,", 0) == 0);
    std::string why;
    const bool offered = inAppSshOffers(&why);
    if (!offered) std::fprintf(stderr, "ios_ssh_unit: %s\n", why.c_str());
    CHECK(offered);
}

// A generic key exchange error does not prove the server rejected the offered algorithm.
void handshake_failure_names_the_step_that_failed() {
    CHECK(std::string(handshakeLine(LIBSSH2_ERROR_KEX_FAILURE)) == "The key exchange failed.");
    for (int code : {LIBSSH2_ERROR_BANNER_RECV, LIBSSH2_ERROR_SOCKET_DISCONNECT, LIBSSH2_ERROR_TIMEOUT, 0}) {
        const std::string caption = handshakeLine(code);
        CHECK(!caption.empty() && caption.size() <= 48 && caption.find_first_of("\t\r\n") == std::string::npos);
        CHECK(caption.find("quantum") == std::string::npos && caption.find("mlkem") == std::string::npos);
    }
    const std::string kex =
        handshakeFailure("me@host", LIBSSH2_ERROR_KEX_FAILURE, "Unable to exchange encryption keys");
    CHECK(kex == "ssh to me@host: the handshake failed: key exchange failed (offered mlkem768x25519-sha256)");
    for (const int code : {LIBSSH2_ERROR_BANNER_RECV, LIBSSH2_ERROR_SOCKET_DISCONNECT, LIBSSH2_ERROR_TIMEOUT}) {
        const std::string line = handshakeFailure("me@host", code, "Failed getting banner");
        CHECK(line == "ssh to me@host: the handshake failed: Failed getting banner");
        CHECK(line.find("mlkem") == std::string::npos);
        CHECK(line.find("post-quantum") == std::string::npos);
    }
    const std::string banner = handshakeFailure("me@host", LIBSSH2_ERROR_BANNER_RECV, "Failed getting banner");
    for (const std::string& line : {kex, banner})
        CHECK(line.size() <= 120 && line.find('\n') == std::string::npos);
}

std::string slurp(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}

// ssh-mldsa44-ed25519 is one combined key string, not two. The sizes are the wire format's, not a named constant's.
void mldsa_ed25519_blob_is_one_combined_key() {
    std::vector<std::uint8_t> mldsa(1312), ed(32);
    for (std::size_t i = 0; i < mldsa.size(); ++i) mldsa[i] = std::uint8_t(i);
    for (std::size_t i = 0; i < ed.size(); ++i) ed[i] = std::uint8_t(0xA0 + i);
    const auto blob = mldsaEd25519PublicBlob(mldsa.data(), mldsa.size(), ed.data(), ed.size());
    CHECK(blob.size() == 1371);
    if (blob.size() != 1371) return;
    CHECK(blob[0] == 0 && blob[1] == 0 && blob[2] == 0 && blob[3] == 19);
    CHECK(std::string(reinterpret_cast<const char*>(blob.data() + 4), 19) == "ssh-mldsa44-ed25519");
    CHECK(blob[23] == 0 && blob[24] == 0 && blob[25] == 0x05 && blob[26] == 0x40);   // 1344
    CHECK(std::equal(mldsa.begin(), mldsa.end(), blob.begin() + 27));
    CHECK(std::equal(ed.begin(), ed.end(), blob.begin() + 27 + 1312));
    CHECK(mldsaEd25519PublicBlob(mldsa.data(), 1311, ed.data(), 32).empty());
    CHECK(mldsaEd25519PublicBlob(mldsa.data(), 1312, ed.data(), 31).empty());
    CHECK(mldsaEd25519PublicBlob(nullptr, 1312, ed.data(), 32).empty());
    CHECK(mldsaEd25519PublicBlob(mldsa.data(), 1312, nullptr, 32).empty());
    const std::string line = mldsaEd25519PublicLine(blob, "vector");
    CHECK(line.rfind("ssh-mldsa44-ed25519 ", 0) == 0);
    CHECK(line.size() > 10 && line.substr(line.size() - 7) == " vector");
    CHECK(mldsaEd25519PublicLine(std::vector<std::uint8_t>(blob.begin(), blob.end() - 1), "vector").empty());
}

// The post-quantum key is made once, in its own files, and signs the libssh2 callback's raw 2484 bytes. The ECDSA
// device key is a different pair of files in the same directory. No connection.
void post_quantum_key_signs_beside_the_ecdsa_key(const std::string& dir) {
    const std::string pq = dir + "/pq";
    const std::string half = dir + "/pq-half";
    // The build directory outlives a run, and this case ends with a broken ML-DSA file and a half key: each run
    // starts from no key, as the device's first launch does (the Android runners failed every run after the first).
    for (const std::string& d : {pq, half})
        for (const char* name : {kPqMldsaFile, kPqEd25519File, kPqPublicFile, "ssh-key", "ssh-key.pub"})
            unlink((d + "/" + name).c_str());
    mkdir(pq.c_str(), 0700);
    PqDeviceKey first;
    std::string why;
    CHECK(pqDeviceKey(pq, "nexus-ios", &first, &why));
    if (first.publicBlob.size() != 1371) std::fprintf(stderr, "pq: %s\n", why.c_str());
    CHECK(first.publicBlob.size() == 1371);
    if (first.publicBlob.size() != 1371) return;
    CHECK(first.publicLine == mldsaEd25519PublicLine(first.publicBlob, "nexus-ios"));
    CHECK(first.publicLine.rfind("ssh-mldsa44-ed25519 ", 0) == 0);
    CHECK(first.publicLine.size() > 10 && first.publicLine.substr(first.publicLine.size() - 10) == " nexus-ios");
    CHECK(mldsaEd25519PublicBlob(first.publicBlob.data() + 27, 1312, first.publicBlob.data() + 27 + 1312, 32) ==
          first.publicBlob);
    struct stat s{};
    CHECK(stat((pq + "/" + kPqMldsaFile).c_str(), &s) == 0 && (s.st_mode & 0777) == 0600);
    CHECK(stat((pq + "/" + kPqEd25519File).c_str(), &s) == 0 && (s.st_mode & 0777) == 0600);
    CHECK(stat((pq + "/" + kPqPublicFile).c_str(), &s) == 0 && (s.st_mode & 0777) == 0644);
    CHECK(slurp(pq + "/" + kPqPublicFile) == first.publicLine + "\n");
    CHECK(!exists(pq + "/ssh-key") && !exists(pq + "/ssh-key.pub"));

    PqDeviceKey again;
    CHECK(pqDeviceKey(pq, "nexus-ios", &again, &why));
    CHECK(again.mldsaPem == first.mldsaPem && again.ed25519Pem == first.ed25519Pem);
    CHECK(again.publicBlob == first.publicBlob && again.publicLine == first.publicLine);

    const std::uint8_t msg[] = {'n', 'e', 'x', 'u', 's'};
    const auto a = pqSign(first, msg, sizeof msg, &why);
    const auto b = pqSign(first, msg, sizeof msg, &why);
    CHECK(a.size() == 2484 && b.size() == 2484);
    if (a.size() != 2484 || b.size() != 2484) return;
    CHECK(std::memcmp(a.data() + 2420, b.data() + 2420, 64) == 0);
    CHECK(pqSignatureVerifies(first, msg, sizeof msg, a.data(), a.size(), nullptr, 0));
    CHECK(pqSignatureVerifies(first, msg, sizeof msg, b.data(), b.size(), nullptr, 0));
    const char context[] = "nexus";
    CHECK(!pqSignatureVerifies(first, msg, sizeof msg, a.data(), a.size(),
                               reinterpret_cast<const std::uint8_t*>(context), sizeof context - 1));
    auto flipped = a;
    flipped[0] ^= 0x01;
    CHECK(!pqSignatureVerifies(first, msg, sizeof msg, flipped.data(), flipped.size(), nullptr, 0));
    flipped = a;
    flipped[2420] ^= 0x01;
    CHECK(!pqSignatureVerifies(first, msg, sizeof msg, flipped.data(), flipped.size(), nullptr, 0));
    const std::uint8_t other[] = {'n', 'e', 'x', 'u', 'S'};
    CHECK(!pqSignatureVerifies(first, other, sizeof other, a.data(), a.size(), nullptr, 0));

    unsigned char* mem = nullptr;
    std::size_t n = 0;
    CHECK(pqSignAlloc(first, msg, sizeof msg, &mem, &n, &why));
    CHECK(mem != nullptr && n == 2484);
    if (mem == nullptr || n != 2484) {
        std::free(mem);
        return;
    }
    CHECK(std::memcmp(mem + 2420, a.data() + 2420, 64) == 0);
    CHECK(pqSignatureVerifies(first, msg, sizeof msg, mem, n, nullptr, 0));
    std::free(mem);

    DeviceKey ec;
    CHECK(deviceKey(pq, "nexus-ios", &ec, &why));
    CHECK(ec.privatePem.find("BEGIN EC PRIVATE KEY") != std::string::npos);
    CHECK(ec.publicLine.rfind("ecdsa-sha2-nistp256 ", 0) == 0);
    CHECK(exists(pq + "/ssh-key"));
    PqDeviceKey still;
    CHECK(pqDeviceKey(pq, "nexus-ios", &still, &why));
    CHECK(still.mldsaPem == first.mldsaPem && still.publicBlob == first.publicBlob);

    InAppSshOptions off;
    CHECK(!off.postQuantum);

    mkdir(half.c_str(), 0700);
    PqDeviceKey made;
    CHECK(pqDeviceKey(half, "nexus-ios", &made, &why));
    unlink((half + "/" + kPqMldsaFile).c_str());
    CHECK(!pqDeviceKey(half, "nexus-ios", &made, &why));
    CHECK(why.find("incomplete") != std::string::npos);
    CHECK(exists(half + "/" + kPqEd25519File));
    CHECK(!exists(half + "/ssh-key"));

    FILE* broken = std::fopen((pq + "/" + kPqMldsaFile).c_str(), "w");
    if (broken != nullptr) {
        std::fputs("not a key\n", broken);
        std::fclose(broken);
    }
    CHECK(!pqDeviceKey(pq, "nexus-ios", &still, &why));
    CHECK(why.find("does not read") != std::string::npos);
    CHECK(slurp(pq + "/" + kPqEd25519File) == first.ed25519Pem);
}

void runner_answers_without_a_connection(const std::string& dir) {
    InAppSshOptions o;
    o.dir = dir;
    const CommandRunner run = inAppSsh(o);
    Bootstrap b;
    b.host = "me@127.0.0.1";
    std::string ip;
    std::string why;
    CHECK(resolveHost(b, run, &ip, &why));
    CHECK(ip == "127.0.0.1");

    // A host with no user: the device has no ssh config to take one from.
    b.host = "127.0.0.1";
    const CommandResult r = run(bootstrapCommand(b), 5);
    CHECK(r.end == CommandResult::End::Exited && r.code == 255);
    CHECK(r.err.find("no user in `127.0.0.1`") != std::string::npos);
    Connect connect;
    CHECK(!bootstrap(b, run, &connect, &why));
    CHECK(why.find("no user") != std::string::npos);
    CHECK(!bootstrap(b, run, &connect, &why, true));
    CHECK(why == "Enter the server as user@host.");

    const CommandResult refused = run(Command{"/usr/bin/ssh", {"-N", "-L", "1:2:3", "x"}, "ssh -N"}, 5);
    CHECK(refused.end == CommandResult::End::NotStarted);
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: ios_ssh_unit DIR\n");
        return 2;
    }
    const std::string dir = argv[1];
    mkdir(dir.c_str(), 0700);
    reads_the_links_commands();
    public_line_matches_openssh();
    known_hosts_trust_on_first_use();
    device_key_is_made_once_and_kept(dir);
    device_key_moves_into_the_store(dir);
    mldsa_ed25519_blob_is_one_combined_key();
    post_quantum_key_signs_beside_the_ecdsa_key(dir);
    offers_post_quantum_key_exchange_only();
    handshake_failure_names_the_step_that_failed();
    runner_answers_without_a_connection(dir);
    if (failures != 0) {
        std::fprintf(stderr, "ios_ssh_unit: %d check(s) failed\n", failures);
        return 1;
    }
    std::printf("ios_ssh_unit: all passed\n");
    return 0;
}
