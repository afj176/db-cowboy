#pragma once

#include "sql_language.hpp"

#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

// ArangoDB Query Language lexical services: keywords, strings, comments and bind parameters.
namespace AqlLanguage {
inline const std::set<std::string> keywords = [] {
    std::istringstream text(
        "FOR IN RETURN FILTER SEARCH SORT LIMIT LET COLLECT WINDOW WITH INTO KEEP AGGREGATE COUNT OPTIONS PRUNE "
        "GRAPH SHORTEST_PATH K_SHORTEST_PATHS K_PATHS ALL_SHORTEST_PATHS OUTBOUND INBOUND ANY ALL NONE AT LEAST "
        "DISTINCT ASC DESC NOT AND OR LIKE TRUE FALSE NULL INSERT UPDATE REPLACE REMOVE UPSERT");
    return std::set<std::string>(std::istream_iterator<std::string>(text), {});
}();

// Highlight ranges in bytes, as SQLLanguage::highlights measures them.
inline std::vector<SQLLanguage::Highlight> highlights(std::string_view text) {
    using SQLLanguage::Syntax;
    std::vector<SQLLanguage::Highlight> spans;
    auto letter = [](unsigned char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' || c == '$' || c >= 0x80; };
    auto digit = [](unsigned char c) { return c >= '0' && c <= '9'; };
    size_t i = 0;
    while (i < text.size()) {
        const unsigned char c = text[i];
        const size_t start = i;
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') { ++i; continue; }
        std::optional<Syntax> syntax;
        if (c == '/' && i + 1 < text.size() && text[i + 1] == '/') {
            while (i < text.size() && text[i] != '\n' && text[i] != '\r') ++i;
            syntax = Syntax::comment;
        } else if (c == '/' && i + 1 < text.size() && text[i + 1] == '*') {
            const auto end = text.find("*/", i + 2);
            i = end == std::string_view::npos ? text.size() : end + 2;
            syntax = Syntax::comment;
        } else if (c == '\'' || c == '"' || c == '`') {
            ++i;
            while (i < text.size()) {
                if (text[i] == '\\') { i = std::min(text.size(), i + 2); continue; }
                if (static_cast<unsigned char>(text[i++]) == c) break;
            }
            syntax = c == '`' ? Syntax::identifier : Syntax::string;
        } else if (c == '@') {
            ++i;
            if (i < text.size() && text[i] == '@') ++i;
            while (i < text.size() && (letter(text[i]) || digit(text[i]))) ++i;
            syntax = Syntax::identifier;
        } else if (letter(c)) {
            while (i < text.size() && (letter(text[i]) || digit(text[i]))) ++i;
            std::string word(text.substr(start, i - start));
            for (auto& ch : word) if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 32);
            if (keywords.contains(word)) syntax = Syntax::keyword;
        } else if (digit(c)) {
            while (i < text.size() && (letter(text[i]) || digit(text[i]) || text[i] == '.')) ++i;
            syntax = Syntax::number;
        } else {
            ++i;
        }
        if (syntax) spans.push_back({start, i, *syntax});
    }
    return spans;
}
}  // namespace AqlLanguage
