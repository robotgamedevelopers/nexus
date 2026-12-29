#include "importer_domain.h"

#include "v1_json.h"

#include <optional>

#if !defined(_WIN32)
#include <pwd.h>
#include <unistd.h>
#endif

namespace nexus::app::migration {

namespace {

constexpr std::string_view kMasOrg = "mas-bandwidth";

std::string lowered(std::string s) {
    for (char& c : s) c = c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    return s;
}

// app/engine/engine.cpp roster_name_unsafe.
bool unsafe(const std::string& name) {
    return name.empty() || name.find('/') != std::string::npos || name.find('\\') != std::string::npos ||
           name.find("..") != std::string::npos;
}

std::string this_login() {
#if defined(_WIN32)
    return {};
#else
    const struct passwd* pw = ::getpwuid(::geteuid());
    return pw != nullptr && pw->pw_name != nullptr ? std::string(pw->pw_name) : std::string();
#endif
}

std::string json_text(const std::string& s) {
    JsonValue v;
    v.kind = JsonValue::Kind::String;
    v.s = s;
    return encode_json_canonical(v);
}

// The "repos" grants of one entry of credentials.json: whether there are any, and whether one names a repository of the
// organisation's ("mas-bandwidth/nexus", "mas-bandwidth/*").
void look_at(const JsonValue* entry, bool& any, bool& mas) {
    const JsonValue* repos = entry == nullptr ? nullptr : entry->find("repos");
    if (repos == nullptr) return;
    for (const auto& [repo, level] : repos->obj) {
        any = true;
        mas = mas || lowered(repo.substr(0, kMasOrg.size() + 1)) == std::string(kMasOrg) + "/";
    }
}

}  // namespace

Status read_v2_domain(V1Source& v1, V2Domain& out) {
    out = V2Domain{};
    std::string text[2];
    JsonValue doc[2];
    for (int i = 0; i < 2; ++i) {
        const std::string rel = i == 0 ? "nexus-config/accounts.json" : "nexus-config/ais.json";
        bool exists = false;
        if (const Status st = v1.read_file(rel, text[i], exists); !st.ok()) return st;
        if (exists && !parse_json(text[i], doc[i]).ok()) return Status::Refused("import: roster: " + rel + " does not parse");
    }
    if (!doc[0].is_object()) return Status::Ok();
    // As the engine: accounts.json's key when it is there, whatever it says, else ais.json's.
    Status bad = Status::Ok();
    const auto key = [&](const char* name) -> std::optional<std::string> {
        for (const JsonValue& d : doc) {
            const JsonValue* v = d.find(name);
            if (v == nullptr) continue;
            if (!v->is_string()) {
                bad = Status::Refused(std::string("import: roster: \"") + name + "\" must be a string");
                return std::nullopt;
            }
            return v->s;
        }
        return std::nullopt;
    };
    const auto owner = key("owner"), org = key("workspace_org"), holder = key("mas_owner");
    if (!bad.ok()) return bad;
    out.owner = owner && !owner->empty() ? *owner : this_login();
    if (unsafe(out.owner)) return Status::Refused("import: roster: v2 refuses the owner \"" + out.owner + "\"");

    const std::string& told_org = v1.workspace_org();
    const std::string& told_holder = v1.mas_owner();
    if (org && !told_org.empty() && told_org != *org) {
        return Status::Refused("import: --workspace-org " + told_org + ", but v1's roster has workspace_org \"" + *org + "\"");
    }
    if (!told_org.empty() && unsafe(told_org)) return Status::Refused("import: --workspace-org \"" + told_org + "\" is no name");
    if (!told_holder.empty() && lowered(told_holder) != lowered(holder ? *holder : out.owner)) {
        return Status::Refused("import: --mas-owner " + told_holder + (holder ? ", but v1's roster has mas_owner \"" + *holder + "\""
                                                                              : ", but this server's owner is " + out.owner +
                                                                                    ", and v2 lets nobody else hold the domain"),
                               "leave --mas-owner out: the owner is taken");
    }

    std::string credentials;
    bool exists = false, grants = false, mas = false;
    if (const Status st = v1.read_file("nexus-config/credentials.json", credentials, exists); !st.ok()) return st;
    JsonValue given;
    if (exists && parse_json(credentials, given).ok()) {
        look_at(given.find("default"), grants, mas);
        if (const JsonValue* ais = given.find("ais")) {
            for (const auto& [ai, entry] : ais->obj) look_at(&entry, grants, mas);
        }
    }
    if (grants) {
        out.notices.push_back("credentials.json has \"repos\" grants: they limit nobody. v2 reads only the GitHub secret's name from "
                              "that file, as v1's own nexus_github did");
    }

    const std::string works_for = org ? *org : !told_org.empty() ? told_org : mas || !told_holder.empty() || holder ? std::string(kMasOrg) : "";
    if (!org && !works_for.empty()) out.added += "\"workspace_org\":" + json_text(works_for) + ",";
    if (holder) {
        out.mas_owner = *holder;
    } else if (works_for == kMasOrg) {
        out.mas_owner = out.owner;
        out.added += "\"mas_owner\":" + json_text(out.owner) + ",";
    }
    if (!out.added.empty()) {
        // What v2 will read must read: a name that is not text would cost the whole roster.
        std::string whole = text[0];
        whole.insert(whole.find('{') + 1, out.added);
        JsonValue again;
        if (!parse_json(whole, again, /*reject_duplicate_keys=*/true).ok()) {
            return Status::Refused("import: roster: accounts.json with the server's owner and organisation in it does not read as JSON");
        }
    }
    const bool held = works_for == kMasOrg && !out.mas_owner.empty() && lowered(out.mas_owner) == lowered(out.owner);
    if (!held) {
        std::string why = "nothing in v1 says that this server works there. If it does, import again with --workspace-org mas-bandwidth";
        if (org && *org != kMasOrg) why = "v1's roster has workspace_org \"" + *org + "\"";
        else if (holder && works_for == kMasOrg) why = "v1's roster has mas_owner \"" + *holder + "\", and this server's owner is " + out.owner;
        out.notices.push_back("NO mas-bandwidth: v2 will refuse every AI on the mas-bandwidth repositories and machines, for " + why);
    } else if (!out.added.empty()) {
        out.notices.push_back("this server works for mas-bandwidth, held by its owner, " + out.owner + ": written into v2's "
                              "accounts.json, where v2 looks for it (workspace_org, mas_owner). As on v1, every AI of the server may "
                              "work there");
    }
    return Status::Ok();
}

}  // namespace nexus::app::migration
