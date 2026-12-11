#pragma once

#include "sexp.hpp"

#include <array>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// Roadmap data (docs/roadmap.sexp and the evidence overlay) and the tables it writes.

struct Row {
    std::string id;
    std::string title;
    bool later = false;
};

struct Column {
    std::string id;
    std::string title;
};

struct Node {
    std::string id;
    std::string type;
    std::string title;
    std::string state;
    std::vector<std::string> evidence;
    std::vector<std::string> children;
    std::vector<Row> rows;
    std::vector<Column> columns;
    std::vector<std::array<std::string, 3>> cells;
    bool has_text = false;
};

struct Roadmap {
    std::string root;
    std::vector<std::string> areas;
    std::map<std::string, Node> nodes;

    int rows() const;
    bool cell(const std::string& id) const;
    // Applies one overlay. On error the graph is unchanged. Returns entries applied.
    std::pair<int, std::string> apply_evidence(const std::string& file, const std::string& data);
    // *.sexp in dir, names not starting with '.', in name order. Returns files and entries.
    std::pair<std::pair<int, int>, std::string> apply_evidence_dir(const std::string& dir);
    std::string table(const std::string& id, const std::string& source) const;
    std::pair<std::string, std::string> splice(const std::string& page, const std::string& source) const;
    std::vector<std::string> changed(const std::string& before, const std::string& after) const;
    std::pair<std::string, std::string> starter(const std::string& source) const;
};

struct RoadmapOut {
    std::optional<Roadmap> roadmap;
    std::string error;
};

RoadmapOut roadmap_decode(const std::string& file, const std::string& data);

// evidence empty: roadmap-evidence beside file, and a missing default is no overlay.
// A missing named directory is refused. files and entries are the overlay applied.
struct LoadOut {
    std::optional<Roadmap> roadmap;
    int files = 0;
    int entries = 0;
    std::string error;
};

LoadOut roadmap_load(const std::string& file, const std::string& evidence);

std::string hand_written(const std::string& text);
std::vector<std::string> blocks(const std::string& text);
std::string start_marker(const std::string& id);
std::string end_marker(const std::string& id);

// The worked example `example` writes and `help form` prints.
std::string roadmap_example_data();
