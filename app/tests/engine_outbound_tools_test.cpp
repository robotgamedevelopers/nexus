// Unit tests of nexus_mail's wiring (app/engine/outbound_tools.h): v1's argument checks, the credentials file read as
// v1 read it, the account chosen by the real Starlark policy (scripts/policy/mail_credentials.star over v1's
// credentials_services.star) for the AI its connection names, and the plan that runs the mail sessions over the
// in-process fake backend (app/outbound/tests/fake_tls.h). No sockets, no real time; files only in this test's own
// working directory.
#include <atomic>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include <sys/stat.h>

#include "app/engine/outbound_tools.h"
#include "app/starlark/starlark.h"
#include "fake_tls.h"
#include "nexus/vault/format.h"
#include "nexus/vault/vault.h"
#include "nexus/vault/wrap.h"

namespace eng = nexus::app::engine;
namespace ob = nexus::app::outbound;
namespace broker = nexus::app::broker;
namespace sl = nexus::starlark;
namespace fs = std::filesystem;

namespace {

int g_failures = 0;
int g_checks = 0;
#define CHECK(expr)                                                                       \
    do {                                                                                  \
        ++g_checks;                                                                       \
        if (!(expr)) {                                                                    \
            ++g_failures;                                                                 \
            std::fprintf(stderr, "%s:%d: FAILED: %s\n", __FILE__, __LINE__, #expr);       \
        }                                                                                 \
    } while (0)
#define CHECK_MSG(expr, msg)                                                              \
    do {                                                                                  \
        ++g_checks;                                                                       \
        if (!(expr)) {                                                                    \
            ++g_failures;                                                                 \
            std::fprintf(stderr, "%s:%d: FAILED: %s\n    %s\n", __FILE__, __LINE__, #expr, \
                         std::string(msg).c_str());                                       \
        }                                                                                 \
    } while (0)

constexpr char kPassword[] = "mox-password-0123456789-abcdefghij";

std::string read_file(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

broker::JsonValue json(const std::string& text) {
    broker::JsonValue v;
    std::string why;
    broker::parse_json(text, v, why);
    return v;
}

broker::CallerContext caller(const std::string& ai) {
    broker::CallerContext c;
    c.ai_name = ai;
    c.owner = "owner";
    c.session_id = "s1";
    return c;
}

// The policy as the engine runs it: the two modules, loaded under their game-tree names.
struct Policy {
    sl::CapabilityHost caps;
    sl::StarlarkHost host{caps};
    bool loaded = false;
    std::string error;
    Policy() {
        const fs::path dir = fs::path(NEXUS_REPO_ROOT) / "scripts" / "policy";
        const auto res = host.load_modules({
            sl::ModuleSource{"scripts/policy/credentials_services.star", read_file(dir / "credentials_services.star")},
            sl::ModuleSource{"scripts/policy/mail_credentials.star", read_file(dir / "mail_credentials.star")},
        });
        loaded = res.ok;
        error = res.error;
    }
    eng::StarlarkCallFn fn() {
        return [this](const std::string& m, const std::string& f, const std::string& a, std::string& out,
                      std::string& why) {
            const auto r = host.call(m, f, a);
            out = r.result_json;
            why = r.error;
            return r.ok;
        };
    }
};

const char* kFile = R"({
  "mail": {
    "emma-box": {"address": "emma@mail.example", "secret": "MOX_EMMA", "host": "mail.example", "smtp_port": 465},
    "ada-box": {"address": "ada@mail.example", "secret": "MOX_ADA", "host": "127.0.0.1", "imap_port": 1143,
                "smtp_port": 1025, "tls": false}
  },
  "discord": {"emma-bot": {"bot": "emma", "secret": "DISCORD_EMMA"}},
  "bsky": {"emma-sky": {"handle": "emma.example.com", "secret": "BSKY_EMMA"}},
  "ais": {"emma": {"mail": "emma-box", "discord": "emma-bot", "bsky": "emma-sky"}, "ada": {"mail": "ada-box"}, "ivy": {}}
})";

// v1's argument checks and words. Catches an argument naming another AI or credential let through.
void test_arguments() {
    ob::MailRequest r;
    std::string why;
    CHECK(eng::parse_mail_arguments(json(R"({"action":"list","limit":5})"), r, why) && r.limit == 5);
    CHECK(!eng::parse_mail_arguments(json(R"({"action":"list","account":"ada"})"), r, why) &&
          why == ob::kMailCrossAiRefusal);
    CHECK(!eng::parse_mail_arguments(json(R"({"action":"list","ai":"ada"})"), r, why) && why == ob::kMailCrossAiRefusal);
    CHECK(!eng::parse_mail_arguments(json(R"({"action":"list","colour":"red"})"), r, why) &&
          why == "Unknown field \"colour\".");
    CHECK(!eng::parse_mail_arguments(json(R"({"action":"list","limit":2.5})"), r, why) &&
          why == "limit must be an integer from 1 to 50.");
    CHECK(!eng::parse_mail_arguments(json(R"({"action":"send","to":"bob@y.org"})"), r, why) &&
          why == "to must be an array of recipient email addresses.");
    CHECK(!eng::parse_mail_arguments(json(R"({"folder":"INBOX"})"), r, why) &&
          why == "action is required (list, read, send, or reply).");
    CHECK(!eng::parse_mail_arguments(json(R"([1])"), r, why) && why == "nexus_mail arguments must be a JSON object.");
    CHECK(eng::parse_mail_arguments(json(R"({"action":"read","uid":"7","folder":null})"), r, why) &&
          r.folder == "INBOX");
}

// The file as v1 read it: absent is no file; group-writable or another's refused; the text otherwise.
void test_credentials_file() {
    const fs::path dir = fs::current_path() / "creds";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    std::string text, why;
    bool present = true;
    CHECK(eng::read_credentials_file((dir / "none.json").string(), text, present, why) && !present);
    const fs::path p = dir / "credentials.json";
    std::ofstream(p) << kFile;
    ::chmod(p.c_str(), 0664);
    CHECK(!eng::read_credentials_file(p.string(), text, present, why) && why.find("only it can write") != std::string::npos);
    ::chmod(p.c_str(), 0600);
    CHECK(eng::read_credentials_file(p.string(), text, present, why) && present && text == kFile);
    fs::remove_all(dir, ec);
}

// The account: the calling AI's own, as the policy chooses it; v1's refusal words otherwise.
void test_resolve(Policy& policy) {
    CHECK_MSG(policy.loaded, policy.error);
    eng::OutboundTools tools;
    tools.starlark = policy.fn();
    ob::MailAccount a;
    std::string why;
    CHECK_MSG(eng::resolve_mail_account(tools, "emma", kFile, true, a, why), why);
    CHECK(a.seat == "emma" && a.address == "emma@mail.example" && a.host == "mail.example" && a.imap_port == 993 &&
          a.smtp_port == 465 && a.secret_name == "MOX_EMMA" && a.tls);
    CHECK_MSG(eng::resolve_mail_account(tools, "ada", kFile, true, a, why), why);
    CHECK(a.address == "ada@mail.example" && a.imap_port == 1143 && a.smtp_port == 1025 && !a.tls);
    CHECK(!eng::resolve_mail_account(tools, "ivy", kFile, true, a, why));
    CHECK_MSG(why.rfind("CREDENTIALS REFUSED: no Mox mailbox for ivy; ", 0) == 0, why);
    CHECK(!eng::resolve_mail_account(tools, "emma", "", false, a, why));
    CHECK(!eng::resolve_mail_account(tools, "emma", R"({"mail":{},"mail":{}})", true, a, why));
    CHECK_MSG(why.find("no key twice") != std::string::npos, why);
    CHECK(!eng::resolve_mail_account(tools, "emma", R"({"default":{"mail":"x"},"mail":{"x":{"address":"x@a.org",
          "secret":"MOX_X","host":"a.org"}}})", true, a, why));
    CHECK_MSG(why.find("default.mail is not allowed") != std::string::npos, why);
}

// The plan: refusals answer at once; a mailbox runs on the worker over the fake; the AI is the connection's.
void test_plan(Policy& policy) {
    const fs::path dir = fs::current_path() / "state";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir / "nexus-config");
    const fs::path p = dir / "nexus-config" / "credentials.json";
    std::ofstream(p) << kFile;
    ::chmod(p.c_str(), 0600);

    auto tools = std::make_shared<eng::OutboundTools>();
    tools->credentials_path = p.string();
    tools->starlark = policy.fn();
    auto backend = std::make_unique<fake::Backend>();
    fake::Backend& fake_backend = *backend;
    backend->script.response = "* OK hi\r\nA1 OK\r\nA2 OK\r\n* SEARCH\r\nA3 OK\r\n";
    auto secrets = std::make_unique<fake::Secrets>();
    secrets->name = "MOX_EMMA";
    secrets->value = kPassword;
    tools->mail = std::make_shared<const ob::MailClient>(
        *backend, secrets.get(), [] { return std::uint64_t{0}; },
        ob::MailEnv{[] { return std::int64_t{0}; }, [] { return std::string("t"); }});
    tools->backend = std::move(backend);
    tools->secrets = std::move(secrets);
    std::atomic<bool> cancel{false};

    CHECK(!eng::plan_outbound_tool(tools, caller("emma"), "nexus_ssh", json(R"({"action":"run"})")));

    auto plan = eng::plan_outbound_tool(tools, caller("emma"), "nexus_mail", json(R"({"action":"list"})"));
    CHECK(plan && plan->work && plan->timeout_ms > ob::kMailTimeoutMs);
    CHECK(plan->holds_descriptor);  // every call that opens a socket waits for a descriptor slot
    CHECK(fake_backend.connects == 0);  // nothing is dialled on the loop
    const broker::BrokerInfraResult r = plan->work(cancel);
    CHECK_MSG(r.ok && r.text == std::string(ob::kMailBanner) + "\n(no messages in INBOX)", r.text);
    CHECK(r.target == "emma@mail.example" && r.capability == "mail.list");
    CHECK(fake_backend.last_dial.host == "mail.example" && fake_backend.last_dial.port == 993);

    // nexus_discord, the same way: planned without a dial, on the connection's own bot; an AI without one is refused.
    {
        fake::Backend discord_backend;
        discord_backend.script.responses = {fake::ok_response(R"({"id":"1","bot":true})"), fake::ok_response("[]")};
        fake::Secrets token;
        token.name = "DISCORD_EMMA";
        token.value = kPassword;
        tools->discord = std::make_shared<const ob::DiscordClient>(discord_backend, &token, [] { return std::uint64_t{0}; });
        auto guilds = eng::plan_outbound_tool(tools, caller("emma"), "nexus_discord", json(R"({"action":"guilds"})"));
        CHECK(guilds && guilds->work && guilds->holds_descriptor && discord_backend.connects == 0);
        const broker::BrokerInfraResult g = guilds->work(cancel);
        CHECK_MSG(g.ok && g.text == "No guilds." && g.capability == "discord.guilds", g.text);
        CHECK(g.key_names == std::vector<std::string>{"DISCORD_EMMA"});
        CHECK(discord_backend.last_dial.host == "discord.com" && discord_backend.last_dial.port == 443);
        auto none = eng::plan_outbound_tool(tools, caller("ada"), "nexus_discord", json(R"({"action":"guilds"})"));
        const broker::BrokerInfraResult rn = none->work(cancel);
        CHECK_MSG(!rn.ok && rn.refused && rn.text.find("no Discord bot credential for ada") != std::string::npos, rn.text);
        auto as_other = eng::plan_outbound_tool(tools, caller("ada"), "nexus_discord", json(R"({"action":"guilds","ai":"emma"})"));
        CHECK(as_other->work(cancel).text == ob::kDiscordCrossAiRefusal);
        CHECK(discord_backend.connects == 2);
        tools->discord.reset();
    }

    // nexus_bsky, the same way.
    {
        fake::Backend sky;
        sky.script.responses = {fake::ok_response(R"({"accessJwt":"a.b.c","refreshJwt":"d.e.f","did":"did:plc:emma"})"),
                                fake::ok_response(R"({"feed":[]})")};
        fake::Secrets password;
        password.name = "BSKY_EMMA";
        password.value = kPassword;
        tools->bsky = std::make_shared<const ob::BskyClient>(sky, &password, [] { return std::uint64_t{0}; },
                                                             [] { return std::int64_t{0}; });
        auto feed = eng::plan_outbound_tool(tools, caller("emma"), "nexus_bsky", json(R"({"action":"timeline"})"));
        CHECK(feed && feed->work && feed->holds_descriptor && feed->timeout_ms > ob::kBskyTimeoutMs && sky.connects == 0);
        const broker::BrokerInfraResult t = feed->work(cancel);
        CHECK_MSG(t.ok && t.text == std::string(ob::kBskyBanner) + "\n(no timeline posts)", t.text);
        CHECK(t.capability == "bsky.timeline" && t.target == "emma.example.com" && sky.last_dial.host == "bsky.social");
        CHECK(t.key_names == std::vector<std::string>{"BSKY_EMMA"});
        auto none = eng::plan_outbound_tool(tools, caller("ada"), "nexus_bsky", json(R"({"action":"timeline"})"));
        const broker::BrokerInfraResult rn = none->work(cancel);
        CHECK_MSG(rn.refused && rn.text.find("no Bluesky credential for ada") != std::string::npos, rn.text);
        auto as_other = eng::plan_outbound_tool(tools, caller("ada"), "nexus_bsky", json(R"({"action":"timeline","handle":"emma"})"));
        CHECK(as_other->work(cancel).text == ob::kBskyCrossAiRefusal);
        CHECK(sky.connects == 2);
        tools->bsky.reset();
    }

    // Naming another AI's mailbox in the arguments is refused; the connection's AI is the only one.
    auto other = eng::plan_outbound_tool(tools, caller("emma"), "nexus_mail", json(R"({"action":"list","mailbox":"ada"})"));
    const broker::BrokerInfraResult ro = other->work(cancel);
    CHECK(!ro.ok && ro.refused && ro.text == ob::kMailCrossAiRefusal);
    auto ivy = eng::plan_outbound_tool(tools, caller("ivy"), "nexus_mail", json(R"({"action":"list"})"));
    const broker::BrokerInfraResult ri = ivy->work(cancel);
    CHECK_MSG(!ri.ok && ri.refused && ri.text.rfind("CREDENTIALS REFUSED: no Mox mailbox for ivy; ", 0) == 0, ri.text);

    // No TLS library: the call ends in v1's words for a server that cannot run mail, with the reason.
    auto bare = std::make_shared<eng::OutboundTools>();
    bare->credentials_path = p.string();
    bare->starlark = policy.fn();
    bare->no_backend_why = "no TLS library is linked into this build";
    auto none = eng::plan_outbound_tool(bare, caller("emma"), "nexus_mail", json(R"({"action":"list"})"));
    const broker::BrokerInfraResult rn = none->work(cancel);
    CHECK_MSG(!rn.ok && !rn.refused && rn.text == "This nexus server cannot run Mox email commands (no TLS library "
                                                 "is linked into this build).",
              rn.text);

    // A broken file refuses whole, before anything runs.
    std::ofstream(p, std::ios::trunc) << "{not json";
    auto broken = eng::plan_outbound_tool(tools, caller("emma"), "nexus_mail", json(R"({"action":"list"})"));
    CHECK(broken->work(cancel).text.rfind("CREDENTIALS REFUSED: ", 0) == 0);
    fs::remove_all(dir, ec);
}

// nexus_mail from the calling AI's connection to the login on the wire, with its password leased from the vault as the
// engine keeps it: seat keys wrapped, a _MAS key of the configured owner. Catches a lease that opens the vault without
// the engine's wrapping-key store or owner, which refuses every mail call once the server wraps its seat keys.
void test_mail_from_the_wrapped_vault(Policy& policy) {
    namespace v = nexus::app::vault;
    const fs::path base = fs::current_path() / "outbound-wrapped";
    std::error_code ec;
    fs::remove_all(base, ec);
    fs::create_directories(base / "state" / "nexus-config", ec);
    const fs::path p = base / "state" / "nexus-config" / "credentials.json";
    std::ofstream(p) << kFile;
    ::chmod(p.c_str(), 0600);
    const auto keys = std::make_shared<v::FileWrapKeyStore>((base / "wrap").string());
    {
        v::VaultStore store((base / "state" / "vault").string(), keys, "made-up-owner");
        v::PqIdentity id;
        CHECK(store.load().ok() && store.wraps_seat_keys());
        CHECK(store.create_seat_identity("emma", "emma", v::Owner{"made-up-owner"}, id).ok());
        CHECK(store.mint_identity_keys("emma", id).ok());
        CHECK(store.accept_secret("emma", "MOX_EMMA", v::SecretBytes(std::string_view(kPassword)), id).ok());
    }
    struct Ran {
        broker::BrokerInfraResult r;
        std::string sent;
    };
    // The tools as the engine makes them; only the TLS library is the fake.
    const auto mail = [&](std::shared_ptr<v::WrapKeyStore> wrap, const std::string& owner) {
        const auto tools = eng::make_outbound_tools((base / "state").string(), std::move(wrap), owner, policy.fn());
        tools->mail.reset();
        auto backend = std::make_unique<fake::Backend>();
        fake::Backend& wire = *backend;
        backend->script.response = "* OK hi\r\nA1 OK\r\nA2 OK\r\n* SEARCH\r\nA3 OK\r\n";
        tools->backend = std::move(backend);
        tools->mail = std::make_shared<const ob::MailClient>(
            *tools->backend, tools->secrets.get(), [] { return std::uint64_t{0}; },
            ob::MailEnv{[] { return std::int64_t{0}; }, [] { return std::string("t"); }});
        std::atomic<bool> cancel{false};
        auto plan = eng::plan_outbound_tool(tools, caller("emma"), "nexus_mail", json(R"({"action":"list"})"));
        CHECK(plan && plan->work);
        Ran out{plan->work(cancel), {}};
        out.sent = wire.sent.str();
        return out;
    };
    const Ran ok = mail(keys, "made-up-owner");
    CHECK_MSG(ok.r.ok && ok.r.text == std::string(ob::kMailBanner) + "\n(no messages in INBOX)", ok.r.text);
    CHECK(ok.sent.find(kPassword) != std::string::npos);
    CHECK(ok.r.text.find(kPassword) == std::string::npos);
    for (const Ran& no : {mail(nullptr, "made-up-owner"), mail(keys, "")}) {
        CHECK_MSG(!no.r.ok && no.r.text.find("unavailable") != std::string::npos, no.r.text);
        CHECK(no.sent.find(kPassword) == std::string::npos && no.r.text.find(kPassword) == std::string::npos);
    }
    fs::remove_all(base, ec);
}

}  // namespace

int main() {
    Policy policy;
    test_arguments();
    test_credentials_file();
    test_resolve(policy);
    test_plan(policy);
    test_mail_from_the_wrapped_vault(policy);
    std::printf("engine_outbound_tools_test: %d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
