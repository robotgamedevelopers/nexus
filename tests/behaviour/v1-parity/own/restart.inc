void check_restart() {
    using nexus::app::broker::OwnedWorkLedger;
    std::map<std::string, std::string> files;
    nexus::app::broker::house::Disk disk;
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
    const std::string line = "lint (pid 123): finished";
    std::string before;
    {
        OwnedWorkLedger ledger(dir, disk);
        ledger.set_ended("alice", "7", 12, {line}, {}, 13);
        before = ledger.ended_list("alice");
        assert(before.find("ended-work-12, conversation 7") != std::string::npos);
        assert(before.find(line) != std::string::npos);
    }
    {
        OwnedWorkLedger ledger(dir, disk);
        assert(ledger.ended_list("alice") == before);
        const auto reply = ledger.release_ended("alice", "ended-work-12");
        assert(reply.find("Released ended-work-12, conversation 7.") == 0);
        assert(reply.find(line) != std::string::npos);
        assert(ledger.ended_list("alice").empty());
    }
    OwnedWorkLedger restarted(dir, disk);
    assert(restarted.ended_list("alice").empty());
    assert(restarted.release_ended("alice", "ended-work-12") ==
           "No notice ended-work-12 of yours waits. nexus_own list shows what does.");
}
