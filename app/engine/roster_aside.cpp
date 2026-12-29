#include "app/engine/roster_aside.h"

#include "app/bus/addressing.h"
#include "app/migration/v1_json.h"
#include "app/users/users.h"
#include "app/vault/include/nexus/vault/format.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace nexus::app::engine {
namespace {

constexpr const char* kNoAdmin = "nexus-server: ais.json: no AI is marked admin and none was made admin";

bool one_line_254(std::string_view s) noexcept {
    if (s.size() > 254) return false;
    for (unsigned char c : s) {
        if (c < 0x20u || c == 0x7fu) return false;
    }
    return true;
}

bool harness_name(std::string_view low) {
    return low == "claude" || low == "codex" || low == "gemini" || low == "antigravity" || low == "opencode";
}

void add_notice(OpenRosterDecision& d, std::string line) {
    d.notices.push_back(std::move(line));
    d.incomplete = true;
}

// It becomes a part of a path and of a seat's name.
bool unsafe_name(std::string_view name) {
    return name.empty() || name.find('/') != std::string_view::npos || name.find('\\') != std::string_view::npos ||
           name.find("..") != std::string_view::npos;
}

// Where a person looks: the line of the byte the JSON reader stopped at, when its words name one.
std::string on_line(std::string_view text, const std::string& why) {
    const std::size_t at = why.rfind("at offset ");
    if (at == std::string::npos) return why;
    std::size_t offset = 0;
    for (std::size_t i = at + 10; i < why.size() && why[i] >= '0' && why[i] <= '9' && offset < text.size(); ++i)
        offset = offset * 10 + static_cast<std::size_t>(why[i] - '0');
    const auto end = text.begin() + static_cast<std::ptrdiff_t>(std::min(offset, text.size()));
    return "line " + std::to_string(1 + std::count(text.begin(), end, '\n')) + ": " + why;
}

enum class Field : std::uint8_t { Absent, Good, Bad };

Field read_string_field(const migration::JsonValue& doc, const char* key, std::string& out) {
    const migration::JsonValue* v = doc.find(key);
    if (v == nullptr) return Field::Absent;
    if (!v->is_string()) return Field::Bad;
    out = v->s;
    return Field::Good;
}

std::string entry_label(const migration::JsonValue& item, std::size_t index) {
    if (item.is_object()) {
        if (const migration::JsonValue* n = item.find("name"); n != nullptr && n->is_string() && !n->s.empty()) {
            return n->s;
        }
    }
    return "entry " + std::to_string(index + 1);
}

bool usable_account(const migration::JsonValue& item, migration::V1Account& acc, std::string& why) {
    if (!item.is_object()) {
        why = "not an object";
        return false;
    }
    const migration::JsonValue* n = item.find("name");
    const migration::JsonValue* prov = item.find("provider");
    if (n == nullptr || !n->is_string() || n->s.empty()) {
        why = "missing name";
        return false;
    }
    if (prov == nullptr || !prov->is_string()) {
        why = "missing provider";
        return false;
    }
    acc.name = n->s;
    acc.provider = prov->s;
    if (!migration::is_v1_name(acc.name)) {
        why = "bad name";
        return false;
    }
    if (!migration::is_v1_provider(acc.provider)) {
        why = "bad provider";
        return false;
    }
    if (const migration::JsonValue* b = item.find("billing")) {
        if (!b->is_string() || (b->s != "subscription" && b->s != "api")) {
            why = "bad billing";
            return false;
        }
        acc.billing = (b->s == "api") ? migration::V1Billing::Api : migration::V1Billing::Subscription;
    }
    if (const migration::JsonValue* lbl = item.find("label")) {
        if (!lbl->is_string() || !one_line_254(lbl->s)) {
            why = "bad label";
            return false;
        }
        acc.label = lbl->s;
    }
    if (const migration::JsonValue* em = item.find("email")) {
        if (!em->is_string() || !one_line_254(em->s)) {
            why = "bad email";
            return false;
        }
        acc.email = em->s;
    }
    if (const migration::JsonValue* siu = item.find("sign_in_on_use")) {
        if (!siu->is_bool()) {
            why = "sign_in_on_use is not a boolean";
            return false;
        }
        acc.sign_in_on_use = siu->b;
    }
    return true;
}

struct AiCand {
    migration::V1Ai ai;
    bool keep = false;
    bool harness = false;
    bool nonbool_admin = false;
    std::string why;
    std::string label;
};

bool fill_ai(const migration::JsonValue& item, int ais_version, AiCand& c) {
    if (!item.is_object()) {
        c.why = "not an object";
        return false;
    }
    const migration::JsonValue* n = item.find("name");
    if (n == nullptr || !n->is_string() || n->s.empty()) {
        c.why = "missing name";
        return false;
    }
    c.ai.name = n->s;
    c.label = n->s;
    c.ai.limit = ais_version >= 2;
    if (const migration::JsonValue* accs = item.find("accounts")) {
        if (!accs->is_array()) {
            c.why = "accounts is not an array";
            return false;
        }
        for (const migration::JsonValue& a : accs->arr) {
            if (!a.is_string()) {
                c.why = "account link is not a string";
                return false;
            }
            c.ai.accounts.push_back(a.s);
        }
    }
    const migration::JsonValue* def = item.find("default");
    if (def == nullptr) def = item.find("preferred");
    if (def != nullptr && def->kind != migration::JsonValue::Kind::Null) {
        if (!def->is_string()) {
            c.why = "default is not a string";
            return false;
        }
        c.ai.preferred = def->s;
    }
    const bool limit_present = item.find("limit") != nullptr;
    if (const migration::JsonValue* lim = item.find("limit")) {
        if (!lim->is_bool()) {
            c.why = "limit is not a boolean";
            return false;
        }
        c.ai.limit = lim->b;
    }
    if (const migration::JsonValue* adm = item.find("admin")) {
        if (!adm->is_bool()) {
            c.nonbool_admin = true;
            c.ai.admin = false;
        } else {
            c.ai.admin = adm->b;
            if (c.ai.admin && !limit_present) c.ai.limit = false;
        }
    }
    if (const migration::JsonValue* rai = item.find("retire_at_idle")) {
        if (!rai->is_bool()) {
            c.why = "retire_at_idle is not a boolean";
            return false;
        }
        c.ai.retire_at_idle = rai->b;
    }
    if (const migration::JsonValue* mem = item.find("memory")) {
        if (mem->is_bool()) {
            c.ai.memory_on = mem->b;
        } else if (mem->is_string()) {
            if (mem->s.empty() || !migration::is_v1_abs_dir(mem->s) || mem->s == "/") {
                c.why = "invalid memory path";
                return false;
            }
            c.ai.memory_dir = mem->s;
            c.ai.memory_on = true;
        } else {
            c.why = "memory is not a boolean or path";
            return false;
        }
    }
    if (const migration::JsonValue* crn = item.find("cairns")) {
        if (!crn->is_string() || !migration::is_v1_abs_dir(crn->s) || crn->s == "/") {
            c.why = "invalid cairns path";
            return false;
        }
        c.ai.cairns_dir = crn->s;
    }
    if (const migration::JsonValue* oh = item.find("old_homes")) {
        if (!oh->is_array()) {
            c.why = "old_homes is not an array";
            return false;
        }
        for (const migration::JsonValue& home : oh->arr) {
            if (!home.is_string() || !migration::is_v1_abs_dir(home.s) || home.s == "/") {
                c.why = "invalid old home";
                return false;
            }
            c.ai.old_homes.push_back(home.s);
        }
    }
    if (const migration::JsonValue* ms = item.find("max_subagents")) {
        if (!ms->is_int() || ms->i < 1 || ms->i > 1024) {
            c.why = "bad max_subagents";
            return false;
        }
        c.ai.max_subagents = static_cast<unsigned>(ms->i);
    }
    if (const migration::JsonValue* insts = item.find("instances")) {
        if (!insts->is_array()) {
            c.why = "instances is not an array";
            return false;
        }
        std::set<std::string> inst_names;
        for (const migration::JsonValue& ins : insts->arr) {
            if (!ins.is_object()) {
                c.why = "instance is not an object";
                return false;
            }
            const migration::JsonValue* iname = ins.find("name");
            const migration::JsonValue* imach = ins.find("machine");
            const migration::JsonValue* idir = ins.find("dir");
            if (iname == nullptr || !iname->is_string() || imach == nullptr || !imach->is_string() ||
                idir == nullptr || !idir->is_string() || !migration::is_v1_name(iname->s) ||
                !inst_names.insert(iname->s).second || !migration::is_v1_machine(imach->s) ||
                !migration::is_v1_abs_dir(idir->s)) {
                c.why = "invalid instance";
                return false;
            }
            c.ai.instances.push_back(migration::V1Instance{iname->s, imach->s, idir->s});
        }
    }
    return true;
}

// Empty when the name can be a seat. "recovery" and "server" are reserved; "a.b" is not a seat name.
std::string seat_why(const std::string& name) {
    const std::string low = bus::ascii_lower(name);
    if (low == "recovery" || low == "server") return "seat name reserved";
    if (!vault::is_valid_seat_name(name)) return "not a seat name";
    std::string why;
    if (!bus::valid_ai_name(name, &why)) return why.empty() ? std::string("not a seat name") : why;
    return {};
}

void take_string(OpenRosterDecision& d, bool object, const migration::JsonValue& doc, const char* key, bool& found,
                 std::string& value, const char* bad) {
    if (!object || found) return;
    std::string got;
    const Field f = read_string_field(doc, key, got);
    if (f == Field::Bad) {
        add_notice(d, std::string("nexus-server: ") + bad + ", and is set aside");
        return;
    }
    if (f == Field::Good) {
        found = true;
        value = std::move(got);
    }
}

void read_top(OpenRosterDecision& d, bool accounts_object, const migration::JsonValue& accounts_doc, bool ais_object,
              const migration::JsonValue& ais_doc, std::string_view os_owner) {
    bool owner_from_file = false;
    std::string owner;
    take_string(d, accounts_object, accounts_doc, "owner", owner_from_file, owner,
                "\"owner\" must be a string");
    take_string(d, ais_object, ais_doc, "owner", owner_from_file, owner, "\"owner\" must be a string");
    if (owner_from_file && !owner.empty() && unsafe_name(owner)) {
        add_notice(d, "nexus-server: the owner \"" + owner + "\" is no name and is set aside; the owner is \"" +
                          std::string(os_owner) + "\"");
        owner.clear();
    }
    if (!owner_from_file || owner.empty()) {
        owner = std::string(os_owner);
        owner_from_file = false;
    }
    d.owner = std::move(owner);
    d.owner_found = owner_from_file;

    take_string(d, accounts_object, accounts_doc, "workspace_org", d.workspace_org_found, d.workspace_org,
                "\"workspace_org\" must be a string");
    take_string(d, ais_object, ais_doc, "workspace_org", d.workspace_org_found, d.workspace_org,
                "\"workspace_org\" must be a string");
    take_string(d, accounts_object, accounts_doc, "mas_owner", d.mas_owner_found, d.mas_owner,
                "\"mas_owner\" must be a string");
    take_string(d, ais_object, ais_doc, "mas_owner", d.mas_owner_found, d.mas_owner,
                "\"mas_owner\" must be a string");
    if (d.mas_owner_found && !d.mas_owner.empty() && unsafe_name(d.mas_owner)) {
        add_notice(d, "nexus-server: mas_owner \"" + d.mas_owner + "\" is no name and is set aside");
        d.mas_owner_found = false;
        d.mas_owner.clear();
    }
}

void read_ais_extras(OpenRosterDecision& d, const migration::JsonValue& doc) {
    if (const migration::JsonValue* hr = doc.find("home_root")) {
        if (!hr->is_string() || !migration::is_v1_abs_dir(hr->s) || hr->s == "/") {
            add_notice(d, "nexus-server: ais.json: \"home_root\" is set aside; the AIs stay");
        } else {
            d.registry.home_root = hr->s;
        }
    }
    if (const migration::JsonValue* md = doc.find("memory")) {
        if (!md->is_bool()) {
            add_notice(d, "nexus-server: ais.json: top-level \"memory\" is set aside; the AIs stay");
        } else {
            d.registry.memory_default = md->b;
        }
    }
    if (const migration::JsonValue* ms = doc.find("max_subagents")) {
        if (!ms->is_int() || ms->i < 1 || ms->i > 1024) {
            add_notice(d, "nexus-server: ais.json: top-level \"max_subagents\" is set aside; the AIs stay");
        } else {
            d.registry.max_subagents_default = static_cast<unsigned>(ms->i);
        }
    }
    if (const migration::JsonValue* ko = doc.find("limit_keeps_out")) {
        if (!ko->is_array()) {
            add_notice(d, "nexus-server: ais.json: \"limit_keeps_out\" is no array, so no AI with a limit runs");
            d.keeps_out_unknown = true;
        } else {
            for (const migration::JsonValue& e : ko->arr) {
                if (!e.is_string() || !migration::is_v1_abs_dir(e.s) || e.s == "/") {
                    const std::string shown = e.is_string() ? e.s : std::string("entry");
                    add_notice(d, "nexus-server: ais.json: limit_keeps_out \"" + shown +
                                      "\" is no path, so no AI with a limit runs");
                    d.keeps_out_unknown = true;
                    continue;
                }
                d.registry.limit_keeps_out.push_back(e.s);
            }
        }
    }
}

void read_accounts(OpenRosterDecision& d, const migration::JsonValue& doc, std::vector<migration::V1Account>& accounts) {
    if (const migration::JsonValue* ver = doc.find("version")) {
        if (ver->is_int() && ver->i >= 1 && ver->i <= 3) {
            d.registry.accounts_version = static_cast<int>(ver->i);
        } else {
            add_notice(d, "nexus-server: accounts.json: \"version\" is set aside; the accounts are still read");
        }
    }
    const migration::JsonValue* list = doc.find("accounts");
    if (list == nullptr || !list->is_array()) {
        add_notice(d, "nexus-server: accounts.json: \"accounts\" is not an array and is set aside; no accounts are "
                      "loaded from it");
        return;
    }
    std::map<std::string, std::string> exact;
    std::map<std::string, std::string> folded;
    for (std::size_t i = 0; i < list->arr.size(); ++i) {
        const migration::JsonValue& item = list->arr[i];
        const std::string label = entry_label(item, i);
        migration::V1Account acc;
        std::string why;
        if (!usable_account(item, acc, why)) {
            add_notice(d, "nexus-server: accounts.json: the account \"" + label + "\" is set aside (" + why +
                              "); the other accounts stay");
            continue;
        }
        if (exact.find(acc.name) != exact.end()) {
            add_notice(d, "nexus-server: accounts.json: the account \"" + acc.name +
                              "\" is set aside (duplicate name); the other accounts stay");
            continue;
        }
        const std::string fold = migration::canonical_vault_secret_name(acc.name, "verified-claude.json");
        const auto fit = folded.find(fold);
        if (fit != folded.end()) {
            // One sign-in is kept under both names, and whose it is cannot be told: neither runs on it.
            add_notice(d, "nexus-server: accounts.json: the accounts \"" + fit->second + "\" and \"" + acc.name +
                              "\" are set aside (their names read alike; rename one); the other accounts stay");
            accounts.erase(std::remove_if(accounts.begin(), accounts.end(),
                                          [&](const migration::V1Account& kept) { return kept.name == fit->second; }),
                           accounts.end());
            continue;
        }
        exact.emplace(acc.name, acc.name);
        folded.emplace(fold, acc.name);
        accounts.push_back(std::move(acc));
    }
}

void read_ais(OpenRosterDecision& d, const migration::JsonValue& doc, std::vector<AiCand>& cands) {
    if (const migration::JsonValue* ver = doc.find("version")) {
        if (ver->is_int() && (ver->i == 1 || ver->i == 2)) {
            d.registry.ais_version = static_cast<int>(ver->i);
        } else {
            add_notice(d, "nexus-server: ais.json: \"version\" is set aside; the AIs are still read");
        }
    }
    read_ais_extras(d, doc);
    const migration::JsonValue* list = doc.find("ais");
    if (list == nullptr) {
        list = doc.find("friends");
        if (list != nullptr) d.registry.used_legacy_friends_key = true;
    }
    if (list == nullptr || !list->is_array()) {
        add_notice(d, "nexus-server: ais.json: \"ais\" is not an array and is set aside; no AIs are loaded from it");
        return;
    }
    std::map<std::string, std::string> seen_low;
    for (std::size_t i = 0; i < list->arr.size(); ++i) {
        AiCand c;
        const migration::JsonValue& item = list->arr[i];
        c.label = entry_label(item, i);
        if (i >= 256) {
            c.why = "past the 256 AI limit";
            cands.push_back(std::move(c));
            continue;
        }
        if (!fill_ai(item, d.registry.ais_version, c)) {
            cands.push_back(std::move(c));
            continue;
        }
        c.why = seat_why(c.ai.name);
        if (!c.why.empty()) {
            cands.push_back(std::move(c));
            continue;
        }
        const std::string low = bus::ascii_lower(c.ai.name);
        const auto [prior, fresh] = seen_low.emplace(low, c.ai.name);
        if (!fresh) {
            c.why = "duplicate of \"" + prior->second + "\"";
            cands.push_back(std::move(c));
            continue;
        }
        c.harness = harness_name(low);
        c.keep = true;
        c.why.clear();
        cands.push_back(std::move(c));
    }
}

void apply_harness_and_owner(std::vector<AiCand>& cands, const std::string& owner) {
    bool named_kept = false;
    for (const AiCand& c : cands) {
        if (c.keep && !c.harness) named_kept = true;
    }
    if (named_kept) {
        for (AiCand& c : cands) {
            if (c.keep && c.harness) {
                c.keep = false;
                c.why = "harness name in a mixed roster";
            }
        }
    }
    if (owner.empty()) return;
    const std::string owner_low = users::fold_seat_name(owner);
    for (AiCand& c : cands) {
        if (!c.keep) continue;
        if (users::fold_seat_name(c.ai.name) == owner_low) {
            c.keep = false;
            c.why = "name collides with owner \"" + owner + "\"";
        }
    }
}

void keep_links(OpenRosterDecision& d, std::vector<AiCand>& cands, const std::set<std::string>& kept_accounts) {
    for (AiCand& c : cands) {
        if (c.keep && c.ai.limit && d.keeps_out_unknown) {
            // Its wall would leave out a directory that a person wanted kept from it.
            c.keep = false;
            c.why = "\"limit_keeps_out\" is wrong, so its wall is not known";
        }
        if (!c.keep) {
            const std::string label = c.label.empty() ? c.ai.name : c.label;
            add_notice(d, "nexus-server: ais.json: the AI \"" + label + "\" is set aside (" + c.why +
                              "); the other AIs stay");
            continue;
        }
        if (c.nonbool_admin) {
            add_notice(d, "nexus-server: ais.json: the AI \"" + c.ai.name +
                              "\" has \"admin\" that is not a boolean; it is not admin");
        }
        if (c.ai.admin && c.ai.limit) {     // v1 refuses the two together; neither is guessed at, so it has less
            add_notice(d, "nexus-server: ais.json: the AI \"" + c.ai.name + "\" has both \"admin\" and \"limit\"; it is not admin");
            c.ai.admin = false;
        }
        std::vector<std::string> links;
        std::set<std::string> seen;
        for (const std::string& link : c.ai.accounts) {
            if (kept_accounts.find(link) == kept_accounts.end()) {
                add_notice(d, "nexus-server: ais.json: the AI \"" + c.ai.name + "\" is kept without account \"" +
                                  link + "\" (that account is set aside); the AI stays");
                continue;
            }
            if (!seen.insert(link).second) {
                add_notice(d, "nexus-server: ais.json: the AI \"" + c.ai.name + "\" links account \"" + link +
                                  "\" twice; the extra link is set aside");
                continue;
            }
            links.push_back(link);
        }
        c.ai.accounts = std::move(links);
        if (!c.ai.preferred.empty() && seen.find(c.ai.preferred) == seen.end()) c.ai.preferred.clear();
    }
}

}  // namespace

OpenRosterDecision decide_open_roster(std::string_view accounts_json, std::string_view ais_json,
                                      std::string_view os_owner) {
    OpenRosterDecision d;
    const auto broken = [](std::string_view text, const migration::Status& st) {
        return st.ok() ? std::string() : " (" + (text.empty() ? "it is empty or missing" : on_line(text, st.message)) + ")";
    };
    migration::JsonValue accounts_doc;
    migration::JsonValue ais_doc;
    bool accounts_object = false;
    bool ais_object = false;
    {
        const migration::Status st = migration::parse_json(accounts_json, accounts_doc, true);
        if (!st.ok() || !accounts_doc.is_object()) {
            add_notice(d, "nexus-server: accounts.json: the file is not a JSON object" + broken(accounts_json, st) +
                              " and is set aside; no accounts are loaded from it");
        } else {
            accounts_object = true;
            d.accounts_object = true;
        }
    }
    {
        const migration::Status st = migration::parse_json(ais_json, ais_doc, true);
        if (!st.ok() || !ais_doc.is_object()) {
            add_notice(d, "nexus-server: ais.json: the file is not a JSON object" + broken(ais_json, st) +
                              " and is set aside; no AIs are loaded from it");
        } else {
            ais_object = true;
            d.ais_object = true;
        }
    }

    read_top(d, accounts_object, accounts_doc, ais_object, ais_doc, os_owner);

    std::vector<migration::V1Account> accounts;
    if (accounts_object) read_accounts(d, accounts_doc, accounts);
    std::vector<AiCand> cands;
    if (ais_object) read_ais(d, ais_doc, cands);
    apply_harness_and_owner(cands, d.owner);

    std::set<std::string> kept_accounts;
    for (const migration::V1Account& a : accounts) kept_accounts.insert(a.name);
    keep_links(d, cands, kept_accounts);

    bool any_admin = false;
    for (const AiCand& c : cands) {
        if (c.keep && c.ai.admin) any_admin = true;
    }
    if (!any_admin) {
        d.notices.emplace_back(kNoAdmin);
    }

    d.registry.accounts = std::move(accounts);
    for (AiCand& c : cands) {
        if (!c.keep) continue;
        d.registry.ais.push_back(std::move(c.ai));
    }
    d.ok = true;
    return d;
}

OpenRosterDecision choose_open_roster(std::string_view accounts_json, std::string_view ais_json,
                                      const std::optional<RosterTexts>& last, std::string_view os_owner) {
    OpenRosterDecision now = decide_open_roster(accounts_json, ais_json, os_owner);
    if (!last || (last->accounts == accounts_json && last->ais == ais_json)) return now;
    OpenRosterDecision was = decide_open_roster(last->accounts, last->ais, os_owner);
    if (!was.accounts_object || !was.ais_object) return now;
    // One name in other letters is the same AI to the bus and to a disk that ignores case, and another to the vault: its key's
    // file would be written over, and what the key opens be lost with it.
    for (const auto& ai : now.registry.ais) {
        for (const auto& old : was.registry.ais) {
            if (ai.name != old.name && bus::ascii_lower(ai.name) == bus::ascii_lower(old.name))
                add_notice(now, "nexus-server: ais.json: the AI \"" + ai.name + "\" is the \"" + old.name +
                                    "\" of before in other letters, and an AI keeps its name");
        }
    }
    if (!now.incomplete) return now;
    // What was set aside before too is no new mistake: it does not hold up the rest of an edit.
    std::vector<std::string> wrong;
    for (const std::string& line : now.notices) {
        if (std::find(was.notices.begin(), was.notices.end(), line) == was.notices.end() && line != kNoAdmin)
            wrong.push_back(line);
    }
    if (wrong.empty()) return now;
    for (std::string& line : wrong) {
        // "... is set aside (why); the others stay": here nothing of the edit is taken, so only what is wrong is said.
        if (const auto tail = line.rfind("; "); tail != std::string::npos) line.erase(tail);
        for (const std::string_view aside : {" is set aside", " are set aside"}) {
            if (const auto at = line.find(aside); at != std::string::npos) line.replace(at, aside.size(), " cannot be used");
        }
    }
    wrong.push_back("nexus-server: so nothing of what ais.json and accounts.json say now is in use: the server goes on with the "
                    "AIs, accounts and admin of the last ones that were right. Mend what is named above and restart nexus.");
    was.notices.insert(was.notices.begin(), wrong.begin(), wrong.end());
    was.fell_back = true;
    return was;
}

// "<bytes of accounts.json>\n", then accounts.json, then ais.json: one file, so that the two are always of one moment.
std::string encode_last_roster(const RosterTexts& texts) {
    return std::to_string(texts.accounts.size()) + "\n" + texts.accounts + texts.ais;
}

std::optional<RosterTexts> decode_last_roster(std::string_view text) {
    std::size_t at = 0, bytes = 0;
    for (; at < text.size() && at < 10 && text[at] >= '0' && text[at] <= '9'; ++at)
        bytes = bytes * 10 + static_cast<std::size_t>(text[at] - '0');
    if (at == 0 || at >= text.size() || text[at] != '\n' || bytes > text.size() - at - 1) return std::nullopt;
    text.remove_prefix(at + 1);
    return RosterTexts{std::string(text.substr(0, bytes)), std::string(text.substr(bytes))};
}

}  // namespace nexus::app::engine
