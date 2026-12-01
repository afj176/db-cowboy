#pragma once

// Reviewed typed edits on Redis keys (README, Redis). A change is staged with the state of its key when it was staged
// (TYPE and a SHA-256 digest of DUMP), shown in review as the exact commands it runs, and applied with the rest of the
// batch in one WATCH … MULTI … EXEC on a connection of its own. The model (RedisEdits) has no GTK; the window side is
// redis_edits_view.hpp. The same rules and wording as the Windows edition (RedisEdits.cs, RedisWorkspace.Edits.cs).

#include "redis_workspace.hpp"

#include <json-glib/json-glib.h>

#include <algorithm>
#include <cmath>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace RedisEdits {

enum class Kind {
    stringSet, hashSet, hashDelete, listPushLeft, listPushRight, listSet, listRemove, setAdd, setRemove,
    zsetAdd, zsetRemove, streamAdd, streamDelete, jsonSet, expire, persist, rename, remove, create
};

// "1,234": counts as the Windows edition writes them.
inline std::string grouped(long long number) {
    auto digits = std::to_string(number < 0 ? -number : number);
    for (int at = static_cast<int>(digits.size()) - 3; at > 0; at -= 3) digits.insert(static_cast<size_t>(at), ",");
    return (number < 0 ? "-" : "") + digits;
}

// A key type in words: "sorted set" for zset, "JSON" for ReJSON-RL.
inline std::string typeLabel(const std::string& type) { return type == "zset" ? "sorted set" : RedisModules::typeName(type); }

// A key as a change found it when it was staged: its type ("none" when missing) and a SHA-256 of DUMP.
struct KeyState {
    std::string type = "none", digest;
    bool exists() const { return type != "none"; }
    std::string review() const {
        return exists() ? typeLabel(type) + " · DUMP SHA-256 " + digest.substr(0, 16) + "…" : "No such key";
    }
    bool operator==(const KeyState&) const = default;
};

inline const std::vector<std::pair<std::string, std::string>>& creatableTypes() {
    static const std::vector<std::pair<std::string, std::string>> types{
        {"string", "String"}, {"hash", "Hash"}, {"list", "List"}, {"set", "Set"}, {"zset", "Sorted set"}, {"stream", "Stream"}, {"ReJSON-RL", "JSON"}};
    return types;
}

inline std::string kindName(Kind kind, const std::string& type = {}) {
    switch (kind) {
        case Kind::stringSet: return "Set value";
        case Kind::hashSet: return "Set field";
        case Kind::hashDelete: return "Delete field";
        case Kind::listPushLeft: return "Push left";
        case Kind::listPushRight: return "Push right";
        case Kind::listSet: return "Set element";
        case Kind::listRemove: return "Remove element";
        case Kind::setAdd: return "Add member";
        case Kind::setRemove: return "Remove member";
        case Kind::zsetAdd: return "Set score";
        case Kind::zsetRemove: return "Remove member";
        case Kind::streamAdd: return "Add entry";
        case Kind::streamDelete: return "Delete entry";
        case Kind::jsonSet: return "Set JSON path";
        case Kind::expire: return "Set TTL";
        case Kind::persist: return "Remove TTL";
        case Kind::rename: return "Rename";
        case Kind::remove: return "Delete key";
        case Kind::create: break;
    }
    std::string name = "key";
    for (const auto& [id, shown] : creatableTypes()) if (id == type) name = shown;
    for (auto& c : name) c = static_cast<char>(g_ascii_tolower(c));
    return "Create " + name;
}

// One staged change to one key. part is the hash field, set or sorted set member, stream entry ID, JSON path or the
// new name; value the string, field value, list element or JSON text; before what the part held when staged.
struct Change {
    Kind kind = Kind::stringSet;
    std::string key, part, value, score;
    int64_t index = 0, milliseconds = 0;
    std::string type;  // a new key's type: string, hash, list, set, zset, stream or ReJSON-RL
    std::vector<std::pair<std::string, std::string>> fields;
    std::string marker;  // the value a removed list element is first set to, so LREM removes that one element
    KeyState original;
    std::optional<KeyState> destination;  // a rename's new name as it was when staged: always missing
    std::string before;

    // Every key the change touches: its key, and a rename's new name.
    std::vector<std::string> keys() const { return kind == Kind::rename ? std::vector<std::string>{key, part} : std::vector<std::string>{key}; }
    std::string caption(size_t number) const { return std::to_string(number) + ". " + title(); }
    std::string title() const { return kindName(kind, type) + " · " + RedisWorkspace::display(key); }
};

inline const std::string slotRule = "On a Redis Cluster one batch can only change keys in one hash slot, so that it applies atomically on one node. "
    "Keys that share a {hash tag} share a slot. Apply or discard the staged changes first.";

// The type a change needs its key to have; "none" for a new key; empty for any type.
inline std::string requiredType(Kind kind) {
    switch (kind) {
        case Kind::stringSet: return "string";
        case Kind::hashSet: case Kind::hashDelete: return "hash";
        case Kind::listPushLeft: case Kind::listPushRight: case Kind::listSet: case Kind::listRemove: return "list";
        case Kind::setAdd: case Kind::setRemove: return "set";
        case Kind::zsetAdd: case Kind::zsetRemove: return "zset";
        case Kind::streamAdd: case Kind::streamDelete: return "stream";
        case Kind::jsonSet: return "ReJSON-RL";
        case Kind::create: return "none";
        default: return "";
    }
}

inline bool wholeKey(Kind kind) { return kind == Kind::rename || kind == Kind::remove || kind == Kind::create; }
inline bool ttlKind(Kind kind) { return kind == Kind::expire || kind == Kind::persist; }
// Changes after which list positions no longer match what was read.
inline bool shifts(Kind kind) { return kind == Kind::listPushLeft || kind == Kind::listRemove; }
inline bool byPosition(Kind kind) { return kind == Kind::listSet || kind == Kind::listRemove; }

inline std::string hex(std::string_view bytes) {
    static constexpr char digits[] = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : bytes) { out += digits[c >> 4]; out += digits[c & 15]; }
    return out;
}

// The part of a key a change targets, or nothing when several changes may share it (pushes, stream adds).
inline std::optional<std::string> target(const Change& change) {
    switch (change.kind) {
        case Kind::stringSet: return std::string("value");
        case Kind::hashSet: case Kind::hashDelete: return "field:" + hex(change.part);
        case Kind::setAdd: case Kind::setRemove: case Kind::zsetAdd: case Kind::zsetRemove: return "member:" + hex(change.part);
        case Kind::streamDelete: return "entry:" + hex(change.part);
        case Kind::listSet: case Kind::listRemove: return "index:" + std::to_string(change.index);
        default: return std::nullopt;
    }
}

inline std::string noun(Kind kind) {
    switch (kind) {
        case Kind::stringSet: return "The value";
        case Kind::listSet: case Kind::listRemove: return "This element";
        case Kind::hashSet: case Kind::hashDelete: return "This field";
        case Kind::streamDelete: return "This entry";
        default: return "This member";
    }
}

// Whether a JSON path lies inside another: $.a.b inside $.a, $.a[0] inside $.a.
inline bool nested(const std::string& inner, const std::string& outer) {
    return outer == "$" || (inner.size() > outer.size() && inner.starts_with(outer) && (inner[outer.size()] == '.' || inner[outer.size()] == '['));
}

// Why a change can't join the staged ones, or nothing.
inline std::optional<std::string> conflict(const std::vector<Change>& staged, const Change& change) {
    const auto name = RedisWorkspace::display(change.key);
    for (const auto& key : change.keys()) {
        const auto shown = RedisWorkspace::display(key);
        bool touching = false, whole = false;
        for (const auto& other : staged) {
            const auto keys = other.keys();
            if (std::ranges::find(keys, key) == keys.end()) continue;
            touching = true;
            whole = whole || wholeKey(other.kind);
        }
        if (touching && (whole || wholeKey(change.kind)))
            return shown + " already has a pending change. Apply or discard that batch first.";
    }
    std::vector<const Change*> same;
    for (const auto& other : staged) if (other.key == change.key) same.push_back(&other);
    const auto any = [&](auto test) { return std::ranges::any_of(same, [&](const Change* c) { return test(*c); }); };
    if (ttlKind(change.kind) && any([](const Change& c) { return ttlKind(c.kind); }))
        return name + " already has a pending TTL change. Apply or discard that batch first.";
    if (const auto aim = target(change); aim && any([&](const Change& c) { return target(c) == aim; }))
        return noun(change.kind) + " of " + name + " already has a pending change. Apply or discard that batch first.";
    if ((byPosition(change.kind) && any([](const Change& c) { return shifts(c.kind); })) ||
        (shifts(change.kind) && any([](const Change& c) { return c.kind == Kind::listRemove; })))
        return "Positions in " + name + " shift after its pending removal or left push. Apply or discard that batch first.";
    if (change.kind == Kind::jsonSet) {
        for (const auto* other : same) {
            if (other->kind != Kind::jsonSet) continue;
            if (change.part == other->part || nested(change.part, other->part) || nested(other->part, change.part))
                return name + " already has a pending change at " + other->part + ", which overlaps " + change.part + ". Apply or discard that batch first.";
        }
    }
    return std::nullopt;
}

// "3 pending changes · 2 keys · nothing has been written yet".
inline std::string summary(const std::vector<Change>& changes) {
    if (changes.empty()) return "No pending changes";
    std::vector<std::string> keys;
    for (const auto& change : changes) for (const auto& key : change.keys()) if (std::ranges::find(keys, key) == keys.end()) keys.push_back(key);
    return grouped(static_cast<long long>(changes.size())) + " pending change" + (changes.size() == 1 ? "" : "s") + " · " +
        grouped(static_cast<long long>(keys.size())) + " key" + (keys.size() == 1 ? "" : "s") + " · nothing has been written yet";
}

// The staged batch of the Redis workspace: at most 1,000 changes, each target at most once.
struct Batch {
    static constexpr size_t limit = 1000;
    std::vector<Change> changes;

    // Adds the change, or says why it can't be staged. On a cluster every key in a batch shares one slot.
    std::optional<std::string> add(Change change, bool cluster) {
        if (changes.size() >= limit) return "A batch holds at most 1,000 changes. Review and apply or discard the staged changes first.";
        if (auto refused = conflict(changes, change)) return refused;
        if (cluster && !changes.empty()) {
            const auto slot = RedisCluster::keySlot(changes[0].key);
            for (const auto& key : change.keys()) if (RedisCluster::keySlot(key) != slot) return slotRule;
        } else if (cluster && change.kind == Kind::rename && RedisCluster::keySlot(change.key) != RedisCluster::keySlot(change.part)) {
            return slotRule;
        }
        changes.push_back(std::move(change));
        return std::nullopt;
    }
    std::string summaryText() const { return summary(changes); }
};

using Command = std::vector<std::string>;

// The commands a change runs inside MULTI, exactly as apply sends them.
inline std::vector<Command> commands(const Change& change) {
    const auto& k = change.key;
    const auto withFields = [&](Command command) {
        for (const auto& [field, value] : change.fields) { command.push_back(field); command.push_back(value); }
        return command;
    };
    switch (change.kind) {
        // KEEPTTL: a new value keeps the key's expiry, as every other edit does.
        case Kind::stringSet: return {{"SET", k, change.value, "KEEPTTL"}};
        case Kind::hashSet: return {{"HSET", k, change.part, change.value}};
        case Kind::hashDelete: return {{"HDEL", k, change.part}};
        case Kind::listPushLeft: return {{"LPUSH", k, change.value}};
        case Kind::listPushRight: return {{"RPUSH", k, change.value}};
        case Kind::listSet: return {{"LSET", k, std::to_string(change.index), change.value}};
        // A list element is removed by position: marked with a value nothing else holds, then that value removed.
        case Kind::listRemove: return {{"LSET", k, std::to_string(change.index), change.marker}, {"LREM", k, "1", change.marker}};
        case Kind::setAdd: return {{"SADD", k, change.part}};
        case Kind::setRemove: return {{"SREM", k, change.part}};
        case Kind::zsetAdd: return {{"ZADD", k, change.score, change.part}};
        case Kind::zsetRemove: return {{"ZREM", k, change.part}};
        case Kind::streamAdd: return {withFields({"XADD", k, "*"})};
        case Kind::streamDelete: return {{"XDEL", k, change.part}};
        case Kind::jsonSet: return {{"JSON.SET", k, change.part, change.value}};
        case Kind::expire: return {{"PEXPIRE", k, std::to_string(change.milliseconds)}};
        case Kind::persist: return {{"PERSIST", k}};
        case Kind::rename: return {{"RENAME", k, change.part}};
        case Kind::remove: return {{"DEL", k}};
        case Kind::create: break;
    }
    if (change.type == "string") return {{"SET", k, change.value}};
    if (change.type == "hash") return {{"HSET", k, change.part, change.value}};
    if (change.type == "list") return {{"RPUSH", k, change.value}};
    if (change.type == "set") return {{"SADD", k, change.part}};
    if (change.type == "zset") return {{"ZADD", k, change.score, change.part}};
    if (change.type == "stream") return {withFields({"XADD", k, "*"})};
    if (change.type == "ReJSON-RL") return {{"JSON.SET", k, "$", change.value}};
    throw std::runtime_error("Redis keys can't be created as " + change.type + ".");
}

// An argument as the review shows it: UTF-8 text as a JSON string, other bytes as redis-cli escapes them, cut at limit
// bytes with the full size after it.
inline std::string quote(std::string_view bytes, size_t limit = 1024) {
    auto length = std::min(limit, bytes.size());
    // A cut never splits a UTF-8 sequence.
    if (length < bytes.size()) while (length > 0 && (static_cast<unsigned char>(bytes[length]) & 0xc0) == 0x80) --length;
    const auto tail = length < bytes.size() ? "… (" + grouped(static_cast<long long>(bytes.size())) + " bytes)" : std::string{};
    const auto shown = bytes.substr(0, length);
    static constexpr char digits[] = "0123456789ABCDEF";
    std::string out = "\"";
    if (g_utf8_validate(shown.data(), static_cast<gssize>(shown.size()), nullptr)) {
        for (unsigned char c : shown) {
            switch (c) {
                case '"': out += "\\\""; break;
                case '\\': out += "\\\\"; break;
                case '\n': out += "\\n"; break;
                case '\r': out += "\\r"; break;
                case '\t': out += "\\t"; break;
                case '\b': out += "\\b"; break;
                case '\f': out += "\\f"; break;
                default:
                    if (c < 32 || c == 127) { out += "\\u00"; out += digits[c >> 4]; out += digits[c & 15]; }
                    else out += static_cast<char>(c);
            }
        }
    } else {
        for (unsigned char c : shown) {
            if (c == '"' || c == '\\') { out += '\\'; out += static_cast<char>(c); }
            else if (c >= 32 && c < 127) out += static_cast<char>(c);
            else { out += "\\x"; out += digits[c >> 4]; out += digits[c & 15]; }
        }
    }
    return out + "\"" + tail;
}

// A command as the review shows it: each argument quoted, binary bytes escaped, long values cut with their size.
inline std::string show(const Command& command) {
    std::string out = command.empty() ? std::string{} : command[0];
    for (size_t i = 1; i < command.size(); ++i) out += " " + quote(command[i]);
    return out;
}

// The review's before → after line for a change.
inline std::string describe(const Change& change) {
    const auto v = [](const std::string& value) { return quote(value, 512); };
    const auto part = v(change.part);
    const auto entryFields = [&] {
        std::string out;
        for (const auto& [field, value] : change.fields) out += (out.empty() ? "" : ", ") + v(field) + " = " + v(value);
        return out;
    };
    switch (change.kind) {
        case Kind::stringSet: return "Value: " + change.before + " → " + v(change.value);
        case Kind::hashSet: return "Field " + part + ": " + change.before + " → " + v(change.value);
        case Kind::hashDelete: return "Field " + part + ": " + change.before + " → removed";
        case Kind::listPushLeft: return "New first element: " + v(change.value);
        case Kind::listPushRight: return "New last element: " + v(change.value);
        case Kind::listSet: return "Element " + grouped(change.index + 1) + ": " + change.before + " → " + v(change.value);
        case Kind::listRemove: return "Element " + grouped(change.index + 1) + ": " + change.before + " → removed";
        case Kind::setAdd: return "Member " + part + ": added";
        case Kind::setRemove: return "Member " + part + ": removed";
        case Kind::zsetAdd: return "Member " + part + ": score " + change.before + " → " + change.score;
        case Kind::zsetRemove: return "Member " + part + " (score " + change.before + "): removed";
        case Kind::streamAdd: return "New entry: " + entryFields();
        case Kind::streamDelete: return "Entry " + change.part + ": " + change.before + " → removed";
        case Kind::jsonSet: return change.part + ": " + change.before + " → " + change.value;
        case Kind::expire: return "TTL: " + change.before + " → expires in " + RedisWorkspace::describeExpiration(change.milliseconds) +
            " (" + grouped(change.milliseconds) + " ms)";
        case Kind::persist: return "TTL: " + change.before + " → no expiration";
        case Kind::rename: return "Name: " + RedisWorkspace::display(change.key) + " → " + RedisWorkspace::display(change.part);
        case Kind::remove: return typeLabel(change.original.type) + " key: " + change.before + " → deleted";
        case Kind::create: break;
    }
    auto result = "New " + kindName(change.kind, change.type).substr(7) + " key";
    if (change.type == "string") return result + ": " + v(change.value);
    if (change.type == "hash") return result + " with field " + part + " = " + v(change.value);
    if (change.type == "list") return result + " with element " + v(change.value);
    if (change.type == "set") return result + " with member " + part;
    if (change.type == "zset") return result + " with member " + part + " at score " + change.score;
    if (change.type == "stream") return result + " with entry " + entryFields();
    return result + ": " + change.value;
}

inline std::string trim(std::string_view text) {
    const auto begin = text.find_first_not_of(" \t\r\n\v\f");
    if (begin == std::string_view::npos) return {};
    const auto end = text.find_last_not_of(" \t\r\n\v\f");
    return std::string(text.substr(begin, end - begin + 1));
}

// A score as Redis reads one: a finite or infinite number. Returns why not, or nothing.
inline std::optional<std::string> checkScore(const std::string& text) {
    const auto value = trim(text);
    if (value == "inf" || value == "+inf" || value == "-inf") return std::nullopt;
    if (!value.empty()) {
        char* end = nullptr;
        const auto score = g_ascii_strtod(value.c_str(), &end);
        if (end && *end == '\0' && !std::isnan(score)) return std::nullopt;
    }
    return "\"" + text + "\" isn't a score. Enter a number such as 2.5, or inf.";
}

// Whether text is one JSON value. Returns why not, or nothing.
inline std::optional<std::string> checkJson(const std::string& text) {
    std::unique_ptr<JsonParser, decltype(&g_object_unref)> parser(json_parser_new(), g_object_unref);
    GError* error = nullptr;
    if (json_parser_load_from_data(parser.get(), text.c_str(), static_cast<gssize>(text.size()), &error) && json_parser_get_root(parser.get()))
        return std::nullopt;
    std::string detail = error ? error->message : "it is empty";
    if (error) g_error_free(error);
    return "That isn't valid JSON: " + detail;
}

// The object a missing JSON path would be added to ("$.route" for "$.route.to"), or nothing when Redis can't add it.
inline std::optional<std::string> jsonParent(const std::string& path) {
    const auto dot = path.rfind('.');
    if (dot == std::string::npos || dot == 0 || path.ends_with(']')) return std::nullopt;
    const auto name = path.substr(dot + 1);
    if (name.empty() || !std::ranges::all_of(name, [](char c) { return g_ascii_isalnum(c) || c == '_'; })) return std::nullopt;
    return path.substr(0, dot);
}

// Stream fields typed one per line as name=value.
inline std::vector<std::pair<std::string, std::string>> parseFields(const std::string& text, std::optional<std::string>& problem) {
    problem.reset();
    std::vector<std::pair<std::string, std::string>> fields;
    size_t start = 0;
    while (start <= text.size()) {
        auto end = text.find('\n', start);
        if (end == std::string::npos) end = text.size();
        auto line = text.substr(start, end - start);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        start = end + 1;
        if (trim(line).empty()) { if (end == text.size()) break; continue; }
        const auto equals = line.find('=');
        if (equals == std::string::npos || equals == 0) { problem = "Write each field as name=value: \"" + line + "\" has no name."; return {}; }
        fields.emplace_back(trim(line.substr(0, equals)), line.substr(equals + 1));
        if (end == text.size()) break;
    }
    if (fields.empty()) problem = "Add at least one field, as name=value.";
    return fields;
}

// A TTL typed in seconds (fractions allowed). Returns why not, or nothing.
inline std::optional<std::string> parseTtl(const std::string& text, int64_t& milliseconds) {
    milliseconds = 0;
    const auto value = trim(text);
    char* end = nullptr;
    const auto seconds = value.empty() ? 0.0 : g_ascii_strtod(value.c_str(), &end);
    if (value.empty() || !end || *end != '\0' || std::isnan(seconds) || seconds <= 0 || seconds > 9e12)
        return std::string("Enter the time to live in seconds, more than 0.");
    milliseconds = std::max<int64_t>(1, static_cast<int64_t>(std::llround(seconds * 1000)));
    return std::nullopt;
}

// The message for a permission error, which names what the account can't do.
inline std::string denied(const std::string& detail, const std::string& key) {
    return "This account can't write " + key + ": " + detail + ". Nothing was written.";
}

// An apply that stopped partway: Redis ran the transaction, but some commands failed inside it, and Redis doesn't undo
// the others. written are the indexes of the changes whose commands all succeeded.
struct PartialApply : std::runtime_error {
    std::vector<size_t> written;
    PartialApply(const std::string& message, std::vector<size_t> done) : std::runtime_error(message), written(std::move(done)) {}
};

}  // namespace RedisEdits

// Staging and applying: reads with the workspace's own settings on connections of their own.
struct RedisEditsAccess {
    using Kind = RedisEdits::Kind;
    using Change = RedisEdits::Change;
    using KeyState = RedisEdits::KeyState;
    using Connection = RedisWorkspace::Connection;
    using Reply = RedisWorkspace::Reply;

    static bool isError(const Reply& reply) { return reply && reply->type == REDIS_REPLY_ERROR; }
    static bool isNil(const Reply& reply) { return !reply || reply->type == REDIS_REPLY_NIL; }
    static std::string str(const redisReply* reply) {
        return reply && reply->str && (reply->type == REDIS_REPLY_STRING || reply->type == REDIS_REPLY_STATUS || reply->type == REDIS_REPLY_ERROR ||
            reply->type == REDIS_REPLY_DOUBLE || reply->type == REDIS_REPLY_VERB) ? std::string(reply->str, reply->len)
            : reply && reply->type == REDIS_REPLY_INTEGER ? std::to_string(reply->integer) : std::string{};
    }

    static KeyState stateOf(const std::string& type, const redisReply* dump) {
        if (type == "none" || !dump || dump->type != REDIS_REPLY_STRING) return {};
        std::unique_ptr<char, decltype(&g_free)> digest(g_compute_checksum_for_data(G_CHECKSUM_SHA256,
            reinterpret_cast<const guchar*>(dump->str), dump->len), g_free);
        std::string text(digest.get());
        for (auto& c : text) c = static_cast<char>(g_ascii_toupper(c));
        return {type, text};
    }

    static KeyState state(Connection& connection, const std::string& key) {
        auto replies = connection.pipeline({{"TYPE", key}, {"DUMP", key}});
        for (const auto& reply : replies)
            if (isError(reply)) throw std::runtime_error("Redis declined the read. Check the account’s permissions and database number.");
        return stateOf(str(replies[0].get()), replies[1].get());
    }

    static bool cluster(const RedisWorkspace& workspace, GCancellable* cancel) {
        Connection connection(workspace, cancel);
        const auto info = ServerFacts::parseInfo(str(connection.call({"INFO", "server"}).get()));
        const auto mode = info.find("redis_mode");
        return mode != info.end() && mode->second == "cluster";
    }

    // The value shown for review: quoted, cut at 512 bytes with the full size.
    static std::string shown(const Reply& reply) { return isNil(reply) ? "(none)" : RedisEdits::quote(str(reply.get()), 512); }

    // The single value a $ path matched, as JSON text; nothing when it matched none or several.
    static std::optional<std::string> onlyMatch(const std::string& text, size_t& count) {
        count = 0;
        std::unique_ptr<JsonParser, decltype(&g_object_unref)> parser(json_parser_new(), g_object_unref);
        if (!json_parser_load_from_data(parser.get(), text.c_str(), static_cast<gssize>(text.size()), nullptr)) return std::nullopt;
        const auto root = json_parser_get_root(parser.get());
        if (!root || !JSON_NODE_HOLDS_ARRAY(root)) { count = 1; return std::nullopt; }
        const auto array = json_node_get_array(root);
        count = json_array_get_length(array);
        if (count != 1) return std::nullopt;
        std::unique_ptr<char, decltype(&g_free)> value(json_to_string(json_array_get_element(array, 0), false), g_free);
        return std::string(value.get());
    }

    // The current value a change edits, as text for its dialog to start from; nothing when there is none, or it isn't
    // UTF-8 text under 1 MB.
    static std::optional<std::string> editText(const RedisWorkspace& workspace, Kind kind, const std::string& key, const std::string& part,
                                               int64_t index, GCancellable* cancel) {
        Connection connection(workspace, cancel);
        Reply reply(nullptr, freeReplyObject);
        if (kind == Kind::stringSet) {
            if (RedisWorkspace::integer(*connection.call({"STRLEN", key})) > (1 << 20)) return std::nullopt;
            reply = connection.call({"GET", key});
        } else if (kind == Kind::hashSet) reply = connection.call({"HGET", key, part});
        else if (kind == Kind::listSet) reply = connection.call({"LINDEX", key, std::to_string(index)});
        else if (kind == Kind::zsetAdd) reply = connection.call({"ZSCORE", key, part});
        else if (kind == Kind::jsonSet) reply = connection.call({"JSON.GET", key, part});
        else return std::nullopt;
        if (isNil(reply)) return std::nullopt;
        auto text = str(reply.get());
        if (!g_utf8_validate(text.data(), static_cast<gssize>(text.size()), nullptr)) return std::nullopt;
        // JSON.GET with a $ path answers with an array of the matches.
        if (kind == Kind::jsonSet && !part.empty() && part[0] == '$') {
            size_t count;
            return onlyMatch(text, count);
        }
        return text;
    }

    // Checks a change against the key as it is now and returns it with the key's state and what the part held, or
    // says (std::invalid_argument) why it can't be staged.
    static Change stage(const RedisWorkspace& workspace, Change draft, GCancellable* cancel) {
        using std::invalid_argument;
        if (draft.key.empty()) throw invalid_argument("Enter a key name.");
        Connection connection(workspace, cancel);
        const auto name = RedisWorkspace::display(draft.key);
        const auto now = state(connection, draft.key);
        const auto required = RedisEdits::requiredType(draft.kind);
        if (required == "none") {
            if (now.exists()) throw invalid_argument(name + " already exists. Choose another name, or edit that key.");
        } else if (!now.exists()) throw invalid_argument(name + " doesn't exist any more. Refresh the keys.");
        else if (!required.empty() && now.type != required)
            throw invalid_argument(name + " is now a " + RedisEdits::typeLabel(now.type) + ", not a " + RedisEdits::typeLabel(required) + ". Refresh the key.");
        Change change = std::move(draft);
        change.original = now;
        const auto part = RedisEdits::quote(change.part, 200);
        const auto& key = change.key;
        switch (change.kind) {
            case Kind::stringSet: {
                const auto length = RedisWorkspace::integer(*connection.call({"STRLEN", key}));
                const auto head = str(connection.call({"GETRANGE", key, "0", "511"}).get());
                change.before = RedisEdits::quote(head, 512) + (length > static_cast<int64_t>(head.size()) ? "… (" + RedisEdits::grouped(length) + " bytes)" : "");
                return change;
            }
            case Kind::hashSet: case Kind::hashDelete: {
                const auto value = connection.call({"HGET", key, change.part});
                if (change.kind == Kind::hashDelete && isNil(value)) throw invalid_argument(name + " has no field " + part + ".");
                change.before = isNil(value) ? "(new field)" : shown(value);
                return change;
            }
            case Kind::listSet: case Kind::listRemove: {
                const auto length = RedisWorkspace::integer(*connection.call({"LLEN", key}));
                if (change.index < 0 || change.index >= length)
                    throw invalid_argument(name + " has no element " + RedisEdits::grouped(change.index + 1) + "; it holds " + RedisEdits::grouped(length) + ". Refresh the key.");
                change.before = shown(connection.call({"LINDEX", key, std::to_string(change.index)}));
                if (change.kind == Kind::listRemove) {
                    std::unique_ptr<char, decltype(&g_free)> uuid(g_uuid_string_random(), g_free);
                    std::string id(uuid.get());
                    std::erase(id, '-');
                    change.marker = "dbcowboy:removing:" + id;
                }
                return change;
            }
            case Kind::setAdd: case Kind::setRemove: {
                const bool member = RedisWorkspace::integer(*connection.call({"SISMEMBER", key, change.part})) == 1;
                if (change.kind == Kind::setAdd && member) throw invalid_argument(part + " is already a member of " + name + ".");
                if (change.kind == Kind::setRemove && !member) throw invalid_argument(name + " has no member " + part + ".");
                return change;
            }
            case Kind::zsetAdd: case Kind::zsetRemove: {
                if (change.kind == Kind::zsetAdd) if (const auto bad = RedisEdits::checkScore(change.score)) throw invalid_argument(*bad);
                const auto score = connection.call({"ZSCORE", key, change.part});
                if (change.kind == Kind::zsetRemove && isNil(score)) throw invalid_argument(name + " has no member " + part + ".");
                change.score = RedisEdits::trim(change.score);
                change.before = isNil(score) ? "(new member)" : str(score.get());
                return change;
            }
            case Kind::listPushLeft: case Kind::listPushRight:
                return change;
            case Kind::streamAdd:
                if (change.fields.empty()) throw invalid_argument("Add at least one field, as name=value.");
                return change;
            case Kind::streamDelete: {
                const auto found = connection.call({"XRANGE", key, change.part, change.part, "COUNT", "1"});
                if (!found || found->type != REDIS_REPLY_ARRAY || found->elements == 0) throw invalid_argument(name + " has no entry " + change.part + ".");
                const auto* entry = found->element[0];
                std::string before;
                if (entry->type == REDIS_REPLY_ARRAY && entry->elements == 2 && entry->element[1]->type == REDIS_REPLY_ARRAY) {
                    const auto* fields = entry->element[1];
                    for (size_t i = 0; i + 1 < std::min<size_t>(fields->elements, 16); i += 2)
                        before += (before.empty() ? "" : ", ") + RedisWorkspace::display(str(fields->element[i])) + " = " + RedisWorkspace::display(str(fields->element[i + 1]));
                }
                change.before = before;
                return change;
            }
            case Kind::jsonSet: {
                const auto path = RedisEdits::trim(change.part);
                if (path.empty() || path[0] != '$') throw invalid_argument("Enter a JSON path that starts with $, such as $.name.");
                if (const auto bad = RedisEdits::checkJson(change.value)) throw invalid_argument(*bad);
                const auto value = connection.call({"JSON.GET", key, path});
                size_t count = 0;
                const auto match = onlyMatch(isNil(value) ? std::string("[]") : str(value.get()), count);
                if (count > 1) throw invalid_argument(path + " matches " + RedisEdits::grouped(static_cast<long long>(count)) + " values in " + name + ". Enter a path to one value.");
                change.part = path;
                if (count == 1) { change.before = match.value_or(""); return change; }
                // A new member of an existing object.
                const auto parent = RedisEdits::jsonParent(path);
                if (!parent)
                    throw invalid_argument(path + " isn't in " + name + ", and Redis can only add a new name to an object. Enter an existing path, or a path such as $.route.to.");
                const auto type = connection.call({"JSON.TYPE", key, *parent});
                std::vector<std::string> kinds;
                if (type && type->type == REDIS_REPLY_ARRAY) for (size_t i = 0; i < type->elements; ++i) kinds.push_back(str(type->element[i]));
                else kinds.push_back(str(type.get()));
                if (kinds != std::vector<std::string>{"object"}) throw invalid_argument(path + " isn't in " + name + ", and " + *parent + " isn't an object to add it to.");
                change.before = "(new)";
                return change;
            }
            case Kind::expire: case Kind::persist: {
                const auto ttl = RedisWorkspace::integer(*connection.call({"PTTL", key}));
                if (change.kind == Kind::persist && ttl < 0) throw invalid_argument(name + " has no expiration to remove.");
                if (change.kind == Kind::expire && change.milliseconds <= 0) throw invalid_argument("Enter the time to live in seconds, more than 0.");
                change.before = ttl >= 0 ? "expires in " + RedisWorkspace::describeExpiration(ttl) : "no expiration";
                return change;
            }
            case Kind::rename: {
                if (change.part.empty()) throw invalid_argument("Enter the new name.");
                if (change.part == change.key) throw invalid_argument("The new name is the key's name.");
                const auto mode = ServerFacts::parseInfo(str(connection.call({"INFO", "server"}).get()));
                const auto found = mode.find("redis_mode");
                if (found != mode.end() && found->second == "cluster" && RedisCluster::keySlot(change.part) != RedisCluster::keySlot(change.key))
                    throw invalid_argument("On a Redis Cluster a key can only be renamed to a name in the same hash slot. Keep its {hash tag}.");
                const auto destination = state(connection, change.part);
                if (destination.exists())
                    throw invalid_argument(RedisWorkspace::display(change.part) + " already exists. Renaming would replace it; choose another name.");
                change.destination = destination;
                return change;
            }
            case Kind::remove:
                change.before = RedisEdits::typeLabel(now.type);
                return change;
            case Kind::create: break;
        }
        if (std::ranges::none_of(RedisEdits::creatableTypes(), [&](const auto& t) { return t.first == change.type; }))
            throw invalid_argument("Choose the new key's type.");
        if (change.type == "zset") if (const auto bad = RedisEdits::checkScore(change.score)) throw invalid_argument(*bad);
        if (change.type == "stream" && change.fields.empty()) throw invalid_argument("Add at least one field, as name=value.");
        if (change.type == "ReJSON-RL") if (const auto bad = RedisEdits::checkJson(change.value)) throw invalid_argument(*bad);
        change.score = RedisEdits::trim(change.score);
        return change;
    }

    // What an error reply during apply means, in words; nothing was written when this is thrown.
    static std::runtime_error failure(const std::string& detail, const std::string& key, const std::string& command = {}) {
        auto lower = detail;
        for (auto& c : lower) c = static_cast<char>(g_ascii_tolower(c));
        if (detail.starts_with("NOPERM") || lower.find("permission") != std::string::npos)
            return std::runtime_error(RedisEdits::denied(detail, key));
        if (detail.starts_with("MOVED") || detail.starts_with("ASK"))
            return std::runtime_error(key + " belongs to another Redis Cluster node (" + detail + "). Connect to that node to edit it. Nothing was written.");
        return std::runtime_error("Redis refused " + (command.empty() ? std::string("the batch") : command) + ": " + detail + ". Nothing was written.");
    }

    // Applies the batch atomically: WATCH every key, compare each key's TYPE and DUMP digest with the state each change
    // was staged against, then MULTI, the commands, EXEC. Throws saying what was and wasn't written; PartialApply when
    // Redis ran the transaction but a command in it failed.
    static void apply(const RedisWorkspace& workspace, const std::vector<Change>& changes, GCancellable* cancel) {
        if (changes.empty()) return;
        std::vector<std::string> keys;
        for (const auto& change : changes) for (const auto& key : change.keys()) if (std::ranges::find(keys, key) == keys.end()) keys.push_back(key);
        const bool clustered = cluster(workspace, cancel);
        if (clustered) {
            const auto slot = RedisCluster::keySlot(keys[0]);
            if (std::ranges::any_of(keys, [&](const auto& key) { return RedisCluster::keySlot(key) != slot; })) {
                auto rule = RedisEdits::slotRule;
                rule.erase(rule.find(" Apply or discard the staged changes first."));
                throw std::runtime_error(rule + " Nothing was written.");
            }
        }
        Connection connection(workspace, cancel);
        const auto shownKey = [](const std::string& key) { return RedisWorkspace::display(key); };
        RedisEdits::Command watch{"WATCH"};
        watch.insert(watch.end(), keys.begin(), keys.end());
        if (const auto watched = connection.pipeline({watch}); isError(watched[0])) throw failure(str(watched[0].get()), shownKey(keys[0]));
        std::vector<RedisEdits::Command> reads;
        for (const auto& key : keys) { reads.push_back({"TYPE", key}); reads.push_back({"DUMP", key}); }
        const auto replies = connection.pipeline(reads);
        std::map<std::string, KeyState> states;
        for (size_t i = 0; i < keys.size(); ++i) {
            for (size_t part : {i * 2, i * 2 + 1})
                if (isError(replies[part])) {
                    connection.pipeline({{"UNWATCH"}});
                    throw failure(str(replies[part].get()), shownKey(keys[i]));
                }
            states[keys[i]] = stateOf(str(replies[i * 2].get()), replies[i * 2 + 1].get());
        }
        const auto compare = [&](const std::string& key, const KeyState& staged) -> std::optional<std::string> {
            const auto& now = states[key];
            if (now == staged) return std::nullopt;
            const auto describe = [](const KeyState& s) { return s.exists() ? "a " + RedisEdits::typeLabel(s.type) : std::string("missing"); };
            const auto how = now.type != staged.type ? "it was " + describe(staged) + " when staged and is " + describe(now) + " now"
                : std::string("its value is different from when it was staged");
            return shownKey(key) + " changed after the change was staged: " + how +
                ". Nothing was written; the staged changes are kept. Refresh the key, then discard and stage the change again.";
        };
        for (const auto& change : changes) {
            auto problem = compare(change.key, change.original);
            if (!problem && change.destination) problem = compare(change.part, *change.destination);
            if (!problem) continue;
            connection.pipeline({{"UNWATCH"}});
            throw std::runtime_error(*problem);
        }
        std::vector<RedisEdits::Command> batch{{"MULTI"}};
        for (const auto& change : changes) for (auto& command : RedisEdits::commands(change)) batch.push_back(std::move(command));
        const auto queued = connection.pipeline(batch);
        if (isError(queued[0])) throw failure(str(queued[0].get()), shownKey(keys[0]));
        for (size_t i = 1; i < queued.size(); ++i) {
            if (!isError(queued[i])) continue;
            connection.pipeline({{"DISCARD"}});
            throw failure(str(queued[i].get()), shownKey(batch[i][1]), RedisEdits::show(batch[i]));
        }
        const auto exec = connection.pipeline({{"EXEC"}});
        const auto& result = exec[0];
        if (isNil(result))
            throw std::runtime_error("A key in the batch changed while the batch was being applied, so Redis wrote nothing (EXEC returned nil). Refresh the keys and stage the changes again.");
        if (isError(result)) throw failure(str(result.get()), shownKey(keys[0]));
        std::vector<size_t> written;
        std::vector<std::string> failures;
        size_t at = 0;
        for (size_t index = 0; index < changes.size(); ++index) {
            bool ok = true;
            for (const auto& command : RedisEdits::commands(changes[index])) {
                const redisReply* reply = result->type == REDIS_REPLY_ARRAY && at < result->elements ? result->element[at] : nullptr;
                ++at;
                // JSON.SET answers nil when it didn't set the path.
                const bool nilJson = (!reply || reply->type == REDIS_REPLY_NIL) && command[0] == "JSON.SET";
                const bool error = reply && reply->type == REDIS_REPLY_ERROR;
                if (!error && !nilJson && reply) continue;
                ok = false;
                failures.push_back(RedisEdits::show(command) + ": " + (error ? str(reply) : std::string("the path wasn't set")));
            }
            if (ok) written.push_back(index);
        }
        if (!failures.empty()) {
            std::string list;
            for (const auto& failed : failures) list += (list.empty() ? "" : "; ") + failed;
            throw RedisEdits::PartialApply("Redis ran the batch, but " + RedisEdits::grouped(static_cast<long long>(failures.size())) +
                " of its commands failed, and Redis doesn't undo the others of a transaction: " + list + ". " +
                RedisEdits::grouped(static_cast<long long>(written.size())) + " of " + RedisEdits::grouped(static_cast<long long>(changes.size())) +
                " changes were written and leave the batch; the rest stay staged. Refresh the keys before applying again.", written);
        }
    }
};
