#include "server/client_promotion.h"
#include "sync/template_receipt.h"

#include <memory>
#include "pr/json.h"

namespace nexus::server {
namespace {

using Document = std::unique_ptr<PrJson, decltype(&prJsonDestroy)>;

// Take only the versioned preferences from a successful window export. Nothing from the request is a
// configuration, and neither the settings nor the template's bookkeeping belong in the tool receipt.
bool decode(const std::string& answer, std::string* config) {
    Document doc(prJsonCreate(), prJsonDestroy);
    if (!doc || !prJsonParse(doc.get(), {answer.data(), answer.size()}, nullptr) ||
        prJsonKind(doc.get(), 0) != PrJsonKind_Object ||
        prJsonKind(doc.get(), prJsonMember(doc.get(), 0, {"ok", 2})) != PrJsonKind_True)
        return false;
    if (!config) return true;
    const auto item = prJsonMember(doc.get(), 0, {"config", 6});
    if (prJsonKind(doc.get(), item) != PrJsonKind_Object || prJsonCount(doc.get(), item) != 2 ||
        prJsonKind(doc.get(), prJsonMember(doc.get(), item, {"version", 7})) != PrJsonKind_Number ||
        prJsonNumber(doc.get(), prJsonMember(doc.get(), item, {"version", 7}), 0) != 1 ||
        prJsonKind(doc.get(), prJsonMember(doc.get(), item, {"settings", 8})) != PrJsonKind_Object)
        return false;
    std::unique_ptr<PrJsonWriter, decltype(&prJsonWriterDestroy)> writer(prJsonWriterCreate(), prJsonWriterDestroy);
    if (!writer) return false;
    prJsonWriterValue(writer.get(), doc.get(), item);
    const auto text = prJsonWriterText(writer.get());
    if (!text.size) return false;
    config->assign(text.data, text.size);
    return true;
}

constexpr auto kUnconfirmed = "Published the client template. The source window did not confirm its revision. "
                              "It may receive this update on reconnect.";

} // namespace

ClientPromotion::Step ClientPromotion::start(const std::string& who, const std::string& key, const std::string& value) {
    if (phase_ != Phase::Idle) return {{}, {}, "This promotion was already started."};
    if (who.find_first_not_of(" \r\n\t") == std::string::npos || !key.empty() || !value.empty())
        return {{}, {}, "Promoting a window's preferences needs who and takes no key or value."};
    phase_ = Phase::Export;
    return {R"({"verb":"export"})", {}, {}};
}

ClientPromotion::Step ClientPromotion::reply(const std::string& answer, const Publish& publish) {
    const auto before = phase_;
    phase_ = Phase::Done;
    if (before == Phase::Remember) {
        if (!decode(answer, nullptr)) return {{}, kUnconfirmed, {}};
        return {{}, "Published this window's preferences. Other windows take the template on their next connection.", {}};
    }
    if (before != Phase::Export) return {{}, {}, "No outstanding promotion."};
    std::string config;
    if (!decode(answer, &config)) return {{}, {}, "The source window did not export valid preferences."};
    std::string stamp;
    std::string why;
    if (!publish(config, stamp, why)) return {{}, {}, "Could not confirm publication of the client template. " + why};
    if (stamp.empty()) return {{}, kUnconfirmed, {}};
    phase_ = Phase::Remember;
    return {sync::templateReceipt(stamp), {}, {}};
}

ClientPromotion::Step ClientPromotion::lost() {
    const bool published = phase_ == Phase::Remember;
    phase_ = Phase::Done;
    if (published) return {{}, kUnconfirmed, {}};
    return {{}, {}, "The source window did not answer. No template was published."};
}

} // namespace nexus::server
