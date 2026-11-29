#pragma once

#include <string>

enum class RelationSection { rows, columns, indexes, foreignKeys, relationships, overview };

struct RelationBookmark {
    std::string schema, name;
    RelationSection section = RelationSection::rows;

    bool operator==(const RelationBookmark&) const = default;
};
