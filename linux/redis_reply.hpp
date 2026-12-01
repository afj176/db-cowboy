#pragma once

#include <glib.h>

#include <charconv>
#include <cmath>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// A Redis reply as plain data, so the Redis views read SLOWLOG, XINFO, CLUSTER SHARDS, COMMAND DOCS and the like the
// same way whichever client fetched them. Text holds strings, numbers and status replies; items hold arrays (and
// RESP3 maps flattened to name, value pairs); an error reply keeps its message; nil is neither.
struct RedisNode {
    enum class Kind { nil, text, array, error };
    Kind kind = Kind::nil;
    std::string text;
    std::vector<RedisNode> items;

    static RedisNode of(std::string value) { RedisNode node; node.kind = Kind::text; node.text = std::move(value); return node; }
    static RedisNode of(const char* value) { return of(std::string(value)); }
    static RedisNode of(long long value) { return of(std::to_string(value)); }
    static RedisNode list(std::vector<RedisNode> values) { RedisNode node; node.kind = Kind::array; node.items = std::move(values); return node; }
    static RedisNode failure(std::string detail) { RedisNode node; node.kind = Kind::error; node.text = std::move(detail); return node; }

    bool isNil() const { return kind == Kind::nil; }
    bool error() const { return kind == Kind::error; }
    bool isArray() const { return kind == Kind::array; }
    const std::vector<RedisNode>& all() const { return items; }
    std::string value() const { return kind == Kind::text ? text : ""; }

    std::optional<long long> maybeNumber() const {
        if (kind != Kind::text || text.empty()) return std::nullopt;
        long long n = 0;
        const auto result = std::from_chars(text.data(), text.data() + text.size(), n);
        return result.ec == std::errc{} && result.ptr == text.data() + text.size() ? std::optional<long long>(n) : std::nullopt;
    }
    long long number() const { return maybeNumber().value_or(0); }
    double real() const {
        if (kind != Kind::text || text.empty()) return NAN;
        char* end = nullptr;
        const auto v = g_ascii_strtod(text.c_str(), &end);
        return end && *end == '\0' ? v : NAN;
    }

    // The value after a name in a flat name, value reply (XINFO, CLUSTER SHARDS, COMMAND DOCS), or nil.
    const RedisNode& get(std::string_view name) const {
        static const RedisNode nil;
        for (size_t i = 0; i + 1 < items.size(); i += 2)
            if (items[i].kind == Kind::text && g_ascii_strcasecmp(items[i].text.c_str(), std::string(name).c_str()) == 0) return items[i + 1];
        return nil;
    }

    bool denied() const {
        if (kind != Kind::error) return false;
        std::string lowered = text;
        for (auto& ch : lowered) ch = static_cast<char>(g_ascii_tolower(ch));
        return text.starts_with("NOPERM") || lowered.find("permission") != std::string::npos;
    }

    // The reply as one line: strings as they are, arrays as their parts in brackets.
    std::string flat() const {
        if (kind == Kind::array) {
            std::string joined = "[";
            for (size_t i = 0; i < items.size(); ++i) joined += (i ? ", " : "") + items[i].flat();
            return joined + "]";
        }
        return kind == Kind::nil ? "(nil)" : text;
    }
};

// Number formatting the Redis views share: "1,234" and fixed decimals, independent of the locale.
namespace RedisText {
inline std::string grouped(long long value) {
    auto digits = std::to_string(value < 0 ? -value : value);
    for (int at = static_cast<int>(digits.size()) - 3; at > 0; at -= 3) digits.insert(static_cast<size_t>(at), ",");
    return (value < 0 ? "-" : "") + digits;
}

inline std::string fixed(double value, int decimals) {
    char pattern[8], text[64];
    g_snprintf(pattern, sizeof pattern, "%%.%df", decimals);
    g_ascii_formatd(text, sizeof text, pattern, value);
    return text;
}

// Like .NET's "#,0.##": grouped whole part, up to two decimals with trailing zeros dropped.
inline std::string number(double value, int decimals = 2) {
    if (std::isnan(value)) return "";
    auto text = fixed(value, decimals);
    if (text.find('.') != std::string::npos) {
        while (text.back() == '0') text.pop_back();
        if (text.back() == '.') text.pop_back();
    }
    const auto dot = text.find('.');
    const auto whole = text.substr(0, dot);
    const bool negative = whole.starts_with('-');
    long long w = 0;
    std::from_chars(whole.data() + (negative ? 1 : 0), whole.data() + whole.size(), w);
    return (negative ? "-" : "") + grouped(w) + (dot == std::string::npos ? "" : text.substr(dot));
}

inline std::string percent(double share, int decimals = 1) { return fixed(share * 100, decimals) + "%"; }

inline std::string upper(std::string text) {
    for (auto& ch : text) ch = static_cast<char>(g_ascii_toupper(ch));
    return text;
}
inline std::string lower(std::string text) {
    for (auto& ch : text) ch = static_cast<char>(g_ascii_tolower(ch));
    return text;
}

// Local time of a Unix time in seconds, as "%Y-%m-%d %H:%M:%S" or another pattern.
inline std::string clock(double unixSeconds, const char* pattern = "%Y-%m-%d %H:%M:%S") {
    if (unixSeconds <= 0) return "";
    GDateTime* time = g_date_time_new_from_unix_local(static_cast<gint64>(unixSeconds));
    if (!time) return "";
    char* text = g_date_time_format(time, pattern);
    std::string result = text ? text : "";
    g_free(text);
    g_date_time_unref(time);
    return result;
}

inline double now() { return static_cast<double>(g_get_real_time()) / 1e6; }
}  // namespace RedisText
