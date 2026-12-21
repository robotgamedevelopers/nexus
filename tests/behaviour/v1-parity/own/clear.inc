void check_clear() {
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
    {
        OwnedWorkLedger ledger(dir, disk);
        ledger.set_ended("alice", "chat", 1, {"original"}, {"deferred"}, 2);
        ledger.set_ended("alice", "chat", 2, {"replacement"}, {}, 3);
    }
    {
        OwnedWorkLedger ledger(dir, disk);
        const auto pending = ledger.ended_list("alice");
        assert(pending.find("ended-work-2") != std::string::npos);
        assert(pending.find("replacement") != std::string::npos);
        assert(pending.find("original") == std::string::npos);
        assert(pending.find("deferred") == std::string::npos);
        ledger.set_ended("alice", "chat", 2, {}, {}, 3);
        assert(ledger.ended_list("alice").empty());
    }
    OwnedWorkLedger reopened(dir, disk);
    assert(reopened.ended_list("alice").empty());
}
