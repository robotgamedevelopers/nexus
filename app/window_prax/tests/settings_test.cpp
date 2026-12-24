// Every value v1.0.80's window took for a setting is one the engine draws: the game's frame for it, in the states where the
// parts of the window show, is laid out by the real Prax window. A size, a colour or a word that the settings' check takes
// (scripts/views/window_settings.star) and an element refuses would leave the person's change undrawn with nothing said.
//
//   app_window_prax_settings_test <first> <step>      every <step>th value of
//                                                     tests/fixtures/v1-parity/window-settings/answers.tsv from <first>
#include "app/starlark/json_lite.h"
#include "app/starlark/starlark.h"
#include "app/window_prax/prax_window.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
namespace jl = nexus::starlark::detail;
using namespace nexus::starlark;

std::string read_file(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("cannot read " + path.string());
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// {"a": {"b": value}} for the key "a.b", both given as JSON.
std::string layer_of(const std::string& key_json, const std::string& value) {
    std::string layer = value, key = key_json.substr(1, key_json.size() - 2);
    while (true) {
        const auto dot = key.rfind('.');
        layer = "{" + jl::json_escape(dot == key.npos ? key : key.substr(dot + 1)) + ":" + layer + "}";
        if (dot == key.npos) return layer;
        key.resize(dot);
    }
}

int run(std::size_t first, std::size_t step) {
    const fs::path repo = NEXUS_REPO_ROOT;
    CapabilityHost caps;
    StarlarkHost host(caps);
    std::vector<ModuleSource> modules{{"probe.star", read_file(repo / "app/tests/window_settings_probe.star")}};
    for (const auto& entry : fs::directory_iterator(repo / "scripts/views")) {
        if (entry.path().extension() == ".star")
            modules.push_back({"scripts/views/" + entry.path().filename().string(), read_file(entry.path())});
    }
    const auto loaded = host.load_modules(modules);
    if (!loaded.ok) throw std::runtime_error("the views do not load: " + loaded.error);
    nexus::app::window_prax::PraxWindow window(1.0f);
    if (!window.ready()) throw std::runtime_error("no Prax window");

    const auto call = [&](const char* module, const char* fn, const std::string& args, std::string& out) {
        std::string error;
        if (host.call_into(module, fn, args, out, error, nullptr)) return true;
        out = error;
        return false;
    };
    std::size_t drawn = 0, failures = 0, line_number = 0;
    double time = 1.0;
    const auto draw = [&](const std::string& what, const std::string& layer) {
        for (const char* name : {"frame:conversation", "frame:help", "frame:archive", "frame:a secret", "frame:locked, asking"}) {
            std::string answer, error;
            jl::JsonValue frame;
            bool ok = call("probe.star", "ask", "[" + jl::json_escape(name) + "," + layer + "]", answer);
            error = answer;
            if (ok) {
                ok = jl::parse_json(answer, frame, error) && frame.as_object() != nullptr &&
                     window.set_theme(jl::json_dump(frame.as_object()->at("theme")), error) &&
                     window.frame(jl::json_dump(frame.as_object()->at("view")), time += 0.1, 1000.0f, 780.0f, error);
            }
            ++drawn;
            if (!ok && ++failures <= 40)
                std::fprintf(stderr, "FAILED: %s, %s: %s\n", what.c_str(), name, error.substr(0, 300).c_str());
        }
    };
    // Whether nexus_ui takes the value, as far as its range goes.
    const auto settable = [&](const std::string& layer, const std::string& key_json) {
        std::string said;
        return call("scripts/views/window_settings.star", "check_layer", "[" + layer + "," + key_json + "]", said) &&
               said.find("\"ok\":true") != said.npos;
    };
    draw("as shipped", "{}");
    // Each end of each range, and the sizes that are made of two settings.
    std::string ends, why;
    jl::JsonValue list;
    if (!call("scripts/views/window_settings.star", "range_ends", "[]", ends) || !jl::parse_json(ends, list, why) || list.as_array() == nullptr)
        throw std::runtime_error("the ranges: " + ends + why);
    std::vector<std::string> pairs{R"({"ui_style":{"body_size":100,"heading_scale":30}})", R"({"ui_style":{"body_size":700,"title_scale":1.4}})",
                                   R"({"ui_style":{"line_pitch":3000}})", R"({"ui_style":{"body_size":100,"list_column_em":1500}})",
                                   R"({"ui_style":{"label_size":500,"small_line_height":20}})"};
    for (const auto& end : *list.as_array()) {
        pairs.push_back(layer_of(jl::json_dump(end.as_array()->at(0)), jl::json_dump(end.as_array()->at(1))));
    }
    for (std::size_t i = first; i < pairs.size(); i += step) {
        if (settable(pairs[i], "\"ui_style\"") && settable(pairs[i], "\"\"")) draw(pairs[i], pairs[i]);
    }
    std::ifstream in(repo / "tests/fixtures/v1-parity/window-settings/answers.tsv");
    for (std::string line; std::getline(in, line);) {
        const auto a = line.find('\t'), b = line.rfind('\t');
        if (line.substr(b + 1) != "ok" || line_number++ % step != first) continue;
        const std::string key = line.substr(0, a), value = line.substr(a + 1, b - a - 1), layer = layer_of(key, value);
        if (!settable(layer, key)) continue;
        std::string says;
        if (!call("probe.star", "says", "[" + layer + "]", says) || says != "true") continue;
        draw(key + " = " + value.substr(0, 80), layer);
    }
    std::printf("%zu frames drawn, %zu failed\n", drawn, failures);
    return drawn > 5 && failures == 0 ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 3) return 2;
    try {
        return run(std::strtoul(argv[1], nullptr, 10), std::strtoul(argv[2], nullptr, 10));
    } catch (const std::exception& e) {
        std::fprintf(stderr, "app_window_prax_settings_test: %s\n", e.what());
        return 1;
    }
}
