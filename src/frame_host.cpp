#include "frame_host.h"
#include "style.h"
#include "login_preparation.h"
#include "setting_shown.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <sstream>
#include <thread>
#include <string>
#include <utility>
#include <vector>

#include "pr/hash.h"
#include "pr/ui_records.h"
#include "pr/ui_text_edit.h"
#include "pr/layout_query.h"

#include "platform.h"
#include "board.h"
// Every build, iOS included: on iPad and iPhone (kKeyboardPlatform "macos") editKey passes every key through and the
// transcript copies on Command or Control, as before mac mode; a hardware keyboard edits as on a Mac (edit_keys.h).
#include "edit_keys.h"
#if NEXUS_PROCESSES
#include "command.h"
#include "launch_paths.h"
#include "terminals.h"
#endif

static_assert(nexus::kPromptBytes == nexus::sync::Limits{}.text, "the prompt holds what the server takes");

namespace nexus {

std::string loggable(std::string_view text) {
    static const char* const kHex = "0123456789abcdef";
    constexpr std::size_t kMost = 80;
    std::string out;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const auto c = static_cast<unsigned char>(text[i]);
        const bool escaped = c < 0x20 || c >= 0x7f || c == '\\';
        if (out.size() + (escaped ? 4 : 1) > kMost) {
            out += "...";   // cut between two characters of the line, never inside an escape
            break;
        }
        if (escaped) {
            out += "\\x";
            out += kHex[c >> 4];
            out += kHex[c & 0xf];
        } else {
            out += static_cast<char>(c);
        }
    }
    return out;
}

void FrameHost::keepSelection() {
    if (!keep || selectionStore == nullptr || strip.pending())
        return;
    std::string text = formatSelectedTab(*model);
    if (text == savedSelection)
        return;
    savedSelection = text;
    std::string error;
    if (!saveSelectedTab(*selectionStore, *model, &error))
        std::fprintf(stderr, "nexus: %s\n", error.c_str());
}

void FrameHost::keepTerminals() {
    if (!keep || terminals == nullptr || terminalStore == nullptr)
        return;
#if NEXUS_PROCESSES
    PraxTerminals* t = terminals;
    std::vector<std::string> directories = terminalDirectories(*model,
        [t](std::size_t id) { return t->workingDirectory(id); });
    std::string text = formatTerminals(directories);
    const bool directoriesChanged = text != savedTerminals;
    if (directoriesChanged) {
        savedTerminals = text;
        std::string error;
        if (!saveTerminals(*terminalStore, directories, &error))
            std::fprintf(stderr, "nexus: %s\n", error.c_str());
    }
    const std::size_t focus = model->tab_count() ? model->tab(model->active()).id : ~std::size_t{};
    if (layoutStore && groupPolicyReady && !strip.pending() &&
        (directoriesChanged || savedLayoutRevision != model->layout_revision() || savedLayoutFocus != focus)) {
        layout.capture(*model, directories, rosterKnown);
        std::string error;
        if (layoutStore->write(formatLayout(layout.saved()), &error)) {
            savedLayoutRevision = model->layout_revision();
            savedLayoutFocus = focus;
        } else {
            std::fprintf(stderr, "nexus: could not save the tab layout: %s\n", error.c_str());
        }
    }
    keepSelection();
#endif
}

void FrameHost::keepComposers() {
    if (!keep || model == nullptr)
        return;
    auto changes = composers.step(*model);
    if (changes.empty() || composerStore == nullptr || !keptServer(host))
        return;
    std::string error;
    if (!saveComposerChange(*composerStore, ComposerChange{host, std::move(changes)}, &error))
        std::fprintf(stderr, "nexus: %s\n", error.c_str());
}

void FrameHost::personSelected() {
    strip.personSelected();
    layout.personSelected();
    if (terminals && terminalStore) keepTerminals();
    else keepSelection();
}

void FrameHost::restoreLayout() {
    if (!layoutStore || !groupPolicyReady) return;
    layout.restore(*model, [this](const std::string& type, std::string* group, std::string* title) {
        const auto it = view->windowApp.types.find(type);
        if (it == view->windowApp.types.end()) return false;
        *group = it->second.group;
        *title = it->second.title;
        return true;
    }, rosterKnown);
    if (model->tab_count()) view->selectedId = model->tab(model->active()).id;
}

std::string FrameHost::dashboardUrl(const std::string& name) const {
    const auto it = dashboards_.find(name);
    return it == dashboards_.end() ? std::string() : it->second.url;
}

std::string FrameHost::dashboardId(const std::string& name) const {
    const auto it = dashboards_.find(name);
    return it == dashboards_.end() ? std::string() : it->second.profileId();
}

void FrameHost::takeDashboards(const sync::Sessions& state) {
    const std::vector<sync::Dashboard>& list = state.dashboards();
    if (dashboardsTaken_ && list == *dashboardsTaken_) return;
    dashboardsTaken_ = list;
    dashboards_.clear();
    std::set<std::string> ids;
    std::vector<std::string> names;
    for (const sync::Dashboard& d : list) {
        const std::string problem = sync::dashboardProblem(d);
        if (!problem.empty()) {
            std::fprintf(stderr, "nexus: %s sent a dashboard this window cannot show (%s): it has no tab\n",
                host.c_str(), loggable(problem).c_str());
        } else if (dashboards_.count(d.name) != 0) {
            std::fprintf(stderr, "nexus: %s sent the dashboard \"%s\" twice: the first has its tab\n", host.c_str(),
                loggable(d.name).c_str());
        } else if (names.size() == sync::kDashboardsMax) {
            std::fprintf(stderr, "nexus: %s sent more than the %zu dashboards a window shows: \"%s\" has no tab\n",
                host.c_str(), sync::kDashboardsMax, loggable(d.name).c_str());
        } else if (!ids.insert(d.profileId()).second) {
            std::fprintf(stderr, "nexus: duplicate dashboard id %s ignored\n", loggable(d.profileId()).c_str());
        } else {
            dashboards_.emplace(d.name, d);
            names.push_back(d.name);
        }
    }
    if (model->sync_dashboards(names).empty()) return;
    restoreLayout();
    // A tab the server's list selected (the strip was empty, or the one showing went) is no choice of the person's.
    if (view != nullptr && model->tab_count() != 0) view->selectedId = model->tab(model->active()).id;
}

void FrameHost::takeAIs(const sync::Sessions& state) {
    std::function<void(sync::Action)> ensure;
    if (link != nullptr) {
        ensure = [this](sync::Action a) { link->send(std::move(a)); };
    }
    sync::StripTake changes = sync::takeAIs(strip, *model, mirror, state, ensure);
    if (!changes.ran) {
        return;
    }
    if (rosterKnown != state.aisKnown()) savedLayoutRevision = ~std::uint64_t{};
    rosterKnown = state.aisKnown();
    restoreLayout();
    // A tab the AIs selected (the saved one arriving, or another after the one that showed went) is no choice of
    // the person's: the view's next round must not take it for one (view.h selected), so it is neither saved nor ends
    // the saved tab's wait.
    if (view != nullptr && model->tab_count() != 0) {
        view->selectedId = model->tab(model->active()).id;
    }
    for (const std::string& name : changes.dropped) {
        std::fprintf(stderr, "nexus: %s sent the AI \"%s\", which is not an AI's name (1 to 64 letters, digits, "
            "'-', '_' or '.', not starting with '.' or '-'): it has no tab\n", host.c_str(), loggable(name).c_str());
    }
    if (changes.past != 0) {
        std::fprintf(stderr, "nexus: %s sent %zu AIs past the %zu a window shows (the most ais.json holds): "
            "they have no tab\n", host.c_str(), changes.past, sync::kMaxAITabs);
    }
    if (changes.keptChanged && keep && keptStore != nullptr && keptServer(host)) {
        std::string error;
        if (!saveKeptChange(*keptStore, KeptChange{host, std::move(changes.put), std::move(changes.taken)}, &error)) {
            std::fprintf(stderr, "nexus: %s\n", error.c_str());
        }
    }
    // The held messages and drafts saved for the AIs whose tabs arrived, given back the frame they arrive.
    keepComposers();
    const bool ais = strip.hasAIs();
    if (ais) {
        view->notice.clear();
    } else if (state.aisKnown()) {
        view->notice = host + " has no AIs configured: add one to ~/.nexus/server/nexus-config/ais.json there "
            "(docs/accounts.md), then run `nexus-server config reload`.";
    } else {
        view->notice = host + " sends no list of AIs (a nexus-server before it), and holds no session to show an "
            "AI by: update nexus-server there.";
    }
}

void LinkSignIn::lost() {
    activeAccount.reset();
    loopback = false;
    forwards_.clear();
    wipeCode();
    codeSent_.clear();
    codePutAway_.clear();
    claimSessions.clear();
    problemAccount.clear();
    opener.lost();
    gate_.reset();
    gateFlow_ = 0;
    wipeCode();
}

const sync::SignInOffer* LinkSignIn::codeAsk() const {
    if (locked || opener.token().empty() || !activeTab) {
        return nullptr;
    }
    const auto [session, account] = activeTab();
    if (session == 0 || account.empty()) {
        return nullptr;
    }
    // models/SignInPaste.tla Paste: held by this window, opened here, a code wanted, not sent from here before.
    for (const sync::SignInOffer& o : opener.view()) {
        if (ownsActiveSession(o.account) && o.account == account && o.opener == opener.token() && o.codeWanted &&
                opener.pasting().contains(o.id) && !codeSent_.contains(o.id) && !codePutAway_.contains(o.id)) {
            return &o;
        }
    }
    return nullptr;
}

void LinkSignIn::wipeCode() {
    typed_.clear();
    typedFor_ = 0;
}

void LinkSignIn::typeCode(std::string_view text) {
    const sync::SignInOffer* ask = codeAsk();
    if (ask == nullptr) {
        wipeCode();
        return;
    }
    typed_ = sync::SecretValue(text.substr(0, sync::kSignInCodeBytes + 2));
    typedFor_ = ask->id;
}

std::string LinkSignIn::deviceNotice(const std::string& provider, const sync::SecretValue& page) {
    return "Enter the code " + sync::deviceCode(page.bytes()) + " on the " + providerName(provider) +
        " page that opened, and approve it there. nexus finishes signing in by itself.";
}

std::string LinkSignIn::providerName(const std::string& provider) {
    if (provider == "claude") return "Claude";
    if (provider == "antigravity") return "Antigravity";
    if (provider == "grok") return "Grok";
    if (provider == "muse") return "Muse";
    if (provider == "codex") return "Codex";
    return provider;
}

std::string LinkSignIn::codeNotTakenNotice(const std::string& provider) {
    const std::string page = provider == "antigravity" ? "Google" : providerName(provider);
    return providerName(provider) + " did not complete sign-in after you submitted the code. Click your account to "
        "open a fresh " + page + " sign-in page.";
}

void LinkSignIn::submitCode() {
    const sync::SignInOffer* ask = codeAsk();
    if (ask == nullptr || port == nullptr || typedFor_ != ask->id) {
        wipeCode();
        return;
    }
    // A paste brings spaces, line breaks and quote marks at its ends: cut (askValue).
    const std::string_view v = askValue(typed_.bytes());
    if (v.empty()) {
        return;
    }
    sync::Action action;
    action.secret = sync::SecretValue(v);
    // The server's own check, made here first: a paste that is no code (a sentence, a line break inside, a control
    // byte) is never sent, and the ask stays open for the right one.
    if (!sync::isSignInCode(action.secret)) {
        wipeCode();
        problemAccount = ask->account;
        problem = "That is not a sign-in code. Paste the code the sign-in page shows, on one line.";
        return;
    }
    action.kind = sync::ActionKind::SignInCode;
    action.request = ask->id;
    action.text = opener.token();
    const auto [session, account] = activeTab();
    action.session = session;
    action.account = account;
    const std::uint64_t id = ask->id;
    wipeCode();
    codeProvider_[id] = ask->provider;
    codeSent_[id] = port->send(std::move(action));
    // No "Code submitted. Waiting for …" caption: the card goes as the code is sent, and the sign-in's end is the
    // answer (AGENTS.md: a sign-in's card carries no status text; the window's own confirmations, 2026-12-04).
    problem.clear();
}

void LinkSignIn::received(const sync::Sessions& state) {
    opener.received(state.offers());
    if (state.nextAction() == 0) {
        return;     // a server that says nothing of what it applied: a code sent stays sent
    }
    for (auto it = codeSent_.begin(); it != codeSent_.end();) {
        bool wanted = false;
        for (const sync::SignInOffer& o : state.offers()) {
            wanted = wanted || (o.id == it->first && o.codeWanted);
        }
        if (it->second != 0 && state.nextAction() > it->second && wanted) {
            it = codeSent_.erase(it);
        } else {
            ++it;
        }
    }
}

void LinkSignIn::dismissCode() {
    if (const sync::SignInOffer* ask = codeAsk()) {
        codePutAway_.insert(ask->id);
    }
    wipeCode();
}

void LinkSignIn::askCodeAgain(std::uint64_t id) {
    codePutAway_.erase(id);
}

namespace {

bool browserCanReachPage(const sync::SignInOffer& offer, const void* context) {
    const LinkSignIn* s = static_cast<const LinkSignIn*>(context);
    if (sync::signsInByPastedCode(offer.provider)) {
        return true;    // its browser goes to the vendor's own pages: nothing to bind, wherever the window runs
    }
    if (sync::usesLocalSignInPage(offer.provider)) {
        return s->canOpenPage(offer.provider);
    }
    return sync::sameMachine(s->serverArg, offer.host, s->local);
}

} // namespace

void LinkSignIn::pollGate() {
    // The gate's flow left the state (it ended, or another window took it), or the link was lost: the gate closes.
    if (gate_ != nullptr && opener.gate() != gateFlow_) {
        gate_.reset();
        gateFlow_ = 0;
    }
    if (gate_ != nullptr) {
        sync::Action action;
        std::string why;
        if (gate_->take(&action.secret)) {
            action.kind = sync::ActionKind::SignInCallback;
            action.request = gateFlow_;
            action.text = opener.token();
            port->send(std::move(action));
            gate_.reset();
            gateFlow_ = 0;
            opener.gateClosed();
        } else if (gate_->failed(&why)) {
            // The flow stays where it is and ends at its deadline; the window says why its browser cannot finish.
            for (const auto& offer : opener.view())
                if (offer.id == gateFlow_) problemAccount = offer.account;
            problem = why;
            gate_.reset();
            gateFlow_ = 0;
            opener.gateClosed();
        }
    }
}

void LinkSignIn::choose(const std::string& account) {
    if (!port || locked) return;
    pollGate(); // A callback already received belongs to its account; never replace it with a denial.
    if (gate_ && std::any_of(opener.view().begin(), opener.view().end(), [&](const auto& o) {
            return o.id == gateFlow_ && o.account != account && ownsActiveSession(o.account);
        })) {
        sync::Action received;
        if (gate_->stopAndTake(&received.secret)) {
            received.kind = sync::ActionKind::SignInCallback;
            received.request = gateFlow_;
            received.text = opener.token();
            port->send(std::move(received));
            opener.gateClosed();
        }
        gate_.reset();
        gateFlow_ = 0;
    }
    for (const auto& offer : opener.view()) {
        if (ownsActiveSession(offer.account) && offer.cancelSupported && offer.account != account && offer.opener == opener.token()) {
            sync::Action cancel;
            cancel.kind = sync::ActionKind::SignInCancel;
            cancel.request = offer.id;
            cancel.text = opener.token();
            port->send(std::move(cancel));
            if (offer.id == opener.gate()) {
                gate_.reset();
                gateFlow_ = 0;
                opener.gateClosed();
            }
        }
    }
    sync::Action action;
    const bool otherSessionGate = std::any_of(opener.view().begin(), opener.view().end(), [&](const auto& o) {
        return o.id == opener.gate() && !ownsActiveSession(o.account);
    });
    if (!otherSessionGate) action.request = opener.cancelFor(account, &action.secret);
    if (action.request) {
        action.kind = sync::ActionKind::SignInCallback;
        action.text = opener.token();
        port->send(std::move(action));
        gate_.reset();
        gateFlow_ = 0;
    }
    for (const auto& offer : opener.view())
        if (offer.account != account && ownsActiveSession(offer.account)) forwards_.erase(offer.id);
    activeAccount = account;
}

std::string LinkSignIn::reopen(const sync::SignInOffer& offer) {
    const auto& say = text();
    if (locked) return say.sign_in_locked;
    if (!ownsActiveSession(offer.account)) return say.sign_in_other_tab;
    askCodeAgain(offer.id);
    if (offer.opener != opener.token()) return say.sign_in_other_window;
    if (offer.url.empty() || !opener.opened().contains(offer.id)) return say.sign_in_opening;
    sync::SignInTarget target;
    if (!sync::parseOfferedSignInUrl(offer.provider, offer.url.bytes(), &target))
        return say.sign_in_bad_address;
    // Opened on the vendor's device page (grok, muse from another machine): the same page again, its code shown again.
    if (sync::signsInOnDevicePage(offer.provider) && !offer.pasteUrl.empty() && !canOpenPage(offer.provider)) {
        if (openUrl) openUrl(browserUrl(offer.provider, offer.account, offer.pasteUrl.bytes()));
        return deviceNotice(offer.provider, offer.pasteUrl);
    }
    if (sync::usesLocalSignInPage(offer.provider) && target.port && !loopback) {
        if (!canOpenPage(offer.provider)) return say.sign_in_server_machine;
        problem.clear();
        auto& page = forwards_[offer.id];
        if (!page.connection || page.connection->poll() == SignInForward::State::Failed)
            page.connection = forwardPage(serverArg, target.port, offer.provider == "codex", wake);
        page.pendingUrl = offer.url;
        pollForward();
        return problem;
    }
    // Opened on its paste page: the same page again, and the code still comes back here.
    if (opener.pasting().contains(offer.id) && !offer.pasteUrl.empty()) {
        if (openUrl) openUrl(browserUrl(offer.provider, offer.account, offer.pasteUrl.bytes()));
        return {};
    }
    if (!browserCanReachPage(offer, this) && opener.gate() != offer.id)
        return say.sign_in_callback_gone;
    if (openUrl) openUrl(browserUrl(offer.provider, offer.account, offer.url.bytes()));
    return {};
}

void LinkSignIn::pollForward() {
    const auto& offers = opener.view();
    std::erase_if(forwards_, [&](auto& entry) {
        const auto offer = std::find_if(offers.begin(), offers.end(), [&](const auto& o) {
            return o.id == entry.first && o.opener == opener.token();
        });
        return offer == offers.end();
    });
    for (auto& [id, page] : forwards_) {
        if (!page.connection) continue;
        const auto& offer = *std::find_if(offers.begin(), offers.end(), [&](const auto& o) { return o.id == id; });
        const auto state = page.connection->poll();
        if (state == SignInForward::State::Failed) {
            const std::string missing = page.connection->problem();
            page.connection.reset();
            page.pendingUrl.clear();
            problemAccount = offer.account;
            problem = !missing.empty() ? "nexus could not open the sign-in connection: " + missing + "."
                : offer.provider == "codex"
                ? "nexus could not open the sign-in connection. Check SSH to the server and close any other Codex login using port 1455, then click your account again."
                : "nexus could not connect to the private sign-in page over SSH. Click the account to retry.";
        } else if (state == SignInForward::State::Ready && !page.pendingUrl.empty() &&
                   ownsActiveSession(offer.account) && (!activeAccount || *activeAccount == offer.account)) {
            if (openUrl) openUrl(browserUrl(offer.provider, offer.account, page.pendingUrl.bytes()));
            page.pendingUrl.clear();
            if (page.acknowledged) continue;
            page.acknowledged = true;
            sync::Action action;
            action.kind = sync::ActionKind::SignInOpened;
            action.request = id;
            action.text = opener.token();
            port->send(std::move(action));
        }
    }
}

void LinkSignIn::step() {
    if (port == nullptr || locked) return;
    pollGate();
    pollForward();
    if (activeAccount && !ownsActiveSession(*activeAccount)) return;
    sync::SignInOpener::Step next = opener.next(browserCanReachPage, this, activeAccount ? &*activeAccount : nullptr);
    if (next.kind == sync::SignInOpener::Step::Kind::Claim) {
        sync::Action action;
        action.kind = sync::ActionKind::SignInClaim;
        action.pastesCode = true;
        action.request = next.id;
        action.text = opener.token();
        const auto claimed = std::find_if(opener.view().begin(), opener.view().end(),
                                          [&](const auto& o) { return o.id == next.id; });
        action.offMachine = claimed != opener.view().end() && offMachine(claimed->provider);
        if (activeTab) claimSessions[next.account] = activeTab().first;
        port->send(std::move(action));
    } else if (next.kind == sync::SignInOpener::Step::Kind::Refused) {
        // The window's own check of the page's host (sync::parseSignInUrl): nothing is opened, and the flow ends at its
        // deadline. The URL is never shown.
        problemAccount = next.account;
        problem = text().sign_in_bad_address;
    } else if (next.kind == sync::SignInOpener::Step::Kind::Open) {
        if (!loopback && next.privatePage) {
            auto& page = forwards_[next.id];
            page.pendingUrl = std::move(next.url);
            page.connection = forwardPage(serverArg, next.target.port, next.codexCallback, wake);
            pollForward();
            return;
        }
        if (next.gate) {
            gate_ = openGate ? openGate(next.target) : std::make_unique<SignInGate>(next.target, wake);
            gateFlow_ = next.id;
        }
        // Handed to the window's UrlOpener (main.cpp), which opens it off the frame thread: this returns at once.
        if (openUrl) {
            // The page is Claude's when the offer is (the roster's accounts of one AI share its harness).
            const auto offered = std::find_if(opener.view().begin(), opener.view().end(),
                                              [&](const auto& o) { return o.id == next.id; });
            openUrl(browserUrl(offered == opener.view().end() ? std::string() : offered->provider, next.account,
                               next.url.bytes()));
        }
        if (next.devicePage) {
            // The person enters the page's code there; the vendor's CLI on the server finishes once they approve.
            problemAccount = next.account;
            const auto device = std::find_if(opener.view().begin(), opener.view().end(),
                                             [&](const auto& o) { return o.id == next.id; });
            problem = deviceNotice(device == opener.view().end() ? std::string() : device->provider, next.url);
        }
        next.url.clear();
        sync::Action action;
        action.kind = sync::ActionKind::SignInOpened;
        action.request = next.id;
        action.text = opener.token();
        port->send(std::move(action));
    } else {
        // A device flow held here, not on the server's machine, whose private page came without the vendor's page
        // yet: it waits for that page, unopened, and says so once. A server from before device pages never sends
        // one, so the line also says the way that still works. Never silent.
        for (const sync::SignInOffer& o : opener.view()) {
            if (o.opener != opener.token() || !sync::signsInOnDevicePage(o.provider) || o.url.empty() ||
                    !o.pasteUrl.empty() || canOpenPage(o.provider) || browserCanReachPage(o, this) ||
                    !deviceWaitSaid_.insert(o.id).second) {
                continue;
            }
            problemAccount = o.account;
            problem = "Waiting for the " + providerName(o.provider) + " sign-in page from the server. If none opens, " +
                "open nexus on the server machine to sign in.";
            break;
        }
    }
}

// A stop and the very next Enter from this window are ordered. While the stop travels, the latter
// belongs to its successor generation. A further stop from another window still invalidates it.
std::uint64_t FrameHost::composedUnder(const std::string& ai) const {
    const auto* session = accountState_.first(ai);
    const auto seen = session ? session->info.stopGeneration : 0;
    const auto pending = localStops_.find(ai);
    return pending == localStops_.end() ? seen : std::max(seen, pending->second.generation);
}

void FrameHost::sendStop(const std::string& ai, sync::Action action) {
    const auto seen = composedUnder(ai);
    const auto number = link->send(std::move(action));
    if (seen && number) localStops_[ai] = {number, seen + 1};
}

void FrameHost::sendTakeQueue(sync::SessionId session, std::uint64_t generation) {
    sync::Action action;
    action.kind = sync::ActionKind::TakeQueue;
    action.stopGeneration = generation;
    action.session = session;
    takes_.insert(session);
    blipped_.erase(session);
    link->send(std::move(action));
}

// A press that blipped (submit) whose prompt never went: no prompt of its will show, so the next one that does blips.
void FrameHost::unblip(sync::SessionId session) {
    if (auto quiet = blipped_.find(session); quiet != blipped_.end() && --quiet->second <= 0) blipped_.erase(quiet);
}

void FrameHost::deliver(Submission submission) {
    auto& [action, tabId, aiName, instance, taken, command, afterChoice, blipped] = submission;
    const auto session = action.session;
    auto text = std::move(action.text);
    const auto goal = View::goalSetText(text);
    struct StagedFile {
        std::string marker, name;
        std::shared_ptr<const std::string> bytes;
    };
    std::vector<StagedFile> files;
    std::string markers;
    for (const auto& a : taken) {
        files.push_back({"[" + (a.name == "pasted.txt" ? std::string("Pasted") : a.name) + " (" +
            std::to_string(a.bytes->size()) + " bytes) #" + std::to_string(a.id) + "]", a.name, a.bytes});
        markers += files.back().marker + "\n";
    }
    const std::string typed = text;
    action.text = text.empty() && !markers.empty() ? markers.substr(0, markers.size() - 1) : markers + text;
    if (!files.empty() && !goal.empty()) action.text = "/goal " + markers + goal;
    if (files.empty()) {
        // The sent bubble shows on the press, and with it the AI at work (cursorShown), until the server's
        // state holds the prompt; a goal set shows its overlay from the press too (View::goal).
        if (afterChoice) {
            // Shown sending from the press; sent once the choice lands.
            view->outgoing.push_back({tabId, 0, action.text, false, session});
            afterChoice_[session].push_back({tabId, std::move(action), aiName});
        } else if ((!command || !goal.empty()) && accountState_.nextAction()) {
            auto shown = action.text;
            const auto* before = accountState_.find(session);
            const std::uint64_t total = before ? before->total() : 0;
            const auto number = link->send(std::move(action));
            view->outgoing.push_back({tabId, number, std::move(shown), false, session});
            if (!goal.empty()) pressedGoals_[session] = {goal, number, total};
        } else {
            auto sent = action.text;
            noteSetting(session, sent, link->send(std::move(action)));
        }
        return;
    }
#if NEXUS_PROCESSES
    view->outgoing.push_back({tabId, 0, action.text, false, session});
    // The sending bubble shows each image at its top from the first frame, by its marker, so the message
    // does not change shape when the upload ends and the server's own entry replaces it.
    for (const auto& file : files) view->keepSentPicture(tabId, file.marker, file.bytes);
    auto ready = std::make_shared<std::promise<UploadResult>>();
    upload_ = ready->get_future();
    auto cancelled = std::make_shared<std::atomic_bool>(false);
    activeUpload_ = ActiveUpload{aiName, action.text, session, tabId, blipped, cancelled};
    // Cleanup must use the original destination, even if the person switches servers meanwhile.
    discardUpload_ = [target = host, local = localServer, throughWsl = wsl, aiName, instance,
                      run = uploadCommand](const UploadResult& result) {
        bool ok = true;
        for (const auto& [path, bytes] : result.placed) {
            const auto slash = path.rfind('/');
            const std::string header = aiName + "\n" + instance + "\n" + path.substr(slash + 1) +
                "\n-1\n" + path.substr(9, slash - 9) + "\n" + std::to_string(bytes->size()) + "\n";
            auto command = receiveCommand(target, local, throughWsl);
            auto reply = run ? run(command, 120, header + *bytes) : runCommandWithInput(command, 120, header + *bytes);
            if (reply.end != CommandResult::End::Exited || reply.code || reply.out != "discarded\n") ok = false;
        }
        return ok;
    };
    auto job = [action = std::move(action), files = std::move(files), taken = std::move(taken), typed,
            target = host, local = localServer, throughWsl = wsl, tabId, aiName, instance, wake = uploadWake, ready,
            run = uploadCommand, blipped, cancelled]() mutable {
        UploadResult result{std::move(action), tabId, {}, {}, std::move(taken), std::move(typed), {}, blipped};
        result.original = result.action.text;
        for (const auto& file : files) {
            if (cancelled->load()) break;
            const std::string header = aiName + "\n" + instance + "\n" + file.name + "\n" +
                std::to_string(file.bytes->size()) + "\n";
            const Command command = receiveCommand(target, local, throughWsl);
            // ssh and wsl.exe are started by full path only (launch_paths.h): a missing one is said, by name.
            if (!run) {
                if (const std::string missing = missingProgram(command.program, isFileHere); !missing.empty()) {
                    result.error = "Attachment upload failed for " + file.name + ": " + missing + ".";
                    break;
                }
            }
            auto reply = run ? run(command, 120, header + *file.bytes) : runCommandWithInput(command, 120, header + *file.bytes);
            if (!reply.out.empty() && reply.out.back() == '\n') reply.out.pop_back();
            if (reply.end != CommandResult::End::Exited || reply.code || !reply.out.starts_with("incoming/") ||
                !reply.out.ends_with("/" + file.name) || reply.out.find('\n') != std::string::npos) {
                result.error = "Attachment upload failed for " + file.name + ". " +
                    (reply.err.empty() ? "Check the server connection and nexus-receive installation." : reply.err);
                break;
            }
            result.placed.emplace_back(reply.out, file.bytes);
            // Replace only the original composer markers. The remote path preserves the basename.
            for (size_t pos = 0; (pos = result.action.text.find(file.marker, pos)) != std::string::npos;) {
                result.action.text.replace(pos, file.marker.size(), reply.out);
                pos += reply.out.size();
            }
        }
        if (result.action.text.size() > kPromptBytes) result.error = "Attachment paths exceed the prompt limit.";
        ready->set_value(std::move(result));
        if (wake) wake();
    };
    if (attachmentLoader) attachmentLoader(std::move(job));
    else uploadWorker_ = std::async(std::launch::async, std::move(job));
    return;
#else
    // Unreachable: this build stages no file (beginAttachment), so no send takes one.
    (void)aiName;
    (void)instance;
    (void)typed;
    link->send(std::move(action));
    return;
#endif
}

// Both plain stop and stop-all are a blank slate for this AI across its sessions.
// The worker can already be in receiveCommand or its result can be waiting in upload_.
// Leave the budget charged until it returns, but remove the sending bubble on the press.
void FrameHost::cancelUploads(const std::string& ai, sync::SessionId only) {
    auto matches = [&](const auto& item) {
        return item.ai == ai && (!only || item.action.session == only);
    };
    bool droppedSetting = false;
    std::erase_if(afterUpload_, [&](const Submission& item) {
        if (!matches(item)) return false;
        if (item.blipped) unblip(item.action.session);
        else droppedSetting = true;
        attachments_.uploaded(item.files);
        return true;
    });
    auto forget = [&](size_t tab, sync::SessionId session, const std::string& text) {
        view->forgetSending(tab, text);
        std::erase_if(view->outgoing, [&](const auto& bubble) {
            return bubble.tab == tab && bubble.session == session && bubble.action == 0 && bubble.text == text;
        });
    };
    for (auto it = afterChoice_.begin(); it != afterChoice_.end();) {
        std::erase_if(it->second, [&](const AfterChoice& item) {
            if (!matches(item)) return false;
            forget(item.tab, item.action.session, item.action.text);
            unblip(item.action.session);
            return true;
        });
        if (it->second.empty()) it = afterChoice_.erase(it);
        else ++it;
    }
    if (droppedSetting) view->problem = "Queued commands for " + ai + " were cancelled.";
    if (!activeUpload_ || activeUpload_->ai != ai || (only && activeUpload_->session != only)) return;
    const auto& upload = *activeUpload_;
    upload.cancelled->store(true);
    if (upload.blipped) unblip(upload.session);
    forget(upload.tab, upload.session, upload.original);
    parked_.push_back({std::move(upload_), std::move(uploadWorker_), std::move(discardUpload_)});
    activeUpload_.reset();
    finishUpload(); // let other AIs proceed in submission order
}

void FrameHost::finishUpload() {
    auto ready = [](auto& f) { return !f.valid() || f.wait_for(std::chrono::seconds(0)) == std::future_status::ready; };
    std::erase_if(discards_, [&](auto& job) {
        if (!ready(job.result) || !ready(job.worker)) return false;
        attachments_.uploaded(job.attachments);
        if (!job.result.get()) view->problem = "A cancelled attachment may still be in incoming/.";
        return true;
    });
    std::erase_if(parked_, [&](ParkedUpload& old) {
        if (!ready(old.result) || !ready(old.worker)) return false;
        auto result = old.result.get();
        if (result.placed.empty()) attachments_.uploaded(result.attachments);
        else {
            auto done = std::make_shared<std::promise<bool>>();
            auto& pending = discards_.emplace_back();
            pending.attachments = std::move(result.attachments);
            pending.result = done->get_future();
            auto job = [done, result = std::move(result), discard = std::move(old.discard), wake = uploadWake] {
                done->set_value(discard(result));
                if (wake) wake();
            };
            if (attachmentLoader) attachmentLoader(std::move(job));
            else pending.worker = std::async(std::launch::async, std::move(job));
        }
        return true;
    });
    if (upload_.valid()) {
        if (!ready(upload_)) return;
        activeUpload_.reset();
        discardUpload_ = {};
        completeUpload(upload_.get());
    }
    // Drain on both success and failure. A deferred goal can start the next upload.
    while (!upload_.valid() && !afterUpload_.empty()) {
        auto next = std::move(afterUpload_.front());
        afterUpload_.pop_front();
        deliver(std::move(next));
    }
}

void FrameHost::completeUpload(UploadResult result) {
    auto bubble = std::find_if(view->outgoing.begin(), view->outgoing.end(),
        [&](const auto& b) { return b.tab == result.tab && b.session == result.action.session && b.text == result.original && b.action == 0 && !b.hidden; });
    if (result.error.empty()) {
        attachments_.uploaded(result.attachments);     // sent: no longer held for the budget
        view->attachmentLabels[{result.tab, result.action.text}] = result.original;
        // An image sent shows in the person's message, from the window's own copy.
        for (auto& [path, bytes] : result.placed) view->keepSentPicture(result.tab, path, std::move(bytes));
        const auto session = result.action.session;
        const auto generation = result.action.stopGeneration;
        const auto number = link->send(std::move(result.action));
        if (bubble != view->outgoing.end()) {
            bubble->action = number;
            if (bubble->wakeOnSend) sendTakeQueue(session, generation);
            bubble->uploadedDraft = std::move(result.typed);
        }
        return;
    }
    // Not sent: the attachments go back above the prompt in paste order, and the text typed with them is held again,
    // in its session's held bubble.
    std::uint64_t to = 0;
    if (result.blipped) unblip(result.action.session);
    if (bubble != view->outgoing.end()) {
        to = bubble->session;
        view->forgetSending(bubble->tab, bubble->text);
        view->outgoing.erase(bubble);
    }
    attachments_.restore(std::move(result.attachments));
    if (!result.typed.empty()) mirror.restoreHeld(*model, to, result.tab, std::move(result.typed));
    // On the tab the message was sent from, whichever tab shows now (View::problemFor).
    view->problemFor(result.tab, std::move(result.error));
}

void FrameHost::showCut(const std::vector<std::uint64_t>& cut) {
    std::size_t restored = 0;
    for (const std::uint64_t number : cut) {
        // A goal the link cut never reached the server: the tab shows the server's goal again.
        std::erase_if(pressedGoals_, [&](const auto& g) { return g.second.action == number; });
        auto bubble = std::find_if(view->outgoing.begin(), view->outgoing.end(),
            [&](const auto& b) { return b.action == number; });
        if (bubble == view->outgoing.end()) continue;
        if (bubble->hidden) {   // the opening prompt is the window's own: never the person's held bubble
            view->outgoing.erase(bubble);
            continue;
        }
        mirror.restoreHeld(*model, bubble->session, bubble->tab, bubble->text);    // its session's held bubble
        view->forgetSending(bubble->tab, bubble->text);
        view->outgoing.erase(bubble);
        ++restored;
    }
    const std::size_t n = cut.size();
    view->problem = "The link to the server ended before the server acknowledged " + std::to_string(n) +
        (n == 1 ? " action" : " actions") + " from this window; " + (n == 1 ? "it" : "they") +
        " may not have arrived and " + (n == 1 ? "was" : "were") + " not sent again.";
    if (restored > 0)
        view->problem += restored == n ? (n == 1 ? " The message is back in its tab: check the conversation, then "
            "press Enter to send it." : " The messages are back in their tabs: check each conversation, then press "
            "Enter to send them.") : " The messages among them are back in their tabs: check each conversation, then "
            "press Enter to send them.";
}

void FrameHost::pollLink() {
    finishUpload();
    LinkState s;
    if (link == nullptr || !link->poll(&s))
        return;
    if (s.capabilitiesKnown) serverCapabilities_ = s.serverCapabilities;
    if (!s.cut.empty()) {
        std::erase_if(localStops_, [&](const auto& p) {
            return std::find(s.cut.begin(), s.cut.end(), p.second.number) != s.cut.end();
        });
        showCut(s.cut);
        if (pickedLogin_ && std::find(s.cut.begin(), s.cut.end(), pickedLogin_->action) != s.cut.end())
            pickedLogin_.reset();
        // A switch the link cut never reaches the server: its tab stops waiting for it, or the account menu, the
        // picker and the sign-in card would stay hidden until some later action was applied (models/WindowLogin.tla
        // SelectionSettles).
        std::erase_if(accountSelections_, [&](const auto& pending) {
            return std::find(s.cut.begin(), s.cut.end(), pending.second.action) != s.cut.end();
        });
        std::erase_if(settingSelections_, [&](const auto& pending) {
            return std::find(s.cut.begin(), s.cut.end(), pending.second.action) != s.cut.end();
        });
    }
    // Prewarm only the first valid dashboard. Once the tab strip is populated, new state must
    // not navigate back to the first dashboard while another one is active.
    if (board != nullptr && dashboards_.empty() && s.phase == sync::LinkPhase::Connected) {
        std::string id;
        const auto url = sync::boardAddress(s.sessions.dashboards(), &id);
        if (!url.empty()) board->offer(url, id, view->windowApp.surface.dashboardStyle(id));
    }
    // The AIs first, so that an AI's new tab shows its session in this same state.
    if (s.phase == sync::LinkPhase::Connected) {
        for (const auto& [name, owner] : signIn.claimSessions) {
            const auto needed = [&](const sync::Sessions& state) -> std::optional<bool> {
                const auto* primary = state.first(kPrimaryChat);
                if (primary && primary->info.primaryAccount && primary->info.primaryAccount->name == name)
                    return primary->info.primaryAccount->needsSignIn;
                for (const auto& f : state.ais())
                    for (const auto& choice : f.accounts)
                        if (choice.name == name) return choice.needsSignIn;
                return {};
            };
            const auto claim = pendingClaims_.find(name);
            const auto stillNeeded = needed(s.sessions);
            if (needed(accountState_) == true && stillNeeded == false) {
                const auto* session = s.sessions.find(owner);
                if (session && session->info.account == name) signInFeedback_.end(owner);
                view->chirp(view->windowApp.surface.readyChirp);
            } else if (claim != pendingClaims_.end() && stillNeeded == true && signIn.codeSent(claim->second.flow) &&
                    std::none_of(s.sessions.offers().begin(), s.sessions.offers().end(),
                        [&](const auto& offer) { return offer.id == claim->second.flow; })) {
                signInFeedback_.outcome(owner,
                    LinkSignIn::codeNotTakenNotice(signIn.codeProvider(claim->second.flow)));
            }
        }
        if (phase == sync::LinkPhase::Connected) {
            for (const auto& session : s.sessions.sessions()) {
                // Each prompt that shows sounds the send blip once, whatever sent it: an Enter, or the turn's end taking
                // a queued prompt. The first that shows after an empty Enter's take-queue is the take's, which sounded
                // the nudge: no blip after it, however many states it comes over (Glenn, 2026-12-02: "I'm hearing sort
                // of a double sound when i send a queued bubble"; "Both, as feedback").
                const auto* previous = accountState_.find(session->id);
                if (!previous) continue;
                for (auto index = std::max(previous->total(), session->first); index < session->total(); ++index) {
                    if (session->entries[index - session->first]->kind != EntryKind::Person) continue;
                    if (takes_.erase(session->id) != 0) continue;
                    if (auto quiet = blipped_.find(session->id); quiet != blipped_.end() && quiet->second > 0) {
                        if (--quiet->second == 0) blipped_.erase(quiet);
                        continue;
                    }
                    view->chirp(view->windowApp.surface.sendChirp);
                }
            }
        }
        const auto& refusals = s.sessions.staleActions();
        if (!refusals.empty()) {
            // Restore in reverse since the mirror prepends. Only this window's refused action
            // numbers count, never a prompt the server accepted just before the stop.
            for (auto it = view->outgoing.rbegin(); it != view->outgoing.rend(); ++it) {
                if (!it->action || it->hidden || it->action >= s.sessions.nextAction() ||
                    !std::binary_search(refusals.begin(), refusals.end(), it->action)) continue;
                mirror.restoreDraft(*model, it->session, it->uploadedDraft.value_or(it->text));
                unblip(it->session);
            }
        }
        std::erase_if(view->outgoing, [&](const auto& b) {
            const bool done = b.action && (!s.sessions.nextAction() || b.action < s.sessions.nextAction());
            if (done) view->forgetSending(b.tab, b.text);
            return done;
        });
        accountState_ = s.sessions;
        std::erase_if(localStops_, [&](const auto& p) { return s.sessions.nextAction() > p.second.number; });
        settlePressed();
        std::erase_if(accountSelections_, [&](const auto& pending) {
            return !s.sessions.nextAction() || !s.sessions.find(pending.first) || s.sessions.nextAction() > pending.second.action;
        });
        std::erase_if(settingSelections_, [&](const auto& pending) {
            return !s.sessions.nextAction() || !s.sessions.find(pending.first) || s.sessions.nextAction() > pending.second.action;
        });
        std::erase_if(limitSelections_, [&](const auto& pending) {
            const auto* session = s.sessions.find(pending.first);
            return !session || session->info.limitRequest != pending.second.request ||
                s.sessions.nextAction() > pending.second.action;
        });
        sendAfterChoice(s.sessions);
        takeAIs(s.sessions);
        takeDashboards(s.sessions);
    }
    mirror.apply(*model, s.sessions);
    newPagesAfterApply();
    sendAfterCreate();
    attentionChanged_ = true;
    // The server's terminals, for a window whose terminal tabs are the server's (remote_terminals.h).
    if (view->terminals != nullptr)
        view->terminals->received(s.sessions, s.phase == sync::LinkPhase::Connected, *model);
    if (s.phase == sync::LinkPhase::Connected) {
        for (std::size_t i = 0; i < model->tab_count(); ++i) {
            const auto id = model->tab(i).id;
            if (!mirror.missingHistory(id)) continue;
            const auto* session = s.sessions.find(mirror.session(id));
            if (session && session->first) link->requestHistory(session->id, session->info.contextEpoch, session->first);
        }
    }
    if (signIn.port != nullptr) {
        if (s.phase == sync::LinkPhase::Connected) {
            signIn.loopback = s.loopback;
            signIn.received(s.sessions);
            selectSignInAccount();
            for (auto it = pendingClaims_.begin(); it != pendingClaims_.end();) {
                const auto* offer = offerFor(it->first);
                if (offer && !it->second.flow) it->second.flow = offer->id;
                const bool refused = it->second.action && s.sessions.nextAction() > it->second.action &&
                    (!offer || offer->opener.empty());
                if (refused || (it->second.flow && (!offer || offer->id != it->second.flow)))
                    it = pendingClaims_.erase(it);
                else
                    ++it;
            }
        } else {
            pendingClaims_.clear();
            signInSelections_.clear();
            pendingLogins_.clear();
            signInFeedback_.clear();
            signIn.lost();
        }
    }
    if (s.phase == sync::LinkPhase::Connected)
        view->promptOpen = true;
    // The open secret requests, from the server's state; a link not connected loses the dialog and what was typed.
    if (secrets.port != nullptr) {
        if (s.phase == sync::LinkPhase::Connected) {
            secrets.prompt.received(s.sessions.requests());
        } else {
            secrets.closeVault();
            secrets.prompt.lost();
        }
    }
    phase = s.phase;
    settlePickedLogin();
    settleLogin();
    refreshPicker();
    heardMsAgo = s.heardMsAgo;
    view->connecting = s.phase == sync::LinkPhase::Connecting;
    // A quiet link ("No contact with <host> for N s") draws no caption: the Disconnected card says it a second later
    // (sync/disconnected.h kDisconnectedGraceMs), and one line saying it twice is chatter (2026-12-04).
    view->status = s.phase == sync::LinkPhase::Connected ? std::string() :
        sync::linkStatus(s.phase, host, s.heardMsAgo, s.problem);
    // The in-app runner already supplies a complete caption. A long host would push the reason offscreen.
    view->refusal = s.refused && s.phase == sync::LinkPhase::Failed ? s.problem : std::string();
    if (!NEXUS_PROCESSES && s.phase == sync::LinkPhase::Failed) {
        view->status = s.problem;
        // Keep the full version instructions on the update card.
        if (!sync::refusalIn(view->refusal).empty())
            view->status = s.problem.starts_with("This window") ? "Update this app." : "Update nexus-server.";
    }
}

void LinkSecrets::closeVault() {
    if (vault_.page != VaultPage::None && port) port->cancelVault();
    vaultValue_.clear();
    vault_ = {};
    operation_.clear();
    vaultName_.clear();
    binding_ = {};
}

bool LinkSecrets::openVault(std::string_view action, std::string_view name) {
    if (!activeVault || !port || (action != "show" && action != "set" && action != "names")) return false;
    const auto binding = activeVault();
    if (!binding.session || binding.ai.empty() || binding.account.empty()) return false;
    closeVault();
    binding_ = binding;
    operation_ = action;
    vaultName_ = name;
    vault_.id = (std::uint64_t{1} << 62) | ++generation_;
    vault_.account = binding.account;
    vault_.what = name.empty() ? text().vault_title : std::string(name);
    if (action == "set") {
        vault_.page = VaultPage::Write;
        vault_.why = name.empty() ? text().vault_enter_value : std::string(name) + ": " + text().vault_enter_value;
    } else fetchVault();
    return true;
}

void LinkSecrets::fetchVault() {
    if (port && port->startVault(binding_.session, binding_.ai, binding_.account, operation_, vaultName_,
                                 sync::SecretValue(vaultValue_.bytes()))) {
        vault_.page = operation_ == "set" ? VaultPage::Saving : VaultPage::Waiting;
        vault_.why.clear();     // no "Saving…"/"Opening…": it confirms the person's Return (2026-12-04)
    } else {
        vault_.page = operation_ == "set" ? VaultPage::Write : VaultPage::Message;
        vault_.why = operation_ == "set" ? text().vault_save_failed : text().vault_unavailable;
    }
}

const SecretAsk* LinkSecrets::showing() {
    if (vault_.page != VaultPage::None) {
        if (!activeVault || activeVault() != binding_) closeVault();
        else {
            bool ok = false;
            sync::SecretValue result;
            if ((vault_.page == VaultPage::Waiting || vault_.page == VaultPage::Saving) && port->finishVault(result, ok)) {
                vault_.page = VaultPage::Message;
                if (!ok && operation_ == "set") {
                    vault_.page = VaultPage::Write;
                    vault_.why = text().vault_save_failed;
                } else if (!ok) vault_.why = text().vault_failed;
                else if (operation_ == "set") {
                    // Saved: the card closes, with no "Saved." (the person pressed Return; nothing more is said:
                    // AGENTS.md "The server writes nothing of its own into a conversation" and the window's own
                    // confirmations, 2026-12-04).
                    vault_.page = VaultPage::None;
                    closeVault();
                }
                else if (operation_ == "show") {
                    vaultValue_ = std::move(result);
                    vault_.page = VaultPage::Read;
                    vault_.why.clear();
                } else {
                    std::istringstream names(result.bytes());
                    for (std::string name; std::getline(names, name);) vault_.names.push_back(std::move(name));
                    vault_.page = VaultPage::Names;
                    vault_.why = vault_.names.empty() ? text().vault_empty : "";
                }
            }
            if (vault_.page != VaultPage::None) return &vault_;
        }
    }
    if (const sync::SignInOffer* ask = signIn != nullptr ? signIn->codeAsk() : nullptr) {
        code_ = true;
        if (shown_.id != (ask->id | kCodeAsk)) {
            signIn->typeCode({});
            shown_ = SecretAsk{ask->id | kCodeAsk, ask->account, text().sign_in_code_name, std::string(),
                               text().sign_in_code_hint};
        }
        return &shown_;
    }
    if (signIn) signIn->typeCode({}); // Wipe a draft when its account or flow stops requesting it.
    code_ = false;
    const sync::SecretRequest* r = prompt.showing();
    if (r == nullptr) {
        return nullptr;
    }
    if (shown_.id != r->id) {
        shown_ = SecretAsk{r->id, r->account, r->what, r->askerName, r->why};
    }
    return &shown_;
}

std::string_view LinkSecrets::typed() {
    if (vault_.page != VaultPage::None) return vaultValue_.bytes();
    return code_ && signIn != nullptr ? std::string_view(signIn->typedCode().bytes()) :
                                        std::string_view(prompt.typed().bytes());
}

void LinkSecrets::type(std::string_view text) {
    if (vault_.page != VaultPage::None) {
        if (vault_.page == VaultPage::Write) vaultValue_ = sync::SecretValue(text);
        return;
    }
    if (code_ && signIn != nullptr) {
        signIn->typeCode(text);
    } else {
        prompt.type(text);
    }
}

void LinkSecrets::submit() {
    if (vault_.page != VaultPage::None) {
        if (vault_.page != VaultPage::Write || vaultValue_.empty() || !activeVault || activeVault() != binding_) return;
        if (vaultName_ == "API_KEY" || vaultName_.ends_with("_API_KEY")) {
            // A bearer key copied from a page may include clipboard padding.
            const std::string_view value = vaultValue_.bytes();
            constexpr std::string_view padding = " \t\r\n";
            const auto first = value.find_first_not_of(padding);
            if (first == std::string_view::npos) return;
            const auto last = value.find_last_not_of(padding);
            vaultValue_ = sync::SecretValue(value.substr(first, last - first + 1));
        }
        fetchVault();
        return;
    }
    if (code_ && signIn != nullptr) {
        signIn->submitCode();
        return;
    }
    sync::Action action;
    if (port != nullptr && prompt.submit(&action.request, &action.secret)) {
        action.kind = sync::ActionKind::SecretAnswer;
        port->send(std::move(action));
    }
}

void LinkSecrets::cancel() {
    if (vault_.page != VaultPage::None) { closeVault(); return; }
    if (code_ && signIn != nullptr) {
        signIn->dismissCode();      // the flow goes on to its deadline; Sign in in the tab asks again
        return;
    }
    sync::Action action;
    if (port != nullptr && prompt.cancel(&action.request)) {
        action.kind = sync::ActionKind::SecretCancel;
        port->send(std::move(action));
    }
}

const sync::ServerAI* FrameHost::activeAccountRoster() const {
    if (!model->tab_count() || model->tab(model->active()).kind != TabKind::AI)
        return nullptr;
    const auto& tab = model->tab(model->active());
    const auto& ais = accountState_.ais();
    const auto it = std::find_if(ais.begin(), ais.end(), [&](const auto& f) { return f.name == tab.name; });
    if (it != ais.end() && !it->accounts.empty()) return &*it;
    return tab.primaryChat() ? primaryRoster(accountState_.find(mirror.session(tab.id))) : nullptr;
}

// The primary conversation is no AI of the server's list: a fresh install has none, since setup makes the primary
// conversation alone. Its roster is the one account its session is on, which the server sends with the session
// (activeChoice reads the same). Without it the sign-in card had no account to list and was never drawn, and the
// card's own Enter found no roster to sign in from.
const sync::ServerAI* FrameHost::primaryRoster(const sync::SessionView* session) const {
    if (!session || !session->info.primaryAccount || session->info.primaryAccount->name != session->info.account)
        return nullptr;
    primaryRoster_.name = kPrimaryChat;
    primaryRoster_.accounts.assign(1, *session->info.primaryAccount);
    return &primaryRoster_;
}

const sync::AccountChoice* FrameHost::activeChoice() const {
    if (!model->tab_count()) return nullptr;
    const auto& tab = model->tab(model->active());
    const auto* session = accountState_.find(mirror.session(tab.id));
    if (!session) return nullptr;
    if (tab.primaryChat()) {
        const auto& choice = session->info.primaryAccount;
        return choice && choice->name == session->info.account ? &*choice : nullptr;
    }
    const auto* roster = activeAccountRoster();
    if (!roster) return nullptr;
    const auto it = std::find_if(roster->accounts.begin(), roster->accounts.end(),
                                 [&](const auto& a) { return a.name == session->info.account; });
    return it == roster->accounts.end() ? nullptr : &*it;
}

const sync::SignInOffer* FrameHost::offerFor(const std::string& account) const {
    const auto& offers = accountState_.offers();
    const auto it = std::find_if(offers.begin(), offers.end(), [&](const auto& o) { return o.account == account; });
    return it == offers.end() ? nullptr : &*it;
}

void FrameHost::selectSignInAccount() {
    // Servers from before the account roster used a show of the overlay to claim a flow.
    const auto& ais = accountState_.ais();
    if (!accountState_.first(kPrimaryChat) &&
        !std::any_of(ais.begin(), ais.end(), [](const auto& f) { return !f.accounts.empty(); })) {
        signIn.activeAccount.reset();
        return;
    }
    signIn.activeAccount = signInTarget().value_or(std::string{});
}

// The account whose sign-in page this window opens for the AI that shows: one /account or the card signs in, else the account the
// AI's session is on.
std::optional<std::string> FrameHost::signInTarget() const {
    if (const auto it = pendingLogins_.find(selectedSession()); it != pendingLogins_.end())
        return it->second.account;
    const auto* choice = activeChoice();
    if (!choice) return std::nullopt;
    return choice->name;
}

sync::SessionId FrameHost::selectedSession() const {
    return model->tab_count() ? mirror.session(model->tab(model->active()).id) : 0;
}

bool FrameHost::signInTakesEnter() const {
    // activateSignIn's own conditions, in its order, each answered as it answers it.
    if (view->accountPicker) return true;
    if (!link) return false;
    // A switch to a named account on its way takes no Enter: the card went on the choice, and the prompt is the
    // person's again (Glenn, 2026-12-03: "There should not be things where we sit and wait for a RTT before closing a
    // dialog on some input."); what is sent follows the switch on the link. A relative command or a sign-out names no
    // account ahead of the server, which may yet ask for a sign-in: Enter keeps the draft until it answers.
    if (model->tab_count()) {
        const auto pending = accountSelections_.find(mirror.session(model->tab(model->active()).id));
        if (pending != accountSelections_.end()) return pending->second.target.empty();
    }
    const auto* choice = activeChoice();
    if (!choice) return false;
    if (!choice->needsSignIn && !offerFor(choice->name)) return false;
    if (phase != sync::LinkPhase::Connected) return true;
    return accountState_.find(mirror.session(model->tab(model->active()).id)) != nullptr;
}

// What was sent while this window's model-limit choice was on its way (submit): once the server has taken the choice,
// sent, in order, and each sending bubble given its action; if the session is still at the same limit (the choice was
// refused: the server's reason is in the tab, and the card is back), each goes back to the tab's held bubble, and the
// window says so. Never sent behind a limit the choice did not lift.
void FrameHost::sendAfterChoice(const sync::Sessions& state) {
    for (auto it = afterChoice_.begin(); it != afterChoice_.end();) {
        if (limitSelections_.contains(it->first)) {
            ++it;
            continue;
        }
        const auto* session = state.find(it->first);
        const bool landed = session && !session->info.limitRequest;
        for (auto& item : it->second) {
            auto& tabId = item.tab;
            auto& action = item.action;
            auto bubble = std::find_if(view->outgoing.begin(), view->outgoing.end(), [&](const auto& b) {
                return b.tab == tabId && b.action == 0 && b.text == action.text;
            });
            if (landed && link) {
                const auto number = link->send(sync::Action(action));
                if (bubble != view->outgoing.end()) {
                    bubble->action = number;
                    if (bubble->wakeOnSend) sendTakeQueue(it->first, action.stopGeneration);
                }
                continue;
            }
            if (bubble != view->outgoing.end()) view->outgoing.erase(bubble);
            unblip(it->first);      // its press blipped (a prompt sent after the choice is never a Nexus command)
            mirror.restoreHeld(*model, it->first, tabId, action.text);    // back in its session's held bubble
            view->problem = "The switch did not happen: the message is back in its queue.";
        }
        it = afterChoice_.erase(it);
    }
}

// After a state is applied: each session made by the create of a new session's page the person closed (Command-W,
// Mirror::closeNewPage) is archived, once, as Command-W's yes archives (a stop, the close that says archive, an ensure);
// and a Command-N that waited for that create to be answered (Mirror::awaitNewDeferred) sends its create now, copying
// the session the tab shows, or, refused by newSession (the sessions full), goes back as a refused create does.
void FrameHost::newPagesAfterApply() {
    for (const sync::SessionId id : mirror.takeArchives()) {
        const auto* session = accountState_.find(id);
        if (!session || !link) continue;
        for (std::size_t i = 0; i < model->tab_count(); ++i) {
            if (model->tab(i).kind != TabKind::AI || model->tab(i).name != session->info.aiName) continue;
            cancelUploads(session->info.aiName, id);
            for (auto action : sync::closeActions(*model, i, mirror, true, id, serverCapabilities_))
                link->send(std::move(action));
            break;
        }
    }
    for (std::size_t i = 0; i < model->tab_count(); ++i)
        if (model->tab(i).kind == TabKind::AI && mirror.createDue(model->tab(i).id)) sendDue(i);
}

// The create or load the AI tab at index `i` holds back (Mirror::createDue), sent now: a load (Command-L) as it was
// pressed, naming the session the tab showed for a refusal to be said in; a create copying the session the tab
// shows. With no server, or a create newSession refuses (the sessions full), it goes back as a refused one does.
void FrameHost::sendDue(std::size_t i) {
    const Tab& tab = model->tab(i);
    std::string why;
    if (const sync::SessionId id = mirror.loading(tab.id); id != 0 && link) {
        sync::Action load;
        load.kind = sync::ActionKind::Load;
        load.session = id;
        load.request = mirror.session(tab.id);
        mirror.loadSent(tab.id, link->send(std::move(load)));
        return;
    }
    sync::Action create;
    sync::SessionId mark = 0;
    if (mirror.loading(tab.id) == 0 && link &&
            sync::newSession(accountState_, tab.name, mirror.session(tab.id), 0, &create, &mark, &why)) {
        mirror.createSent(tab.id, std::max(mark, mirror.highestSeen(tab.id)), link->send(std::move(create)));
        return;
    }
    mirror.createRefused(*model, i, accountState_);
    if (!why.empty()) view->problem = why;
    sendAfterCreate();
}

// What was entered on a new session's page before the server made it (submit, Mirror::awaitNewShown): once it is made,
// sent to it in order, each sending bubble given its action; if the create was refused, or the person went to another
// session, each goes back to the tab's held bubble, in order, and the window says so. Nothing typed is lost.
// The words a session's label takes from ui_text (sync::SessionWords): its fresh name, and the opening prompt.
sync::SessionWords FrameHost::sessionWords() const {
    if (!view || !view->look) return {"new session", ""};
    return {view->look->words.session_unnamed, view->look->words.session_new_prompt};
}

// Command-N's opening prompt (Glenn, 2026-12-04: "When I load a new session with cmd-n, please implicitly put in as if
// i typed it "Let's begin""): ui_text session_new_prompt, sent to the new session first, once it is made, as a send
// the person made. It goes to the AI only (Glenn, 2026-12-05: "when a new session starts with cmd-N, I don't want to
// see this. 'Let's begin' should only go to the AI, not on the screen."): its outgoing entry is hidden, never drawn,
// keeping only the AI shown at work until the server takes it, and the server keeps no entry of it. It names no session
// (Action::opening). "" sends nothing. Only here, for a session Command-N made: a switch, a load or a session the
// server made sends nothing.
void FrameHost::queueOpening(std::size_t tabId) {
    if (!mirror.pending(tabId) || !afterCreate_.open(tabId, sessionWords().opening,
            composedUnder(model->tab(model->active()).name))) return;
    view->outgoing.push_back({tabId, 0, sessionWords().opening, true, 0});
}

void FrameHost::sendAfterCreate() {
    for (const auto tab : afterCreate_.tabs()) {
        const auto [end, made] = mirror.takeWaitEnd(tab);
        if (end == sync::Mirror::WaitEnd::None && mirror.pending(tab)) continue;
        const bool sent = end == sync::Mirror::WaitEnd::Made && link;
        auto settled = afterCreate_.settle(tab, sent, made);
        const auto bubbleOf = [&](const sync::Action& action) {
            return std::find_if(view->outgoing.begin(), view->outgoing.end(), [&](const auto& b) {
                return b.tab == tab && b.action == 0 && b.hidden == action.opening && b.text == action.text;
            });
        };
        for (auto& action : settled.send) {
            auto bubble = bubbleOf(action);
            // Each blipped already: a typed prompt on the press (view.cpp); the prompt that shows for it makes no blip
            // (pollLink). The opening prompt shows nothing, so it is not counted: a count for it would silence the blip
            // of the next prompt that shows. Nor is a Nexus command pressed (unblipped_), which played none and shows
            // no prompt.
            const auto silent = unblipped_.find({tab, action.text});
            if (silent != unblipped_.end()) unblipped_.erase(silent);
            else if (!action.opening) ++blipped_[made];
            const auto number = link->send(sync::Action(action));
            if (bubble != view->outgoing.end()) {
                bubble->action = number;
                bubble->session = made;
                if (bubble->wakeOnSend) sendTakeQueue(made, action.stopGeneration);
            }
        }
        // The opening is the window's own: its hidden entry goes, and it never goes into the person's held bubble.
        for (const auto& action : settled.dropped) {
            if (auto bubble = bubbleOf(action); bubble != view->outgoing.end()) view->outgoing.erase(bubble);
            if (const auto silent = unblipped_.find({tab, action.text}); silent != unblipped_.end()) unblipped_.erase(silent);
        }
        // Back to the held bubble newest first: restore_held puts each before what it holds, so the order stays.
        for (auto action = settled.back.rbegin(); action != settled.back.rend(); ++action) {
            if (auto bubble = bubbleOf(*action); bubble != view->outgoing.end()) view->outgoing.erase(bubble);
            if (const auto silent = unblipped_.find({tab, action->text}); silent != unblipped_.end()) unblipped_.erase(silent);
            for (std::size_t i = 0; i < model->tab_count(); ++i)
                if (model->tab(i).id == tab) model->restore_held(i, action->text);
        }
        if (!settled.back.empty())
            view->problem = end == sync::Mirror::WaitEnd::Left
                ? "Left the new session before it was made: what you entered is held, unsent."
                : end == sync::Mirror::WaitEnd::Closed
                ? "Closed the new session before it was made: what you entered is held, unsent."
                : "The new session was not made: what you entered is held, unsent.";
    }
}

bool FrameHost::sendRefused(std::size_t i, const std::string& text) const {
    // submit's own refusals, in its order, each local and instant: none waits on the server.
    if (i >= model->tab_count() || text == "/logout") return true;
    const bool command = i == model->active() && view->windowApp.surface.promptCommand;
    if (model->tab(i).kind == TabKind::AI && mirror.pending(model->tab(i).id)) return !command && upload_.valid();
    const sync::SessionId session = sync::sessionOf(*model, i, mirror);
    const auto* current = accountState_.find(session);
    // At a model limit nothing is sent, unless this window's choice is on its way: then it goes once the choice lands
    // (submit, afterChoice_), but for attachments, which wait for the next send.
    if (!command && current && current->info.limitRequest &&
            (!limitSelections_.contains(current->id) || attachments_.readyIn(model->tab(i).id))) return true;
    if (!command && i == model->active() && signInTakesEnter()) return true;
    if (!command && upload_.valid()) return true;
    if (model->tab(i).kind != TabKind::AI || session == 0) return true;
    // takePrompt: a prompt over the limit is refused; a blank one goes only with ready attachments.
    if (sync::blankText(text)) return !attachments_.readyIn(model->tab(i).id);
    return text.size() > sync::Limits{}.text;
}

// models/PressedLook.tla Shown: only ever from the server's idle to at work, never to idle (GreyFromServerIdle,
// PressedIsNeverGrey); the sent bubble, and so this look, goes once the server's state holds the prompt (pollLink;
// PressEndsWhenHeld). Bound by tests/window/pressed_look_walk.cpp.
CursorState FrameHost::cursorShown(std::size_t tabId) const {
    const sync::Activity* served = mirror.activity(tabId);
    sync::Activity pressed{};
    const sync::Activity* shown = served;
    if (mirror.pending(tabId)) {
        // A new session's page (Command-N) until the window hears the server's answer to its create: the AI shown at
        // work, from the press, whatever the session shown before is doing (Glenn, 2026-12-04: "Please always go to
        // activity of the AI in the knight rider pip while you are loading that AI in the new session. always flashing
        // like active. otherwise, seems like not working, doing anything."; PressedLook.tla PendingIsActive). The
        // strip is the tab's, so the server's own look of the new session takes over with no restarted sweep.
        shown = &(pressed = sync::Activity::Busy);
    } else if (served != nullptr && mirror.session(tabId) != 0 && *served == sync::Activity::Idle &&
            std::any_of(view->outgoing.begin(), view->outgoing.end(), [&](const auto& b) {
                return b.tab == tabId && b.session == mirror.session(tabId);
            })) {
        // A prompt sent and not yet in the server's state: the AI shown at work from the press.
        shown = &(pressed = sync::Activity::Busy);
    }
    return sync::withCredits(sync::cursorFrom(phase, heardMsAgo, shown), mirror.credits(tabId));
}

void FrameHost::settlePressed() {
    const auto next = accountState_.nextAction();
    const auto applied = [&](std::uint64_t action) { return !next || next > action; };
    // An answer (a refusal, a goal not taken) after the press.
    const auto answered = [&](const sync::SessionView& session, std::uint64_t total) {
        for (auto index = std::max(total, session.first); index < session.total(); ++index)
            if (session.entries[index - session.first]->answer) return true;
        return false;
    };
    const auto atWork = [](const sync::SessionView& session) {
        return session.activity == sync::Activity::Busy || session.activity == sync::Activity::Working;
    };
    std::erase_if(pressedGoals_, [&](const auto& pressed) {
        const auto* session = accountState_.find(pressed.first);
        if (!session || !next) return true;
        if (!applied(pressed.second.action)) return false;
        // Held by the server (a text goal at once; a native one once its harness says so), refused, or not taken
        // (models/PressedLook.tla GoalEnds, GoalClears).
        return session->info.goal == pressed.second.text || !atWork(*session) || answered(*session, pressed.second.total);
    });
}

bool FrameHost::activateSignIn() {
    if (!signInTakesEnter()) return false;
    if (view->accountPicker) return true;
    if (!link) return false;
    if (model->tab_count() && accountSelections_.contains(mirror.session(model->tab(model->active()).id))) {
        return true;    // the switch already runs: no "Switching accounts." caption (the window's confirmations, 2026-12-04)
    }
    const auto* choice = activeChoice();
    if (!choice) return false;
    const auto* offer = offerFor(choice->name);
    if (!choice->needsSignIn && !offer) return false;
    if (phase != sync::LinkPhase::Connected) {
        signInFeedback_.outcome(selectedSession(), "Reconnect to the nexus server to sign in. Your draft is kept.");
        return true;
    }
    const auto session = mirror.session(model->tab(model->active()).id);
    const auto* current = accountState_.find(session);
    if (!current) return false;
    if (sync::usesLocalSignInPage(current->info.harness) && !sync::signsInOnDevicePage(current->info.harness) &&
            !signIn.canOpenPage(current->info.harness)) {
        signInFeedback_.outcome(selectedSession(), view->windowApp.surface.words.sign_in_server_machine);
        return true;
    }
    if (offer && !offer->opener.empty()) {
        if (offer->opener != signIn.opener.token()) {
            signInFeedback_.outcome(selectedSession(), "This sign-in is open in another nexus window.");
            return true;
        }
        if (!signIn.ownsActiveSession(choice->name)) {
            signInFeedback_.outcome(session, "Continue this sign-in in the tab that started it.");
            return true;
        }
        signIn.choose(choice->name);
        signInFeedback_.progress(selectedSession(), signIn.reopen(*offer));
        return true;
    }
    signIn.choose(choice->name);
    if (pendingClaims_.contains(choice->name)) {
        return true;    // the claim is on its way: no caption (the window's confirmations, 2026-12-04)
    }
    // No "Signing in to …" caption (Glenn, 2026-12-01: "Stop showing me status text in the popup"; the window's own
    // confirmations, 2026-12-04): the press opens the sign-in itself, its visible change on the input event.
    sync::Action action;
    action.kind = sync::ActionKind::SignInClaim;
    action.pastesCode = true;
    action.offMachine = signIn.offMachine(current->info.harness);
    action.account = choice->name;
    action.session = session;
    action.request = offer ? offer->id : 0;
    action.text = signIn.opener.token();
    const auto flow = action.request;
    signIn.claimSessions[choice->name] = session;
    pendingClaims_[choice->name] = {flow, link->send(std::move(action))};
    return true;
}

void FrameHost::refreshPicker() {
    auto& picker = view->accountPicker;
    if (!picker) return;
    const auto* roster = activeAccountRoster();
    if (phase != sync::LinkPhase::Connected || !roster || (view->secrets && view->secrets->showing())) {
        picker.reset();
        return;
    }
    const auto tab = model->tab(model->active()).id;
    const auto* session = accountState_.find(mirror.session(tab));
    if (!session || !picker->refresh(tab, *session, *roster, view->windowApp.centeredAccounts))
        picker.reset();
}

void FrameHost::setAccount(sync::SessionId session, const std::string& target, const std::string& previous) {
    if (!link) return;
    sync::Action action;
    action.kind = sync::ActionKind::SetAccount;
    action.session = session;
    action.account = previous;
    action.text = target;
    const auto number = link->send(std::move(action));
    // A named account shows as the session's from this press (accountCaption, the /account card's mark); a relative
    // command ("+next") or the automatic mode names none ahead of the server.
    const bool named = !target.empty() && target.front() != '+' && target != sync::kAutoAccountTarget;
    if (accountState_.nextAction()) accountSelections_[session] = {number, named ? target : std::string()};
    signInFeedback_.personActed(session);   // a switch ends the session's sign-in notice (sync/sign_in_notices.h)
}

const std::string& FrameHost::shownAccount(const sync::SessionView& session) const {
    const auto it = accountSelections_.find(session.id);
    return it != accountSelections_.end() && !it->second.target.empty() ? it->second.target : session.info.account;
}

void FrameHost::noteSetting(sync::SessionId session, const std::string& text, std::uint64_t action) {
    if (!accountState_.nextAction()) return;     // an older server's state names no action to wait for
    const auto* current = accountState_.find(session);
    if (!current) return;
    const auto* previous = settingSelections_.contains(session) ? &settingSelections_[session] : nullptr;
    // The model the effort is checked against is the one shown: a /model sent just before counts.
    const std::string shownModel = previous && !previous->model.empty() ? previous->model : current->info.model;
    const auto shown = settingShown(current->info.catalog, shownModel, text);
    if (!shown) return;
    auto& pending = settingSelections_[session];
    pending.action = action;
    if (!shown->model.empty()) pending.model = shown->model;
    if (!shown->effort.empty()) pending.effort = shown->effort;
}

void FrameHost::chooseAccount(std::string account) {
    // Revalidate against the latest server snapshot at the time of this click or keypress.
    refreshPicker();
    auto& picker = view->accountPicker;
    if (!picker) return;
    const auto session = picker->session;
    const bool current = picker->current == account;
    const auto selected = picker->choice(account);
    picker.reset();
    if (view->windowApp.centeredAccounts && view->windowApp.signInOnSelect) {
        if (current || selected) startLogin(account, !current);   // as the card's row (accountAction "sign_in:")
        return;
    }
    if (selected && !accountSelections_.contains(session)) {
        setAccount(session, *selected);
        if (view->windowApp.signInOnSelect)
            signInSelections_[session] = *selected;
    }
}

void FrameHost::pickerCommand(const std::string& command) {
    auto& picker = view->accountPicker;
    if (command == "cancel") {
        picker.reset();
        return;
    }
    const bool wasOpen = picker.has_value();
    refreshPicker();
    if (wasOpen && !picker) return;
    if (command == "confirm") {
        if (picker) chooseAccount(picker->options[picker->highlighted].name);
        return;
    }
    if (command != "open" && command != "previous" && command != "next") return;
    const int direction = command == "next" ? 1 : command == "previous" ? -1 : 0;
    if (picker) {
        picker->step(direction);
        return;
    }
    picker = previewAccounts(direction);
}

std::optional<AccountPicker> FrameHost::previewAccounts(int direction) const {
    if (phase != sync::LinkPhase::Connected || (view->secrets && view->secrets->showing())) return std::nullopt;
    const auto* roster = activeAccountRoster();
    if (!roster) return std::nullopt;
    const auto tab = model->tab(model->active()).id;
    const auto* session = accountState_.find(mirror.session(tab));
    if (!session || accountSelections_.contains(session->id)) return std::nullopt;
    return AccountPicker::open(tab, *session, *roster, direction, view->windowApp.centeredAccounts,
                               signingIn(session->id));
}

const sync::ServerAI* FrameHost::rosterOf(sync::SessionId id) const {
    const auto* session = accountState_.find(id);
    if (!session) return nullptr;
    const auto& ais = accountState_.ais();
    const auto it = std::find_if(ais.begin(), ais.end(),
                                 [&](const auto& f) { return f.name == session->info.aiName; });
    if (it != ais.end() && !it->accounts.empty()) return &*it;
    return session->info.aiName == kPrimaryChat ? primaryRoster(session) : nullptr;
}

// Claim enrollment for the selected account, or request the server's saved-account switch from the signed-in accounts
// dialog.
std::uint64_t FrameHost::claimAccount(sync::SessionId session, const std::string& account, const std::string& ai,
                                      bool offMachine) {
    if (!link) return 0;
    sync::Action action;
    action.kind = sync::ActionKind::SignInClaim;
    action.pastesCode = true;
    action.offMachine = offMachine;
    action.account = account;
    action.aiName = ai;
    action.session = session;
    action.request = 0;
    action.text = signIn.opener.token();
    signIn.claimSessions[account] = session;
    return link->send(std::move(action));
}

// Enroll the named slot independently of the account serving this conversation.
void FrameHost::startLogin(const std::string& account, bool select) {
    if (!link || phase != sync::LinkPhase::Connected || !model->tab_count()) {
        signInFeedback_.outcome(selectedSession(), "Reconnect to the nexus server to sign in.");
        return;
    }
    startSessionLogin(selectedSession(), account, select);
}

void FrameHost::startSessionLogin(sync::SessionId session, const std::string& account, bool select) {
    const auto* current = accountState_.find(session);
    const auto* roster = rosterOf(session);
    if (!current || !roster) return;
    const auto it = std::find_if(roster->accounts.begin(), roster->accounts.end(),
                                 [&](const auto& a) { return a.name == account; });
    if (it == roster->accounts.end() || !pickable(*it)) return;
    if (select && accountSelections_.contains(session)) return;
    pickedLogin_.reset();
    // The account picked now is the person's newest choice: it replaces a sign-in still pending in this tab, never
    // waits behind it (Glenn, 2026-12-01: "NO i don't want that." of "Finish the pending account sign-in first.").
    if (const auto pending = pendingLogins_.find(session); pending != pendingLogins_.end() && pending->second.account != account) {
        if (const auto claim = signIn.claimSessions.find(pending->second.account);
            claim != signIn.claimSessions.end() && claim->second == session) {
            pendingClaims_.erase(pending->second.account);
            signIn.claimSessions.erase(claim);
        }
        pendingLogins_.erase(pending);
    }
    if (!it->needsSignIn) {
        signInFeedback_.end(session);
        if (select && current->info.account != account) {
            setAccount(session, account, current->info.account);
            const auto selection = accountSelections_.find(session);
            if (selection != accountSelections_.end())
                pickedLogin_ = PickedLogin{session, current->info.account, account, selection->second.action, current->total()};
        }
        return;
    }
    if (sync::usesLocalSignInPage(current->info.harness) && !sync::signsInOnDevicePage(current->info.harness) &&
            !signIn.canOpenPage(current->info.harness)) {
        signInFeedback_.outcome(session, view->windowApp.surface.words.sign_in_server_machine);
        return;
    }
    const auto* offer = offerFor(account);
    if (offer && !offer->opener.empty() && offer->opener != signIn.opener.token()) {
        signInFeedback_.outcome(session, "This sign-in is open in another nexus window.");
        return;
    }
    if (pendingClaims_.contains(account)) {
        if (offer && offer->opener == signIn.opener.token()) signInFeedback_.progress(session, signIn.reopen(*offer));
        return;
    }
    auto& login = pendingLogins_[session];
    login = {account, select ? std::optional(current->info.account) : std::nullopt};
    signIn.choose(account);     // no "Signing in to …" caption (as activateSignIn)
    if (offer && offer->opener == signIn.opener.token()) {
        // It rides that flow: when the flow ends unsigned, so does it (settleLogin), never left pending to switch the
        // conversation whenever the account is signed in later (models/WindowLogin.tla FlowLive).
        login.flow = offer->id;
        signInFeedback_.progress(session, signIn.reopen(*offer));
        return;
    }
    login.action = claimAccount(session, account, current->info.aiName, signIn.offMachine(current->info.harness));
    pendingClaims_[account] = {0, login.action};
}

// A Claude sign-in asks Claude's page for the account first when another of the AI's accounts is signed in already:
// the browser very likely holds that one's Claude session, and Claude's authorize page would hand that login over
// without a word (Glenn, 2026-12-01, of "Logged in as glenn@mas-bandwidth.com" in small print under an Authorize meant
// for glenn.fiedler@gmail.com: "it's a footgun"). A first account's sign-in, with none signed in beside it, opens the
// address as it is; so does the try after one that asked and did not finish (settleLogin), so nothing is ever stuck on
// a form of the address that does not work.
std::string FrameHost::chooseAccountFirst(const std::string& account) {
    const auto claimed = signIn.claimSessions.find(account);
    const auto* roster = rosterOf(claimed != signIn.claimSessions.end() ? claimed->second : selectedSession());
    if (!roster || plainNext_.contains(account)) return {};
    std::string email;
    bool another = false;
    for (const auto& a : roster->accounts) {
        if (a.name == account) email = a.email;
        else if (!a.needsSignIn) another = true;
    }
    if (email.empty() || !another) return {};
    askedForAccount_.insert(account);
    return email;
}

// Only a deliberate pick in this window can open a login. A refusal can arrive with the switch
// acknowledgement (no enrollment on disk) or on the first turn using a saved ChatGPT login.
void FrameHost::settlePickedLogin() {
    if (!pickedLogin_) return;
    auto& pick = *pickedLogin_;
    const auto* session = accountState_.find(pick.session);
    if (phase != sync::LinkPhase::Connected || !session || selectedSession() != pick.session ||
        !accountState_.nextAction()) {
        pickedLogin_.reset();
        return;
    }
    if (accountState_.nextAction() <= pick.action) return;
    const bool switched = session->info.account == pick.target;
    const auto* roster = rosterOf(pick.session);
    if (!roster) {
        pickedLogin_.reset();
        return;
    }
    const auto choice = std::find_if(roster->accounts.begin(), roster->accounts.end(),
                                     [&](const auto& a) { return a.name == pick.target; });
    for (auto n = std::max(pick.nextEntry, session->first); n < session->total(); ++n) {
        const auto kind = session->entries[n - session->first]->kind;
        if (switched && (kind == EntryKind::AI || kind == EntryKind::Tool)) {
            pickedLogin_.reset();
            return;
        }
    }
    if (choice != roster->accounts.end() && choice->needsSignIn &&
        (switched || (!pick.switched && session->info.account == pick.previous))) {
        const auto id = pick.session;
        const std::string target = pick.target;
        pickedLogin_.reset();
        startSessionLogin(id, target, !switched);
        return;
    }
    if (!switched || choice == roster->accounts.end()) {
        pickedLogin_.reset();
        return;
    }
    pick.switched = true;
    pick.nextEntry = session->total();
}

// The roster confirms enrollment for the chosen slot, independently of session selection.
void FrameHost::settleLogin() {
    for (auto it = pendingLogins_.begin(); it != pendingLogins_.end();) {
        const auto id = (it++)->first;
        settleLogin(id);
    }
}

void FrameHost::settleLogin(sync::SessionId id) {
    const auto login = pendingLogins_.find(id);
    if (login == pendingLogins_.end()) return;
    const auto& account = login->second.account;
    const auto* roster = rosterOf(id);
    const auto* session = accountState_.find(id);
    const sync::AccountChoice* choice = nullptr;
    if (roster) {
        const auto it = std::find_if(roster->accounts.begin(), roster->accounts.end(),
                                     [&](const auto& a) { return a.name == account; });
        if (it != roster->accounts.end()) choice = &*it;
    }
    if (phase != sync::LinkPhase::Connected || !session || !choice) {
        pendingLogins_.erase(login);
        return;
    }
    const auto* offer = offerFor(account);
    const bool owns = offer && offer->opener == signIn.opener.token();
    // Its claim answered; or, for one that reopened a flow this window held, that flow gone or no longer this window's.
    const bool ended = login->second.action ? accountState_.nextAction() > login->second.action
        : login->second.flow && (!offer || offer->id != login->second.flow || !owns);
    const auto outcome = slotEnrollment(choice->needsSignIn, ended, owns);
    if (outcome == SlotEnrollment::Verified) {
        if (login->second.switchFrom == session->info.account && account != session->info.account &&
            !accountSelections_.contains(id))
            setAccount(id, account, session->info.account);
        askedForAccount_.erase(account);
        plainNext_.erase(account);
        pendingLogins_.erase(login);
        signInFeedback_.end(id);
    } else if (outcome == SlotEnrollment::Failed) {
        // The server moved the conversation to another account while this sign-in ran: the person signed in as that
        // account, its login is kept there, and the conversation is on it (Hub::signInEnrolledAs). Nothing failed, so
        // nothing is said (Glenn, 2026-12-01: "just do the fucking login!").
        const bool landedElsewhere = session->info.account != account &&
            session->info.account != login->second.switchFrom;
        // The next try of this account takes the other form of the address: the plain one after a try that asked
        // Claude's page for the account, so that a sign-in can never be stuck on a form that does not work.
        if (askedForAccount_.erase(account)) plainNext_.insert(account); else plainNext_.erase(account);
        pendingClaims_.erase(account);
        pendingLogins_.erase(login);
        if (landedElsewhere) {
            signInFeedback_.end(id);
        } else {
            signInFeedback_.outcome(id, "The sign-in to " + accountShownAs(*choice) +
                                            " did not finish. Retry /account for this account.");
        }
    }
}

void FrameHost::wireAccountMenu() {
    view->accountMenuRows = [this]() -> std::optional<std::vector<AccountMenuRow>> {
        if (phase != sync::LinkPhase::Connected || !model->tab_count()) return std::nullopt;
        const auto* roster = activeAccountRoster();
        const auto* session = accountState_.find(mirror.session(model->tab(model->active()).id));
        if (!roster || !session || accountSelections_.contains(session->id)) return std::nullopt;
        return accountMenuRows(*roster, session->info.account);
    };
    view->accountLoginRows = [this]() -> std::vector<AccountMenuRow> {
        const auto* roster = phase == sync::LinkPhase::Connected ? activeAccountRoster() : nullptr;
        if (!roster) return {};
        const auto* session = model->tab_count() ? accountState_.find(mirror.session(model->tab(model->active()).id)) : nullptr;
        return accountLoginRows(*roster, session ? shownAccount(*session) : std::string());
    };
    view->switchAccount = [this](const std::string& account) {
        if (phase != sync::LinkPhase::Connected || !model->tab_count()) return;
        const auto* roster = activeAccountRoster();
        const auto* session = accountState_.find(mirror.session(model->tab(model->active()).id));
        if (!roster || !session || session->info.account == account || accountSelections_.contains(session->id)) return;
        view->accountPicker.reset();
        startLogin(account, true);
    };
    view->selectAccount = [this](const std::string& account) { startLogin(account, true); };
    view->loginAccount = [this](const std::string& account) { startLogin(account); };
    view->logoutTarget = [this](std::string& account, std::string& shown, std::string& next) {
        if (!link || phase != sync::LinkPhase::Connected) {
            view->problem = view->windowApp.surface.words.connect_sign_out;
            return false;
        }
        const auto* choice = activeChoice();
        if (!choice) {
            view->problem = "The server has not confirmed a selected account for this conversation.";
            return false;
        }
        account = choice->name;
        shown = accountShownAs(*choice);
        next.clear();
        return true;
    };
    view->logout = [this] {
        const auto* choice = activeChoice();
        if (!choice || !model->tab_count() || model->tab(model->active()).id != view->accounts.dialogTab ||
            choice->name != view->accounts.logoutAccount) {
            view->problem = "The selection changed. Open /logout in the conversation you want to log out of.";
            return false;
        }
        return view->signOut && view->signOut();
    };

}

std::string FrameHost::soundScope() const {
    if (!model || !model->tab_count()) return {};
    const auto& tab = model->tab(model->active());
    if (tab.kind != TabKind::AI) return {};
    const auto* session = accountState_.find(mirror.session(tab.id));
    if (!session) return link ? std::string{} : "local " + tab.name;
    return std::to_string(session->id) + " " + session->info.aiName + " " + session->info.account;
}

LimitOffer FrameHost::currentLimit() const {
    if (!model->tab_count()) return {};
    const auto& tab = model->tab(model->active());
    if (tab.kind != TabKind::AI) return {};
    const auto* session = accountState_.find(mirror.session(tab.id));
    if (!session || !session->info.limitRequest) return {};
    const auto& info = session->info;
    return {session->id, info.limitRequest, info.account, info.limitAccount, info.limitModel,
        limitSelections_.contains(session->id) || accountSelections_.contains(session->id),
        phase == sync::LinkPhase::Connected};
}

void FrameHost::wire() {
    // The menu of the live sessions of the AI in front (view.cpp sessionDropMenu): from the newest state, each row's
    // light as the tab's cursor would show it, the shown one's as the cursor shows it now (a prompt just pressed).
    view->sessionList = [this] {
        std::vector<SessionMenuRow> rows;
        if (!model->tab_count()) return rows;
        const Tab& tab = model->tab(model->active());
        if (tab.kind != TabKind::AI) return rows;
        for (const auto& row : sync::sessionRows(accountState_, tab.name, mirror.session(tab.id), sessionWords())) {
            if (mirror.archived(row.id)) continue;     // closed while it was being made: on its way out, never shown
            const auto* session = accountState_.find(row.id);
            const CursorState state = row.shown ? cursorShown(tab.id)
                : sync::withCredits(sync::cursorFrom(phase, heardMsAgo, &row.activity),
                                    session ? session->credits : sync::Credits{});
            rows.push_back({row.id, row.label, state, row.shown});
        }
        return rows;
    };
    // A row picked in the menu: the tab in front shows that session, from its start, its own draft back (Mirror::show).
    view->showSession = [this](std::uint64_t id) {
        if (model->tab_count()) switchSession(model->active(), id);
    };
    // The session the tab in front shows, for Command-W's question; 0 for none or the primary conversation's.
    view->shownSession = [this]() -> std::uint64_t {
        if (!model->tab_count()) return 0;
        const Tab& tab = model->tab(model->active());
        if (tab.kind != TabKind::AI || tab.primaryChat() || mirror.pending(tab.id)) return 0;
        return mirror.session(tab.id);
    };
    // Command-W, answered yes: a stop of the session's turn, then the session archived (a close that says so, carried
    // out while its AI works too) and an ensure of its AI (sync::closeActions). The tab shows the neighbour.
    // The session is the one the tab shows, or (Command-W from the open session menu) another live session of its AI.
    view->archiveSession = [this](std::uint64_t id, bool closeCue) {
        if (!model->tab_count() || !link) return;
        const bool shown = mirror.session(model->tab(model->active()).id) == id;
        bool live = shown;
        if (!live && view->sessionList)
            for (const auto& row : view->sessionList()) live = live || row.id == id;
        if (!live) return;   // the tab moved on while it asked, or the session went
        const auto actions = sync::closeActions(*model, model->active(), mirror, true, shown ? 0 : id,
                                                serverCapabilities_);
        if (actions.empty()) {
            view->problem = "This tab shows no session that can be archived.";
            return;
        }
        // The close cue, once, before the sends (view.h), unless the question's yes played its accept cue in its place
        // (Glenn, 2026-12-05: Enter on "Archive <session name>?" plays the generic selection sound alone).
        cancelUploads(model->tab(model->active()).name, id);
        if (closeCue) view->chirpClosed();
        for (auto action : actions) link->send(std::move(action));
    };
    // Command-L: a page of the AI's archived sessions (LinkPort::requestArchived; stepArchived takes the answers).
    view->askArchived = [this](const std::string& ai, std::uint64_t before) {
        if (link != nullptr) {
            view->archived.askedBelow = before;
            link->requestArchived(ai, before);
        } else {
            view->archived.asking = false;
            view->archived.problem = "This window has no server to ask for archived sessions.";
        }
    };
    // Command-L's pick (Glenn, 2026-12-04: "command-l = LOAD"): the load of an archived session, for the server to
    // decide (Hub::loadSession), naming the session the tab shows for a refusal to be said in. The press is answered in
    // its frame: the session's page, pending, as Command-N's is (Mirror::awaitLoadShown), what is typed there kept for
    // it (sendAfterCreate); it takes the tab once the server holds it again, at its place by creation in the menu. One
    // create or load of the tab's is with the server at a time: pressed while one is out (a Command-N's, a closed or
    // left page's), the load waits and goes once that one is answered, whatever the answer (newPagesAfterApply;
    // models/TabSessions.tla Load, OneCreateOut). A pending page is left first, as a pick leaves it. A load of the
    // session already on its way, or of one the tab shows, does nothing; one the server holds again already (another
    // window loaded it) is shown as a pick.
    view->loadSession = [this](std::uint64_t id) {
        if (!model->tab_count()) return;
        const std::size_t i = model->active();
        const std::size_t tabId = model->tab(i).id;
        if (model->tab(i).kind != TabKind::AI || model->tab(i).primaryChat() || mirror.loading(tabId) == id ||
                mirror.session(tabId) == 0 || mirror.session(tabId) == id)
            return;
        if (accountState_.find(id) != nullptr) {
            if (switchSession(i, id)) sendAfterCreate();
            return;
        }
        if (mirror.leavePage(*model, i, accountState_)) sendAfterCreate();
        if (!mirror.awaitLoadShown(*model, i, id)) return;
        attentionChanged_ = true;
        if (!mirror.outstanding(tabId)) sendDue(i);
    };
    // Command-W on the new session's page before the server made it (Glenn, 2026-12-04: "please always, immediately,
    // close that new session window, clean it up in the background as needed. user input cmd-w must have instant
    // feedback."): in the frame of the press the tab is back on the session it showed, as it kept it, the close cue
    // once and no question; what was entered on the page goes back to the held bubble (sendAfterCreate, Closed); the
    // session the create makes is archived when it comes (newPagesAfterApply) and never shown. False when the tab in
    // front shows no such page.
    view->closeNewSession = [this] {
        if (!model->tab_count() || model->tab(model->active()).kind != TabKind::AI) return false;
        if (!mirror.closeNewPage(*model, model->active(), accountState_)) return false;
        view->chirpClosed();    // the close cue, once, on the press (view.h)
        attentionChanged_ = true;
        sendAfterCreate();
        return true;
    };
    // Clean: nothing in it but notices and, first, the opening prompt Command-N sent by itself (sendAfterCreate), so
    // Command-W archives it with no question (Glenn, 2026-12-04: "Let's begin" is sent "as if i typed it"; it is still
    // "new session until i actually type something").
    view->sessionLooksClean = [this](std::uint64_t id) {
        const auto* session = accountState_.find(id);
        return session != nullptr && sync::archivesWithoutAsking(*session, sessionWords().opening);
    };
    view->limitOffer = [this] { return currentLimit(); };
    view->resolveLimit = [this](const LimitOffer& shown, const std::string& choice) {
        if (!link || !shown.connected || !shown.request || shown.waiting || shown != currentLimit()) return;
        sync::Action action;
        if (choice == "account") action.aiName = shown.account;
        else if (choice == "model") action.aiName = shown.model;
        if (action.aiName.empty()) return;
        action.kind = sync::ActionKind::ResolveLimit;
        if (auto* session = accountState_.find(shown.session)) action.stopGeneration = composedUnder(session->info.aiName);
        action.session = shown.session;
        action.request = shown.request;
        action.account = shown.owner;
        action.text = choice;
        limitSelections_[shown.session] = {shown.request, link->send(std::move(action))};
    };
    view->accountAction = [this](const std::string& action) {
        if (action == "dismiss" || action == "reveal") {
            const auto account = view->signInAccount();
            view->accountPicker.reset();
            view->dismissedSignIn.reset();
            if (action == "dismiss" && !account.name.empty())
                view->dismissedSignIn = std::make_pair(model->tab(model->active()).id, account.name);
            return;
        }
        auto picker = previewAccounts(0);
        if (!picker) return;
        const auto colon = action.find(':');
        const auto op = action.substr(0, colon);
        const auto target = action.substr(colon + 1);
        const auto option = std::find_if(picker->options.begin(), picker->options.end(),
            [&](const auto& item) { return item.name == target; });
        if (option == picker->options.end()) return;
        view->dismissedSignIn.reset();
        if (op == "focus") {
            picker->highlighted = static_cast<std::size_t>(option - picker->options.begin());
            view->accountPicker = std::move(picker);
        } else if (op == "select" || op == "sign_in") {
            view->chirp(view->windowApp.surface.confirmChirp);
            view->accountPicker.reset();
            // A row of the card is /account of that account (docs/accounts.md "Switching accounts"): a signed-in one
            // switches the conversation at once, a signed-out one signs in and then switches; only the conversation's
            // own account is a sign-in alone. Before 2026-12-04 every row was a sign-in alone, so a signed-in row did
            // nothing at all: stella on a signed-out codex-main could not be taken back to the signed-in codex-space
            // from the card (models/WindowLogin.tla Choose, witness WLoginCardLogin).
            if (op == "sign_in") startLogin(target, target != picker->current);
            else if (target != picker->current) setAccount(picker->session, target);
        }
    };
    view->previewAccounts = [this](int direction) { return previewAccounts(direction); };
    wireAccountMenu();
    view->pickerCommand = [this](const std::string& command) { pickerCommand(command); };
    view->chooseAccount = [this](const std::string& account) { chooseAccount(account); };
    view->dismissAI = [this](const Tab& tab) {
        strip.dismiss(tab);
        mirror.forget(tab.id);
        if (!tab.draft.empty() && keep && keptStore && keptServer(host)) {
            std::string error;
            if (!saveKeptChange(*keptStore, KeptChange{host, {{tab.name, tab.draft}}, {}}, &error))
                std::fprintf(stderr, "nexus: %s\n", error.c_str());
        }
    };
    view->signInFeedback = [this](std::size_t tab) -> std::string_view {
        return signInFeedback_.text(mirror.session(tab));
    };
    view->activateSignIn = [this]() { return activateSignIn(); };
    view->clearOpen = [this](std::size_t tab) { mirror.clearOpen(tab); };
    view->sessionCapabilities = [this](std::string& modelName, std::string& effort, std::string& catalog) {
        if (!model->tab_count()) return;
        if (const auto* session = accountState_.find(mirror.session(model->tab(model->active()).id))) {
            modelName = session->info.model;
            effort = session->info.effort;
            catalog = session->info.catalog;
            // A /model or /effort sent shows from its press; the server's state replaces it once it takes the action.
            if (const auto it = settingSelections_.find(session->id); it != settingSelections_.end()) {
                if (!it->second.model.empty()) modelName = it->second.model;
                if (!it->second.effort.empty()) effort = it->second.effort;
            }
        }
    };
    view->signInAccount = [this]() -> SignInAccount {
        // A captured state shows the same card as the connected session. Activation requires a live link.
        if (phase != sync::LinkPhase::Connected || !model->tab_count() ||
            accountSelections_.contains(mirror.session(model->tab(model->active()).id))) return {};
        const auto* choice = activeChoice();
        if (!choice || (!choice->needsSignIn && !offerFor(choice->name))) return {};
        const auto* session = accountState_.find(mirror.session(model->tab(model->active()).id));
        return {choice->name, choice->label, choice->email, session->info.harness,
            std::string(model->tab(model->active()).displayName())};
    };
    view->accountCaption = [this]() -> std::string {
        if (model->tab_count() && model->tab(model->active()).primaryChat()) {
            const auto* choice = activeChoice();
            if (!choice) return {};
            return "Account · " + (choice->label.empty() ? choice->name : choice->label);
        }
        const auto* roster = activeAccountRoster();
        if (!roster) return {};
        const auto* session = accountState_.find(mirror.session(model->tab(model->active()).id));
        if (!session) return {};
        const auto& name = shownAccount(*session);
        const auto choice = std::find_if(roster->accounts.begin(), roster->accounts.end(),
                                         [&](const auto& a) { return a.name == name; });
        const auto& label = choice != roster->accounts.end() && !choice->label.empty() ? choice->label : name;
        if (offersAuto(*roster) && session->info.autoAccount && name == session->info.account) {
            const auto& mode = view->windowApp.autoAccountLabel;
            return label.empty() ? "Account · " + mode : "Account · " + mode + " (" + label + ")";
        }
        return label.empty() ? "Account · None" : "Account · " + label;
    };
    view->growing = [this](std::size_t id) -> const std::string* {
        const sync::SessionEntry* open = mirror.open(id);
        return open != nullptr ? &open->text : nullptr;
    };
    view->growingContinues = [this](std::size_t id) {
        const sync::SessionEntry* open = mirror.open(id);
        return open != nullptr && open->continues;
    };
    view->growingPeer = [this](std::size_t id) {
        const sync::SessionEntry* open = mirror.open(id);
        return open != nullptr && open->peer;
    };
    view->activeAgents = [this](std::size_t id) { return mirror.activeAgents(id); };
    view->cursor = [this](std::size_t id) { return cursorShown(id); };
    // Each session's own scanner (View::scanners; Glenn, 2026-12-05: "each session should have its own knight rider
    // bar, position and pip count"): the session a tab shows, none while Command-N's page waits for its session; and
    // every live session's look, as the session menu's lights read it, so a session no tab shows keeps its own time.
    view->tabSession = [this](std::size_t id) -> std::uint64_t { return mirror.pending(id) ? 0 : mirror.session(id); };
    view->sessionScanners = [this] {
        std::vector<View::SessionLook> out;
        for (const auto& s : accountState_.sessions()) {
            if (!s || mirror.archived(s->id)) continue;
            out.push_back({s->id, sync::withCredits(sync::cursorFrom(phase, heardMsAgo, &s->activity), s->credits),
                           std::max(1u, unsigned(s->activeAgents))});
        }
        return out;
    };
    view->serverCursor = [this](std::size_t id) { return sync::cursorOf(phase, heardMsAgo, mirror, id); };
    view->outOfCredits = [this](std::size_t id) -> std::optional<CreditsShown> {
        sync::Credits credits = mirror.credits(id);
        if (!sync::showsOutOfCredits(cursorShown(id), credits)) return std::nullopt;
        return CreditsShown{credits.resetAt, std::move(credits.account)};
    };
    view->compacting = [this](std::size_t id) { return mirror.compacting(id); };
    view->goal = [this](std::size_t id) {
        const auto sessionId = mirror.session(id);
        if (const auto pressed = pressedGoals_.find(sessionId); pressed != pressedGoals_.end()) return pressed->second.text;
        const auto* session = accountState_.find(sessionId);
        return session ? session->info.goal : std::string();
    };
    view->cancelGoal = [this] {
        if (!model->tab_count() || view->goal(model->tab(model->active()).id).empty()) return;
        if (!link || phase != sync::LinkPhase::Connected) {
            view->problem = "Reconnect to the server to stop this goal. It may still be running.";
            return;
        }
        sync::Action action;
        action.kind = sync::ActionKind::Send;
        action.session = mirror.session(model->tab(model->active()).id);
        action.text = "/goal clear";
        link->send(std::move(action));
    };
}

void FrameHost::connect(LinkPort* port, const std::string& serverHost) {
    link = port;
    host = serverHost;
    secrets.closeVault();
    secrets.activeVault = [this]() -> LinkSecrets::Binding {
        if (phase != sync::LinkPhase::Connected || view->lockScreen || !model->tab_count()) return {};
        const auto& tab = model->tab(model->active());
        if (tab.kind != TabKind::AI) return {};
        const auto* s = accountState_.find(mirror.session(tab.id));
        if (!s || accountSelections_.contains(s->id)) return {};
        return {s->id, s->info.aiName, s->info.account};
    };
    secrets.port = port;
    secrets.signIn = &signIn;
    secrets.words = signIn.words = &view->windowApp.surface.words;
    view->secrets = &secrets;
    signIn.port = port;
    view->sessionOf = [this](const Tab& tab) -> std::uint64_t {
        return tab.kind == TabKind::AI ? mirror.session(tab.id) : 0;
    };
    signIn.chooseAccount = [this](const std::string& account) { return chooseAccountFirst(account); };
    signIn.activeTab = [this]() -> std::pair<sync::SessionId, std::string> {
        if (!model->tab_count()) return {0, std::string()};
        const auto session = mirror.session(model->tab(model->active()).id);
        return {session, signInTarget().value_or(std::string{})};
    };
    signIn.serverArg = serverHost;
    signIn.local = localHostName();
    if (signIn.opener.token().empty()) {
        signIn.opener.setToken(newClaimToken());
    }
    view->promptOpen = false;
    view->connecting = true;
    view->status = sync::linkStatus(sync::LinkPhase::Connecting, host, 0, "");
    view->requestService = [this](const std::string& service, const std::string& text) -> std::string {
        if (!link || phase != sync::LinkPhase::Connected)
            return "The server is disconnected. The buffer is kept.";
        if (text.empty() || text.size() > sync::Limits{}.text)
            return "The service takes nonempty text of up to 32 KiB. The buffer is kept.";
        for (std::size_t i = 0; i < model->tab_count(); ++i) {
            if (model->tab(i).kind != TabKind::AI || model->tab(i).name != service) continue;
            const auto id = sync::sessionOf(*model, i, mirror);
            if (!id) break;
            sync::Action request;
            request.kind = sync::ActionKind::Send;
            request.session = id;
            request.stopGeneration = composedUnder(service);
            if (!accountState_.staleActions().empty()) request.staleSeen = accountState_.staleActions().back();
            request.text = text;
            link->send(std::move(request));
            return {};
        }
        return "No conversation with " + service + " is available on the server. The buffer is kept.";
    };
    view->accountCommand = [this](const std::string& command) {
        if (phase != sync::LinkPhase::Connected || !activeAccountRoster())
            return;
        const auto session = mirror.session(model->tab(model->active()).id);
        const auto* current = accountState_.find(session);
        if (!current) return;
        view->accountPicker.reset();
        setAccount(session, "+" + command);
    };
    view->signOut = [this] {
        if (!link || phase != sync::LinkPhase::Connected) {
            view->problem = view->windowApp.surface.words.connect_sign_out;
            return false;
        }
        const auto* choice = activeChoice();
        if (!choice) {
            view->problem = "The server has not confirmed a selected account for this conversation.";
            return false;
        }
        const auto session = mirror.session(model->tab(model->active()).id);
        if (view->accountPicker || accountSelections_.contains(session)) {
            view->problem = "Finish selecting the account before signing out.";
            return false;
        }
        sync::Action action;
        pickedLogin_.reset();
        action.kind = sync::ActionKind::SignOut;
        action.session = session;
        action.account = choice->name;
        const auto number = link->send(std::move(action));
        if (accountState_.nextAction()) accountSelections_[session] = {number, {}};
        view->problem.clear();
        return true;
    };
    view->submit = [this](std::size_t i, bool queue) {
        if (i < model->tab_count() && model->tab(i).draft == "/logout") {
            view->problem = "Use Enter in the AI prompt to log out.";
            return;
        }
        const auto* current = accountState_.find(sync::sessionOf(*model, i, mirror));
        const bool command = i == model->active() && view->windowApp.surface.promptCommand;
        // At a model limit with this window's choice on its way, the prompt is taken now and goes once the choice
        // lands (afterChoice_, pollLink): the choice never waits for the server, nor does what is typed after it.
        const bool afterChoice = !command && current && current->info.limitRequest &&
            limitSelections_.contains(current->id) && !attachments_.readyIn(model->tab(i).id);
        if (!command && current && current->info.limitRequest && !afterChoice) return;
        if (!command && i == model->active() && activateSignIn()) return;
        if (!command && upload_.valid()) {
            view->problem = "An attachment is uploading. Send this bubble when it finishes.";
            return;
        }
        std::string text;
        std::string why;
        // The session the tab shows, the window's own choice; none until the server's state has one of the AI's
        // (the window ensured one as the tab was added), and until then the draft stays.
        const sync::SessionId session = sync::sessionOf(*model, i, mirror);
        // A new session's page the server has not made yet (Command-N, Mirror::awaitNewShown): the prompt is taken
        // now, shown sending, and goes in order once the session exists (sendAfterCreate).
        if (i < model->tab_count() && mirror.pending(model->tab(i).id)) {
            if (sync::takePrompt(*model, i, sync::Limits{}.text, &text, &why)) {
                view->problem.clear();
                model->set_draft(i, std::string());
                const auto tabId = model->tab(i).id;
                view->outgoing.push_back({tabId, 0, text, false, 0});    // the page's: its session once made
                sync::Action action;
                action.kind = queue ? sync::ActionKind::Queue : sync::ActionKind::Send;
                // A Nexus command played no blip on the press (view.cpp); a "/" line that is no command did.
                if (command && View::goalSetText(text).empty()) unblipped_.insert({tabId, text});
                action.text = std::move(text);
                action.stopGeneration = composedUnder(model->tab(i).name);
                if (!accountState_.staleActions().empty()) action.staleSeen = accountState_.staleActions().back();
                afterCreate_.enter(tabId, std::move(action));
            } else if (!why.empty()) {
                view->problem = why;
            }
            return;
        }
        takes_.erase(session);      // the next prompt that shows may be this one, which blips as any send does
        if (session == 0 && i < model->tab_count() && model->tab(i).kind == TabKind::AI) {
            why = "No session with " + std::string(model->tab(i).displayName()) + " yet: the prompt is kept.";
        } else if (sync::takePrompt(*model, i, sync::Limits{}.text, &text, &why) ||
                   (why.empty() && i < model->tab_count() && attachments_.readyIn(model->tab(i).id))) {
            // The tab's ready attachments go with the text (a blank draft sends them alone), each named by a line
            // ahead of it that the upload makes its path in incoming/; the loading and failed ones stay above the
            // prompt for the next message (PromptAttachments::take).
            view->problem.clear();
            model->set_draft(i, std::string());
            // The queue sent (Command-Enter, or the empty Enter that sends the held bubble) blipped on the press, not
            // when the AI takes it (Glenn, 2026-12-02: "the send sound for teh bubble that is queued... play it on the
            // send enter (first empty enter)"); the prompt that shows for it later makes no second blip (pollLink).
            // Every prompt the person sends from here blipped on the press (view.cpp): its entry shows silently.
            // `/goal <text>` is such a prompt too: the server sends its text to the AI, which shows as the person's.
            // A Nexus command (prompt_command) played none and shows no prompt; a "/" line that is no command is a
            // prompt, which blipped (window.star _nexus_command).
            const std::string goal = View::goalSetText(text);
            const bool blipped = text.empty() || !command || !goal.empty();
            if (blipped) ++blipped_[session];
            sync::Action action;
            action.kind = queue ? sync::ActionKind::Queue : sync::ActionKind::Send;
            action.session = session;
            const auto tabId = model->tab(i).id;
            action.text = std::move(text);
            action.stopGeneration = composedUnder(model->tab(i).name);
            if (!accountState_.staleActions().empty()) action.staleSeen = accountState_.staleActions().back();
            Submission submission{std::move(action), tabId, model->tab(i).name,
                current ? current->info.instance : "",
                command && goal.empty() ? std::vector<Attachment>{} : attachments_.take(tabId),
                command, afterChoice, blipped};
            if (upload_.valid() && !(command && view->windowApp.surface.promptQuery))
                afterUpload_.push_back(std::move(submission));
            else
                deliver(std::move(submission));
            return;
        }
        if (!why.empty())
            view->problem = why;
    };
    // Command-Escape: a stop of the session the tab shows, sent whatever the window shows and whether or not the link
    // is up (it waits in order with the other actions); the server decides what it stops. Before any state has held a
    // session of the AI there is no session to name, and nothing is sent.
    view->historyLoading = [this](std::size_t tab) { return mirror.missingHistory(tab); };
    view->stop = [this] {
        sync::SessionId session = 0;
        if (sync::stopTarget(*model, model->active(), mirror, &session)) {
            cancelUploads(model->tab(model->active()).name);
            sync::Action action;
            action.kind = sync::ActionKind::Stop;
            action.session = session;
            sendStop(model->tab(model->active()).name, std::move(action));
        }
    };
    // /stop all: a stop of every live session of the tab's AI, the shown one first (sync::stopAllActions), sent as
    // Command-Escape's is, whatever the window shows.
    view->stopAll = [this] {
        if (!model->tab_count() || !link) return;
        const Tab& tab = model->tab(model->active());
        if (tab.kind != TabKind::AI) return;
        cancelUploads(tab.name);
        for (auto action : sync::stopAllActions(accountState_, tab.name, mirror.session(tab.id), serverCapabilities_))
            sendStop(tab.name, std::move(action));
    };
    view->sendRefused = [this](std::size_t i, const std::string& text) { return sendRefused(i, text); };
    // An empty Enter while the AI works with prompts queued: a take-queue of the session the tab shows, as the stop
    // names it; the server gives the AI every queued prompt as one message. Its one sound is the nudge the view played
    // (view.cpp plan.nudge): the merged prompt that shows after it makes no send blip (takes_, pollLink).
    view->takeQueue = [this] {
        const auto tab = model->tab(model->active()).id;
        // An upload or a pending session/choice can delay the queue action. Follow that
        // bubble to its original session even if the user changes tabs before it is sent.
        for (auto it = view->outgoing.rbegin(); it != view->outgoing.rend(); ++it) {
            if (it->action == 0 && !it->hidden && view->showsOutgoing(*it, tab)) {
                it->wakeOnSend = true;
                return;
            }
        }
        sync::SessionId session = 0;
        if (sync::stopTarget(*model, model->active(), mirror, &session))
            sendTakeQueue(session, composedUnder(model->tab(model->active()).name));
    };
    // Command-N: a create of a session with the AI of the tab in front, copying the session it shows; the tab shows the
    // new one as soon as a state holds it (Mirror::awaitNew). The server decides (its limit on sessions, the AI).
    view->newSession = [this] {
        if (!model->tab_count()) return;
        const Tab& tab = model->tab(model->active());
        if (tab.kind != TabKind::AI) return;
        sync::Action create;
        sync::SessionId mark = 0;
        std::string why;
        if (!sync::newSession(accountState_, tab.name, mirror.session(tab.id), mirror.newOnItsWay(tab.id), &create,
                              &mark, &why)) {
            // A press while one is being made is ignored: nothing printed, no cue; the log says why.
            if (why.empty())
                std::fprintf(stderr, "nexus: Command-N on %s ignored: a new session is already being made\n",
                             tab.name.c_str());
            else
                view->problem = why;
            return;
        }
        view->chirpNewSession();    // the new-session cue, once, before the create goes (view.h)
        mirror.leavePage(*model, model->active(), accountState_);   // a load's page (Command-L), left as a pick does
        sendAfterCreate();          // a page left before its session came: its entries settled before this page's
        if (mirror.outstanding(tab.id)) {
            // A page closed before its session came has its create with the server still: this one's page at once,
            // its create once that one is answered (newPagesAfterApply), so the two sessions are told apart.
            mirror.awaitNewDeferred(*model, model->active());
            queueOpening(model->tab(model->active()).id);
            return;
        }
        const std::uint64_t number = link->send(std::move(create));
        mark = std::max(mark, mirror.highestSeen(tab.id));     // past any session held once, a load's included
        // Its page and empty prompt at once; what is typed and entered before the server makes it waits in
        // afterCreate_ and goes in order once it does (sendAfterCreate).
        mirror.awaitNewShown(*model, model->active(), mark, number);
        queueOpening(model->tab(model->active()).id);
    };
    // /merge: the send to the session the tab shows, for the server to merge every session of its AI (docs/merge.md);
    // the tab shows the merged session as soon as a state holds it (Mirror::awaitNew), as Command-N's new one.
    view->mergeSessions = [this](const std::string& text) {
        if (!model->tab_count()) return;
        const Tab& tab = model->tab(model->active());
        if (tab.kind != TabKind::AI) return;
        sync::Action send;
        sync::SessionId mark = 0;
        std::string why;
        if (!sync::mergeSessions(accountState_, tab.name, mirror.session(tab.id), &send, &mark, &why, text,
                                 serverCapabilities_)) {
            view->problem = why;
            return;
        }
        const std::size_t id = tab.id;
        const std::uint64_t number = link->send(std::move(send));
        mirror.awaitNew(id, std::max(mark, mirror.highestSeen(id)), number);
    };
    // /restart: the send to the session the tab shows, for the server to run the person's stop for its AI (the same
    // Hub::blankSlate /stop runs) and then start a fresh driver (Drivers::restartAI), which answers in that session.
    // The window's share of the stop is the same as /stop's and /stop all's (cancelUploads, then sendStop). Sent at once,
    // never behind an upload.
    view->restartAI = [this] {
        if (!model->tab_count()) return;
        const Tab& tab = model->tab(model->active());
        if (tab.kind != TabKind::AI) return;
        sync::Action send;
        std::string why;
        if (!sync::restartAI(tab.name, mirror.session(tab.id), &send, &why, serverCapabilities_)) {
            view->problem = why;
            return;
        }
        // As /stop: that AI's uploads cancelled first, then the send, with the stop's local generation prediction
        // (sendStop), since the server runs the stop's blank slate for it (Hub::blankSlate advances the AI's stop
        // generation): the very next Enter belongs to the successor generation and is not refused as composed before
        // it. The /restart itself carries no generation, so the server never refuses it as stale.
        cancelUploads(tab.name);
        sendStop(tab.name, std::move(send));
    };
    // A confirmed /close: a close of the session the tab shows, and an ensure of its AI, for the server to decide.
    view->closeSession = [this] {
        const auto actions = sync::closeActions(*model, model->active(), mirror);
        if (actions.empty()) {
            view->problem = "This tab shows no session the server can close.";
            return;
        }
        cancelUploads(model->tab(model->active()).name, actions.front().session);
        for (auto action : actions) link->send(std::move(action));
    };
    // The AI tabs, and a session with each, come with the server's state (takeAIs).
    view->notice.clear();
    wire();
}

void FrameHost::showState(const sync::Sessions& state, bool lost) {
    accountState_ = state;
    takeAIs(state);
    takeDashboards(state);
    mirror.apply(*model, state);
    phase = sync::LinkPhase::Connected;
    refreshPicker();
    heardMsAgo = lost ? sync::kQuietMs : 0;
    // A state shown as lost shows the card at once: a screenshot is one moment, with no grace before it.
    heardOnce = true;
    disconnect.observe(lost, 0);
    if (lost) disconnect.observe(true, sync::kDisconnectedGraceMs);
    view->disconnected = disconnect.shown();
    wire();
}

// The card over the dashboard and AI tabs while the server is lost (sync/disconnected.h, models/Disconnected.tla Pass):
// the frame's time is the notice's clock.
void FrameHost::stepDisconnect(double time) {
    heardOnce = heardOnce || phase == sync::LinkPhase::Connected;
    const auto now = static_cast<std::uint64_t>(std::max(0.0, time) * 1000);
    disconnect.observe(heardOnce && sync::linkLost(phase, heardMsAgo), now);
    view->disconnected = disconnect.shown();
}

void FrameHost::pollBackground() {
    if (!view || !model) return;
    pollAttachments();
    pollLink();
    stepAttention(static_cast<std::uint64_t>(std::max(0.0, view->time) * 1000));
    settleLogin();
    const auto id = selectedSession();
    if (const auto it = signInSelections_.find(id); it != signInSelections_.end() && !accountSelections_.contains(id)) {
        const auto* choice = activeChoice();
        if (choice && choice->name == it->second && choice->needsSignIn) activateSignIn();
        signInSelections_.erase(it);
    }
    if (signIn.activeAccount) {
        const auto target = signInTarget();
        if (!target) signIn.activeAccount->clear();
        else if (*signIn.activeAccount != *target) *signIn.activeAccount = *target;
    }
    if (view->lockScreen) {
        if (!signIn.locked) signIn.lock();
        secrets.lock();
    } else {
        signIn.unlock();
    }
    signIn.step();
    if (!signIn.problem.empty()) {
        const auto owner = signIn.claimSessions.find(signIn.problemAccount);
        if (owner != signIn.claimSessions.end()) signInFeedback_.outcome(owner->second, std::move(signIn.problem));
        signIn.problemAccount.clear();
        signIn.problem.clear();
    }
    // A progress notice whose sign-in or switch is no longer running ends, action or not (models/SignInNotice.tla
    // FlowEnds): a claim the server refused, a login dropped with its session, a switch the server settled.
    signInFeedback_.sweep([this](std::uint64_t session) { return signInRunning(session); });
}

FrameHost::LoginTrace FrameHost::loginTrace(sync::SessionId session) const {
    LoginTrace t;
    if (const auto it = pendingLogins_.find(session); it != pendingLogins_.end()) {
        t.account = it->second.account;
        t.from = it->second.switchFrom.value_or("-");
        t.action = it->second.action;
        t.flow = it->second.flow;
    }
    if (const auto it = accountSelections_.find(session); it != accountSelections_.end()) t.selection = it->second.action;
    for (const auto& [account, claim] : pendingClaims_) t.claims[account] = {claim.flow, claim.action};
    for (const auto& [account, owner] : signIn.claimSessions)
        if (owner == session) t.owned.push_back(account);
    return t;
}

// Whether a sign-in or an account switch of `session` is still running in this window: a switch waiting for the
// server's answer, a login waiting for its enrollment, or a claim or an offer for one of the accounts it signs in to
// (its own, the one its login names, and those it claimed).
bool FrameHost::signInRunning(sync::SessionId session) const {
    if (accountSelections_.contains(session) || pendingLogins_.contains(session)) return true;
    const auto live = [&](const std::string& account) {
        return !account.empty() && (pendingClaims_.contains(account) || offerFor(account) != nullptr);
    };
    if (const auto* current = accountState_.find(session); current && live(current->info.account)) return true;
    for (const auto& [account, owner] : signIn.claimSessions)
        if (owner == session && live(account)) return true;
    return false;
}

void FrameHost::stepAttention(std::uint64_t nowMs) {
    const bool connected = link != nullptr && phase == sync::LinkPhase::Connected;
    const bool looking = !attending || attending();
    sync::SessionId desired = 0;
    if (looking && model->tab_count() != 0 && model->tab(model->active()).kind == TabKind::AI && !view->lockScreen)
        desired = mirror.session(model->tab(model->active()).id);
    if (const auto session = viewReporter_.step(desired, accountState_.viewing(), accountState_.nextAction(), connected)) {
        sync::Action action;
        action.kind = sync::ActionKind::View;
        action.session = *session;
        viewReporter_.sent(*session, link->send(std::move(action)));
    }
    if (!connected || (!attentionChanged_ && desired == attended_)) return;
    attentionChanged_ = false;
    attended_ = desired;
    const auto& surface = view->windowApp.surface;
    const auto& words = surface.words;
    sync::NotifyRules rules;
    rules.enabled = surface.flags.notifications;
    rules.quiet = {surface.quietAIs.begin(), surface.quietAIs.end()};
    rules.minIntervalMs = static_cast<std::uint64_t>(surface.ui.notification_interval_seconds * 1000);
    std::vector<sync::NotifySession> sessions;
    for (const auto& s : accountState_.sessions()) {
        if (s->attention.level != sync::AttentionLevel::None) sessions.push_back({s->id, s->info.aiName, s->attention});
    }
    notifier_.serverRun(accountState_.terminalEpoch());
    const sync::NotifyStep step = notifier_.step(sessions, desired, nowMs, rules);
    for (const sync::SessionId id : step.withdraw) {
        if (withdrawNotice) withdrawNotice(id);
    }
    for (const sync::Notification& n : step.post) {
        if (!notify) continue;
        const bool question = n.reason == sync::AttentionReason::Question;
        const bool finished = n.reason == sync::AttentionReason::Finished;
        const std::string_view title = question ? words.notification_question_title : finished ?
            words.notification_finished_title : words.notification_failed_title;
        const std::string_view body = question ? words.notification_question_body : finished ?
            words.notification_finished_body : words.notification_failed_body;
        std::string name = n.ai;
        if (!name.empty() && name[0] >= 'a' && name[0] <= 'z') name[0] = static_cast<char>(name[0] - 'a' + 'A');
        Notice notice;
        notice.session = n.session;
        notice.ai = n.ai;
        notice.title = uiFormat(title, {{"ai", name}});
        notice.body = n.text.empty() ? uiFormat(body, {{"ai", name}}) : n.text;
        notice.sound = surface.flags.notification_sound;
        notice.whenActive = surface.flags.notification_when_active;
        notify(notice);
    }
}

bool FrameHost::showSession(sync::SessionId session) {
    if (session == 0 || model == nullptr) return false;
    for (std::size_t i = 0; i < model->tab_count(); ++i) {
        const Tab& tab = model->tab(i);
        if (tab.kind == TabKind::AI && mirror.session(tab.id) == session) {
            model->select_tab(i);
            return true;
        }
    }
    // Another session of an AI whose tab shows one of its others (Command-N, AGENTS.md "Sessions"): that tab, made to
    // show it (Mirror::show), so the click lands on the session that wants the person, never only on its AI.
    for (std::size_t i = 0; i < model->tab_count(); ++i) {
        if (switchSession(i, session)) {
            model->select_tab(i);
            return true;
        }
    }
    return false;
}

// Tab i shows session `id` (Mirror::show), complete in the frame that answers the switch (Glenn, 2026-12-05:
// "sometimes when I switch to another session tab, I see a little bit of a flash as the session updates. It must not do
// this. The session should be correct right away when I switch to it, the exception being sometimes the session has to
// load stuff in first, that's OK"): the state the window holds is applied to it now, never left to the next state the
// server sends, which drew a frame or more of an empty transcript under the hollow "lost" cursor (a notification's
// click, Command-L's load of a session held again). Its entries before the state's tail are asked for, as for a tab new
// to a session (pollLink): that is the one load a switch may wait on. Every switch of a tab's session goes through here.
bool FrameHost::switchSession(std::size_t i, sync::SessionId id) {
    if (!mirror.show(*model, i, id, accountState_)) return false;
    mirror.apply(*model, accountState_);
    attentionChanged_ = true;
    const auto tabId = model->tab(i).id;
    const auto* session = accountState_.find(id);
    if (session && session->first && mirror.missingHistory(tabId) && link)
        link->requestHistory(session->id, session->info.contextEpoch, session->first);
    return true;
}

void FrameHost::beginFrame(PrKit* kit, PrFontSet* fonts, double time, const PrAppDisplay& display) {
    // Studio defaults to separate desktop windows for dialogs. An overlay must keep them in its own window:
    // a native child takes the keyboard, which correctly triggers the overlay's hide-on-focus-loss rule.
    // Prax still owns modal focus, Escape, and input routing; the client lock covers the whole surface.
    if (view && view->look && view->look->overlay) prUiSetHost(kit->ui, nullptr);
    // How many left sessions each AI tab keeps the contents of (sync::Mirror::setKept), read each frame: a layer's
    // change is live with no rebuild.
    if (view) mirror.setKept(static_cast<std::size_t>(view->windowApp.surface.ui.sessions_kept_per_tab));
    // Another tab chosen: its prompt takes the focus, as a switch does (View::promptDismissed).
    if (view->promptDismissed && (model->tab_count() == 0 || model->tab(model->active()).id != tapTab_))
        view->promptDismissed = false;
    view->hitch = hitch;
#if NEXUS_PROCESSES
    if (terminals != nullptr) {
        // Each terminal's foreground process, for its tab's label, read where its working directory is read.
        HitchScope scope(hitch, Phase::Terminals);
        terminals->observe(time);
        if (ui != nullptr) {
            terminals->deliver(ui);
        }
    }
#endif
    {
        HitchScope scope(hitch, Phase::Keep);
        keepTerminals();
        keepComposers();
    }
    view->time = time;
    tickImageLongPress(*view, ui, time);
    {
        HitchScope scope(hitch, Phase::SyncApply);
        pollBackground();
        stepImages();
        stepArchived();
        stepDisconnect(time);
    }
    {
        HitchScope scope(hitch, Phase::Layout);
        beginWindowFrame(*view, kit, fonts);
    }
    if (board != nullptr) {
        HitchScope scope(hitch, Phase::Board);
        // The page is the active dashboard's: its address as the server gives it (one page, which a switch of
        // dashboard tabs navigates).
        if (model->tab_count() != 0 && model->tab(model->active()).kind == TabKind::Dashboard) {
            const auto& name = model->tab(model->active()).name;
            const std::string url = dashboardUrl(name);
            const auto id = dashboardId(name);
            if (!url.empty()) board->offer(url, id, view->windowApp.surface.dashboardStyle(id));
        }
        board->frame(time, display);
    }
}

std::uint64_t FrameHost::beginAttachment(std::string name, std::size_t reserve) {
    // Nothing is staged while locked (View::lockScreen): a clipboard file or image read that finishes after the lock
    // starts, before the next frame takes the prompt away, lands nowhere.
    if (view->lockScreen) {
        attachments_.lock();
        return 0;
    }
    if (!model->tab_count() || model->tab(model->active()).kind != TabKind::AI || view->prompt == kPrLayoutNodeNone ||
        (view->secrets && view->secrets->showing())) return 0;
#if !NEXUS_PROCESSES
    // An attachment goes to the server through a child process (ssh running nexus-receive, the upload worker above),
    // which this build cannot start (build_parts.h). The in-app ssh (link/inapp_ssh.h) runs only the link's commands.
    view->problem = "Attaching " + name + " is not available on iOS yet; nothing was sent.";
    (void)reserve;
    return 0;
#else
    if (name.empty() || name == "." || name == ".." || name.size() > 255 ||
        name.find_first_of("/\\") != std::string::npos || std::any_of(name.begin(), name.end(),
            [](unsigned char c) { return c < 32 || c == 127; })) {
        view->problem = "Cannot attach a file with this filename.";
        return 0;
    }
    return attachments_.begin(model->tab(model->active()).id, std::move(name), reserve,
        "Attachments support 128 MiB staged at once: send or remove some first.");
#endif
}

void FrameHost::loadAttachment(std::uint64_t id, AttachmentLoad load) {
    if (id == 0) return;
    if (!attachments_.isLoading(id)) {
        attachments_.release(id);   // listed failed (over the budget): never read
        return;
    }
    readsWaiting_.emplace_back(id, std::move(load));
    startReads();
}

void FrameHost::startReads() {
    while (reading_ < kAttachmentReaders && !readsWaiting_.empty()) {
        auto [id, load] = std::move(readsWaiting_.front());
        readsWaiting_.pop_front();
        // Removed or cancelled by the lock while it waited: its load ends here, unread.
        if (!attachments_.isLoading(id)) {
            attachments_.release(id);
            continue;
        }
        ++reading_;
        startRead(id, std::move(load));
    }
}

void FrameHost::startRead(std::uint64_t id, AttachmentLoad load) {
    // The sentence for a file over the limit is the profile's (ui_text clipboard_size), copied here: the job runs off
    // the frame thread, where the policy may be replaced.
    auto job = [inbox = inbox_, id, load = std::move(load), wake = uploadWake,
                tooLarge = view->windowApp.surface.words.clipboard_size] {
        LoadedAttachment done{id, {}, {}};
        done.bytes = load(&done.error);
        if (done.error.empty() && done.bytes.size() > kMaxAttachmentBytes)
            done.error = tooLarge;
        if (!done.error.empty()) done.bytes.clear();
        {
            std::lock_guard<std::mutex> hold(inbox->lock);
            inbox->done.push_back(std::move(done));
        }
        if (wake) wake();
    };
    if (attachmentLoader) attachmentLoader(std::move(job));
    else std::thread(std::move(job)).detach();
}

void FrameHost::failAttachment(std::uint64_t id, std::string why) {
    if (!view->lockScreen) attachments_.fail(id, std::move(why));
    else attachments_.release(id);
}

bool FrameHost::stageFile(std::string name, std::string bytes) {
    const auto id = beginAttachment(std::move(name), bytes.size());
    if (id == 0) return false;
    loadAttachment(id, [held = std::make_shared<std::string>(std::move(bytes))](std::string*) {
        return std::move(*held);
    });
    return true;
}

void FrameHost::removeAttachment(std::uint64_t id) {
    attachments_.remove(id);
}

void FrameHost::pollAttachments() {
    if (view->attachments != &attachments_) {
        view->attachments = &attachments_;
        view->removeAttachment = [this](std::uint64_t id) { removeAttachment(id); };
    }
    // A picture loaded off the frame thread (View::pictureLoads) wakes the app for the frame that draws it.
    if (!view->pictureLoads.wake) view->pictureLoads.wake = uploadWake;
    if (view->lockScreen) attachments_.lock();
    else if (attachments_.locked()) attachments_.unlock();
    std::vector<LoadedAttachment> done;
    {
        std::lock_guard<std::mutex> hold(inbox_->lock);
        done.swap(inbox_->done);
    }
    for (auto& d : done) {
        if (reading_ > 0) --reading_;
        // Each finish and fail ends the load's reservation (PromptAttachments), its attachment still listed or not.
        if (!d.error.empty()) {
            attachments_.fail(d.id, std::move(d.error));
        } else {
            attachments_.finish(d.id, std::make_shared<const std::string>(std::move(d.bytes)));
        }
    }
    startReads();
    attachments_.dropTabsNotIn([&](std::size_t tab) {
        for (std::size_t i = 0; i < model->tab_count(); ++i)
            if (model->tab(i).id == tab) return true;
        return false;
    });
}

bool isInputEvent(const PrAppEvent& e) {
    switch (e.kind) {
    case PrAppEventKind_PointerMove:
    case PrAppEventKind_PointerDown:
    case PrAppEventKind_PointerUp:
    case PrAppEventKind_PointerCancel:
    case PrAppEventKind_PointerEnter:
    case PrAppEventKind_PointerLeave:
    case PrAppEventKind_Scroll:
    case PrAppEventKind_Gesture:
    case PrAppEventKind_TrackpadTouches:
    case PrAppEventKind_KeyDown:
    case PrAppEventKind_KeyUp:
    case PrAppEventKind_Text:
    case PrAppEventKind_Paste:
    case PrAppEventKind_CompositionUpdate:
    case PrAppEventKind_CompositionEnd:
    case PrAppEventKind_DragEnter:
    case PrAppEventKind_DragOver:
    case PrAppEventKind_DragLeave:
    case PrAppEventKind_Drop:
    case PrAppEventKind_DragEnd:
    case PrAppEventKind_DragPromise:
        return true;
    default:
        return false;
    }
}

bool lockScreenTakes(const PrAppEvent& e) {
    switch (e.kind) {
    case PrAppEventKind_PointerMove:
    case PrAppEventKind_PointerDown:
    case PrAppEventKind_PointerUp:
    case PrAppEventKind_PointerCancel:
    case PrAppEventKind_PointerEnter:
    case PrAppEventKind_PointerLeave:
        return true;
    case PrAppEventKind_KeyDown:
    case PrAppEventKind_KeyUp:
        return (e.modifiers & ~PrAppModifierFlag_CapsLock) == 0 &&
            (e.keyboard.key == PrAppKey_Enter || e.keyboard.key == PrAppKey_Escape);
    default:
        return false;
    }
}

bool resetsIdle(const PrAppEvent& e) {
    switch (e.kind) {
    case PrAppEventKind_KeyDown:
    case PrAppEventKind_Text:
    case PrAppEventKind_PointerDown:
    case PrAppEventKind_Scroll:
    case PrAppEventKind_Paste:
    case PrAppEventKind_Drop:
        return true;
    default:
        return false;
    }
}

namespace {

// How far a press may move and still be a tap, logical px: further, it is a drag or a scroll.
constexpr float kTapSlop = 10;

bool inside(PrLayoutTree* tree, PrLayoutNode node, PrVec2 p) {
    if (node == kPrLayoutNodeNone || !prLayoutNodeIsValid(tree, node)) return false;
    const PrRect r = prLayoutRectToPx(prLayoutNodeBounds(tree, node, PrLayoutCoordinates_Viewport));
    return p.x >= r.left && p.x < r.right && p.y >= r.top && p.y < r.bottom;
}

} // namespace

void FrameHost::watchTap(const PrAppEvent& e) {
    // With a hardware keyboard the keys follow the desktop's rules: a tap elsewhere keeps the prompt editing.
    if (!view->tapEndsEditing || view->device.hardwareKeyboard || ui == nullptr) return;
    PrLayoutTree* tree = prUiTree(ui);
    switch (e.kind) {
    case PrAppEventKind_PointerDown:
        tapping_ = e.pointer.button == 0;
        tapDown_ = e.pointer.position;
        // A press in the prompt's box takes editing back up.
        if (inside(tree, view->promptBox, tapDown_)) view->promptDismissed = false;
        break;
    case PrAppEventKind_PointerMove:
        if (tapping_) {
            const float dx = e.pointer.position.x - tapDown_.x, dy = e.pointer.position.y - tapDown_.y;
            if (dx * dx + dy * dy > kTapSlop * kTapSlop) tapping_ = false;
        }
        break;
    case PrAppEventKind_PointerCancel:
    case PrAppEventKind_Scroll:
    case PrAppEventKind_Gesture:
        tapping_ = false;
        break;
    case PrAppEventKind_PointerUp: {
        if (!tapping_) break;
        tapping_ = false;
        if (inside(tree, view->promptBox, tapDown_)) break;
        for (const PrLayoutNode tab : view->tabNodes) {
            if (inside(tree, tab, tapDown_)) return;     // a tab switches, as it does
        }
        if (view->prompt != kPrLayoutNodeNone && prUiFocus(ui) == view->prompt) prUiSetFocus(ui, kPrLayoutNodeNone);
        view->promptDismissed = true;
        tapTab_ = model->tab_count() != 0 ? model->tab(model->active()).id : ~std::size_t(0);
        break;
    }
    case PrAppEventKind_KeyDown:
    case PrAppEventKind_Text:
    case PrAppEventKind_Paste:
        // A key typed (a hardware keyboard's) goes to the prompt again, unless the find bar has the keys.
        if (view->promptDismissed && !view->find.open) {
            view->promptDismissed = false;
            if (view->prompt != kPrLayoutNodeNone && prLayoutNodeIsValid(tree, view->prompt))
                prUiSetFocus(ui, view->prompt);
        }
        break;
    default:
        break;
    }
}

bool FrameHost::disconnectedPasses(const PrAppEvent& e) {
    switch (e.kind) {
    case PrAppEventKind_KeyDown:
    case PrAppEventKind_KeyUp: {
        const auto modifiers = PrAppModifierFlags(e.modifiers & ~PrAppModifierFlag_CapsLock);
        if (modifiers == 0 && e.keyboard.key == PrAppKey_Escape) return true;     // hides the overlay, as ever
        for (const auto& binding : view->windowApp.shortcuts) {
            if (binding.key != e.keyboard.key || binding.modifiers != modifiers) continue;
            switch (binding.command) {
            case WindowCommand::SelectTab:          // Command-1 to Command-0, and the keys that step along the strip
            case WindowCommand::OpenTerminal:       // Command-T
            case WindowCommand::ReopenTerminal:     // Command-Shift-T
            case WindowCommand::CloseTerminal:      // Command-W
            case WindowCommand::CloseTab:
            case WindowCommand::ArchiveSession:     // Command-W on an AI's tab (it asks first)
            case WindowCommand::Stop:               // Command-Escape: a stop always goes (AGENTS.md, locked)
                return true;
            default:
                return false;
            }
        }
        return false;
    }
    // The tab strip takes its presses (choosing a tab, dragging one) and the moves and lift of a press begun there.
    case PrAppEventKind_PointerDown:
        stripPress_ = e.pointer.position.y < view->headerHeight;
        return stripPress_;
    case PrAppEventKind_PointerUp:
    case PrAppEventKind_PointerCancel:
        return std::exchange(stripPress_, false);
    case PrAppEventKind_PointerMove:
        return stripPress_ || e.pointer.position.y < view->headerHeight;
    default:
        return false;
    }
}

// The phone's list under the finger (finger_scroll.h): a press in it starts the scroll's tracking and goes on to the
// rows (a tap is theirs); once it moves past the slop it is a drag, the rows' press is cancelled, and the drag's events
// are the scroll's alone.
bool FrameHost::menuFinger(const PrAppEvent& e) {
    auto& scroll = view->menuScroll;
    const bool pointer = e.kind == PrAppEventKind_PointerDown || e.kind == PrAppEventKind_PointerMove ||
                         e.kind == PrAppEventKind_PointerUp || e.kind == PrAppEventKind_PointerCancel;
    if (!pointer) return false;
    if (e.kind == PrAppEventKind_PointerDown) {
        menuPress_ = false;
        if (!view->phoneMenu || !ui || e.pointer.button != 0) return false;
        auto* tree = prUiTree(ui);
        if (view->menuViewport == kPrLayoutNodeNone || !prLayoutNodeIsValid(tree, view->menuViewport)) return false;
        const auto r = prLayoutRectToPx(prLayoutNodeBounds(tree, view->menuViewport, PrLayoutCoordinates_Viewport));
        const auto p = e.pointer.position;
        if (p.x < r.left || p.x >= r.right || p.y < r.top || p.y >= r.bottom) return false;
        menuPress_ = true;
        scroll.down(p.y, e.time, view->time);
        return false;
    }
    if (!menuPress_) return false;
    if (e.kind == PrAppEventKind_PointerMove) {
        const bool was = scroll.dragging();
        scroll.move(e.pointer.position.y, e.time);
        if (!was && scroll.dragging() && ui) {
            PrAppEvent cancel = e;
            cancel.kind = PrAppEventKind_PointerCancel;
            prUiPushEvent(ui, kPrUiViewportMain, &cancel);
        }
        return scroll.dragging();
    }
    menuPress_ = false;
    if (e.kind == PrAppEventKind_PointerCancel) {
        scroll.cancel(view->time);
        return false;
    }
    const bool dragged = scroll.dragging();
    const bool tap = scroll.up(e.time, view->time);
    if (!dragged && !tap && ui) {
        // A press that only caught a moving list is no tap: the row under it must not take it.
        PrAppEvent cancel = e;
        cancel.kind = PrAppEventKind_PointerCancel;
        prUiPushEvent(ui, kPrUiViewportMain, &cancel);
        return true;
    }
    return dragged;
}

bool FrameHost::event(const PrAppEvent& e) {
    HitchScope scope(hitch, Phase::Input);
    return route(e) || (view != nullptr && editKeyTaken(*view, ui, e));
}

bool editKeyTaken(const View& view, PrUi* ui, const PrAppEvent& e) {
    if (ui == nullptr || (e.kind != PrAppEventKind_KeyDown && e.kind != PrAppEventKind_KeyUp)) return false;
    const PrLayoutNode focus = prUiFocus(ui);
    // A text field the last round built (View::textFields): one that edits a value, as the prompt does with no style
    // runs, has no PrTextEditView to tell it by.
    if (focus == kPrLayoutNodeNone ||
        std::find(view.textFields.begin(), view.textFields.end(), focus) == view.textFields.end())
        return false;
    const auto held = PrAppModifierFlags(e.modifiers & ~PrAppModifierFlag_CapsLock);
    const auto is = [&](std::string_view chord) {
        PrAppKey key{};
        PrAppModifierFlags modifiers{};
        return !chord.empty() && uiChord(chord, key, modifiers) && key == e.keyboard.key && modifiers == held;
    };
    for (const auto& binding : view.windowApp.shortcuts)
        if (binding.key == e.keyboard.key && binding.modifiers == held) return false;
    if (focus == view.prompt) {
        const auto& keys = view.windowApp.surface.keys;
        for (const std::string_view chord : {std::string_view(keys.paste), std::string_view(keys.copy),
                 std::string_view(keys.cut), std::string_view(keys.submit), std::string_view(keys.queue), std::string_view(keys.force_send),
                 std::string_view(keys.remove_attachment)})
            if (is(chord)) return false;
    }
    const EditKey edit = editKey(style::kKeyboardPlatform, view.windowApp.surface.flags.mac_mode, e.keyboard.key,
        e.modifiers);
    if (edit.action == EditKeyAction::Pass) return false;
    if (edit.action == EditKeyAction::Rewrite) {
        PrAppEvent mapped = e;
        mapped.modifiers = edit.modifiers;
        prUiPushEvent(ui, kPrUiViewportMain, &mapped);
    }
    return true;
}

bool FrameHost::isDismissKey(const PrAppEvent& e) const {
    const auto& chord = view->windowApp.surface.keys.dismiss;
    PrAppKey key{};
    PrAppModifierFlags modifiers{};
    return uiChord(chord.empty() ? std::string_view("Escape") : std::string_view(chord), key, modifiers) &&
        key == e.keyboard.key && modifiers == PrAppModifierFlags(e.modifiers & ~PrAppModifierFlag_CapsLock);
}

bool FrameHost::composingInField() const {
    if (ui == nullptr) return false;
    const PrLayoutNode focus = prUiFocus(ui);
    if (focus == kPrLayoutNodeNone || !prLayoutNodeIsValid(prUiTree(ui), focus)) return false;
    const bool field = focus == view->prompt ||
        std::find(view->textFields.begin(), view->textFields.end(), focus) != view->textFields.end();
    return field && prUiTextEditIsComposing(ui, focus);
}

bool FrameHost::route(const PrAppEvent& e) {
    if (e.kind == PrAppEventKind_PointerMove || e.kind == PrAppEventKind_PointerDown)
        view->keyboardTabSelection = false;
    // The person's next key in an AI's tab (typing, Enter, Escape, a paste, an account key) ends its session's sign-in
    // notice before the key is handled, so a notice the key's own action writes still shows (sync/sign_in_notices.h;
    // models/SignInNotice.tla Act). A modifier pressed alone is no action.
    // The window's own line under the transcript (View::problem: a command's answer, why a prompt was not sent) ends
    // the same way, for the same reason (Glenn, 2026-12-01: notices never stick); one the key writes still shows.
    if (e.kind == PrAppEventKind_KeyDown && !isModifierKey(e.keyboard.key) && model && model->tab_count() &&
            model->tab(model->active()).kind == TabKind::AI) {
        signInFeedback_.personActed(selectedSession());
        view->problem.clear();
    }
    // While locked (View::lockScreen) no input reaches anything but the lock screen: no key reaches a terminal's shell,
    // the Dashboard's page or the prompt, and nothing is pasted or dropped. What is not input (a resize, a timer) passes.
    if (view->lockScreen && isInputEvent(e)) return !lockScreenTakes(e);
    // The open session menu (routeSessionMenu) takes its keys first: it is modal for keys while it shows (the arrows,
    // Command-Up/Down, Enter and Escape are its own; any other key, text, paste or composition is taken and does
    // nothing), so Escape there closes it and never hides the overlay.
    if ((e.kind == PrAppEventKind_KeyDown || e.kind == PrAppEventKind_KeyUp || e.kind == PrAppEventKind_Text ||
            e.kind == PrAppEventKind_Paste || e.kind == PrAppEventKind_CompositionUpdate ||
            e.kind == PrAppEventKind_CompositionEnd) && routeSessionMenu(*view, ui, e)) return true;
    // Escape out of any modal (view.h kModalKinds) goes one way, dismissModal: its sound on this key event, then the
    // modal closes (Glenn, 2026-12-03: "Feels like we should have a consistent sound when you esc backout of a modal
    // popup"). The key's lift goes with it. An input method composing in a dialog's field keeps its own Escape.
    if ((e.kind == PrAppEventKind_KeyDown || e.kind == PrAppEventKind_KeyUp) && isDismissKey(e)) {
        if (e.kind == PrAppEventKind_KeyUp) {
            if (std::exchange(dismissLift_, false)) return true;
        } else if (e.keyboard.repeat) {
            // A binding fires on the press only: the repeats of a held Escape that closed a modal go with it, and close
            // nothing under it (Glenn, 2026-12-04: "it really should be keyed only on PRESS").
            if (dismissLift_) return true;
        } else if (!composingInField() && dismissModal(*view, ui)) {
            dismissLift_ = true;
            return true;
        }
    }
    // While the help sheet is open (view.h HelpOverlay) it is modal over the whole window: Escape and the help keys
    // close it, the scrolling keys and the wheel scroll it, and nothing reaches the prompt, the transcript, the
    // dashboard, a terminal or the strip.
    if (view->help.open && isInputEvent(e)) return helpInput(*view, ui, e);
    // While a policy modal shows (view.cpp modalCard; window.star _modals): Enter answers it, on its press, and it is
    // gone in the frame it is pressed in (Glenn, 2026-12-05: "enter archives, esc cancels"; Escape, above, dismissModal,
    // backs out). A press goes to Prax, which backs out of the modal on a press outside the card; the card has no buttons
    // and a press on it confirms nothing ("There is not any YES or NO buttons."). No other key reaches anything.
    if (view->modal && isInputEvent(e)) {
        if (e.kind == PrAppEventKind_PointerDown || e.kind == PrAppEventKind_PointerUp ||
                e.kind == PrAppEventKind_PointerMove)
            return false;
        if (e.kind == PrAppEventKind_KeyDown && !e.keyboard.repeat && e.keyboard.key == PrAppKey_Enter &&
                (e.modifiers & ~PrAppModifierFlag_CapsLock) == 0)
            answerModal(*view, true);
        return true;
    }
    // While the "Disconnected" card holds the tab that shows (view.h disconnectedHolds), only the strip and the keys
    // that leave the tab or hide the overlay pass; the rest is taken here and goes nowhere: no key, text or paste
    // reaches the prompt, and no press, double-click or scroll the transcript or the dashboard.
    if (disconnectedHolds(*view) && isInputEvent(e)) return !disconnectedPasses(e);
    // A modal owns all input, including mouse presses over transcript text underneath it.
    // Let Prax route it before the transcript selection, composer, board or terminal can consume anything.
    auto& menu = view->accounts;
    // The account dialogs (the /account card and the signed-in accounts dialog, both the selection dialog): Up and Down
    // step the highlight, wrapping, on their press.
    if ((menu.slotPicker() || menu.dialog == AccountMenuView::Dialog::Account) && !menu.dialogRows.empty() &&
            (e.kind == PrAppEventKind_KeyDown || e.kind == PrAppEventKind_KeyUp)) {
        const auto matches = [&](std::string_view chord) {
            PrAppKey key{};
            PrAppModifierFlags modifiers{};
            return uiChord(chord, key, modifiers) && key == e.keyboard.key &&
                    modifiers == (e.modifiers & ~PrAppModifierFlag_CapsLock);
        };
        const auto& keys = view->windowApp.surface.keys;
        const bool previous = matches(keys.previous);
        if (previous || matches(keys.next)) {
            if (e.kind == PrAppEventKind_KeyDown && !e.keyboard.repeat) {     // on the press only, as every binding
                const auto count = menu.dialogRows.size();
                menu.loginHighlighted = (menu.loginHighlighted + (previous ? count - 1 : 1)) % count;
                if (ui) prUiRequestFrame(ui);
            }
            return true;
        }
    }
    // A modal of Prax's (the account dialogs, the server dialog, the limit offer's choices) takes every event itself.
    if (view->accounts.dialog != AccountMenuView::Dialog::None ||
            (view->serverChoice && view->serverChoice->asking()) ||
            (view->limitShown && view->limitDismissed != view->windowApp.limitOffer))
        return false;
    const bool selected = view->selection.hasAI();
    if (selected && !view->selectorVisible() && (!view->secrets || !view->secrets->showing()) &&
            e.kind == PrAppEventKind_KeyDown && e.keyboard.key == PrAppKey('C') &&
            outputCopyModifiers(style::kKeyboardPlatform, view->windowApp.surface.flags.mac_mode, e.modifiers)) {
        // The copy's sound, once, on the press (View::copy writes the clipboard only); a held key's repeats do nothing.
        if (e.keyboard.repeat) return true;
        if (view->copy && view->copy(view->selection.aiText([&](size_t i) { return selectedReplyParts(*view, i); })))
            view->chirp(view->windowApp.surface.copyChirp);
        return true;
    }
    if (selected && (e.kind == PrAppEventKind_Text || e.kind == PrAppEventKind_Paste)) view->selection.clear();
    if (!selected || e.kind != PrAppEventKind_KeyDown) watchTap(e);
    if (menuFinger(e)) return true;
    // While the secret dialog shows, every event is the window's tree's, where the dialog's field has the focus: none
    // reaches the sprint tab's page or a terminal's shell, so a value typed or pasted goes only to the field.
    if (view->secrets != nullptr && view->secrets->showing() != nullptr) {
        return false;
    }
    if (view->selectorVisible() && isInputEvent(e)) {
        // Only the picker and the tab strip accept pointer input. The registered keyboard
        // shortcuts and focused row still go through Prax, including Escape and Enter.
        if (e.kind == PrAppEventKind_PointerDown || e.kind == PrAppEventKind_PointerUp ||
                e.kind == PrAppEventKind_PointerMove || e.kind == PrAppEventKind_PointerCancel) {
            const bool away = e.pointer.position.y >= view->headerHeight &&
                              (!ui || !inside(prUiTree(ui), view->accountMenu, e.pointer.position));
            // A finger's tap outside the card does what Escape does (dismissModal), so that a picker is never a trap
            // on a screen with no keyboard (t-ios-modal-touch-exit). A press that moved past the slop, a pan the
            // system took, and a mouse's click close nothing.
            constexpr float kTapSlop = 10;
            if (e.pointer.type == PrAppPointerType_Touch) {
                if (e.kind == PrAppEventKind_PointerDown) {
                    outsideTap_ = away ? std::optional<PrVec2>(e.pointer.position) : std::nullopt;
                } else if (e.kind == PrAppEventKind_PointerMove) {
                    if (outsideTap_ && std::hypot(e.pointer.position.x - outsideTap_->x,
                                                  e.pointer.position.y - outsideTap_->y) > kTapSlop)
                        outsideTap_.reset();
                } else if (e.kind == PrAppEventKind_PointerUp) {
                    if (std::exchange(outsideTap_, std::nullopt) && away) dismissModal(*view, ui);
                } else {
                    outsideTap_.reset();
                }
            }
            return e.kind == PrAppEventKind_PointerCancel || away;
        }
        if (e.kind == PrAppEventKind_Scroll)
            return !ui || !inside(prUiTree(ui), view->accountMenu, e.scroll.position);
        if (e.kind == PrAppEventKind_KeyDown || e.kind == PrAppEventKind_KeyUp) {
            for (const auto& binding : view->windowApp.shortcuts)
                if (binding.key == e.keyboard.key && binding.modifiers == (e.modifiers & ~PrAppModifierFlag_CapsLock))
                    return false;
        }
        return true;
    }
    // A transcript control (a bus message's first line) takes its press ahead of the selection, and acts
    // when the press ends over it.
    if (ui && e.kind == PrAppEventKind_PointerDown && e.pointer.button == 0) {
        pressedControl_ = kPrLayoutNodeNone;
        for (const auto& control : view->controls)
            if (inside(prUiTree(ui), control.node, e.pointer.position)) {
                pressedControl_ = control.node;
                return true;
            }
    } else if (ui && pressedControl_ != kPrLayoutNodeNone &&
               (e.kind == PrAppEventKind_PointerUp || e.kind == PrAppEventKind_PointerCancel)) {
        const auto pressed = std::exchange(pressedControl_, kPrLayoutNodeNone);
        if (e.kind == PrAppEventKind_PointerUp)
            for (const auto& control : view->controls)
                if (control.node == pressed && inside(prUiTree(ui), pressed, e.pointer.position)) {
                    const auto act = control.act;   // the act may change the controls
                    act();
                    break;
                }
        prUiRequestFrame(ui);
        return true;
    } else if (pressedControl_ != kPrLayoutNodeNone && e.kind == PrAppEventKind_PointerMove) {
        return true;
    }
    // The menu under the AI's tab takes its press, and every pointer event of that gesture: the session menu on a
    // desktop, the account menu on a touch screen.
    if (routeSessionMenu(*view, ui, e)) return true;
    if (routeAccountMenu(*view, ui, e)) return true;
    // The image menu (a right press on a reply's image) takes its gesture; a finger held on an image is watched for
    // its long press, taking nothing (view.cpp routeImageMenu, routeImageLongPress; issue #1098).
    if (routeImageMenu(*view, ui, e)) return true;
    routeImageLongPress(*view, ui, e);
    if (!view->accountPicker && view->choiceKind.empty() &&
            (!view->windowApp.surface.items || view->windowApp.surface.items->empty())) {
        // A copy of the selection sounds once, on the press (View::copy writes the clipboard only).
        std::function<bool(const std::string&)> copy;
        if (view->copy) copy = [this](const std::string& text) {
            if (!view->copy(text)) return false;
            view->chirp(view->windowApp.surface.copyChirp);
            return true;
        };
        // A selection across a reply's image copies every flavour (image_clip.h): the text with the image's words in
        // place, and HTML with the image itself (ui_flags image_copy_rich).
        view->selection.copyPieces = nullptr;
        if (view->copyClip && view->windowApp.surface.flags.image_copy_rich)
            view->selection.copyPieces = [this](const std::vector<ClipPiece>& pieces) {
                if (!view->copyClip(clipOfPieces(pieces, view->windowApp.surface.words.image_clip_text))) return false;
                view->chirp(view->windowApp.surface.copyChirp);
                return true;
            };
        const bool output = view->selection.event(e, view->transcript, copy, view->openLink,
            view->windowApp.surface.flags.mac_mode);
        // A double-clicked paragraph goes to the end of the draft as a quote, the caret on the line under it and the
        // prompt focused, ready for the reply; nothing is sent, and the transcript stays where it is (Glenn,
        // 2026-11-29; AGENTS.md, AI tabs).
        if (auto quote = view->selection.takeQuote()) {
            // A double-clicked image is the image itself, attached to the draft (ui_flags image_quote; issue #1098).
            if (quote->image) {
                if (view->windowApp.surface.flags.image_quote)
                    quoteImageIntoPrompt(*view, ui, *quote->image, [this](std::string name, std::string bytes) {
                        return stageFile(std::move(name), std::move(bytes));
                    });
                tapping_ = false;
                if (ui) prUiRequestFrame(ui);
                return true;
            }
            std::string text = std::move(quote->text);
            if (quote->block) {
                const auto parts = selectedReplyParts(*view, quote->block->entry);
                text = quote->block->part < parts.size() ? parts[quote->block->part] : std::string();
            }
            quoteIntoPrompt(*view, ui, text, false);
            tapping_ = false;     // the lift of this press is not a tap that ends editing
            if (ui) prUiRequestFrame(ui);
            return true;
        }
        if (output && view->selection.hasAI() && ui) {
            view->promptDismissed = true;
            tapTab_ = model->tab(model->active()).id;
            prUiSetFocus(ui, kPrLayoutNodeNone);
            prUiRequestFrame(ui);
            return true;
        }
        if (routePromptPointer(*view, ui, e) || output) return true;
    }
    // Up and Down in an empty AI prompt recall what the person sent in that session (view.cpp routePromptHistory); every
    // menu, modal, find bar and picker above has taken its keys already.
    if (routePromptHistory(*view, ui, e)) return true;
    if (e.kind == PrAppEventKind_KeyDown || e.kind == PrAppEventKind_KeyUp) {
        for (const auto& binding : view->windowApp.shortcuts) {
            if (binding.key == e.keyboard.key && binding.modifiers == (e.modifiers & ~PrAppModifierFlag_CapsLock))
                return false; // Route an application shortcut to the window's capture ahead of the embedded page.
        }
    }
    if (board != nullptr && board->event(e)) {
        return true;
    }
    // Typed while a terminal tab whose shell is the server's shows: sent to that shell (remote_terminals.h).
    if (view->terminals != nullptr && model->tab_count() != 0) {
        const Tab& tab = model->tab(model->active());
        if (tab.kind == TabKind::Terminal && view->terminals->typed(tab.id, e)) {
            return true;
        }
    }
#if NEXUS_PROCESSES
    // Typed into a terminal tab before its screen can take it: held for its shell, in order.
    if (terminals != nullptr && model->tab_count() != 0) {
        const Tab& tab = model->tab(model->active());
        if (tab.kind == TabKind::Terminal && terminals->hold(tab.id, e)) {
            return true;
        }
    }
#endif
    if (ui == nullptr || (e.kind != PrAppEventKind_Text && e.kind != PrAppEventKind_Paste) ||
            view->prompt == kPrLayoutNodeNone || prUiFocus(ui) != view->prompt) {
        return false;
    }
    // Text that fits the room left (the selection it replaces counted) goes on as it came.
    // A large paste becomes an attachment above the prompt, loading at once: the one copy out of the clipboard's
    // text (valid only during this call) is made here, its checks off the frame thread.
    if (e.kind == PrAppEventKind_Paste && e.input.text.size >= pastePreviewBytes) {
        if (e.input.text.size > kMaxAttachmentBytes) view->problem = "The paste exceeds the 32 MiB attachment limit.";
        else stageFile("pasted.txt", std::string(e.input.text.data, e.input.text.size));
        return true;
    }
    // Text pasted into an AI's prompt goes in as a double-click quote does (pasteAsQuote; ui_flags.paste_as_quote).
    if (e.kind == PrAppEventKind_Paste && pasteAsQuote(*view, ui, {e.input.text.data, e.input.text.size})) {
        prUiRequestFrame(ui);
        return true;
    }
    const std::size_t room = promptRoom(*view, ui);
    // A link alone goes in plain at the caret, without the whitespace around it (plainPastedLink;
    // ui_flags.paste_link_plain): a link copied with its line's end is still one link.
    if (e.kind == PrAppEventKind_Paste) {
        const auto link = plainPastedLink(*view, {e.input.text.data, e.input.text.size});
        if (link && link->size() != e.input.text.size && link->size() <= room) {
            PrAppEvent plain = e;
            plain.input.text = PrStringView{link->data(), link->size()};
            prUiPushEvent(ui, kPrUiViewportMain, &plain);
            return true;
        }
    }
    if (e.input.text.size <= room) {
        return false;
    }
    // Text past it is cut to fit and goes on in one event, in its place in the order of events; the transcript says
    // how much was left out.
    const PrStringView kept = cutText(e.input.text, room);
    promptCut(*view, e.input.text.size, kept.size, kept.size != 0);
    if (kept.size != 0) {
        PrAppEvent cut = e;
        cut.input.text = kept;
        prUiPushEvent(ui, kPrUiViewportMain, &cut);
    }
    return true;
}

void FrameHost::build(PrKit* kit, PrLayoutNode root) {
    buildWindow(*view, kit, root);
}

namespace {

// The box the window is built in above the on-screen keyboard (FrameHost::buildAbove).
struct AboveKeyboard {
    static constexpr PrLayoutGroup kKind = PrLayoutGroup_Box;
    float width;
    float height;

    void make(const View&, PrLayoutBoxStyle& box) const {
        box.boxSizing = PrLayoutBoxSizing_BorderBox;
        box.display = PrLayoutDisplay_Flex;
        box.width = prLayoutLengthPx(width);
        box.height = prLayoutLengthPx(height);
    }
};

} // namespace

void FrameHost::buildAbove(PrKit* kit, PrLayoutNode root, PrVec2 box) {
    view->extent = box;
    const PrLayoutNode above = prUiElement(ui, root, prHashString(PrStringView{"above-keyboard", 14}, 0),
        pr::uiStyle(ui, *view, AboveKeyboard{view->extent.x, view->extent.y}), 0);
    build(kit, above);
}

} // namespace nexus

namespace nexus {

void FrameHost::stepArchived() {
    auto& list = view->archived;
    if (link == nullptr) return;
    for (auto& page : link->takeArchived()) {
        // An answer to an ask of a list since closed, or of another AI's, goes unused.
        if (!list.open() || !list.asking || page.ai != list.ai || page.before != list.askedBelow) continue;
        list.asking = false;
        if (page.failed) {
            // Said in the log alone: the list shows nothing of it (Glenn: "don't show me stuff like this").
            list.problem = page.why.empty() ? "The server sent no archived sessions." : page.why;
            std::fprintf(stderr, "nexus: the archived sessions of %s: %s\n", list.ai.c_str(), list.problem.c_str());
            list.end = true;
            continue;
        }
        if (page.sessions.empty()) list.end = true;
        for (const auto& s : page.sessions)
            if (list.rows.empty() || s->id < list.rows.back().id)
                list.rows.push_back({s->id, sync::sessionLabel(*s, sessionWords()), s->info.archivedMs});
    }
    // The next page as soon as one is answered, until the server has no more: the selector wraps at its ends once it
    // holds the whole list (window.star, archived_end).
    if (list.open() && !list.asking && !list.end && !list.rows.empty() && view->askArchived) {
        list.asking = true;
        list.askedBelow = list.rows.back().id;
        view->askArchived(list.ai, list.askedBelow);
    }
}

void FrameHost::stepImages() {
    auto& images = view->images;
    ++view->imageFrame;
    if (link != nullptr)
        for (auto& fetch : link->takeImages()) images.answer(fetch.ref, fetch.how, std::move(fetch.payload));
    for (const auto& ref : images.issue()) {
        if (link != nullptr) link->requestImage(ref.session, ref.path);
        else images.answer(ref, ImageAnswer::Refused, "this window has no server to ask for images");
    }
    for (const auto& ref : images.trim(view->imageFrame - 1)) view->dropImage(ref);
}

} // namespace nexus
