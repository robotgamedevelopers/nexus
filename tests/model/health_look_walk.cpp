// The looks off the server's loop (src/server/ai_health.h Looks) driven through a seeded walk: looks asked for, again
// while one is out, coming back or never, deadlines passing and the loop's passes; each step recorded for
// HealthLookTrace.tla, which checks it against HealthLook.tla. The host runs a look only when the walk says it comes
// back. No threads, no files; time is the walk's.
//
//   health_look_walk <seed> <steps> <out.tla> [--faulty-pile | --faulty-wait | --faulty-silent]
//
// Each --faulty walks the broken looks of that name (Looks::Fault): its trace must fail Matches.

#include "server/ai_health.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>
#include <random>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace nexus::server;
using health::Looks;

const std::vector<std::string> kPlaces = {"ada", "bo", "cy"};     // one directory each
constexpr Millis kDeadline = 100;

std::string setText(const std::set<std::string>& s) {
    std::string out = "{";
    for (const std::string& x : s) out += (out.size() > 1 ? ", \"" : "\"") + x + "\"";
    return out + "}";
}

// The looks out, by place, oldest first: run when the walk has one come back.
class Held final : public health::LookHost {
public:
    std::string place;      // whose the next one is
    std::map<std::string, std::vector<std::function<void()>>> out;
    bool run(std::function<void()> work, std::string*) override {
        out[place].push_back(std::move(work));
        return true;
    }
};

} // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: health_look_walk <seed> <steps> <out.tla> [--faulty-pile|-wait|-silent]\n");
        return 2;
    }
    std::mt19937 rng(static_cast<unsigned>(std::stoul(argv[1])));
    const int steps = std::stoi(argv[2]);
    std::ofstream file(argv[3]);
    Held host;
    Looks looks(host, kDeadline);
    for (int i = 4; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--faulty-pile")) looks.fault = Looks::Fault::Pile;
        else if (!std::strcmp(argv[i], "--faulty-wait")) looks.fault = Looks::Fault::Wait;
        else if (!std::strcmp(argv[i], "--faulty-silent")) looks.fault = Looks::Fault::Silent;
        else return 2;
    }
    Millis now = 1000;
    std::map<std::string, Millis> deadline;     // of each look waiting, as the code set it
    std::set<std::string> late, early, back;    // past it; refused and not yet told; come back and not collected
    std::uint64_t generation = 0;

    file << "---- MODULE HealthLookTraceData ----\nTracePlaces == " << setText({kPlaces.begin(), kPlaces.end()})
         << "\nTrace == <<\n";
    bool first = true;
    auto record = [&](const std::string& op, const std::string& place, const std::set<std::string>& places,
                      const Looks::Served& served) {
        std::map<std::string, std::string> answers;
        for (const Looks::Done& d : served.done) answers[d.ticket.ai] = d.timedOut ? "timeout" : "found";
        file << (first ? "" : ",\n") << "[op |-> \"" << op << "\", place |-> \"" << place << "\", places |-> "
             << setText(places) << ", back |-> " << setText({served.back.begin(), served.back.end()});
        first = false;
        auto field = [&](const char* name, auto value) {
            file << ", " << name << " |-> [";
            for (std::size_t i = 0; i < kPlaces.size(); ++i)
                file << (i ? ", " : "") << kPlaces[i] << " |-> " << value(kPlaces[i]);
            file << "]";
        };
        field("look", [&](const std::string& p) {
            const Looks::At at = looks.at(p, "/" + p);
            return std::string(at == Looks::At::None ? "\"none\"" : at == Looks::At::Waiting ? "\"waiting\"" : "\"stuck\"");
        });
        // A look that came back ran already, and counts until the serve that collects it.
        field("threads", [&](const std::string& p) {
            return std::to_string(host.out[p].size() + (back.contains(p) ? 1 : 0));
        });
        field("answer", [&](const std::string& p) {
            return "\"" + (answers.contains(p) ? answers[p] : std::string("no")) + "\"";
        });
        file << "]";
    };
    record("init", "", {}, {});
    for (int step = 0; step < steps; ++step) {
        const std::string p = kPlaces[rng() % kPlaces.size()];
        switch (rng() % 8) {
            case 0:
            case 1:
            case 2: {
                if (early.contains(p) || host.out[p].size() + (back.contains(p) ? 1 : 0) >= 2) break;
                const bool free = looks.at(p, "/" + p) == Looks::At::None;
                health::Subject s;
                s.name = p;
                s.cwd = "/" + p;
                host.place = p;
                looks.start(Ticket{p, ++generation}, s, [](health::Subject&) { return std::optional<Verdict>(); }, now);
                if (free) {
                    deadline[p] = now + kDeadline;
                } else {
                    early.insert(p);
                    deadline.erase(p);
                }
                late.erase(p);
                record("start", p, {}, {});
                break;
            }
            case 3:
            case 4: {
                if (host.out[p].empty() || back.contains(p)) break;
                const std::function<void()> work = std::move(host.out[p].front());
                host.out[p].erase(host.out[p].begin());
                work();
                back.insert(p);
                record("return", p, {}, {});
                break;
            }
            case 5: {       // time moves to p's deadline, and past any earlier one
                if (!deadline.contains(p) || late.contains(p)) break;
                now = deadline[p];
                std::set<std::string> passed;
                for (const auto& [q, at] : deadline)
                    if (at <= now && !late.contains(q)) passed.insert(q);
                late.insert(passed.begin(), passed.end());
                record("late", "", passed, {});
                break;
            }
            default: {
                const Looks::Served served = looks.serve(now);
                for (const Looks::Done& d : served.done) deadline.erase(d.ticket.ai);
                early.clear();
                back.clear();
                for (auto it = late.begin(); it != late.end();) it = deadline.contains(*it) ? std::next(it) : late.erase(it);
                record("serve", "", {}, served);
                break;
            }
        }
        now += rng() % 3 == 0 && deadline.empty() ? 7 : 0;
    }
    file << "\n>>\n====\n";
    return file.good() ? 0 : 1;
}
