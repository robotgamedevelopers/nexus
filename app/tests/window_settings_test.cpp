// The settings a window takes and refuses (scripts/views/window_settings.star) against what v1.0.80's own window said to
// the same changes, one by one: tests/fixtures/v1-parity/window-settings/answers.tsv, recorded by tools/window-settings.
//
//   app_window_settings_test <repo> <first> <step>     every <step>th change from <first>
//
// Pure: no clock, no sockets, no network, no files written.
#include "app/starlark/json_lite.h"
#include "app/starlark/starlark.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace nexus::starlark;
using detail::json_escape;

constexpr char kSettings[] = "scripts/views/window_settings.star";

std::string read_file(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("cannot read " + path.string());
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

std::vector<ModuleSource> view_modules(const std::string& repo) {
    std::vector<ModuleSource> modules;
    for (const auto& entry : std::filesystem::directory_iterator(repo + "/scripts/views")) {
        if (entry.path().extension() == ".star") {
            modules.push_back({"scripts/views/" + entry.path().filename().string(), read_file(entry.path())});
        }
    }
    return modules;
}

// {"a": {"b": value}} for the key "a.b", both given as JSON.
std::string layer_of(const std::string& key_json, const std::string& value) {
    std::string layer = value;
    std::string key = key_json.substr(1, key_json.size() - 2);
    while (true) {
        const auto dot = key.rfind('.');
        layer = "{" + json_escape(dot == key.npos ? key : key.substr(dot + 1)) + ":" + layer + "}";
        if (dot == key.npos) return layer;
        key.resize(dot);
    }
}

// Where v2 refuses a value that v1's nexus_ui took. Each is one v1's own window then failed on, or put aside.
const std::map<std::string, std::string> kStricter = {
    {"lock_idle_minutes", "v1 took any value and its window ran with 10 (src/window_app.cpp lockIdleSecondsFrom)"},
    {"overlay_opacity", "v1 read true as 1"},
    {"account_picker_keys", "v1's rules failed once the accounts were open"},
    {"account_switch_keys", "v1's rules failed once an AI had accounts"},
    {"close_session", "v1's rules failed at /close"},
    {"command_help", "v1's rules failed at /help"},
    {"find_bar_keys", "v1's rules failed once the find bar was open"},
    {"help", "v1's rules failed at /help"},
    {"limit_choice_keys", "v1's rules failed at the out-of-credits card"},
    {"output_selection_keys", "v1's rules failed once a reply was selected"},
    {"phone", "v1's rules failed on a phone"},
    {"quote_style", "v1's rules never read it"},
    {"tab_labels", "v1's rules failed once there was a tab"},
};

std::string without_digits(std::string text) {
    text.erase(std::remove_if(text.begin(), text.end(), [](unsigned char c) { return c >= '0' && c <= '9'; }), text.end());
    return text;
}

int run(const std::string& repo, std::size_t first, std::size_t step) {
    CapabilityHost caps;
    StarlarkHost host(caps);
    const auto loaded = host.load_modules(view_modules(repo));
    if (!loaded.ok) throw std::runtime_error("the views do not load: " + loaded.error);

    std::ifstream in(repo + "/tests/fixtures/v1-parity/window-settings/answers.tsv");
    if (!in) throw std::runtime_error("no recorded answers");
    std::size_t line_number = 0, asked = 0, failures = 0, stricter = 0;
    std::uint64_t most_steps = 0;
    for (std::string line; std::getline(in, line); ++line_number) {
        if (line_number % step != first) continue;
        const auto a = line.find('\t'), b = line.rfind('\t');
        if (a == line.npos || a == b) throw std::runtime_error("a line with no answer: " + line);
        const std::string key = line.substr(0, a), value = line.substr(a + 1, b - a - 1), want = line.substr(b + 1);
        if (want.find(" is locked: ") != want.npos || want.find(", which is locked: ") != want.npos) continue;   // app_ui_tool_test
        ++asked;
        std::string out, error;
        EvalStats stats{};
        std::string got;
        if (!host.call_into(kSettings, "layer_problem", "[" + layer_of(key, value) + "]", out, error, &stats)) {
            got = error.find("step") != error.npos && error.find("limit") != error.npos ? "over the limit: " + error : "the rules failed";
        } else {
            detail::JsonValue text;
            std::string why;
            if (!detail::parse_json(out, text, why) || text.as_string() == nullptr) throw std::runtime_error("no answer: " + out);
            got = text.as_string()->empty() ? "ok" : *text.as_string();
        }
        most_steps = std::max(most_steps, stats.steps);
        // The place of a binding in the list says nothing: v1's came from its config file's order.
        const bool same = want.rfind("invalid or repeated shortcut", 0) == 0 ? without_digits(got) == without_digits(want) : got == want;
        const std::string root = key.substr(1, key.find_first_of(".\"", 1) - 1);
        if (!same && want == "ok" && got.rfind("over", 0) != 0 && kStricter.count(root) != 0) {
            ++stricter;
            continue;
        }
        if (same) continue;
        if (++failures <= 60) {
            std::fprintf(stderr, "FAILED: %s = %s\n    v1 %s\n    v2 %s%s\n", key.c_str(), value.substr(0, 160).c_str(), want.c_str(),
                         got.c_str(), got == "the rules failed" ? (": " + error).c_str() : "");
        }
    }
    std::printf("%zu changes asked, %zu refused beyond v1, %zu failed; at most %llu steps\n", asked, stricter, failures,
                static_cast<unsigned long long>(most_steps));
    if (most_steps * 2 > EvalLimits{}.max_steps) {
        std::fprintf(stderr, "FAILED: a check takes over half of the steps a call may take\n");
        ++failures;
    }
    return asked != 0 && failures == 0 ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 4) return 2;
    try {
        return run(argv[1], std::strtoul(argv[2], nullptr, 10), std::strtoul(argv[3], nullptr, 10));
    } catch (const std::exception& e) {
        std::fprintf(stderr, "app_window_settings_test: %s\n", e.what());
        return 1;
    }
}
