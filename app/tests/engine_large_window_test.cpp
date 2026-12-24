// Functional, nightly: the server child's own loop (run_unified_l6_side over a local pair, on a thread) and a window with
// 300 MiB of conversation: five sessions of 60 MiB each. The local pair takes every write, so the server's outbox and its
// bound play no part here (app_sync_large_state and app_engine_ssp_sync_test are for those): this holds the size itself. A window that takes the newest entries and
// asks for the rest, as nexus's does, ends with every entry; so does one that takes whole transcripts in one snapshot.
// Every wait has a bound; the times are said and never checked.
#include "app/engine/engine.h"
#include "app/runtime/abi.h"
#include "app/sync/transcript_log.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <stdlib.h>

namespace {

namespace ae = nexus::app::engine;
namespace ci = nexus::core::interface;
namespace cp = nexus::core::platform;
namespace store_ns = nexus::app::store;
namespace sync_ns = nexus::app::sync;
namespace fs = std::filesystem;

constexpr std::uint64_t kSessions[] = {9001, 9002, 9003, 9004, 9005};
constexpr std::size_t kEntries = 960, kText = 64u * 1024u;

std::string text_of(std::uint64_t sid, std::size_t i) {
    std::string s = std::to_string(sid) + "/" + std::to_string(i) + " ";
    s.resize(kText, static_cast<char>('a' + (sid + i) % 26));
    return s;
}

// The window's end of the pair: the channels core relays.
class PairTransport final : public sync_ns::ChannelTransport {
public:
    PairTransport(ci::Session& session, const cp::Handle& conn) : session_(session), conn_(conn) {}
    sync_ns::Status send(const std::string& channel, const void* data, std::size_t size) override {
        const auto* bytes = static_cast<const std::uint8_t*>(data);
        ci::Message m{};
        m.kind = ci::MessageKind::channel;
        const std::uint64_t id = channel == sync_ns::kChannelState ? 256 : channel == sync_ns::kChannelCmd ? 257 : 258;
        m.channel = {ci::ChannelOp::data, id, "app.pair." + channel, {}, {bytes, bytes + size}};
        return session_.send(conn_, m).ok() ? sync_ns::Status::ok()
                                            : sync_ns::Status::make(sync_ns::Code::Closed, "send");
    }
    sync_ns::Status receive(const std::string& channel, void* data, std::size_t capacity, std::size_t& got) override {
        got = 0;
        auto& q = in_["app.pair." + channel];
        while (q.empty()) {
            ci::Message m{};
            bool any = false;
            if (!session_.poll_recv(conn_, m, any).ok()) return sync_ns::Status::make(sync_ns::Code::Closed, "recv");
            if (!any) return sync_ns::Status::ok();
            if (m.kind == ci::MessageKind::channel && !m.channel.payload.empty())
                in_[m.channel.name].push_back(std::move(m.channel.payload));
        }
        auto& first = q.front();
        got = std::min(capacity, first.size() - head_[&q]);
        std::memcpy(data, first.data() + head_[&q], got);
        if ((head_[&q] += got) == first.size()) {
            q.pop_front();
            head_[&q] = 0;
        }
        return sync_ns::Status::ok();
    }

private:
    using Queue = std::deque<std::vector<std::uint8_t>>;
    ci::Session& session_;
    const cp::Handle& conn_;
    std::map<std::string, Queue> in_;
    std::map<const Queue*, std::size_t> head_;
};

bool write_file(const fs::path& path, const std::string& text) {
    std::ofstream out(path);
    out << text;
    return static_cast<bool>(out);
}

const char* fill(const fs::path& state) {
    fs::create_directories(state / "nexus-config");
    if (!write_file(state / "nexus-config/accounts.json",
                    R"({"version":3,"owner":"pat","accounts":[{"name":"fixture","provider":"claude","billing":"subscription"}]})") ||
        !write_file(state / "nexus-config/ais.json",
                    R"({"version":2,"ais":[{"name":"alpha","accounts":["fixture"],"admin":true}]})"))
        return "write the fixtures";
    fs::create_directories(state / "store");
    const auto os = store_ns::make_os_fs();
    std::unique_ptr<store_ns::Store> store;
    if (!store_ns::Store::open(*os, (state / "store").string(), store_ns::OpenOptions{}, store).is_ok()) return "the store";
    for (const std::uint64_t sid : kSessions) {
        sync_ns::TranscriptLog log;
        std::vector<sync_ns::SyncedTranscriptEntry> entries;
        for (std::size_t i = 1; i <= kEntries; ++i) {
            sync_ns::SyncedTranscriptEntry e;
            e.entry_seq = i;
            e.turn_id = i;
            e.sealed = true;
            e.kind = i % 2 ? sync_ns::SyncedTranscriptKind::Person : sync_ns::SyncedTranscriptKind::Ai;
            e.text = text_of(sid, i);
            entries.push_back(std::move(e));
        }
        sync_ns::TranscriptWrites writes;
        if (!log.plan(*store, sid, 0, entries, {}, writes).is_ok()) return "plan a transcript";
        if (!store->transact([&](store_ns::Transaction& tx) { return sync_ns::TranscriptLog::stage(tx, sid, writes); }).is_ok())
            return "write a transcript";
    }
    return store->close().is_ok() ? nullptr : "close the store";
}

const char* show(const fs::path& state, const char* repo_root, bool on_request) {
    ae::EngineConfig config;
    config.state_dir = state.string();
    config.repo_root = repo_root;
    config.day1_bridge_nova_clis = false;
    cp::Handle core_end, app_end;
    if (!cp::local_pair(core_end, app_end).ok()) return "local pair";
    NexusAppRunOptions options{};
    options.struct_size = sizeof(options);
    options.abi_version = NEXUS_APP_ABI_VERSION;
    options.connection_handle = app_end.get();
    std::thread child([&] {
        const int rc = ae::run_unified_l6_side(ci::Side::server, &options, config);
        std::printf("large window: the server ended (%d) %s\n", rc, options.error_buf);
        app_end.reset();
    });
    struct Join {
        cp::Handle& end;
        std::thread& t;
        ~Join() {
            end.reset();
            t.join();
        }
    } join{core_end, child};
    ci::Session session{ci::Role::core};
    ci::Hello hello{};
    if (!session.accept_hello(core_end, hello).ok()) return "the child's hello";
    PairTransport link(session, core_end);
    sync_ns::WindowOptions wo;
    wo.history_on_request = on_request;
    sync_ns::WindowSync win(link, wo);
    if (on_request) {
        for (const std::uint64_t sid : kSessions) win.want_history(sid);
    }
    const auto began = std::chrono::steady_clock::now();
    const auto ms = [&] {
        return static_cast<long long>(
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count());
    };
    bool said = false;
    const auto whole = [&] {
        return win.ready() && std::all_of(std::begin(kSessions), std::end(kSessions),
                                          [&](std::uint64_t sid) { return win.history_first(sid) <= 1; });
    };
    while (!whole()) {
        if (!win.tick().is_ok()) return "the window's link was lost";
        if (win.ready() && !said) {
            std::printf("large window: %s, ready after %lld ms\n", on_request ? "asking" : "whole", ms());
            said = true;
        }
        if (ms() > 240000) return "the window has everything in four minutes";
        std::this_thread::sleep_for(std::chrono::microseconds(100));
    }
    std::printf("large window: %s, everything after %lld ms\n", on_request ? "asking" : "whole", ms());
    std::size_t shown = 0;
    for (const std::uint64_t sid : kSessions) {
        std::uint64_t open = 0;
        std::vector<sync_ns::SyncedTranscriptEntry> entries;
        if (!sync_ns::read_session_transcript(win, sid, open, entries) || entries.size() != kEntries)
            return "every entry of a session";
        for (std::size_t i = 0; i < entries.size(); ++i) {
            if (entries[i].text != text_of(sid, i + 1)) return "an entry's words";
            shown += entries[i].text.size();
        }
    }
    return shown > 256u * 1024u * 1024u ? nullptr : "more than the bound was shown, or nothing is proven";
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    std::string dir = (fs::current_path() / "nexus-large-window-XXXXXX").string();
    if (::mkdtemp(dir.data()) == nullptr) return 2;
    const char* failed = fill(fs::path(dir));
    if (!failed) failed = show(fs::path(dir), argv[1], true);
    if (!failed) failed = show(fs::path(dir), argv[1], false);
    std::error_code ec;
    fs::remove_all(dir, ec);
    if (failed) {
        std::fprintf(stderr, "large window: FAILED: %s\n", failed);
        return 1;
    }
    std::printf("large window: 300 MiB shown, asked for and whole\n");
    return 0;
}
