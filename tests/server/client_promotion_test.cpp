// Real promotion decisions and fake client, storage and transport. No clock, home, network or filesystem
// in unit mode. The trace enumerates each possible outcome of both round trips.
#include "server/client_promotion.h"
#include "server/template_source.h"
#include "client_template_plan.h"
#include "sync/template_receipt.h"

#include <cstdio>
#include <fstream>
#include <string>

namespace {

using Promotion = nexus::server::ClientPromotion;
const std::string kConfig = R"({"version":1,"settings":{"overlay_opacity":0.75}})";
const std::string kExport = R"({"ok":true,"config":)" + kConfig + "}";
const std::string kStamp = R"({"revision":3})";
constexpr auto kAck = R"({"ok":true})";
constexpr auto kRefused = R"({"ok":false})";

int failures = 0;
#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "FAIL %d: %s\n", __LINE__, #expr); ++failures; } } while (0)

void unit() {
    Promotion bad;
    CHECK(!bad.start("  ", "", "").error.empty());
    CHECK(!bad.start("sam", "name", "").error.empty());
    CHECK(!bad.start("sam", "", kConfig).error.empty());

    for (const auto* answer : {"", "{}", kRefused, kAck, R"({"ok":false,"config":{"version":1,"settings":{}}})",
                               R"({"ok":true,"config":{"version":true,"settings":{}}})",
                               R"({"ok":true,"config":{"version":1,"settings":[]}})",
                               R"({"ok":true,"config":{"version":1,"settings":{},"extra":1}})"}) {
        Promotion p;
        CHECK(p.start("sam", "", "").request == R"({"verb":"export"})");
        bool called = false;
        auto step = p.reply(answer, [&](const auto&, auto&, auto&) { called = true; return true; });
        CHECK(!called && step.request.empty() && !step.error.empty());
    }
    Promotion p;
    CHECK(!p.start("sam", "", "").request.empty());
    CHECK(!p.start("sam", "", "").error.empty());
    int writes = 0;
    const auto publish = [&](const auto& config, auto& stamp, auto&) {
        CHECK(config == kConfig);
        ++writes;
        stamp = kStamp;
        return true;
    };
    const auto remember = p.reply(kExport, publish);
    CHECK(remember.request == R"({"verb":"remember_template","stamp":{"revision":3}})");
    std::string received;
    CHECK(nexus::sync::receiptStamp(remember.request, received) && received == kStamp);
    CHECK(!nexus::sync::receiptStamp("", received));
    CHECK(!nexus::sync::receiptStamp(kExport, received));
    CHECK(!nexus::sync::receiptStamp(remember.request + "x", received));
    const auto done = p.reply(kAck, publish);
    CHECK(done.request.empty() && done.error.empty() && !done.receipt.empty());
    CHECK(done.receipt.find("overlay_opacity") == std::string::npos);
    CHECK(!p.reply(kExport, publish).error.empty());
    CHECK(writes == 1);
}

// The source can keep an edit made after export. A second window gets the update at its next
// connection. Only the template and its per-field revisions survive the server restart.
void twoWindows() {
    using namespace nexus::server;
    nexus::store::MemFs fs;
    CHECK(fs.make_dir("server").is_ok());
    Promotion p;
    CHECK(!p.start("sam", "", "").request.empty());
    auto publish = [&](const auto& config, auto& stamp, auto& why) {
        return setTemplate(fs, "server", config, std::string(32, 'a'), stamp, why);
    };
    auto remember = p.reply(kExport, publish);
    std::string stamp;
    CHECK(nexus::sync::receiptStamp(remember.request, stamp));
    std::string why;
    ClientTemplate published;
    CHECK(parseTemplate(stamp, published, why));
    CHECK(published.revision == 1);
    const auto seen = published.revision;
    CHECK(!p.reply(kAck, publish).receipt.empty());
    const nexus::ClientSettings source{{"overlay_opacity", "0.5"}}, peer{{"other", "true"}};
    fs.crash(fs.plan_all(false));
    std::string disk;
    CHECK(getTemplate(fs, "server", disk, why) && disk == stamp);
    ClientTemplate offered;
    CHECK(parseTemplate(disk, offered, why));
    CHECK(nexus::withTemplate(source, offered, seen) == source);
    const nexus::ClientSettings expected{{"other", "true"}, {"overlay_opacity", "0.75"}};
    CHECK(nexus::withTemplate(peer, offered, 0) == expected);
}

// Each row is a complete exchange. A new instance per row prevents a previous stamp leaking into the next.
// In faulty mode a failed publication returns a stamp anyway, like acknowledging before a durable write.
void exercise(std::ostream* trace, bool faulty) {
    int count = 0;
    for (int source = 0; source < 3; ++source) {
        for (int disk = 0; disk < 2; ++disk) {
            for (int ack = 0; ack < 3; ++ack) {
                Promotion p;
                const auto begin = p.start("sam", "", "");
                bool attempted = false;
                bool committed = false;
                const auto publish = [&](const auto&, auto& stamp, auto& why) {
                    attempted = true;
                    committed = disk != 0;
                    stamp = kStamp;
                    if (!committed) why = "write failed";
                    return committed || faulty;
                };
                auto result = source == 0 ? p.lost() : p.reply(source == 1 ? kRefused : kExport, publish);
                const bool remember = !result.request.empty();
                if (remember) result = ack == 0 ? p.lost() : p.reply(ack == 1 ? kRefused : kAck, publish);
                const bool reported = !result.receipt.empty();
                const bool uncertain = result.receipt.find("did not confirm") != std::string::npos;
                if (!trace) {
                    CHECK(!begin.request.empty());
                    CHECK(attempted == (source == 2));
                    CHECK(remember == committed && reported == committed);
                    CHECK(uncertain == (committed && ack != 2));
                    CHECK(!result.error.empty() == !committed);
                    CHECK(!p.reply(kExport, publish).error.empty());
                } else {
                    if (count++) *trace << ",\n";
                    *trace << "[source |-> " << source << ", disk |-> " << disk << ", ack |-> " << ack
                           << ", asked |-> " << !begin.request.empty() << ", attempted |-> " << attempted
                           << ", committed |-> " << committed << ", remember |-> " << remember
                           << ", reported |-> " << reported << ", uncertain |-> " << uncertain
                           << ", error |-> " << !result.error.empty() << "]";
                }
            }
        }
    }
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 1) {
        unit();
        twoWindows();
        exercise(nullptr, false);
        return failures ? 1 : 0;
    }
    if ((argc != 4 && argc != 5) || std::string(argv[2]) != "18" ||
        (argc == 5 && std::string(argv[4]) != "--faulty-early")) return 2;
    std::ofstream file(argv[3]);
    file << "---- MODULE ClientPromotionData ----\nTrace == <<\n";
    exercise(&file, argc == 5);
    file << "\n>>\n====\n";
    file.close();
    return file ? 0 : 1;
}
