// What a vendor's own login says in its terminal, and what login it leaves on the disk: v1.0.80's enrollment helper
// (drivers/rpc/nexus_rpc/enroll.py Login.drain, link_from, device_page, poll) and its account modules' grant checks
// (codex_account.py _grant, grok_account.py _device_grant, antigravity_account.py _grant, muse_account.py _grant).
//
// Pure: no process, no file, no clock. What the vendor prints is never trusted: only an https address on the vendor's
// one own host is taken from it, and a code of the shape its sign-in page asks for. Nothing else of it is kept, logged
// or shown. Everything read passes through one buffer, wiped.
#pragma once

#include "secrets.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app::signin {

// How a vendor's login ended, beside its own exit status (enroll.py's fixed statuses: only a number leaves a login,
// as what a vendor prints can hold a credential). In the words the desk knows: "it exited 24".
namespace login_status {
constexpr int kOk = 0;
constexpr int kFailed = 1;
constexpr int kOtherEmail = 11;         // the login is another identity's than the account's
constexpr int kNotPersonal = 12;        // Codex: not the paid Personal workspace; Claude: not confirmed
constexpr int kNoIdentity = 14;         // Codex: the login names no workspace identity
constexpr int kFreePlan = 15;           // Codex: the Personal workspace reports the Free plan
constexpr int kCodeRejected = 21;       // Antigravity: Google refused the pasted code
constexpr int kVendorFailed = 22;       // Antigravity: its login failed
constexpr int kNotKept = 23;            // the vendor finished, and left no login nexus could keep
constexpr int kAskedAgain = 24;         // Antigravity: it asked for a code again; Codex: its server has no device login
constexpr int kUnconfirmed = 25;        // Muse: the vendor could not be reached to confirm the login's subscription
}  // namespace login_status

// The vendor's address in `text`, whole runs of an address's bytes only: https, the vendor's own host, and for Codex the
// one path its login uses (`device`: its device flow's). Empty when there is none.
std::string vendor_link(std::string_view provider, bool device, std::string_view text);
// The vendor's page with `code` as its user_code, which a window anywhere opens (signin.h devicePage); empty without both.
std::string vendor_device_page(std::string_view link, std::string_view code);
// `bytes` as a terminal shows them for a reader: colour and cursor sequences and titles (CSI, OSC) taken out.
void strip_terminal(std::string_view bytes, std::string& out);

// One login's terminal, read as it comes.
class VendorTerminal {
public:
    VendorTerminal(std::string provider, bool device);
    ~VendorTerminal();
    VendorTerminal(const VendorTerminal&) = delete;
    VendorTerminal& operator=(const VendorTerminal&) = delete;

    void feed(std::string_view bytes);
    // Its address and its code, once a line or a blank after them proves them whole.
    const SecretValue& link() const { return link_; }
    const SecretValue& code() const { return code_; }
    // Antigravity: its login waits for the code its page shows.
    bool asks() const { return asks_; }
    // A code was written to it: what it printed before is forgotten, so that only a new question asks again.
    void answered();
    // The login ended with the vendor's `exit` (-1: a signal) and left a login nexus can keep, or not: the status to
    // report when nothing was kept.
    int failed_status(int exit) const;

    static constexpr std::size_t kKept = 32768;     // what of its output is held: the last bytes

private:
    void look();
    std::string provider_;
    bool device_;
    std::string tail_;
    std::string shown_;
    SecretValue link_;
    SecretValue code_;
    bool asks_ = false;
};

// Where a vendor's CLI keeps its login, under the HOME its login runs with.
struct LoginFile {
    std::vector<std::string> dirs;  // from HOME, each made private
    std::string name;
    unsigned forbidden_mode = 0;    // mode bits that make the file no private one
};
std::optional<LoginFile> vendor_login_file(std::string_view provider);

// The most a login's file may hold.
constexpr std::size_t kLoginFileBytes = 1024 * 1024;

// Whether `raw` is a whole login of `provider`'s own browser or device sign-in, as v1 took it: never an API key, never
// half a file. The time decides a Grok login with no refresh token alone.
bool vendor_login_whole(std::string_view provider, std::string_view raw, std::uint64_t now_ms);

// Whether a Codex login is the paid Personal workspace of `email` (codex_account.py _grant, expected_email): kOk, or
// kOtherEmail, kNotPersonal, kNoIdentity, kFreePlan. For the accounts the person listed as personal ones alone.
int codex_personal_login(std::string_view raw, std::string_view email);

// Claude's own login as `claude auth login` leaves it (nexus-claude-auth validate, verified_login).
struct ClaudeGrant {
    std::string_view grant;             // the claudeAiOauth object, a view into the file's bytes
    std::uint64_t expires_at_ms = 0;
};
std::optional<ClaudeGrant> claude_grant(std::string_view credentials_file, std::uint64_t now_ms);
// The email `claude auth status --json` names, for a claude.ai login of Claude's own service; empty for anything else.
std::string claude_status_email(std::string_view status_json);
// v1's verified-claude.json for the grant: {"version":1,"email":...,"credential":...,"obtainedAt":...}.
SecretValue claude_login_record(std::string_view email, std::string_view grant, std::uint64_t obtained_at_ms);
// Whether two addresses are one identity: ASCII case aside, every other byte as it is (nexus-claude-auth address).
bool same_address(std::string_view a, std::string_view b);

}  // namespace nexus::app::signin
