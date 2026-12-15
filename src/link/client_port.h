// The window's frame's view of its link to nexus-server (link_port.h LinkPort) over the link's thread
// (link/client.h): poll copies the latest snapshot under the link's lock, and send queues an action and nudges the
// thread through a non-blocking pipe. Neither waits on the network.

#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <utility>

#include "build_parts.h"
#include "link_port.h"
#include "link/client.h"

namespace nexus::link {

class ClientPort final : public LinkPort {
public:
    explicit ClientPort(ClientLink::Options options) : bootstrap_(options.bootstrap), wake_(options.wake),
        run_(linkRunner(options.run)), link_(std::make_unique<ClientLink>(std::move(options))) {}

    bool poll(LinkState* out) override {
        const bool changed = link_->poll(&latest_);
        sync::Sessions sessions = latest_.sessions;
        bool restored = false;
        for (auto it = pages_.begin(); it != pages_.end();) {
            auto& job = it->second;
            if (!job.result.valid() || job.result.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
                ++it;
                continue;
            }
            auto entries = job.result.get();
            const auto* live = sessions.find(it->first);
            if (live && live->info.contextEpoch == job.epoch && !entries.empty()) {
                job.prefix.insert(job.prefix.end(), entries.begin(), entries.end());
                if (job.prefix.size() >= live->first) {
                    job.prefix.resize(static_cast<std::size_t>(live->first));
                    job.prefix.insert(job.prefix.end(), live->entries.begin(), live->entries.end());
                    auto full = std::make_shared<sync::SessionView>(*live);
                    full->first = 0;
                    full->entries = std::move(job.prefix);
                    auto all = sessions.sessions();
                    for (auto& view : all) if (view->id == full->id) view = full;
                    sessions.replaceSessions(std::move(all));
                    restored = true;
                    it = pages_.erase(it);
                    continue;
                }
            } else {
                job.retry = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            }
            ++it;
        }
        for (auto& [id, job] : pages_) {
            const auto* live = sessions.find(id);
            if (live && live->first && latest_.phase == sync::LinkPhase::Connected)
                requestHistory(id, live->info.contextEpoch, live->first);
        }
        if (!changed && !restored) return false;
        out->phase = latest_.phase;
        out->problem = latest_.problem;
        out->heardMsAgo = latest_.heardMsAgo;
        out->loopback = latest_.loopback;
        out->refused = latest_.refused;
        out->capabilitiesKnown = latest_.phase == sync::LinkPhase::Connected;
        out->serverCapabilities = latest_.serverCapabilities;
        out->sessions = std::move(sessions);
        return true;
    }

    void requestHistory(sync::SessionId id, std::uint64_t epoch, std::uint64_t before) override {
        auto& job = pages_[id];
        if (job.result.valid()) return;
        if (job.epoch != epoch) job = {};
        if (std::chrono::steady_clock::now() < job.retry) return;
        job.epoch = epoch;
        std::packaged_task fetch([b = bootstrap_, run = run_, stop = stopping_, id, epoch, before, start = job.prefix.size()]() mutable {
            std::vector<sync::EntryRef> entries;
            auto verb = std::find(b.command.begin(), b.command.end(), "new");
            if (verb == b.command.end()) return entries;
            *verb = "history-page";
            b.command.insert(b.command.end(), {std::to_string(id), std::to_string(epoch), ""});
            b.client.clear();
            while (!stop->load() && start + entries.size() < before) {
                const auto offset = start + entries.size();
                b.command.back() = std::to_string(offset);
                const auto result = run(bootstrapCommand(b), b.timeoutSeconds);
                if (result.end != CommandResult::End::Exited || result.code || result.out.empty()) break;
                sync::Sessions decoded;
                try { decoded.apply_string(result.out); }
                catch (const std::exception&) { break; }
                const auto* page = decoded.find(id);
                if (!page || page->first != offset || page->info.contextEpoch != epoch || page->entries.empty()) break;
                entries.insert(entries.end(), page->entries.begin(), page->entries.end());
            }
            return entries;
        });
        job.result = fetch.get_future();
        job.worker = std::async(std::launch::async, [fetch = std::move(fetch), wake = wake_]() mutable {
            fetch();
            if (wake) wake();
        });
    }

    bool startVault(sync::SessionId id, const std::string& ai, const std::string& slot, const std::string& action,
                    const std::string& name, sync::SecretValue input) override {
        if (vault_.valid()) {
            if (vault_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return false;
            vault_.get();
        }
        auto b = bootstrap_;
        const auto verb = std::find(b.command.begin(), b.command.end(), "new");
        if (verb == b.command.end()) return false;
        *verb = "vault-window";
        b.client.clear();
        b.command.insert(b.command.end(), {std::to_string(id), ai, slot, action});
        if (!name.empty()) b.command.push_back(name);
        auto cmd = bootstrapCommand(b);
        if (!b.local) cmd.arguments.insert(cmd.arguments.begin(), {"-o", "StrictHostKeyChecking=yes"});
        reply_ = std::make_shared<VaultReply>();
        vault_ = std::async(std::launch::async, [run = run_, cmd, timeout = b.timeoutSeconds, action,
                                                input = std::move(input), reply = std::weak_ptr<VaultReply>(reply_), wake = wake_]() mutable {
            CommandResult r;
            if (action == "set") {
#if NEXUS_PROCESSES
                r = runCommandWithInput(cmd, timeout, input.bytes());
#endif
            } else {
                r = run(cmd, timeout);
            }
            input.clear();
            sync::SecretValue value;
            const auto end = r.out.find('\n');
            bool ok = r.end == CommandResult::End::Exited && r.code == 0 && end != r.out.npos &&
                r.out.size() - end - 1 <= 65536 &&
                r.out.compare(0, end, "NEXUS-VAULT " + std::to_string(r.out.size() - end - 1)) == 0;
            if (ok) value = sync::SecretValue(std::string_view(r.out).substr(end+1));
            sync::wipeBytes(r.out);
            sync::wipeBytes(r.err);
            if (auto dest = reply.lock()) {
                {
                    std::lock_guard guard(dest->mutex);
                    dest->value = std::move(value);
                    dest->ok = ok;
                    dest->ready = true;
                }
                if (wake) wake();
            }
        });
        return true;
    }

    void cancelVault() override { reply_.reset(); }

    bool finishVault(sync::SecretValue& value, bool& ok) override {
        if (!reply_) return false;
        {
            std::lock_guard guard(reply_->mutex);
            if (!reply_->ready) return false;
            value = std::move(reply_->value);
            ok = reply_->ok;
        }
        reply_.reset();
        return true;
    }

    std::uint64_t send(sync::Action action) override { return link_->send(std::move(action)); }

    // `nexus-server reply-image <session> <path>` over the bootstrap's ssh, as a history page is asked, on a thread of
    // its own (server/reply_image.h). Exit 0 is the bytes; 3 the server's refusal, its reason on standard error; 1 or
    // 2 a server too old to know the command; anything else, the server not reached.
    void requestImage(sync::SessionId session, const std::string& path) override {
        ImageRef ref{session, path};
        std::packaged_task fetch([b = bootstrap_, run = run_, ref]() mutable {
            ImageFetch out{ref, ImageAnswer::Unreached, {}};
            auto verb = std::find(b.command.begin(), b.command.end(), "new");
            if (verb == b.command.end()) {
                out.how = ImageAnswer::Refused;
                out.payload = "the server command this window runs has no `new` to ask images in place of";
                return out;
            }
            *verb = "reply-image";
            b.command.insert(b.command.end(), {std::to_string(ref.session), ref.path});
            b.client.clear();
            auto result = run(bootstrapCommand(b), std::max(b.timeoutSeconds, 30));
            auto line = result.err.substr(0, 400);
            while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
            if (const auto cut = line.rfind('\n'); cut != std::string::npos) line = line.substr(cut + 1);
            if (result.end == CommandResult::End::Exited && result.code == 0 && !result.out.empty()) {
                out.how = ImageAnswer::Bytes;
                out.payload = std::move(result.out);
            } else if (result.end == CommandResult::End::Exited && result.code == 3) {
                out.how = ImageAnswer::Refused;
                out.payload = line;
            } else if (result.end == CommandResult::End::Exited && (result.code == 1 || result.code == 2)) {
                out.how = ImageAnswer::Refused;
                out.payload = "the server's nexus-server sends no images (it is older than this window, or not "
                    "running)" + (line.empty() ? std::string() : ": " + line);
            } else {
                out.payload = line;
            }
            return out;
        });
        ImageJob job;
        job.result = fetch.get_future();
        job.worker = std::async(std::launch::async, [fetch = std::move(fetch), wake = wake_]() mutable {
            fetch();
            if (wake) wake();
        });
        images_.push_back(std::move(job));
    }

    // `nexus-server archived-page <ai> <before>` over the bootstrap's ssh, as a history page is asked, on a thread of its
    // own (sync/hub.h Hub::archivedPage). Exit 0 is the page; 1 or 2 a server too old to know the command, or none
    // running; anything else, the server not reached.
    void requestArchived(const std::string& ai, sync::SessionId before) override {
        std::packaged_task fetch([b = bootstrap_, run = run_, ai, before]() mutable {
            auto verb = std::find(b.command.begin(), b.command.end(), "new");
            if (verb == b.command.end())
                return ArchivedPage{ai, before, {}, true,
                    "the server command this window runs has no `new` to ask archived sessions in place of"};
            *verb = "archived-page";
            b.command.insert(b.command.end(), {ai, std::to_string(before)});
            b.client.clear();
            const auto result = run(bootstrapCommand(b), b.timeoutSeconds);
            if (result.end == CommandResult::End::Exited && result.code == 0 && !result.out.empty())
                return archivedPageOf(ai, before, result.out);
            if (result.end == CommandResult::End::Exited && (result.code == 1 || result.code == 2))
                return ArchivedPage{ai, before, {}, true, "the server lists no archived sessions (it is older than "
                    "this window, or not running)"};
            return ArchivedPage{ai, before, {}, true, "the server was not reached for its archived sessions"};
        });
        ArchivedJob job;
        job.result = fetch.get_future();
        job.worker = std::async(std::launch::async, [fetch = std::move(fetch), wake = wake_]() mutable {
            fetch();
            if (wake) wake();
        });
        archivedJobs_.push_back(std::move(job));
    }

    std::vector<ArchivedPage> takeArchived() override {
        std::vector<ArchivedPage> done;
        while (!archivedJobs_.empty() &&
                archivedJobs_.front().result.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            done.push_back(archivedJobs_.front().result.get());
            archivedJobs_.erase(archivedJobs_.begin());
        }
        return done;
    }

    std::vector<ImageFetch> takeImages() override {
        std::vector<ImageFetch> done;
        for (auto it = images_.begin(); it != images_.end();) {
            if (it->result.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
                ++it;
                continue;
            }
            done.push_back(it->result.get());
            it = images_.erase(it);
        }
        return done;
    }

    // Ends the link: mosh's shutdown, so the server ends this session (up to two seconds, at quit).
    ~ClientPort() override { stopping_->store(true); }
    void close() { stopping_->store(true); pages_.clear(); images_.clear(); archivedJobs_.clear(); link_.reset(); }

private:
    struct HistoryJob {
        std::uint64_t epoch = 0;
        std::vector<sync::EntryRef> prefix;
        std::future<std::vector<sync::EntryRef>> result;
        std::future<void> worker;
        std::chrono::steady_clock::time_point retry;
    };
    std::shared_ptr<std::atomic<bool>> stopping_ = std::make_shared<std::atomic<bool>>(false);
    struct VaultReply {
        std::mutex mutex;
        sync::SecretValue value;
        bool ready = false, ok = false;
    };
    std::shared_ptr<VaultReply> reply_;
    std::future<void> vault_;
    Bootstrap bootstrap_;
    std::function<void()> wake_;
    CommandRunner run_;   // the link's (ClientLink::Options run)
    std::map<sync::SessionId, HistoryJob> pages_;
    struct ImageJob {
        std::future<ImageFetch> result;
        std::future<void> worker;
    };
    std::vector<ImageJob> images_;
    struct ArchivedJob {
        std::future<ArchivedPage> result;
        std::future<void> worker;
    };
    std::vector<ArchivedJob> archivedJobs_;     // in the order asked; taken in that order
    ClientLink::Snapshot latest_;
    std::unique_ptr<ClientLink> link_;
};

} // namespace nexus::link
