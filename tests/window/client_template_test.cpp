#include "client_config.h"
#include "client_template.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#define CHECK(condition) do { if (!(condition)) { \
    std::fprintf(stderr, "line %d failed: %s (%s)\n", __LINE__, #condition, why.c_str()); return 1; \
} } while (false)

namespace {
std::string read(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), {});
}
}

int main(int argc, char** argv) {
    if (argc > 1 && (argc != 2 || std::string(argv[1]) != "--receipt-flush")) return 2;
    // Each invocation owns a fresh client directory, also when run beside another copy.
    std::string why;
    std::string home;
    for (int i = 0; i < 1000; ++i) {
        const auto path = "window-" + std::to_string(i);
        if (std::filesystem::create_directory(path)) {
            home = path;
            break;
        }
    }
    CHECK(!home.empty());
    const auto layer = home + "/ui-layer.json";
    const auto history = home + "/ui-layer-history.jsonl";
    const auto receipt = home + "/client-template-0123456789abcdef0123456789abcdef.revision";
    const std::string prefix = R"({"version":1,"origin":"0123456789abcdef0123456789abcdef","revision":)";
    const auto first = prefix + R"(1,"settings":{"overlay_opacity":0.8},"revisions":{"overlay_opacity":1}})";
    if (argc == 2) {
#if defined(__linux__)
        // Only the source writes a receipt here. All files live in the isolated test home.
        CHECK(nexus::rememberTemplate(home, first, why));
        const auto next = prefix + R"(2,"settings":{"overlay_opacity":0.9},"revisions":{"overlay_opacity":2}})";
        CHECK(::setenv("NEXUS_SHIM_FSYNC_FAIL", "file", 1) == 0);
        CHECK(!nexus::rememberTemplate(home, next, why));
        CHECK(read(receipt) == "1");  // Failed file sync must precede rename.
        CHECK(::setenv("NEXUS_SHIM_FSYNC_FAIL", "directory", 1) == 0);
        CHECK(!nexus::rememberTemplate(home, next, why));
        CHECK(read(receipt) == "2");  // The new name is visible, its durability still unknown.
        CHECK(!nexus::rememberTemplate(home, next, why));
        CHECK(!nexus::takeClientTemplate(home, next, why));
        CHECK(::setenv("NEXUS_SHIM_FSYNC_FAIL", "file", 1) == 0);
        CHECK(!nexus::rememberTemplate(home, next, why));
        CHECK(::unsetenv("NEXUS_SHIM_FSYNC_FAIL") == 0);
        CHECK(nexus::rememberTemplate(home, next, why));
        CHECK(nexus::takeClientTemplate(home, next, why));
        CHECK(nexus::rememberTemplate(home, first, why) && read(receipt) == "2");
        CHECK(!std::filesystem::exists(layer) && !std::filesystem::exists(history));
        std::filesystem::remove_all(home);
        return 0;
#else
        return 2;
#endif
    }
    CHECK(nexus::takeClientTemplate(home, first, why));
    CHECK(read(receipt) == "1");
    const auto edit = nexus::clientConfigCall(home,
        R"({"verb":"set","key":"overlay_opacity","value":0.7,"who":"test","ai":"","time":"2026-12-01T00:00:00Z"})");
    CHECK(edit.find(R"("ok":true)") != std::string::npos);
    const auto local = read(layer);
    const auto log = read(history);
    CHECK(nexus::takeClientTemplate(home, first, why));
    CHECK(read(layer) == local && read(history) == log);
    const auto bad = prefix + R"(2,"settings":{"ui_keys":{"dismiss":"other"}},"revisions":{"ui_keys.dismiss":2}})";
    CHECK(!nexus::takeClientTemplate(home, bad, why));
    CHECK(read(layer) == local && read(receipt) == "1");
    const auto third = prefix + R"(3,"settings":{"overlay_opacity":0.8,"transcript_style":{"scanner_motion":"linear"}},)"
        R"("revisions":{"overlay_opacity":1,"transcript_style.scanner_motion":3}})";
    CHECK(nexus::takeClientTemplate(home, third, why));
    CHECK(read(receipt) == "3");
    CHECK(read(layer).find("linear") != std::string::npos && read(layer).find("0.7") != std::string::npos);
    const auto removed = prefix + R"(4,"settings":{},"revisions":{"overlay_opacity":4,"transcript_style.scanner_motion":4}})";
    CHECK(nexus::takeClientTemplate(home, removed, why));
    CHECK(read(receipt) == "4" && read(layer).find("overlay_opacity") == std::string::npos);
    CHECK(nexus::rememberTemplate(home, first, why) && read(receipt) == "4");
    const auto fresh = home + "/source";
    CHECK(std::filesystem::create_directory(fresh));
    CHECK(nexus::rememberTemplate(fresh, first, why));
    CHECK(nexus::takeClientTemplate(fresh, first, why));
    CHECK(!std::filesystem::exists(fresh + "/ui-layer.json"));
    // The wire budget bounds the template only. A valid, larger local override
    // survives a small unrelated update through the real export and apply path.
    const auto largeHome = home + "/large";
    CHECK(std::filesystem::create_directory(largeHome));
    const auto largeLayer = largeHome + "/ui-layer.json";
    const std::string help(65537, 'x');
    {
        std::ofstream out(largeLayer);
        out << R"({"version":1,"settings":{"command_help":{"/example":")" << help << R"("}}})";
        out.close();
        CHECK(out);
    }
    CHECK(nexus::takeClientTemplate(largeHome, first, why));
    const auto merged = read(largeLayer);
    CHECK(merged.find(help) != std::string::npos && merged.find("overlay_opacity") != std::string::npos);
    std::filesystem::remove_all(home);
    return 0;
}
