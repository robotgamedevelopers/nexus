// nexus_ssh action login (app/broker/ssh_login.h): v1.0.80's drivers/rpc/test_ssh_login.py and policy/test_policy.py
// (c7c0f4807), ported. No clock, socket or network: ssh is a recording runner, "this machine" is a fake, and every
// file is made under this test's own directory.
#include "app/broker/json.h"
#include "app/broker/mcp_server.h"
#include "app/broker/policy.h"
#include "app/broker/ssh_github.h"
#include "app/broker/ssh_login.h"
#include "tests/check.h"

#include <climits>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>
#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace {

using namespace nexus::app::broker;
namespace fs = std::filesystem;

const char* kWeb = "web.example.ts.net";
const char* kVg = "vg.example.ts.net";

JsonValue parsed(const std::string& text) {
    JsonValue v;
    std::string why;
    CHECK(parse_json(text, v, why));
    return v;
}

SshLoginEntry entry(std::string name = "web", std::string user = "web-deploy", std::string host = kWeb,
                    std::vector<std::string> ais = {"stella"}, bool enabled = true) {
    SshLoginEntry e;
    e.name = std::move(name);
    e.host = host;
    e.host_key = std::move(host);
    e.user = std::move(user);
    e.enabled = enabled;
    e.ais = std::move(ais);
    return e;
}

CallerContext caller(std::string ai, bool admin = false) {
    CallerContext c;
    c.ai_name = std::move(ai);
    c.owner = "owner";
    c.workspace_org = "robotgamedevelopers";
    c.session_id = "s-1";
    c.is_admin = admin;
    return c;
}

bool contains(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

// v1 policy/test_policy.py: the list is read strictly, as git_hosts is.
void test_the_list_reads_whole_and_strictly() {
    std::vector<SshLoginEntry> out;
    std::string why;
    const std::string good = std::string(R"({"git_hosts":{},"ssh_logins":{)") +
                             R"("web":{"host":"web.example.ts.net","host_key":"web.example.ts.net","user":"web-deploy",)" +
                             R"("port":2222,"enabled":true,"ais":["stella","emma"]},)" +
                             R"("a-vg":{"host":"vg.example.ts.net","host_key":"vg.example.ts.net","user":"vg-deploy"}}})";
    CHECK(parse_ssh_logins(parsed(good), "person", out, why));
    CHECK(out.size() == 2);
    if (out.size() == 2) {
        CHECK(out[0].name == "a-vg" && out[0].port == 22 && !out[0].enabled && out[0].ais.empty());
        CHECK(out[1].name == "web" && out[1].port == 2222 && out[1].enabled && out[1].user == "web-deploy");
        CHECK((out[1].ais == std::vector<std::string>{"stella", "emma"}));
    }
    CHECK(parse_ssh_logins(parsed(R"({"git_hosts":{}})"), "person", out, why) && out.empty());

    const std::string base = R"("host":"web.example.ts.net","host_key":"web.example.ts.net")";
    const std::map<std::string, std::string> bad = {
        {"not an object", R"({"ssh_logins":[]})"},
        {"a name that is no name", R"({"ssh_logins":{"Web":{)" + base + R"(,"user":"web-deploy"}}})"},
        {"an entry that is no object", R"({"ssh_logins":{"web":"x"}})"},
        {"a key field", R"({"ssh_logins":{"web":{)" + base + R"(,"user":"web-deploy","key":"/x"}}})"},
        {"an aliases field", R"({"ssh_logins":{"web":{)" + base + R"(,"user":"web-deploy","aliases":[]}}})"},
        {"a host as an option",
         R"({"ssh_logins":{"web":{"host":"-oProxyCommand=x","host_key":"web","user":"web-deploy"}}})"},
        {"a host with ..", R"({"ssh_logins":{"web":{"host":"a..b","host_key":"web","user":"web-deploy"}}})"},
        {"no host_key", R"({"ssh_logins":{"web":{"host":"web","user":"web-deploy"}}})"},
        {"a user that is no login", R"({"ssh_logins":{"web":{)" + base + R"(,"user":"Web Deploy"}}})"},
        {"root", R"({"ssh_logins":{"web":{)" + base + R"(,"user":"root"}}})"},
        {"nova", R"({"ssh_logins":{"web":{)" + base + R"(,"user":"nova"}}})"},
        {"the server's own login", R"({"ssh_logins":{"web":{)" + base + R"(,"user":"person"}}})"},
        {"a port as text", R"({"ssh_logins":{"web":{)" + base + R"(,"user":"web-deploy","port":"22"}}})"},
        {"a port out of range", R"({"ssh_logins":{"web":{)" + base + R"(,"user":"web-deploy","port":70000}}})"},
        {"enabled as text", R"({"ssh_logins":{"web":{)" + base + R"(,"user":"web-deploy","enabled":"yes"}}})"},
        {"an AI twice", R"({"ssh_logins":{"web":{)" + base + R"(,"user":"web-deploy","ais":["stella","stella"]}}})"},
        {"an AI with ..", R"({"ssh_logins":{"web":{)" + base + R"(,"user":"web-deploy","ais":["a..b"]}}})"},
        {"a login twice", R"({"ssh_logins":{"web":{)" + base + R"(,"user":"web-deploy"},"web":{)" + base +
                              R"(,"user":"web-deploy"}}})"},
    };
    for (const auto& [what, text] : bad) {
        why.clear();
        out = {entry()};
        const bool ok = parse_ssh_logins(parsed(text), "person", out, why);
        check::report(!ok && out.empty() && contains(why, "config.json: ssh_logins"), what.c_str(), __FILE__, __LINE__,
                      why);
    }
}

// v1 OwnLogins: a caller keeps only its own routes; the admin, unwalled in v1, has none.
void test_a_caller_uses_only_its_own_enabled_routes() {
    const std::vector<SshLoginEntry> all = {entry(), entry("virtualgo", "vg-deploy", kVg),
                                            entry("mail", "mail-deploy", "mail.example", {"emma"}),
                                            entry("off", "off-deploy", "off.example", {"stella"}, false)};
    const auto stella = own_ssh_logins(all, caller("stella"));
    CHECK(stella.size() == 2 && stella[0].name == "web" && stella[1].name == "virtualgo");
    const auto emma = own_ssh_logins(all, caller("emma"));
    CHECK(emma.size() == 1 && emma[0].name == "mail");
    CHECK(own_ssh_logins(all, caller("aurora")).empty());
    CHECK(own_ssh_logins(all, caller("")).empty());
    CHECK(own_ssh_logins(all, caller("../stella")).empty());
    CHECK(own_ssh_logins(all, caller("stella", /*admin=*/true)).empty());
}

// v1 LoginCommand.
void test_one_line_of_plain_words() {
    const std::string commit(40, 'a');
    std::string why;
    for (const std::string& c : {std::string("sites"), "check virtualgo.net " + commit, "deploy virtualgo.net " + commit,
                                 std::string("status"), std::string("rollback v1.2.3"),
                                 std::string("deploy site=a,b:c/d@e+f"), std::string("deploy a/b...c x"),
                                 std::string("status --staging"), "deploy --staging " + std::string(64, 'f'),
                                 std::string("rollback --staging"), std::string(kSshLoginCommandMost, 'a')}) {
        check::report(ssh_login_command_ok(c, why), c.c_str(), __FILE__, __LINE__, why);
    }
    const std::map<std::string, std::string> bad = {
        {"empty", ""}, {"a newline", "sites\ndeploy x y"}, {"a carriage return", "sites\r"}, {"a tab", "check\tx"},
        {"a NUL", std::string("sites\0", 6)}, {"an escape", "sites\x1b[2J"}, {"a delete", "sites\x7f"},
        {"non-ASCII", "deploy virtualgo.net caf\xc3\xa9"}, {"a lookalike", "d\xd0\xb5ploy x y"},
        {"a line separator", "sites\xe2\x80\xa8" "deploy"}, {"two spaces", "check  x y"},
        {"a leading space", " sites"}, {"a trailing space", "sites "}, {"a semicolon", "sites; sh"},
        {"a pipe", "sites | sh"}, {"an and", "sites && sh"}, {"a substitution", "deploy $(sh) x"},
        {"backquotes", "deploy `sh` x"}, {"a variable", "deploy $HOME x"}, {"quotes", "deploy 'x' y"},
        {"double quotes", "deploy \"x\" y"}, {"a redirect", "sites > /tmp/x"}, {"a glob", "deploy * x"},
        {"a home", "deploy ~ x"}, {"a backslash", "deploy x\\ y"}, {"a comment", "sites #x"},
        {"braces", "deploy {a,b} x"}, {"a subshell", "(sh)"}, {"a percent", "deploy %x y"},
        {"an option", "deploy -oProxyCommand=x y"}, {"a short flag", "status -s"}, {"a bare dash", "deploy - x"},
        {"a long flag with a value", "deploy --staging=yes x"}, {"a bare --", "deploy -- x"},
        {"a long flag in capitals", "deploy --Staging x"}, {"three dashes", "deploy ---staging x"},
        {"a leading =", "deploy =x y"}, {"a leading @", "deploy @x y"}, {"a leading +", "deploy +x y"},
        {"an absolute path", "deploy /etc/passwd y"}, {"a root", "deploy / y"}, {"a leading dot", "deploy .x y"},
        {"a leading colon", "deploy :x y"}, {"a first word as an option", "-h"}, {"a .. segment", "deploy ../x y"},
        {"a .. inside", "deploy a/../b y"}, {"a bare ..", "deploy .. y"}, {"a trailing ..", "deploy a/.. y"},
        {"over-long", "deploy " + std::string(kSshLoginCommandMost, 'a')},
    };
    for (const auto& [what, c] : bad) {
        check::report(!ssh_login_command_ok(c, why), what.c_str(), __FILE__, __LINE__);
    }
}

// v1 LoginRoute.
void test_a_call_names_one_of_its_own_routes() {
    const std::vector<SshLoginEntry> all = {entry(), entry("virtualgo", "vg-deploy", kVg),
                                            entry("web", "web-deploy", kWeb, {"emma"})};
    const auto stella = own_ssh_logins(all, caller("stella"));
    SshLoginEntry r;
    std::string why;
    CHECK(ssh_login_route("web", "web-deploy", stella, r, why) && r.name == "web" && r.ais[0] == "stella");
    CHECK(ssh_login_route(kWeb, "web-deploy", stella, r, why) && r.name == "web");
    const auto emma = own_ssh_logins(all, caller("emma"));
    CHECK(ssh_login_route("web", "web-deploy", emma, r, why) && r.ais[0] == "emma");
    const std::vector<std::pair<std::pair<std::string, std::string>, std::string>> refused = {
        {{"mail", "web-deploy"}, "stella"},  {{"hetzner2", "web-deploy"}, "stella"},
        {{"web", "root"}, "stella"},         {{"web", ""}, "stella"},
        {{"web", "web-deploy"}, "aurora"},   {{"web", "web-deploy"}, ""},
    };
    for (const auto& [call, ai] : refused) {
        why.clear();
        CHECK(!ssh_login_route(call.first, call.second, own_ssh_logins(all, caller(ai)), r, why));
        CHECK(contains(why, "No deploy login"));
    }
    CHECK(!ssh_login_route("virtualgo", "vg-deploy", emma, r, why));
    CHECK(contains(why, "Yours: login web-deploy on host web."));
}

// v1 LoginArgv: nothing from any ssh configuration, the one key, and (v2) the post-quantum key exchange.
void test_the_argv_takes_nothing_from_any_ssh_config() {
    const std::string commit(40, 'c');
    const auto files = ssh_login_files("/srv/h", "stella");
    CHECK(files.key == "/srv/h/.ssh/nexus-git-mas/stella" && files.known_hosts == "/srv/h/.ssh/known_hosts");
    const std::vector<std::string> want = {
        "/usr/bin/ssh", "-F", "/dev/null", "-T", "-i", "/srv/h/.ssh/nexus-git-mas/stella",
        "-oBatchMode=yes", "-oConnectTimeout=15", "-oClearAllForwardings=yes", "-oForwardAgent=no",
        "-oForwardX11=no", "-oStrictHostKeyChecking=yes", "-oUpdateHostKeys=no", "-oIdentitiesOnly=yes",
        "-oIdentityAgent=none", "-oPKCS11Provider=none", "-oSecurityKeyProvider=internal",
        "-oKnownHostsCommand=none", "-oCanonicalizeHostname=no",
        "-oSendEnv=-*", "-oProxyCommand=none", "-oProxyJump=none", "-oControlMaster=no", "-oControlPath=none",
        "-oPermitLocalCommand=no", "-oPasswordAuthentication=no", "-oKbdInteractiveAuthentication=no",
        "-oHostbasedAuthentication=no", "-oLogLevel=ERROR", "-oGlobalKnownHostsFile=/dev/null",
        std::string("-oKexAlgorithms=") + kPqSshKex,
        "-oUserKnownHostsFile=/srv/h/.ssh/known_hosts", std::string("-oHostKeyAlias=") + kWeb, "-p", "22", "--",
        std::string("web-deploy@") + kWeb, "deploy virtualgo.net " + commit};
    CHECK(ssh_login_argv(entry(), files, "deploy virtualgo.net " + commit) == want);
}

#if !defined(_WIN32)

// A directory of this test's own, under its working directory, by its real path (no link on the way).
struct OwnDir {
    fs::path root;
    explicit OwnDir(const char* name) {
        std::error_code ec;
        root = fs::weakly_canonical(fs::current_path() / (std::string(name) + "-" + std::to_string(::getpid())), ec);
        fs::remove_all(root, ec);
        fs::create_directories(root, ec);
        ::chmod(root.c_str(), 0700);
    }
    ~OwnDir() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
};

void write_file(const fs::path& p, const std::string& text, int mode) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream(p, std::ios::binary) << text;
    ::chmod(p.c_str(), static_cast<mode_t>(mode));
}

// A server home with stella's and emma's deploy keys and the pinned known_hosts.
fs::path make_home(const fs::path& at, const std::vector<std::string>& ais = {"stella", "emma"}) {
    for (const auto& ai : ais) write_file(at / ".ssh" / "nexus-git-mas" / ai, "key of " + ai, 0600);
    write_file(at / ".ssh" / "known_hosts", "web.example.ts.net ssh-ed25519 AAAA\n", 0644);
    return at;
}

// v1 CheckFiles.
void test_the_key_and_known_hosts_are_this_logins_own_files_with_no_link() {
    OwnDir d("ssh-login-files");
    const fs::path good = make_home(d.root / "good");
    CHECK(ssh_login_check_files(ssh_login_files(good.string(), "stella")).empty());

    write_file(d.root / "elsewhere" / "stella", "the person's key", 0600);
    std::map<std::string, fs::path> cases;
    const fs::path linked = make_home(d.root / "linked");
    fs::remove(linked / ".ssh/nexus-git-mas/stella");
    fs::create_symlink(linked / ".ssh/nexus-git-mas/emma", linked / ".ssh/nexus-git-mas/stella");
    cases["the key a link"] = linked;
    const fs::path through = d.root / "through";
    write_file(through / ".ssh/known_hosts", "x", 0644);
    fs::create_directory_symlink(d.root / "elsewhere", through / ".ssh/nexus-git-mas");
    cases["a link in the path"] = through;
    cases["no key"] = make_home(d.root / "missing", {"emma"});
    const fs::path loose = make_home(d.root / "loose");
    ::chmod((loose / ".ssh/nexus-git-mas/stella").c_str(), 0644);
    cases["a key others read"] = loose;
    const fs::path kh = make_home(d.root / "kh");
    fs::remove(kh / ".ssh/known_hosts");
    fs::create_symlink(d.root / "elsewhere" / "stella", kh / ".ssh/known_hosts");
    cases["known_hosts a link"] = kh;
    const fs::path folder = make_home(d.root / "folder");
    fs::remove(folder / ".ssh/nexus-git-mas/stella");
    fs::create_directory(folder / ".ssh/nexus-git-mas/stella");
    cases["the key a folder"] = folder;
    for (const auto& [what, home] : cases) {
        check::report(!ssh_login_check_files(ssh_login_files(home.string(), "stella")).empty(), what.c_str(),
                      __FILE__, __LINE__);
    }
}

// Records each ssh it is asked to run, with its deadline and standard input; runs nothing.
class RecordingRunner final : public ProcessRunner {
public:
    std::vector<CommandSpec> specs;
    std::vector<int> timeouts;
    std::vector<std::string> stdins;
    CommandOutput next;
    CommandOutput run(const CommandSpec& spec, int timeout_seconds, std::string_view stdin_data) override {
        specs.push_back(spec);
        timeouts.push_back(timeout_seconds);
        stdins.emplace_back(stdin_data);
        return next;
    }
};

std::string call(McpServer& srv, const CallerContext& who, const std::string& args, bool& is_error) {
    static int id = 0;
    const std::string rpc = R"({"jsonrpc":"2.0","id":)" + std::to_string(++id) +
                            R"(,"method":"tools/call","params":{"name":"nexus_ssh","arguments":)" + args + "}}";
    JsonValue doc;
    std::string why;
    is_error = false;
    if (!parse_json(srv.handle_json(who, rpc), doc, why)) return "";
    const JsonValue* res = doc.find("result");
    if (res == nullptr) return "";
    res->get_bool("isError", is_error);
    const JsonValue* content = res->find("content");
    std::string text;
    if (content != nullptr && content->is_array() && !content->array_val.empty()) {
        content->array_val[0].get_string("text", text);
    }
    return text;
}

// v1 LoginCall, through the whole MCP path: dispatch, policy, route, files, stdin, ssh's argv, reply and audit.
void test_a_login_sends_the_one_line_and_waits_for_the_gate() {
    OwnDir d("ssh-login-call");
    const fs::path home = make_home(d.root / "home");
    const fs::path work = d.root / "work";
    write_file(work / "stella" / "release.tgz", "the release archive", 0600);
    write_file(d.root / "outside" / "secret", "not stella's", 0600);
    std::error_code ec;
    fs::create_symlink(d.root / "outside" / "secret", work / "stella" / "link.tgz", ec);

    MemoryAuditSink audit;
    RecordingRunner runner;
    runner.next.exit_code = 0;
    runner.next.stdout_text = "deployed\n";
    std::vector<std::string> asked_here;
    BrokerConfig cfg;
    cfg.directory.ssh_logins = {entry(), entry("virtualgo", "vg-deploy", kVg, {"emma"}),
                                entry("self", "self-deploy", "studio.example.ts.net")};
    cfg.directory.ssh_login_home = home.string();
    cfg.directory.ssh_login_host_is_here = [&](const std::string& h) {
        asked_here.push_back(h);
        return h == "studio.example.ts.net";
    };
    cfg.directory.ai_work_root_base = work.string();
    cfg.audit_sink = &audit;
    cfg.process_runner = &runner;
    McpServer srv(std::move(cfg));
    const CallerContext stella = caller("stella");
    bool err = false;

    // The tool lists the action and its field.
    {
        const std::string list = srv.handle_json(stella, R"({"jsonrpc":"2.0","id":900,"method":"tools/list"})");
        CHECK(contains(list, R"("copy_from","login"])") && contains(list, R"("login":{"type":"string")"));
    }

    // 1. The one line, as written, on stella's own key, waited for with no deadline and no stdin.
    std::string text = call(srv, stella, R"({"action":"login","host":"web","login":"web-deploy","command":"sites"})", err);
    CHECK(!err && text == "Exit 0\ndeployed\n");
    CHECK(runner.specs.size() == 1);
    if (runner.specs.size() == 1) {
        CHECK(runner.specs[0].program == "/usr/bin/ssh");
        CHECK(runner.specs[0].argv == ssh_login_argv(entry(), ssh_login_files(home.string(), "stella"), "sites"));
        CHECK((runner.specs[0].env == std::vector<std::string>{"PATH=/usr/bin:/bin"}));
        CHECK(runner.timeouts[0] == INT_MAX);
        CHECK(runner.stdins[0].empty());
    }
    CHECK(asked_here.size() == 1 && asked_here[0] == kWeb);
    {
        const auto recs = audit.snapshot();
        CHECK(!recs.empty() && recs.back().caller_ai == "stella" && recs.back().action == "login" &&
              recs.back().target == "web-deploy@web" && recs.back().capability == "ssh.login" &&
              recs.back().outcome == "ok");
        // The command's text is never recorded.
        for (const auto& r : recs) CHECK(!contains(r.target + r.reason, "sites"));
    }

    // 2. The AI's own timeoutSeconds, of any length; stdin is the checked file's bytes.
    text = call(srv, stella, std::string(R"({"action":"login","host":")") + kWeb +
                                 R"(","login":"web-deploy","command":"deploy --staging )" + std::string(64, 'f') +
                                 R"(","path":"release.tgz","timeoutSeconds":86400})", err);
    CHECK(!err && runner.specs.size() == 2);
    if (runner.specs.size() == 2) {
        CHECK(runner.timeouts[1] == 86400 && runner.stdins[1] == "the release archive");
    }
    text = call(srv, stella, R"({"action":"login","host":"web","login":"web-deploy","command":"sites","timeoutSeconds":99999999999})", err);
    CHECK(!err && runner.timeouts.size() == 3 && runner.timeouts.back() == INT_MAX);

    // 3. A gate that ran out says so, with its limit; a failing gate is an error with its exit code.
    runner.next.timed_out = true;
    text = call(srv, stella, R"({"action":"login","host":"web","login":"web-deploy","command":"sites","timeoutSeconds":30})", err);
    CHECK(err && contains(text, "Timed out after 30 s (the limit)"));
    runner.next.timed_out = false;
    runner.next.exit_code = 3;
    runner.next.stdout_text = std::string(kSshLoginReplyMost + 10, 'x');
    text = call(srv, stella, R"({"action":"login","host":"web","login":"web-deploy","command":"sites"})", err);
    CHECK(err && text.rfind("Exit 3\n", 0) == 0 && contains(text, "\n[output truncated]") &&
          text.size() == 7 + kSshLoginReplyMost + 19);
    runner.next.exit_code = 0;
    runner.next.stdout_text = "ok\n";

    // 4. Every refusal runs no ssh (v1 test_every_refusal_runs_no_ssh).
    const std::size_t ran = runner.specs.size();
    const std::vector<std::pair<std::string, std::string>> refusals = {
        {R"({"action":"login","host":"virtualgo","login":"vg-deploy","command":"sites"})", "No deploy login"},
        {R"({"action":"login","host":"mail","login":"web-deploy","command":"sites"})", "No deploy login"},
        {R"({"action":"login","host":"web","login":"root","command":"sites"})", "No deploy login"},
        {R"({"action":"login","host":"web","command":"sites"})", "No deploy login"},
        {R"({"action":"login","host":"web","login":"web-deploy","command":"sites; sh"})", "words one space apart"},
        {R"({"action":"login","host":"web","login":"web-deploy"})", "Give command"},
        {R"({"action":"login","host":"web","login":"web-deploy","command":"sites","timeoutSeconds":0})",
         "1 or more"},
        {R"({"action":"login","host":"web","login":"web-deploy","command":"sites","timeoutSeconds":"60"})",
         "1 or more"},
        {R"({"action":"login","host":"web","login":"web-deploy","command":"sites","job":"x"})", "not job."},
        {R"({"action":"login","host":"web","login":"web-deploy","command":"sites","remote":"x"})", "not remote."},
        {R"({"action":"login","host":"web","login":"web-deploy","command":"sites","user":"x","key":"/k"})",
         "not key, user."},
        // Who calls is the connection's: a caller field is refused before any tool sees it.
        {R"({"action":"login","host":"web","login":"web-deploy","command":"sites","ai":"emma"})",
         "caller identity fields cannot appear"},
        {R"({"action":"login","host":"self","login":"self-deploy","command":"sites"})", "on this machine"},
        {R"({"action":"login","host":"web","login":"web-deploy","command":"sites","path":"link.tgz"})",
         "not a file you can send"},
        {std::string(R"({"action":"login","host":"web","login":"web-deploy","command":"sites","path":")") +
             (d.root / "outside" / "secret").string() + "\"}",
         "not a file you can send"},
        {R"({"action":"login","host":"web","login":"web-deploy","command":"sites","path":"../x"})",
         "not a file you can send"},
        {R"({"action":"login","host":"web","login":"web-deploy","command":"sites","path":7})",
         "not a file you can send"},
        // run and the copies never reach a login, and name none.
        {R"({"action":"run","host":"web","command":"sites","login":"web-deploy"})", "login is for action login only"},
        {R"({"action":"copy_to","host":"web","path":"release.tgz","remote":"x","login":"web-deploy"})",
         "login is for action login only"},
    };
    for (const auto& [args, said] : refusals) {
        text = call(srv, stella, args, err);
        check::report(err && contains(text, said), args.c_str(), __FILE__, __LINE__, text);
    }
    CHECK(runner.specs.size() == ran);

    // 5. Another AI's route, the admin (no routes, as in v1) and a caller with no key of its own get nothing.
    text = call(srv, caller("emma"), R"({"action":"login","host":"web","login":"web-deploy","command":"sites"})", err);
    CHECK(err && contains(text, "Yours: login vg-deploy on host virtualgo."));
    text = call(srv, caller("stella", true), R"({"action":"login","host":"web","login":"web-deploy","command":"sites"})", err);
    CHECK(err && contains(text, "Yours: none."));
    text = call(srv, caller("emma"), R"({"action":"login","host":"virtualgo","login":"vg-deploy","command":"sites"})", err);
    CHECK(!err);  // emma's own key is there
    CHECK(runner.specs.size() == ran + 1);
    if (runner.specs.size() == ran + 1) {
        CHECK(runner.specs.back().argv[5] == (home / ".ssh/nexus-git-mas/emma").string());
    }
    fs::remove(home / ".ssh/nexus-git-mas/emma");
    text = call(srv, caller("emma"), R"({"action":"login","host":"virtualgo","login":"vg-deploy","command":"sites"})", err);
    CHECK(err && contains(text, "is not set up for you") && runner.specs.size() == ran + 1);
}

// v1 test_stdin_over_the_limit_is_refused_unread_sparse_or_not.
void test_stdin_over_the_limit_is_refused_unread() {
    OwnDir d("ssh-login-big");
    const fs::path home = make_home(d.root / "home");
    const fs::path work = d.root / "work";
    write_file(work / "stella" / "big", "", 0600);
    std::error_code ec;
    fs::resize_file(work / "stella" / "big", kSshLoginStdinMost + 1, ec);  // sparse: no disk spent
    const fs::path fifo = work / "stella" / "fifo";
    CHECK(::mkfifo(fifo.c_str(), 0600) == 0);
    RecordingRunner runner;
    BrokerConfig cfg;
    cfg.directory.ssh_logins = {entry()};
    cfg.directory.ssh_login_home = home.string();
    cfg.directory.ssh_login_host_is_here = [](const std::string&) { return false; };
    cfg.directory.ai_work_root_base = work.string();
    cfg.process_runner = &runner;
    McpServer srv(std::move(cfg));
    bool err = false;
    std::string text = call(srv, caller("stella"),
                            R"({"action":"login","host":"web","login":"web-deploy","command":"sites","path":"big"})", err);
    CHECK(err && contains(text, "over 512 MiB"));
    // A FIFO is never stdin, and never blocks the call (O_NONBLOCK, not a regular file).
    text = call(srv, caller("stella"),
                R"({"action":"login","host":"web","login":"web-deploy","command":"sites","path":"fifo"})", err);
    CHECK(err && contains(text, "not a file you can send"));
    CHECK(runner.specs.empty());
}

#endif

}  // namespace

int main() {
    test_the_list_reads_whole_and_strictly();
    test_a_caller_uses_only_its_own_enabled_routes();
    test_one_line_of_plain_words();
    test_a_call_names_one_of_its_own_routes();
    test_the_argv_takes_nothing_from_any_ssh_config();
#if !defined(_WIN32)
    test_the_key_and_known_hosts_are_this_logins_own_files_with_no_link();
    test_a_login_sends_the_one_line_and_waits_for_the_gate();
    test_stdin_over_the_limit_is_refused_unread();
#endif
    return check::finish("app_broker_ssh_login_test");
}
