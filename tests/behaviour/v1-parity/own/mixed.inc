void check_mixed() {
    using namespace nexus::app::broker;
    std::string journal;
    house::Disk disk;
    disk.read = [&](const std::string&, std::string* bytes) {
        *bytes = journal;
        return !journal.empty();
    };
    disk.list = [](const std::string&) { return std::vector<std::string>{}; };
    disk.append = [&](const std::string&, const std::string& header,
                      const std::string& line, std::string*) {
        if (journal.empty()) journal = header + "\n";
        journal += line;
        return true;
    };
    std::string id, why;
    {
        OwnedWorkLedger ledger("/test", disk);
        assert(ledger.declare("ada", "build", "+1h", "cancel", id, why, 1000, 3601000, true));
        assert(id == "own-1");
        ledger.set_ended("ada", "7", 1, {"worker finished"}, {}, 2);
        assert(ledger.declare("ada", "test", "+1h", "cancel", id, why, 2000, 3602000, true));
        assert(id == "own-2");
        assert(ledger.release("ada", id, why));
        assert(ledger.ended_list("ada").find("ended-work-1") != std::string::npos);
    }
    OwnedWorkLedger restarted("/test", disk);
    assert(restarted.ended_list("ada").find("worker finished") != std::string::npos);
    // The conversation may also supply its outstanding notice again after restart.
    restarted.set_ended("ada", "7", 1, {"worker finished"}, {}, 2);
    assert(restarted.release_ended("ada", "ended-work-1").find("worker finished") != std::string::npos);
    assert(restarted.ended_list("ada").empty());
    const auto active = restarted.list("ada");
    assert(active.size() == 1 && active.front().id == "own-1" && active.front().what == "build");
    assert(restarted.declare("ada", "deploy", "+1h", "cancel", id, why, 3000, 3603000, true));
    assert(id == "own-3");
}
