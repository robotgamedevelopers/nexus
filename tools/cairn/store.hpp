#pragma once

#include "util.hpp"

#include <functional>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

namespace cairn {

struct Refusal {
    std::string msg;
    std::string remedy;
    int code = 0;  // 0 = ok, 1 = conflict/finding, 2 = refusal

    bool ok() const { return code == 0; }
};

struct EntryFile {
    std::string session;
    std::string id;
    std::string stamp;
    std::string source;
    std::string publish;
    std::string text;
};

struct OpenRec {
    std::string source;
    std::string publish;
    TimePoint opened;
    bool found = false;
};

struct Row {
    std::string session;
    std::string id;
    std::string source;
    std::string policy;
    TimePoint stamp;
    int bytes = 0;
};

bool is_policy(std::string_view p);
bool valid_id(std::string_view s);

std::string session_file(const std::string& store, const std::string& session);
std::string flat_file(const std::string& store, const std::string& session);
std::string entry_path(const std::string& store, const std::string& session, const std::string& id);
std::string log_file(const std::string& store);

bool store_locate(const std::string& store, const std::string& session, std::string& path, bool& flat);
Refusal store_read_open(const std::string& store, const std::string& session, OpenRec& out);
Refusal store_read_entry(const std::string& store, const std::string& session, const std::string& id,
                         EntryFile& ef, TimePoint& t);
Refusal store_open(const std::string& store, const std::string& session, const std::string& source,
                   const TimePoint& now, const std::string& publish, OpenRec& out, bool& reopened);
Refusal store_append(const std::string& store, const std::string& session, const std::string& id,
                     const std::string& text, const std::string& source, const TimePoint& now,
                     const std::string& publish, Row& out_row, bool& dup, bool& created, bool& first);
Refusal store_receipt(const std::string& store, const std::string& session, const std::string& id,
                      Row& out_row, std::string& out_text);
Refusal store_index(const std::string& store, const std::string& session,
                    std::vector<Row>& out_rows, std::vector<std::string>& out_names);

int run_store(const std::string& verb, const std::vector<std::string>& args,
              const std::string& stdin_data, std::ostream& stdout_os, std::ostream& stderr_os,
              const std::function<void(std::ostream&, const std::string&)>& help_fn);

}  // namespace cairn
