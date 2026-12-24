// Leaves the server directory v1.0.80 itself leaves: its Drivers, Supervisors, Hub, session store, note store and credits
// book, behind the in-memory driver processes of its own tests (tests/server/drivers_swap_rig.h), over a real directory.
// Everything in it is made up. Never built with v2: README.md says how it was run.
//
//   record <directory>    v1/ (the server directory) and sent.tsv, what was sent and what became of it, one message a line:
//                         id, from, its session, to, its session, sent (ms), state, in reply to, subject, body
#include "drivers_swap_rig.h"

#include "server/credits_book.h"
#include "sync/bus_envelope.h"
#include "sync/bus_peer.h"

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>

using namespace swap_rig;
using namespace nexus::driver;
namespace fs = std::filesystem;

namespace {

[[noreturn]] void fail(const std::string& why) {
    std::cerr << "record: " << why << "\n";
    std::exit(1);
}

struct Mail {
    std::string id, from, to, reply, subject, body, state;
    std::uint64_t from_session = 0, to_session = 0, sent = 0;
};

class World {
public:
    explicit World(const std::string& out) : out_(fs::absolute(out).string()), v1_(out_ + "/v1") {
        fs::remove_all(v1_);
        fs::create_directories(v1_ + "/store");
        fs::create_directories(v1_ + "/nexus-config");
        fs_ = nexus::store::make_posix_fs();
        const auto ai = [&](const std::string& name, const std::vector<std::string>& linked) {
            fs::create_directories(out_ + "/work/" + name);
            accounts::AI a;
            a.name = name, a.accounts = linked, a.preferred = linked.front(), a.limit = false, a.admin = name == "alder";
            a.instances = {{"main", "box", out_ + "/work/" + name}, {"barn", "barn", "/work/" + name}};
            registry_.ais.push_back(a);
        };
        registry_.accounts = {{"moon", "claude"}, {"sun", "claude"}, {"dew", "claude"}, {"wind", "codex"}, {"rain", "codex"},
                              {"snow", "grok"}, {"frost", "grok"}, {"hail", "muse"}, {"mist", "muse"}, {"leaf", "antigravity"},
                              {"bark", "antigravity"}};
        ai("alder", {"moon", "sun"}), ai("birch", {"sun", "moon"}), ai("cedar", {"wind", "rain"}), ai("dogwood", {"moon", "rain"});
        ai("elm", {"snow"}), ai("fir", {"hail", "leaf"});
        std::ofstream(v1_ + "/nexus-config/accounts.json") << accounts::accountsText(registry_);
        std::ofstream(v1_ + "/nexus-config/ais.json") << accounts::aisText(registry_);
        for (const char* h : {"claude", "codex", "grok", "muse", "antigravity"}) table_ += std::string("driver ") + h + " /made/up/" + h + "\n";
        // alder's first tab is from before it had instances
        const auto all = registry_;
        for (auto& a : registry_.ais) a.instances.clear();
        open();
        ensure("alder");
        registry_ = all;
        hub_->useAccounts(registry_, nullptr);
    }

    std::string provider(const std::string& account) const {
        for (const auto& a : registry_.accounts) if (a.name == account) return a.provider;
        return {};
    }

    void open() {
        std::string why;
        store_ = std::make_unique<DurableStore>();
        if (!store_->open(*fs_, v1_ + "/store", &why)) fail("open: " + why);
        Drivers::Options o;
        o.table = v1_ + "/drivers", o.home = out_ + "/work", o.timing = Timing{kFar, kFar, kFar, kFar};
        o.clock = [this] { return now_; }, o.wall = [this] { return now_; };
        o.notesDir = v1_ + "/notes", o.machine = "box", o.host = &host_, o.quiet = true;
        o.creditsBook = v1_ + "/credits";
        o.readTable = [this](std::string* text, std::string*) { *text = table_; return true; };
        o.logged = [this](const std::string& line) { log_.push_back(line); };
        o.runFiles = [](std::function<void()> job) { job(); };
        drivers_ = std::make_unique<Drivers>(*store_, std::move(o));
        hub_ = std::make_unique<sync::Hub>(*store_, sync::Limits{}, drivers_.get());
        drivers_->attach(*hub_);
        hub_->goalsWith([this] { return now_; });
        hub_->useAccounts(registry_, nullptr);
        if (!drivers_->start(now_)) fail("drivers start");
    }
    // An AI is taken off the roster while the server runs.
    void remove(const std::string& ai) {
        std::erase_if(registry_.ais, [&](const auto& a) { return a.name == ai; });
        write_roster();
    }
    void write_roster() {
        std::ofstream(v1_ + "/nexus-config/accounts.json") << accounts::accountsText(registry_);
        std::ofstream(v1_ + "/nexus-config/ais.json") << accounts::aisText(registry_);
    }
    void close() { hub_.reset(), drivers_.reset(), store_.reset(); }
    // The server stops in the ordinary way (src/server/server.cpp Server::endDrivers): each driver ended and waited for.
    void stop() {
        if (!drivers_->shutdown(now_)) fail("shutdown");
        while (drivers_->alive()) {
            now_ += 250;
            if (!drivers_->serve(now_, nullptr)) fail("serve");
        }
        close();
    }

    void serve() {
        for (int i = 0; i < 4; ++i) {
            now_ += 250;
            if (!drivers_->serve(now_, nullptr)) fail("serve");
            hub_->deliverHeld();
        }
    }

    sync::SessionId ensure(const std::string& ai, sync::ActionKind kind = sync::ActionKind::Ensure) {
        sync::Action a;
        a.kind = kind, a.aiName = ai;
        const auto before = store_->ids();
        act(a);
        for (const auto id : store_->ids()) {
            const auto* s = store_->find(id);
            if (s != nullptr && s->info.aiName == ai && std::find(before.begin(), before.end(), id) == before.end()) return id;
        }
        fail("no session for " + ai);
    }
    void act(sync::Action a) {
        a.num = ++num_;
        std::string why;
        if (!hub_->apply(a, &why, "window")) fail("an action: " + why);
        serve();
    }
    void say(sync::SessionId id, const std::string& text, sync::ActionKind kind = sync::ActionKind::Send) {
        sync::Action a;
        a.kind = kind, a.session = id, a.text = text;
        act(a);
        if (const auto* s = drivers_->supervisor(id); s != nullptr && s->phase() == Phase::Starting) hello(id, steers_.count(id) != 0);
    }
    FakeHost::Proc& proc(sync::SessionId id) {
        auto* p = host_.find(drivers_->pid(id));
        if (p == nullptr) fail("session " + std::to_string(id) + " has no driver");
        return *p;
    }
    void hello(sync::SessionId id, bool steers) {
        std::vector<std::string> features{"limit", "native-bus", "ledger", "notes"};
        if (steers) features.insert(features.end(), {"steer", "settled"});
        proc(id).out += encode(Hello{1, provider(store_->find(id)->info.account), features}).line +
                        encode(Credential{Billing::Subscription, "made-up"}).line + encode(Session{"vendor-" + std::to_string(id)}).line;
        serve();
    }
    std::uint64_t turn(sync::SessionId id) { return drivers_->supervisor(id)->state().openTurn; }
    std::uint64_t last(sync::SessionId id) { return turn(id) != 0 ? turn(id) : drivers_->supervisor(id)->state().nextTurn - 1; }
    // The AI answers in its open turn, and the turn ends.
    void answer(sync::SessionId id, const std::string& text, bool tool = false) {
        if (turn(id) == 0 && drivers_->supervisor(id)->phase() == Phase::Starting) hello(id, false);
        const auto t = turn(id);
        if (t == 0) fail("session " + std::to_string(id) + " has no turn open");
        if (tool) proc(id).out += encode(Tool{t, "Read", "shed.txt"}).line;
        proc(id).out += encode(Text{t, text}).line + encode(TextEnd{t}).line;
        if (steers_.count(id) != 0) proc(id).out += encode(Settled{t, false}).line;
        proc(id).out += encode(Done{t, Outcome::Ok, std::nullopt, std::nullopt}).line;
        serve();
    }
    // What the driver was last answered.
    std::string result(sync::SessionId id, const std::string& nonce) {
        for (const auto& m : proc(id).got) {
            if (const auto* r = std::get_if<BusResult>(&m); r != nullptr && r->nonce == nonce) {
                if (!r->error.empty()) fail("refused: " + r->error);
                return r->receipt;
            }
        }
        fail("no answer to " + nonce);
    }
    std::string nonce() {
        std::string n = std::to_string(++nonces_);
        return std::string(32 - n.size(), 'a') + n;
    }

    // An AI's nexus_bus_send, through its driver.
    std::size_t send(sync::SessionId from, const std::string& to, const std::string& subject, const std::string& body,
                     const std::string& reply = {}) {
        BusSend s;
        s.turn = last(from);
        s.nonce = nonce(), s.to = to, s.subject = subject, s.body = body, s.replyTo = reply;
        proc(from).out += encode(s).line;
        Mail m;
        m.sent = now_ + 250;  // the pass that reads the driver's line
        serve();
        const std::string receipt = result(from, s.nonce);
        m.id = "nx-" + std::to_string(from) + "-" + s.nonce;
        if (receipt.find(m.id) == std::string::npos) fail("a receipt without its id: " + receipt);
        m.from = store_->find(from)->info.aiName, m.from_session = from, m.to = to, m.reply = reply, m.subject = subject, m.body = body;
        mail.push_back(m);
        std::cout << receipt << "\n";
        return mail.size() - 1;
    }
    void timed(sync::SessionId from, const std::string& to, const std::string& in, const std::string& every, const std::string& key,
               const std::string& subject, const std::string& body) {
        BusSend s;
        s.turn = last(from), s.nonce = nonce(), s.to = to, s.subject = subject, s.body = body, s.in = in, s.every = every, s.key = key;
        proc(from).out += encode(s).line;
        serve();
        std::cout << result(from, s.nonce) << "\n";
    }
    std::string query(sync::SessionId from, BusQuery q) {
        q.turn = last(from), q.nonce = nonce();
        proc(from).out += encode(q).line;
        serve(), serve();
        const std::string got = result(from, q.nonce);
        std::cout << got << "\n";
        return got;
    }
    void ledger(sync::SessionId from, LedgerQuery q) {
        q.turn = last(from), q.nonce = nonce();
        proc(from).out += encode(q).line;
        serve();
        std::cout << result(from, q.nonce) << "\n";
    }
    // A message from outside this nexus, as BusInbox::receive gives it (src/server/bus_inbox.cpp).
    void outside(const std::string& to, const std::string& from, const std::string& id, const std::string& subject,
                 const std::string& body) {
        const std::string prompt = sync::busPrompt(sync::BusEnvelope{
            "Message from " + from + " on the message bus (id " + id + ")\n" + sync::busSentLine(sync::busStreamMs(id).value_or(0)),
            from, {}, subject, body, {}, {}});
        std::string why;
        if (!hub_->receiveBus(to, id, from, subject + "\n\n" + body, prompt, &why)) fail("outside: " + why);
        Mail m;
        m.id = id, m.from = from, m.to = to, m.subject = subject, m.body = body, m.sent = sync::busStreamMs(id).value_or(0) / 1000 * 1000;
        mail.push_back(m);
        serve();
    }

    std::string out_, v1_, table_;
    std::unique_ptr<nexus::store::Fs> fs_;
    accounts::Registry registry_;
    FakeHost host_;
    std::unique_ptr<DurableStore> store_;
    std::unique_ptr<Drivers> drivers_;
    std::unique_ptr<sync::Hub> hub_;
    Millis now_ = 1'790'000'000'000ull;
    std::uint64_t num_ = 0, nonces_ = 0;
    std::vector<Mail> mail;
    std::set<sync::SessionId> steers_;  // whose harness takes words into an open turn
    std::vector<std::string> log_;
};

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2 && argc != 3) fail("usage: record <directory> [<MiB of transcript>]");
    World w(argv[1]);
    struct Tab { std::string ai, account; };
    const std::vector<Tab> kTabs{{"alder", "moon"}, {"alder", "moon"}, {"alder", "sun"}, {"birch", "sun"}, {"birch", "sun"},
                                 {"cedar", "wind"}, {"cedar", "wind"}, {"cedar", "rain"}, {"dogwood", "moon"}, {"dogwood", "rain"},
                                 {"elm", "snow"}, {"elm", "snow"}, {"fir", "hail"}};
    std::map<std::string, std::vector<sync::SessionId>> tabs;
    std::vector<sync::SessionId> all;
    for (std::size_t i = 0; i < kTabs.size(); ++i) {
        const auto& [ai, account] = kTabs[i];
        const auto id = i == 0 ? sync::SessionId{1} : w.ensure(ai, tabs[ai].empty() ? sync::ActionKind::Ensure : sync::ActionKind::Create);
        if (w.store_->find(id)->info.account != account) w.say(id, account, sync::ActionKind::SetAccount);
        tabs[ai].push_back(id), all.push_back(id);
    }
    const auto alder = tabs["alder"][0], birch = tabs["birch"][0], cedar = tabs["cedar"][0], dahlia = tabs["dogwood"][0],
               elm = tabs["elm"][0], fir = tabs["fir"][0], birch2 = tabs["birch"][1], cedar2 = tabs["cedar"][1];
    w.steers_ = {alder, birch, birch2};
    for (const auto id : all) {
        w.say(id, "Good morning. What is there to do in the garden?");
        w.answer(id, "The beans want water.\n\nThen the fence.", id == birch);
    }
    // One message in a turn of fir's that the server's stop cuts, one held for it; it is then taken off the roster, and
    // v1's next start gives the first back to its sender (Hub::returnCutMail).
    const auto lost = w.send(alder, "fir", "The gate", "The gate hinge squeaks.");
    w.mail[lost].state = "returned";
    w.hub_->reportSignedIn("hail", false);
    const auto never = w.send(alder, "fir", "The latch", "The latch sticks.");
    w.mail[never].state = "held";
    w.close();
    w.remove("fir");
    w.open();
    for (const auto id : all) {
        if (id == fir) continue;
        w.say(id, "The server is back.");
        w.answer(id, "So it is.");
    }
    if (argc == 3) {
        const std::size_t want = std::stoull(argv[2]) << 20;
        const char* longest = std::getenv("LONG_MIB");
        const std::size_t one = longest != nullptr ? std::stoull(longest) << 20 : want / 3;
        std::string text;
        for (int i = 0; text.size() < 30000; ++i) text += "Row " + std::to_string(i) + ": beans, peas and chard, watered twice.\n";
        const auto fill = [&](sync::SessionId id, std::size_t bytes) {
            for (std::size_t put = 0; put < bytes; put += text.size()) {
                w.say(id, "Go on with the next row.");
                w.answer(id, text);
            }
        };
        fill(tabs["alder"][1], one);
        for (const auto id : all) {
            if (id != fir && id != tabs["alder"][1]) fill(id, (want - one) / (all.size() - 2));
        }
        while (fs::file_size(w.v1_ + "/store/log") > (3u << 20) || fs::file_size(w.v1_ + "/store/log") < (2u << 20)) fill(tabs["elm"][0], text.size());
    }
    // a conversation cleared
    w.say(tabs["alder"][2], "/clear");
    // delivered, and answered by its id
    const auto fence = w.send(birch, "alder", "The fence", "The north fence needs paint.\n\nWhat colour?");
    w.mail[fence].state = "delivered";
    const auto colour = w.send(alder, "birch", "Re: The fence", "Green, as it was.", w.mail[fence].id);
    w.mail[colour].state = "delivered";
    w.answer(alder, "I told birch: green.");
    w.answer(birch, "Green it is.");
    // to one tab by its address, and to all of an AI's
    const auto one = w.send(alder, "nexus-birch-" + std::to_string(birch2), "The brush", "Take the wide brush.");
    w.mail[one].to = "birch", w.mail[one].state = "delivered";
    w.answer(birch2, "The wide one.");
    const auto every = w.send(alder, "nexus-cedar-*", "All of you", "Tea is at four.");
    w.mail[every].to = "cedar", w.mail[every].state = "delivered";
    for (const auto id : tabs["cedar"]) w.answer(id, "Four it is.");
    // from outside this nexus
    w.outside("birch", "willow-code", "1789999990000-7", "A visitor", "The gardener from next door asks for the ladder.");
    w.mail.back().state = "delivered";
    w.answer(birch, "He may have it.");
    // notes and timers
    std::ofstream(w.out_ + "/work/alder/seeds.txt") << "beans\npeas\nchard\n";
    BusQuery post;
    post.action = "board post", post.text = "Seeds to buy this week.", post.attach = {"seeds.txt"};
    w.query(alder, post);
    post.attach.clear(), post.to = "alder", post.text = "Take the ladder back.";
    const std::string posted = w.query(birch, post);
    BusQuery take;
    take.action = "board take", take.id = posted.substr(7, posted.find(' ', 7) - 7);
    w.query(alder, take);
    w.timed(alder, "alder", "2h", "1h", "water", "Water the beans", "Check the soil first.");
    w.timed(birch, "alder", "3h", "", "", "Fence", "Is the paint dry?");
    LedgerQuery own;
    own.action = "declare", own.what = "The kiln is firing", own.until = "+90m", own.howToStop = "turn the red valve";
    w.ledger(alder, own);
    // archived: a tab with its work done, and one with a message waiting in its driver
    const auto barrow = w.send(birch, "nexus-cedar-" + std::to_string(cedar2), "The barrow", "The barrow has a flat tyre.");
    w.mail[barrow].to = "cedar", w.mail[barrow].state = "delivered";
    w.answer(cedar2, "I will pump it up.");
    w.say(tabs["elm"][1], "Count the pots.");
    const auto pots = w.send(birch, "nexus-elm-" + std::to_string(tabs["elm"][1]), "The pots", "Two of the pots are cracked.");
    w.mail[pots].to = "elm", w.mail[pots].state = "moved";
    for (const auto id : {cedar2, tabs["elm"][1], tabs["birch"][1]}) {
        sync::Action close;
        close.kind = sync::ActionKind::Close, close.session = id, close.text = "archive";
        w.act(close);
    }
    // off duty, with a turn open, one message that waited in its driver before and one after
    w.say(dahlia, "Prune the roses.");
    const auto hose = w.send(birch, "dogwood", "The hose", "The hose leaks.");
    w.mail[hose].state = "waiting";
    LedgerQuery duty;
    duty.action = "duty", duty.state = "off", duty.until = "+5h", duty.note = "reading by the pond";
    w.ledger(dahlia, duty);
    const auto rake = w.send(birch, "dogwood", "The rake", "The rake is in the shed.");
    w.mail[rake].state = "held";
    // stopped by the person
    w.hub_->setStopped("elm", true, "the person");
    const auto hedge = w.send(birch, "elm", "The hedge", "The hedge is too high.");
    w.mail[hedge].state = "held";
    // busy: a turn open, a message waiting for its end, and a prompt the person queued
    w.say(cedar, "Dig over the bed.");
    const auto spade = w.send(birch, "cedar", "The spade", "The spade's handle is loose.");
    w.mail[spade].state = "waiting";
    w.say(cedar, "Then sow the carrots.", sync::ActionKind::Queue);
    // written into an open turn, which the stop cuts
    w.say(birch, "Paint the fence.");
    const auto tin = w.send(alder, "birch", "The tin", "There is half a tin of green left.");
    w.mail[tin].state = "turn";
    if (std::getenv("ORDINARY_STOP") != nullptr) w.stop();
    else w.close();

    std::ofstream(w.v1_ + "/drivers") << w.table_;
    std::ofstream(w.v1_ + "/config") << "machine box\n";
    std::ofstream sent(w.out_ + "/sent.tsv");
    for (const auto& m : w.mail) {
        std::string body = m.body;
        for (std::size_t at = 0; (at = body.find('\n', at)) != std::string::npos; at += 2) body.replace(at, 1, "\\n");
        sent << m.id << "\t" << m.from << "\t" << m.from_session << "\t" << m.to << "\t" << m.sent << "\t" << m.state << "\t" << m.reply
             << "\t" << m.subject << "\t" << body << "\n";
    }
    for (const auto& line : w.log_) std::cout << "log " << line << "\n";
    (void)elm;
    return 0;
}
