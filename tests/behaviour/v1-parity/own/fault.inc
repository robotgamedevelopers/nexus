void check_fault() {
    using nexus::app::broker::OwnedWorkLedger;
    nexus::app::broker::house::Disk disk;
    std::map<std::string, std::string> files;
    bool fail = false;
    bool rejected = false;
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
                      const std::string& record, std::string* why) {
        if (fail) {
            rejected = true;
            if (why) *why = "injected append failure";
            return false;
        }
        auto& bytes = files[path];
        if (bytes.empty()) bytes = header + "\n";
        bytes += record;
        return true;
    };

    OwnedWorkLedger ledger("/test/house", disk);
    ledger.set_ended("ada", "3", 7, {"original"}, {"new evidence"}, 8);
    const auto before = ledger.ended_list("ada");
    assert(before.find("ended-work-7") != std::string::npos);
    assert(before.find("original") != std::string::npos);
    fail = true;
    const auto reply = ledger.release_ended("ada", "ended-work-7");
    assert(rejected);
    assert(reply.find("Released ") == std::string::npos);
    assert(ledger.ended_list("ada") == before);

    fail = false;
    OwnedWorkLedger restarted("/test/house", disk);
    assert(restarted.ended_list("ada") == before);
    const auto retry = restarted.release_ended("ada", "ended-work-7");
    assert(retry.find("Released ended-work-7") != std::string::npos);
    assert(restarted.ended_list("ada").find("ended-work-8") != std::string::npos);
}
