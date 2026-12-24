// nexus application: the broker's PqTlsTransport over the outbound client, and the async job that runs a call off the
// engine's loop (outbound.h).
#include <memory>

#include "app/outbound/outbound.h"

namespace nexus::app::outbound {

bool OutboundTlsTransport::check_pq_tls(const std::string& host, std::uint16_t port, PqTlsSessionInfo& out_tls,
                                        std::string& out_error) {
    out_tls = PqTlsSessionInfo{};
    const ProbeResult probe = client_.probe(host, port, timeout_ms_, cancel_);
    out_tls = probe.tls;
    if (!probe.error.empty()) {
        out_error = probe.error;
        return false;
    }
    return true;
}

broker::HttpResponse OutboundTlsTransport::http_request(const broker::HttpRequest& req) {
    HttpsCall call;
    call.method = req.method;
    call.url = req.url;
    call.headers = req.headers;
    call.body = req.body;
    call.timeout_ms = timeout_ms_;
    call.max_response_bytes = max_response_bytes_;
    HttpsAnswer answer = client_.call(call, cancel_);
    broker::HttpResponse out;
    out.tls = answer.tls;
    if (answer.outcome != Outcome::ok) {
        out.error = answer.error.rfind("PQ-TLS refused", 0) == 0
                        ? answer.error
                        : std::string(outcome_name(answer.outcome)) + ": " + answer.error;
        return out;
    }
    if (req.on_handshake_verify) {
        std::string why;
        if (!req.on_handshake_verify(answer.tls, why)) {
            out.error = why.empty() ? "PQ-TLS refused: the handshake check failed" : why;
            return out;
        }
    }
    out.status_code = answer.status;
    out.headers = std::move(answer.headers);
    out.body = std::move(answer.body);
    return out;
}

bool OutboundTlsTransport::mail_session(const std::string&, const std::string&, std::uint16_t,
                                        const std::vector<std::string>&, PqTlsSessionInfo& out_tls,
                                        std::vector<std::string>& out_responses, std::string& out_error) {
    out_tls = PqTlsSessionInfo{};
    out_responses.clear();
    out_error = "mail over the outbound TLS client is not built yet (roadmap row 1.11, part 2)";
    return false;
}

engine::AsyncJobSpec make_https_job(std::shared_ptr<HttpsClient> client, HttpsCall call, JobOwner owner,
                                    std::uint64_t started_at_ms, std::function<void(HttpsAnswer)> on_answer) {
    auto shared_call = std::make_shared<const HttpsCall>(std::move(call));
    auto slot = std::make_shared<HttpsAnswer>();
    auto answer = std::make_shared<std::function<void(HttpsAnswer)>>(std::move(on_answer));
    const std::string tool = owner.tool_name;

    engine::AsyncJobSpec spec;
    spec.ai_name = std::move(owner.ai_name);
    spec.session_id = std::move(owner.session_id);
    spec.conn = owner.conn;
    spec.tool_name = std::move(owner.tool_name);
    spec.started_at_ms = started_at_ms;
    spec.deadline_ms = started_at_ms + shared_call->timeout_ms;
    spec.work = [client, shared_call, slot](const std::atomic<bool>& cancel) {
        *slot = client->call(*shared_call, cancel);
        return std::string("ok");
    };
    spec.holds_descriptor = true;  // its socket, for as long as it runs
    spec.on_reply = [slot, answer](std::string kind) {
        if (kind == "ok") {
            (*answer)(std::move(*slot));
            return;
        }
        HttpsAnswer ended;
        ended.outcome = kind.rfind("TIMEOUT", 0) == 0 ? Outcome::timed_out
                        : (kind.rfind("CANCELLED", 0) == 0 || kind.rfind("STOPPED", 0) == 0) ? Outcome::cancelled
                                                                                             : Outcome::failed;
        ended.error = std::move(kind);
        (*answer)(std::move(ended));
    };
    const std::uint64_t timeout_ms = shared_call->timeout_ms;
    spec.make_timeout_reply = [tool, timeout_ms]() {
        return "TIMEOUT: " + tool + " timed out after " + std::to_string(timeout_ms) + " ms";
    };
    spec.make_never_started_reply = [tool]() {
        return "TIMEOUT: " + tool + " waited its whole deadline for a free connection and never started: nothing was sent, "
               "so it is safe to call it again";
    };
    spec.make_cancel_reply = [tool]() { return "CANCELLED: " + tool + " was cancelled"; };
    spec.make_stop_reply = [tool]() { return "STOPPED: the AI stopped while " + tool + " ran"; };
    spec.make_error_reply = [tool](const std::string& err) { return "ERROR: " + tool + " failed: " + err; };
    return spec;
}

}  // namespace nexus::app::outbound
