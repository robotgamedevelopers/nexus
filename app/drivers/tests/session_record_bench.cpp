// What keeping a session costs as its transcript grows: bytes handed to the kernel and time, for each kind of event, on
// the real store and the real file system (Linux: /proc/self/io). Not a test: it judges nothing but a refused write.
//   app_drivers_session_record_bench <scratch dir> <MB>...
#include "sessions.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

using namespace nexus::app::drivers;
namespace st = nexus::app::store;

namespace {

void need(const Status& s, const char* what) {
    if (s.is_ok()) return;
    std::printf("  %s REFUSED: %s\n", what, s.message().c_str());
    std::fflush(stdout);
    std::exit(1);
}

unsigned long long written() {
    std::ifstream in("/proc/self/io");
    std::string name;
    unsigned long long n = 0;
    while (in >> name >> n) {
        if (name == "wchar:") return n;
    }
    return 0;
}

std::unique_ptr<DriverSessionManager> manager(st::Store& store, MockProcessHost& host) {
    std::unique_ptr<DriverSessionManager> mgr;
    need(DriverSessionManager::open(store, host, "guid", "/srv", mgr), "open");
    mgr->set_wall_wrapper([](const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>&, std::vector<int>&) {
        return Status::ok();
    });
    mgr->set_admin_authority([](const std::string&) { return true; });
    return mgr;
}

struct Cost {
    std::vector<double> ms;
    unsigned long long bytes = 0;
    template <class F>
    void time(F&& f) {
        const auto b = written();
        const auto t = std::chrono::steady_clock::now();
        f();
        ms.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count());
        bytes += written() - b;
    }
    void say(const char* what) {
        std::sort(ms.begin(), ms.end());
        std::printf("  %-28s %12.0f bytes each  median %9.2f ms  worst %9.2f ms  (%zu)\n", what,
                    static_cast<double>(bytes) / static_cast<double>(ms.size()), ms[ms.size() / 2], ms.back(), ms.size());
        std::fflush(stdout);
    }
};

void run(const std::string& dir, unsigned mb) {
    std::printf("transcript %u MB\n", mb);
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    auto fs = st::make_os_fs();
    std::unique_ptr<st::Store> store;
    need(st::Store::open(*fs, dir + "/store", st::OpenOptions{}, store), "store");
    MockProcessHost host;
    {
        auto mgr = manager(*store, host);
        SessionConfig cfg;
        cfg.session_id = "7";
        cfg.ai_name = "emma";
        cfg.harness = Harness::Mock;
        cfg.binary = "/bin/fixture";
        cfg.account_home = "/srv/fixture-account";
        cfg.include_project_tools = false;
        need(mgr->create_or_update_session(cfg), "session");
    }
    {   // A long life's transcript, put in the record as the store has always held it.
        const std::string kind(DriverSessionManager::kSessionKind);
        const auto rec = store->get(kind, "7");
        std::string text(rec->value.begin(), rec->value.end());
        const std::string empty = "\"transcript\":[],";
        if (const auto at = text.find(empty); at != std::string::npos) text.erase(at, empty.size());
        std::string items = "\"transcript\":[";
        const std::string words(2000, 'w');
        for (std::size_t i = 0; items.size() < static_cast<std::size_t>(mb) * 1000000u; ++i) {
            if (i != 0) items += ',';
            items += std::string("{\"kind\":\"") + (i % 2 ? "ai" : "user") + "\",\"text\":\"" + words + "\",\"turn\":" + std::to_string(i / 2 + 1) + "}";
        }
        items += "],";
        text.insert(1, items);
        need(store->transact([&](st::Transaction& tx) {
            // A store of a build before the log: there is none, where this build has one.
            if (tx.get("driver_transcript", "7")) {
                if (Status s = tx.erase("driver_transcript", "7"); !s.is_ok()) return s;
            }
            return tx.put(kind, "7", st::Bytes(text.begin(), text.end()), st::SchemaVersion{1, 1, 1});
        }), "seed");
    }
    Cost opening;
    std::unique_ptr<DriverSessionManager> mgr;
    opening.time([&] { mgr = manager(*store, host); });
    opening.say("open the store's sessions");
    std::printf("  held: %zu entries\n", mgr->session("7")->transcript.size());
    mgr.reset();
    Cost again;
    again.time([&] { mgr = manager(*store, host); });
    again.say("open them again");
    Cost first, notice, prompt, chunk, end;
    first.time([&] { need(mgr->append_mid_turn_notice("7", "a first line"), "first notice"); });
    first.say("the first change");
    for (int i = 0; i < 20; ++i) notice.time([&] { need(mgr->append_mid_turn_notice("7", "a line of notice"), "notice"); });
    notice.say("a notice");
    for (int i = 0; i < 10; ++i) {
        std::uint64_t turn = 0;
        prompt.time([&] { need(mgr->submit_prompt("7", "do the next thing", &turn), "prompt"); });
        for (int k = 0; k < 20; ++k) {
            proto::Text t;
            t.turn = turn;
            t.delta = "a few more words of it ";
            host.enqueue_stdout_all(proto::encode_driver_message(t));
            chunk.time([&] { need(mgr->poll_session("7", 0, 1000), "chunk"); });
        }
        proto::Done done;
        done.turn = turn;
        done.outcome = proto::Outcome::Ok;
        host.enqueue_stdout_all(proto::encode_driver_message(done));
        end.time([&] { need(mgr->poll_session("7", 0, 1000), "done"); });
    }
    prompt.say("a prompt");
    chunk.say("a chunk of reply");
    end.say("a turn's end");
    mgr.reset();
    need(store->close(), "close");
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) return 2;
    for (int i = 2; i < argc; ++i) run(argv[1], static_cast<unsigned>(std::atoi(argv[i])));
    std::filesystem::remove_all(argv[1]);
    return 0;
}
