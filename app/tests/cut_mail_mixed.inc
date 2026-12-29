// One small trace per boundary case. Only fixture tokens and numeric receipt
// references cross into TLC. Preserve duplicates and real write boundaries.
using MixedIds = std::vector<unsigned>;

MixedIds mixed_tokens(std::string_view text) {
    std::vector<std::pair<std::size_t, unsigned>> found;
    for (unsigned id = 0; id <= 3; ++id) {
        const std::string marker = id ? "MIX" + std::to_string(id) + "END"
                                      : "The session was interrupted. Please continue";
        for (auto pos = text.find(marker); pos != text.npos; pos = text.find(marker, pos + marker.size()))
            found.emplace_back(pos, id);
    }
    std::sort(found.begin(), found.end());
    MixedIds ids;
    for (const auto& item : found) ids.push_back(item.second);
    return ids;
}

template<class Range, class F>
std::string mixed_sequence(const Range& range, F item) {
    std::string seq = "<<";
    for (const auto& x : range) {
        if (seq.size() > 2) seq += ", ";
        seq += item(x);
    }
    return seq + ">>";
}

template<class Range>
std::string mixed_numbers(const Range& xs) {
    return mixed_sequence(xs, [](auto n) { return std::to_string(n); });
}

std::string mixed_snapshot(World& w, bool reverse = false) {
    const auto state = w.bus->snapshot();
    const auto* s = w.mgr->session(w.sid);
    std::map<unsigned, const bus::BusMessage*> rows;
    for (const auto& m : state.messages) {
        const auto tokens = mixed_tokens(m.body);
        if (tokens.empty()) continue;
        if (tokens.size() != 1 || !rows.emplace(tokens[0], &m).second) return {};
    }
    const auto frames = w.extra ? w.muse_inputs.size() : w.mock_writes.size();
    if (w.wire_sizes.size() != w.prompts.size() || frames != w.prompts.size()) return {};
    std::size_t write = 0;
    std::ostringstream out;
    out << "[rows |-> " << mixed_sequence(rows, [](const auto& row) {
        const auto& m = *row.second;
        const auto owner = !m.from_timer ? "mail" : m.from_ai == m.to_ai ? "self" : "external";
        std::ostringstream r;
        r << "[token |-> " << row.first << ", serial |-> " << m.seq << ", owner |-> \"" << owner
          << "\", stage |-> " << static_cast<unsigned>(m.stage) << ", attempt |-> " << m.attempt
          << ", marked |-> " << tb(m.given_again) << ", bytes |-> " << m.body.size() << "]";
        return r.str();
    }) << ", writes |-> " << mixed_sequence(w.prompts, [&](const auto& prompt) {
        auto tokens = mixed_tokens(prompt);
        if (reverse) std::reverse(tokens.begin(), tokens.end());
        const auto index = write++;
        std::string wire;
        if (w.extra) {
            wire = ", inputIds |-> " + mixed_numbers(w.muse_inputs[index]);
        } else {
            const auto& frame = w.mock_writes[index];
            wire = std::string(", steer |-> ") + tb(frame.steer) + ", turn |-> " + std::to_string(frame.turn) +
                   ", active |-> " + std::to_string(frame.active);
        }
        return "[ids |-> " + mixed_numbers(tokens) + ", bytes |-> " + std::to_string(w.wire_sizes[index]) +
               wire + ", marked |-> " + tb(prompt.find("this message is given to you again") != prompt.npos) + "]";
    }) << ", turn |-> " << s->open_turn << ", opening |-> " << s->opening_give
       << ", unwritten |-> " << mixed_numbers(s->unwritten_turn_gives)
       << ", queue |-> " << mixed_sequence(s->queue, [](const auto& q) {
            return "[ids |-> " + mixed_numbers(mixed_tokens(q.text)) + ", attempt |-> " + std::to_string(q.give) +
                   ", rank |-> " + std::to_string(q.replay_order) + "]";
       }) << "]";
    return out.str();
}

void mixed_checkpoint(World& w) { w.checkpoint = mixed_snapshot(w); }

#include "cut_mail_mixed_muse.inc"
#include "cut_mail_mixed_partial.inc"
#include "cut_mail_mixed_size.inc"
#include "cut_mail_mixed_steer.inc"

int mixed_trace(std::uint64_t seed, const char* path, std::string_view fault) {
    World w;
    w.trace_mixed = true;
    const bool ok = seed <= 8102 ? mixed_muse(w, seed == 8102)
                    : seed == 8103 || seed == 8107 ? mixed_size(w, seed == 8103)
                    : seed == 8106 ? mixed_partial(w) : mixed_steer(w, seed == 8105);
    if (!ok || w.observations.empty()) {
        std::fprintf(stderr, "cut_mail_walk: fixture %llu failed before trace export\n", static_cast<unsigned long long>(seed));
        return 1;
    }
    // Negative controls perturb only an observation. The same C++ path ran.
    if (fault == "--faulty-mixedowner") w.observations.front().request.includes_self_wake = false;
    else if (fault == "--faulty-mixedsize") w.observations.front().outcome.split = bus::WakeDeliveryOutcome::Split::None;
    else if (fault == "--faulty-mixedretry" && w.observations.size() >= 3)
        w.observations[2].request.expected_attempt = w.observations[1].request.expected_attempt;
    else if (fault == "--faulty-mixedwire" && w.mock_writes.size() == 2)
        w.mock_writes.front().steer = false;
    else if (fault == "--faulty-mixedturn" && w.mock_writes.size() == 2)
        ++w.mock_writes.back().turn;
    else if (fault == "--faulty-mixedactive" && w.mock_writes.size() == 2)
        ++w.mock_writes.back().active;  // wire turns still increase, but disagree with the session
    else if (fault == "--faulty-mixedinput" && w.muse_inputs.size() == 1)
        std::reverse(w.muse_inputs.front().begin(), w.muse_inputs.front().end());
    else if (!fault.empty() && fault != "--faulty-mixedorder") return 2;

    const auto final = mixed_snapshot(w, fault == "--faulty-mixedorder");
    if (final.empty()) return 1;
    const auto state = w.bus->snapshot();
    std::ofstream out(path);
    out << "---------------- MODULE AppCutMailMixedData ----------------\n"
        << "Scenario == " << seed << "\n"
        << "Checkpoint == " << (w.checkpoint.empty() ? "FALSE" : w.checkpoint) << "\n"
        << "Parked == " << (w.parked.empty() ? "FALSE" : w.parked) << "\n"
        << "Observed == " << final << "\n"
        << "Attempts == " << mixed_sequence(w.observations, [&](const MixedObservation& obs) {
        const auto& req = obs.request;
        using Outcome = bus::WakeDeliveryOutcome;
        const auto split = obs.outcome.split;
        std::ostringstream r;
        r << "[ids |-> " << mixed_sequence(req.message_ids, [&](const auto& id) {
            for (const auto& m : state.messages) {
                if (m.id != id) continue;
                const auto tokens = mixed_tokens(m.body);
                if (tokens.size() == 1) return std::to_string(tokens.front());
            }
            return std::string("99");
        }) << ", rendered |-> " << mixed_numbers(mixed_tokens(req.prompt)) << ", bytes |-> " << req.prompt.size()
           << ", attempt |-> " << req.expected_attempt << ", rank |-> " << req.replay_order
           << ", fresh |-> " << tb(req.new_mail) << ", steer |-> " << tb(req.is_turn_open_steer)
           << ", peer |-> " << tb(req.peer_mail) << ", own |-> " << tb(req.includes_self_wake)
           << ", accepted |-> " << tb(obs.outcome.kind == Outcome::Kind::AcceptedInTurn)
           << ", busy |-> " << tb(obs.outcome.kind == Outcome::Kind::BusyRetryLater)
           << ", emitted |-> " << (obs.after - obs.before)
           << ", split |-> \"" << (split == Outcome::Split::Oldest ? "oldest" :
                                    split == Outcome::Split::BeforeOwnerChange ? "owner" : "none") << "\"]";
        return r.str();
    }) << "\n===========================================================\n";
    out.close();
    if (!out) return 1;
    std::printf("cut_mail_walk: records %zu\n", w.observations.size());
    return 0;
}
