#include "client_bundle.h"
#include "sync/template_receipt.h"
#include "client_template.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <utility>

#include "client_config.h"
#include "policy/host.h"
#include "window_app.h"

namespace nexus {

namespace {
constexpr const char* kBundleFile = "/policy.bundle.json";
// Where a bundle from the server waits while it is checked: beside the applied one, so that the person's layer
// beside it (ui-layer.json) is the one it is checked with and the rename that takes it stays on one file system.
constexpr const char* kIncomingFile = "/policy.bundle.json.server";

bool readAll(const std::string& path, std::string* out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    out->assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return !in.bad();
}

bool writeAll(const std::string& path, const std::string& bytes, std::string* why) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    out.flush();
    if (!out) {
        *why = "could not write " + path;
        return false;
    }
    return true;
}
} // namespace

std::string localBundleStamp(const std::string& home) {
    std::string bytes;
    if (home.empty() || !readAll(home + kBundleFile, &bytes)) return {};
    return sync::uiBundleStamp(bytes);
}

ServerBundleOutcome takeServerBundle(const std::string& home, const sync::UiBundle& bundle,
                                     sync::UiBundleWindow& decision) {
    ServerBundleOutcome out;
    const std::string local = localBundleStamp(home);
    out.step = decision.got(bundle.stamp, local);
    if (out.step != sync::UiBundleWindow::Step::Check) return out;
    const std::string incoming = home + kIncomingFile;
    std::error_code ec;
    if (!writeAll(incoming, bundle.bytes, &out.why)) {
        std::filesystem::remove(incoming, ec);
        return out;     // not refused: nothing was checked, and the next link sends it again
    }
    // The window's own validator, as a bundle applied on this machine meets it: compiled with the person's layer.
    policy::Host host("client");
    bool ok = host.adopt(incoming, out.why) != 0;
    if (!ok && out.why.empty()) out.why = "the policy did not compile";
    if (ok) {
        out.why = windowPolicyProblem(host);
        ok = out.why.empty();
        // Refused: said beside the bundle for its stamp, as for an edit the window refuses (Host::verdict).
        if (!ok) {
            if (const auto failed = host.verdict(false, out.why); !failed.empty())
                std::fprintf(stderr, "nexus: client policy verdict: %s\n", failed.c_str());
        }
    }
    if (!ok) {
        std::filesystem::remove(incoming, ec);
        decision.checked(bundle.stamp, false);
        return out;
    }
    // The person applied a bundle on this machine while it was checked: theirs stands (models/UiBundle.tla
    // WritesOnlyOverBase).
    if (localBundleStamp(home) != local) {
        std::filesystem::remove(incoming, ec);
        out.step = sync::UiBundleWindow::Step::Kept;
        return out;
    }
    std::filesystem::rename(incoming, home + kBundleFile, ec);
    if (ec) {
        out.why = "could not put it in place of " + home + kBundleFile + ": " + ec.message();
        std::filesystem::remove(incoming, ec);
        return out;
    }
    decision.checked(bundle.stamp, true);
    out.taken = true;
    return out;
}

ServerBundles::ServerBundles(std::string home) : home_(std::move(home)) {
    thread_ = std::thread([this] { run(); });
}

ServerBundles::~ServerBundles() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_ = true;
    }
    wake_.notify_all();
    thread_.join();
}

std::string ServerBundles::connecting() {
    std::lock_guard<std::mutex> work(work_);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        pending_.reset();
        template_.reset();
    }
    wake_.notify_all();
    const std::string stamp = localBundleStamp(home_);
    decision_.connected(stamp);
    return stamp;
}

std::string ServerBundles::clientCall(const std::string& request) {
    // This runs on a separate worker. A connect-time update already queued must run
    // before a later edit, even if the scheduler starts this worker first.
    {
        std::unique_lock<std::mutex> lock(mutex_);
        wake_.wait(lock, [this] { return stop_ || !template_; });
    }
    std::lock_guard<std::mutex> work(work_);
    std::string stamp;
    if (sync::receiptStamp(request, stamp)) {
        std::string why;
        return rememberTemplate(home_, stamp, why) ? R"({"ok":true})" : R"({"ok":false})";
    }
    return clientConfigCall(home_, request);
}

void ServerBundles::offer(sync::UiBundleRef bundle) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        pending_ = std::move(bundle);
    }
    wake_.notify_all();
}

void ServerBundles::offerTemplate(std::shared_ptr<const std::string> bytes) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        template_ = std::move(bytes);
    }
    wake_.notify_all();
}

void ServerBundles::run() {
    for (;;) {
        {
            std::unique_lock<std::mutex> lock(mutex_);
            wake_.wait(lock, [this] { return stop_ || pending_ || template_; });
            if (stop_) return;
        }
        // Take work_ before consuming an offer, like connecting(). A redial either clears the old
        // offer or waits for a write already under way. A policy arrives before its template.
        std::lock_guard<std::mutex> work(work_);
        sync::UiBundleRef bundle;
        std::shared_ptr<const std::string> offered;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stop_) return;
            if (pending_) bundle = std::move(pending_);
            else offered = std::move(template_);
        }
        if (!bundle) {
            // The call worker will wait for work_ until validation and publication finish.
            wake_.notify_all();
            std::string why;
            if (offered && !takeClientTemplate(home_, *offered, why))
                std::fprintf(stderr, "nexus: client template pending until reconnect: %s\n", why.c_str());
            continue;
        }
        const ServerBundleOutcome o = takeServerBundle(home_, *bundle, decision_);
        // The client log alone: a refusal no one on this machine applied is drawn nowhere (AGENTS.md "Changing how
        // nexus looks and behaves").
        using Step = sync::UiBundleWindow::Step;
        if (o.step == Step::Check && o.taken) {
            std::fprintf(stderr, "nexus: client policy: took the server's UI bundle %s\n", bundle->stamp.c_str());
        } else if (o.step == Step::Check) {
            std::fprintf(stderr, "nexus: client policy: the server's UI bundle %s was not taken: %s. This window keeps "
                "its own rules.\n", bundle->stamp.c_str(), o.why.c_str());
        } else if (o.step == Step::Kept) {
            std::fprintf(stderr, "nexus: client policy: %s%s changed on this machine since this window linked, so it "
                "stays over the server's UI bundle %s until the window links again\n", home_.c_str(), kBundleFile,
                bundle->stamp.c_str());
        }
    }
}

} // namespace nexus
