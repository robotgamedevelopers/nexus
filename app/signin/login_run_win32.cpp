// A vendor's sign-in needs a terminal and a wall of the server's own systems, macOS and Linux: here none runs.
#include "login_run.h"

namespace nexus::app::signin {

LoginInbox::LoginInbox() = default;
LoginInbox::~LoginInbox() = default;
void LoginInbox::put(Item item) {
    const std::lock_guard<std::mutex> lock(mu_);
    items_.push_back(std::move(item));
}
void LoginInbox::code(SecretValue code) { put(Item{Item::Kind::Code, std::move(code), {}}); }
void LoginInbox::redirect(SignInTarget target, SecretValue query) {
    put(Item{Item::Kind::Redirect, std::move(query), std::move(target)});
}
void LoginInbox::stop() {
    const std::lock_guard<std::mutex> lock(mu_);
    stopped_ = true;
}
bool LoginInbox::stopped() const {
    const std::lock_guard<std::mutex> lock(mu_);
    return stopped_;
}
std::deque<LoginInbox::Item> LoginInbox::take() {
    std::deque<Item> out;
    const std::lock_guard<std::mutex> lock(mu_);
    out.swap(items_);
    return out;
}
LoginCommand::~LoginCommand() = default;
LoginEnd run_login(const LoginJob&) {
    return LoginEnd{LoginEnd::Kind::Ended, {}, {}, "no provider's sign-in runs on this system"};
}
std::string login_directory(const std::string& home) { return home; }
bool login_pending(const std::string&) { return false; }
void sweep_login(const std::string&, const std::string&, const std::string&) {}

}  // namespace nexus::app::signin
