#include "protocol.h"

#include <algorithm>
#include <cmath>

namespace nexus::app::drivers::proto {

namespace {

std::string billing_str(Billing b) {
    switch (b) {
        case Billing::Subscription: return "subscription";
        case Billing::ApiKey: return "api-key";
        case Billing::None: return "none";
    }
    return "none";
}

Billing parse_billing(std::string_view s) {
    if (s == "subscription") return Billing::Subscription;
    if (s == "api-key") return Billing::ApiKey;
    return Billing::None;
}

std::string outcome_str(Outcome o) {
    switch (o) {
        case Outcome::Ok: return "ok";
        case Outcome::Stopped: return "stopped";
        case Outcome::Error: return "error";
    }
    return "error";
}

Outcome parse_outcome(std::string_view s) {
    if (s == "ok") return Outcome::Ok;
    if (s == "stopped") return Outcome::Stopped;
    return Outcome::Error;
}

std::string error_code_str(ErrorCode c) {
    switch (c) {
        case ErrorCode::Protocol: return "protocol";
        case ErrorCode::NoCredential: return "no-credential";
        case ErrorCode::SessionNotFound: return "session-not-found";
        case ErrorCode::Harness: return "harness";
        case ErrorCode::UsageLimit: return "usage-limit";
        case ErrorCode::ModelLimit: return "model-limit";
        case ErrorCode::RateLimit: return "rate-limit";
        case ErrorCode::Unreachable: return "unreachable";
        case ErrorCode::AccountVerification: return "account-verification";
        case ErrorCode::Other: return "other";
    }
    return "other";
}

ErrorCode parse_error_code(std::string_view s) {
    if (s == "protocol") return ErrorCode::Protocol;
    if (s == "no-credential") return ErrorCode::NoCredential;
    if (s == "session-not-found") return ErrorCode::SessionNotFound;
    if (s == "harness") return ErrorCode::Harness;
    if (s == "usage-limit") return ErrorCode::UsageLimit;
    if (s == "model-limit") return ErrorCode::ModelLimit;
    if (s == "rate-limit") return ErrorCode::RateLimit;
    if (s == "unreachable") return ErrorCode::Unreachable;
    if (s == "account-verification") return ErrorCode::AccountVerification;
    return ErrorCode::Other;
}

JsonValue::Array to_str_array(const std::vector<std::string>& items) {
    JsonValue::Array arr;
    arr.reserve(items.size());
    for (const auto& s : items) arr.emplace_back(s);
    return arr;
}

JsonValue::Array to_u64_array(const std::vector<std::uint64_t>& items) {
    JsonValue::Array arr;
    arr.reserve(items.size());
    for (std::uint64_t n : items) arr.emplace_back(n);
    return arr;
}

std::vector<std::string> parse_str_array(const JsonValue* v) {
    std::vector<std::string> out;
    if (!v) return out;
    const auto* arr = v->as_array();
    if (!arr) return out;
    for (const auto& item : *arr) {
        if (const auto* s = item.as_string()) out.push_back(*s);
    }
    return out;
}

std::vector<std::uint64_t> parse_u64_array(const JsonValue* v) {
    std::vector<std::uint64_t> out;
    if (!v) return out;
    const auto* arr = v->as_array();
    if (!arr) return out;
    for (const auto& item : *arr) {
        if (auto n = item.as_u64()) out.push_back(*n);
    }
    return out;
}

JsonValue::Object usage_to_obj(const Usage& u) {
    JsonValue::Object o;
    if (u.input) o["input"] = JsonValue(*u.input);
    if (u.output) o["output"] = JsonValue(*u.output);
    if (u.cache_read) o["cacheRead"] = JsonValue(*u.cache_read);
    if (u.cache_write) o["cacheWrite"] = JsonValue(*u.cache_write);
    if (u.context_used) o["contextUsed"] = JsonValue(*u.context_used);
    if (u.context_window) o["contextWindow"] = JsonValue(*u.context_window);
    return o;
}

Usage usage_from_obj(const JsonValue& v) {
    Usage u;
    u.input = v.get_u64("input");
    u.output = v.get_u64("output");
    u.cache_read = v.get_u64("cacheRead");
    u.cache_write = v.get_u64("cacheWrite");
    u.context_used = v.get_u64("contextUsed");
    u.context_window = v.get_u64("contextWindow");
    return u;
}

} // namespace

namespace {

std::string sanitize_bounded_line(std::string_view raw, std::size_t max_bytes) {
    std::string out;
    out.reserve(std::min(raw.size(), max_bytes));
    for (unsigned char c : raw) {
        if (out.size() >= max_bytes) break;
        if (c == '\r' || c == '\n' || c < 0x20u || c == 0x7Fu) {
            out.push_back(' ');
        } else {
            out.push_back(static_cast<char>(c));
        }
    }
    return out;
}

bool has_line_breaker(std::string_view s) {
    for (unsigned char c : s) {
        if (c == '\r' || c == '\n' || c < 0x20u || c == 0x7Fu) return true;
    }
    return false;
}

} // namespace

std::string sanitize_child_label(std::string_view raw) {
    return sanitize_bounded_line(raw, kMaxChildLabel);
}

std::string sanitize_child_model(std::string_view raw) {
    return sanitize_bounded_line(raw, kMaxChildModel);
}

std::string encode_server_message(const ServerMessage& msg) {
    JsonValue::Object o;
    if (const auto* s = std::get_if<Send>(&msg)) {
        o["kind"] = "send";
        o["turn"] = JsonValue(s->turn);
        o["prompt"] = s->prompt;
        if (s->wake) o["wake"] = true;
        if (s->goal_command) o["goalCommand"] = true;
        if (s->peer) o["peer"] = true;
    } else if (const auto* st = std::get_if<Stop>(&msg)) {
        o["kind"] = "stop";
        o["turn"] = JsonValue(st->turn);
    } else if (const auto* cfg = std::get_if<Settings>(&msg)) {
        o["kind"] = "settings";
        if (!cfg->model.empty()) o["model"] = cfg->model;
        if (!cfg->effort.empty()) o["effort"] = cfg->effort;
    } else if (const auto* si = std::get_if<ServerInfo>(&msg)) {
        o["kind"] = "server";
        o["features"] = JsonValue(to_str_array(si->features));
        if (!si->source.empty()) o["source"] = si->source;
        if (!si->build.empty()) o["build"] = si->build;
        if (!si->version.empty()) o["version"] = si->version;
        if (!si->cairn_store.empty()) o["cairnStore"] = si->cairn_store;
        if (!si->cairn_session.empty()) o["cairnSession"] = si->cairn_session;
        if (!si->cairn_previous.empty()) o["cairnPrevious"] = si->cairn_previous;
    } else if (const auto* sa = std::get_if<SecretAnswer>(&msg)) {
        o["kind"] = "secret-answer";
        o["ask"] = JsonValue(sa->ask);
        o["stored"] = sa->stored;
        if (!sa->reason.empty()) o["reason"] = sa->reason;
    } else if (const auto* sr = std::get_if<Steer>(&msg)) {
        o["kind"] = "steer";
        o["turn"] = JsonValue(sr->turn);
        o["id"] = JsonValue(sr->id);
        o["text"] = sr->text;
        if (sr->goal_command) o["goalCommand"] = true;
        o["person"] = sr->person;
    } else if (const auto* fu = std::get_if<FollowUp>(&msg)) {
        o["kind"] = "follow-up";
        o["turn"] = JsonValue(fu->turn);
        o["id"] = JsonValue(fu->id);
        o["text"] = fu->text;
    } else if (const auto* br = std::get_if<BusResult>(&msg)) {
        o["kind"] = "bus-result";
        o["nonce"] = br->nonce;
        if (!br->receipt.empty()) o["receipt"] = br->receipt;
        if (!br->error.empty()) o["error"] = br->error;
    } else if (const auto* un = std::get_if<Unknown>(&msg)) {
        o["kind"] = un->kind;
    }
    return JsonValue(std::move(o)).dump();
}

std::string encode_driver_message(const DriverMessage& msg) {
    JsonValue::Object o;
    if (const auto* h = std::get_if<Hello>(&msg)) {
        o["kind"] = "hello";
        o["protocol"] = JsonValue(static_cast<std::int64_t>(h->protocol));
        o["harness"] = h->harness;
        if (!h->features.empty()) o["features"] = JsonValue(to_str_array(h->features));
    } else if (const auto* cr = std::get_if<Credential>(&msg)) {
        o["kind"] = "credential";
        o["billing"] = billing_str(cr->billing);
        if (!cr->plan.empty()) o["plan"] = cr->plan;
    } else if (const auto* gl = std::get_if<Goal>(&msg)) {
        o["kind"] = "goal";
        o["state"] = gl->state;
        if (!gl->text.empty()) o["text"] = gl->text;
    } else if (const auto* hn = std::get_if<HarnessName>(&msg)) {
        o["kind"] = "name";
        o["text"] = hn->text;
    } else if (const auto* ses = std::get_if<Session>(&msg)) {
        o["kind"] = "session";
        o["id"] = ses->id;
    } else if (const auto* tx = std::get_if<Text>(&msg)) {
        o["kind"] = "text";
        o["turn"] = JsonValue(tx->turn);
        o["delta"] = tx->delta;
    } else if (const auto* te = std::get_if<TextEnd>(&msg)) {
        o["kind"] = "text-end";
        o["turn"] = JsonValue(te->turn);
    } else if (const auto* tl = std::get_if<Tool>(&msg)) {
        o["kind"] = "tool";
        o["turn"] = JsonValue(tl->turn);
        o["name"] = tl->name;
        o["summary"] = tl->summary;
    } else if (const auto* cp = std::get_if<Compaction>(&msg)) {
        o["kind"] = "compaction";
        o["phase"] = cp->start ? "start" : "end";
        if (!cp->start) o["ok"] = cp->ok;
    } else if (const auto* us = std::get_if<Usage>(&msg)) {
        o["kind"] = "usage";
        o["usage"] = JsonValue(usage_to_obj(*us));
    } else if (const auto* q = std::get_if<Quota>(&msg)) {
        o["kind"] = "quota";
        o["minutes"] = JsonValue(static_cast<std::uint64_t>(q->minutes));
        o["usedPercent"] = JsonValue(static_cast<std::uint64_t>(q->used_percent));
        if (!q->model.empty()) o["model"] = q->model;
        if (q->resets_at) o["resetsAt"] = JsonValue(*q->resets_at);
        if (q->has_fallback_credits) o["hasFallbackCredits"] = true;
    } else if (const auto* ca = std::get_if<ChildAgents>(&msg)) {
        o["kind"] = "child-agents";
        o["count"] = JsonValue(static_cast<std::uint64_t>(ca->count));
        if (!ca->labels.empty()) o["labels"] = JsonValue(to_str_array(ca->labels));
        if (!ca->models.empty()) o["models"] = JsonValue(to_str_array(ca->models));
        if (!ca->efforts.empty()) o["efforts"] = JsonValue(to_str_array(ca->efforts));
        if (ca->wake_required) o["wakeRequired"] = true;
    } else if (const auto* dn = std::get_if<Done>(&msg)) {
        o["kind"] = "done";
        o["turn"] = JsonValue(dn->turn);
        o["outcome"] = outcome_str(dn->outcome);
        if (dn->session_cost_usd) o["sessionCostUsd"] = JsonValue(*dn->session_cost_usd);
        if (dn->usage) o["usage"] = JsonValue(usage_to_obj(*dn->usage));
    } else if (const auto* er = std::get_if<Error>(&msg)) {
        o["kind"] = "error";
        o["cause"] = er->cause;
        o["fix"] = er->fix;
        o["code"] = error_code_str(er->code);
        if (er->turn) o["turn"] = JsonValue(*er->turn);
        if (er->resets_at) o["resetsAt"] = JsonValue(*er->resets_at);
        if (!er->check.empty()) o["check"] = er->check;
        if (!er->path.empty()) o["path"] = er->path;
        if (!er->errno_name.empty()) o["errno"] = er->errno_name;
        if (er->signal) o["signal"] = JsonValue(*er->signal);
        if (er->status) o["status"] = JsonValue(*er->status);
    } else if (const auto* ask = std::get_if<AskSecret>(&msg)) {
        o["kind"] = "ask-secret";
        o["ask"] = JsonValue(ask->ask);
        o["account"] = ask->account;
        o["what"] = ask->what;
        o["why"] = ask->why;
    } else if (const auto* qq = std::get_if<Queue>(&msg)) {
        o["kind"] = "queue";
        o["turn"] = JsonValue(qq->turn);
        o["steer"] = JsonValue(to_u64_array(qq->steer));
        o["followUp"] = JsonValue(to_u64_array(qq->follow_up));
    } else if (const auto* se = std::get_if<Settled>(&msg)) {
        o["kind"] = "settled";
        o["turn"] = JsonValue(se->turn);
        o["aborted"] = se->aborted;
    } else if (const auto* bq = std::get_if<BusQuery>(&msg)) {
        o["kind"] = "bus-query";
        o["turn"] = JsonValue(bq->turn);
        o["nonce"] = bq->nonce;
        o["action"] = bq->action;
        if (!bq->to.empty()) o["to"] = bq->to;
        if (!bq->text.empty()) o["text"] = bq->text;
        if (!bq->id.empty()) o["id"] = bq->id;
        if (!bq->name.empty()) o["name"] = bq->name;
        if (!bq->attach.empty()) o["attach"] = JsonValue(to_str_array(bq->attach));
    } else if (const auto* wk = std::get_if<Wake>(&msg)) {
        o["kind"] = "wake";
        o["prompt"] = wk->prompt;
    } else if (const auto* bs = std::get_if<Busy>(&msg)) {
        o["kind"] = "busy";
        o["busy"] = bs->busy;
    } else if (const auto* bd = std::get_if<BusSend>(&msg)) {
        o["kind"] = "bus-send";
        o["turn"] = JsonValue(bd->turn);
        o["nonce"] = bd->nonce;
        o["to"] = bd->to;
        o["subject"] = bd->subject;
        o["body"] = bd->body;
        if (!bd->reply_to.empty()) o["replyTo"] = bd->reply_to;
    } else if (const auto* mu = std::get_if<MeterUpdate>(&msg)) {
        o["kind"] = "meter";
        if (mu->context_used) o["contextUsed"] = JsonValue(*mu->context_used);
        if (mu->context_window) o["contextWindow"] = JsonValue(*mu->context_window);
        if (mu->usage) o["usage"] = JsonValue(usage_to_obj(*mu->usage));
        if (mu->cost_usd) o["costUsd"] = JsonValue(*mu->cost_usd);
        if (!mu->quota.empty()) {
            JsonValue::Array qarr;
            for (const auto& qi : mu->quota) {
                JsonValue::Object qo;
                qo["minutes"] = JsonValue(static_cast<std::uint64_t>(qi.minutes));
                qo["usedPercent"] = JsonValue(static_cast<std::uint64_t>(qi.used_percent));
                if (!qi.model.empty()) qo["model"] = qi.model;
                qarr.emplace_back(std::move(qo));
            }
            o["quota"] = JsonValue(std::move(qarr));
        }
    } else if (std::holds_alternative<Ready>(msg)) {
        o["kind"] = std::string(kReadyKind);
    } else if (const auto* un = std::get_if<Unknown>(&msg)) {
        o["kind"] = un->kind;
    }
    return JsonValue(std::move(o)).dump();
}

Status decode_server_message(std::string_view line, ServerMessage& out) {
    JsonValue doc;
    Status ps = parse_json(line, doc, kMaxLineBytes);
    if (!ps.is_ok()) return ps;
    if (!doc.is_object()) return Status::refused("protocol server message must be a JSON object");
    auto kind = doc.get_str("kind");
    if (!kind || kind->empty()) return Status::refused("protocol server message missing kind");
    if (*kind == "send") {
        auto turn = doc.get_u64("turn");
        auto prompt = doc.get_str("prompt");
        if (!turn || *turn == 0 || *turn > kMaxTurn || !prompt) {
            return Status::refused("invalid send message fields");
        }
        Send m;
        m.turn = *turn;
        m.prompt = *prompt;
        m.wake = doc.get_bool("wake").value_or(false);
        m.goal_command = doc.get_bool("goalCommand").value_or(false);
        m.peer = doc.get_bool("peer").value_or(false);
        out = std::move(m);
    } else if (*kind == "stop") {
        auto turn = doc.get_u64("turn");
        if (!turn || *turn == 0 || *turn > kMaxTurn) return Status::refused("invalid stop turn");
        out = Stop{*turn};
    } else if (*kind == "settings") {
        Settings s;
        s.model = doc.get_str("model").value_or("");
        s.effort = doc.get_str("effort").value_or("");
        if (s.model.empty() && s.effort.empty()) return Status::refused("empty settings message");
        out = std::move(s);
    } else if (*kind == "server") {
        ServerInfo si;
        si.features = parse_str_array(doc.get("features"));
        si.source = doc.get_str("source").value_or("");
        si.build = doc.get_str("build").value_or("");
        si.version = doc.get_str("version").value_or("");
        si.cairn_store = doc.get_str("cairnStore").value_or("");
        si.cairn_session = doc.get_str("cairnSession").value_or("");
        si.cairn_previous = doc.get_str("cairnPrevious").value_or("");
        out = std::move(si);
    } else if (*kind == "secret-answer") {
        auto ask = doc.get_u64("ask");
        auto stored = doc.get_bool("stored");
        if (!ask || !stored) return Status::refused("invalid secret-answer");
        out = SecretAnswer{*ask, *stored, doc.get_str("reason").value_or("")};
    } else if (*kind == "steer") {
        auto turn = doc.get_u64("turn");
        auto id = doc.get_u64("id");
        auto text = doc.get_str("text");
        if (!turn || *turn == 0 || !id || *id == 0 || !text) return Status::refused("invalid steer");
        out = Steer{*turn, *id, *text, doc.get_bool("goalCommand").value_or(false),
                    doc.get_bool("person").value_or(true)};
    } else if (*kind == "follow-up") {
        auto turn = doc.get_u64("turn");
        auto id = doc.get_u64("id");
        auto text = doc.get_str("text");
        if (!turn || *turn == 0 || !id || *id == 0 || !text) return Status::refused("invalid follow-up");
        out = FollowUp{*turn, *id, *text};
    } else if (*kind == "bus-result") {
        auto nonce = doc.get_str("nonce");
        if (!nonce) return Status::refused("invalid bus-result");
        out = BusResult{*nonce, doc.get_str("receipt").value_or(""), doc.get_str("error").value_or("")};
    } else {
        out = Unknown{*kind};
    }
    return Status::ok();
}

Status decode_driver_message(std::string_view line, DriverMessage& out) {
    JsonValue doc;
    Status ps = parse_json(line, doc, kMaxLineBytes);
    if (!ps.is_ok()) return ps;
    if (!doc.is_object()) return Status::refused("protocol driver message must be a JSON object");
    auto kind = doc.get_str("kind");
    if (!kind || kind->empty()) return Status::refused("protocol driver message missing kind");
    if (*kind == "hello") {
        auto p = doc.get_i64("protocol");
        auto h = doc.get_str("harness");
        if (!p || !h || h->empty()) return Status::refused("invalid hello");
        out = Hello{static_cast<int>(*p), *h, parse_str_array(doc.get("features"))};
    } else if (*kind == "credential") {
        out = Credential{parse_billing(doc.get_str("billing").value_or("none")), doc.get_str("plan").value_or("")};
    } else if (*kind == "session") {
        auto id = doc.get_str("id");
        if (!id || id->empty()) return Status::refused("invalid session message");
        out = Session{*id};
    } else if (*kind == "text") {
        auto turn = doc.get_u64("turn");
        auto delta = doc.get_str("delta");
        if (!turn || *turn == 0 || !delta) return Status::refused("invalid text message");
        out = Text{*turn, *delta};
    } else if (*kind == "text-end") {
        auto turn = doc.get_u64("turn");
        if (!turn || *turn == 0) return Status::refused("invalid text-end");
        out = TextEnd{*turn};
    } else if (*kind == "tool") {
        auto turn = doc.get_u64("turn");
        auto name = doc.get_str("name");
        if (!turn || *turn == 0 || !name) return Status::refused("invalid tool message");
        out = Tool{*turn, *name, doc.get_str("summary").value_or("")};
    } else if (*kind == "compaction") {
        const auto phase = doc.get_str("phase").value_or("");
        const auto ok = doc.get_bool("ok");
        if (phase != "start" && (phase != "end" || !ok)) return Status::refused("invalid compaction message");
        out = Compaction{phase == "start", ok.value_or(false)};
    } else if (*kind == "usage") {
        const JsonValue* u = doc.get("usage");
        if (!u || !u->is_object()) return Status::refused("invalid usage message");
        out = usage_from_obj(*u);
    } else if (*kind == "quota") {
        auto mins = doc.get_u64("minutes");
        auto pct = doc.get_u64("usedPercent");
        if (!mins || !pct) return Status::refused("invalid quota message");
        Quota q;
        q.minutes = static_cast<unsigned>(*mins);
        q.used_percent = static_cast<unsigned>(*pct);
        q.model = doc.get_str("model").value_or("");
        q.resets_at = doc.get_u64("resetsAt");
        q.has_fallback_credits = doc.get_bool("hasFallbackCredits").value_or(false);
        out = std::move(q);
    } else if (*kind == "child-agents") {
        auto cnt = doc.get_u64("count");
        if (!cnt) return Status::refused("invalid child-agents count");
        ChildAgents ca;
        ca.count = static_cast<std::uint32_t>(*cnt);
        for (const auto& lbl : parse_str_array(doc.get("labels"))) {
            if (ca.labels.size() >= kMaxChildLabels || ca.labels.size() >= ca.count) break;
            ca.labels.push_back(sanitize_child_label(lbl));
        }
        for (const auto& m : parse_str_array(doc.get("models"))) {
            if (ca.models.size() >= kMaxChildLabels || ca.models.size() >= ca.count) break;
            ca.models.push_back((has_line_breaker(m) || m.size() > kMaxChildModel) ? std::string() : m);
        }
        for (const auto& e : parse_str_array(doc.get("efforts"))) {
            if (ca.efforts.size() >= kMaxChildLabels || ca.efforts.size() >= ca.count) break;
            ca.efforts.push_back((has_line_breaker(e) || e.size() > kMaxChildModel) ? std::string() : e);
        }
        ca.wake_required = doc.get_bool("wakeRequired").value_or(false);
        out = std::move(ca);
    } else if (*kind == "done") {
        auto turn = doc.get_u64("turn");
        auto oc = doc.get_str("outcome");
        if (!turn || *turn == 0 || !oc) return Status::refused("invalid done message");
        Done dn;
        dn.turn = *turn;
        dn.outcome = parse_outcome(*oc);
        dn.session_cost_usd = doc.get_double("sessionCostUsd");
        if (const JsonValue* u = doc.get("usage"); u && u->is_object()) {
            dn.usage = usage_from_obj(*u);
        }
        out = std::move(dn);
    } else if (*kind == "error") {
        auto cause = doc.get_str("cause");
        if (!cause) return Status::refused("invalid error message");
        Error er;
        er.cause = *cause;
        er.fix = doc.get_str("fix").value_or("");
        er.turn = doc.get_u64("turn");
        er.code = parse_error_code(doc.get_str("code").value_or("other"));
        er.resets_at = doc.get_u64("resetsAt");
        er.check = doc.get_str("check").value_or("");
        er.path = doc.get_str("path").value_or("");
        er.errno_name = doc.get_str("errno").value_or("");
        er.signal = doc.get_u64("signal");
        er.status = doc.get_u64("status");
        out = std::move(er);
    } else if (*kind == "ask-secret") {
        auto ask = doc.get_u64("ask");
        auto acct = doc.get_str("account");
        auto what = doc.get_str("what");
        if (!ask || !acct || !what) return Status::refused("invalid ask-secret");
        out = AskSecret{*ask, *acct, *what, doc.get_str("why").value_or("")};
    } else if (*kind == "queue") {
        auto turn = doc.get_u64("turn");
        if (!turn || *turn == 0) return Status::refused("invalid queue message");
        out = Queue{*turn, parse_u64_array(doc.get("steer")), parse_u64_array(doc.get("followUp"))};
    } else if (*kind == "settled") {
        auto turn = doc.get_u64("turn");
        if (!turn || *turn == 0) return Status::refused("invalid settled message");
        out = Settled{*turn, doc.get_bool("aborted").value_or(false)};
    } else if (*kind == "bus-query") {
        auto turn = doc.get_u64("turn");
        auto nonce = doc.get_str("nonce");
        auto act = doc.get_str("action");
        if (!turn || !nonce || !act) return Status::refused("invalid bus-query");
        BusQuery bq;
        bq.turn = *turn;
        bq.nonce = *nonce;
        bq.action = *act;
        bq.to = doc.get_str("to").value_or("");
        bq.text = doc.get_str("text").value_or("");
        bq.id = doc.get_str("id").value_or("");
        bq.name = doc.get_str("name").value_or("");
        bq.attach = parse_str_array(doc.get("attach"));
        out = std::move(bq);
    } else if (*kind == "goal") {
        auto state = doc.get_str("state");
        if (!state || state->empty()) return Status::refused("invalid goal message");
        out = Goal{*state, doc.get_str("text").value_or("")};
    } else if (*kind == "name") {
        // A missing text clears the harness half, as a present empty one does.
        out = HarnessName{doc.get_str("text").value_or("")};
    } else if (*kind == "wake") {
        auto prompt = doc.get_str("prompt");
        if (!prompt) return Status::refused("invalid wake message");
        out = Wake{*prompt};
    } else if (*kind == "busy") {
        auto b = doc.get_bool("busy");
        if (!b) return Status::refused("invalid busy message");
        out = Busy{*b};
    } else if (*kind == "bus-send") {
        auto turn = doc.get_u64("turn");
        auto nonce = doc.get_str("nonce");
        auto to = doc.get_str("to");
        auto subject = doc.get_str("subject");
        auto body = doc.get_str("body");
        if (!turn || !nonce || !to || !subject || !body) return Status::refused("invalid bus-send");
        out = BusSend{*turn, *nonce, *to, *subject, *body, doc.get_str("replyTo").value_or("")};
    } else if (*kind == "meter") {
        MeterUpdate mu;
        mu.context_used = doc.get_u64("contextUsed");
        mu.context_window = doc.get_u64("contextWindow");
        if (const JsonValue* u = doc.get("usage"); u && u->is_object()) {
            mu.usage = usage_from_obj(*u);
        }
        mu.cost_usd = doc.get_double("costUsd");
        if (const JsonValue* qa = doc.get("quota"); qa && qa->is_array()) {
            for (const auto& item : *qa->as_array()) {
                auto mins = item.get_u64("minutes");
                auto pct = item.get_u64("usedPercent");
                if (mins && pct) {
                    Quota q;
                    q.minutes = static_cast<unsigned>(*mins);
                    q.used_percent = static_cast<unsigned>(*pct);
                    q.model = item.get_str("model").value_or("");
                    mu.quota.push_back(std::move(q));
                }
            }
        }
        out = std::move(mu);
    } else if (*kind == kReadyKind) {
        out = Ready{};
    } else {
        out = Unknown{*kind};
    }
    return Status::ok();
}

Status LineReader::feed(std::string_view chunk, std::vector<std::string>& lines_out) {
    lines_out.clear();
    return scan(chunk, [&](std::string_view line) {
        lines_out.emplace_back(line);
        return Status::ok();
    });
}

} // namespace nexus::app::drivers::proto
