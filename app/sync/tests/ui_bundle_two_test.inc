void test_ui_bundle_two_links() {
    store_ns::MemFs fs;
    std::unique_ptr<store_ns::Store> store;
    CHECK(store_ns::Store::open(fs, "ui-two-links", store_ns::OpenOptions{}, store).is_ok());
    sync_ns::MemoryChannelPair a, b;
    FlakyTransport wire_a(a.server_side()), wire_b(b.server_side());
    sync_ns::ServerSync server_a(*store, wire_a), server_b(*store, wire_b);
    CHECK(server_a.start().is_ok());
    CHECK(server_b.start().is_ok());

    std::vector<sync_ns::UiBundleRef> received;
    sync_ns::WindowOptions opts_a, opts_b;
    opts_a.client_id = "takes-ui";
    opts_a.view = sync_ns::TranscriptView::FoldPeers;
    opts_a.ui_bundle_stamp = [] { return std::string{}; };
    opts_a.ui_bundle_arrived = [&](const sync_ns::UiBundleRef& bundle) { received.push_back(bundle); };
    opts_b.client_id = "state-only";
    sync_ns::WindowSync win_a(a.window_side(), opts_a), win_b(b.window_side(), opts_b);

    auto deploy = [&](const std::string& version) {
        const auto bundle = sync_ns::make_ui_bundle("ui-payload-only-" + version);
        CHECK(server_a.set_ui_bundle(bundle).is_ok());
        CHECK(server_b.set_ui_bundle(bundle).is_ok());
        CHECK(store->transact([&](store_ns::Transaction& tx) {
            return tx.put("row30", "deploy", bytes_of(version));
        }).is_ok());
        const auto before = received.size();
        pump(server_a, win_a);
        pump(server_b, win_b);
        for (auto* win : {&win_a, &win_b}) {
            CHECK(win->ready());
            const auto row = win->get("row30", "deploy");
            CHECK(row && str_of(row->value) == version);
        }
        CHECK(received.size() == before + 1);
        CHECK(received.back() && received.back()->bytes == bundle->bytes);
        CHECK(received.back()->stamp == bundle->stamp);
        // A window without a callback could silently discard an unwanted bundle.
        CHECK(wire_a.captured.find(bundle->bytes) != std::string::npos);
        CHECK(wire_b.captured.find(bundle->bytes) == std::string::npos);
    };
    deploy("initial");
    deploy("updated");

    // No store transaction or frame poll is needed to deliver a new bundle.
    const auto binary = sync_ns::make_ui_bundle(std::string("view\0data", 9));
    wire_a.refuse_all[sync_ns::kChannelState] = true;
    CHECK(server_a.set_ui_bundle(binary).is_ok());
    pump(server_a, win_a);
    CHECK(received.size() == 2 && wire_a.refused > 0);
    wire_a.refuse_all[sync_ns::kChannelState] = false;
    pump(server_a, win_a);
    CHECK(received.size() == 3 && received.back()->bytes == binary->bytes);
    CHECK(server_a.set_ui_bundle(nullptr).is_ok());
    pump(server_a, win_a);
    CHECK(received.size() == 3);
    CHECK(server_a.set_ui_bundle(binary).is_ok());
    pump(server_a, win_a);
    CHECK(received.size() == 4 && received.back()->stamp == binary->stamp);
}
