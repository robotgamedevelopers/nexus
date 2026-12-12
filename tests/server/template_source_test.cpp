#include "server/template_source.h"

#include <cstdio>

#define CHECK(condition) do { if (!(condition)) { \
    std::fprintf(stderr, "line %d failed: %s\n", __LINE__, #condition); return 1; \
} } while (false)

int main() {
    using namespace nexus::server;
    using nexus::store::MemFs;
    const std::string origin(32, 'a'), second(32, 'b'), third(32, 'c');
    const std::string first = R"({"version":1,"settings":{"sounds":true,"ui_style":{"zoom":2,"x":[1,"q"]}}})";
    const std::string changed = R"({"version":1,"settings":{"sounds":false,"ui_style":{"zoom":2}}})";
    std::string stamp, why, bytes;
    ClientTemplate doc;
    MemFs base;
    CHECK(base.make_dir("server").is_ok());
    CHECK(getTemplate(base, "server", bytes, why) && bytes.empty());
    CHECK(setTemplate(base, "server", first, origin, stamp, why));
    CHECK(parseTemplate(stamp, doc, why));
    CHECK(doc.origin == origin && doc.revision == 1 && doc.revisions.size() == 3);
    CHECK(doc.leaves.at("ui_style.x") == R"([1,"q"])");
    // The encoder orders object keys, so the input's zoom-before-x spelling must
    // round-trip to the canonical x-before-zoom form with all values unchanged.
    const auto canonical = templateConfig(doc.leaves);
    CHECK(canonical == R"({"version":1,"settings":{"sounds":true,"ui_style":{"x":[1,"q"],"zoom":2}}})");
    decltype(doc.leaves) decoded;
    CHECK(templateLeaves(canonical, decoded, why) && decoded == doc.leaves);
    CHECK(templateConfig({{"x", "1"}, {"x.y", "2"}}).empty());
    const auto initial = stamp;
    base.crash(base.plan_all(false));
    CHECK(getTemplate(base, "server", bytes, why) && bytes == initial);

    // Equivalent promoted settings are idempotent, including after a retry.
    CHECK(setTemplate(base, "server",
                      R"({"settings":{"ui_style":{"x":[1,"q"],"zoom":2},"sounds":true},"version":1})",
                      second, stamp, why));
    CHECK(stamp == initial);
    MemFs updated(base);
    CHECK(setTemplate(updated, "server", changed, second, stamp, why));
    const auto published = stamp;
    CHECK(parseTemplate(published, doc, why));
    CHECK(doc.origin == origin && doc.revision == 2);
    CHECK(doc.revisions.at("ui_style.zoom") == 1 && doc.revisions.at("sounds") == 2);
    CHECK(!doc.leaves.count("ui_style.x") && doc.revisions.at("ui_style.x") == 2);
    CHECK(setTemplate(updated, "server", R"({"version":1,"settings":{}})", third, stamp, why));
    CHECK(parseTemplate(stamp, doc, why) && doc.revision == 3 && doc.leaves.empty());
    CHECK(doc.revisions.at("ui_style.x") == 2 && doc.revisions.at("ui_style.zoom") == 3);
    CHECK(setTemplate(updated, "server", first, second, stamp, why));
    CHECK(parseTemplate(stamp, doc, why) && doc.revisions.at("ui_style.x") == 4);

    // Every cut before create, append, sync, rename or directory sync recovers a whole old or new document.
    for (unsigned step = 1; step <= 5; ++step) {
        for (bool keep : {false, true}) {
            MemFs fs(base);
            fs.fail_at(step);
            CHECK(!setTemplate(fs, "server", changed, second, stamp, why));
            CHECK(stamp.empty() && !why.empty() && fs.crashed());
            fs.crash(fs.plan_all(keep));
            CHECK(getTemplate(fs, "server", bytes, why));
            CHECK(bytes == ((keep && step == 5) ? published : initial));
            CHECK(setTemplate(fs, "server", changed, third, stamp, why) && stamp == published);
            fs.crash(fs.plan_all(false));
            CHECK(getTemplate(fs, "server", bytes, why) && bytes == published);
        }
    }
    // The rename is visible to a restarted process before it is durable. Never let a
    // window acknowledge that revision until a successful directory flush protects it.
    MemFs uncertain(base);
    uncertain.fail_at(5);
    CHECK(!setTemplate(uncertain, "server", changed, second, stamp, why));
    CHECK(uncertain.crashed() && stamp.empty());
    uncertain.exit();  // the OS and its directory cache survive a process exit
    uncertain.fail_at(1);
    bytes = "stale";
    CHECK(!getTemplate(uncertain, "server", bytes, why) && bytes.empty() && !why.empty());
    CHECK(uncertain.crashed());
    uncertain.exit();

    // With no successful offer, a power loss may revert revision 2. Another publication
    // using that number is safe because nobody could acknowledge the old value.
    MemFs lost(uncertain);
    lost.crash(lost.plan_all(false));
    CHECK(getTemplate(lost, "server", bytes, why) && bytes == initial);
    CHECK(setTemplate(lost, "server", R"({"version":1,"settings":{}})", third, stamp, why));
    CHECK(parseTemplate(stamp, doc, why) && doc.revision == 2 && stamp != published);

    // With a successful offer, the next power loss must preserve that exact revision.
    CHECK(getTemplate(uncertain, "server", bytes, why) && bytes == published);
    uncertain.crash(uncertain.plan_all(false));
    CHECK(getTemplate(uncertain, "server", bytes, why) && bytes == published);

    base.fail_sync_at(3);
    CHECK(!setTemplate(base, "server", changed, second, stamp, why) && stamp.empty());
    CHECK(getTemplate(base, "server", bytes, why) && bytes == initial);

    for (const auto* bad : {R"({"version":2,"settings":{}})", R"({"version":1,"settings":{"a.b":1}})",
                            R"({"version":1,"settings":{"a":1,"a":2}})", R"({"version":1,"settings":[]})"}) {
        CHECK(!setTemplate(base, "server", bad, second, stamp, why));
        CHECK(!why.empty() && stamp.empty());
    }
    const auto full = R"({"version":1,"settings":{"x":")" + std::string(65480, 'x') + R"("}})";
    CHECK(full.size() < kMaxTemplateBytes);
    CHECK(!setTemplate(base, "server", full, second, stamp, why));
    CHECK(getTemplate(base, "server", bytes, why) && bytes == initial);
    base.corrupt("server/client-template.json", 0);
    CHECK(!getTemplate(base, "server", bytes, why) && bytes.empty());
    CHECK(!setTemplate(base, "server", changed, second, stamp, why) && stamp.empty());
    return 0;
}
