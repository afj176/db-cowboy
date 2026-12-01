#pragma once

#include "redis_figures.hpp"
#include "server_overview.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <string>
#include <vector>

// The live server card (README, Redis live server): INFO read every two seconds, the recent samples drawn as
// sparklines (memory, fragmentation, operations per second, cache hit rate, clients) beside what the server says now
// about eviction, snapshots and the append-only file. INFO only reads.
namespace RedisLive {
// Samples kept: three minutes at one every two seconds.
constexpr size_t kept = 90;
constexpr int intervalSeconds = 2;

struct Sample {
    double at = 0;  // Unix seconds
    std::map<std::string, std::string> info;
    std::string get(const std::string& name) const { const auto found = info.find(name); return found == info.end() ? "" : found->second; }
    double number(const std::string& name) const { return ServerFacts::number(get(name)).value_or(NAN); }
};

// "Redis 8.0.2" or "Valkey 8.1.0": the server_name INFO reports (Valkey and Redis 7.2+), else Redis.
inline std::string product(const std::map<std::string, std::string>& info) {
    const auto get = [&](const char* name) { const auto found = info.find(name); return found == info.end() ? std::string{} : found->second; };
    std::string name = !get("server_name").empty() ? std::string(1, g_ascii_toupper(get("server_name")[0])) + get("server_name").substr(1)
        : !get("redis_version").empty() ? "Redis" : "";
    const auto version = get("valkey_version").empty() ? get("redis_version") : get("valkey_version");
    auto text = name + " " + version;
    const auto first = text.find_first_not_of(' '), last = text.find_last_not_of(' ');
    return first == std::string::npos ? "" : text.substr(first, last - first + 1);
}

// Keeps the newest samples, at most kept.
inline std::vector<Sample> add(std::vector<Sample> history, Sample next) {
    history.push_back(std::move(next));
    if (history.size() > kept) history.erase(history.begin(), history.end() - kept);
    return history;
}

// The cache hit rate between two samples (keyspace hits over hits and misses in that interval), or over the server's
// lifetime for the first sample. NaN when nothing was looked up.
inline double hitRate(const Sample* before, const Sample& now) {
    double hits = now.number("keyspace_hits"), misses = now.number("keyspace_misses");
    if (before) { hits -= before->number("keyspace_hits"); misses -= before->number("keyspace_misses"); }
    return hits + misses > 0 && hits >= 0 && misses >= 0 ? hits / (hits + misses) : NAN;
}

inline std::string persistence(const Sample& now) {
    std::vector<std::string> parts;
    if (now.get("rdb_bgsave_in_progress") == "1") parts.push_back("snapshot in progress");
    if (const auto status = now.get("rdb_last_bgsave_status"); !status.empty() && status != "ok") parts.push_back("last snapshot " + status);
    if (now.get("aof_enabled") == "1") {
        parts.insert(parts.begin(), "Append-only file on" + std::string(now.get("aof_rewrite_in_progress") == "1" ? ", rewrite in progress" : ""));
        if (const auto write = now.get("aof_last_write_status"); !write.empty() && write != "ok") parts.push_back("last write " + write);
    } else if (now.get("aof_enabled") == "0") parts.insert(parts.begin(), "Append-only file off");
    std::string joined;
    for (const auto& part : parts) joined += (joined.empty() ? "" : " · ") + part;
    return joined;
}

inline InsightReport report(const std::vector<Sample>& history) {
    if (history.empty()) return {{}, std::nullopt, "Reading INFO…", {}};
    const auto& now = history.back();
    const Sample* before = history.size() > 1 ? &history[history.size() - 2] : nullptr;
    std::vector<double> rates;
    for (size_t i = 0; i < history.size(); ++i) rates.push_back(hitRate(i == 0 ? nullptr : &history[i - 1], history[i]));
    const auto hit = [](double rate) { return std::isnan(rate) ? std::string("no lookups") : RedisText::percent(rate); };
    std::string lastSave;
    if (const auto seconds = now.number("rdb_last_save_time"); seconds > 0) {
        lastSave = RedisText::clock(seconds, "%x %X");
        if (const auto changes = now.get("rdb_changes_since_last_save"); !changes.empty())
            lastSave += " · " + RedisText::grouped(static_cast<long long>(now.number("rdb_changes_since_last_save"))) + " changes since";
    }
    std::string memory;
    if (!now.get("used_memory_human").empty()) {
        memory = now.get("used_memory_human") + " · peak " + now.get("used_memory_peak_human");
        if (const auto cap = now.get("maxmemory_human"); !cap.empty() && cap != "0B") memory += " · limit " + cap;
    }
    std::string modeRole = now.get("redis_mode");
    if (!now.get("role").empty()) modeRole += (modeRole.empty() ? "" : " · ") + now.get("role");
    std::string clients;
    if (!now.get("connected_clients").empty()) {
        clients = now.get("connected_clients") + " connected";
        if (now.number("blocked_clients") > 0) clients += " · " + now.get("blocked_clients") + " blocked";
    }
    std::string eviction;
    if (!now.get("maxmemory_policy").empty()) {
        eviction = now.get("maxmemory_policy");
        if (const auto evicted = now.number("evicted_keys"); std::isfinite(evicted)) eviction += " · " + RedisText::grouped(static_cast<long long>(evicted)) + " keys evicted";
    }
    auto facts = ServerFacts::kept({
        {"Server", product(now.info)}, {"Mode and role", modeRole}, {"Memory used", memory},
        {"Fragmentation ratio", now.get("mem_fragmentation_ratio")}, {"Operations per second", now.get("instantaneous_ops_per_sec")},
        {"Cache hit rate", hit(rates.back()) + (before ? " in the last interval" : " since the server started")},
        {"Clients", clients}, {"Eviction policy", eviction}, {"Last RDB save", lastSave}, {"Persistence", persistence(now)},
        {"Up for", ServerFacts::uptime(ServerFacts::number(now.get("uptime_in_seconds")))}});
    const auto series = [&](const char* name) { std::vector<double> values; for (const auto& s : history) values.push_back(s.number(name)); return values; };
    const auto usedMemory = series("used_memory");
    std::vector<double> ratePercent;
    for (const auto r : rates) ratePercent.push_back(std::isnan(r) ? NAN : r * 100);
    std::vector<RedisFigures::Spark> rows{
        {"Memory used", usedMemory, Figures::bytes(usedMemory.back()), "teal", ""},
        {"Fragmentation ratio", series("mem_fragmentation_ratio"), now.get("mem_fragmentation_ratio"), "warn", ""},
        {"Operations per second", series("instantaneous_ops_per_sec"), now.get("instantaneous_ops_per_sec"), "accent", ""},
        {"Cache hit rate", ratePercent, hit(rates.back()), "series:1", ""},
        {"Connected clients", series("connected_clients"), now.get("connected_clients"), "series:4", ""}};
    const double span = now.at - history.front().at;
    const auto caption = "INFO is read every " + std::to_string(intervalSeconds) + " seconds while this view is open; each line covers the last " +
        RedisText::grouped(static_cast<long long>(history.size())) + " " +
        (history.size() == 1 ? std::string("sample.") : "samples (" + ServerFacts::uptime(span) + "), scaled to its own range.");
    auto samples = Figures::table({"Read at", "Memory used", "Fragmentation", "Operations per second", "Hit rate", "Clients"});
    for (size_t i = history.size(); i-- > 0;) {
        const auto& s = history[i];
        Figures::addRow(samples, {RedisText::clock(s.at, "%H:%M:%S"), Figures::bytes(s.number("used_memory")), s.get("mem_fragmentation_ratio"),
            s.get("instantaneous_ops_per_sec"), std::isnan(rates[i]) ? "" : RedisText::fixed(rates[i] * 100, 1) + "%", s.get("connected_clients")});
    }
    auto keyspace = Figures::table({"Database", "Keys", "Expiring", "Average TTL"});
    std::vector<std::pair<int, std::string>> databases;
    for (const auto& [name, value] : now.info)
        if (name.size() > 2 && name.starts_with("db") && std::ranges::all_of(name.substr(2), [](char c) { return g_ascii_isdigit(c); }))
            databases.emplace_back(std::atoi(name.c_str() + 2), value);
    std::ranges::sort(databases);
    for (const auto& [number, value] : databases) {
        std::map<std::string, std::string> parts;
        size_t at = 0;
        while (at < value.size()) {
            auto comma = value.find(',', at);
            if (comma == std::string::npos) comma = value.size();
            const auto part = value.substr(at, comma - at);
            if (const auto eq = part.find('='); eq != std::string::npos) parts[part.substr(0, eq)] = part.substr(eq + 1);
            at = comma + 1;
        }
        const auto count = [&](const char* name) { return RedisText::grouped(static_cast<long long>(ServerFacts::number(parts[name]).value_or(0))); };
        const auto ttl = ServerFacts::number(parts["avg_ttl"]).value_or(0);
        Figures::addRow(keyspace, {"db" + std::to_string(number), count("keys"), count("expires"), ttl > 0 ? ServerFacts::uptime(ttl / 1000) : ""});
    }
    std::vector<InsightSection> sections;
    sections.push_back({"Samples", "The samples behind the lines, newest first.", std::move(samples)});
    sections.push_back({"Keyspace", "Keys per database from INFO keyspace.", std::move(keyspace)});
    return {std::move(facts), RedisFigures::sparklines(rows, 860), caption, std::move(sections)};
}
}  // namespace RedisLive
