#include "args.h"
#include "json.h"
#include "path_util.h"

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <optional>
#include <unistd.h>

namespace nexus::nova {
namespace {

constexpr std::string_view kGoCacheMark = "This directory holds cached build artifacts from the Go build system.\n";

bool cleanValues(std::string_view field, const std::vector<std::string>& values, std::string& errOut) {
    for (const auto& v : values) {
        if (v.find('\0') != std::string::npos || v.size() > 65536) {
            errOut = std::string(field) + ": a value holds a NUL byte or is longer than 64 KiB";
            return false;
        }
    }
    return true;
}

bool decodeObject(std::string_view raw, const std::vector<std::string_view>& allowedFields, JsonValue& out,
                  std::string& errOut) {
    std::string jsonErr;
    if (!parseJson(raw, out, jsonErr)) {
        errOut = "invalid arguments: " + jsonErr;
        return false;
    }
    if (out.kind != JsonValue::Kind::Object) {
        errOut = "invalid arguments: expected JSON object";
        return false;
    }
    for (const auto& kv : out.object) {
        bool known = false;
        for (std::string_view f : allowedFields) {
            if (kv.first == f) {
                known = true;
                break;
            }
        }
        if (!known) {
            errOut = "invalid arguments: json: unknown field " + encodeJsonString(kv.first);
            return false;
        }
    }
    return true;
}

bool getStringField(const JsonValue& obj, std::string_view key, std::string& out, std::string& errOut) {
    out.clear();
    const JsonValue* v = obj.find(key);
    if (!v || v->kind == JsonValue::Kind::Null) {
        return true;
    }
    if (v->kind != JsonValue::Kind::String) {
        errOut = "invalid arguments: field " + std::string(key) + " must be string";
        return false;
    }
    out = v->text;
    return true;
}

bool getBoolField(const JsonValue& obj, std::string_view key, bool& out, std::string& errOut) {
    out = false;
    const JsonValue* v = obj.find(key);
    if (!v || v->kind == JsonValue::Kind::Null) {
        return true;
    }
    if (v->kind != JsonValue::Kind::Bool) {
        errOut = "invalid arguments: field " + std::string(key) + " must be bool";
        return false;
    }
    out = v->boolean;
    return true;
}

bool getStringArrayField(const JsonValue& obj, std::string_view key, std::vector<std::string>& out,
                         std::string& errOut) {
    out.clear();
    const JsonValue* v = obj.find(key);
    if (!v || v->kind == JsonValue::Kind::Null) {
        return true;
    }
    if (v->kind != JsonValue::Kind::Array) {
        errOut = "invalid arguments: field " + std::string(key) + " must be array";
        return false;
    }
    for (const auto& elem : v->array) {
        if (elem.kind != JsonValue::Kind::String) {
            errOut = "invalid arguments: field " + std::string(key) + " elements must be strings";
            return false;
        }
        out.push_back(elem.text);
    }
    return true;
}

bool getOptionalIntField(const JsonValue& obj, std::string_view key, std::optional<int>& out, std::string& errOut) {
    out.reset();
    const JsonValue* v = obj.find(key);
    if (!v || v->kind == JsonValue::Kind::Null) {
        return true;
    }
    int parsed = 0;
    if (!v->asInt(parsed)) {
        errOut = "invalid arguments: field " + std::string(key) + " must be integer";
        return false;
    }
    out = parsed;
    return true;
}

bool fleetCommand(std::string_view raw, Command& out, std::string& errOut) {
    JsonValue obj;
    if (!decodeObject(raw, {"action", "args"}, obj, errOut)) {
        return false;
    }
    std::string verb;
    std::vector<std::string> args;
    if (!getStringField(obj, "action", verb, errOut) || !getStringArrayField(obj, "args", args, errOut)) {
        return false;
    }
    if (!isWord(verb)) {
        errOut = "action: a nova-fleet verb or play name (plays, show, check, rented, up, help, or a play from plays)";
        return false;
    }
    if (!cleanValues("args", args, errOut)) {
        return false;
    }
    out = Command{};
    out.program = "nova-fleet";
    out.readOnly = readOnlyFleet(verb, args);
    out.args.push_back(std::move(verb));
    out.args.insert(out.args.end(), std::make_move_iterator(args.begin()), std::make_move_iterator(args.end()));
    return true;
}

bool sandboxCommand(std::string_view raw, Command& out, std::string& errOut) {
    JsonValue obj;
    if (!decodeObject(raw, {"action", "topic", "read", "write", "netDeny", "netAllow", "gpu", "env", "argv"}, obj,
                      errOut)) {
        return false;
    }
    std::string verb;
    std::string topic;
    std::vector<std::string> read;
    std::vector<std::string> write;
    bool netDeny = false;
    std::vector<std::string> netAllow;
    bool gpu = false;
    std::vector<std::string> env;
    std::vector<std::string> argv;

    if (!getStringField(obj, "action", verb, errOut) || !getStringField(obj, "topic", topic, errOut) ||
        !getStringArrayField(obj, "read", read, errOut) || !getStringArrayField(obj, "write", write, errOut) ||
        !getBoolField(obj, "netDeny", netDeny, errOut) || !getStringArrayField(obj, "netAllow", netAllow, errOut) ||
        !getBoolField(obj, "gpu", gpu, errOut) || !getStringArrayField(obj, "env", env, errOut) ||
        !getStringArrayField(obj, "argv", argv, errOut)) {
        return false;
    }

    std::vector<std::string> all;
    all.push_back(topic);
    all.insert(all.end(), read.begin(), read.end());
    all.insert(all.end(), write.begin(), write.end());
    all.insert(all.end(), netAllow.begin(), netAllow.end());
    all.insert(all.end(), env.begin(), env.end());
    all.insert(all.end(), argv.begin(), argv.end());
    if (!cleanValues("sandbox", all, errOut)) {
        return false;
    }

    const bool wall = !read.empty() || !write.empty() || netDeny || !netAllow.empty() || gpu || !env.empty();
    if (verb == "check" || verb == "probe" || verb == "help") {
        if (wall || !argv.empty() || (!topic.empty() && verb != "help")) {
            errOut = verb + " takes no wall or argv (topic only with help)";
            return false;
        }
        out = Command{};
        out.program = "nova-sandbox";
        out.args.push_back(verb);
        if (!topic.empty()) {
            out.args.push_back(topic);
        }
        return true;
    }
    if (verb == "run") {
        if (argv.empty()) {
            errOut = "run needs argv: the command and its arguments";
            return false;
        }
        if (!topic.empty()) {
            errOut = "topic is only for help";
            return false;
        }
        out = Command{};
        out.program = "nova-sandbox";
        for (const auto& d : read) {
            out.args.push_back("--read");
            out.args.push_back(d);
        }
        for (const auto& d : write) {
            out.args.push_back("--write");
            out.args.push_back(d);
        }
        if (netDeny) {
            out.args.push_back("--net-deny");
        }
        for (const auto& h : netAllow) {
            out.args.push_back("--net-allow");
            out.args.push_back(h);
        }
        if (gpu) {
            out.args.push_back("--gpu");
        }
        for (const auto& n : env) {
            out.args.push_back("--env");
            out.args.push_back(n);
        }
        out.args.push_back("--");
        out.args.insert(out.args.end(), argv.begin(), argv.end());
        out.reads = std::move(read);
        out.writes = std::move(write);
        return true;
    }
    errOut = "action: run, check, probe or help";
    return false;
}

bool cacheCommand(std::string_view raw, Command& out, std::string& errOut) {
    JsonValue obj;
    if (!decodeObject(raw, {"action", "cache", "ageMinutes", "pressedMinutes", "warnPercent"}, obj, errOut)) {
        return false;
    }
    std::string action;
    std::string cache;
    std::optional<int> ageMinutes;
    std::optional<int> pressedMinutes;
    std::optional<int> warnPercent;
    if (!getStringField(obj, "action", action, errOut) || !getStringField(obj, "cache", cache, errOut) ||
        !getOptionalIntField(obj, "ageMinutes", ageMinutes, errOut) ||
        !getOptionalIntField(obj, "pressedMinutes", pressedMinutes, errOut) ||
        !getOptionalIntField(obj, "warnPercent", warnPercent, errOut)) {
        return false;
    }
    if (action != "clean" && action != "dry-run") {
        errOut = "action: clean, or dry-run to remove nothing and say WOULD";
        return false;
    }
    if (cache.empty()) {
        errOut = "cache: the Go build cache to trim, as `go env GOCACHE` prints it";
        return false;
    }
    if (!cleanValues("cache", {cache}, errOut)) {
        return false;
    }
    std::string cleanCache;
    if (!goBuildCache(cache, cleanCache, errOut)) {
        return false;
    }
    out = Command{};
    out.program = "nova-go-cache-clean";
    out.env.push_back("DISK_CLEAN_CACHE=" + cleanCache);
    if (action == "dry-run") {
        out.env.push_back("DISK_CLEAN_DRY=1");
    }
    struct OptInt {
        const char* name;
        const std::optional<int>& val;
    };
    const OptInt opts[] = {
        {"DISK_CLEAN_AGE_MIN", ageMinutes},
        {"DISK_CLEAN_PRESSED_MIN", pressedMinutes},
        {"DISK_WARN_PCT", warnPercent},
    };
    for (const auto& opt : opts) {
        if (opt.val.has_value()) {
            if (*opt.val < 0) {
                errOut = std::string(opt.name) + ": not negative";
                return false;
            }
            out.env.push_back(std::string(opt.name) + "=" + std::to_string(*opt.val));
        }
    }
    return true;
}

}  // namespace

bool isWord(std::string_view s) {
    if (s.empty() || s.size() > 64) {
        return false;
    }
    const unsigned char c0 = static_cast<unsigned char>(s[0]);
    if (c0 < 'a' || c0 > 'z') {
        return false;
    }
    for (std::size_t i = 1; i < s.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) {
            return false;
        }
    }
    return true;
}

bool readOnlyFleet(std::string_view verb, const std::vector<std::string>& args) {
    auto plain = [](const std::string& v) { return !v.empty() && v[0] != '-'; };
    const std::size_t n = args.size();
    if (verb == "plays") {
        return n == 0;
    }
    if (verb == "show" || verb == "help") {
        return n == 0 || (n == 1 && plain(args[0]));
    }
    if (verb == "check") {
        return n == 0 || (n == 2 && args[0] == "--runners" && startsWith(args[1], "https://"));
    }
    if (verb == "rented") {
        return n == 0 || (n == 1 && args[0] == "--json");
    }
    return false;
}

bool goBuildCache(const std::string& dir, std::string& out, std::string& errOut) {
    out.clear();
    const std::string refused = "cache: " + encodeJsonString(dir) +
                                " is not a Go build cache (an absolute path holding the README the go command "
                                "writes there); give the directory `go env GOCACHE` prints";
    if (!isAbs(dir)) {
        errOut = refused;
        return false;
    }
    const std::string cleaned = cleanPath(dir);
    const std::string readmePath = joinPath(cleaned, "README");
    const int fd = ::open(readmePath.c_str(), O_RDONLY);
    if (fd < 0) {
        errOut = refused;
        return false;
    }
    char buf[kGoCacheMark.size()];
    std::size_t got = 0;
    while (got < sizeof(buf)) {
        const ssize_t n = ::read(fd, buf + got, sizeof(buf) - got);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            ::close(fd);
            errOut = refused;
            return false;
        }
        if (n == 0) {
            break;
        }
        got += static_cast<std::size_t>(n);
    }
    ::close(fd);
    if (got != kGoCacheMark.size() || std::string_view(buf, got) != kGoCacheMark) {
        errOut = refused;
        return false;
    }
    out = cleaned;
    return true;
}

bool buildToolCommand(std::string_view tool, std::string_view raw, Command& out, std::string& errOut) {
    if (tool == "fleet") {
        return fleetCommand(raw, out, errOut);
    }
    if (tool == "sandbox") {
        return sandboxCommand(raw, out, errOut);
    }
    if (tool == "go-cache-clean") {
        return cacheCommand(raw, out, errOut);
    }
    errOut = "unknown tool (fleet, sandbox, go-cache-clean)";
    return false;
}

}  // namespace nexus::nova
