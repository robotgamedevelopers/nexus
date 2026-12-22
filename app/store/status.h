#pragma once

#include <string>
#include <utility>

namespace nexus::app::store {

// Result of an Engine Layer A2 store call.
//   Ok        succeeded; on commit, the transaction batch is durable on disk.
//   Refused   precondition/validation/schema/policy refusal; disk and store state unchanged.
//   NotFound  missing file or path (used internally by Fs and point-in-time lookups).
//   Failed    disk I/O failure or unrecoverable mid-log/snapshot corruption; fails loudly with cause & recovery.
//   Busy      another live writer holds the exclusive OS directory/file lock.
//   Conflict  optimistic version check (expect_version / put_if_version / erase_if_version) did not match.
//   Uncertain a commit failed after its batch reached the log (the final directory sync, or the trim of an unsynced
//             tail, failed): the batch may or may not be durable. Like Failed, the store refuses every later write
//             until it is reopened; the reopen's recovery decides the outcome. Never treat it as "nothing written".
class [[nodiscard]] Status {
public:
    enum class Code { Ok, Refused, NotFound, Failed, Busy, Conflict, Uncertain };

    Status() = default;
    static Status ok() { return Status(); }
    static Status refused(std::string why) { return Status(Code::Refused, std::move(why)); }
    static Status not_found(std::string why) { return Status(Code::NotFound, std::move(why)); }
    static Status failed(std::string why) { return Status(Code::Failed, std::move(why)); }
    static Status busy(std::string why) { return Status(Code::Busy, std::move(why)); }
    static Status conflict(std::string why) { return Status(Code::Conflict, std::move(why)); }
    static Status uncertain(std::string why) { return Status(Code::Uncertain, std::move(why)); }

    bool is_ok() const { return code_ == Code::Ok; }
    Code code() const { return code_; }
    const std::string& message() const { return message_; }

private:
    Status(Code code, std::string message) : code_(code), message_(std::move(message)) {}
    Code code_ = Code::Ok;
    std::string message_;
};

inline const char* code_name(Status::Code code) {
    switch (code) {
    case Status::Code::Ok:
        return "ok";
    case Status::Code::Refused:
        return "refused";
    case Status::Code::NotFound:
        return "not_found";
    case Status::Code::Failed:
        return "failed";
    case Status::Code::Busy:
        return "busy";
    case Status::Code::Conflict:
        return "conflict";
    case Status::Code::Uncertain:
        return "uncertain";
    }
    return "unknown";
}

} // namespace nexus::app::store
