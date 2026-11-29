#pragma once

#include <optional>
#include <string>
#include <vector>

struct VectorBookmark {
    std::vector<std::string> columns;
    std::string key;
    bool operator==(const VectorBookmark&) const = default;
};

struct VectorRankedSearch {
    VectorBookmark seed;
    std::string scope, filter;
    int metric = 0;
    bool operator==(const VectorRankedSearch&) const = default;
};

struct VectorInvestigation {
    std::string id, name, schema, table, column, scope, filter;
    int display = 0, metric = 0;
    std::optional<VectorBookmark> focus, pin;
    bool restoreNeighbors = false;
    std::string label;
    std::string colorBy;
    std::optional<VectorRankedSearch> rankedSearch;
    bool operator==(const VectorInvestigation&) const = default;
};

struct VectorInvestigations {
    std::optional<VectorInvestigation> last;
    std::vector<VectorInvestigation> saved;
};
