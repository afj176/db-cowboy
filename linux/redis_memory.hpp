#pragma once

#include "figures.hpp"

// Where a Redis database's memory goes (README, Redis memory): a sample of keys from SCAN, each measured with MEMORY
// USAGE and described by TYPE, OBJECT ENCODING, OBJECT IDLETIME (or OBJECT FREQ under an LFU policy) and PTTL, grouped
// by key prefix. Only read commands are used.
namespace RedisMemory {
inline constexpr size_t sampleSize = 2000;

struct Key { std::string display, prefix, type, encoding; long long bytes = 0, idle = -1, frequency = -1, ttlMilliseconds = -1; };
struct Sample { long long databaseSize = 0; std::vector<Key> keys; bool complete = false, lfu = false; std::map<std::string, std::string> info; };

// The part of a key before its first colon, the usual Redis namespace convention, or empty.
inline std::string prefixOf(const std::string& display) {
    const auto colon = display.find(':');
    return colon != std::string::npos && colon > 0 ? display.substr(0, colon) : "";
}

// A SCAN MATCH pattern for every key under a prefix, with the prefix's glob characters escaped.
inline std::string pattern(const std::string& prefix) {
    std::string text;
    for (const char ch : prefix) {
        if (ch == '*' || ch == '?' || ch == '[' || ch == ']' || ch == '\\') text += '\\';
        text += ch;
    }
    return text + ":*";
}

// The fixed colour of each Redis type in the figure.
inline std::string typeRole(const std::string& type) {
    static const std::map<std::string, int> roles{{"string", 0}, {"hash", 1}, {"list", 2}, {"set", 3}, {"zset", 4}, {"stream", 5}};
    const auto found = roles.find(type);
    return Figures::series(found == roles.end() ? 6 : found->second);
}

inline std::string grouped(long long value) {
    auto text = std::to_string(value);
    for (int i = static_cast<int>(text.size()) - 3; i > 0; i -= 3) text.insert(static_cast<size_t>(i), ",");
    return text;
}

inline InsightReport report(const Sample& sample) {
    auto get = [&](const char* name) { const auto found = sample.info.find(name); return found == sample.info.end() ? std::string{} : found->second; };
    long long sampled = 0, expiring = 0;
    for (const auto& key : sample.keys) { sampled += key.bytes; if (key.ttlMilliseconds >= 0) ++expiring; }
    const auto n = static_cast<long long>(sample.keys.size());
    InsightReport result;
    result.facts = ServerFacts::kept({
        {"Keys in this database", grouped(sample.databaseSize)},
        {"Keys sampled", sample.complete ? "All " + grouped(n) : grouped(n) + " of " + grouped(sample.databaseSize)},
        {"Memory of sampled keys", Figures::bytes(static_cast<double>(sampled))},
        {"Estimated for this database", n > 0 && !sample.complete ? "about " + Figures::bytes(static_cast<double>(sampled) / n * sample.databaseSize) : ""},
        {"Server memory in use", get("used_memory_human").empty() ? "" : get("used_memory_human") + " · peak " + get("used_memory_peak_human")},
        {"Fragmentation ratio", get("mem_fragmentation_ratio")},
        {"Eviction policy", get("maxmemory_policy")},
        {"Keys with an expiry", n == 0 ? "" : grouped(expiring) + " (" + Figures::percent(static_cast<double>(expiring) / n) + ")"}});
    struct Group { std::string prefix; std::vector<const Key*> keys; long long bytes = 0; };
    std::map<std::string, Group> byPrefix;
    for (const auto& key : sample.keys) {
        auto& group = byPrefix[key.prefix];
        group.prefix = key.prefix;
        group.keys.push_back(&key);
        group.bytes += key.bytes;
    }
    std::vector<Group> groups;
    for (auto& [_, group] : byPrefix) groups.push_back(std::move(group));
    std::ranges::stable_sort(groups, std::greater{}, &Group::bytes);
    auto label = [](const std::string& prefix) { return prefix.empty() ? std::string("(no prefix)") : prefix + ":*"; };
    auto typeCounts = [](const std::vector<const Key*>& keys) {
        std::map<std::string, int> counts;
        for (const auto* key : keys) ++counts[key->type];
        std::vector<std::pair<std::string, int>> ordered(counts.begin(), counts.end());
        std::ranges::stable_sort(ordered, std::greater{}, &std::pair<std::string, int>::second);
        return ordered;
    };
    auto types = [&](const std::vector<const Key*>& keys) {
        std::string text;
        for (const auto& [type, count] : typeCounts(keys)) text += (text.empty() ? "" : ", ") + type + " " + grouped(count);
        return text;
    };
    std::vector<Figures::Tile> tiles;
    for (const auto& group : groups)
        tiles.push_back({label(group.prefix), static_cast<double>(group.bytes), typeRole(typeCounts(group.keys).front().first), group.prefix,
            label(group.prefix) + " · " + grouped(static_cast<long long>(group.keys.size())) + " keys · " + Figures::bytes(static_cast<double>(group.bytes)) + " · " + types(group.keys)});
    if (n > 0) result.figure = Figures::treemap(tiles, 860, 260);
    result.caption = n == 0 ? "This database has no keys."
        : "Each tile is a key prefix (the part before the first colon), sized by the memory its sampled keys use and coloured by its most common type. Click a prefix to list its keys." +
            (sample.complete ? std::string() : " Sizes come from " + grouped(n) + " sampled keys; the estimate scales them to the " + grouped(sample.databaseSize) + " keys in this database.");
    auto prefixes = Figures::table({"Prefix", "Keys sampled", "Memory", "Share", "Average per key", "Types"});
    for (const auto& group : groups)
        Figures::addRow(prefixes, {label(group.prefix), grouped(static_cast<long long>(group.keys.size())), Figures::bytes(static_cast<double>(group.bytes)),
            Figures::format("%.1f", sampled > 0 ? 100.0 * group.bytes / sampled : 0) + "%",
            Figures::bytes(static_cast<double>(group.bytes) / group.keys.size()), types(group.keys)});
    std::vector<const Key*> ordered;
    for (const auto& key : sample.keys) ordered.push_back(&key);
    std::ranges::stable_sort(ordered, [](const Key* a, const Key* b) { return a->bytes != b->bytes ? a->bytes > b->bytes : a->display < b->display; });
    auto biggest = Figures::table({"Key", "Type", "Encoding", "Memory", sample.lfu ? "Access frequency" : "Idle for", "Expires in"});
    for (size_t i = 0; i < ordered.size() && i < 100; ++i) {
        const auto& key = *ordered[i];
        Figures::addRow(biggest, {key.display, key.type, key.encoding, Figures::bytes(static_cast<double>(key.bytes)),
            sample.lfu ? (key.frequency < 0 ? "" : std::to_string(key.frequency)) : key.idle < 0 ? "" : ServerFacts::uptime(static_cast<double>(key.idle)),
            key.ttlMilliseconds < 0 ? "No expiry" : ServerFacts::uptime(key.ttlMilliseconds / 1000.0)});
    }
    std::map<std::pair<std::string, std::string>, std::pair<long long, long long>> byEncoding;
    for (const auto& key : sample.keys) { auto& entry = byEncoding[{key.type, key.encoding}]; ++entry.first; entry.second += key.bytes; }
    std::vector<std::pair<std::pair<std::string, std::string>, std::pair<long long, long long>>> encodingRows(byEncoding.begin(), byEncoding.end());
    std::ranges::stable_sort(encodingRows, [](const auto& a, const auto& b) {
        return a.first.first != b.first.first ? a.first.first < b.first.first : a.second.first > b.second.first;
    });
    auto encodings = Figures::table({"Type", "Encoding", "Keys", "Memory", "Average per key"});
    for (const auto& [kind, totals] : encodingRows)
        Figures::addRow(encodings, {kind.first, kind.second, grouped(totals.first), Figures::bytes(static_cast<double>(totals.second)),
            Figures::bytes(static_cast<double>(totals.second) / totals.first)});
    result.sections.push_back({"Prefixes", "Memory per prefix in the sample, largest first.", std::move(prefixes)});
    result.sections.push_back({"Biggest keys", sample.lfu ? "The largest sampled keys. Under an LFU eviction policy Redis reports access frequency instead of idle time."
        : "The largest sampled keys, with how long since each was last read or written.", std::move(biggest)});
    result.sections.push_back({"Encodings", "listpack, intset and embstr are the compact encodings Redis uses for small values; past the *-max-listpack-entries and *-max-listpack-value settings it switches to hashtable, quicklist or skiplist, which take more memory per item.",
        std::move(encodings)});
    return result;
}
}  // namespace RedisMemory
