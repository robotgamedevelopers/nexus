#include "server/credentials.h"

#include <array>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <set>
#include <sys/stat.h>
#include <unistd.h>

#include "policy/host.h"
#include "pr/json.h"

namespace nexus::server {
namespace {

constexpr std::size_t kMaxBytes = 1024 * 1024;

PrStringView pr(std::string_view s) { return {s.data(), s.size()}; }

using Doc = std::unique_ptr<PrJson, decltype(&prJsonDestroy)>;
using Writer = std::unique_ptr<PrJsonWriter, decltype(&prJsonWriterDestroy)>;

std::string refused(std::string_view why) { return std::string(kCredentialsRefused) + ": " + std::string(why); }

// credentials.json as JSON: one object, and no object anywhere in it naming a key twice (a JSON reader keeps one of
// the two, so the person's file would say two things and the policy see one). Empty why when it is.
std::string strictJson(PrJson* doc, std::string_view text) {
    if (text.size() > kMaxBytes) return std::string(kCredentialsFile) + " exceeds 1 MiB";
    std::size_t at = 0;
    if (!prJsonParse(doc, pr(text), &at))
        return std::string(kCredentialsFile) + " is not JSON (reading stopped at byte " + std::to_string(at) + ")";
    if (prJsonKind(doc, 0) != PrJsonKind_Object) return std::string(kCredentialsFile) + " must hold one JSON object";
    const auto count = prJsonValueCount(doc);
    for (PrJsonValueIndex i = 0; i < count; ++i) {
        if (prJsonKind(doc, i) != PrJsonKind_Object) continue;
        std::set<std::string_view> keys;
        for (auto key = prJsonFirst(doc, i); key != kPrJsonMissing; key = prJsonAfter(doc, i, key)) {
            const auto name = prJsonString(doc, key);
            const std::string_view view(name.data ? name.data : "", name.size);
            if (!keys.insert(view).second)
                return std::string(kCredentialsFile) + " names the key \"" + std::string(view) + "\" twice in one object";
        }
    }
    return {};
}

// The context of decide("credentials"): op, file (null when there is none), and the call's or show's own fields.
// False and why when the file is not strict JSON.
bool context(const std::string& op, std::string_view text, bool present, PrJsonWriter* w, std::string& why) {
    Doc doc(prJsonCreate(), prJsonDestroy);
    if (!doc) { why = "out of memory"; return false; }
    if (present) {
        why = strictJson(doc.get(), text);
        if (!why.empty()) return false;
    }
    prJsonWriterBeginObject(w);
    prJsonWriterKey(w, pr("op"));
    prJsonWriterString(w, pr(op));
    prJsonWriterKey(w, pr("file"));
    if (present) prJsonWriterValue(w, doc.get(), 0);
    else prJsonWriterNull(w);
    return true;
}

std::string member(const PrJson* d, PrJsonValueIndex object, const char* key, bool& ok) {
    const auto at = prJsonMember(d, object, pr(key));
    if (at == kPrJsonMissing) return {};
    const auto s = prJsonString(d, at);
    if (prJsonKind(d, at) != PrJsonKind_String) { ok = false; return {}; }
    return std::string(s.data ? s.data : "", s.size);
}

bool oneLine(std::string_view s) {
    for (const unsigned char c : s)
        if (c < 0x20 || c == 0x7f) return false;
    return true;
}

bool isNamePart(std::string_view s) {
    if (s.empty() || s.size() > 64) return false;
    for (const char c : s)
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '.' && c != '_' && c != '-') return false;
    return true;
}

bool isDiscordApiUrl(std::string_view s) {
    return !s.empty() && s.size() <= 256 && oneLine(s) && !s.ends_with('/') &&
        s.find("..") == std::string_view::npos &&
        (s.starts_with("https://") || s.starts_with("http://127.0.0.1:"));
}

bool isMailHost(std::string_view s) {
    if (s.empty() || s.size() > 253) return false;
    if (!std::isalnum(static_cast<unsigned char>(s.front()))) return false;
    for (const char c : s)
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '.' && c != '-') return false;
    return true;
}

bool isEmailAddress(std::string_view s) {
    if (s.size() < 3 || s.size() > 254) return false;
    const auto at = s.find('@');
    if (at == std::string_view::npos || at == 0 || at + 1 >= s.size() || s.find('@', at + 1) != std::string_view::npos)
        return false;
    const std::string_view local = s.substr(0, at);
    const std::string_view dom = s.substr(at + 1);
    if (local.size() > 64) return false;
    for (const char c : local)
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '.' && c != '_' && c != '+' && c != '-') return false;
    return isMailHost(dom) && dom.find('.') != std::string_view::npos;
}

bool isPortStr(std::string_view s) {
    if (s.empty() || s.size() > 5) return false;
    int v = 0;
    for (const char c : s) {
        if (c < '0' || c > '9') return false;
        v = v * 10 + (c - '0');
    }
    return v >= 1 && v <= 65535;
}

bool isBskyAccount(std::string_view s) {
    if (s.size() < 3 || s.size() > 253) return false;
    if (s.starts_with("did:")) {
        for (const char c : s)
            if (!std::isalnum(static_cast<unsigned char>(c)) && c != ':' && c != '.' && c != '_' && c != '-' &&
                c != '%')
                return false;
        return true;
    }
    for (const char c : s)
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '.' && c != '-') return false;
    return s.find('.') != std::string_view::npos;
}

bool isBskyPds(std::string_view s) {
    if (s.empty() || s.size() > 256) return false;
    for (const unsigned char c : s)
        if (c <= 0x20 || c >= 0x7f || c == '?' || c == '#' || c == '@') return false;
    return s.starts_with("https://") || s.starts_with("http://127.0.0.1:");
}

CredentialAnswer policyRefusal(const CredentialAsk& ask, const std::string& why) {
    CredentialAnswer a;
    a.outcome = "refused-policy";
    a.why = refused("the server policy's credentials decision: " + why);
    a.line = "credentials " + ask.op + " " + a.outcome + ": " + a.why;
    for (auto& c : a.line)
        if (static_cast<unsigned char>(c) < 0x20) c = ' ';
    return a;
}

} // namespace

bool isSecretName(std::string_view name) {
    if (name.empty() || name.size() > 128) return false;
    const auto letter = [](char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_'; };
    if (!letter(name.front())) return false;
    for (const char c : name)
        if (!letter(c) && !(c >= '0' && c <= '9')) return false;
    return true;
}

bool readCredentialsFile(const std::string& path, std::string& text, bool& present, std::string& why) {
    text.clear();
    present = false;
    why.clear();
    const int fd = open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) {
        if (errno == ENOENT) return true;
        why = "cannot open " + path + ": " + std::strerror(errno);
        return false;
    }
    struct stat st{};
    if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & 0022)) {
        close(fd);
        why = path + " is not a file of this login's that only it can write";
        return false;
    }
    std::array<char, 8192> chunk{};
    while (text.size() <= kMaxBytes) {
        const ssize_t count = read(fd, chunk.data(), chunk.size());
        if (count < 0 && errno == EINTR) continue;
        if (count < 0) {
            why = "cannot read " + path + ": " + std::strerror(errno);
            close(fd);
            text.clear();
            return false;
        }
        if (count == 0) break;
        text.append(chunk.data(), static_cast<std::size_t>(count));
    }
    close(fd);
    if (text.size() > kMaxBytes) {
        text.clear();
        why = path + " is too large (more than 1 MiB)";
        return false;
    }
    present = true;
    return true;
}

CredentialAnswer decideCredential(policy::Host& host, const std::string& bundlePath, const CredentialAsk& ask,
    std::string_view text, bool present) {
    if (ask.op != "github" && ask.op != "ssh" && ask.op != "git" && ask.op != "bsky" && ask.op != "discord" &&
        ask.op != "mail")
        return policyRefusal(ask, "no operation named " + ask.op);
    Writer w(prJsonWriterCreate(), prJsonWriterDestroy);
    std::string why;
    if (!w) return policyRefusal(ask, "out of memory");
    if (!context(ask.op, text, present, w.get(), why)) {
        CredentialAnswer a;
        a.outcome = "refused-config";
        a.why = refused(why);
        a.line = "credentials " + ask.op + " " + a.outcome + ": " + a.why;
        return a;
    }
    prJsonWriterKey(w.get(), pr("ai"));
    prJsonWriterString(w.get(), pr(ask.ai));
    prJsonWriterKey(w.get(), pr("admin"));
    prJsonWriterBool(w.get(), ask.admin);
    prJsonWriterKey(w.get(), pr("target"));
    prJsonWriterString(w.get(), pr(ask.target));
    prJsonWriterKey(w.get(), pr("write"));
    prJsonWriterBool(w.get(), ask.write);
    if (ask.op == "git") {
        prJsonWriterKey(w.get(), pr("host"));
        prJsonWriterString(w.get(), pr(ask.host));
    }
    prJsonWriterEndObject(w.get());
    const auto ctx = prJsonWriterText(w.get());
    const auto answer = host.decide(bundlePath, "credentials", std::string(ctx.data, ctx.size), why);
    if (!why.empty()) return policyRefusal(ask, why);

    // What the policy answered, checked before anything acts on it: an outcome this server knows, and for a call that
    // runs, the kind asked for and names only, the key a nova-secrets name; one line to log.
    Doc doc(prJsonCreate(), prJsonDestroy);
    auto* d = doc.get();
    if (!d || !prJsonParse(d, pr(answer), nullptr) || prJsonKind(d, 0) != PrJsonKind_Object)
        return policyRefusal(ask, "it must answer an object");
    bool ok = true;
    CredentialAnswer a;
    a.outcome = member(d, 0, "outcome", ok);
    a.kind = member(d, 0, "kind", ok);
    a.name = member(d, 0, "name", ok);
    a.account = member(d, 0, "account", ok);
    a.secret = member(d, 0, "secret", ok);
    a.from = member(d, 0, "from", ok);
    a.pds = member(d, 0, "pds", ok);
    a.host = member(d, 0, "host", ok);
    a.imapPort = member(d, 0, "imap_port", ok);
    a.smtpPort = member(d, 0, "smtp_port", ok);
    a.tls = member(d, 0, "tls", ok);
    a.why = member(d, 0, "why", ok);
    a.line = member(d, 0, "line", ok);
    a.api = member(d, 0, "api", ok);
    if (!ok) return policyRefusal(ask, "its fields must be strings");
    if (a.line.empty() || a.line.size() > 4096 || !oneLine(a.line))
        return policyRefusal(ask, "its line must be one line of at most 4096 bytes");
    if (a.ran()) {
        if (ask.op == "mail") {
            const bool validTls = a.tls == "true" || (a.tls == "false" && a.host == "127.0.0.1");
            if (a.kind != "mail" || !isNamePart(a.name) || !isEmailAddress(a.account) || !isSecretName(a.secret) ||
                a.secret.rfind("MOX_", 0) != 0 || a.from != "ai" || !isMailHost(a.host) || !isPortStr(a.imapPort) ||
                !isPortStr(a.smtpPort) || !validTls || !a.why.empty())
                return policyRefusal(ask,
                    "a mail call that runs must name its own AI mailbox, address, MOX_ secret, host, ports, and tls");
            return a;
        }
        if (ask.op == "bsky") {
            if (a.kind != "bsky" || !isNamePart(a.name) || !isBskyAccount(a.account) || !isSecretName(a.secret) ||
                a.secret.rfind("BSKY_", 0) != 0 || a.from != "ai" || !isBskyPds(a.pds) || !a.why.empty())
                return policyRefusal(ask,
                    "a bsky call that runs must name its own AI bsky entry, handle, BSKY_ secret, and pds");
            return a;
        }
        if (ask.op == "git") {
            // git-connect runs ssh: an ssh identity, by names only, and toward every git host but github.com the AI's
            // own, never the default's, whatever the policy answers.
            if (a.kind != "ssh" || !isNamePart(a.name) || !isNamePart(a.account) || !isSecretName(a.secret) ||
                (a.from != "ai" && a.from != "default") || !a.why.empty())
                return policyRefusal(ask, "a git call that runs must name its ssh identity by names only: kind, "
                    "name, account, secret (a nova-secrets key name) and from");
            if (a.from != "ai" && ask.host != kGitHubHost)
                return policyRefusal(ask, "a git call toward " + ask.host + " runs only on the AI's own identity "
                    "(ais.<ai>.ssh), never the default's");
            return a;
        }
        if (a.kind != ask.op || !isNamePart(a.name) || !isNamePart(a.account) || !isSecretName(a.secret) ||
            (a.from != "ai" && a.from != "default") || !a.why.empty())
            return policyRefusal(ask, "a call that runs must name its " + ask.op +
                " credential by names only: kind, name, account, secret (a nova-secrets key name) and from");
        if (ask.op == "discord" &&
            (a.from != "ai" || !a.secret.starts_with("DISCORD_") || (!a.api.empty() && !isDiscordApiUrl(a.api))))
            return policyRefusal(ask, "a Discord credential must come from ais.<ai>.discord, use a DISCORD_ secret, "
                "and name an https API URL when set");
        return a;
    }
    if (a.outcome != "refused-grant" && a.outcome != "refused-credential" && a.outcome != "refused-config" &&
        !(ask.op == "git" && a.outcome == "refused-host"))
        return policyRefusal(ask, "no outcome named \"" + a.outcome + "\"");
    if (!a.secret.empty() || !a.name.empty() || a.why.rfind(std::string(kCredentialsRefused) + ": ", 0) != 0)
        return policyRefusal(ask, "a refusal names no credential and says why, starting " + std::string(kCredentialsRefused));
    return a;
}

std::string showCredentials(policy::Host& host, const std::string& bundlePath, std::string_view text, bool present,
    const std::map<std::string, bool>& ais, std::string& why) {
    why.clear();
    Writer w(prJsonWriterCreate(), prJsonWriterDestroy);
    if (!w) { why = "out of memory"; return {}; }
    if (!context("show", text, present, w.get(), why)) {
        const auto shown = refused(why) + "\n";
        why.clear();
        return shown;
    }
    prJsonWriterKey(w.get(), pr("ais"));
    prJsonWriterBeginObject(w.get());
    for (const auto& [name, admin] : ais) {
        prJsonWriterKey(w.get(), pr(name));
        prJsonWriterBool(w.get(), admin);
    }
    prJsonWriterEndObject(w.get());
    prJsonWriterEndObject(w.get());
    const auto ctx = prJsonWriterText(w.get());
    const auto answer = host.decide(bundlePath, "credentials", std::string(ctx.data, ctx.size), why);
    if (!why.empty()) return {};
    Doc doc(prJsonCreate(), prJsonDestroy);
    auto* d = doc.get();
    const auto at = d && prJsonParse(d, pr(answer), nullptr) ? prJsonMember(d, 0, pr("text")) : kPrJsonMissing;
    if (at == kPrJsonMissing || prJsonKind(d, at) != PrJsonKind_String) {
        why = "the server policy's credentials show must answer {\"text\": <text>}";
        return {};
    }
    const auto s = prJsonString(d, at);
    return std::string(s.data ? s.data : "", s.size);
}

} // namespace nexus::server
