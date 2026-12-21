void check_later() {
    using nexus::app::broker::OwnedWorkLedger;
    std::map<std::string, std::string> files;
    nexus::app::broker::house::Disk disk;
    disk.read = [&](const std::string& path, std::string* bytes) {
        auto it = files.find(path);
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

    const std::string original = "zsh (pid 4102): outcome unknown";
    const std::string update = "zsh (pid 4102): ended";
    std::string promoted;
    {
        OwnedWorkLedger ledger("/test/house", disk);
        ledger.set_ended("wren", "7", 12, {original, "sleep (pid 4110): finished"}, {update}, 15);
        const auto receipt = ledger.release_ended("wren", "ended-work-12");
        assert(receipt.find(original) != std::string::npos);
        assert(receipt.find(update) == std::string::npos);
        promoted = ledger.ended_list("wren");
        assert(promoted.find("notice ended-work-15, conversation 7:") != std::string::npos);
        assert(promoted.find(update) != std::string::npos);
        assert(promoted.find(original) == std::string::npos);
        assert(promoted.find("sleep") == std::string::npos);
    }
    {
        OwnedWorkLedger restarted("/test/house", disk);
        assert(restarted.ended_list("wren") == promoted);
        const auto receipt = restarted.release_ended("wren", "ended-work-15");
        assert(receipt.find(update) != std::string::npos);
    }
    OwnedWorkLedger reopened("/test/house", disk);
    assert(reopened.ended_list("wren").empty());
}
