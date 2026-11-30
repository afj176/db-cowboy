#pragma once

#include "figures.hpp"

#include <regex>

// A traced CQL query (README, Cassandra tracing): the server records each step of the request in system_traces, by
// node and thread, with the microseconds since the request started on that node. This draws them on a timeline and
// reads the tombstones and SSTables the steps report.
namespace CqlTrace {
struct Event { std::string source, thread; long long elapsed = 0; std::string activity; };
struct Trace { std::string coordinator; long long durationMicros = 0; std::string request, started; std::vector<Event> events; };

inline const std::regex& readPattern() {
    static const std::regex pattern(R"(Read (\d+) live rows? and (\d+) tombstone)", std::regex::icase);
    return pattern;
}
inline const std::regex& ssTablePattern() {
    static const std::regex pattern(R"(Merged data from memtables and (\d+) sstables)", std::regex::icase);
    return pattern;
}

inline std::string grouped(long long value) {
    auto text = std::to_string(value);
    for (int i = static_cast<int>(text.size()) - 3; i > 0; i -= 3) text.insert(static_cast<size_t>(i), ",");
    return text;
}

inline InsightReport report(const Trace& trace) {
    auto events = trace.events;
    std::ranges::stable_sort(events, [](const Event& a, const Event& b) { return a.source != b.source ? a.source < b.source : a.elapsed < b.elapsed; });
    std::vector<std::string> sources;
    long long live = 0, tombstones = 0, ssTables = 0;
    bool reads = false, merges = false;
    for (const auto& e : events) {
        if (std::ranges::find(sources, e.source) == sources.end()) sources.push_back(e.source);
        std::smatch match;
        if (std::regex_search(e.activity, match, readPattern())) { reads = true; live += std::stoll(match[1].str()); tombstones += std::stoll(match[2].str()); }
        if (std::regex_search(e.activity, match, ssTablePattern())) { merges = true; ssTables += std::stoll(match[1].str()); }
    }
    InsightReport result;
    result.facts = ServerFacts::kept({
        {"Request", trace.request}, {"Coordinator", trace.coordinator},
        {"Duration", trace.durationMicros > 0 ? Figures::micros(static_cast<double>(trace.durationMicros)) : ""},
        {"Started", trace.started}, {"Nodes involved", std::to_string(sources.size())}, {"Steps", std::to_string(events.size())},
        {"Rows read", reads ? grouped(live) : ""}, {"Tombstones read", reads ? grouped(tombstones) : ""}, {"SSTables merged", merges ? grouped(ssTables) : ""}});
    // Each step lasts until the next step on the same node; the coordinator's lane comes first.
    std::ranges::stable_sort(sources, [&](const std::string& a, const std::string& b) {
        return (a == trace.coordinator) != (b == trace.coordinator) ? a == trace.coordinator : a < b;
    });
    std::vector<Figures::TimelineEvent> timeline;
    for (const auto& source : sources) {
        std::vector<const Event*> steps;
        for (const auto& e : events) if (e.source == source) steps.push_back(&e);
        for (size_t i = 0; i < steps.size(); ++i) {
            const auto end = i + 1 < steps.size() ? steps[i + 1]->elapsed : steps[i]->elapsed;
            std::smatch match;
            const bool heavy = std::regex_search(steps[i]->activity, match, readPattern()) && std::stoll(match[2].str()) > 0;
            timeline.push_back({source == trace.coordinator ? source + " (coordinator)" : source, static_cast<double>(steps[i]->elapsed), static_cast<double>(end),
                steps[i]->activity, heavy ? "accent" : Figures::series(i % 2 == 0 ? 0 : 1), std::to_string(i)});
        }
    }
    auto ordered = events;
    std::ranges::stable_sort(ordered, [](const Event& a, const Event& b) { return a.elapsed != b.elapsed ? a.elapsed < b.elapsed : a.source < b.source; });
    auto table = Figures::table({"Elapsed", "Node", "Thread", "Step"});
    for (const auto& e : ordered) Figures::addRow(table, {Figures::micros(static_cast<double>(e.elapsed)), e.source, e.thread, e.activity});
    if (!events.empty()) result.figure = Figures::timeline(timeline, 860, 190);
    result.caption = events.empty() ? "The server recorded no trace events for this request."
        : std::string("Each lane is a node; each bar is a step of the request, lasting until that node's next step. Times count from when the request reached each node.") +
            (tombstones > 0 ? " Copper steps read tombstones, which slow reads down until compaction removes them." : "");
    result.sections.push_back({"Steps", "From system_traces.events, in the order they happened.", std::move(table)});
    return result;
}
}  // namespace CqlTrace
