#pragma once

#include "store.hpp"
#include "util.hpp"

#include <functional>
#include <map>
#include <memory>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

namespace cairn {

struct Chunk {
    std::string file;
    std::string cls;
    std::string root;
    std::string text;
    std::string fm_name;
    std::string fm_type;
    int line = 0;
    int n = 0;
    std::map<std::string, int> terms;
    std::string store;
    std::shared_ptr<EntryFile> entry;  // null for a note
};

struct Hit {
    int chunk = 0;
    int rank = 0;
    double score = 0.0;
};

struct Corpus {
    std::vector<Chunk> chunks;
    std::map<std::string, int> df;
    std::map<std::string, std::vector<int>> post;
    double avg = 0.0;
    std::vector<std::string> files;
    int entries = 0;
    std::vector<std::string> skipped;
    int bytes = 0;
    int total = 0;
    std::map<std::string, int> by_class;

    void add(Chunk ch, const std::string& text, int min_terms);
    std::vector<Hit> query(const std::string& text) const;
    std::vector<Hit> retrieve(const std::string& text, int k) const;
    void print_hits(std::ostream& w, const std::string& head, const std::string& prefix,
                    const std::vector<Hit>& hits) const;
};

struct MemoryError {
    bool is_file_error = false;
    bool is_refusal = false;
    std::string root;
    std::string rel;
    std::string msg;
    Refusal refusal;

    bool ok() const { return msg.empty() && refusal.ok(); }
};

struct Roots {
    std::vector<std::string> root;
    std::vector<std::string> exclude;

    bool excluded(std::string_view p) const;
    MemoryError walk(const std::string& r, std::vector<std::string>& notes,
                     std::vector<std::string>& entries) const;
    MemoryError load(const std::string& r, std::vector<std::string>& files,
                     std::map<std::string, std::string>& texts, int& size) const;
    MemoryError build(Corpus& out) const;
};

std::string normalize_text(std::string_view s);
std::vector<std::string> tokenize_text(std::string_view s);
std::vector<std::string> extract_terms(std::string_view s);
void parse_frontmatter(std::string_view src, std::string& name, std::string& typ, size_t& end);

int run_memory(const std::vector<std::string>& args, const std::string& stdin_data,
               std::ostream& stdout_os, std::ostream& stderr_os,
               const std::function<void(std::ostream&, const std::string&)>& help_fn);

}  // namespace cairn
