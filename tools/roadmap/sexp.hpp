#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

// Bounded reader for one restricted s-expression. Data, never a program.

struct Limits {
    int max_bytes = 0;
    int max_depth = 0;
    int max_nodes = 0;
};

enum class Kind { List, Keyword, String, Integer, Symbol };

struct Form {
    Kind kind = Kind::List;
    int offset = 0;
    int end = 0;
    std::vector<Form> list;
    std::string value;
    std::int64_t i = 0;
};

struct SexpError {
    std::string text;
    std::string file;
    std::string reason;
};

struct ReadOut {
    Form form;
    std::optional<SexpError> error;
};

ReadOut sexp_read(const std::string& file, const std::string& data, Limits limits);
