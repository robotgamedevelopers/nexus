#include "app/engine/tab_start.h"
#include "app/wall/kept_out.h"

#include "app/drivers/rooms.h"

#include <algorithm>

namespace nexus::app::engine {

std::string home_key(drivers::Harness harness, const std::string& ai) {
    return std::string(drivers::harness_name(harness)) + "/" + ai;
}

bool login_in_home(drivers::Harness harness) {
    return harness != drivers::Harness::Claude && harness != drivers::Harness::Mock;
}

std::string home_of_account(const std::string& state_dir, const LaunchRoster& roster, drivers::Harness harness,
                            const std::string& ai, const std::string& account) {
    if (!login_in_home(harness)) return drivers::harness_home(state_dir, harness, ai);
    const auto key = home_key(harness, ai);
    const auto first = roster.home_account.find(key);
    // One whose account could not be confirmed is started by nobody (below), and is not left for another meanwhile.
    const bool own = roster.unconfirmed_homes.count(key) != 0 || account.empty() || (first != roster.home_account.end() && first->second == account);
    return drivers::harness_home(state_dir, harness, ai, own ? std::string() : account);
}

std::string tab_start_refusal(const LaunchRoster& roster, const drivers::SessionConfig& tab) {
    if (tab.harness == drivers::Harness::Mock) return {};
    // Before all else: a mistake in ais.json that only the person mends (the wall asks the same of every run, with the
    // temporary directories it knows).
    const auto found = roster.ais.find(tab.ai_name);
    if (std::string why = wall::kept_out_refusal(
            tab.keep_out, {{"project directory", tab.project_dir}, {"memory directory", tab.memory_dir}, {"account's home", tab.account_home},
                           {"cairns directory", found == roster.ais.end() ? std::string() : found->second.settings.cairns_dir}});
        !why.empty()) {
        return why;
    }
    if (found == roster.ais.end()) {
        if (!roster.incomplete) return {};
        return "Session " + tab.session_id + " is " + tab.ai_name + "'s, and what ais.json says of " + tab.ai_name +
               " cannot be used, so the prompt was not sent. Mend it and restart nexus.";
    }
    const LaunchRoster::Ai& ai = found->second;
    const std::string session = "Session " + tab.session_id;
    const std::string harness(drivers::harness_name(tab.harness));

    if (roster.incomplete && !tab.instance.empty()) {
        const migration::V1Instance* own = instance_of(ai.settings, tab.instance);
        if (own == nullptr || own->name != tab.instance) {
            return session + " belongs to " + tab.ai_name + "'s instance " + tab.instance + ", which ais.json does not name, and "
                   "ais.json has a mistake in it, so the prompt was not sent. Mend it and restart nexus.";
        }
    }
    if (const migration::V1Instance* in = instance_of(ai.settings, tab.instance);
        in != nullptr && !same_machine(in->machine, roster.machine, roster.host_name)) {
        return session + " belongs to " + tab.ai_name + "'s instance " + in->name + ", on the machine " + in->machine +
               ", and this server runs on " +
               (roster.machine.empty() ? std::string("a machine with no name") : roster.machine) +
               "; nexus-server does not yet start a driver on another machine, so the prompt was not sent. Make a "
               "session of an instance of " + tab.ai_name + " on this machine, or add one in ais.json.";
    }
    if (tab.account.empty()) {
        return session + " with " + tab.ai_name + " runs on no account, and " + tab.ai_name +
               "'s driver needs one, so the prompt was not sent. Link an account to " + tab.ai_name +
               " in ais.json (its \"accounts\", and its \"default\"), then set this session to it.";
    }
    if (std::find(ai.accounts.begin(), ai.accounts.end(), tab.account) == ai.accounts.end()) {
        return session + " runs on the account " + tab.account + ", which is no longer one of " + tab.ai_name +
               "'s accounts, so the prompt was not sent. Link it to " + tab.ai_name + " in ais.json again, or set the "
               "session to another of " + tab.ai_name + "'s accounts.";
    }
    const auto provider = roster.provider_of.find(tab.account);
    if (provider == roster.provider_of.end() || provider->second != harness) {
        return session + " runs on the account " + tab.account + ", whose provider is " +
               (provider == roster.provider_of.end() ? std::string("not known") : provider->second) + ", but the session's "
               "driver is " + harness + "'s, so the prompt was not sent. Set the session to one of " + tab.ai_name + "'s " +
               harness + " accounts.";
    }
    if (!roster.programs.empty() && roster.programs.count(harness) == 0) {
        return session + "'s driver is " + harness + "'s, and driver-launch.json names no program for it, so the prompt "
               "was not sent. Add " + harness + "'s program there.";
    }
    if (login_in_home(tab.harness)) {
        const auto key = home_key(tab.harness, tab.ai_name);
        if (roster.unconfirmed_homes.count(key)) {
            return session + " has a " + harness + " home whose account could not be confirmed from the incomplete "
                   "roster, so the prompt was not sent.";
        }
        // Whoever set the home: a driver never works on another account's login (home_of_account).
        const std::string own = home_of_account(roster.state_dir, roster, tab.harness, tab.ai_name, tab.account);
        const bool servers = tab.account_home.rfind(roster.state_dir + "/harness/", 0) == 0 ||
                             tab.account_home.rfind(roster.state_dir + "/harness-accounts/", 0) == 0;
        // The AI's first home, while no record says whose it is, is for the account that starts there (fill_launch_roster).
        const bool unclaimed = roster.home_account.count(key) == 0 &&
                               tab.account_home == drivers::harness_home(roster.state_dir, tab.harness, tab.ai_name);
        if (!roster.state_dir.empty() && servers && !unclaimed && tab.account_home != own) {
            return session + " runs on the account " + tab.account + ", and its " + harness + " home is another account's, so the "
                   "prompt was not sent.";
        }
    }
    return {};
}

}  // namespace nexus::app::engine
