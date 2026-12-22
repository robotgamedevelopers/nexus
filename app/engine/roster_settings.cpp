#include "app/engine/roster_settings.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <system_error>

namespace nexus::app::engine {
namespace {

std::string trim_slashes(std::string p) {
    while (p.size() > 1 && p.back() == '/') p.pop_back();
    return p;
}

std::string_view trim_space(std::string_view v) {
    while (!v.empty() && std::isspace(static_cast<unsigned char>(v.front()))) v.remove_prefix(1);
    while (!v.empty() && std::isspace(static_cast<unsigned char>(v.back()))) v.remove_suffix(1);
    return v;
}

// One file, at most `limit` bytes of it; empty when it cannot be read (v1's readSmallFile).
std::string read_small_file(const std::string& path, std::size_t limit) {
    std::string text;
    if (std::ifstream in{path, std::ios::binary}) {
        text.resize(limit);
        in.read(text.data(), static_cast<std::streamsize>(text.size()));
        text.resize(static_cast<std::size_t>(in.gcount()));
    }
    return text;
}

} // namespace

RosterAiSettings roster_ai_settings(const migration::V1Registry& reg, std::size_t index, std::string_view account) {
    RosterAiSettings out;
    if (index >= reg.ais.size()) return out;  // an AI the registry does not hold: limited, the safe direction
    const migration::V1Ai& ai = reg.ais[index];

    // accounts::limitedFor: the AI's "limit"; else an account the files do not name, or an API-billed one.
    if (ai.limit) {
        out.limited = true;
    } else if (account.empty()) {
        out.limited = false;
    } else {
        const auto acc = std::find_if(reg.accounts.begin(), reg.accounts.end(),
                                      [&](const migration::V1Account& a) { return a.name == account; });
        out.limited = acc == reg.accounts.end() || acc->billing == migration::V1Billing::Api;
    }

    // Registry::maxSubagents.
    out.max_subagents = drivers::clamp_max_subagents(
        ai.max_subagents ? *ai.max_subagents : reg.max_subagents_default.value_or(drivers::kDefaultMaxSubagents));

    // Registry::memoryOn: a directory named is memory on; else the AI's true or false; else the file's default.
    out.memory_on = !ai.memory_dir.empty() || (ai.memory_on.has_value() ? *ai.memory_on : reg.memory_default);
    if (out.memory_on) out.memory_dir = ai.memory_dir;

    out.old_homes = ai.old_homes;
    out.keeps_out = reg.limit_keeps_out;
    out.home_root = reg.home_root;
    out.instances = ai.instances;
    return out;
}

bool same_machine(std::string_view machine, std::string_view self, std::string_view host_name) {
    auto same = [](std::string_view a, std::string_view b) {
        return !b.empty() && a.size() == b.size() &&
               std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
                   return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
               });
    };
    return same(machine, self) || same(machine, host_name);
}

std::string ai_home_root(const RosterAiSettings& s, std::string_view login_home) {
    if (!s.home_root.empty()) return s.home_root;
    if (login_home.empty() || login_home.front() != '/') return {};
    const std::string h = trim_slashes(std::string(login_home));
    return (h == "/" ? std::string() : h) + "/" + std::string(kHomeRootUnderHome);
}

std::string default_memory_dir(std::string_view login_home, std::string_view ai_name) {
    if (login_home.empty() || login_home.front() != '/' || ai_name.empty()) return {};
    const std::string h = trim_slashes(std::string(login_home));
    return (h == "/" ? std::string() : h) + "/" + std::string(kAisUnderHome) + "/" + std::string(ai_name) + "/memory";
}

std::vector<std::string> old_homes_granted(const std::vector<std::string>& old_homes, std::string_view done_text) {
    std::vector<std::string> done;
    std::size_t at = 0;
    while (at <= done_text.size()) {
        std::size_t end = done_text.find('\n', at);
        if (end == std::string_view::npos) end = done_text.size();
        std::string_view line = trim_space(done_text.substr(at, end - at));
        while (line.size() > 1 && line.back() == '/') line.remove_suffix(1);
        if (!line.empty()) done.emplace_back(line);
        at = end + 1;
    }
    std::vector<std::string> out;
    for (const std::string& d : old_homes) {
        std::string_view k = d;
        while (k.size() > 1 && k.back() == '/') k.remove_suffix(1);
        if (std::find(done.begin(), done.end(), k) == done.end()) out.push_back(d);
    }
    return out;
}

void apply_roster_settings(const RosterAiSettings& s, std::string_view ai_name, std::string_view login_home,
                           drivers::SessionConfig& cfg, std::vector<std::string>* notes, std::string_view machine_name,
                           std::string_view host_name) {
    // The AI's home: its default instance's directory, when that instance is on this machine.
    if (!s.instances.empty()) {
        const migration::V1Instance& in = s.instances.front();
        if (same_machine(in.machine, machine_name, host_name) && !in.dir.empty() && in.dir.front() == '/') {
            cfg.project_dir = in.dir;
            const std::string h = trim_slashes(std::string(login_home));
            const bool default_home = !h.empty() && h.front() == '/' &&
                                      trim_slashes(in.dir) == h + "/" + std::string(kDefaultHomeUnderHome) + "/" +
                                                                 std::string(ai_name);
            std::error_code ec;
            if (default_home && !std::filesystem::exists(in.dir, ec) && !ec) {
                std::filesystem::create_directories(in.dir, ec);
                if (!ec) {
                    std::filesystem::permissions(in.dir, std::filesystem::perms::owner_all,
                                                 std::filesystem::perm_options::replace, ec);
                }
                if (ec && notes != nullptr) {
                    notes->push_back("nexus-server: cannot make " + std::string(ai_name) + "'s home " + in.dir +
                                     " (" + ec.message() + ")");
                }
            }
        } else if (notes != nullptr) {
            notes->push_back("nexus-server: " + std::string(ai_name) + "'s instance " + in.name + " is on the machine " +
                             in.machine + ", not this one; it works in " + cfg.project_dir + " here");
        }
    }

    cfg.limited = s.limited;
    cfg.max_subagents = drivers::clamp_max_subagents(s.max_subagents);
    cfg.keep_out = s.keeps_out;

    // Memory: the directory named, else nexus's own place, made (owner only) when missing.
    cfg.memory_off = !s.memory_on;
    cfg.memory_dir.clear();
    if (s.memory_on) {
        if (!s.memory_dir.empty()) {
            cfg.memory_dir = s.memory_dir;
        } else {
            cfg.memory_dir = default_memory_dir(login_home, ai_name);
            if (!cfg.memory_dir.empty()) {
                std::error_code ec;
                if (!std::filesystem::is_directory(cfg.memory_dir, ec)) {
                    std::filesystem::create_directories(cfg.memory_dir, ec);
                    if (!ec) {
                        std::filesystem::permissions(cfg.memory_dir, std::filesystem::perms::owner_all,
                                                     std::filesystem::perm_options::replace, ec);
                    }
                    if (ec && notes != nullptr) {
                        notes->push_back("nexus-server: cannot make " + std::string(ai_name) +
                                         "'s memory directory " + cfg.memory_dir + " (" + ec.message() + ")");
                    }
                }
            }
        }
    }

    // Old homes, read only: those not marked done, and only those that are directories now.
    cfg.read_dirs.clear();
    if (!s.old_homes.empty()) {
        const std::string root = ai_home_root(s, login_home);
        std::string done;
        if (!root.empty()) {
            done = read_small_file(trim_slashes(root) + "/" + std::string(ai_name) + "/" + std::string(kOldHomesDone),
                                   kOldHomesDoneMaxBytes);
        }
        for (const std::string& d : old_homes_granted(s.old_homes, done)) {
            std::error_code ec;
            if (std::filesystem::is_directory(d, ec)) {
                cfg.read_dirs.push_back(d);
            } else if (notes != nullptr) {
                notes->push_back("nexus-server: " + std::string(ai_name) + "'s old home " + d + " is not there now (" +
                                 (ec ? ec.message() : std::string("not a directory")) +
                                 "); its driver starts without it");
            }
        }
    }
}

} // namespace nexus::app::engine
