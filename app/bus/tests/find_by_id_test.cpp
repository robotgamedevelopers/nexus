// Swap row 3.1 (t-sp-bus-idle), part 2: the bus finds a message by its id without reading every message.
//
// nexus_bus_status delivery <id> asks BusEngine::delivery_status. Before this row it loaded and decoded every
// stored message to find one (audit 2026-12-22, 06 H1). A keyed store now answers a point read, the meta and
// the one record under that id, and the bus reads the whole snapshot only from a store that cannot. A counting
// backend counts the message records each answer reads, with 100,000 messages kept.
#include "bus.h"

#include <cstdio>
#include <string>

namespace {

using namespace nexus::app::bus;

int g_checks = 0;
int g_failed = 0;

void check(bool cond, const char* msg) {
    ++g_checks;
    if (!cond) {
        ++g_failed;
        std::fprintf(stderr, "CHECK FAILED: %s\n", msg);
    }
}

// Counts the message records the bus reads. With point_reads off it is a keyed store that has no point read.
class CountingStore final : public StoreBackend {
public:
    MemoryStoreBackend inner;
    bool point_reads = true;
    std::size_t records_read = 0;
    std::size_t whole_loads = 0;

    Status load(StoredState& out) override { return inner.load(out); }
    Status commit(std::uint64_t v, const StoredState& next) override { return inner.commit(v, next); }
    bool supports_keyed() const override { return inner.supports_keyed(); }
    bool peek_keyed_version(std::uint64_t& out) const override { return inner.peek_keyed_version(out); }
    Status load_keyed(KeyedSnapshot& out) override {
        const Status s = inner.load_keyed(out);
        ++whole_loads;
        records_read += out.messages.size();
        return s;
    }
    Status commit_keyed(std::uint64_t v, const KeyedDelta& d) override { return inner.commit_keyed(v, d); }
    Status load_keyed_message(const std::string& id, KeyedSnapshot& out) override {
        if (!point_reads) return StoreBackend::load_keyed_message(id, out);
        const Status s = inner.load_keyed_message(id, out);
        records_read += out.messages.size();
        return s;
    }
    void reset() {
        records_read = 0;
        whole_loads = 0;
    }
};

constexpr std::size_t kKept = 100000;

struct Home {
    std::uint64_t alpha = 0;
    std::uint64_t beta = 0;
    std::string sent_id;
};

Home make_home(BusEngine& bus) {
    Home h;
    check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "find: home");
    check(bus.add_ai("alpha").ok && bus.add_ai("beta").ok, "find: AIs");
    check(bus.open_session("alpha", h.alpha, {}, "local", true).ok, "find: alpha session");
    check(bus.open_session("beta", h.beta, {}, "local", true).ok, "find: beta session");
    SendRequest req;
    req.from_session = h.alpha;
    req.to = "beta";
    req.subject = "the one";
    req.body = "find me";
    const SendReceipt rc = bus.send(req);
    check(rc.status.ok && !rc.message_id.empty(), "find: send");
    h.sent_id = rc.message_id;
    return h;
}

// Keeps kKept more messages beside the real one, written straight into the store as the bus writes them.
void keep_history(MemoryStoreBackend& store, const std::string& template_id) {
    KeyedSnapshot snap;
    check(store.load_keyed(snap).ok && snap.has_meta, "find: snapshot to copy");
    BusMessage m;
    check(decode_message(snap.messages.at(template_id), m).ok, "find: decode the template");
    KeyedDelta d;
    d.meta_bytes = snap.meta_bytes;
    for (std::size_t i = 0; i < kKept; ++i) {
        m.seq = 1000 + i;
        m.id = "nx-1-" + std::to_string(100000000 + i);
        m.stage = MessageStage::Delivered;
        d.msg_puts[m.id] = encode_message(m);
    }
    check(store.commit_keyed(snap.meta_version, d).ok, "find: history written");
}

void test_point_read_with_100k_kept() {
    CountingStore store;
    ManualClock clock(1'796'000'000'000ull);
    BuiltinSecretScanner scanner;
    NullWakeSink sink;
    BusEngine bus(store, clock, scanner, sink);
    const Home h = make_home(bus);
    keep_history(store.inner, h.sent_id);

    store.reset();
    const std::string line = bus.delivery_status("alpha", h.sent_id);
    std::printf("delivery_status with %zu messages kept: %zu message records read, %zu whole loads\n", kKept + 1,
                store.records_read, store.whole_loads);
    check(line.rfind("QUEUED", 0) == 0, "find: the sender is told the message's stage");
    check(store.records_read == 1 && store.whole_loads == 0, "find: one record read, not every message");

    store.reset();
    const std::string kept = bus.delivery_status("alpha", "nx-1-100050000");
    check(kept.rfind("DELIVERED", 0) == 0, "find: a kept message is found by its id");
    check(store.records_read == 1 && store.whole_loads == 0, "find: a kept message costs one record");

    store.reset();
    check(bus.delivery_status("beta", h.sent_id).empty(), "find: only the sender may ask");
    check(bus.delivery_status("alpha", "nx-1-ffffffffffffffffffffffffffffffff").empty(), "find: unknown id answers nothing");
    check(store.whole_loads == 0, "find: a refused or unknown id reads no whole snapshot");

    // What the scan cost: the same answer from a whole load reads every record.
    store.reset();
    (void)bus.snapshot();
    std::printf("a whole snapshot of the same bus: %zu message records read\n", store.records_read);
    check(store.records_read == kKept + 1, "find: the whole snapshot reads every record (the old cost)");
}

// A keyed store without point reads, a single-record store, and a single-record bus not yet migrated to
// per-record keys all answer as before, from the whole snapshot.
void test_fallbacks_answer_the_same() {
    {
        CountingStore store;
        store.point_reads = false;
        ManualClock clock;
        BuiltinSecretScanner scanner;
        NullWakeSink sink;
        BusEngine bus(store, clock, scanner, sink);
        const Home h = make_home(bus);
        store.reset();
        check(bus.delivery_status("alpha", h.sent_id).rfind("QUEUED", 0) == 0, "fallback: no point read answers");
        check(store.whole_loads == 1, "fallback: read whole without a point read");
    }
    {
        MemoryStoreBackend store;
        store.set_legacy_mode(true);
        ManualClock clock;
        BuiltinSecretScanner scanner;
        NullWakeSink sink;
        BusEngine bus(store, clock, scanner, sink);
        const Home h = make_home(bus);
        check(bus.delivery_status("alpha", h.sent_id).rfind("QUEUED", 0) == 0, "fallback: single-record store answers");
        // The same single record, now behind a keyed store that has not migrated it yet.
        StoredState raw;
        check(store.load(raw).ok && !raw.encoded_bytes.empty(), "fallback: single record kept");
        MemoryStoreBackend keyed;
        keyed.seed_legacy_blob(raw.encoded_bytes);
        BusEngine pending(keyed, clock, scanner, sink);
        check(pending.delivery_status("alpha", h.sent_id).rfind("QUEUED", 0) == 0,
              "fallback: a bus awaiting migration answers from its single record");
    }
}

} // namespace

int main() {
    test_point_read_with_100k_kept();
    test_fallbacks_answer_the_same();
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
