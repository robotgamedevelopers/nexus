#include "ui_bundle.h"

void test_ui_bundle_change() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "ui-bundle", store_ns::OpenOptions{}, store).is_ok());
    sync_ns::MemoryChannelPair link;
    sync_ns::ServerSync server(*store, link.server_side());
    CHECK(server.start().is_ok());

    std::string applied;
    std::vector<std::string> arrivals;
    std::vector<std::string> hellos;
    sync_ns::WindowOptions options;
    options.client_id = "bundle-window";
    options.ui_bundle_stamp = [&] {
        hellos.push_back(applied);
        return applied;
    };
    options.ui_bundle_arrived = [&](const sync_ns::UiBundleRef& bundle) {
        CHECK(bundle && bundle->stamp == sync_ns::ui_bundle_stamp(bundle->bytes));
        arrivals.push_back(bundle->bytes);
        applied = bundle->stamp;
    };
    sync_ns::WindowSync win(link.window_side(), options);

    // Each deploy produces real state traffic, even when its bundle bytes are unchanged.
    auto deploy = [&](const std::string& bytes, const std::string& revision) {
        CHECK(server.set_ui_bundle(sync_ns::make_ui_bundle(bytes)).is_ok());
        CHECK(store->transact([&](store_ns::Transaction& tx) {
            return tx.put("row30", "deploy", bytes_of(revision));
        }).is_ok());
        pump(server, win);
        CHECK(win.ready() && win.applied_seq() == store->seq());
    };
    deploy("A", "1");
    CHECK(arrivals.size() == 1 && arrivals.front() == "A");
    deploy("B", "2");
    CHECK(arrivals.size() == 2 && arrivals.back() == "B");
    deploy("B", "3");
    CHECK(arrivals.size() == 2);
    CHECK(hellos.size() == 1 && hellos.front().empty());

    const auto snapshots = server.snapshots_sent();
    CHECK(win.send_hello(true).is_ok());
    pump(server, win);
    CHECK(hellos.size() == 2 && hellos.back() == sync_ns::ui_bundle_stamp("B"));
    CHECK(server.snapshots_sent() > snapshots && win.ready());
    CHECK(arrivals.size() == 2);

    // A live engine replacement keeps the link capability without another Hello.
    store_ns::Bytes state;
    CHECK(server.save_handover(state).is_ok());
    server.stop();
    sync_ns::ServerSync replacement(*store, link.server_side());
    CHECK(replacement.start().is_ok());
    CHECK(replacement.restore_handover(state).is_ok());
    CHECK(replacement.set_ui_bundle(sync_ns::make_ui_bundle("C")).is_ok());
    pump(replacement, win);
    CHECK(arrivals.size() == 3 && arrivals.back() == "C");
    CHECK(hellos.size() == 2);
}
