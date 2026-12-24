// nexus_ssh's fleet from the registry (row 1.12 part 4): see ssh_fleet.h.
#include "app/broker/ssh_fleet.h"

#include "app/broker/confined_io.h"
#include "app/broker/json.h"
#include "core/platform/platform.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <set>
#include <string>
#include <system_error>
#include <utility>

#if !defined(_WIN32)
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace nexus::app::broker {
namespace {

std::string lower_trimmed(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    while (!out.empty() && out.back() == '.') out.pop_back();
    return out;
}

bool ends_with(std::string_view s, std::string_view tail) {
    return s.size() >= tail.size() && s.substr(s.size() - tail.size()) == tail;
}

// A field of a registry record as v1's str(...) gives it: a string as is, a whole number in digits; "" for none.
bool field_text(const JsonValue* v, std::string& out) {
    out.clear();
    if (v == nullptr || v->is_null()) return true;
    if (v->is_string()) {
        out = v->string_val;
        return true;
    }
    if (v->is_int()) {
        out = std::to_string(v->int_val);
        return true;
    }
    return false;
}

// v1 (Python ipaddress) is_loopback, is_unspecified or is_link_local, for a numeric address; an IPv4-mapped IPv6
// address is judged as its IPv4 address.
bool loopback_unspecified_or_link_local(const std::string& address) {
    std::string a = address;
    const std::size_t pct = a.find('%');
    if (pct != std::string::npos) a.resize(pct);
#if !defined(_WIN32)
    unsigned char v4[4] = {};
    unsigned char v6[16] = {};
    if (::inet_pton(AF_INET, a.c_str(), v4) == 1) {
        return v4[0] == 127 || (v4[0] == 0 && v4[1] == 0 && v4[2] == 0 && v4[3] == 0) ||
               (v4[0] == 169 && v4[1] == 254);
    }
    if (::inet_pton(AF_INET6, a.c_str(), v6) == 1) {
        bool mapped = true;
        for (int i = 0; i < 10; ++i) mapped = mapped && v6[i] == 0;
        mapped = mapped && v6[10] == 0xff && v6[11] == 0xff;
        if (mapped) {
            return v6[12] == 127 || (v6[12] == 0 && v6[13] == 0 && v6[14] == 0 && v6[15] == 0) ||
                   (v6[12] == 169 && v6[13] == 254);
        }
        bool zero_head = true;
        for (int i = 0; i < 15; ++i) zero_head = zero_head && v6[i] == 0;
        if (zero_head && (v6[15] == 0 || v6[15] == 1)) return true;  // :: and ::1
        return v6[0] == 0xfe && (v6[1] & 0xc0) == 0x80;               // fe80::/10
    }
#else
    if (a.rfind("127.", 0) == 0 || a == "0.0.0.0" || a.rfind("169.254.", 0) == 0 || a == "::1" || a == "::") {
        return true;
    }
    const std::string l = lower_trimmed(a);
    if (l.rfind("fe8", 0) == 0 || l.rfind("fe9", 0) == 0 || l.rfind("fea", 0) == 0 || l.rfind("feb", 0) == 0) return true;
#endif
    return false;
}

}  // namespace

bool parse_fleet_rows(std::string_view json_text, std::vector<FleetRow>& rows, std::string& why) {
    rows.clear();
    JsonValue doc;
    std::string perr;
    if (!parse_json(json_text, doc, perr)) {
        why = "not JSON (" + perr + ")";
        return false;
    }
    const JsonValue* items = doc.is_object() ? doc.find("items") : nullptr;
    if (items == nullptr || !items->is_array()) {
        why = "no items list";
        return false;
    }
    for (const JsonValue& item : items->array_val) {
        const JsonValue* fields = item.is_object() ? item.find("fields") : nullptr;
        if (fields == nullptr || !fields->is_object()) {
            why = "an item has no fields";
            return false;
        }
        const JsonValue* name = fields->find("name");
        FleetRow row;
        if (name == nullptr || name->is_null() || !field_text(name, row.name) || !field_text(fields->find("address"), row.address) ||
            !field_text(fields->find("os"), row.os)) {
            why = "an item's name, address or os is not text";
            return false;
        }
        rows.push_back(std::move(row));
    }
    return true;
}

bool fleet_host_matches(std::string_view host, std::string_view name, std::string_view address) {
    const std::string h = lower_trimmed(host);
    const std::string n = lower_trimmed(name);
    const std::string a = lower_trimmed(address);
    if (h.empty() || n.empty()) return false;
    if (h == n || (!a.empty() && h == a)) return true;
    // <name>.<one label>.ts.net
    const std::string prefix = n + ".";
    if (h.size() <= prefix.size() || h.compare(0, prefix.size(), prefix) != 0 || !ends_with(h, ".ts.net")) return false;
    const std::string_view middle = std::string_view(h).substr(prefix.size(), h.size() - prefix.size() - 7);
    return !middle.empty() && middle.find('.') == std::string_view::npos;
}

const SshHostEntry* find_ssh_host(const std::map<std::string, SshHostEntry>& hosts, std::string_view host) {
    const auto exact = hosts.find(std::string(host));
    if (exact != hosts.end()) return &exact->second;
    for (const auto& [key, entry] : hosts) {
        if (fleet_host_matches(host, entry.host.empty() ? key : entry.host, entry.address)) return &entry;
    }
    return nullptr;
}

std::map<std::string, SshHostEntry> ssh_hosts_from_rows(const std::vector<FleetRow>& rows,
                                                        std::map<std::string, std::string>* os_out) {
    std::map<std::string, SshHostEntry> out;
    if (os_out != nullptr) os_out->clear();
    for (const FleetRow& row : rows) {
        if (row.name.empty() || out.count(row.name) != 0) continue;
        SshHostEntry e;
        e.host = row.name;
        e.address = row.address;
        out.emplace(row.name, std::move(e));
        if (os_out != nullptr) (*os_out)[row.name] = row.os;
    }
    return out;
}

bool reaches_here(std::string_view host, std::string_view target_in, const HereProbe& probe) {
    const std::string target = lower_trimmed(target_in.empty() ? host : target_in);
    std::string own = lower_trimmed(probe.own_hostname);
    const std::size_t dot = own.find('.');
    if (dot != std::string::npos) own.resize(dot);
    const std::string h = lower_trimmed(host);
    for (const std::string& name : {h, target}) {
        if (name == "localhost" || (!own.empty() && (name == own || name == own + ".local"))) return true;
    }
    const std::string first = target.substr(0, target.find('.'));
    if ((first == "localhost" || (!own.empty() && first == own)) &&
        (ends_with(target, ".ts.net") || ends_with(target, ".local") || ends_with(target, ".localdomain"))) {
        return true;
    }
    if (!probe.resolve) return false;
    for (const std::string& address : probe.resolve(target)) {
        if (loopback_unspecified_or_link_local(address)) return true;
        if (probe.holds && probe.holds(address)) return true;
    }
    return false;
}

HereProbe os_here_probe() {
    HereProbe p;
#if !defined(_WIN32)
    char name[256] = {};
    if (::gethostname(name, sizeof name - 1) == 0) p.own_hostname = name;
    p.resolve = [](const std::string& target) {
        std::vector<std::string> out;
        addrinfo hints{};
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        addrinfo* res = nullptr;
        if (::getaddrinfo(target.c_str(), "22", &hints, &res) != 0 || res == nullptr) return out;
        for (addrinfo* ai = res; ai != nullptr; ai = ai->ai_next) {
            char text[INET6_ADDRSTRLEN] = {};
            const void* where = nullptr;
            if (ai->ai_family == AF_INET) where = &reinterpret_cast<sockaddr_in*>(ai->ai_addr)->sin_addr;
            else if (ai->ai_family == AF_INET6) where = &reinterpret_cast<sockaddr_in6*>(ai->ai_addr)->sin6_addr;
            if (where != nullptr && ::inet_ntop(ai->ai_family, where, text, sizeof text) != nullptr) out.emplace_back(text);
        }
        ::freeaddrinfo(res);
        return out;
    };
    p.holds = [](const std::string& address) {
        unsigned char buf[16] = {};
        const bool v4 = ::inet_pton(AF_INET, address.c_str(), buf) == 1;
        const bool v6 = !v4 && ::inet_pton(AF_INET6, address.c_str(), buf) == 1;
        if (!v4 && !v6) return false;
        const int fd = ::socket(v4 ? AF_INET : AF_INET6, SOCK_DGRAM, 0);
        if (fd < 0) return false;
        int rc = -1;
        if (v4) {
            sockaddr_in sa{};
            sa.sin_family = AF_INET;
            std::memcpy(&sa.sin_addr, buf, 4);
            rc = ::bind(fd, reinterpret_cast<sockaddr*>(&sa), sizeof sa);
        } else {
            sockaddr_in6 sa{};
            sa.sin6_family = AF_INET6;
            std::memcpy(&sa.sin6_addr, buf, 16);
            rc = ::bind(fd, reinterpret_cast<sockaddr*>(&sa), sizeof sa);
        }
        ::close(fd);
        return rc == 0;
    };
#else
    // Windows: this machine's names only (no address probe); the fleet's servers are macOS and Linux.
    char* val = nullptr;
    std::size_t len = 0;
    if (_dupenv_s(&val, &len, "COMPUTERNAME") == 0 && val != nullptr) {
        p.own_hostname = val;
        std::free(val);
    }
#endif
    return p;
}

bool copy_fleet_known_hosts(const std::string& source, const std::string& dest, std::string& why) {
    namespace fs = std::filesystem;
    if (source.empty() || dest.empty() || !fs::path(source).is_absolute() || !fs::path(dest).is_absolute()) {
        why = "the fleet's known_hosts paths must be absolute";
        return false;
    }
    const fs::path src(source);
    const std::string root = src.parent_path().string();
    const std::string rel = src.filename().string();
    std::error_code ec;
    // A login with no .ssh directory has no fleet file either.
    if (!fs::exists(fs::symlink_status(root, ec)) || !confined_exists(root, rel)) {
        fs::remove(dest, ec);
        if (ec && fs::exists(dest)) {
            why = "the broker's known_hosts could not be removed";
            return false;
        }
        return true;
    }
    static std::atomic<std::uint64_t> seq{0};
    const std::string staged = dest + ".new-" + std::to_string(core::platform::current_process_id()) + "-" +
                               std::to_string(seq.fetch_add(1) + 1);
    std::string cwhy;
    if (!confined_stage_copy_to(root, rel, staged, cwhy)) {
        fs::remove(staged, ec);
        why = "the fleet's known_hosts could not be read: " + cwhy;
        return false;
    }
    fs::rename(staged, dest, ec);
    if (ec) {
        std::error_code rm;
        fs::remove(staged, rm);
        why = "the broker's known_hosts could not be written: " + ec.message();
        return false;
    }
    return true;
}

std::set<std::string> parse_ssh_key_types(std::string_view text) {
    std::set<std::string> out;
    std::size_t pos = 0;
    while (pos < text.size()) {
        std::size_t nl = text.find('\n', pos);
        std::size_t end = nl == std::string_view::npos ? text.size() : nl;
        while (end > pos && (text[end - 1] == '\r' || text[end - 1] == ' ')) --end;
        if (end > pos) out.emplace(text.substr(pos, end - pos));
        if (nl == std::string_view::npos) break;
        pos = nl + 1;
    }
    return out;
}

bool read_own_config_file(const std::string& path, const std::string& name, std::uint64_t most, std::string& text,
                          bool& present, std::string& why) {
    text.clear();
    present = false;
    const std::filesystem::path p(path);
    std::error_code ec;
    if (!std::filesystem::exists(std::filesystem::symlink_status(p, ec))) return true;
    present = true;
    const std::string not_own =
        "CONFIG REFUSED: " + name + " in the server directory must be this login's, writable by no one else";
#if !defined(_WIN32)
    struct stat st {};
    if (::lstat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != ::geteuid() || (st.st_mode & 0022) != 0) {
        why = not_own;
        return false;
    }
#endif
    std::string cwhy;
    bool too_large = false;
    if (!confined_read_bytes(p.parent_path().string(), p.filename().string(), most, text, too_large, cwhy)) {
        why = not_own + ": " + cwhy;
        return false;
    }
    return true;
}

bool read_fleet_registry_address(const std::string& path, FleetRegistryAddress& out, std::string& why) {
    out = FleetRegistryAddress{};
    std::string text, cwhy;
    bool present = false;
    if (!read_own_config_file(path, "nova-registry.json", 64u << 10, text, present, why)) return false;
    if (!present) return true;
    JsonValue doc;
    bool ok = parse_json(text, doc, cwhy) && doc.is_object();
    if (ok) {
        // As Go's encoding/json reads it in v1: a name matches without case, the last one given holds, a null keeps the
        // default, and other names are nothing to it.
        for (const auto& [key, value] : doc.object_val) {
            const std::string name = lower_trimmed(key);
            std::string* to = name == "dsn" ? &out.dsn : name == "passwordsecret" ? &out.password_secret : nullptr;
            if (to == nullptr || value.is_null()) continue;
            if (value.is_string()) *to = value.string_val;
            else ok = false;
        }
    }
    const auto name_char = [](unsigned char c) { return std::isalnum(c) || c == '_'; };
    ok = ok && !out.dsn.empty() && !out.password_secret.empty() &&
         !std::isdigit(static_cast<unsigned char>(out.password_secret.front())) &&
         std::all_of(out.password_secret.begin(), out.password_secret.end(), name_char);
    if (!ok) {
        why = "CONFIG REFUSED: nova-registry.json in the server directory is not {\"dsn\": ..., \"passwordSecret\": NAME}";
        return false;
    }
    return true;
}

std::string not_a_fleet_machine_words(std::string_view host) {
    return std::string(host) + " is not a fleet machine: name one from the registry (nova-config machine list).";
}

std::string this_machine_words(std::string_view host) {
    return std::string(host) + " is this machine: nexus_ssh reaches only the fleet's other machines.";
}

FleetSnapshot read_fleet_for(const std::string& host, const CommandSpec& registry_read, int registry_timeout_seconds,
                             ProcessRunner& runner, const HereProbe& probe, const std::string& known_hosts_source,
                             const std::string& known_hosts_dest, bool want_key_types,
                             std::string_view password, const std::function<void()>& registry_read_done) {
    FleetSnapshot snap;
    snap.host = host;
    const CommandOutput out = runner.run(registry_read, registry_timeout_seconds, {});
    if (registry_read_done) registry_read_done();
    std::string why;
    if (!out.spawn_error.empty() || out.timed_out || out.exit_code != 0 ||
        !parse_fleet_rows(out.stdout_text, snap.rows, why)) {
        // v1 fleet_rows: "could not be read" alone when the helper did not run, else with the first 200 characters
        // of what it said.
        std::string said = !out.spawn_error.empty() || out.timed_out ? std::string()
                                                                      : (out.stderr_text.empty() ? out.stdout_text
                                                                                                 : out.stderr_text);
        // The registry's address and password, which only this run holds, are never the AI's to read: hidden while the
        // text is whole.
        const auto hide = [&said](std::string_view value, const std::string& name) {
            for (std::size_t at = value.empty() ? std::string::npos : said.find(value); at != std::string::npos;
                 at = said.find(value, at + name.size() + 2)) {
                said.replace(at, value.size(), "<" + name + ">");
            }
        };
        hide(password, "NOVA_PG_PASSWORD");
        for (const std::string& kv : registry_read.env) {
            const std::size_t eq = kv.find('=');
            const std::string name = kv.substr(0, eq);
            if (eq != std::string::npos && (name == "NOVA_PG_PASSWORD" || name == "NOVA_PG_DSN")) {
                hide(std::string_view(kv).substr(eq + 1), name);
            }
        }
        while (!said.empty() && (said.back() == '\n' || said.back() == '\r')) said.pop_back();
        if (said.size() > 200) said.resize(200);
        snap.why = said.empty() ? std::string("The fleet's registry could not be read.")
                                : ("The fleet's registry could not be read: " + said);
        snap.rows.clear();
        return snap;
    }
    snap.ok = true;
    const std::map<std::string, SshHostEntry> hosts = ssh_hosts_from_rows(snap.rows);
    const SshHostEntry* entry = find_ssh_host(hosts, host);
    if (entry == nullptr) return snap;
    snap.here = reaches_here(host, entry->address.empty() ? std::string_view(host) : std::string_view(entry->address),
                             probe);
    if (snap.here) return snap;
    if (!known_hosts_source.empty() || !known_hosts_dest.empty()) {
        if (!copy_fleet_known_hosts(known_hosts_source, known_hosts_dest, why)) {
            snap.ok = false;
            snap.why = "SSH REFUSED: " + why;
            return snap;
        }
    }
    if (want_key_types) {
        CommandSpec q;
        q.program = "/usr/bin/ssh";
        q.argv = {"/usr/bin/ssh", "-Q", "key"};
        q.env = {"PATH=/usr/local/bin:/usr/bin:/bin", "HOME=/nonexistent", "LANG=C.UTF-8"};
        const CommandOutput types = runner.run(q, 5, {});
        if (types.spawn_error.empty() && !types.timed_out && types.exit_code == 0) {
            snap.key_types = parse_ssh_key_types(types.stdout_text);
        }
    }
    return snap;
}

}  // namespace nexus::app::broker
