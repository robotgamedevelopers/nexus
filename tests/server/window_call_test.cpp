#include <algorithm>
#include <cstdio>
#include <string>

#include "server/ui_call.h"
#include "server/window_relay.h"
#include "drivers_swap_rig.h"

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)

enum class Steering { None, Peer, OtherWindow };

// Drivers and the Hub see a real prompt and a house line over in-memory pipes.
// Only the UDP endpoints and the window's policy library are stood in for.
static int routeFromPrompt(Steering steering) {
    using namespace nexus::server;
    namespace drv = nexus::driver;
    namespace ns = nexus::sync;
    struct Window {
        std::uint64_t id;
        std::string client;
        bool takesCalls = true;
        bool takesTemplate = false;
        WindowCall call{};
    };
    std::vector<Window> links{{51, "other"}, {77, "sender"}};
    auto& other = links.front();
    auto& sender = links.back();
    std::uint64_t next = 1;
    constexpr auto now = swap_rig::kNow;
    nexus::store::MemFs fs;
    swap_rig::FakeHost host;
    swap_rig::Image image;
    image.relayUi = [&](ns::SessionId session, pid_t pid, std::uint64_t window, const std::string& ai,
                        const drv::House& h) {
        return beginUi(links, next, now, session, pid, window, ai, h, "now");
    };
    std::string why;
    CHECK(image.open(fs, host, nullptr, &why));
    ns::Action a;
    a.kind = ns::ActionKind::Ensure;
    a.aiName = "ada";
    a.num = 1;
    CHECK(applyFromWindow(sender, a, *image.hub, *image.drivers, &why));
    CHECK(image.serve());
    const auto ids = image.store->ids();
    CHECK(ids.size() == 1);
    a = {};
    a.kind = ns::ActionKind::Send;
    a.session = ids.front();
    a.num = 2;
    a.text = "show my settings";
    CHECK(applyFromWindow(sender, a, *image.hub, *image.drivers, &why));
    CHECK(image.serve());
    const auto pid = image.drivers->pid(a.session);
    auto* proc = host.find(pid);
    CHECK(proc != nullptr);
    proc->out += drv::encode(drv::Hello{1, image.harness, {"limit", "steer", "settled"}}).line;
    proc->out += drv::encode(drv::Credential{drv::Billing::Subscription, "max"}).line;
    CHECK(image.serve());
    const auto* supervisor = image.drivers->supervisor(a.session);
    CHECK(supervisor && supervisor->turnWindow() == sender.id);
    drv::House house;
    house.turn = supervisor->state().openTurn;
    house.action = "ui";
    house.verb = "show";
    const auto ask = [&](char mark) {
        house.nonce.assign(32, mark);
        proc->out += drv::encode(house).line;
        return image.serve();
    };
    const auto finish = [&](const WindowCall::Target& target, const drv::BusResult& result) {
        image.drivers->finishUi(target.session, target.pid, target.turn, result);
    };
    const auto replies = [&] {
        std::vector<drv::BusResult> got;
        for (const auto& message : proc->got)
            if (const auto* r = std::get_if<drv::BusResult>(&message)) got.push_back(*r);
        return got;
    };
    CHECK(ask('a'));
    auto visible = image.hub->stateFor({}, sender.client);
    auto unrelated = image.hub->stateFor({}, other.client);
    publishUi(sender, visible);
    publishUi(other, unrelated);
    CHECK(visible.clientCallId() && visible.clientCall() == R"({"verb":"show"})");
    CHECK(!unrelated.clientCallId() && unrelated.clientCall().empty());
    CHECK(image.hub->state().clientCall().empty());
    ns::Action reply;
    reply.kind = ns::ActionKind::ClientReply;
    reply.request = visible.clientCallId();
    reply.text = R"({"ok":true,"value":"the reply"})";
    CHECK(!receiveUi(other, reply, finish));
    ++reply.request;
    CHECK(!receiveUi(sender, reply, finish));
    CHECK(replies().empty() && sender.call.id == visible.clientCallId());
    --reply.request;
    reply.num = 3;
    CHECK(image.hub->countAction(reply, &why, sender.client));
    CHECK(receiveUi(sender, reply, finish));
    CHECK(!receiveUi(sender, reply, finish));
    CHECK(!sender.call.id && replies().size() == 1);
    CHECK(replies()[0].nonce == house.nonce && replies()[0].receipt.find("the reply") != std::string::npos);

    if (steering != Steering::None) {
        // Neither live window can take the next call once another source steers this turn.
        const bool person = steering == Steering::OtherWindow;
        if (person) {
            a.num = 1; // first action from this client
            a.text = "show settings here";
            CHECK(applyFromWindow(other, a, *image.hub, *image.drivers, &why));
        } else {
            image.hub->setBusSenders({{"ada", {"bea"}}});
            CHECK(image.hub->receiveBus("ada", "100-0", "bea", "show settings", "show settings", &why));
        }
        CHECK(image.serve());
        CHECK(std::any_of(proc->got.begin(), proc->got.end(), [&](const auto& message) {
            const auto* steer = std::get_if<drv::Steer>(&message);
            return steer && steer->person == person && steer->turn == house.turn;
        }));
        CHECK(ask('b'));
        CHECK(!sender.call.id && !other.call.id);
        CHECK(replies().size() == 2 && replies()[1].nonce == house.nonce);
        CHECK(replies()[1].error.find("fresh prompt") != std::string::npos);
        return 0;
    }

    CHECK(ask('b'));
    CHECK(!receiveUi(sender, reply, finish)); // stale number from the completed call
    CHECK(!expireUi(sender, now + 14999, finish));
    CHECK(expireUi(sender, now + 15000, finish));
    CHECK(!expireUi(sender, now + 15001, finish));
    CHECK(replies().size() == 2 && replies()[1].nonce == house.nonce && !replies()[1].error.empty());
    CHECK(ask('c'));
    reply.request = sender.call.id;
    CHECK(endUi(sender, {}, "Window reconnected.", finish));
    CHECK(replies().size() == 3 && replies()[2].nonce == house.nonce && !replies()[2].error.empty());
    // The export and the receipt are separate calls. The other link and a repeated export
    // cannot claim either one. Only the final acknowledgment completes the house request.
    house.verb = "promote";
    house.who = "sam";
    CHECK(ask('e'));
    CHECK(!sender.call.id && replies().size() == 4 && !replies().back().error.empty());
    sender.takesTemplate = true;
    CHECK(ask('f'));
    CHECK(sender.call.body == R"({"verb":"export"})" && !other.call.id);
    reply.request = sender.call.id;
    reply.text = R"({"ok":true,"config":{"version":1,"settings":{}}})";
    int writes = 0;
    const PromotionRoute route{next, now, [&](const std::string& config, std::string& stamp, std::string&) {
        ++writes;
        if (!image.drivers->ownsPromotion(a.session, pid, house.turn, sender.id) ||
            config != R"({"version":1,"settings":{}})") return false;
        stamp = R"({"revision":2})";
        return true;
    }};
    CHECK(!receiveUi(other, reply, finish, &route));
    CHECK(receiveUi(sender, reply, finish, &route));
    CHECK(!receiveUi(sender, reply, finish, &route));
    CHECK(writes == 1 && replies().size() == 4 && sender.call.id > reply.request);
    CHECK(sender.call.body == R"({"verb":"remember_template","stamp":{"revision":2}})");
    reply.request = sender.call.id;
    reply.text = R"({"ok":true})";
    CHECK(!receiveUi(other, reply, finish, &route));
    CHECK(receiveUi(sender, reply, finish, &route));
    CHECK(writes == 1 && !sender.call.id && replies().size() == 5);
    CHECK(replies().back().nonce == house.nonce && !replies().back().receipt.empty());
    CHECK(replies().back().error.empty());
    house.verb = "show";
    house.who.clear();

    // A reconnect retains the client name but takes a different link number.
    sender.id = 78;
    CHECK(!receiveUi(sender, reply, finish));
    CHECK(ask('d'));
    CHECK(replies().size() == 6 && replies()[5].nonce == house.nonce && !replies()[5].error.empty());
    CHECK(!sender.call.id && !other.call.id);
    return 0;
}

int main() {
    CHECK(routeFromPrompt(Steering::None) == 0);
    CHECK(routeFromPrompt(Steering::Peer) == 0);
    CHECK(routeFromPrompt(Steering::OtherWindow) == 0);
    using namespace nexus::server;
    nexus::driver::House h;
    h.verb = "check";
    h.value = R"({"version":1,"settings":{}})";
    std::string request;
    CHECK(uiRequest("ada", h, "now", &request).empty());
    CHECK(request == R"({"verb":"check","config":{"version":1,"settings":{}}})");
    h.verb = "apply";
    CHECK(!uiRequest("ada", h, "now", &request).empty());
    h.who = "asked here";
    CHECK(uiRequest("ada", h, "now", &request).empty());
    CHECK(request.find(R"("ai":"ada","time":"now")") != std::string::npos);
    h.value = "{";
    CHECK(!uiRequest("ada", h, "now", &request).empty());
    WindowCall a, b;
    CHECK(a.begin(5, 100, request, {7, 8, 9, "first"}));
    CHECK(!a.begin(6, 101, request, {7, 8, 9, "second"}));
    CHECK(b.begin(7, 102, request, {7, 8, 9, "other"}));
    CHECK(!a.matches(0) && !b.matches(5) && !a.matches(7));
    CHECK(!a.expired(15099) && a.expired(15100));
    CHECK(a.matches(5) && a.target.nonce == "first" && a.body == request);
    CHECK(!uiAnswer("first", "mac", R"({"ok":true})").receipt.empty());
    CHECK(!uiAnswer("first", "mac", R"({"ok":false,"why":"bad"})").error.empty());
    CHECK(!uiAnswer("first", "mac", "").error.empty());
    a = {};
    CHECK(!a.matches(5) && a.body.empty() && a.target.nonce.empty());
    CHECK(b.matches(7));
    return 0;
}
