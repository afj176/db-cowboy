#pragma once

#include "figures.hpp"
#include "redis_reply.hpp"
#include "server_overview.hpp"

#include <algorithm>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

// The Redis command console (README, Redis console): a command line with completion from COMMAND LIST and syntax help
// from COMMAND DOCS, run only when COMMAND INFO says the command reads. Anything the server flags as writing,
// administrative or dangerous is refused before it is sent, as are commands that change or hold the connection. Search
// commands (FT.*) always run on database 0, where Search indexes live.
namespace RedisConsole {
constexpr size_t replyRows = 2000;

// Commands that change or hold the connection; the console runs each command on its own.
inline const std::set<std::string>& connectionCommands() {
    static const std::set<std::string> names{"SELECT", "AUTH", "HELLO", "RESET", "QUIT", "MULTI", "EXEC", "DISCARD", "WATCH", "UNWATCH", "CLIENT",
        "READONLY", "READWRITE", "ASKING", "MONITOR", "SYNC", "PSYNC"};
    return names;
}

struct Info { std::string name; std::vector<std::string> flags, categories; int firstKey = 0, lastKey = 0, step = 0; };

struct Run {
    std::string line;
    std::vector<std::string> arguments;
    std::optional<Info> command;
    std::string refused;
    int database = 0;
    RedisNode reply;
    double milliseconds = 0;
    std::string help;
};

// The words of a command line as redis-cli reads them: separated by spaces, with "double quotes" (and \n, \t, \", \\
// and \xHH escapes inside them) or 'single quotes' keeping spaces in a word.
inline std::vector<std::string> tokenize(const std::string& line) {
    std::vector<std::string> words;
    size_t i = 0;
    while (true) {
        while (i < line.size() && g_ascii_isspace(line[i])) ++i;
        if (i >= line.size()) return words;
        std::string word;
        while (i < line.size() && !g_ascii_isspace(line[i])) {
            const char c = line[i];
            if (c == '"' || c == '\'') {
                const char quote = c;
                ++i;
                bool closed = false;
                while (i < line.size()) {
                    if (line[i] == quote) { closed = true; ++i; break; }
                    if (quote == '"' && line[i] == '\\' && i + 1 < line.size()) {
                        const char e = line[i + 1];
                        if (e == 'x' && i + 3 < line.size() && g_ascii_isxdigit(line[i + 2]) && g_ascii_isxdigit(line[i + 3])) {
                            word += static_cast<char>(g_ascii_xdigit_value(line[i + 2]) * 16 + g_ascii_xdigit_value(line[i + 3]));
                            i += 4;
                            continue;
                        }
                        word += e == 'n' ? '\n' : e == 'r' ? '\r' : e == 't' ? '\t' : e == 'b' ? '\b' : e == 'a' ? '\a' : e;
                        i += 2;
                        continue;
                    }
                    if (quote == '\'' && line[i] == '\\' && i + 1 < line.size() && line[i + 1] == '\'') { word += '\''; i += 2; continue; }
                    word += line[i++];
                }
                if (!closed) throw std::invalid_argument("A quoted word isn't closed.");
                continue;
            }
            word += c;
            ++i;
        }
        words.push_back(std::move(word));
    }
}

// COMMAND INFO's reply for one command: flags, ACL categories (Redis 6+) and where its keys are.
inline std::optional<Info> parseInfo(const RedisNode& reply) {
    const auto& parts = reply.all();
    if (parts.size() < 6) return std::nullopt;
    Info info{parts[0].value(), {}, {}, static_cast<int>(parts[3].number()), static_cast<int>(parts[4].number()), static_cast<int>(parts[5].number())};
    for (const auto& f : parts[2].all()) info.flags.push_back(RedisText::lower(f.value()));
    if (parts.size() > 6) for (const auto& c : parts[6].all()) info.categories.push_back(RedisText::lower(c.value()));
    return info;
}

// The name COMMAND INFO and DOCS know a command by: "xinfo|groups" for a container's subcommand.
inline std::string lookupName(const std::vector<std::string>& arguments, const std::set<std::string>& known) {
    if (arguments.empty()) return "";
    const auto name = RedisText::lower(arguments[0]);
    if (arguments.size() > 1 && known.contains(name + "|" + RedisText::lower(arguments[1]))) return name + "|" + RedisText::lower(arguments[1]);
    return name;
}

inline std::string spaced(std::string name) { std::ranges::replace(name, '|', ' '); return name; }

// Why the console won't send this command, or empty when it reads.
inline std::string refusal(const std::string& shown, const std::optional<Info>& info) {
    auto name = RedisText::upper(shown);
    const auto top = name.substr(0, name.find('|'));
    if (connectionCommands().contains(top))
        return spaced(name) + " changes or holds the connection, and the console runs each command on its own. Change the database in the connection URI.";
    if (!info) return "Redis doesn't know " + spaced(name) + ", or this account may not look it up (COMMAND INFO).";
    const auto has = [&](const char* flag) { return std::ranges::find(info->flags, flag) != info->flags.end(); };
    const auto in = [&](const char* category) { return std::ranges::find(info->categories, category) != info->categories.end(); };
    name = spaced(name);
    if (has("write") || in("@write")) return name + " writes data, and DB Cowboy only reads.";
    if (has("admin") || in("@admin") || in("@dangerous"))
        return name + " is an administrative command (the server flags it " + (has("admin") || in("@admin") ? "admin" : "dangerous") +
            "), and DB Cowboy only reads. The Slow log and Cluster views read what they can of it.";
    if (has("may_replicate")) return name + " may write or replicate (the server flags it may_replicate), and DB Cowboy only reads.";
    if (has("pubsub") || in("@pubsub")) return name + " is a Pub/Sub command; the Pub/Sub view lists channels and listens on a connection of its own.";
    if (has("blocking") || in("@blocking")) return name + " can block the connection; read streams and lists in the key inspector or the Streams view.";
    // A command that touches keys must be flagged readonly; EVAL and FCALL aren't, since their scripts may write.
    if (!has("readonly") && (info->firstKey > 0 || has("movablekeys")))
        return name + " touches keys but the server doesn't flag it readonly, so DB Cowboy doesn't send it." +
            (in("@scripting") ? " Scripts can run as reads with EVAL_RO or FCALL_RO." : "");
    return "";
}

// Search commands run on database 0: indexes cover it, and FT.SEARCH from another database damages the index.
inline bool searchCommand(const std::string& name) { return RedisText::upper(name).starts_with("FT."); }

// Completions for the line so far: command names for the first word, a container's subcommands for the second.
// known holds COMMAND LIST's names in lower case ("get", "xinfo|groups").
inline std::vector<std::string> complete(const std::string& line, const std::set<std::string>& known, size_t limit = 12) {
    const auto start = line.find_first_not_of(' ');
    const auto trimmed = start == std::string::npos ? std::string{} : line.substr(start);
    std::vector<std::string> words;
    size_t at = 0;
    while (true) {
        const auto space = trimmed.find(' ', at);
        words.push_back(trimmed.substr(at, space == std::string::npos ? std::string::npos : space - at));
        if (space == std::string::npos) break;
        at = space + 1;
    }
    std::vector<std::string> result;
    if (words.size() == 1) {
        const auto prefix = RedisText::lower(words[0]);
        for (const auto& n : known)
            if (result.size() < limit && n.find('|') == std::string::npos && n.starts_with(prefix)) result.push_back(RedisText::upper(n));
    } else if (words.size() == 2) {
        const auto container = RedisText::lower(words[0]) + "|";
        const auto prefix = RedisText::lower(words[1]);
        for (const auto& n : known)
            if (result.size() < limit && n.starts_with(container + prefix) && !n.ends_with("|help"))
                result.push_back(RedisText::upper(words[0]) + " " + RedisText::upper(n.substr(container.size())));
    }
    return result;
}

// One COMMAND DOCS argument as redis-cli shows it: [optional], a | b for one of, "x [x ...]" when repeated.
inline std::string argument(const RedisNode& node) {
    const auto type = node.get("type").value();
    const auto token = node.get("token").value();
    std::vector<std::string> flags;
    for (const auto& f : node.get("flags").all()) flags.push_back(f.value());
    const auto flagged = [&](const char* f) { return std::ranges::find(flags, f) != flags.end(); };
    std::string inner;
    if (type == "pure-token") inner = token;
    else if (type == "oneof" || type == "block") {
        for (const auto& a : node.get("arguments").all()) inner += (inner.empty() ? "" : type == "oneof" ? " | " : " ") + argument(a);
    } else {
        inner = node.get("display_text").value();
        if (inner.empty()) inner = node.get("name").value();
    }
    if (type != "pure-token" && !token.empty()) inner = token + " " + inner;
    if (type == "oneof" && !flagged("optional")) inner = "<" + inner + ">";
    if (flagged("multiple_token")) inner = inner + " [" + inner + " ...]";
    else if (flagged("multiple")) inner = !token.empty() ? inner + " [" + inner.substr(token.size() + 1) + " ...]" : inner + " [" + inner + " ...]";
    return flagged("optional") ? "[" + inner + "]" : inner;
}

// Syntax help from a COMMAND DOCS reply (name, then its documentation): the usage line, the summary, and the version
// it arrived in.
inline std::string syntax(const RedisNode& docs) {
    const auto& items = docs.all();
    if (items.size() < 2) return "";
    const auto& doc = items[1];
    auto usage = RedisText::upper(spaced(items[0].value()));
    for (const auto& a : doc.get("arguments").all()) usage += " " + argument(a);
    const auto summary = doc.get("summary").value();
    const auto since = doc.get("since").value();
    return usage + (summary.empty() ? "" : " — " + summary) + (since.empty() ? "" : " (since " + since + ")");
}

struct Row { std::string path, kind, value; bool operator==(const Row&) const = default; };

// The reply as rows: one per value, nested arrays numbered 1.2.3, at most replyRows.
inline std::vector<Row> rows(const RedisNode& reply) {
    std::vector<Row> result;
    const auto walk = [&](const auto& self, const RedisNode& node, const std::string& path) -> void {
        if (result.size() >= replyRows) return;
        if (node.error()) { result.push_back({path, "error", node.text}); return; }
        if (node.isNil()) { result.push_back({path, "nil", "(nil)"}); return; }
        if (node.isArray()) {
            if (node.items.empty()) result.push_back({path, "array", "(empty)"});
            for (size_t i = 0; i < node.items.size(); ++i) self(self, node.items[i], path.empty() ? std::to_string(i + 1) : path + "." + std::to_string(i + 1));
            return;
        }
        std::string digits = node.text;
        if (digits.starts_with('-') || digits.starts_with('+')) digits = digits.substr(1);
        const bool integer = !digits.empty() && std::ranges::all_of(digits, [](char c) { return g_ascii_isdigit(c); });
        result.push_back({path, integer ? "integer" : "text", node.text});
    };
    walk(walk, reply, "");
    return result;
}

inline long long count(const RedisNode& node) {
    if (!node.isArray()) return 1;
    long long total = 1;
    for (const auto& item : node.items) total += count(item);
    return total;
}

inline InsightReport report(const Run& run) {
    std::string name = run.arguments.empty() ? "" : RedisText::upper(run.arguments[0]);
    if (run.command && run.command->name.find('|') != std::string::npos && run.arguments.size() > 1) name += " " + RedisText::upper(run.arguments[1]);
    const bool refused = !run.refused.empty();
    std::string flags, categories;
    if (run.command) {
        for (const auto& f : run.command->flags) flags += (flags.empty() ? "" : ", ") + f;
        for (const auto& c : run.command->categories) categories += (categories.empty() ? "" : " ") + c;
    }
    auto facts = ServerFacts::kept({
        {"Command", name}, {"Server flags", flags}, {"ACL categories", categories},
        {"Ran on", refused ? "Not sent" : "db " + std::to_string(run.database) + (searchCommand(name) && run.database == 0 ? " (Search indexes live in database 0)" : "")},
        {"Took", refused ? "" : RedisText::fixed(run.milliseconds, 1) + " ms"},
        {"Reply", refused ? "" : run.reply.error() ? "Error" : run.reply.isNil() ? "Nil" : run.reply.isArray() ? "Array of " + RedisText::grouped(static_cast<long long>(run.reply.items.size())) : "Value"}});
    InsightReport result{std::move(facts), std::nullopt, refused ? "Refused: " + run.refused : run.help, {}};
    if (refused) return result;
    auto table = Figures::table({"#", "Type", "Value"});
    for (const auto& row : rows(run.reply))
        Figures::addRow(table, {row.path, row.kind, g_utf8_strlen(row.value.c_str(), -1) > 2000
            ? std::string(row.value.c_str(), g_utf8_offset_to_pointer(row.value.c_str(), 2000) - row.value.c_str()) + "…" : row.value});
    result.sections.push_back({"Reply", count(run.reply) > static_cast<long long>(replyRows) ? "The first " + RedisText::grouped(replyRows) + " values of the reply."
        : run.reply.error() ? "Redis returned an error." : "", std::move(table)});
    return result;
}
}  // namespace RedisConsole
