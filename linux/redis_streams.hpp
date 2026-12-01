#pragma once

#include "redis_figures.hpp"
#include "server_overview.hpp"

#include <algorithm>
#include <map>
#include <optional>
#include <string>
#include <vector>

// Streams and their consumer groups (README, Redis streams): XINFO STREAM (FULL when the server allows it), XINFO
// GROUPS with each group's lag, pending count, last delivered ID and entries read, XINFO CONSUMERS with each
// consumer's idle time and pending count, and the XPENDING summary. Consumers holding entries while idle are flagged
// as stuck. Lag and entries read need Redis 7 or later. All of it only reads.
namespace RedisStreams {
// A consumer with pending entries that hasn't read for this long is stuck.
constexpr long long stuckAfterMilliseconds = 5 * 60'000;
// A consumer with nothing pending that hasn't read for this long is idle.
constexpr long long idleAfterMilliseconds = 60 * 60'000;
constexpr size_t streamLimit = 200;

struct Group { std::string name; long long consumers = 0, pending = 0; std::string lastDelivered; std::optional<long long> entriesRead, lag; };
struct Consumer { std::string group, name; long long pending = 0, idleMilliseconds = 0, inactiveMilliseconds = -1; };
struct PendingEntry { std::string group, id, consumer; long long deliveredAt = 0, deliveries = 0; };
struct Summary { std::string group; long long count = 0; std::string lowest, highest; std::vector<std::pair<std::string, long long>> consumers; };

struct Reading {
    std::string server;
    int major = 0;
    std::vector<std::pair<std::string, long long>> streams;
    size_t sampled = 0;
    std::string key;
    std::map<std::string, std::string> info;
    std::vector<Group> groups;
    std::vector<Consumer> consumers;
    std::vector<Summary> summaries;
    std::vector<PendingEntry> pending;
    std::string fullNote, note;
};

inline std::string targetName(const std::string& key) { return "Stream · " + key; }

inline std::string duration(long long milliseconds) {
    return milliseconds < 1000 ? RedisText::grouped(milliseconds) + " ms" : ServerFacts::uptime(milliseconds / 1000.0);
}

struct State { std::string state, reason; };

// "Stuck", "Idle" or "Active", with the reason.
inline State state(long long pending, long long idleMilliseconds) {
    if (pending > 0 && idleMilliseconds >= stuckAfterMilliseconds)
        return {"Stuck", "holds " + RedisText::grouped(pending) + " pending and hasn't read for " + duration(idleMilliseconds)};
    if (pending == 0 && idleMilliseconds >= idleAfterMilliseconds) return {"Idle", "hasn't read for " + duration(idleMilliseconds)};
    return {"Active", ""};
}

// XINFO STREAM's fields as text: numbers and IDs as they are, an entry as its ID.
inline void readInfo(Reading& reading, const RedisNode& info) {
    const auto& items = info.all();
    for (size_t i = 0; i + 1 < items.size(); i += 2) {
        const auto& value = items[i + 1];
        reading.info[items[i].value()] = value.isArray() && !value.items.empty() && !value.items[0].isArray() ? value.items[0].value()
            : value.isArray() ? "" : value.value();
    }
}

inline Group parseGroup(const RedisNode& group) {
    return {group.get("name").value(), group.get("consumers").number(), group.get("pending").number(), group.get("last-delivered-id").value(),
        group.get("entries-read").maybeNumber(), group.get("lag").maybeNumber()};
}

inline Consumer parseConsumer(const std::string& group, const RedisNode& consumer) {
    return {group, consumer.get("name").value(), consumer.get("pending").number(), consumer.get("idle").number(),
        consumer.get("inactive").maybeNumber().value_or(-1)};
}

// The XPENDING summary form: count, lowest and highest pending ID, and the count per consumer.
inline Summary parseSummary(const std::string& group, const RedisNode& reply) {
    const auto& parts = reply.all();
    if (parts.size() < 4) return {group, 0, "", "", {}};
    Summary summary{group, parts[0].number(), parts[1].value(), parts[2].value(), {}};
    for (const auto& c : parts[3].all())
        summary.consumers.emplace_back(!c.all().empty() ? c.all()[0].value() : "", c.all().size() > 1 ? c.all()[1].number() : 0);
    return summary;
}

// The pending entries of each group in XINFO STREAM FULL: ID, consumer, delivery time and count.
inline void readFull(Reading& reading, const RedisNode& full) {
    for (const auto& group : full.get("groups").all()) {
        const auto name = group.get("name").value();
        for (const auto& pending : group.get("pending").all()) {
            const auto& p = pending.all();
            if (p.size() >= 4) reading.pending.push_back({name, p[0].value(), p[1].value(), p[2].number(), p[3].number()});
        }
    }
}

inline InsightReport report(const Reading& reading) {
    const auto info = [&](const char* name) { const auto found = reading.info.find(name); return found == reading.info.end() ? std::string{} : found->second; };
    struct Flagged { const Consumer* consumer; State state; };
    std::vector<Flagged> flagged;
    for (const auto& c : reading.consumers) flagged.push_back({&c, state(c.pending, c.idleMilliseconds)});
    const auto stuck = std::ranges::count_if(flagged, [](const auto& f) { return f.state.state == "Stuck"; });
    const bool lagKnown = std::ranges::any_of(reading.groups, [](const auto& g) { return g.lag.has_value(); });
    const bool old = reading.major > 0 && reading.major < 7;
    const auto count = [&](const char* name) { return info(name).empty() ? "" : RedisText::grouped(static_cast<long long>(ServerFacts::number(info(name)).value_or(0))); };
    auto facts = ServerFacts::kept({
        {"Server", reading.server},
        {"Streams in the sample", RedisText::grouped(static_cast<long long>(reading.streams.size())) + " of " + RedisText::grouped(static_cast<long long>(reading.sampled)) + " keys"},
        {"Stream", reading.key}, {"Entries", count("length")},
        {"First and last entry", info("first-entry").empty() ? "" : info("first-entry") + " … " + info("last-entry")},
        {"Last generated ID", info("last-generated-id")}, {"Entries ever added", count("entries-added")},
        {"Consumer groups", reading.key.empty() ? "" : RedisText::grouped(static_cast<long long>(reading.groups.size()))},
        {"Consumers", reading.key.empty() ? "" : RedisText::grouped(static_cast<long long>(reading.consumers.size())) + (stuck > 0 ? " · " + RedisText::grouped(stuck) + " stuck" : "")},
        {"Lag", reading.groups.empty() || lagKnown ? "" : old ? "Needs Redis 7 or later" : "Not known for these groups"}});
    std::optional<Figure> figure;
    std::string caption;
    if (reading.key.empty())
        caption = !reading.note.empty() ? reading.note : reading.streams.empty()
            ? "No streams among the " + RedisText::grouped(static_cast<long long>(reading.sampled)) + " keys sampled." : "Choose a stream to read its consumer groups.";
    else if (reading.groups.empty()) caption = reading.key + " has no consumer groups.";
    else {
        double most = 1;
        for (const auto& g : reading.groups) most = std::max(most, static_cast<double>(g.pending + g.lag.value_or(0)));
        std::vector<Figures::BarRow> rows;
        for (const auto& g : reading.groups)
            rows.push_back({g.name, {
                {g.pending / most, "warn", g.name + " · " + RedisText::grouped(g.pending) + " delivered but not acknowledged"},
                {g.lag.value_or(0) / most, "accent", g.lag ? g.name + " · " + RedisText::grouped(*g.lag) + " entries not yet delivered" : g.name + " · lag not known"}},
                (g.lag ? "lag " + RedisText::grouped(*g.lag) : std::string("lag ?")) + " · " + RedisText::grouped(g.pending) + " pending", g.name, ""});
        figure = Figures::bars(rows, 860, 220, 150);
        caption = "Each bar is a consumer group: the pending entries (delivered, not yet acknowledged) and then its lag (entries added since the group last read).";
        if (!lagKnown && old) caption += " Lag needs Redis 7 or later.";
        if (stuck > 0) caption += " " + RedisText::grouped(stuck) + " consumer" + (stuck == 1 ? " holds" : "s hold") + " pending entries without reading for over " + duration(stuckAfterMilliseconds) + ".";
    }
    auto groups = Figures::table({"Group", "Consumers", "Pending", "Last delivered ID", "Entries read", "Lag", "Pending IDs"});
    for (const auto& g : reading.groups) {
        const auto summary = std::ranges::find(reading.summaries, g.name, &Summary::group);
        Figures::addRow(groups, {g.name, RedisText::grouped(g.consumers), RedisText::grouped(g.pending), g.lastDelivered,
            g.entriesRead ? RedisText::grouped(*g.entriesRead) : "", g.lag ? RedisText::grouped(*g.lag) : old ? "Redis 7+" : "",
            summary != reading.summaries.end() && summary->count > 0 ? summary->lowest + " … " + summary->highest : ""});
    }
    auto ordered = flagged;
    const auto rank = [](const std::string& s) { return s == "Stuck" ? 0 : s == "Idle" ? 1 : 2; };
    std::ranges::stable_sort(ordered, [&](const Flagged& a, const Flagged& b) {
        return rank(a.state.state) != rank(b.state.state) ? rank(a.state.state) < rank(b.state.state) : a.consumer->group < b.consumer->group; });
    auto consumers = Figures::table({"Group", "Consumer", "Pending", "Idle", "Inactive", "State"});
    for (const auto& [c, s] : ordered)
        Figures::addRow(consumers, {c->group, c->name, RedisText::grouped(c->pending), duration(c->idleMilliseconds),
            c->inactiveMilliseconds < 0 ? "" : duration(c->inactiveMilliseconds), s.reason.empty() ? s.state : s.state + ": " + s.reason});
    auto pending = Figures::table({"Group", "Entry ID", "Consumer", "Last delivered", "Deliveries"});
    for (const auto& p : reading.pending)
        Figures::addRow(pending, {p.group, p.id, p.consumer, p.deliveredAt <= 0 ? "" : RedisText::clock(p.deliveredAt / 1000.0), RedisText::grouped(p.deliveries)});
    auto streams = Figures::table({"Stream", "Entries"});
    for (const auto& [key, length] : reading.streams) Figures::addRow(streams, {key, RedisText::grouped(length)});
    std::vector<InsightSection> sections;
    sections.push_back({"Groups", reading.key.empty() ? "Choose a stream." : "From XINFO GROUPS and the XPENDING summary.", std::move(groups)});
    sections.push_back({"Consumers", "From XINFO CONSUMERS. A consumer is stuck when it holds pending entries and hasn't read for " + duration(stuckAfterMilliseconds) +
        ", idle when it holds none and hasn't read for " + duration(idleAfterMilliseconds) + ".", std::move(consumers)});
    sections.push_back({"Pending entries", !reading.fullNote.empty() ? reading.fullNote
        : "The oldest pending entries of each group (up to 10) from XINFO STREAM FULL, with how often each was delivered.", std::move(pending)});
    sections.push_back({"Streams", !reading.note.empty() ? reading.note
        : "Streams among the " + RedisText::grouped(static_cast<long long>(reading.sampled)) + " keys sampled with SCAN TYPE stream.", std::move(streams)});
    return {std::move(facts), std::move(figure), caption, std::move(sections)};
}
}  // namespace RedisStreams
