#pragma once

// Reviewed row edits for the engine workspaces (README, MySQL/MariaDB and SQLite rows): the engine-neutral part. A
// workspace describes a table (what may be staged and why not), re-reads a row by its key in a form that round-trips
// exactly, turns a staged change into the statements it will run, and applies a batch in one transaction. This file
// holds the shapes they share and the wording every engine uses; engine_changes_view.hpp is the toggle, the row
// dialog and the review window.

#include <glib.h>
#include <json-glib/json-glib.h>

#include <algorithm>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace EngineChanges {

// At most this many changes in one batch.
constexpr size_t batchLimit = 1000;

enum class Kind { insert, update, remove };

inline const char* kindName(Kind kind) {
    return kind == Kind::insert ? "Insert" : kind == Kind::update ? "Update" : "Delete";
}

// A value as the engine reads it back exactly. MySQL and MariaDB keep text (the server's text form, or hex for binary
// columns); SQLite keeps the storage class: integer and real as decimal text (real to 17 digits), text and blob bytes.
struct Cell {
    enum class Type { null, integer, real, text, blob };
    Type type = Type::null;
    std::string bytes;
    bool operator==(const Cell&) const = default;

    static Cell null() { return {}; }
    static Cell text(std::string value) { return {Type::text, std::move(value)}; }

    static std::string hex(std::string_view raw) {
        constexpr char digits[] = "0123456789ABCDEF";
        std::string out;
        out.reserve(raw.size() * 2);
        for (unsigned char byte : raw) { out += digits[byte >> 4]; out += digits[byte & 15]; }
        return out;
    }

    static std::optional<std::string> unhex(std::string_view text) {
        if (text.starts_with("0x") || text.starts_with("0X")) text.remove_prefix(2);
        if (text.size() % 2 != 0) return std::nullopt;
        std::string out;
        for (size_t i = 0; i < text.size(); i += 2) {
            const int high = g_ascii_xdigit_value(text[i]), low = g_ascii_xdigit_value(text[i + 1]);
            if (high < 0 || low < 0) return std::nullopt;
            out += static_cast<char>(high * 16 + low);
        }
        return out;
    }

    // How the value reads in the editor and the review: NULL, numbers as they are, blobs as X'…', text unquoted.
    std::string display() const {
        switch (type) {
            case Type::null: return "NULL";
            case Type::blob: return "X'" + hex(bytes) + "'";
            case Type::real: {
                // The shortest of 15 or 17 digits that reads back as the same double.
                const double value = g_ascii_strtod(bytes.c_str(), nullptr);
                char shorter[G_ASCII_DTOSTR_BUF_SIZE];
                g_ascii_formatd(shorter, sizeof shorter, "%.15g", value);
                return g_ascii_strtod(shorter, nullptr) == value ? shorter : bytes;
            }
            default: return bytes;
        }
    }

    // As a parameter in the review: SQL NULL, numbers bare, text quoted, blobs X'…'.
    std::string parameter() const {
        if (type == Type::text) {
            std::string quoted = "'";
            for (char ch : bytes) { if (ch == '\'') quoted += '\''; quoted += ch; }
            return quoted + "'";
        }
        return display();
    }

    static const char* typeCode(Type type) {
        switch (type) {
            case Type::integer: return "i";
            case Type::real: return "r";
            case Type::text: return "t";
            case Type::blob: return "b";
            default: return "n";
        }
    }

    // A row's key travels with the grid row as JSON: [["i","42"],["t","B-1"],["b","CAFE"]].
    static std::string encode(const std::vector<Cell>& cells) {
        std::unique_ptr<JsonBuilder, decltype(&g_object_unref)> builder(json_builder_new(), g_object_unref);
        json_builder_begin_array(builder.get());
        for (const auto& cell : cells) {
            json_builder_begin_array(builder.get());
            json_builder_add_string_value(builder.get(), typeCode(cell.type));
            json_builder_add_string_value(builder.get(), cell.type == Type::blob ? hex(cell.bytes).c_str() : cell.bytes.c_str());
            json_builder_end_array(builder.get());
        }
        json_builder_end_array(builder.get());
        std::unique_ptr<JsonNode, decltype(&json_node_unref)> root(json_builder_get_root(builder.get()), json_node_unref);
        std::unique_ptr<char, decltype(&g_free)> text(json_to_string(root.get(), false), g_free);
        return text.get();
    }

    static std::vector<Cell> decode(const std::string& text) {
        std::vector<Cell> cells;
        if (text.empty()) return cells;
        std::unique_ptr<JsonParser, decltype(&g_object_unref)> parser(json_parser_new(), g_object_unref);
        if (!json_parser_load_from_data(parser.get(), text.c_str(), static_cast<gssize>(text.size()), nullptr))
            throw std::runtime_error("The row's key could not be read.");
        auto root = json_parser_get_root(parser.get());
        if (!JSON_NODE_HOLDS_ARRAY(root)) throw std::runtime_error("The row's key could not be read.");
        auto items = json_node_get_array(root);
        for (guint i = 0; i < json_array_get_length(items); ++i) {
            auto pair = json_array_get_array_element(items, i);
            if (!pair || json_array_get_length(pair) != 2) throw std::runtime_error("The row's key could not be read.");
            const std::string code = json_array_get_string_element(pair, 0), value = json_array_get_string_element(pair, 1);
            Cell cell;
            cell.type = code == "i" ? Type::integer : code == "r" ? Type::real : code == "t" ? Type::text : code == "b" ? Type::blob : Type::null;
            if (cell.type == Type::blob) {
                auto raw = unhex(value);
                if (!raw) throw std::runtime_error("The row's key could not be read.");
                cell.bytes = std::move(*raw);
            } else if (cell.type != Type::null) cell.bytes = value;
            cells.push_back(std::move(cell));
        }
        return cells;
    }
};

struct Column {
    std::string name, type;
    bool nullable = true, hasDefault = false, generated = false, autoIncrement = false, key = false;
    // MySQL and MariaDB binary columns: compared, shown and entered as hex.
    bool binary = false;

    // The facts the row dialog shows under the name, as PostgreSQL's dialog does.
    std::string facts() const {
        std::string text = name + " · " + type;
        if (binary) text += " · Hexadecimal";
        if (!nullable) text += " · Required";
        if (autoIncrement) text += " · Assigned automatically";
        else if (hasDefault) text += " · Has a default";
        return text;
    }
};

// What a workspace says about one table: its columns and key, and why nothing, or only inserts, can be staged.
struct Table {
    std::string name;
    std::vector<Column> columns;
    // The columns that find one row (MySQL's PRIMARY or UNIQUE NOT NULL key, SQLite's PRIMARY KEY of a WITHOUT ROWID
    // table), or for a SQLite rowid table the rowid's name ("rowid", "_rowid_" or "oid"), which isn't among columns.
    std::vector<std::string> key;
    std::string keyDescription;
    bool rowid = false;
    std::string readOnly;  // non-empty: why the table is read-only
    std::string noKey;     // non-empty: why updates and deletes are unavailable

    bool insertable() const { return readOnly.empty(); }
    bool keyed() const { return readOnly.empty() && noKey.empty() && !key.empty(); }

    const Column* column(const std::string& name) const {
        const auto found = std::ranges::find(columns, name, &Column::name);
        return found == columns.end() ? nullptr : &*found;
    }

    // Insert: every column but generated ones. Update: also not the key, as PostgreSQL's dialog.
    std::vector<Column> assignable(Kind kind) const {
        std::vector<Column> fields;
        for (const auto& c : columns)
            if (!c.generated && (kind == Kind::insert || !c.key)) fields.push_back(c);
        return fields;
    }

    std::string generatedNote() const {
        std::string names;
        for (const auto& c : columns) if (c.generated) names += (names.empty() ? "" : ", ") + c.name;
        return names.empty() ? "" : "Generated columns (" + names + ") are computed by the database and can't be assigned.";
    }
};

struct Assignment {
    std::string column;
    std::optional<std::string> value;  // nullopt: SQL NULL
    bool operator==(const Assignment&) const = default;
};

using Field = std::pair<std::string, Cell>;

struct Change {
    Kind kind = Kind::insert;
    std::string table;
    std::vector<Assignment> values;  // insert: the assigned columns (the rest use defaults); update: the changed ones
    std::vector<Field> key;          // update and delete: the key values, exact
    std::vector<Field> original;     // update and delete: the whole row as it was re-read when staged

    bool sameRow(const Change& other) const {
        return kind != Kind::insert && other.kind != Kind::insert && table == other.table && key == other.key;
    }

    const Cell* originalValue(const std::string& name) const {
        const auto found = std::ranges::find(original, name, &Field::first);
        return found == original.end() ? nullptr : &found->second;
    }

    static std::string shown(const std::optional<std::string>& value) {
        if (!value) return "NULL";
        return Cell::text(*value).parameter();
    }

    // "name = old → new" for an update, "name = value" for an insert.
    std::string reviewValues() const {
        if (kind == Kind::remove) return "The row is deleted.";
        if (values.empty()) return kind == Kind::insert ? "Use column defaults" : "No changed values";
        std::string text;
        for (const auto& value : values) {
            if (!text.empty()) text += "\n";
            text += value.column + " = ";
            if (kind == Kind::update)
                if (const auto prior = originalValue(value.column)) text += (prior->type == Cell::Type::text ? prior->parameter() : prior->display()) + " → ";
            text += shown(value.value);
        }
        return text;
    }

    std::string reviewOriginal() const {
        std::string text;
        for (const auto& [name, cell] : original) text += (text.empty() ? "" : "\n") + name + " = " + (cell.type == Cell::Type::text ? cell.parameter() : cell.display());
        return text;
    }

    std::string caption(size_t number) const {
        return std::to_string(number) + ". " + kindName(kind) + " · " + table;
    }
};

// One statement as it will run: the SQL with ? placeholders and each parameter as it is bound.
struct Statement {
    std::string sql;
    std::vector<std::string> parameters;

    std::string text() const {
        std::string out = sql;
        for (size_t i = 0; i < parameters.size(); ++i) out += "\n  ?" + std::to_string(i + 1) + " = " + parameters[i];
        return out;
    }
};

// "3 pending changes · 2 inserts · 1 delete · nothing has been written yet", the Windows and macOS wording.
inline std::string summary(const std::vector<Change>& changes) {
    if (changes.empty()) return "No pending changes";
    const auto count = [&](Kind kind, const char* noun) {
        const auto n = std::ranges::count(changes, kind, &Change::kind);
        return n == 0 ? std::string() : " · " + std::to_string(n) + " " + noun + (n == 1 ? "" : "s");
    };
    return std::to_string(changes.size()) + " pending change" + (changes.size() == 1 ? "" : "s") +
        count(Kind::insert, "insert") + count(Kind::update, "edit") + count(Kind::remove, "delete") + " · nothing has been written yet";
}

inline std::string applyLabel(size_t count) {
    return "Apply " + std::to_string(count) + (count == 1 ? " change" : " changes");
}

inline std::string committed(size_t count) {
    return "Committed " + std::to_string(count) + (count == 1 ? " change" : " changes");
}

// A statement that didn't change exactly one row: the batch is rolled back whole.
inline std::runtime_error conflict(const Change& change, long long matched) {
    return std::runtime_error(std::string(kindName(change.kind)) + " on " + change.table + " matched " + std::to_string(matched) +
        " rows: a row may have changed; the entire batch was rolled back.");
}

// Engines that can't apply a batch in one transaction (Cassandra and ScyllaDB) write change by change and stop at the
// first conflict or error with this: the first `applied` changes were written and stay written, the view keeps the rest
// staged, and the message says what was and wasn't written.
struct PartialApply : std::runtime_error {
    size_t applied = 0;
    PartialApply(const std::string& message, size_t written) : std::runtime_error(message), applied(written) {}
};

inline std::runtime_error denied(const std::string& table, const std::string& detail) {
    return std::runtime_error("This account can't write to the table " + table + "; the entire batch was rolled back. " + detail);
}

// The reasons a table is read-only, in the same words for every engine.
inline std::string viewReason() { return "Views are read-only here. Row edits are staged for base tables only."; }
inline std::string virtualReason() { return "Virtual tables are read-only here. Row edits are staged for ordinary tables only."; }
inline std::string engineReason(const std::string& engine) {
    return "This table uses the " + engine + " storage engine, which can't roll back a batch, so it is read-only here. Row edits need a transactional engine such as InnoDB.";
}

}  // namespace EngineChanges
