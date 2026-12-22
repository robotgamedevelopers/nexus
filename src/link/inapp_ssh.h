// The link's ssh inside the app, for iOS and iPadOS, where an app cannot run /usr/bin/ssh (build_parts.h): a
// CommandRunner (command.h) that answers the two commands the link runs through ssh (link/bootstrap.h), over libssh2
// and OpenSSL's libcrypto (cmake/ios_link.cmake) in this process:
//
// - `ssh -G <host>` (resolveHost): ssh's own config is the Mac's, and the app has none, so it prints only
//   `hostname <host>`, the host as the client config names it, without its user.
// - `ssh -T -o ... <user@host> -- <line>` (bootstrapCommand, and the history pages): connects to port 22, checks the
//   server's host key, signs in with this device's key, runs <line>, and gives back what it printed and its exit status.
//
// The key exchange is post-quantum and nothing else (kInAppSshKex): a server that does not offer it is refused at the
// handshake, never met with a classical exchange (docs/ios.md, "Post-quantum key exchange").
//
// The device's key is an ECDSA P-256 key the app makes on first use. On iOS it is kept in the Keychain, this device only
// (src/link/keychain_store.h), and a key an older build kept in the client home's `ssh-key` file is moved there, the
// same key, then the file removed (src/link/device_key_store.h). On Android it stays in that file (mode 0600), in the
// app's no-backup directory. Its public line is `ssh-key.pub` in the client home, and a copy in the app's Documents,
// which the Files app and a Mac's Finder show, so that the person can add it to the server's ~/.ssh/authorized_keys. The server's host key
// is trusted on first use, as ssh asks a person to, and kept in `known_hosts` in the client home; a host key that
// differs from the one kept is refused, with what to do.
//
// A post-quantum key (ssh-mldsa44-ed25519) can be made beside that one. The app does not use it: postQuantum stays
// false until the path is proven on a device. Its files are ssh-mldsa44.pem, ssh-ed25519.pem and
// ssh-mldsa44-ed25519.pub, never ssh-key or ssh-key.pub, and it is not kept in the Keychain. The public blob is one
// ssh string of the method name and one ssh string of the raw ML-DSA-44 public key followed by the raw Ed25519 public
// key (1371 bytes). libssh2 reads the method name from that blob and wraps the signature; the sign callback returns
// only the raw ML-DSA-44 signature, over an empty context, followed by the raw Ed25519 signature (2484 bytes).
//
// The parsing, the key's public line and the known-hosts decision are pure, for the unit tests (tests/ios/ssh_unit.cpp);
// the runner itself dials, and is exercised against a real sshd by the functional test.

#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "command.h"
#include "link/device_key_store.h"

namespace nexus::link {

// One command of the link's, read from the arguments bootstrap.h writes.
struct SshCall {
    enum class Kind { Resolve, Run };
    Kind kind = Kind::Run;
    std::string user;   // with Run: before the @; empty if the host names none
    std::string host;   // the host as given, without its user
    std::string line;   // with Run: the remote line
};

// True with the call `c` makes: `-G <host>`, or a host followed by `--` and one remote line (the options before the
// host are the link's own, BatchMode and ConnectTimeout, which the runner keeps anyway). False, with why, for anything
// else, which the runner refuses rather than guesses at.
bool parseSshCall(const Command& c, SshCall* out, std::string* why);

// The authorized_keys line of an ECDSA P-256 public key, given as its 65-byte uncompressed point:
// `ecdsa-sha2-nistp256 <base64 of the ssh wire blob> <comment>`. Empty if the point is not 65 bytes starting 0x04.
std::string ecdsaPublicLine(const std::vector<std::uint8_t>& point, const std::string& comment);

// What the kept known hosts (`text`, one `<host> <type> <base64>` line each, as OpenSSH's known_hosts writes an
// unhashed one) say of the key `type` `base64` that `host` showed. Only an unseen host is New.
// Once named, the host must match both the type and key on one of its lines.
enum class HostKeyCheck { Known, New, Changed };
HostKeyCheck checkHostKey(const std::string& text, const std::string& host, const std::string& type,
                          const std::string& base64);
std::string knownHostLine(const std::string& host, const std::string& type, const std::string& base64);

// The device's key, made on first use. `privatePem` is SEC1 PEM; `publicLine` its authorized_keys line. False, with
// why, if it can neither be read nor made. With `store` (iOS: the Keychain), the key is kept there and the file
// `ssh-key` in `dir` (the client home) only read, to move its key into the store (keepDeviceKey); without one, the key
// is that file, made there on first use. Either way `ssh-key.pub` in `dir` is its public line.
struct DeviceKey {
    std::string privatePem;
    std::string publicLine;
};
bool deviceKey(const std::string& dir, const std::string& comment, DeviceKey* out, std::string* why);
bool deviceKey(const std::string& dir, const std::string& comment, SecretStore* store, DeviceKey* out,
               std::string* why);

// The device key's crypto for keepDeviceKey: a new P-256 key as SEC1 PEM, and a PEM key's public line with `comment`.
KeyCrypto deviceKeyCrypto(const std::string& comment);

// Files of the post-quantum device key. Distinct from ssh-key and ssh-key.pub, which stay the ECDSA key.
inline constexpr char kPqMldsaFile[] = "ssh-mldsa44.pem";
inline constexpr char kPqEd25519File[] = "ssh-ed25519.pem";
inline constexpr char kPqPublicFile[] = "ssh-mldsa44-ed25519.pub";

// The ssh wire blob of an ssh-mldsa44-ed25519 public key: string("ssh-mldsa44-ed25519") then one string of the
// 1312-byte ML-DSA-44 public key followed by the 32-byte Ed25519 public key. Empty if either key is the wrong size.
// 1371 bytes when both are right.
std::vector<std::uint8_t> mldsaEd25519PublicBlob(const std::uint8_t* mldsa, std::size_t mldsaLen,
                                                 const std::uint8_t* ed25519, std::size_t ed25519Len);

// `ssh-mldsa44-ed25519 <base64 of blob> <comment>`. Empty if `blob` is not that wire blob.
std::string mldsaEd25519PublicLine(const std::vector<std::uint8_t>& blob, const std::string& comment);

// The post-quantum device key, made on first use and kept. `publicBlob` is the 1371-byte wire blob and `publicLine`
// its authorized_keys line. The two private keys are PKCS#8 PEM. False, with why, if they can neither be read nor
// made; a key that does not read is left in place. Never writes ssh-key or ssh-key.pub.
struct PqDeviceKey {
    std::string mldsaPem;
    std::string ed25519Pem;
    std::vector<std::uint8_t> publicBlob;
    std::string publicLine;
};
bool pqDeviceKey(const std::string& dir, const std::string& comment, PqDeviceKey* out, std::string* why);

// The raw signature the libssh2 sign callback returns for `data`: 2420 ML-DSA-44 bytes (empty context) then 64
// Ed25519 bytes, both over that same data. Empty on failure. ML-DSA-44 is not deterministic, so two calls need not
// match; the Ed25519 half does.
std::vector<std::uint8_t> pqSign(const PqDeviceKey& key, const std::uint8_t* data, std::size_t len, std::string* why);

// That signature in one malloc(2484), which the caller frees. libssh2 frees the callback's buffer the same way
// (libssh2_session_init's allocator is malloc). False leaves `*out` unset.
bool pqSignAlloc(const PqDeviceKey& key, const std::uint8_t* data, std::size_t len, unsigned char** out,
                 std::size_t* outLen, std::string* why);

// True when `sig` is a 2484-byte pqSign result for `data`. `context` is the ML-DSA context string (empty when
// `contextLen` is 0), so a signature made for the empty context does not verify under another one. Ed25519 takes no
// context.
bool pqSignatureVerifies(const PqDeviceKey& key, const std::uint8_t* data, std::size_t dataLen, const std::uint8_t* sig,
                         std::size_t sigLen, const std::uint8_t* context, std::size_t contextLen);

// What the runner offers the server, as libssh2's comma-separated lists: the key exchange, ML-KEM-768 with X25519
// (the hybrid OpenSSH 10 prefers), alone; and the host keys, ECDSA first, as this device has always asked for them, so
// that a host key kept in known_hosts is the one the server shows again. sntrup761x25519-sha512@openssh.com, the other
// hybrid, is not in libssh2.
extern const char kInAppSshKex[];
extern const char kInAppSshHostKeys[];

// The mobile caption uses only the failure code, never a host name or library text.
const char* handshakeLine(int code);

// The detailed diagnostic from libssh2's error code and message: the key exchange is named
// only when that step failed (LIBSSH2_ERROR_KEX_FAILURE), so that a server that never answered (an sshd still starting,
// a port with no sshd) is not blamed on it.
std::string handshakeFailure(const std::string& where, int code, const std::string& message);

// True if this build's libssh2 takes both lists whole: a session made and freed, with no connection. False, with why
// (the library was built without the post-quantum exchange, or names a host key it lacks).
bool inAppSshOffers(std::string* why);

struct InAppSshOptions {
    std::string dir;            // the client home: the device's key and known_hosts
    std::string publicCopy;     // where a copy of the public line goes for the person (Documents); empty: none
    std::string comment = "nexus-ios";
    int port = 22;
    std::shared_ptr<SecretStore> keyStore;   // where the device's key is kept (iOS: the Keychain); none: the file
    // When true, sign in with the post-quantum key (pqDeviceKey) instead of the ECDSA device key. The app leaves this
    // false: the ECDSA key stays the one behind nexus-ios-gate until the post-quantum path is proven on a device.
    bool postQuantum = false;
};

// The runner. Each call is its own connection; calls may run on several threads at once.
CommandRunner inAppSsh(InAppSshOptions options);

} // namespace nexus::link
