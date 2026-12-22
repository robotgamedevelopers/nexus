#pragma once

#include "app/broker/own_tool.h"
#include "jobs/jobs.h"

#include <functional>

namespace nexus::app::broker {

// JSON adapter over jobs::answer_own. Holds no bus and no engine type, so a unit test can
// build it with a manual clock and no sockets.
class JobsOwnPort final : public OwnPort {
public:
    JobsOwnPort(jobs::OwnedLedger& ledger, jobs::EndedNoticeBoard& notices,
                std::function<jobs::OwnLedgerFacts(const CallerContext&)> facts = {});
    BrokerInfraResult call(const CallerContext& caller, const JsonValue& args) override;

private:
    jobs::OwnedLedger& ledger_;
    jobs::EndedNoticeBoard& notices_;
    std::function<jobs::OwnLedgerFacts(const CallerContext&)> facts_;
};

}  // namespace nexus::app::broker
