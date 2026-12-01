#pragma once

// Reviewed row edits for Cassandra and ScyllaDB (README, Cassandra and ScyllaDB row edits): the part that needs no
// server, as the Windows edition's CqlEdits.cs. Values travel as exact CQL literals. The workspace reads them with
// toJson(), which the server writes the same way for every edition, and fromJson turns that into a literal; what
// someone types is read against the column's type by normalize and written back out in one canonical form, so nothing
// typed reaches a statement except a value of that type. Text columns are edited as plain text, every other column as
// a CQL literal. Each change runs as one lightweight transaction (statement).

#include "engine_changes.hpp"

#include <gio/gio.h>
#include <glib.h>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace CqlEdits {

// A value that doesn't fit its type, said in words for the row dialog.
struct Problem : std::runtime_error { using std::runtime_error::runtime_error; };

inline bool matches(const char* pattern, const std::string& text, GRegexCompileFlags flags = G_REGEX_DEFAULT) {
    return g_regex_match_simple(pattern, text.c_str(), flags, G_REGEX_MATCH_DEFAULT);
}

inline const std::vector<std::string>& natives() {
    static const std::vector<std::string> names{"ascii", "bigint", "blob", "boolean", "counter", "date", "decimal", "double", "duration", "float",
        "inet", "int", "smallint", "text", "time", "timestamp", "timeuuid", "tinyint", "uuid", "varchar", "varint"};
    return names;
}

inline std::string quote(const std::string& text) {
    std::string out = "'";
    for (char c : text) { if (c == '\'') out += '\''; out += c; }
    return out + "'";
}

inline std::string identifier(const std::string& name) {
    std::string out = "\"";
    for (char c : name) { if (c == '"') out += '"'; out += c; }
    return out + "\"";
}

// A user-defined type's field name as a literal writes it: bare when it is a plain lowercase name, quoted otherwise.
inline std::string fieldName(const std::string& name) { return matches("^[a-z][a-z0-9_]*$", name) ? name : identifier(name); }

// "an int", "a double".
inline std::string article(const std::string& type) {
    return (!type.empty() && std::string("aeio").find(type[0]) != std::string::npos ? "an " : "a ") + type;
}

// 1234567 as "1,234,567", as the Windows edition's N0.
inline std::string grouped(long long number) {
    const bool negative = number < 0;
    auto digits = std::to_string(number);
    if (negative) digits.erase(0, 1);
    std::string out;
    for (size_t i = 0; i < digits.size(); ++i) {
        if (i > 0 && (digits.size() - i) % 3 == 0) out += ',';
        out += digits[i];
    }
    return (negative ? "-" : "") + out;
}

// A column type as system_schema names it: a native type, a collection, a tuple, a vector or a user-defined type.
struct Type {
    std::string name;
    std::vector<Type> arguments;
    int size = 0;

    bool isText() const { return name == "text" || name == "varchar" || name == "ascii"; }
    bool isNative() const { return std::ranges::find(natives(), name) != natives().end(); }
    bool isUserType() const { return !isNative() && name != "list" && name != "set" && name != "map" && name != "tuple" && name != "vector"; }
    std::string text() const {
        if (name == "vector") return "vector<" + arguments[0].text() + ", " + std::to_string(size) + ">";
        if (!arguments.empty()) {
            std::string out = name + "<";
            for (size_t i = 0; i < arguments.size(); ++i) out += (i ? ", " : "") + arguments[i].text();
            return out + ">";
        }
        return isUserType() ? identifier(name) : name;
    }
};

struct Field { std::string name; Type type; };
// The keyspace's user-defined types by name, each with its fields in order.
using UserTypes = std::map<std::string, std::vector<Field>>;

namespace detail {
inline void space(const std::string& text, size_t& at) { while (at < text.size() && g_ascii_isspace(text[at])) ++at; }

inline Type typeAt(const std::string& text, size_t& at) {
    const auto bad = [&] { return Problem("The column type " + text + " couldn't be read."); };
    space(text, at);
    std::string name;
    if (at < text.size() && text[at] == '"') {
        for (++at;; ++at) {
            if (at >= text.size()) throw bad();
            if (text[at] == '"') { if (at + 1 < text.size() && text[at + 1] == '"') { name += '"'; ++at; continue; } ++at; break; }
            name += text[at];
        }
    } else {
        const auto start = at;
        while (at < text.size() && (g_ascii_isalnum(text[at]) || text[at] == '_' || text[at] == '.')) ++at;
        if (at == start) throw bad();
        name = text.substr(start, at - start);
        auto lower = name;
        for (auto& c : lower) c = static_cast<char>(g_ascii_tolower(c));
        if (std::ranges::find(natives(), lower) != natives().end() || lower == "list" || lower == "set" || lower == "map" || lower == "tuple" ||
            lower == "vector" || lower == "frozen") name = lower;
    }
    space(text, at);
    if (at >= text.size() || text[at] != '<') return {name, {}, 0};
    ++at;
    std::vector<Type> arguments;
    int size = 0;
    while (true) {
        space(text, at);
        if (name == "vector" && arguments.size() == 1) {
            const auto start = at;
            while (at < text.size() && g_ascii_isdigit(text[at])) ++at;
            if (at == start || at - start > 9) throw bad();
            size = std::stoi(text.substr(start, at - start));
            if (size <= 0) throw bad();
        } else arguments.push_back(typeAt(text, at));
        space(text, at);
        if (at < text.size() && text[at] == ',') { ++at; continue; }
        if (at < text.size() && text[at] == '>') { ++at; break; }
        throw bad();
    }
    if (name == "frozen") { if (arguments.size() != 1) throw bad(); return arguments[0]; }
    const int expected = name == "list" || name == "set" || name == "vector" ? 1 : name == "map" ? 2 : name == "tuple" ? -1 : 0;
    if (expected == 0 || (expected > 0 && static_cast<int>(arguments.size()) != expected) || arguments.empty()) throw bad();
    return {name, std::move(arguments), size};
}
}  // namespace detail

// Reads a type as system_schema writes it, like frozen<map<text, frozen<address>>>; frozen is dropped.
inline Type parseType(const std::string& text) {
    size_t at = 0;
    auto type = detail::typeAt(text, at);
    detail::space(text, at);
    if (at != text.size()) throw Problem("The column type " + text + " couldn't be read.");
    return type;
}

// Why a column's type can't be edited here, or empty.
inline std::string unsupported(const Type& type, const UserTypes& types) {
    if (type.name == "counter") return "counter";
    if (type.isUserType()) {
        const auto found = types.find(type.name);
        if (found == types.end()) return "the type " + type.name + ", which this keyspace doesn't define";
        for (const auto& field : found->second) if (auto inner = unsupported(field.type, types); !inner.empty()) return inner;
    }
    for (const auto& argument : type.arguments) if (auto inner = unsupported(argument, types); !inner.empty()) return inner;
    return "";
}

// One column of a table as edits see it. kind is system_schema's: partition_key, clustering, static or regular.
struct Column {
    std::string name, kind, typeName;
    Type type;
    bool key() const { return kind == "partition_key" || kind == "clustering"; }
};

// A table's columns in the order SELECT * returns them (partition key, clustering, then the rest by name).
struct Shape {
    std::string table;
    std::vector<Column> columns;
    UserTypes types;

    std::vector<Column> partition() const { std::vector<Column> out; for (const auto& c : columns) if (c.kind == "partition_key") out.push_back(c); return out; }
    std::vector<Column> primaryKey() const { std::vector<Column> out; for (const auto& c : columns) if (c.key()) out.push_back(c); return out; }
    const Column* find(const std::string& name) const {
        const auto found = std::ranges::find(columns, name, &Column::name);
        return found == columns.end() ? nullptr : &*found;
    }

    struct Raw { std::string name, kind; int position; std::string type; };
    static std::vector<Column> ordered(std::vector<Raw> raw) {
        std::vector<Column> out;
        const auto add = [&](const char* kind, bool byPosition) {
            std::vector<Raw> part;
            for (const auto& c : raw) if (kind ? c.kind == kind : c.kind != "partition_key" && c.kind != "clustering") part.push_back(c);
            if (byPosition) std::ranges::stable_sort(part, {}, &Raw::position);
            else std::ranges::stable_sort(part, {}, &Raw::name);
            for (const auto& c : part) out.push_back({c.name, c.kind, c.type, parseType(c.type)});
        };
        add("partition_key", true);
        add("clustering", true);
        add(nullptr, false);
        return out;
    }
};

// An example literal for a type, for the message when a typed value doesn't fit.
inline std::string example(const Type& type, const UserTypes& types) {
    const auto& n = type.name;
    if (type.isText()) return "'text'";
    if (n == "tinyint" || n == "smallint" || n == "int" || n == "bigint" || n == "varint" || n == "counter") return "42";
    if (n == "float" || n == "double") return "2.5";
    if (n == "decimal") return "19.99";
    if (n == "boolean") return "true";
    if (n == "uuid") return "5b6962dd-3f90-4c93-8f61-eabfb4a03e57";
    if (n == "timeuuid") return "50554d6e-29bb-11e5-b345-feff819cdc9f";
    if (n == "blob") return "0xcafe";
    if (n == "timestamp") return "'2024-03-01 10:15:30.000+0000'";
    if (n == "date") return "'2024-03-01'";
    if (n == "time") return "'08:30:00'";
    if (n == "inet") return "'10.0.0.1'";
    if (n == "duration") return "1h30m";
    if (n == "list" || n == "vector") return "[" + example(type.arguments[0], types) + "]";
    if (n == "set") return "{" + example(type.arguments[0], types) + "}";
    if (n == "map") return "{" + example(type.arguments[0], types) + ": " + example(type.arguments[1], types) + "}";
    if (n == "tuple") {
        std::string out = "(";
        for (size_t i = 0; i < type.arguments.size(); ++i) out += (i ? ", " : "") + example(type.arguments[i], types);
        return out + ")";
    }
    const auto found = types.find(n);
    return found != types.end() && !found->second.empty() ? "{" + fieldName(found->second[0].name) + ": " + example(found->second[0].type, types) + "}" : "{field: value}";
}

namespace detail {
constexpr const char* integerPattern = "^-?[0-9]+$";
constexpr const char* decimalPattern = R"(^-?([0-9]+(\.[0-9]*)?|\.[0-9]+)([eE][-+]?[0-9]+)?$)";

inline std::string textLiteral(const std::string& text, const Type& type) {
    if (type.name == "ascii" && std::ranges::any_of(text, [](char c) { return static_cast<unsigned char>(c) > 127; }))
        throw Problem("an ascii column takes only ASCII characters");
    return quote(text);
}

inline bool fitsWhole(const std::string& text, long long low, long long high) {
    if (!matches(integerPattern, text) || text.size() > 20) return false;
    errno = 0;
    char* end{};
    const auto value = std::strtoll(text.c_str(), &end, 10);
    return errno == 0 && *end == '\0' && value >= low && value <= high;
}

// A scalar's text as its canonical literal; quoted says it came from inside quotes.
inline std::string scalar(const Type& type, const std::string& text, bool quoted) {
    const auto& n = type.name;
    if (type.isText()) {
        if (!quoted) throw Problem("text goes in single quotes, like 'text'");
        return textLiteral(text, type);
    }
    if (n == "timestamp") {
        if (!quoted) {
            if (matches(integerPattern, text)) return text;
            throw Problem("a timestamp goes in quotes, like '2024-03-01 10:15:30.000+0000'");
        }
        if (!matches(R"(^[0-9]{4}-[0-9]{2}-[0-9]{2}([ T][0-9]{2}:[0-9]{2}(:[0-9]{2}(\.[0-9]{1,9})?)?)? ?(Z|[+-][0-9]{2}:?[0-9]{2})?$)", text))
            throw Problem("a timestamp reads like 2024-03-01 10:15:30.000+0000");
        if (text.ends_with('Z')) {
            auto body = text.substr(0, text.size() - 1);
            while (!body.empty() && body.back() == ' ') body.pop_back();
            return quote(body + "+0000");
        }
        return quote(text);
    }
    if (n == "date") {
        if (!quoted || !matches("^[0-9]{4}-[0-9]{2}-[0-9]{2}$", text)) throw Problem("a date reads like '2024-03-01'");
        return quote(text);
    }
    if (n == "time") {
        if (!quoted) {
            if (matches("^[0-9]+$", text)) return text;
            throw Problem("a time reads like '08:30:00' or '08:30:00.250'");
        }
        if (!matches(R"(^[0-9]{2}:[0-9]{2}:[0-9]{2}(\.[0-9]{1,9})?$)", text)) throw Problem("a time reads like '08:30:00' or '08:30:00.250'");
        return quote(text);
    }
    if (n == "inet") {
        std::unique_ptr<GInetAddress, decltype(&g_object_unref)> address(
            quoted && matches("^[0-9a-fA-F:.]+$", text) ? g_inet_address_new_from_string(text.c_str()) : nullptr, g_object_unref);
        if (!address) throw Problem("an inet is an IP address like '10.0.0.1' or '::1'");
        return quote(text);
    }
    if (quoted) throw Problem(article(type.text()) + " isn't quoted, like " + example(type, {}));
    if (n == "tinyint" || n == "smallint" || n == "int" || n == "bigint") {
        const long long low = n == "tinyint" ? -128 : n == "smallint" ? -32768 : n == "int" ? INT32_MIN : INT64_MIN;
        const long long high = n == "tinyint" ? 127 : n == "smallint" ? 32767 : n == "int" ? INT32_MAX : INT64_MAX;
        if (!fitsWhole(text, low, high)) throw Problem(article(n) + " is a whole number from " + grouped(low) + " to " + grouped(high));
        return text;
    }
    if (n == "varint") { if (!matches(integerPattern, text)) throw Problem("a varint is a whole number"); return text; }
    if (n == "decimal") { if (!matches(decimalPattern, text)) throw Problem("a decimal is a number like 19.99"); return text; }
    if (n == "float" || n == "double") {
        if (matches(decimalPattern, text) || text == "NaN" || text == "Infinity" || text == "-Infinity") return text;
        throw Problem(article(n) + " is a number like 2.5, NaN or Infinity");
    }
    if (n == "boolean") {
        if (g_ascii_strcasecmp(text.c_str(), "true") == 0) return "true";
        if (g_ascii_strcasecmp(text.c_str(), "false") == 0) return "false";
        throw Problem("a boolean is true or false");
    }
    if (n == "uuid" || n == "timeuuid") {
        if (!matches("^[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$", text))
            throw Problem(article(n) + " reads like " + example(type, {}));
        if (n == "timeuuid" && text[14] != '1') throw Problem("a timeuuid is a version 1 UUID (its 13th digit is 1)");
        auto lower = text;
        for (auto& c : lower) c = static_cast<char>(g_ascii_tolower(c));
        return lower;
    }
    if (n == "blob") {
        if (!matches("^0[xX]([0-9a-fA-F]{2})*$", text)) throw Problem("a blob is 0x and two hex digits for each byte, like 0xcafe");
        auto lower = "0x" + text.substr(2);
        for (auto& c : lower) c = static_cast<char>(g_ascii_tolower(c));
        return lower;
    }
    if (n == "duration") {
        if (matches("^-?([0-9]+(mo|ms|us|µs|ns|y|w|d|h|m|s))+$", text, G_REGEX_CASELESS) ||
            matches("^-?P(?=[0-9T])([0-9]+Y)?([0-9]+M)?([0-9]+W)?([0-9]+D)?(T(?=[0-9])([0-9]+H)?([0-9]+M)?([0-9]+S)?)?$", text)) return text;
        throw Problem("a duration reads like 1h30m or 2d");
    }
    if (n == "counter") throw Problem("a counter can't be set; it only changes by increments");
    throw Problem(article(type.text()) + " isn't a single value");
}

// Reads one literal against a type, and writes it back out canonically.
class LiteralReader {
    const std::string& text;
    const UserTypes& types;
    size_t at = 0;

    Problem problem(const std::string& why) const { return Problem(why + " (at character " + std::to_string(std::min(at, text.size()) + 1) + ")"); }
    void skip() { while (at < text.size() && g_ascii_isspace(text[at])) ++at; }
    bool take(char c) { skip(); if (at < text.size() && text[at] == c) { ++at; return true; } return false; }
    void expect(char c, const std::string& what) { if (!take(c)) throw problem("expected " + what); }
    std::string quoted(char mark) {
        std::string out;
        for (++at;; ++at) {
            if (at >= text.size()) throw problem(mark == '\'' ? "a quoted value isn't closed" : "a quoted field name isn't closed");
            if (text[at] == mark) { if (at + 1 < text.size() && text[at + 1] == mark) { out += mark; ++at; continue; } ++at; return out; }
            out += text[at];
        }
    }
    std::string token() {
        skip();
        const auto start = at;
        while (at < text.size() && !g_ascii_isspace(text[at]) && std::string(",;:[]{}()'\"").find(text[at]) == std::string::npos) ++at;
        return text.substr(start, at - start);
    }
    std::vector<std::string> items(char close, const std::function<std::string()>& item) {
        std::vector<std::string> out;
        if (take(close)) return out;
        while (true) {
            out.push_back(item());
            if (take(',')) continue;
            expect(close, std::string(1, close) + " or a comma");
            return out;
        }
    }
    static std::string join(const std::vector<std::string>& items) {
        std::string out;
        for (size_t i = 0; i < items.size(); ++i) out += (i ? ", " : "") + items[i];
        return out;
    }

public:
    LiteralReader(const std::string& source, const UserTypes& known) : text(source), types(known) {}

    void end() { skip(); if (at != text.size()) throw problem("unexpected text after the value"); }

    std::string value(const Type& type, bool nullable) {
        skip();
        if (at >= text.size()) throw problem("expected " + article(type.text()) + " value");
        const auto start = at;
        if (nullable && (text[at] == 'n' || text[at] == 'N') && g_ascii_strcasecmp(token().c_str(), "null") == 0) return "null";
        at = start;
        const auto& n = type.name;
        if (n == "list" || n == "vector") {
            expect('[', "[ to start a list");
            const auto list = items(']', [&] { return value(type.arguments[0], false); });
            if (n == "vector" && static_cast<int>(list.size()) != type.size)
                throw problem(article(type.text()) + " holds exactly " + grouped(type.size) + " numbers, not " + grouped(static_cast<long long>(list.size())));
            return "[" + join(list) + "]";
        }
        if (n == "set") {
            expect('{', "{ to start a set");
            return "{" + join(items('}', [&] { return value(type.arguments[0], false); })) + "}";
        }
        if (n == "map") {
            expect('{', "{ to start a map");
            return "{" + join(items('}', [&] {
                auto key = value(type.arguments[0], false);
                expect(':', ": between a key and its value");
                return key + ": " + value(type.arguments[1], false);
            })) + "}";
        }
        if (n == "tuple") {
            expect('(', "( to start a tuple");
            size_t index = 0;
            const auto count = grouped(static_cast<long long>(type.arguments.size()));
            const auto list = items(')', [&] {
                if (index >= type.arguments.size()) throw problem("this tuple has " + count + " values");
                return value(type.arguments[index++], true);
            });
            if (list.size() != type.arguments.size()) throw problem("this tuple has " + count + " values, not " + grouped(static_cast<long long>(list.size())));
            return "(" + join(list) + ")";
        }
        if (type.isUserType()) {
            const auto found = types.find(n);
            if (found == types.end()) throw problem("the type " + n + " isn't defined in this keyspace");
            const auto& fields = found->second;
            expect('{', "{ to start a " + n);
            std::map<std::string, std::string> set;
            items('}', [&] {
                skip();
                std::string name;
                if (at < text.size() && text[at] == '"') name = quoted('"');
                else { name = token(); for (auto& c : name) c = static_cast<char>(g_ascii_tolower(c)); }
                const auto field = std::ranges::find(fields, name, &Field::name);
                if (field == fields.end()) throw problem(n + " has no field " + name);
                if (set.contains(name)) throw problem(name + " is given twice");
                expect(':', ": after the field name");
                set[name] = value(field->type, true);
                return std::string();
            });
            std::vector<std::string> out;
            for (const auto& field : fields) if (set.contains(field.name)) out.push_back(fieldName(field.name) + ": " + set[field.name]);
            return "{" + join(out) + "}";
        }
        skip();
        if (at < text.size() && text[at] == '\'') return scalar(type, quoted('\''), true);
        const auto word = token();
        if (word.empty()) throw problem("expected " + article(type.text()) + " value");
        try { return scalar(type, word, false); }
        catch (const Problem& error) { at = start; throw problem(error.what()); }
    }
};
}  // namespace detail

// A typed value as the exact literal of its type, or a Problem saying why it doesn't fit. At the top of a column's
// value a timestamp, date, time or inet may be typed without its quotes.
inline std::string normalize(const std::string& input, const Type& type, const UserTypes& types) {
    auto trimmed = input;
    while (!trimmed.empty() && g_ascii_isspace(trimmed.back())) trimmed.pop_back();
    trimmed.erase(0, std::min(trimmed.size(), trimmed.find_first_not_of(" \t\r\n\f\v")));
    const auto& n = type.name;
    if ((n == "timestamp" || n == "date" || n == "time" || n == "inet") && !trimmed.empty() && trimmed[0] != '\'' &&
        !((n == "timestamp" || n == "time") && matches(detail::integerPattern, trimmed)))
        return detail::scalar(type, trimmed, true);
    if (g_ascii_strcasecmp(trimmed.c_str(), "null") == 0) throw Problem("to remove the value, choose SQL NULL instead of typing null");
    detail::LiteralReader reader(trimmed, types);
    auto value = reader.value(type, false);
    reader.end();
    return value;
}

// A column's value in the form the row dialog edits it: text columns as their text, others as their literal.
inline std::optional<std::string> editForm(const std::string& literal, const Type& type) {
    if (literal == "null") return std::nullopt;
    if (!type.isText() || literal.size() < 2 || literal.front() != '\'' || literal.back() != '\'') return literal;
    std::string out;
    for (size_t i = 1; i + 1 < literal.size(); ++i) { out += literal[i]; if (literal[i] == '\'' && literal[i + 1] == '\'') ++i; }
    return out;
}

// The literal a column's edited value stands for (nullopt is CQL null).
inline std::string literal(const std::optional<std::string>& edited, const Type& type, const UserTypes& types) {
    if (!edited) return "null";
    return type.isText() ? detail::textLiteral(*edited, type) : normalize(*edited, type, types);
}

// ---- Values read with toJson() ----

// JSON as toJson() writes it, with numbers kept as their text (a varint or a decimal can't round-trip a double).
struct Json {
    enum class Kind { null, boolean, number, string, array, object };
    Kind kind = Kind::null;
    std::string text;  // a number's text, a string's value, "true" or "false"
    std::vector<Json> items;
    std::vector<std::pair<std::string, Json>> fields;

    static Json parse(const std::string& source) {
        size_t at = 0;
        auto value = read(source, at);
        detail::space(source, at);
        if (at != source.size()) throw Problem("the server's JSON couldn't be read");
        return value;
    }

private:
    static Problem bad() { return Problem("the server's JSON couldn't be read"); }
    static void utf8(std::string& out, uint32_t code) {
        char buffer[8];
        const auto length = g_unichar_to_utf8(code, buffer);
        out.append(buffer, static_cast<size_t>(length));
    }
    static uint32_t hex4(const std::string& s, size_t& at) {
        if (at + 4 > s.size()) throw bad();
        uint32_t code = 0;
        for (int i = 0; i < 4; ++i) {
            const auto digit = g_ascii_xdigit_value(s[at++]);
            if (digit < 0) throw bad();
            code = code * 16 + static_cast<uint32_t>(digit);
        }
        return code;
    }
    static std::string string(const std::string& s, size_t& at) {
        std::string out;
        for (++at;;) {
            if (at >= s.size()) throw bad();
            const char c = s[at++];
            if (c == '"') return out;
            if (c != '\\') { out += c; continue; }
            if (at >= s.size()) throw bad();
            switch (const char e = s[at++]) {
                case '"': case '\\': case '/': out += e; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'n': out += '\n'; break;
                case 'r': out += '\r'; break;
                case 't': out += '\t'; break;
                case 'u': {
                    auto code = hex4(s, at);
                    if (code >= 0xD800 && code <= 0xDBFF && at + 1 < s.size() && s[at] == '\\' && s[at + 1] == 'u') {
                        at += 2;
                        const auto low = hex4(s, at);
                        code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
                    }
                    utf8(out, code);
                    break;
                }
                default: throw bad();
            }
        }
    }
    static Json read(const std::string& s, size_t& at) {
        detail::space(s, at);
        if (at >= s.size()) throw bad();
        Json value;
        const char c = s[at];
        if (c == '{') {
            value.kind = Kind::object;
            ++at;
            detail::space(s, at);
            if (at < s.size() && s[at] == '}') { ++at; return value; }
            while (true) {
                detail::space(s, at);
                if (at >= s.size() || s[at] != '"') throw bad();
                auto name = string(s, at);
                detail::space(s, at);
                if (at >= s.size() || s[at++] != ':') throw bad();
                value.fields.emplace_back(std::move(name), read(s, at));
                detail::space(s, at);
                if (at < s.size() && s[at] == ',') { ++at; continue; }
                if (at < s.size() && s[at] == '}') { ++at; return value; }
                throw bad();
            }
        }
        if (c == '[') {
            value.kind = Kind::array;
            ++at;
            detail::space(s, at);
            if (at < s.size() && s[at] == ']') { ++at; return value; }
            while (true) {
                value.items.push_back(read(s, at));
                detail::space(s, at);
                if (at < s.size() && s[at] == ',') { ++at; continue; }
                if (at < s.size() && s[at] == ']') { ++at; return value; }
                throw bad();
            }
        }
        if (c == '"') { value.kind = Kind::string; value.text = string(s, at); return value; }
        const auto start = at;
        while (at < s.size() && std::string(",]} \t\r\n").find(s[at]) == std::string::npos) ++at;
        value.text = s.substr(start, at - start);
        if (value.text == "null") value.kind = Kind::null;
        else if (value.text == "true" || value.text == "false") value.kind = Kind::boolean;
        // Java writes NaN and the infinities of float and double bare, outside JSON.
        else if (matches(detail::decimalPattern, value.text) || value.text == "NaN" || value.text == "Infinity" || value.text == "-Infinity") value.kind = Kind::number;
        else throw bad();
        return value;
    }
};

namespace detail {
inline bool jsonString(const Type& type) {
    const auto& n = type.name;
    return type.isText() || n == "uuid" || n == "timeuuid" || n == "timestamp" || n == "date" || n == "time" || n == "inet" || n == "blob" || n == "duration";
}

// A string toJson() wrote for a scalar, as its literal.
inline std::string jsonScalar(const std::string& text, const Type& type) {
    if (type.isText()) return textLiteral(text, type);
    const auto& n = type.name;
    return scalar(type, text, n == "timestamp" || n == "date" || n == "time" || n == "inet");
}

inline std::string fromJson(const Json& value, const Type& type, const UserTypes& types);

// A map key from toJson(): JSON object keys are strings, so a non-string key is its JSON text inside one.
inline std::string mapKey(const std::string& key, const Type& type, const UserTypes& types) {
    return jsonString(type) ? jsonScalar(key, type) : fromJson(Json::parse(key), type, types);
}

inline std::string fromJson(const Json& value, const Type& type, const UserTypes& types) {
    using Kind = Json::Kind;
    if (value.kind == Kind::null) return "null";
    const auto& n = type.name;
    const auto join = [](const std::vector<std::string>& items) {
        std::string out;
        for (size_t i = 0; i < items.size(); ++i) out += (i ? ", " : "") + items[i];
        return out;
    };
    const auto wrong = [&] { return Problem("the server's JSON for " + article(type.text()) + " couldn't be read"); };
    if (n == "list" || n == "vector" || n == "set") {
        if (value.kind != Kind::array) throw wrong();
        std::vector<std::string> items;
        for (const auto& item : value.items) items.push_back(fromJson(item, type.arguments[0], types));
        return n == "set" ? "{" + join(items) + "}" : "[" + join(items) + "]";
    }
    if (n == "map") {
        if (value.kind != Kind::object) throw wrong();
        std::vector<std::string> items;
        for (const auto& [key, item] : value.fields) items.push_back(mapKey(key, type.arguments[0], types) + ": " + fromJson(item, type.arguments[1], types));
        return "{" + join(items) + "}";
    }
    if (n == "tuple") {
        if (value.kind != Kind::array || value.items.size() != type.arguments.size()) throw wrong();
        std::vector<std::string> items;
        for (size_t i = 0; i < value.items.size(); ++i) items.push_back(fromJson(value.items[i], type.arguments[i], types));
        return "(" + join(items) + ")";
    }
    if (type.isUserType()) {
        const auto found = types.find(n);
        if (found == types.end()) throw Problem("the type " + n + " isn't defined in this keyspace");
        if (value.kind != Kind::object) throw wrong();
        std::vector<std::string> items;
        for (const auto& [name, item] : value.fields) {
            const auto field = std::ranges::find(found->second, name, &Field::name);
            if (field == found->second.end()) throw Problem(n + " has no field " + name);
            items.push_back(fieldName(field->name) + ": " + fromJson(item, field->type, types));
        }
        return "{" + join(items) + "}";
    }
    if (value.kind == Kind::string) return jsonScalar(value.text, type);
    if (value.kind == Kind::array || value.kind == Kind::object) throw wrong();
    return scalar(type, value.text, false);
}
}  // namespace detail

// The exact literal of a value the server wrote with toJson() (nullopt is SQL null), checked against the column's type.
inline std::string fromJson(const std::optional<std::string>& json, const Type& type, const UserTypes& types) {
    if (!json) return "null";
    return detail::fromJson(Json::parse(*json), type, types);
}

// ---- Statements ----

using EngineChanges::Cell;
using EngineChanges::Change;
using EngineChanges::Kind;

// A cell in the form row edits keep it: text columns as text cells holding the text, every other column as an integer
// cell holding its literal (so the review shows it bare), and null.
inline Cell cell(const std::optional<std::string>& edited, const Type& type) {
    if (!edited) return Cell::null();
    return type.isText() ? Cell::text(*edited) : Cell{Cell::Type::integer, *edited};
}

inline std::optional<std::string> edited(const Cell* cell) {
    if (!cell || cell->type == Cell::Type::null) return std::nullopt;
    return cell->bytes;
}

inline const std::optional<std::string>* assigned(const Change& change, const std::string& column) {
    const auto found = std::ranges::find(change.values, column, &EngineChanges::Assignment::column);
    return found == change.values.end() ? nullptr : &found->value;
}

namespace detail {
inline std::string valueLiteral(const Column& column, const std::optional<std::string>& value, const UserTypes& types) {
    try { return literal(value, column.type, types); }
    catch (const Problem& error) { throw std::runtime_error(column.name + " is " + column.typeName + ": " + error.what() + "."); }
}

inline std::string condition(const Shape& shape, const Change& change, const Column& column) {
    return identifier(column.name) + " = " + valueLiteral(column, edited(change.originalValue(column.name)), shape.types);
}

inline std::string keyWhere(const Shape& shape, const Change& change, const std::vector<Column>& key) {
    std::string out;
    for (const auto& c : key) out += (out.empty() ? "" : " AND ") + condition(shape, change, c);
    return out;
}

inline std::string names(const std::vector<std::string>& items, const char* separator = ", ") {
    std::string out;
    for (size_t i = 0; i < items.size(); ++i) out += (i ? separator : "") + items[i];
    return out;
}
}  // namespace detail

// Why an insert with these columns can't be staged (a primary key column left out), or empty.
inline std::string checkInsert(const Shape& shape, const Change& change) {
    std::vector<std::string> missing;
    for (const auto& c : shape.primaryKey()) if (!assigned(change, c.name)) missing.push_back(c.name);
    if (missing.empty()) return "";
    return "An insert needs every primary key column; set " + detail::names(missing) + ". " + (missing.size() == 1 ? "It finds" : "They find") +
        " the row, and Cassandra and ScyllaDB have no defaults for them.";
}

// The one statement a change runs, a lightweight transaction: an insert IF NOT EXISTS; an edit IF each changed column
// still holds its original value (and, when those were all empty, a column that wasn't, so a deleted row isn't written
// again); a delete IF every regular column still holds its original value, or IF EXISTS.
inline std::string statement(const std::string& keyspace, const Shape& shape, const Change& change) {
    const auto table = identifier(keyspace) + "." + identifier(shape.table);
    for (const auto& value : change.values)
        if (!shape.find(value.column)) throw std::runtime_error(value.column + " is no longer a column of " + shape.table + ".");
    std::vector<Column> changed;
    for (const auto& c : shape.columns) if (assigned(change, c.name)) changed.push_back(c);
    if (change.kind == Kind::insert) {
        if (const auto missing = checkInsert(shape, change); !missing.empty()) throw std::runtime_error(missing);
        std::vector<std::string> columns, values;
        for (const auto& c : changed) {
            columns.push_back(identifier(c.name));
            values.push_back(detail::valueLiteral(c, *assigned(change, c.name), shape.types));
        }
        return "INSERT INTO " + table + " (" + detail::names(columns) + ") VALUES (" + detail::names(values) + ") IF NOT EXISTS";
    }
    if (change.kind == Kind::update) {
        if (changed.empty()) throw std::runtime_error("An edit needs at least one changed value.");
        for (const auto& c : changed) if (c.key()) throw std::runtime_error(c.name + " is part of the primary key, so an edit can't change it.");
        // Static columns belong to the partition: an edit of only those names the partition, not the row.
        const bool partitionOnly = std::ranges::all_of(changed, [](const Column& c) { return c.kind == "static"; });
        std::vector<std::string> sets, conditions;
        for (const auto& c : changed) {
            sets.push_back(identifier(c.name) + " = " + detail::valueLiteral(c, *assigned(change, c.name), shape.types));
            conditions.push_back(detail::condition(shape, change, c));
        }
        if (std::ranges::all_of(changed, [&](const Column& c) { return !edited(change.originalValue(c.name)); }))
            for (const auto& c : shape.columns)
                if (c.kind == (partitionOnly ? "static" : "regular") && !assigned(change, c.name) && edited(change.originalValue(c.name))) {
                    conditions.push_back(detail::condition(shape, change, c));
                    break;
                }
        return "UPDATE " + table + " SET " + detail::names(sets) + " WHERE " +
            detail::keyWhere(shape, change, partitionOnly ? shape.partition() : shape.primaryKey()) + " IF " + detail::names(conditions, " AND ");
    }
    std::vector<std::string> conditions;
    bool present = false;
    for (const auto& c : shape.columns)
        if (c.kind == "regular") {
            conditions.push_back(detail::condition(shape, change, c));
            present = present || edited(change.originalValue(c.name));
        }
    return "DELETE FROM " + table + " WHERE " + detail::keyWhere(shape, change, shape.primaryKey()) + " IF " +
        (present ? detail::names(conditions, " AND ") : std::string("EXISTS"));
}

// ---- What the review and the messages say ----

inline std::string guidance(const std::string& engine) {
    return engine + " applies the changes one at a time, in this order, each as a lightweight transaction (IF …) that is refused if the row changed since it was staged. "
        "Lightweight transactions across partitions can't be atomic, so the first conflict or error stops the batch and the changes before it stay written. "
        "A write is an upsert, and a delete writes a tombstone.";
}

inline const char* valueNote() {
    return "Text columns take the text as typed. Every other column takes a CQL literal, such as 42, 2.5, true, 0xcafe, 2024-03-01 10:15:30.000+0000 "
        "(dates, times and addresses may leave out their quotes), ['a', 'b'], {'a', 'b'}, {'key': 1}, (1, 'one') or {field: 'value'} for a user-defined type. "
        "An insert needs every primary key column; a column left out stays unset. SQL NULL removes the value with a tombstone.";
}

inline std::string shown(const std::optional<std::string>& value, const Column& column, const UserTypes& types) {
    try { return literal(value, column.type, types); }
    catch (const Problem&) { return value.value_or("null"); }
}

// The key of the row a change touches, as "depot = 'western', sequence = 2".
inline std::string keyText(const Shape& shape, const Change& change) {
    std::vector<std::string> parts;
    for (const auto& c : shape.primaryKey()) {
        const auto value = change.kind == Kind::insert ? (assigned(change, c.name) ? *assigned(change, c.name) : std::nullopt) : edited(change.originalValue(c.name));
        parts.push_back(c.name + " = " + shown(value, c, shape.types));
    }
    return detail::names(parts);
}

// Before → after for an edit, the values of an insert, and what a delete does.
inline std::string reviewValues(const std::string& engine, const Shape& shape, const Change& change) {
    const auto key = "Row: " + keyText(shape, change);
    if (change.kind == Kind::remove) return key + "\n" + engine + " will delete the row shown below by writing a tombstone.";
    std::vector<std::string> lines;
    bool staticOnly = true;
    for (const auto& c : shape.columns) {
        const auto value = assigned(change, c.name);
        if (!value) continue;
        staticOnly = staticOnly && c.kind == "static";
        lines.push_back(change.kind == Kind::insert ? c.name + " = " + shown(*value, c, shape.types)
            : c.name + " = " + shown(edited(change.originalValue(c.name)), c, shape.types) + " → " + shown(*value, c, shape.types));
    }
    if (change.kind == Kind::insert) return detail::names(lines, "\n") + "\nThis is an upsert, written only if no row has this key (IF NOT EXISTS).";
    return key + "\n" + detail::names(lines, "\n") + (staticOnly ? "\nStatic columns belong to the partition, so this changes them for every row of the partition." : "");
}

inline std::string written(size_t applied) {
    if (applied == 0) return "Nothing was written.";
    if (applied == 1) return "The change before it was written and stays written.";
    return "The " + grouped(static_cast<long long>(applied)) + " changes before it were written and stay written.";
}

inline std::string kept(size_t applied, size_t total) {
    return total - applied == 1 ? "1 unapplied change stays staged." : grouped(static_cast<long long>(total - applied)) + " unapplied changes stay staged.";
}

inline std::string which(const Shape& shape, const Change& change, size_t index, size_t total) {
    return "Change " + grouped(static_cast<long long>(index + 1)) + " of " + grouped(static_cast<long long>(total)) + " (" +
        (change.kind == Kind::insert ? "Insert" : change.kind == Kind::update ? "Update" : "Delete") + " on " + shape.table + ", " + keyText(shape, change) + ")";
}

// A change whose condition didn't hold; now is what the server says the checked columns hold now.
inline std::string conflict(const Shape& shape, const Change& change, size_t index, size_t total, const std::string& now) {
    return which(shape, change, index, total) + " was not applied: " +
        (change.kind == Kind::insert ? "a row with this key already exists" : "the row changed or was deleted since it was staged") +
        (now.empty() ? "" : " (now " + now + ")") + ". " + written(index) + " " + kept(index, total);
}

inline std::string failed(const Shape& shape, const Change& change, size_t index, size_t total, const std::string& why) {
    return which(shape, change, index, total) + " " + why + ". " + written(index) + " " + kept(index, total);
}

inline std::string denied(const Shape& shape, const Change& change, size_t index, size_t total, std::string detail) {
    while (!detail.empty() && detail.back() == '.') detail.pop_back();
    return "This account can't write to the table " + shape.table + " (" + detail + "). " + which(shape, change, index, total) + " was not applied. " +
        written(index) + " " + kept(index, total);
}

inline std::string stopped(size_t applied, size_t total) {
    return "Apply cancelled after " + grouped(static_cast<long long>(applied)) + " of " + grouped(static_cast<long long>(total)) + " changes. " +
        (applied == 0 ? "Nothing was written." : applied == 1 ? "The change applied was written and stays written." : "The changes applied were written and stay written.") +
        " " + kept(applied, total);
}

}  // namespace CqlEdits
