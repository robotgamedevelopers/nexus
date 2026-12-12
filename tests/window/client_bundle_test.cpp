// The window's side of the client UI bundle from the server (src/client_bundle.h, models/UiBundle.tla Deliver): a
// bundle the server sends is checked by the window's own validator before anything is written, written whole as the
// applied bundle when taken, and adopted with the person's layer on top; one it refuses is never written, its own file
// and rules stay, and the verdict beside them names the refused bundle's stamp (the policy runtime's, which this checks
// against sync::uiBundleStamp) and why; one it refused is not checked again; the person's own edit on this machine
// stands until the next connect. takeServerBundle is the synchronous step the window's thread runs: no thread, no clock,
// no network; the files are in the test's own working directory.

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include "client_bundle.h"
#include "policy/host.h"
#include "policy/stale.h"
#include "sync/ui_bundle.h"
#include "window_app.h"

namespace {

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

using Step = nexus::sync::UiBundleWindow::Step;

const std::string kHome = ".";

std::string read(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}

bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

// The packaged client bundle with `settings` (JSON members) at the end of its config, where a later member wins.
std::string with(const std::string& packaged, const std::string& settings) {
    std::string text = packaged;
    if (text.size() < 2 || text.compare(text.size() - 2, 2, "}}") != 0) {
        std::fprintf(stderr, "the packaged bundle does not end with its config\n");
        ++failures;
        return text;
    }
    text.insert(text.size() - 2, "," + settings);
    return text;
}

nexus::ServerBundleOutcome take(const std::string& bytes, nexus::sync::UiBundleWindow& decision) {
    const auto bundle = nexus::sync::makeUiBundle(bytes);
    const auto o = nexus::takeServerBundle(kHome, *bundle, decision);
    std::printf("%s: %s%s%s\n", bundle->stamp.c_str(), nexus::sync::stepName(o.step),
        o.step == Step::Check ? (o.taken ? ", taken" : ", not taken: ") : "", o.why.c_str());
    return o;
}

} // namespace

int main() {
    for (const char* f : {"policy.bundle.json", "policy.verdict.json", "ui-layer.json", "policy.bundle.json.server"})
        std::filesystem::remove(f);
    std::string why;
    const std::string packaged = nexus::policy::packagedBundle("client", why);
    CHECK(why.empty() && !packaged.empty());
    const std::string linear = with(packaged, R"("prompt_style":{"caret_motion":"linear"})");
    // Refused: a value the window cannot take, in a setting the person's layer below does not set (one it sets wins).
    const std::string wobbly = with(packaged, R"("prompt_style":{"caret_motion":"wobbly"})");

    // The person's own layer, which the server's bundle never touches: it stays on top.
    const std::string layer = R"({"version":1,"settings":{"transcript_style":{"scanner_motion":"linear"}}})";
    std::ofstream("ui-layer.json") << layer;

    // A window with no bundle file of its own links (its Hello says none) and is sent the server's: checked, written.
    nexus::sync::UiBundleWindow decision;
    decision.connected(nexus::localBundleStamp(kHome));
    CHECK(decision.base().empty());
    auto o = take(linear, decision);
    CHECK(o.step == Step::Check && o.taken);
    CHECK(read("policy.bundle.json") == linear);
    CHECK(!std::filesystem::exists("policy.bundle.json.server"));
    CHECK(nexus::localBundleStamp(kHome) == nexus::sync::uiBundleStamp(linear));
    CHECK(read("ui-layer.json") == layer);
    // Adopted as the window's reader adopts it: the server's rule and the person's layer, both.
    {
        nexus::policy::Host host("client");
        CHECK(host.adopt("./policy.bundle.json", why) != 0 && why.empty());
        nexus::WindowApplication window;
        window.update(host, "ai", "", true, false, 0, 1, "", {}, false, {}, "{}");
        CHECK(window.surface.prompt.caretMotion == nexus::Motion::Linear);       // the server's
        CHECK(window.transcriptStyle.scannerMotion == nexus::Motion::Linear);    // the person's
    }

    // The same again (a new link sends it afresh): in sync, nothing written.
    o = take(linear, decision);
    CHECK(o.step == Step::InSync);

    // A bundle the window's validator refuses (a newer server's setting this window cannot take): never written; the
    // window's file stays, and the verdict names that bundle's stamp, refused, and why.
    o = take(wobbly, decision);
    CHECK(o.step == Step::Check && !o.taken && has(o.why, "caret_motion"));
    CHECK(read("policy.bundle.json") == linear);
    CHECK(!std::filesystem::exists("policy.bundle.json.server"));
    const std::string verdict = read("policy.verdict.json");
    std::printf("verdict: %s\n", verdict.c_str());
    CHECK(has(verdict, "\"bundle\":\"" + nexus::sync::uiBundleStamp(wobbly) + "\""));   // the runtime's stamp is ours
    CHECK(has(verdict, "\"applied\":false") && has(verdict, "caret_motion"));
    // Sent again: refused before, not checked again.
    o = take(wobbly, decision);
    CHECK(o.step == Step::Refused);

    // One that does not compile: not taken, and nothing written.
    o = take("not a bundle", decision);
    CHECK(o.step == Step::Check && !o.taken && !o.why.empty());
    CHECK(read("policy.bundle.json") == linear);

    // The person applies their own on this machine: it stands over the server's until the window links again.
    std::ofstream("policy.bundle.json", std::ios::trunc) << packaged;
    o = take(linear + "\n", decision);
    CHECK(o.step == Step::Kept);
    CHECK(read("policy.bundle.json") == packaged);
    // The same local edit made *after* checking the candidate, before publishing it.
    std::ofstream("policy.bundle.json.server") << linear;
    CHECK(!nexus::policy::publishServerBundle(kHome, nexus::sync::uiBundleStamp(linear), why));
    CHECK(why.empty() && read("policy.bundle.json") == packaged);
    std::filesystem::remove("policy.bundle.json.server");

    // The next link agrees on it (its Hello says it), and the server's is taken then.
    decision.connected(nexus::localBundleStamp(kHome));
    o = take(linear + "\n", decision);
    CHECK(o.step == Step::Check && o.taken);
    CHECK(read("policy.bundle.json") == linear + "\n");
    CHECK(read("ui-layer.json") == layer);

    for (const char* f : {"policy.bundle.json", "policy.verdict.json", "ui-layer.json", "policy.bundle.lock"})
        std::filesystem::remove(f);
#ifndef _WIN32
    // A symlink is neither an announced base nor a file the server may replace.
    std::ofstream("link-target") << packaged;
    std::filesystem::create_symlink("link-target", "policy.bundle.json");
    CHECK(nexus::localBundleStamp(kHome).empty());
    decision.connected({});
    o = take(linear, decision);
    CHECK(!o.taken && !o.why.empty());
    CHECK(std::filesystem::is_symlink("policy.bundle.json") && read("link-target") == packaged);
    for (const char* f : {"policy.bundle.json", "link-target", "policy.bundle.lock"})
        std::filesystem::remove(f);
#endif
    if (failures != 0) {
        std::fprintf(stderr, "client_bundle_test: %d failures\n", failures);
        return 1;
    }
    std::printf("client_bundle_test: ok\n");
    return 0;
}
