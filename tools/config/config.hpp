#pragma once

#include "json.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::config {

enum class ErrKind { None, Refusal, Usage, Internal };

struct Status {
    ErrKind kind = ErrKind::None;
    std::string verb;
    std::string msg;
    std::string hint;

    bool ok() const { return kind == ErrKind::None; }
    static Status Ok() { return Status{}; }
    static Status Refused(std::string m) { return Status{ErrKind::Refusal, "", std::move(m), ""}; }
    static Status Usage(std::string v, std::string h, std::string m) {
        return Status{ErrKind::Usage, std::move(v), std::move(m), std::move(h)};
    }
    static Status Error(std::string m) { return Status{ErrKind::Internal, "", std::move(m), ""}; }
    std::string format_usage() const;
};

struct Timestamp {
    int64_t sec = 0;
    int32_t nsec = 0;
    bool operator<(const Timestamp& o) const { return sec < o.sec || (sec == o.sec && nsec < o.nsec); }
    bool operator==(const Timestamp& o) const { return sec == o.sec && nsec == o.nsec; }
};

bool parse_rfc3339(std::string_view s, Timestamp& out);
std::string format_rfc3339(Timestamp t, bool nano);
bool parse_since(std::string_view s, Timestamp now, Timestamp& out, std::string& err);
Timestamp wall_now();

struct Row {
    std::string name;
    std::map<std::string, std::string> f;
    std::string created;
    std::string updated;
};

struct Field {
    std::string name;
    std::string typ;
    bool required = false;
    std::string def;
    bool nullable = false;
    bool cut = false;
    bool free = false;
    bool (*word_fn)(std::string_view) = nullptr;
    std::string word_desc;
    std::string hint;

    Status canonical(std::string_view raw, std::string& out) const;
    std::string zero() const;
};

struct Kind {
    std::string name;
    std::string table;
    std::vector<Field> fields;
    std::vector<Field> extra;
    std::string note;
    Status (*check)(const Row&) = nullptr;

    Field find_field(std::string_view fname) const;
    std::vector<std::string> names() const;
    std::string fields_line() const;
    std::string op_line(std::string_view op) const;
    Status new_row(const std::string& rname, const std::map<std::string, std::string>& raw, Row& out) const;
    Status merge(const Row& cur, const std::map<std::string, std::string>& raw, Row& out) const;
};

const Kind* find_kind(std::string_view name);
const std::vector<std::string>& kind_order();
const std::vector<std::string>& kind_ops();

// Pattern predicates.
bool is_name_pattern(std::string_view s);
bool is_env_name(std::string_view s);
bool is_model_name(std::string_view s);
bool is_job_scope(std::string_view s);
bool is_job_name(std::string_view s);
bool is_job_id(std::string_view s);

// Output & formatting helpers.
std::string one_line(std::string_view s);
std::string escape_text(std::string_view s);
std::string value_token(std::string_view s);
std::string json_field_value(const Field& f, std::string_view v);
std::string field_line_value(const Field& f, std::string_view v);
std::string row_line(const Kind& k, const Row& r, bool cut);
void print_rows(std::string& out, const Kind& k, std::string_view verb, const std::vector<Row>& rows,
                const std::vector<std::string>& services, bool has_services, bool as_json);
std::vector<std::string> change_lines(const Kind& k, std::string_view op,
                                      const std::map<std::string, std::string>& before,
                                      const std::map<std::string, std::string>& after);
std::string plan_lines(const Kind& k, std::string_view op, std::string_view name, std::string_view actor,
                       std::string_view reason, const std::map<std::string, std::string>& before,
                       const std::map<std::string, std::string>& after);
bool help_text(const std::vector<std::string>& path, std::string& out);
const std::string& root_usage();
Status unknown_verb(std::string_view text);

// Scope, admin runner, and plain-fact validators.
struct RunnerScope {
    std::string url;
    int count = 0;
    std::vector<std::string> labels;
    std::string set;
    std::string group;

    std::string dir() const;
    std::string suffix() const;
    Json to_json() const;
};

struct AdminRunner {
    std::string url;
    std::string account;
    std::vector<std::string> labels;
    std::string secret;
    std::string file;
    std::string workflow;

    std::string dir() const;
    Json to_json() const;
};

struct AdminClash {
    std::string machine;
    std::string msg;
};

bool parse_scopes(std::string_view raw, std::vector<RunnerScope>& out, std::string& err);
bool parse_admins(std::string_view raw, std::vector<AdminRunner>& out, std::string& err);
std::vector<AdminClash> admin_clashes(const std::vector<Row>& rows, std::string_view only);
std::pair<std::string, std::string> fetch_on_clock(const std::vector<std::string>& argv);
std::string rent_handles(const Row& r);
Status handle_fixed(const Row& cur, const Row& after);
std::string templated_field(std::string_view kind_name, const Row& r);

// History & Store.
struct HistoryQuery {
    std::string kind;
    std::string name;
    Timestamp since;
    bool has_since = false;
    int limit = 0;
};

struct HistoryEntry {
    int64_t id = 0;
    std::string at;
    std::string actor;
    std::string kind;
    std::string name;
    std::string op;
    bool has_before = false;
    std::map<std::string, std::string> before;
    bool has_after = false;
    std::map<std::string, std::string> after;
};

class Store {
public:
    virtual ~Store() = default;
    virtual Status list(const Kind& k, std::vector<Row>& out) = 0;
    virtual Status write(const Kind& k, const std::string& op, const Row& before, const Row& after,
                         const std::string& actor, const std::string& reason, bool dry, int64_t& out_rev) = 0;
    virtual Status history(const HistoryQuery& q, std::vector<HistoryEntry>& out) = 0;
    virtual Status watch_friends(const std::function<Status(const Json&)>& emit) = 0;
};

Status check_related(Store& st, const Kind& k, std::string_view op, std::string_view name, const Row& after);

class LocalStore : public Store {
public:
    std::map<std::string, std::map<std::string, Row>> rows;
    std::vector<HistoryEntry> entries_inline;
    int64_t journal = 0;
    int64_t next_id = 0;
    std::string dir;
    std::function<Timestamp()> now_fn;
    std::function<bool(std::string_view step, std::string& err)> crash_at;

    Status list(const Kind& k, std::vector<Row>& out) override;
    Status write(const Kind& k, const std::string& op, const Row& before, const Row& after,
                 const std::string& actor, const std::string& reason, bool dry, int64_t& out_rev) override;
    Status history(const HistoryQuery& q, std::vector<HistoryEntry>& out) override;
    Status watch_friends(const std::function<Status(const Json&)>& emit) override;

    Status load_entries(std::vector<HistoryEntry>& out);
    Status friend_cursor(int64_t& out);
    Status constraints(std::string_view k, std::string_view op, std::string_view name, const Row& after) const;

private:
    std::vector<HistoryEntry> cached_history_;
    bool read_ = false;
};

Status open_local(const std::string& dir, LocalStore& out);

// Inventory & rent report.
struct InvService {
    std::string name;
    std::vector<std::string> argv;
    std::string seat;
    std::vector<std::string> keys;
    int every = 0;
    bool keepalive = false;
    bool enabled = false;
    std::map<std::string, std::string> env;
    std::string log;

    Json to_json() const;
};

struct Inventory {
    std::map<std::string, Json> hostvars;
    std::vector<std::string> all;
    std::vector<std::string> bench;
    std::vector<std::string> runner;
    std::vector<std::string> services;
    std::vector<std::string> windows;

    Json to_json() const;
};

Status build_inventory(const std::vector<Row>& machines, const std::vector<Row>& services,
                       std::string_view local_host, Inventory& out);
Status host_hashes(const Inventory& inv, std::map<std::string, std::string>& out);

struct RentedRow {
    std::string name;
    std::string provider;
    std::string provider_id;
    std::string market;
    std::string spot_request;
    std::string address;
    std::string user;
    std::string price;
    std::string price_from;
    std::string purpose;
    std::string rented_by;
    std::string rented_at;
    std::string return_by;
};

struct Bill {
    std::string name;
    std::string provider;
    std::string provider_id;
    std::string market;
    std::string price;
    std::string price_from;
    std::string purpose;
    std::string return_by;
    double hours = 0.0;
    double rate = 0.0;
    double cost = 0.0;
    bool known = false;
    bool past = false;

    Json to_json() const;
};

Bill bill_of(const RentedRow& r, Timestamp at);
std::string list_rented_json(const std::vector<RentedRow>& rows, Timestamp at);
Status rent_report(LocalStore& st, Timestamp at, std::string& out);

// Guard (pre-push & fleet commit-guard).
struct GuardRules {
    std::map<std::string, bool> people;
    std::vector<std::string> markers;

    std::string judge(std::string_view author_mail, std::string_view committer_mail, std::string_view body) const;
};

struct GuardCommit {
    std::string sha;
    std::string parents;
    std::string author_name;
    std::string author_mail;
    std::string committer_name;
    std::string committer_mail;
    std::string body;
};

bool parse_guard_rules(std::string_view text, GuardRules& out, std::string& err);
bool parse_guard_log(std::string_view out, std::vector<GuardCommit>& commits, std::string& err);
bool is_guard_revision(std::string_view rev);
bool is_git_object_id(std::string_view id);
Status check_commits(const std::string& dir, const std::string& project, const std::string& rev, std::string& out);
Status check_push(const std::string& rules_path, std::string_view updates, std::string& err);

// Fleet job runner & approval.
struct McpRequest {
    std::string run_id;
    std::optional<int64_t> after;
    int wait_seconds = 0;
    std::string action;
    std::string name;
    std::map<std::string, std::string> fields;
    std::string reason;
    bool dry_run = false;
    std::string kind;
    std::string since;
    std::optional<int> limit;
};

bool targeted_playbooks(std::string_view output, const std::vector<std::string>& plays);
Status fleet_job(const std::string& dir, const std::string& actor, const std::string& scope, const McpRequest& q,
                 std::string& out);
int work_fleet(const std::string& dir, const std::string& actor, const std::string& scope, const std::string& name,
               const std::string& id);

// CLI & MCP entry points.
struct Deps {
    std::function<std::string(const std::string&)> getenv_fn;
    std::function<bool(std::string&)> hostname_fn;
    std::function<Timestamp()> now_fn;
    Store* store = nullptr;
};

Deps system_deps(Store* st);
int run_cli(const std::vector<std::string>& args, const Deps& d, std::string& stdout_out, std::string& stderr_out);
Status command_for_request(const McpRequest& q, const std::string& actor, std::vector<std::string>& out_args,
                           std::string& out_grant);
bool parse_mcp_request(std::string_view raw, McpRequest& out, std::string& err);
Status mcp_call(const std::vector<std::string>& args, std::string_view stdin_body, std::string& stdout_out);
const char* schema_sql();
int config_main(const std::vector<std::string>& args, std::string_view stdin_body, std::string& stdout_out,
                std::string& stderr_out);

// Trace walk (models/ConfigJournal.tla).
struct WalkEntry {
    int64_t id = 0;
    int64_t attempt = 0;
    bool operator==(const WalkEntry& o) const { return id == o.id && attempt == o.attempt; }
};

struct WalkStep {
    std::string op;
    std::string pc;
    std::vector<WalkEntry> inline_entries;
    std::vector<WalkEntry> journal;
    std::vector<WalkEntry> view;
    int64_t committed = 0;
    int64_t next_id = 0;
};

bool journal_walk(const std::string& dir, uint64_t seed, int steps, std::vector<WalkStep>& out_trace,
                  int& out_legacy, std::string& err);
bool write_trace_data(const std::string& path, const std::vector<WalkStep>& trace, int attempts, std::string& err);

}  // namespace nexus::config
