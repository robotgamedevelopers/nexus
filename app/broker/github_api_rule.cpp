#include "app/broker/github_api_rule.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <set>

namespace nexus::app::broker {
namespace {

bool only(std::string_view s, std::string_view more) {
    if (s.empty()) return false;
    for (const char c : s) {
        if (std::isalnum(static_cast<unsigned char>(c)) == 0 && more.find(c) == std::string_view::npos) return false;
    }
    return true;
}
bool digits(std::string_view s) {
    return !s.empty() && s.find_first_not_of("0123456789") == std::string_view::npos;
}
std::vector<std::string> split(std::string_view s, char at) {
    std::vector<std::string> out;
    for (;;) {
        const std::size_t p = s.find(at);
        out.emplace_back(s.substr(0, p));
        if (p == std::string_view::npos) return out;
        s.remove_prefix(p + 1);
    }
}

// v1 API_READS, under repos/<owner>/<name>: one of these, and anything below it.
constexpr std::array<std::string_view, 32> kRepoReads = {
    "pulls", "issues", "commits", "compare", "contents", "readme", "git", "branches", "tags", "releases",
    "actions/runs", "actions/jobs", "actions/workflows", "actions/artifacts", "actions/caches", "check-runs",
    "check-suites", "statuses", "status", "labels", "milestones", "contributors", "languages", "topics", "deployments",
    "stats", "events", "license", "assignees", "comments", "forks", "stargazers"};
constexpr std::array<std::string_view, 2> kRepoReadsMore = {"subscribers", "community/profile"};

// v1 API_WRITES: the methods, and the path's parts: a word, words joined by |, # (a number), * (one part), ** (the rest).
struct Write {
    std::string_view methods, path;
};
constexpr std::array<Write, 36> kWrites = {{
    {"POST", "pulls"},
    {"PATCH", "pulls/#"},
    {"PUT", "pulls/#/merge|update-branch"},
    {"POST", "pulls/#/reviews|comments|requested_reviewers"},
    {"DELETE", "pulls/#/requested_reviewers"},
    {"POST", "pulls/#/comments/#/replies"},
    {"PUT", "pulls/#/reviews/#"},
    {"PUT", "pulls/#/reviews/#/dismissals"},
    {"POST", "pulls/#/reviews/#/events"},
    {"DELETE", "pulls/#/reviews/#"},
    {"PATCH DELETE", "pulls/comments/#"},
    {"POST", "pulls/comments/#/reactions"},
    {"POST", "issues"},
    {"PATCH", "issues/#"},
    {"POST", "issues/#/comments|labels|assignees|reactions"},
    {"PUT", "issues/#/labels"},
    {"DELETE", "issues/#/labels"},
    {"DELETE", "issues/#/labels/*"},
    {"DELETE", "issues/#/assignees"},
    {"PUT DELETE", "issues/#/lock"},
    {"PATCH DELETE", "issues/comments/#"},
    {"POST", "issues/comments/#/reactions"},
    {"POST", "labels"},
    {"PATCH DELETE", "labels/*"},
    {"POST", "milestones"},
    {"PATCH", "milestones/#"},
    {"POST", "releases"},
    {"POST", "releases/generate-notes"},
    {"PATCH", "releases/#"},
    {"PATCH DELETE", "releases/assets/#"},
    {"POST", "actions/runs/#/rerun|rerun-failed-jobs|cancel|force-cancel"},
    {"POST", "actions/jobs/#/rerun"},
    {"POST", "actions/workflows/*/dispatches"},
    {"POST", "git/blobs|trees|commits|tags|refs"},
    {"PATCH DELETE", "git/refs/heads/**"},
    {"PUT", "contents/**"},
}};

const std::set<std::string_view>& mutations() {
    static const std::set<std::string_view> all = {
        "addComment", "updateIssueComment", "deleteIssueComment", "minimizeComment", "unminimizeComment", "addReaction",
        "removeReaction", "createIssue", "updateIssue", "closeIssue", "reopenIssue", "addLabelsToLabelable",
        "removeLabelsFromLabelable", "addAssigneesToAssignable", "removeAssigneesFromAssignable", "createPullRequest",
        "updatePullRequest", "closePullRequest", "reopenPullRequest", "markPullRequestReadyForReview",
        "convertPullRequestToDraft", "mergePullRequest", "enablePullRequestAutoMerge", "disablePullRequestAutoMerge",
        "enqueuePullRequest", "dequeuePullRequest", "updatePullRequestBranch", "requestReviews", "addPullRequestReview",
        "addPullRequestReviewComment", "addPullRequestReviewThread", "addPullRequestReviewThreadReply",
        "submitPullRequestReview", "updatePullRequestReview", "deletePullRequestReview", "dismissPullRequestReview",
        "updatePullRequestReviewComment", "deletePullRequestReviewComment", "resolveReviewThread",
        "unresolveReviewThread"};
    return all;
}

// The fields a document may read below its repository or its mutation: the work's own, none that leads to another
// repository (no repository, headRepository, owner, repositories, organization, closingIssuesReferences, timelineItems).
// Issues and pull requests are listed only by the repository itself: a person has them too, of every repository.
const std::set<std::string_view>& fields_below() {
    static const std::set<std::string_view> all = {
        "__typename", "id", "databaseId", "fullDatabaseId", "number", "title", "body", "bodyText", "state", "stateReason",
        "url", "createdAt", "updatedAt", "closedAt", "mergedAt", "closed", "merged", "mergeable", "mergeStateStatus",
        "isDraft", "isResolved", "isOutdated", "isMinimized", "minimizedReason", "isCollapsed", "locked", "path", "line",
        "startLine", "originalLine", "originalStartLine", "diffHunk", "diffSide", "position", "author", "login", "name",
        "nameWithOwner", "color", "description", "nodes", "edges", "node", "cursor", "pageInfo", "hasNextPage",
        "hasPreviousPage", "startCursor", "endCursor", "totalCount", "pullRequest", "issue",
        "reviewThreads", "thread", "resolvedBy", "comments", "comment", "commentEdge", "subject", "replyTo", "reviews",
        "review", "pullRequestReview", "latestReviews", "latestOpinionatedReviews", "reviewDecision", "reviewRequests",
        "requestedReviewer", "submittedAt", "labels", "label", "assignees", "milestone", "reactions", "reaction",
        "reactionGroups", "content", "commits", "commit", "oid", "abbreviatedOid", "message", "messageHeadline",
        "committedDate", "statusCheckRollup", "contexts", "checkSuites", "checkRuns", "status", "conclusion", "context",
        "targetUrl", "detailsUrl", "startedAt", "completedAt", "headRefName", "headRefOid", "headRef", "baseRefName",
        "baseRefOid", "baseRef", "ref", "refs", "target", "object", "text", "byteSize", "defaultBranchRef", "additions",
        "deletions", "changedFiles", "files", "autoMergeRequest", "enabledAt", "mergeMethod", "mergeCommit", "lastEditedAt",
        "clientMutationId", "actor", "labelable", "assignable", "deletedCommentId", "deletedPullRequestReviewId",
        "unminimizedComment", "minimizedComment", "mergeQueueEntry", "limit", "cost", "remaining", "resetAt", "releases",
        "tagName", "isPrerelease", "isLatest", "publishedAt", "history"};
    return all;
}

struct Token {
    std::string text;
    bool string = false;
};

bool name_start(char c) { return std::isalpha(static_cast<unsigned char>(c)) != 0 || c == '_'; }
bool name_char(char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_'; }

// A document's tokens; a string is one, with its text (no escapes: a repository's name needs none, and one that has any
// is refused where a name is wanted).
bool tokenize(const std::string& d, std::vector<Token>& out) {
    std::size_t i = 0;
    while (i < d.size()) {
        const char c = d[i];
        if (std::isspace(static_cast<unsigned char>(c)) != 0 || c == ',') {
            ++i;
        } else if (c == '#') {
            while (i < d.size() && d[i] != '\n' && d[i] != '\r') ++i;
        } else if (c == '"') {
            if (d.compare(i, 3, "\"\"\"") == 0) {
                const std::size_t end = d.find("\"\"\"", i + 3);
                if (end == std::string::npos) return false;
                // Where exactly such a string ends, readers differ on: none that could.
                if (std::find(d.begin() + static_cast<std::ptrdiff_t>(i), d.begin() + static_cast<std::ptrdiff_t>(end), '\\') !=
                        d.begin() + static_cast<std::ptrdiff_t>(end) ||
                    (end + 3 < d.size() && d[end + 3] == '"')) {
                    return false;
                }
                out.push_back({d.substr(i + 3, end - i - 3), true});
                i = end + 3;
                continue;
            }
            std::string s;
            std::size_t j = i + 1;
            for (;; ++j) {
                if (j >= d.size() || d[j] == '\n' || d[j] == '\r') return false;
                if (d[j] == '"') break;
                s.push_back(d[j]);
                if (d[j] == '\\') {
                    if (++j >= d.size()) return false;
                    s.push_back(d[j]);
                }
            }
            out.push_back({s, true});
            i = j + 1;
        } else if (d.compare(i, 3, "...") == 0) {
            out.push_back({"..."});
            i += 3;
        } else if (name_start(c)) {
            std::size_t j = i;
            while (j < d.size() && name_char(d[j])) ++j;
            out.push_back({d.substr(i, j - i)});
            i = j;
        } else {
            out.push_back({std::string(1, c)});
            ++i;
        }
    }
    return true;
}

class Document {
public:
    Document(std::vector<Token> t, const std::map<std::string, std::string>& vars, GraphqlReach& reach)
        : t_(std::move(t)), vars_(vars), reach_(reach) {}

    std::string check() {
        if (t_.empty()) return "gh api graphql: give the query, as -f query=...";
        while (at_ < t_.size() && why_.empty()) definition();
        return why_;
    }

private:
    bool is(const char* s) const { return at_ < t_.size() && !t_[at_].string && t_[at_].text == s; }
    bool name() const { return at_ < t_.size() && !t_[at_].string && name_start(t_[at_].text[0]); }
    void fail(const std::string& why) {
        if (why_.empty()) why_ = why;
        at_ = t_.size();
    }
    void unreadable() { fail("The GraphQL document could not be read."); }
    // From an opening bracket past its closing one; what is inside is values.
    void skip(const char* open, const char* close) {
        int depth = 0;
        while (at_ < t_.size()) {
            if (is(open)) ++depth;
            if (is(close) && --depth == 0) {
                ++at_;
                return;
            }
            ++at_;
        }
        unreadable();
    }
    void directives() {
        while (is("@") && why_.empty()) {
            ++at_;
            if (!name()) return unreadable();
            ++at_;
            if (is("(")) skip("(", ")");
        }
    }

    void definition() {
        std::string kind = "query";
        if (!is("{")) {
            if (!name()) return unreadable();
            kind = t_[at_++].text;
            if (kind == "subscription") return fail("GraphQL subscriptions are not offered.");
            if (kind != "query" && kind != "mutation" && kind != "fragment") return unreadable();
            if (kind == "fragment") {
                at_ += 3;  // <name> on <type>
                if (at_ > t_.size() || t_[at_ - 2].text != "on") return unreadable();
            } else if (name()) {
                ++at_;
            }
            if (is("(")) skip("(", ")");
            directives();
        }
        if (!is("{")) return unreadable();
        if (kind == "mutation") reach_.writes = true;
        const bool of_repository = kind == "fragment" && t_[at_ - 1].text == "Repository";
        selection(kind == "mutation" ? Level::mutation
                  : kind == "query"  ? Level::query
                  : of_repository    ? Level::repository
                                     : Level::below);
    }

    enum class Level { query, mutation, viewer, repository, below };

    // One selection set, whole: the sets inside it are kept on a list, never on this program's own stack.
    void selection(Level top) {
        std::vector<Level> open{top};
        ++at_;  // {
        while (!open.empty() && why_.empty()) {
            if (at_ >= t_.size()) return unreadable();
            const Level level = open.back();
            if (is("}")) {
                ++at_;
                open.pop_back();
                continue;
            }
            Level next = level;
            if (is("...")) {
                ++at_;
                if (level != Level::below && level != Level::repository) {
                    return fail("A GraphQL document names its first fields itself, not through a fragment.");
                }
                next = Level::below;
                if (is("on")) {
                    ++at_;
                    if (is("Repository") && level == Level::repository) next = level;
                    ++at_;
                } else if (name()) {
                    ++at_;
                } else if (is("{") || is("@")) {
                    next = level;
                }
                directives();
            } else {
                next = field(level);
            }
            if (why_.empty() && is("{")) {
                ++at_;
                open.push_back(next);
            }
        }
    }

    // One field, up to the set below it; what that set is.
    Level field(Level level) {
        if (!name()) {
            unreadable();
            return level;
        }
        std::string f = t_[at_++].text;
        if (is(":")) {
            ++at_;
            if (!name()) {
                unreadable();
                return level;
            }
            f = t_[at_++].text;
        }
        const std::size_t args = at_;
        if (is("(")) skip("(", ")");
        const std::size_t end = at_;
        directives();
        switch (level) {
            case Level::query:
                if (f == "repository") {
                    repository(args, end);
                    return Level::repository;
                }
                if (f == "viewer") return Level::viewer;
                if (f != "rateLimit" && f != "__typename") {
                    fail("The GraphQL field " + f + " is not offered at the top of a query: name each repository, as "
                         "repository(owner: ..., name: ...).");
                }
                break;
            case Level::mutation:
                if (mutations().count(f) == 0) {
                    fail("The GraphQL mutation " + f + " is not offered: the mutations are those of pull requests, "
                         "reviews, issues, comments, labels and reactions.");
                }
                break;
            case Level::viewer:
                if (f != "login" && f != "id" && f != "name" && f != "__typename") below(f);
                break;
            case Level::repository:
                if (f != "issues" && f != "pullRequests" && fields_below().count(f) == 0) below(f);
                break;
            case Level::below:
                if (fields_below().count(f) == 0) below(f);
                break;
        }
        return Level::below;
    }
    void below(const std::string& f) {
        fail("The GraphQL field " + f + " is not offered there: a document reads the pull requests, issues, reviews and checks "
             "of the repository it names, and nothing that leads to another.");
    }

    // repository(owner: X, name: Y), each a string or a variable the call gives.
    void repository(std::size_t from, std::size_t to) {
        std::string owner, repo;
        for (std::size_t i = from; i + 2 < to; ++i) {
            if (t_[i].string || t_[i + 1].text != ":" || t_[i + 1].string) continue;
            std::string* into = t_[i].text == "owner" ? &owner : t_[i].text == "name" ? &repo : nullptr;
            if (into == nullptr) continue;
            if (t_[i + 2].string) {
                *into = t_[i + 2].text;
            } else if (t_[i + 2].text == "$" && i + 3 < to) {
                const auto v = vars_.find(t_[i + 3].text);
                if (v == vars_.end()) return fail("gh api graphql: give the variable $" + t_[i + 3].text + " with -f.");
                *into = v->second;
            }
        }
        if (!only(owner, "_.-") || !only(repo, "_.-")) {
            return fail("gh api graphql: name the repository, as repository(owner: \"OWNER\", name: \"REPO\").");
        }
        reach_.repositories.push_back(owner + "/" + repo);
    }

    std::vector<Token> t_;
    const std::map<std::string, std::string>& vars_;
    GraphqlReach& reach_;
    std::size_t at_ = 0;
    std::string why_;
};

}  // namespace

bool github_api_parts(std::string_view endpoint, std::vector<std::string>& parts) {
    parts.clear();
    if (endpoint.find("://") != std::string_view::npos) return false;
    std::string_view path = endpoint.substr(0, endpoint.find('?'));
    while (!path.empty() && path.front() == '/') path.remove_prefix(1);
    while (!path.empty() && path.back() == '/') path.remove_suffix(1);
    parts = split(path, '/');
    // No percent sign: an encoded dot or slash could name another path once it is decoded.
    return std::all_of(parts.begin(), parts.end(),
                       [](const std::string& p) { return only(p, "_.@:+,-") && p != "." && p != ".."; });
}

std::string github_api_offered(const std::string& method, const std::vector<std::string>& parts) {
    std::string path;
    for (const std::string& p : parts) path += (path.empty() ? "" : "/") + p;
    const std::vector<std::string> rest(parts.size() > 3 ? parts.begin() + 3 : parts.end(), parts.end());
    const bool repo = parts[0] == "repos" && parts.size() >= 3;
    if (method == "GET" || method == "HEAD") {
        bool offered = false;
        if (repo) {
            const auto under = [&rest](std::string_view read) {
                const std::vector<std::string> want = split(read, '/');
                return rest.size() >= want.size() && std::equal(want.begin(), want.end(), rest.begin());
            };
            offered = rest.empty() || std::any_of(kRepoReads.begin(), kRepoReads.end(), under) ||
                      std::any_of(kRepoReadsMore.begin(), kRepoReadsMore.end(), under);
            // A branch's protection is a setting; a timeline gives whole issues of other repositories that name this one.
            for (const char* no : {"protection", "timeline"}) {
                if (std::find(rest.begin(), rest.end(), no) != rest.end()) offered = false;
            }
        } else if (parts.size() == 1) {
            offered = parts[0] == "user" || parts[0] == "rate_limit";
        } else if (parts[0] == "users") {
            offered = parts.size() == 2 || (parts.size() == 3 && (parts[2] == "repos" || parts[2] == "orgs"));
        } else if (parts[0] == "orgs") {
            offered = parts.size() == 2 || (parts.size() == 3 && parts[2] == "repos");
        } else if (parts[0] == "search") {
            // Not labels: it looks in a repository named by number.
            offered = parts.size() == 2 && (parts[1] == "issues" || parts[1] == "code" || parts[1] == "commits" ||
                                            parts[1] == "repositories" || parts[1] == "users" || parts[1] == "topics");
        }
        if (offered) return {};
        return "SEC-02 REFUSED: gh api: reading " + path + " is not offered. The API offered is a repository's pull requests, "
               "issues, code, releases, Actions runs and checks; users, organisations and search.";
    }
    for (const Write& w : kWrites) {
        if (!repo || w.path.empty()) continue;
        const std::vector<std::string> methods = split(w.methods, ' '), want = split(w.path, '/');
        if (std::find(methods.begin(), methods.end(), method) == methods.end()) continue;
        bool match = true, open = false;
        for (std::size_t k = 0; match && !open && k < want.size(); ++k) {
            if (k >= rest.size()) match = false;
            else if (want[k] == "**") open = true;
            else if (want[k] == "#") match = digits(rest[k]);
            else if (want[k] != "*") {
                const std::vector<std::string> words = split(want[k], '|');
                match = std::find(words.begin(), words.end(), rest[k]) != words.end();
            }
        }
        if (match && (open || rest.size() == want.size())) return {};
    }
    return "SEC-02 REFUSED: gh api: " + method + " " + path + " is not offered. Writes offered are those of pull requests, "
           "reviews, issues, comments, labels, milestones, releases, Actions runs and git data.";
}

std::string github_graphql_offered(const std::string& document, const std::map<std::string, std::string>& variables,
                                   GraphqlReach& reach) {
    reach = {};
    std::vector<Token> tokens;
    const std::string why = tokenize(document, tokens) ? Document(std::move(tokens), variables, reach).check()
                                                       : std::string("The GraphQL document could not be read.");
    return why.empty() ? why : "SEC-02 REFUSED: " + why;
}

}  // namespace nexus::app::broker
