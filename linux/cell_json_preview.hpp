#pragma once

#include <glib.h>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace CellJsonPreview {
// Validate the structure while copying each original token, including duplicate keys and exact numbers.
class Formatter {
    std::string_view input;
    std::string output;
    size_t cursor = 0;
    static constexpr size_t outputLimit = 4 * 1024 * 1024;

    char next() const { return cursor < input.size() ? input[cursor] : '\0'; }
    static bool digit(char ch) { return ch >= '0' && ch <= '9'; }
    static bool hex(char ch) {
        return digit(ch) || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F');
    }
    void whitespace() {
        while (next() == ' ' || next() == '\t' || next() == '\n' || next() == '\r') ++cursor;
    }
    bool take(char ch) {
        if (cursor == input.size() || next() != ch) return false;
        ++cursor;
        return true;
    }
    bool digits() {
        const auto start = cursor;
        while (digit(next())) ++cursor;
        return cursor != start;
    }
    bool number() {
        take('-');
        if (!take('0') && !digits()) return false;
        if (take('.') && !digits()) return false;
        if (take('e') || take('E')) {
            if (!take('+')) take('-');
            if (!digits()) return false;
        }
        return true;
    }
    bool literal(std::string_view token) {
        if (!input.substr(cursor).starts_with(token)) return false;
        cursor += token.size();
        return true;
    }
    bool quoted() {
        if (!take('"')) return false;
        while (cursor < input.size()) {
            if (take('"')) return true;
            if (static_cast<unsigned char>(next()) < 32) return false;
            if (take('\\')) {
                if (take('u')) {
                    for (int i = 0; i < 4; ++i) {
                        if (!hex(next())) return false;
                        ++cursor;
                    }
                    continue;
                }
                if (std::string_view("\"/\\bfnrt").find(next()) == std::string_view::npos) return false;
            }
            ++cursor;
        }
        return false;
    }
    void newline(size_t depth) {
        output += '\n';
        output.append(depth * 2, ' ');
    }
    bool container(char open, char close, size_t depth) {
        if (depth >= 64) return false;
        ++cursor;
        output += open;
        whitespace();
        if (!take(close)) {
            do {
                newline(depth + 1);
                if (open == '{') {
                    whitespace();
                    const auto key = cursor;
                    if (!quoted()) return false;
                    output += input.substr(key, cursor - key);
                    whitespace();
                    if (!take(':')) return false;
                    output += ": ";
                }
                if (!value(depth + 1)) return false;
                whitespace();
                if (take(close)) break;
                if (!take(',')) return false;
                output += ',';
            } while (true);
            newline(depth);
        }
        output += close;
        return output.size() <= outputLimit;
    }
    bool value(size_t depth) {
        whitespace();
        const auto start = cursor;
        switch (next()) {
        case '{': return container('{', '}', depth);
        case '[': return container('[', ']', depth);
        case '"': if (!quoted()) return false; break;
        case 'n': if (!literal("null")) return false; break;
        case 't': if (!literal("true")) return false; break;
        case 'f': if (!literal("false")) return false; break;
        default: if (!number()) return false; break;
        }
        output += input.substr(start, cursor - start);
        return output.size() <= outputLimit;
    }

public:
    explicit Formatter(std::string_view raw) : input(raw) {}
    std::optional<std::string> format() {
        if (!value(0)) return {};
        whitespace();
        if (cursor != input.size()) return {};
        return std::move(output);
    }
};

inline std::optional<std::string> format(std::string_view raw) {
    if (raw.empty() || raw.size() > 1024 * 1024 || !g_utf8_validate(raw.data(), raw.size(), nullptr)) return {};
    return Formatter(raw).format();
}
}
