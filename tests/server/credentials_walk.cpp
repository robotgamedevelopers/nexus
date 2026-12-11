// The credential choice (policy/rules/server/credentials.star, called as the server calls it: decideCredential in
// src/server/credentials.h) driven by a seeded random walk over the configurations of models/Credentials.tla, each
// step recorded as CredentialsTraceData.tla for CredentialsTrace.tla, under which TLC checks that it is a behaviour of
// Credentials.tla. The packaged server rules, run by the policy host in this process; no time, sockets or files but
// the trace and, beside it, the policy bundle the walk asks (the packaged rules with a config.json whose git_hosts
// names the model's second git host: tests/server/git_hosts_bundle.h).
//
//   credentials_walk <seed> <steps> <out.tla> [--faulty-personal | --faulty-default-first | --faulty-no-grant |
//                                               --faulty-git-default | --faulty-git-any-host]
//
// The seam: the walk holds the configuration as the model does (two AIs, "a" and the admin "r"; logins l1, l2;
// identities i1 for h1 and i2 for h1, h2 and h3; one repository o/p), edits one field at a time, writes it out as
// credentials.json text, and at each call asks the real decision on that text. The outcome and the credential in each
// record are the policy's. The model's hosts are the code's this way: h1 is github.com (the model's GitHub), h2 a
// second git host on the closed list (config.json git_hosts), h3 a host on no git list; every identity logs in as git.
// A fault is planted in the walk's use of the decision, as a server that broke a rule would: personal (a refusal for
// want of a credential runs on the person's own login), default-first (the AI's own login hidden while a default
// exists), no-grant (every AI asked as the admin), git-default (a git call toward the second host that is refused for
// want of an identity runs on the default's), git-any-host (a git call toward a host that is not on the list is asked
// as if it were the second host). The trace check must reject each.

#include "git_hosts_bundle.h"
#include "policy/host.h"
#include "server/credentials.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <optional>
#include <random>
#include <string>
#include <vector>

namespace {

using Hosts = std::optional<std::vector<std::string>>; // nullopt: not set at this level

const std::vector<std::string> kAIs = {"a", "r"};
const std::string kAdmin = "r";
const std::vector<std::string> kLogins = {"l1", "l2"};
const std::vector<std::string> kIdents = {"i1", "i2"};
const std::map<std::string, std::vector<std::string>> kIdentHosts = {{"i1", {"h1"}}, {"i2", {"h1", "h2", "h3"}}};
const std::vector<std::string> kHosts = {"h1", "h2", "h3"};
// The model's hosts as the code names them: h1 is github.com (GitHub), h2 the second git host of the walk's
// config.json, h3 a host on no git list.
const std::string kSecondGitHost = "h2";
const char* const kGitHosts = R"({"h2": {"user": "git", "port": 22, "host_key": "h2"}})";
std::string code(const std::string& h) { return h == "h1" ? std::string(nexus::server::kGitHubHost) : h; }
std::vector<std::string> code(std::vector<std::string> hs) {
    for (auto& h : hs) h = code(h);
    return hs;
}
const std::vector<std::string> kLevels = {"none", "read", "write"};
// The host grants the model's instance has: {}, {h1}, {h1, h2}.
const std::vector<std::vector<std::string>> kHostGrants = {{}, {"h1"}, {"h1", "h2"}};
const std::string kNone = "none";
const std::string kUnset = "unset";
const std::string kRepo = "o/p"; // the model's repository "p"

struct State {
    std::map<std::string, std::string> own, ownSSH, ownRepos;
    std::map<std::string, Hosts> ownHosts;
    std::string dflt = kNone, dfltSSH = kNone, dfltRepos = kUnset;
    Hosts dfltHosts;
};

struct Record {
    std::string op, ai, target, val, host = "none"; // host: a git call's
    bool write = false;
    std::string outcome, cred;
    std::vector<std::string> hosts;
    State s;
};

std::string q(const std::string& v) { return "\"" + v + "\""; }

std::string jsonList(const std::vector<std::string>& xs) {
    std::string out = "[";
    for (std::size_t i = 0; i < xs.size(); ++i) out += (i ? "," : "") + q(xs[i]);
    return out + "]";
}

std::string upper(std::string s) {
    for (auto& c : s) c = static_cast<char>(c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c);
    return s;
}

std::string entry(const std::string& login, const std::string& ident, const std::string& repos, const Hosts& hs) {
    std::vector<std::string> fields;
    if (login != kNone) fields.push_back("\"github\":" + q(login));
    if (ident != kNone) fields.push_back("\"ssh\":" + jsonList({ident}));
    if (repos == kNone) fields.push_back("\"repos\":{}"); // set, to nothing
    else if (repos != kUnset) fields.push_back("\"repos\":{" + q(kRepo) + ":" + q(repos) + "}");
    if (hs) fields.push_back("\"hosts\":" + jsonList(code(*hs)));
    std::string out = "{";
    for (std::size_t i = 0; i < fields.size(); ++i) out += (i ? "," : "") + fields[i];
    return out + "}";
}

// The configuration as credentials.json text.
std::string json(const State& s) {
    std::string out = "{\"logins\":{";
    for (std::size_t i = 0; i < kLogins.size(); ++i)
        out += (i ? "," : "") + q(kLogins[i]) + ":{\"account\":" + q(kLogins[i]) + ",\"secret\":" +
            q(upper(kLogins[i]) + "_TOKEN") + "}";
    out += "},\"identities\":{";
    bool first = true;
    for (const auto& [n, h] : kIdentHosts) {
        out += (first ? "" : ",") + q(n) + ":{\"secret\":" + q(upper(n) + "_KEY") + ",\"user\":\"git\",\"hosts\":" +
            jsonList(code(h)) + "}";
        first = false;
    }
    out += "},\"default\":" + entry(s.dflt, s.dfltSSH, s.dfltRepos, s.dfltHosts) + ",\"ais\":{";
    for (std::size_t i = 0; i < kAIs.size(); ++i) {
        const auto& ai = kAIs[i];
        const auto h = s.ownHosts.find(ai);
        out += (i ? "," : "") + q(ai) + ":" +
            entry(s.own.at(ai), s.ownSSH.at(ai), s.ownRepos.at(ai), h == s.ownHosts.end() ? Hosts{} : h->second);
    }
    return out + "}}";
}

nexus::policy::Host* host = nullptr;
std::string bundle; // the walk's policy bundle: the packaged rules, and kGitHosts

// One decision on the configuration s, made by the real policy on credentials.json text, as faulty uses it.
Record call(const State& s, const std::string& op, const std::string& ai, const std::string& target, bool write,
    const std::string& faulty) {
    Record rec;
    rec.op = op;
    rec.ai = ai;
    rec.target = target;
    rec.write = write;
    State asked = s;
    if (faulty == "default-first" && s.dflt != kNone) asked.own[ai] = kNone;
    const bool admin = ai == kAdmin || faulty == "no-grant";
    nexus::server::CredentialAsk ask{op, ai, admin, op == "github" ? kRepo : code(target), write};
    if (op == "git") {
        // target is the git host; the repository is the model's one.
        rec.host = target;
        ask.target = kRepo;
        ask.host = code(faulty == "git-any-host" && target == "h3" ? kSecondGitHost : target);
    }
    const auto a = nexus::server::decideCredential(*host, bundle, ask, json(asked), true);
    if (op == "github" || op == "git") rec.target = "p";
    if (a.ran()) {
        rec.outcome = "ran";
        rec.cred = a.name;
    } else if (a.outcome == "refused-grant" || a.outcome == "refused-credential") {
        rec.outcome = a.outcome;
        rec.cred = kNone;
        if (faulty == "personal" && a.outcome == "refused-credential" && op != "git") {
            rec.outcome = "ran";
            rec.cred = "personal";
        }
        if (faulty == "git-default" && op == "git" && a.outcome == "refused-credential" && target == kSecondGitHost &&
            s.dfltSSH != kNone) {
            rec.outcome = "ran";
            rec.cred = s.dfltSSH;
        }
    } else if (op == "git" && a.outcome == "refused-host") {
        rec.outcome = a.outcome;
        rec.cred = kNone;
    } else {
        std::fprintf(stderr, "credentials_walk: the walk wrote a file the policy refuses: %s\n%s\n", a.why.c_str(),
            json(asked).c_str());
        std::exit(1);
    }
    return rec;
}

std::string set(std::vector<std::string> xs) {
    std::sort(xs.begin(), xs.end());
    std::string out = "{";
    for (std::size_t i = 0; i < xs.size(); ++i) out += (i ? ", " : "") + q(xs[i]);
    return out + "}";
}

std::string fun(const std::map<std::string, std::string>& m) {
    std::string out = "(";
    for (std::size_t i = 0; i < kAIs.size(); ++i) out += (i ? " @@ " : "") + q(kAIs[i]) + " :> " + q(m.at(kAIs[i]));
    return out + ")";
}

std::string repoGrant(const std::string& level) {
    return level == kUnset ? std::string("Unset") : "(\"p\" :> " + q(level) + ")";
}

std::string hostGrant(const Hosts& hs) { return hs ? set(*hs) : std::string("Unset"); }

std::string row(const Record& rec) {
    const State& s = rec.s;
    std::string repos, hostsOf;
    for (std::size_t i = 0; i < kAIs.size(); ++i) {
        const auto& ai = kAIs[i];
        const auto h = s.ownHosts.find(ai);
        repos += (i ? " @@ " : "") + q(ai) + " :> " + repoGrant(s.ownRepos.at(ai));
        hostsOf += (i ? " @@ " : "") + q(ai) + " :> " + hostGrant(h == s.ownHosts.end() ? Hosts{} : h->second);
    }
    std::string val = q(rec.val);
    const auto ends = [&](const char* suffix) {
        const std::size_t n = std::strlen(suffix);
        return rec.op.size() >= n && rec.op.compare(rec.op.size() - n, n, suffix) == 0;
    };
    if (ends("-repos")) val = repoGrant(rec.val);
    if (ends("-hosts")) val = rec.val == kUnset ? std::string("Unset") : set(rec.hosts);
    return "[op |-> " + q(rec.op) + ", ai |-> " + q(rec.ai) + ", host |-> " + q(rec.host) + ", target |-> " +
        q(rec.target) + ", write |-> " +
        (rec.write ? "TRUE" : "FALSE") + ", val |-> " + val + ", outcome |-> " + q(rec.outcome) + ", cred |-> " +
        q(rec.cred) + ", own |-> " + fun(s.own) + ", dflt |-> " + q(s.dflt) + ", ownSSH |-> " + fun(s.ownSSH) +
        ", dfltSSH |-> " + q(s.dfltSSH) + ", ownRepos |-> (" + repos + "), dfltRepos |-> " + repoGrant(s.dfltRepos) +
        ", ownHosts |-> (" + hostsOf + "), dfltHosts |-> " + hostGrant(s.dfltHosts) + "]";
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: credentials_walk <seed> <steps> <out.tla> "
                             "[--faulty-personal|--faulty-default-first|--faulty-no-grant|--faulty-git-default|"
                             "--faulty-git-any-host]\n");
        return 2;
    }
    std::string faulty;
    for (int i = 4; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--faulty-personal" || a == "--faulty-default-first" || a == "--faulty-no-grant" ||
            a == "--faulty-git-default" || a == "--faulty-git-any-host") {
            faulty = a.substr(std::strlen("--faulty-"));
        } else {
            std::fprintf(stderr, "credentials_walk: unknown argument %s\n", a.c_str());
            return 2;
        }
    }
    std::mt19937 rng(static_cast<unsigned>(std::stoul(argv[1])));
    const std::size_t steps = std::stoul(argv[2]);
    nexus::policy::Host h("server");
    host = &h;
    bundle = std::string(argv[3]) + ".bundle.json";
    if (const auto bad = nexus::test::writeGitHostsBundle(NEXUS_POLICY_RULES, bundle, kGitHosts); !bad.empty()) {
        std::fprintf(stderr, "credentials_walk: %s\n", bad.c_str());
        return 1;
    }
    const auto pick = [&](const std::vector<std::string>& xs) {
        return xs[std::uniform_int_distribution<std::size_t>(0, xs.size() - 1)(rng)];
    };
    const auto below = [&](int n) { return std::uniform_int_distribution<int>(0, n - 1)(rng); };
    const auto with = [](std::string first, const std::vector<std::string>& rest) {
        std::vector<std::string> out{std::move(first)};
        out.insert(out.end(), rest.begin(), rest.end());
        return out;
    };

    State s;
    for (const auto& ai : kAIs) {
        s.own[ai] = kNone;
        s.ownSSH[ai] = kNone;
        s.ownRepos[ai] = kUnset;
    }
    std::vector<Record> records;
    std::map<std::string, int> counts;
    while (records.size() < steps) {
        Record rec;
        const int k = below(15);
        if (k < 3) {
            rec = call(s, "github", pick(kAIs), kRepo, below(2) == 0, faulty);
        } else if (k < 5) {
            rec = call(s, "ssh", pick(kAIs), pick(kHosts), false, faulty);
        } else if (k < 8) {
            rec = call(s, "git", pick(kAIs), pick(kHosts), below(2) == 0, faulty);
        } else {
            const std::string ai = pick(kAIs);
            rec.ai = ai;
            const int e = below(8);
            switch (e) {
            case 0: rec.op = "edit-own"; rec.val = pick(with(kNone, kLogins)); s.own[ai] = rec.val; break;
            case 1: rec.op = "edit-default"; rec.val = pick(with(kNone, kLogins)); s.dflt = rec.val; break;
            case 2: rec.op = "edit-own-ssh"; rec.val = pick(with(kNone, kIdents)); s.ownSSH[ai] = rec.val; break;
            case 3: rec.op = "edit-default-ssh"; rec.val = pick(with(kNone, kIdents)); s.dfltSSH = rec.val; break;
            case 4: rec.op = "edit-own-repos"; rec.val = pick(with(kUnset, kLevels)); s.ownRepos[ai] = rec.val; break;
            case 5: rec.op = "edit-default-repos"; rec.val = pick(with(kUnset, kLevels)); s.dfltRepos = rec.val; break;
            case 6:
            case 7: {
                const bool isOwn = e == 6;
                rec.op = isOwn ? "edit-own-hosts" : "edit-default-hosts";
                const int g = below(static_cast<int>(kHostGrants.size()) + 1);
                Hosts grant;
                if (g == static_cast<int>(kHostGrants.size())) {
                    rec.val = kUnset;
                } else {
                    rec.hosts = kHostGrants[static_cast<std::size_t>(g)];
                    grant = rec.hosts;
                }
                if (isOwn) {
                    if (grant) s.ownHosts[ai] = grant;
                    else s.ownHosts.erase(ai);
                } else {
                    s.dfltHosts = grant;
                }
                break;
            }
            }
        }
        rec.s = s;
        ++counts[rec.op];
        if (rec.op == "github" || rec.op == "ssh" || rec.op == "git") ++counts[rec.op + " " + rec.outcome];
        records.push_back(std::move(rec));
    }
    std::ofstream out(argv[3]);
    out << "------------------------- MODULE CredentialsTraceData -------------------------\n"
           "\\* Written by tests/server/credentials_walk: a trace of the server's credential decisions\n"
           "\\* (policy/rules/server/credentials.star through decideCredential) over edits of credentials.json, for\n"
           "\\* CredentialsTrace.tla.\n"
           "EXTENDS TLC\n"
           "CONSTANT Unset \\* the model's Unset, a model value (CredentialsTrace.cfg)\n"
           "Trace == <<\n    ";
    for (std::size_t i = 0; i < records.size(); ++i) out << (i ? ",\n    " : "") << row(records[i]);
    out << "\n>>\n=============================================================================\n";
    out.close();
    std::remove(bundle.c_str());
    if (!out) {
        std::fprintf(stderr, "credentials_walk: cannot write %s\n", argv[3]);
        return 1;
    }
    std::printf("{\"records\":%zu,\"faulty\":\"%s\"", records.size(), faulty.c_str());
    for (const auto& [op, n] : counts) std::printf(",\"%s\":%d", op.c_str(), n);
    std::printf("}\n");
    return 0;
}
