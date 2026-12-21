void check_isolation() {
    using nexus::app::broker::OwnedWorkLedger;
    nexus::app::broker::house::Disk disk;
    std::map<std::string, std::string> files;
    disk.read = [&](const std::string& path, std::string* bytes) {
        const auto it = files.find(path);
        if (it == files.end()) return false;
        *bytes = it->second;
        return true;
    };
    disk.list = [&](const std::string& dir) {
        std::vector<std::string> names;
        for (const auto& file : files)
            if (file.first.rfind(dir + "/", 0) == 0) names.push_back(file.first.substr(dir.size() + 1));
        return names;
    };
    disk.append = [&](const std::string& path, const std::string& header,
                      const std::string& record, std::string*) {
        auto& bytes = files[path];
        if (bytes.empty()) bytes = header + "\n";
        bytes += record;
        return true;
    };

    const std::string dir = "/test/house";
    std::string bob_before;
    {
        OwnedWorkLedger ledger(dir, disk);
        ledger.set_ended("alice", "2", 7, {"alice first"}, {}, 8);
        ledger.set_ended("alice", "10", 7, {"alice second"}, {}, 8);
        ledger.set_ended("alice", "11", 9, {"alice pending"}, {}, 10);
        ledger.set_ended("bob", "2", 7, {"bob private"}, {}, 8);
        bob_before = ledger.ended_list("bob");
        assert(bob_before.find("bob private") != std::string::npos);
        assert(bob_before.find("alice") == std::string::npos);
    }
    std::string alice_after;
    {
        OwnedWorkLedger ledger(dir, disk);
        assert(ledger.ended_list("bob") == bob_before);
        const auto receipt = ledger.release_ended("alice", "ended-work-7");
        assert(receipt.find("alice first") < receipt.find("alice second"));
        assert(receipt.find("alice second") != std::string::npos);
        assert(receipt.find("bob private") == std::string::npos);
        assert(receipt.find("alice pending") == std::string::npos);
        alice_after = ledger.ended_list("alice");
        assert(alice_after.find("alice pending") != std::string::npos);
        assert(alice_after.find("ended-work-7") == std::string::npos);
        assert(ledger.ended_list("bob") == bob_before);
    }
    {
        OwnedWorkLedger ledger(dir, disk);
        assert(ledger.ended_list("alice") == alice_after);
        assert(ledger.ended_list("bob") == bob_before);
        const auto receipt = ledger.release_ended("bob", "ended-work-7");
        assert(receipt.find("bob private") != std::string::npos);
        assert(ledger.ended_list("bob").empty());
    }
    OwnedWorkLedger restored(dir, disk);
    assert(restored.ended_list("alice") == alice_after);
    assert(restored.ended_list("bob").empty());
}
