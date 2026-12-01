#pragma once

#include "redis_figures.hpp"
#include "server_overview.hpp"

#include <algorithm>
#include <map>
#include <optional>
#include <string>
#include <vector>

// The slow log and latency monitor (README, Redis slow log and latency): SLOWLOG GET 128 with each command's duration,
// arguments and client, and LATENCY LATEST with each event's LATENCY HISTORY drawn as a chart. Both are admin commands
// the account needs permission for; the view says so when it hasn't, and says when latency monitoring is off
// (latency-monitor-threshold 0).
namespace RedisLatency {
constexpr int slowLogCount = 128;
inline const std::string slowLogDenied = "Reading the slow log needs the SLOWLOG GET permission (+slowlog|get) for this account.";
inline const std::string latencyDenied = "Reading latency events needs the LATENCY LATEST and LATENCY HISTORY permissions (+latency|latest, +latency|history) for this account.";
inline const std::string monitorOff = "Latency monitoring is off: latency-monitor-threshold is 0, so Redis records no latency events. An administrator can turn it on with CONFIG SET latency-monitor-threshold <milliseconds>.";

struct SlowEntry { long long id = 0, time = 0, micros = 0; std::vector<std::string> arguments; std::string client, name; };
struct Event { std::string name; long long time = 0, latest = 0, max = 0; };

struct Reading {
    std::string server;
    std::vector<SlowEntry> slow;
    long long slowLength = -1;
    std::string slowNote;
    // slowlog-log-slower-than in microseconds when the account may read it, else empty.
    std::string slowerThan;
    std::vector<Event> events;
    std::map<std::string, std::vector<std::pair<long long, long long>>> history;
    std::string latencyNote;
    // latency-monitor-threshold in milliseconds when known (CONFIG GET or LATENCY DOCTOR), else empty.
    std::string threshold;
};

// A SLOWLOG GET entry: id, Unix time, microseconds, arguments, and (Redis 4+) client address and name.
inline std::optional<SlowEntry> parseSlow(const RedisNode& entry) {
    const auto& parts = entry.all();
    if (parts.size() < 4) return std::nullopt;
    SlowEntry result{parts[0].number(), parts[1].number(), parts[2].number(), {}, parts.size() > 4 ? parts[4].value() : "", parts.size() > 5 ? parts[5].value() : ""};
    for (const auto& a : parts[3].all()) result.arguments.push_back(a.value());
    return result;
}

// A LATENCY LATEST row: event name, Unix time of the latest spike, its milliseconds, the most ever.
inline std::optional<Event> parseEvent(const RedisNode& row) {
    const auto& parts = row.all();
    if (parts.size() < 4) return std::nullopt;
    return Event{parts[0].value(), parts[1].number(), parts[2].number(), parts[3].number()};
}

// Monitoring is off when the threshold reads 0, or when LATENCY DOCTOR says it's disabled.
inline std::string thresholdFromDoctor(const std::string& doctor) {
    std::string lowered = RedisText::lower(doctor);
    return lowered.find("latency monitoring is disabled") != std::string::npos ? "0" : "";
}

// A command line as the slow log keeps it: arguments quoted when they hold spaces, clipped.
inline std::string command(const std::vector<std::string>& arguments, size_t take = SIZE_MAX) {
    std::string text;
    for (size_t i = 0; i < arguments.size() && i < take; ++i) {
        const auto& a = arguments[i];
        std::string shown = a;
        if (a.empty() || std::ranges::any_of(a, [](char c) { return g_ascii_isspace(c); })) {
            shown = "\"";
            for (const char c : a) { if (c == '"') shown += "\\\""; else shown += c; }
            shown += "\"";
        }
        text += (i ? " " : "") + shown;
    }
    return g_utf8_strlen(text.c_str(), -1) > 200 ? std::string(text.c_str(), g_utf8_offset_to_pointer(text.c_str(), 200) - text.c_str()) + "…" : text;
}

inline std::string clock(long long seconds) { return RedisText::clock(static_cast<double>(seconds)); }

inline InsightReport report(const Reading& reading) {
    const SlowEntry* slowest = nullptr;
    for (const auto& e : reading.slow) if (!slowest || e.micros > slowest->micros) slowest = &e;
    const auto monitor = reading.threshold == "0" ? "Off (latency-monitor-threshold is 0)"
        : !reading.threshold.empty() ? "On · events over " + reading.threshold + " ms" : !reading.events.empty() ? "On" : "";
    std::string entries;
    if (reading.slowNote.empty())
        entries = reading.slowLength >= 0 && reading.slowLength > static_cast<long long>(reading.slow.size())
            ? RedisText::grouped(static_cast<long long>(reading.slow.size())) + " newest of " + RedisText::grouped(reading.slowLength)
            : RedisText::grouped(static_cast<long long>(reading.slow.size()));
    auto facts = ServerFacts::kept({
        {"Server", reading.server}, {"Slow log entries", entries},
        {"Logged when slower than", reading.slowerThan.empty() ? "" : reading.slowerThan == "-1" ? "Never (slow log off)"
            : Figures::micros(ServerFacts::number(reading.slowerThan).value_or(0))},
        {"Slowest logged", slowest ? Figures::micros(static_cast<double>(slowest->micros)) + " · " + command(slowest->arguments, 3) : ""},
        {"Latency monitor", monitor},
        {"Latency events", reading.latencyNote.empty() ? RedisText::grouped(static_cast<long long>(reading.events.size())) : ""}});
    std::optional<Figure> figure;
    std::string caption;
    const bool anyHistory = std::ranges::any_of(reading.history, [](const auto& h) { return !h.second.empty(); });
    if (anyHistory) {
        std::vector<RedisFigures::Series> series;
        int i = 0;
        for (const auto& [name, points] : reading.history) {
            RedisFigures::Series s{name, {}, Figures::series(i++)};
            for (const auto& [t, ms] : points) s.points.emplace_back(static_cast<double>(t), static_cast<double>(ms));
            series.push_back(std::move(s));
        }
        figure = RedisFigures::lines(series, 860, 260, "ms");
        caption = "Each line is a latency event from LATENCY HISTORY: the spikes over latency-monitor-threshold Redis recorded for it, in milliseconds, at most one a second and the last 160 kept.";
    } else if (!reading.slow.empty()) {
        auto top = reading.slow;
        std::ranges::stable_sort(top, [](const auto& a, const auto& b) { return a.micros > b.micros; });
        if (top.size() > 12) top.resize(12);
        const double most = std::max(1.0, static_cast<double>(top[0].micros));
        std::vector<Figures::BarRow> rows;
        for (const auto& e : top)
            rows.push_back({command(e.arguments, 2), {{e.micros / most, "accent", ""}}, Figures::micros(static_cast<double>(e.micros)), "",
                command(e.arguments) + " · " + Figures::micros(static_cast<double>(e.micros)) + " at " + clock(e.time)});
        figure = Figures::bars(rows, 860, 260);
        caption = (reading.threshold == "0" ? monitorOff + " " : !reading.latencyNote.empty() ? reading.latencyNote + " " : std::string("No latency events are recorded. ")) +
            "The bars are the slowest commands in the slow log; durations are the command's own execution time, not counting network or queueing.";
    } else caption = !reading.slowNote.empty() && !reading.latencyNote.empty() ? reading.slowNote + " " + reading.latencyNote
        : reading.threshold == "0" ? monitorOff + " The slow log is empty." : "The slow log is empty and no latency events are recorded.";
    auto slow = Figures::table({"ID", "Time", "Duration", "Command", "Client", "Client name"});
    for (const auto& e : reading.slow)
        Figures::addRow(slow, {std::to_string(e.id), clock(e.time), Figures::micros(static_cast<double>(e.micros)), command(e.arguments), e.client, e.name});
    auto events = Figures::table({"Event", "Latest at", "Latest", "Most ever", "Samples kept"});
    for (const auto& e : reading.events) {
        const auto found = reading.history.find(e.name);
        Figures::addRow(events, {e.name, clock(e.time), RedisText::grouped(e.latest) + " ms", RedisText::grouped(e.max) + " ms",
            found == reading.history.end() ? "" : RedisText::grouped(static_cast<long long>(found->second.size()))});
    }
    std::vector<InsightSection> sections;
    sections.push_back({"Slow log", !reading.slowNote.empty() ? reading.slowNote : reading.slow.empty() ? "The slow log is empty."
        : "Commands slower than slowlog-log-slower-than, newest first, from SLOWLOG GET 128. Redis keeps at most 32 arguments of each, and 128 characters of each argument.", std::move(slow)});
    sections.push_back({"Latency events", !reading.latencyNote.empty() ? reading.latencyNote : reading.threshold == "0" ? monitorOff
        : reading.events.empty() ? "No event has crossed latency-monitor-threshold since the server started or the monitor was reset."
        : "Latency events from LATENCY LATEST: the newest spike and the worst one for each.", std::move(events)});
    return {std::move(facts), std::move(figure), caption, std::move(sections)};
}
}  // namespace RedisLatency
