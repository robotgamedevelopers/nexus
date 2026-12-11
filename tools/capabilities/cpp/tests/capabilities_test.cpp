#include "capabilities.h"
#include "json_mini.h"

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace {

int g_failures = 0;

void check(bool cond, const char* file, int line, const std::string& msg) {
    if (!cond) {
        std::cerr << "FAIL " << file << ":" << line << ": " << msg << "\n";
        ++g_failures;
    }
}

#define CHECK(cond, msg) check((cond), __FILE__, __LINE__, (msg))

std::string temp_base() {
    const char* env = std::getenv("TMPDIR");
    if (env && *env) {
        std::string s(env);
        while (s.size() > 1 && s.back() == '/') {
            s.pop_back();
        }
        return s;
    }
    return "/tmp";
}

class TempDir {
public:
    TempDir() {
        std::string tmpl = temp_base() + "/cap-test-XXXXXX";
        std::vector<char> buf(tmpl.begin(), tmpl.end());
        buf.push_back('\0');
        char* p = ::mkdtemp(buf.data());
        if (!p) {
            std::cerr << "FATAL: mkdtemp failed: " << std::strerror(errno) << "\n";
            std::exit(1);
        }
        path_ = p;
    }

    ~TempDir() {
        for (const auto& link_or_file : paths_) {
            ::unlink(link_or_file.c_str());
        }
        for (auto it = dirs_.rbegin(); it != dirs_.rend(); ++it) {
            ::rmdir(it->c_str());
        }
        ::rmdir(path_.c_str());
    }

    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;

    const std::string& path() const { return path_; }

    std::string make_subdir(std::string_view name) {
        std::string p = path_ + "/" + std::string(name);
        if (::mkdir(p.c_str(), 0700) != 0) {
            std::cerr << "FATAL: mkdir failed: " << std::strerror(errno) << "\n";
            std::exit(1);
        }
        dirs_.push_back(p);
        return p;
    }

    std::string write_file(std::string_view name, std::string_view content, mode_t mode) {
        std::string p = path_ + "/" + std::string(name);
        int fd = ::open(p.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        if (fd < 0) {
            std::cerr << "FATAL: open failed: " << std::strerror(errno) << "\n";
            std::exit(1);
        }
        paths_.push_back(p);
        std::size_t off = 0;
        while (off < content.size()) {
            ssize_t n = ::write(fd, content.data() + off, content.size() - off);
            if (n < 0) {
                if (errno == EINTR) {
                    continue;
                }
                ::close(fd);
                std::cerr << "FATAL: write failed: " << std::strerror(errno) << "\n";
                std::exit(1);
            }
            off += static_cast<std::size_t>(n);
        }
        ::close(fd);
        if (::chmod(p.c_str(), mode) != 0) {
            std::cerr << "FATAL: chmod failed: " << std::strerror(errno) << "\n";
            std::exit(1);
        }
        return p;
    }

    std::string make_symlink(std::string_view target, std::string_view name) {
        std::string p = path_ + "/" + std::string(name);
        if (::symlink(std::string(target).c_str(), p.c_str()) != 0) {
            std::cerr << "FATAL: symlink failed: " << std::strerror(errno) << "\n";
            std::exit(1);
        }
        paths_.push_back(p);
        return p;
    }

    std::string make_hardlink(std::string_view existing, std::string_view name) {
        std::string p = path_ + "/" + std::string(name);
        if (::link(std::string(existing).c_str(), p.c_str()) != 0) {
            std::cerr << "FATAL: link failed: " << std::strerror(errno) << "\n";
            std::exit(1);
        }
        paths_.push_back(p);
        return p;
    }

private:
    std::string path_;
    std::vector<std::string> paths_;
    std::vector<std::string> dirs_;
};

std::string find_refusal_cases_path(const char* argv0_root) {
    std::vector<std::string> candidates;
    if (argv0_root && *argv0_root) {
        candidates.push_back(std::string(argv0_root) + "/tests/policy/refusal_cases.json");
    }
#ifdef NEXUS_REPO_ROOT
    candidates.push_back(std::string(NEXUS_REPO_ROOT) + "/tests/policy/refusal_cases.json");
#endif
    candidates.push_back("tests/policy/refusal_cases.json");
    candidates.push_back("../../tests/policy/refusal_cases.json");
    for (const auto& c : candidates) {
        if (::access(c.c_str(), R_OK) == 0) {
            return c;
        }
    }
    return {};
}

bool read_file_raw(const std::string& path, std::string& out) {
    int fd = ::open(path.c_str(), O_RDONLY);
    if (fd < 0) {
        return false;
    }
    out.clear();
    char buf[4096];
    while (true) {
        ssize_t n = ::read(fd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            ::close(fd);
            return false;
        }
        if (n == 0) {
            break;
        }
        out.append(buf, static_cast<std::size_t>(n));
    }
    ::close(fd);
    return true;
}

void test_refusal_names_the_way_out() {
    TempDir dir;
    std::string got = nexus::capabilities::refusal(dir.path(), "stella", "reserve.set");
    const std::vector<std::string> wants = {
        "reserve.set",
        "stella",
        "\"stella reserve.set\"",
        dir.path() + "/tool-grants",
        "the AI marked admin",
        "nexus_bus_send",
        "the person",
    };
    for (const auto& want : wants) {
        CHECK(got.find(want) != std::string::npos, "refusal lacks: " + want + " in: " + got);
    }
    CHECK(got.find('\n') == std::string::npos, "refusal is not one line: " + got);

    std::string anon = nexus::capabilities::refusal(dir.path(), "", "fleet.run");
    CHECK(anon.find("\"<your AI name> fleet.run\"") != std::string::npos,
          "empty principal refusal missing placeholder: " + anon);
}

void test_refusal_cases(const char* argv0_root) {
    using nexus::capabilities::detail::JsonValue;
    std::string path = find_refusal_cases_path(argv0_root);
    CHECK(!path.empty(), "could not locate tests/policy/refusal_cases.json");
    if (path.empty()) {
        return;
    }
    std::string raw;
    CHECK(read_file_raw(path, raw), "failed to read " + path);
    JsonValue doc;
    std::string err;
    CHECK(nexus::capabilities::detail::parse_json(raw, doc, err), "parse refusal_cases.json failed: " + err);
    if (doc.kind != JsonValue::Kind::object_v) {
        return;
    }

    const JsonValue* sites_val = doc.find("sites");
    const JsonValue* cases_val = doc.find("cases");
    CHECK(sites_val != nullptr && sites_val->kind == JsonValue::Kind::array_v, "sites array missing");
    CHECK(cases_val != nullptr && cases_val->kind == JsonValue::Kind::array_v, "cases array missing");
    if (!sites_val || !cases_val) {
        return;
    }

    const std::vector<std::string> known_sites = {"way-out", "tool-grants", "registry", "credentials", "secret-ask"};
    std::vector<std::string> sites;
    for (const auto& s : sites_val->array_val) {
        CHECK(s.kind == JsonValue::Kind::string_v, "site entry not string");
        sites.push_back(s.string_val);
    }
    CHECK(sites == known_sites, "sites mismatch with known_sites");

    int way_out_count = 0;
    int tool_grants_count = 0;
    const std::string middle = "; ask for it with nexus_bus_send to the admin AI, or ask the person in your tab, naming ";
    const std::string suffix = " and what you need it for";

    for (const auto& c : cases_val->array_val) {
        CHECK(c.kind == JsonValue::Kind::object_v, "case entry not object");
        auto str_field = [&](std::string_view k) -> std::string {
            const JsonValue* v = c.find(k);
            return (v && v->kind == JsonValue::Kind::string_v) ? v->string_val : std::string();
        };
        std::string name = str_field("name");
        std::string site = str_field("site");
        std::string line = str_field("line");

        bool known = false;
        for (const auto& s : sites) {
            if (s == site) {
                known = true;
                break;
            }
        }
        CHECK(known, name + ": unknown site " + site);
        CHECK(line.find('\n') == std::string::npos, name + ": line contains newline");
        CHECK(line.find(middle) != std::string::npos, name + ": line lacks way-out middle");
        CHECK(line.size() >= suffix.size() && line.substr(line.size() - suffix.size()) == suffix,
              name + ": line lacks way-out suffix");

        if (site == "way-out") {
            ++way_out_count;
            std::string got = nexus::capabilities::way_out(str_field("how"), str_field("what"));
            CHECK(got == line, name + ": way_out mismatch\n got: " + got + "\nwant: " + line);
        } else if (site == "tool-grants") {
            ++tool_grants_count;
            std::string got = nexus::capabilities::refusal(
                str_field("dir"), str_field("principal"), str_field("capability"));
            CHECK(got == line, name + ": refusal mismatch\n got: " + got + "\nwant: " + line);
        }
    }
    CHECK(way_out_count > 0, "no way-out cases");
    CHECK(tool_grants_count > 0, "no tool-grants cases");
}

void test_hints_name_the_nexus_tool() {
    struct Case {
        const char* in;
        const char* want;
    };
    const Case cases[] = {
        {"queue empty\nnext: nova-sprint next --as emma\n",
         "queue empty\nnext: nexus_sprint {\"action\":\"next\"}\n"},
        {"CHECK OK backend=x\nnext: nova-sandbox probe\n",
         "CHECK OK backend=x\nnext: nexus_sandbox {\"action\":\"probe\"}\n"},
        {"the queue is empty\nnext: nova-sprint show <card>",
         "the queue is empty\nnext: nexus_sprint {\"action\":\"show\",\"args\":[\"<card>\"]}"},
        {"refused; run: nova-fleet rented",
         "refused; run: nexus_fleet {\"action\":\"rented\"}"},
        {"ADDED box\nnext: nova-fleet join box\n",
         "ADDED box\nnext: nexus_fleet {\"action\":\"join\",\"args\":[\"box\"]}\n"},
        {"gone; run: nova-config machine list --actor rowan",
         "gone; run: nexus_registry {\"args\":[\"machine\",\"list\"]}"},
        {"next: nova-config schema | psql \"$DSN\"",
         "next: nova-config schema | psql \"$DSN\""},
        {"next: nova-sandbox run --read /x -- make",
         "next: nova-sandbox run --read /x -- make"},
        {"next: nova-roadmap render --file X.md",
         "next: nova-roadmap render --file X.md"},
        {"see nova-sprint next --as emma",
         "see nova-sprint next --as emma"},
        {"next: nova-sprint --as emma",
         "next: nova-sprint --as emma"},
        // Additional edge cases matching Go semantics:
        {"next: nova-sprint status --as=emma --pg=main --actor=rowan --pg db",
         "next: nexus_sprint {\"action\":\"status\"}"},
        {"(next: nova-sprint next)",
         "(next: nexus_sprint {\"action\":\"next)\"}"},
        {"next: nova-roadmap x; next: nova-sprint next",
         "next: nova-roadmap x; next: nexus_sprint {\"action\":\"next\"}"},
        {"no commands here",
         "no commands here"},
    };
    for (const auto& tc : cases) {
        std::string got = nexus::capabilities::nexus_hints(tc.in);
        CHECK(got == tc.want, std::string("hint mismatch for ") + tc.in + "\n got: " + got + "\nwant: " + tc.want);
    }

    std::string out;
    CHECK(!nexus::capabilities::hint_call("unknown", "next", out), "unknown family should fail");
    CHECK(!nexus::capabilities::hint_call("sprint", "--as", out), "dangling --as should leave empty kept");
}

void test_identifiers() {
    CHECK(nexus::capabilities::is_grant_identifier("emma"), "emma valid");
    CHECK(nexus::capabilities::is_grant_identifier("a.b_c-1"), "a.b_c-1 valid");
    CHECK(nexus::capabilities::is_grant_identifier(std::string(128, 'a')), "128 chars valid");
    CHECK(!nexus::capabilities::is_grant_identifier(std::string(129, 'a')), "129 chars invalid");
    CHECK(!nexus::capabilities::is_grant_identifier(""), "empty invalid");
    CHECK(!nexus::capabilities::is_grant_identifier(".emma"), "leading dot invalid");
    CHECK(!nexus::capabilities::is_grant_identifier("-emma"), "leading dash invalid");
    CHECK(!nexus::capabilities::is_grant_identifier("emma!"), "bang invalid");

    CHECK(nexus::capabilities::is_secret_name("NOVA_PG_CONFIG_PASSWORD"), "secret name valid");
    CHECK(nexus::capabilities::is_secret_name("_local1"), "leading underscore valid");
    CHECK(!nexus::capabilities::is_secret_name(""), "empty secret invalid");
    CHECK(!nexus::capabilities::is_secret_name("1BAD"), "leading digit invalid");
    CHECK(!nexus::capabilities::is_secret_name("BAD-NAME"), "dash in secret invalid");
}

void test_granted() {
    {
        TempDir dir;
        CHECK(!nexus::capabilities::granted(dir.path(), "emma", "reserve.set"), "missing tool-grants fails");
    }
    {
        TempDir dir;
        dir.write_file("tool-grants", "# comment\n\n  emma reserve.set  \nstella fleet.run\n", 0600);
        CHECK(nexus::capabilities::granted(dir.path(), "emma", "reserve.set"), "emma reserve.set granted");
        CHECK(nexus::capabilities::granted(dir.path(), "stella", "fleet.run"), "stella fleet.run granted");
        CHECK(!nexus::capabilities::granted(dir.path(), "emma", "fleet.run"), "emma fleet.run not granted");
        CHECK(!nexus::capabilities::granted(dir.path(), ".bad", "reserve.set"), "bad principal rejected");
    }
    {
        TempDir dir;
        dir.write_file("tool-grants", "emma reserve.set\nbad line with three\n", 0600);
        CHECK(!nexus::capabilities::granted(dir.path(), "emma", "reserve.set"),
              "malformed line fails whole file closed");
    }
    {
        TempDir dir;
        dir.write_file("tool-grants", "emma reserve.set\n", 0640);
        CHECK(!nexus::capabilities::granted(dir.path(), "emma", "reserve.set"), "0640 group-readable rejected");
    }
    {
        TempDir dir;
        dir.write_file("tool-grants", "emma reserve.set\n", 0604);
        CHECK(!nexus::capabilities::granted(dir.path(), "emma", "reserve.set"), "0604 world-readable rejected");
    }
    {
        TempDir dir;
        std::string real_file = dir.write_file("real-grants", "emma reserve.set\n", 0600);
        dir.make_symlink(real_file, "tool-grants");
        CHECK(!nexus::capabilities::granted(dir.path(), "emma", "reserve.set"), "symlink tool-grants rejected");
    }
    {
        TempDir dir;
        std::string real_file = dir.write_file("real-grants", "emma reserve.set\n", 0600);
        dir.make_hardlink(real_file, "tool-grants");
        CHECK(!nexus::capabilities::granted(dir.path(), "emma", "reserve.set"), "hardlink nlink==2 rejected");
    }
    {
        TempDir dir;
        std::string big = "emma reserve.set\n" + std::string(65537, '#');
        dir.write_file("tool-grants", big, 0600);
        CHECK(!nexus::capabilities::granted(dir.path(), "emma", "reserve.set"), ">64KiB tool-grants rejected");
    }
    {
        TempDir dir;
        dir.make_subdir("tool-grants");
        CHECK(!nexus::capabilities::granted(dir.path(), "emma", "reserve.set"), "directory tool-grants rejected");
    }
}

void test_read_owned() {
    TempDir dir;
    auto missing = nexus::capabilities::read_owned(dir.path() + "/missing", 1024);
    CHECK(!missing.ok && missing.not_found, "missing file sets not_found");

    std::string ok_path = dir.write_file("ok.txt", "hello", 0644);
    auto ok_res = nexus::capabilities::read_owned(ok_path, 5);
    CHECK(ok_res.ok && ok_res.data == "hello", "0644 owner-only-write read_owned exact limit");

    auto big_res = nexus::capabilities::read_owned(ok_path, 4);
    CHECK(!big_res.ok && !big_res.not_found && big_res.error.find("too large") != std::string::npos,
          "exceeding limit fails with too large");

    std::string gw_path = dir.write_file("gw.txt", "x", 0620);
    auto gw_res = nexus::capabilities::read_owned(gw_path, 1024);
    CHECK(!gw_res.ok && !gw_res.not_found && gw_res.error.find("only it can write") != std::string::npos,
          "0620 group-writable refused");

    std::string ww_path = dir.write_file("ww.txt", "x", 0602);
    auto ww_res = nexus::capabilities::read_owned(ww_path, 1024);
    CHECK(!ww_res.ok && !ww_res.not_found, "0602 world-writable refused");

    std::string sym_path = dir.make_symlink(ok_path, "sym.txt");
    auto sym_res = nexus::capabilities::read_owned(sym_path, 1024);
    CHECK(!sym_res.ok && !sym_res.not_found, "symlink refused and not treated as ENOENT");

    std::string sub_path = dir.make_subdir("adir");
    auto sub_res = nexus::capabilities::read_owned(sub_path, 1024);
    CHECK(!sub_res.ok && !sub_res.not_found, "directory refused");
}

void test_registry() {
    {
        TempDir dir;
        auto res = nexus::capabilities::read_registry(dir.path());
        auto def = nexus::capabilities::default_registry();
        CHECK(res.ok && res.registry.dsn == def.dsn && res.registry.password_secret == def.password_secret,
              "absent nova-registry.json returns default_registry");
    }
    {
        TempDir dir;
        dir.write_file("nova-registry.json",
                       R"({"dsn":"postgres://u@127.0.0.1:5432/db","passwordSecret":"MY_SECRET_1"})", 0600);
        auto res = nexus::capabilities::read_registry(dir.path());
        CHECK(res.ok && res.registry.dsn == "postgres://u@127.0.0.1:5432/db" &&
                  res.registry.password_secret == "MY_SECRET_1",
              "valid nova-registry.json parsed");
        std::string script = nexus::capabilities::password_script(res.registry);
        CHECK(script == "NOVA_PG_PASSWORD=\"$MY_SECRET_1\"; unset MY_SECRET_1; export NOVA_PG_PASSWORD; exec \"$@\"",
              "password_script mismatch: " + script);
    }
    {
        TempDir dir;
        dir.write_file("nova-registry.json", R"({"dsn":"postgres://u@h/db"})", 0600);
        auto res = nexus::capabilities::read_registry(dir.path());
        CHECK(res.ok && res.registry.dsn == "postgres://u@h/db" &&
                  res.registry.password_secret == "NOVA_PG_CONFIG_PASSWORD",
              "omitted passwordSecret keeps default");
    }
    {
        TempDir dir;
        dir.write_file("nova-registry.json", R"({"dsn":"postgres://u@h/db","passwordSecret":"BAD;INJECT"})", 0600);
        auto res = nexus::capabilities::read_registry(dir.path());
        CHECK(!res.ok && res.error.find("CONFIG REFUSED:") == 0, "invalid passwordSecret refused");
    }
    {
        TempDir dir;
        dir.write_file("nova-registry.json", R"({"dsn":"","passwordSecret":"OK_NAME"})", 0600);
        auto res = nexus::capabilities::read_registry(dir.path());
        CHECK(!res.ok && res.error.find("CONFIG REFUSED:") == 0, "empty dsn refused");
    }
    {
        TempDir dir;
        dir.write_file("nova-registry.json", R"([1,2,3])", 0600);
        auto res = nexus::capabilities::read_registry(dir.path());
        CHECK(!res.ok && res.error.find("CONFIG REFUSED:") == 0, "array JSON refused");
    }
    {
        TempDir dir;
        dir.write_file("nova-registry.json", R"({"dsn":"postgres://u@h/db"})", 0620);
        auto res = nexus::capabilities::read_registry(dir.path());
        CHECK(!res.ok && res.error.find("writable by no one else") != std::string::npos,
              "group-writable nova-registry.json refused");
    }
}

void test_cold_review_fixes() {
    using namespace nexus::capabilities;
    using nexus::capabilities::detail::JsonValue;

    // 1. Registry: case-insensitive field lookup, null values, and deep nesting (10,000).
    {
        TempDir dir;
        dir.write_file("nova-registry.json", R"({"DSN":"postgres://upper@h/db","PASSWORDSECRET":"UP_SEC"})", 0600);
        auto res = read_registry(dir.path());
        CHECK(res.ok && res.registry.dsn == "postgres://upper@h/db" && res.registry.password_secret == "UP_SEC",
              "case-insensitive DSN/PASSWORDSECRET accepted");
    }
    {
        TempDir dir;
        dir.write_file("nova-registry.json", R"({"dsn":null,"passwordSecret":null})", 0600);
        auto res = read_registry(dir.path());
        auto def = default_registry();
        CHECK(res.ok && res.registry.dsn == def.dsn && res.registry.password_secret == def.password_secret,
              "null fields keep default registry");
    }
    {
        JsonValue v;
        std::string err;
        std::string d10000(10000, '[');
        d10000.push_back('1');
        d10000.append(10000, ']');
        CHECK(detail::parse_json(d10000, v, err), "depth 10000 accepted: " + err);
        std::string d10001(10001, '[');
        d10001.push_back('1');
        d10001.append(10001, ']');
        CHECK(!detail::parse_json(d10001, v, err), "depth 10001 refused");
    }

    // 2. Lone high surrogate emits U+FFFD without eating next character.
    {
        JsonValue v;
        std::string err;
        CHECK(detail::parse_json(R"("\uD800\u0041")", v, err) && v.kind == JsonValue::Kind::string_v,
              "lone high surrogate + A parsed");
        CHECK(v.string_val == "\xEF\xBF\xBD" "A", "lone high surrogate did not eat A");

        CHECK(detail::parse_json(R"("\uD800\uD800\uDC00")", v, err) && v.kind == JsonValue::Kind::string_v,
              "lone high surrogate + valid pair parsed");
        CHECK(v.string_val == "\xEF\xBF\xBD\xF0\x90\x80\x80",
              "lone high surrogate followed by valid surrogate pair");
    }

    // 3. NBSP / Unicode IsSpace rows do not deny grants.
    {
        TempDir dir;
        dir.write_file("tool-grants", "# header\n\xC2\xA0\nemma\xC2\xA0" "bus.send\xE2\x80\x83\n", 0600);
        CHECK(granted(dir.path(), "emma", "bus.send"), "NBSP row and separator match Go unicode.IsSpace");
    }

    // 4. Refusal matches Go filepath.Clean and %q UTF-8/non-print quoting.
    {
        std::string r = refusal("./sub/../clean/", "u\xC2\x80", "cap\xFF");
        CHECK(r.find("clean/tool-grants") != std::string::npos, "filepath.Clean applied: " + r);
        CHECK(r.find("\"u\\u0080 cap\\xff\"") != std::string::npos, "Go %q rune/invalid-byte quoting: " + r);
    }

    // 5. Hints split on Unicode IsSpace and never emit invalid UTF-8.
    {
        std::string h1 = nexus_hints("next: nova-fleet a\xC2\xA0" "b\n");
        CHECK(h1 == "next: nexus_fleet {\"action\":\"a\",\"args\":[\"b\"]}\n", "NBSP split in hints: " + h1);
        std::string h2 = nexus_hints("next: nova-sprint ok\xFF" "tail\n");
        CHECK(h2 == "next: nexus_sprint {\"action\":\"ok\\ufffdtail\"}\n", "invalid UTF-8 sanitized in hints: " + h2);
        std::string h3 = nexus_hints("next: nova-sprint x\xE2\x80\xA8y\n");
        CHECK(h3 == "next: nexus_sprint {\"action\":\"x\",\"args\":[\"y\"]}\n", "U+2028 splits in hints: " + h3);
        CHECK(detail::json_quote("x\xE2\x80\xA8y") == "\"x\\u2028y\"", "U+2028 escaped in json_quote");
    }
}

}  // namespace

int main(int argc, char** argv) {
    const char* root = (argc > 1) ? argv[1] : nullptr;
    test_refusal_names_the_way_out();
    test_refusal_cases(root);
    test_hints_name_the_nexus_tool();
    test_identifiers();
    test_granted();
    test_read_owned();
    test_registry();
    test_cold_review_fixes();

    if (g_failures != 0) {
        std::cerr << "capabilities_test: " << g_failures << " failure(s)\n";
        return 1;
    }
    std::cout << "capabilities_test: ok\n";
    return 0;
}
