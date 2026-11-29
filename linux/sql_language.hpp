#pragma once

#include <algorithm>
#include <iterator>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace SQLLanguage {
enum class Kind { word, other, opaque, comment, number, semicolon };
enum class Syntax { keyword, string, comment, number, identifier };
struct Token { size_t start, end; Kind kind; };
struct Highlight { size_t start, end; Syntax syntax; };
struct Suggestion { std::string label, insertion, kind; };

inline const std::set<std::string> keywords = [] {
    std::istringstream text(
        "SELECT FROM WHERE JOIN LEFT RIGHT INNER OUTER FULL CROSS ON AS WITH RECURSIVE "
        "INSERT INTO VALUES UPDATE SET DELETE RETURNING CREATE ALTER DROP TABLE VIEW INDEX "
        "UNIQUE PRIMARY KEY FOREIGN REFERENCES NOT NULL DEFAULT AND OR IS DISTINCT BETWEEN IN "
        "EXISTS CASE WHEN THEN ELSE END GROUP BY ORDER ASC DESC LIMIT OFFSET HAVING UNION ALL "
        "EXCEPT INTERSECT OVER PARTITION FILTER EXPLAIN ANALYZE FORMAT JSON TRUE FALSE BEGIN "
        "COMMIT ROLLBACK TRANSACTION READ ONLY SHOW EXTENSION VECTOR HALFVEC LATERAL "
        "MATERIALIZED CONCURRENTLY COUNT SUM AVG MIN MAX COALESCE CAST TEXT INTEGER BOOLEAN "
        "TIMESTAMP NOW ILIKE LIKE ANY ARRAY");
    return std::set<std::string>(std::istream_iterator<std::string>(text), {});
}();

inline bool wordStart(unsigned char ch) {
    return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || ch == '_' || ch >= 128;
}

inline bool digit(unsigned char ch) { return ch >= '0' && ch <= '9'; }
inline bool wordPart(unsigned char ch) { return wordStart(ch) || digit(ch) || ch == '$'; }
inline bool space(unsigned char ch) { return ch == ' ' || (ch >= 9 && ch <= 13); }

inline std::string upper(std::string_view value) {
    std::string result(value);
    for (char& ch : result) if (ch >= 'a' && ch <= 'z') ch -= 'a' - 'A';
    return result;
}

inline size_t numberEnd(std::string_view sql, size_t start) {
    size_t cursor = start;
    auto consume = [&](const auto& valid) {
        while (cursor < sql.size()) {
            if (valid(sql[cursor])) ++cursor;
            else if (sql[cursor] == '_' && cursor + 1 < sql.size() && valid(sql[cursor + 1])) cursor += 2;
            else break;
        }
    };
    if (sql[start] == '0' && start + 2 < sql.size()) {
        const auto prefix = sql[start + 1] | 32;
        if (prefix == 'x' || prefix == 'o' || prefix == 'b') {
            cursor += 2;
            consume([prefix](unsigned char ch) {
                if (prefix == 'x') return digit(ch) || ((ch | 32) >= 'a' && (ch | 32) <= 'f');
                if (prefix == 'o') return ch >= '0' && ch <= '7';
                return ch == '0' || ch == '1';
            });
            if (cursor > start + 2) return cursor;
            cursor = start;
        }
    }
    consume(digit);
    if (cursor < sql.size() && sql[cursor] == '.' && (cursor + 1 == sql.size() || sql[cursor + 1] != '.')) {
        ++cursor;
        consume(digit);
    }
    if (cursor < sql.size() && (sql[cursor] | 32) == 'e') {
        const auto exponent = cursor++;
        if (cursor < sql.size() && (sql[cursor] == '+' || sql[cursor] == '-')) ++cursor;
        if (cursor < sql.size() && digit(sql[cursor])) consume(digit);
        else cursor = exponent;
    }
    return cursor;
}

inline std::vector<Token> tokens(std::string_view sql) {
    std::vector<Token> result;
    size_t index = 0;
    auto pair = [&](size_t pos, char first, char second) {
        return pos + 1 < sql.size() && sql[pos] == first && sql[pos + 1] == second;
    };
    while (index < sql.size()) {
        const auto start = index;
        const auto first = sql[index];
        if (space(first)) { ++index; continue; }
        auto kind = Kind::other;
        if (pair(index, '-', '-')) {
            index += 2;
            while (index < sql.size() && sql[index] != '\n' && sql[index] != '\r') ++index;
            kind = Kind::comment;
        } else if (pair(index, '/', '*')) {
            index += 2;
            int depth = 1;
            while (index < sql.size() && depth) {
                if (pair(index, '/', '*')) { index += 2; ++depth; }
                else if (pair(index, '*', '/')) { index += 2; --depth; }
                else ++index;
            }
            kind = Kind::comment;
        } else if (first == '\'' || first == '"') {
            bool escape = first == '\'' && start > 0 && (sql[start - 1] == 'e' || sql[start - 1] == 'E')
                && (start == 1 || !wordPart(sql[start - 2]));
            ++index;
            while (index < sql.size()) {
                if (escape && sql[index] == '\\') { index = std::min(index + 2, sql.size()); continue; }
                if (sql[index++] != first) continue;
                if (index == sql.size() || sql[index] != first) break;
                ++index;
            }
            kind = Kind::opaque;
        } else if (first == '$') {
            auto end = index + 1;
            if (end < sql.size() && wordStart(sql[end]))
                while (end < sql.size() && sql[end] != '$' && wordPart(sql[end])) ++end;
            if (end < sql.size() && sql[end] == '$') {
                auto mark = sql.substr(start, end - start + 1);
                auto close = sql.find(mark, end + 1);
                index = close == sql.npos ? sql.size() : close + mark.size();
                kind = Kind::opaque;
            } else {
                ++index;
                while (index < sql.size() && digit(sql[index])) ++index;
            }
        } else if (wordStart(first)) {
            ++index;
            while (index < sql.size() && wordPart(sql[index])) ++index;
            kind = Kind::word;
        } else if (digit(first) || (first == '.' && index + 1 < sql.size() && digit(sql[index + 1]))) {
            index = numberEnd(sql, index);
            kind = Kind::number;
        } else {
            ++index;
            if (first == ';') kind = Kind::semicolon;
        }
        result.push_back({start, index, kind});
    }
    return result;
}

inline std::vector<Highlight> highlights(std::string_view sql) {
    std::vector<Highlight> result;
    for (const auto& token : tokens(sql)) {
        const auto sample = sql.substr(token.start, token.end - token.start);
        std::optional<Syntax> syntax;
        switch (token.kind) {
            case Kind::comment: syntax = Syntax::comment; break;
            case Kind::opaque: syntax = sample.front() == '"' ? Syntax::identifier : Syntax::string; break;
            case Kind::number: syntax = Syntax::number; break;
            case Kind::word:
                if (keywords.contains(upper(sample))) syntax = Syntax::keyword;
                break;
            default: break;
        }
        if (syntax) result.push_back({token.start, token.end, *syntax});
    }
    return result;
}

inline std::string trim(std::string_view text) {
    while (!text.empty() && space(text.front())) text.remove_prefix(1);
    while (!text.empty() && space(text.back())) text.remove_suffix(1);
    return std::string(text);
}

struct StatementRange { size_t start, end; };

inline std::vector<StatementRange> statementRanges(std::string_view sql) {
    std::vector<StatementRange> result;
    size_t start = 0, depth = 0;
    bool populated = false;
    for (const auto& token : tokens(sql)) {
        if (token.kind == Kind::other) {
            if (sql[token.start] == '(') ++depth;
            else if (sql[token.start] == ')' && depth > 0) --depth;
        }
        if (token.kind == Kind::semicolon && depth == 0) {
            if (populated) result.push_back({start, token.end});
            populated = false;
            start = token.end;
        } else if (token.kind != Kind::comment) {
            populated = true;
        }
    }
    if (populated) result.push_back({start, sql.size()});
    return result;
}

inline std::optional<StatementRange> currentRange(std::string_view sql, size_t caret) {
    const auto ranges = statementRanges(sql);
    for (const auto range : ranges) if (caret <= range.end) return range;
    return ranges.empty() ? std::nullopt : std::optional{ranges.back()};
}

inline std::string current(std::string_view sql, size_t caret) {
    auto range = currentRange(sql, caret);
    return range ? trim(sql.substr(range->start, range->end - range->start)) : "";
}

inline std::vector<std::string> statements(std::string_view sql) {
    std::vector<std::string> result;
    for (const auto range : statementRanges(sql)) result.emplace_back(sql.substr(range.start, range.end - range.start));
    return result;
}

inline bool closesTransaction(std::string_view sql) {
    std::vector<std::string> words;
    for (const auto& token : tokens(sql)) {
        if (token.kind == Kind::comment) continue;
        words.push_back(upper(sql.substr(token.start, token.end - token.start)));
        if (words.size() == 2) break;
    }
    if (words.empty()) return false;
    const std::set<std::string> controls{"BEGIN", "START", "COMMIT", "END", "ROLLBACK", "ABORT"};
    return controls.contains(words.front()) || (words.size() == 2 && words[0] == "PREPARE" && words[1] == "TRANSACTION");
}

inline std::string format(std::string_view sql) {
    const std::set<std::string> clauses{"FROM", "WHERE", "GROUP", "ORDER", "HAVING", "LIMIT", "OFFSET", "RETURNING", "UNION"};
    std::string result;
    size_t end = 0;
    int depth = 0;
    for (const auto& token : tokens(sql)) {
        auto original = sql.substr(token.start, token.end - token.start);
        auto gap = sql.substr(end, token.start - end);
        auto normalized = upper(original);
        bool keyword = token.kind == Kind::word && keywords.contains(normalized);
        if (keyword && depth == 0 && clauses.contains(normalized) && !result.empty() && !gap.empty() &&
                std::all_of(gap.begin(), gap.end(), [](char ch) { return ch == ' ' || ch == '\t'; }))
            result += '\n';
        else result += gap;
        result += keyword ? std::string_view(normalized) : original;
        if (token.kind == Kind::other && original == "(") ++depth;
        if (token.kind == Kind::other && original == ")") depth = std::max(0, depth - 1);
        end = token.end;
    }
    result += sql.substr(end);
    return result;
}

struct CompletionContext { size_t start; std::string qualifier; };

inline std::optional<CompletionContext> completionContext(std::string_view sql, size_t caret) {
    caret = std::min(caret, sql.size());
    const auto lexed = tokens(sql);
    size_t start = caret;
    for (const auto& token : lexed) {
        if (!(token.start < caret && caret <= token.end)) continue;
        if (token.kind == Kind::opaque || token.kind == Kind::comment) return {};
        if (token.kind == Kind::word) start = token.start;
        break;
    }
    auto before = [&](auto first) {
        return std::find_if(first, lexed.rend(), [start](const Token& token) {
            return token.end <= start && token.kind != Kind::comment;
        });
    };
    const auto dot = before(lexed.rbegin());
    if (dot == lexed.rend() || sql.substr(dot->start, dot->end - dot->start) != ".") return CompletionContext{start, {}};
    const auto token = before(std::next(dot));
    if (token == lexed.rend()) return CompletionContext{start, {}};
    auto value = sql.substr(token->start, token->end - token->start);
    std::string qualifier;
    if (token->kind == Kind::word) {
        for (const char ch : value) qualifier += ch >= 'A' && ch <= 'Z' ? char(ch + 'a' - 'A') : ch;
    } else if (token->kind == Kind::opaque && value.size() >= 2 && value.front() == '"' && value.back() == '"') {
        for (size_t i = 1; i + 1 < value.size(); ++i) {
            qualifier += value[i];
            if (value[i] == '"' && i + 2 < value.size() && value[i + 1] == '"') ++i;
        }
    }
    return CompletionContext{start, qualifier};
}

inline std::vector<Suggestion> complete(std::string_view prefix, const std::vector<Suggestion>& catalog) {
    std::vector<Suggestion> results;
    std::set<std::string> added;
    auto search = upper(prefix);
    auto consider = [&](const Suggestion& candidate) {
        auto name = upper(candidate.label);
        auto dot = name.find_last_of('.');
        if ((name.starts_with(search) || (dot != name.npos && name.substr(dot + 1).starts_with(search))) &&
                results.size() < 30 && added.insert(candidate.insertion).second)
            results.push_back(candidate);
    };
    for (const auto& candidate : catalog) consider(candidate);
    for (const auto& word : keywords) consider({word, word, "SQL"});
    return results;
}

inline void check() {
    const std::string example = "select \"雪🙂\", /* outer /* inner */ end */ $tag$';$tag$, 12.3e-4, .5, 0xFF, '🙂'";
    std::vector<std::pair<std::string, Syntax>> painted;
    for (const auto& span : highlights(example))
        painted.emplace_back(example.substr(span.start, span.end - span.start), span.syntax);
    if (painted != std::vector<std::pair<std::string, Syntax>>{
            {"select", Syntax::keyword}, {"\"雪🙂\"", Syntax::identifier},
            {"/* outer /* inner */ end */", Syntax::comment}, {"$tag$';$tag$", Syntax::string},
            {"12.3e-4", Syntax::number}, {".5", Syntax::number}, {"0xFF", Syntax::number}, {"'🙂'", Syntax::string}})
        throw std::runtime_error("SQL highlighting spans did not match their UTF-8 ranges.");
    std::string sql = "select 1; /* outer /* ; */ inner */ select $雪$select;from$雪$; select E'a\\';b';  ";
    const std::string rule = "CREATE RULE r AS ON INSERT TO t DO ALSO (SELECT 1; SELECT 2);";
    const auto rules = rule + " SELECT 3;";
    auto formatted = format("select 'a'\n'b' from \"Mixed Case\" where true -- keep\n");
    auto suggestions = complete("sh", {{"public.shipments", "\"public\".\"shipments\"", "Table"}});
    if (statements(sql).size() != 3 || current(sql, sql.find('$') + 4).find("$雪$select;from$雪$") == sql.npos ||
            current(sql, sql.size()) != "select E'a\\';b';" ||
            statements(rules).size() != 2 || current(rules, rules.find("SELECT 2")) != rule ||
            formatted != "SELECT 'a'\n'b'\nFROM \"Mixed Case\"\nWHERE TRUE -- keep\n" ||
            completionContext("select 'from here'", 9) ||
            completionContext("select \"Mixed Case\" /* note */ .na", 34).value().qualifier != "Mixed Case" ||
            suggestions.empty() || suggestions.front().label != "public.shipments")
        throw std::runtime_error("SQL editor lexical checks failed.");
}
}
