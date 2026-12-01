#pragma once

#include "arango_collections.hpp"

#include <json-glib/json-glib.h>

#include <map>

// AQL queries in ArangoDB (README, ArangoDB queries): the queries running now and the recent slow ones from
// /_api/query/current and /_api/query/slow with their bind variables, run time and state, the tracking settings from
// /_api/query/properties, and a profiled run's plan with each step's own run time and row counts. Nothing here kills a
// query or changes a setting.
namespace ArangoQueries {
struct Query {
    std::string id;
    bool slow = false;
    std::string user, aql, bindVars;
    double seconds = 0;
    std::string state, started;
    bool stream = false;
    long long peakMemory = 0;
};
struct Tracking {
    bool enabled = false, trackSlow = false, trackBindVars = false;
    double slowThreshold = 0, streamingThreshold = 0;
    long long maxSlow = 0, maxLength = 0;
};
struct Reading { std::vector<Query> running, slow; std::optional<Tracking> tracking; std::vector<std::string> notes; };

// Who sees what: ArangoDB lists other accounts' queries only to a superuser.
inline const std::string rightsNote = "ArangoDB lists other accounts' queries only to a superuser (read-write on the _system database); other accounts see their own.";

using ArangoCollections::member;
using ArangoCollections::grouped;
using ArangoCollections::join;
using ArangoServices::text;

inline double number(JsonObject* holder, const char* name) { return ArangoCollections::number(member(holder, name)).value_or(0); }
inline bool flag(JsonObject* holder, const char* name) { return ArangoCollections::boolean(member(holder, name)).value_or(false); }

inline Query readQuery(JsonObject* item, bool slow) {
    std::string binds;
    if (auto values = ArangoCollections::objectMember(item, "bindVars"); values && json_object_get_size(values) > 0)
        binds = ArangoCollections::raw(member(item, "bindVars"));
    return {text(item, "id"), slow, text(item, "user"), text(item, "query"), binds, number(item, "runTime"), text(item, "state"), text(item, "started"),
        flag(item, "stream"), static_cast<long long>(number(item, "peakMemoryUsage"))};
}

inline Tracking readTracking(JsonObject* item) {
    return {flag(item, "enabled"), flag(item, "trackSlowQueries"), flag(item, "trackBindVars"), number(item, "slowQueryThreshold"),
        number(item, "slowStreamingQueryThreshold"), static_cast<long long>(number(item, "maxSlowQueries")), static_cast<long long>(number(item, "maxQueryStringLength"))};
}

// "1.5 s" or "0.25 s".
inline std::string seconds(double value) {
    auto result = Figures::format(value >= 10 ? "%.1f" : "%.2f", value);
    while (result.find('.') != std::string::npos && (result.back() == '0' || result.back() == '.')) {
        const bool dot = result.back() == '.';
        result.pop_back();
        if (dot) break;
    }
    return result + " s";
}

inline std::string clip(const std::string& text, size_t length) {
    std::string flat;
    bool space = false;
    for (const char ch : text) {
        if (ch == '\n' || ch == '\r' || ch == '\t' || ch == ' ') { space = !flat.empty(); continue; }
        if (space) { flat += ' '; space = false; }
        flat += ch;
    }
    if (g_utf8_strlen(flat.c_str(), -1) > static_cast<glong>(length))
        flat = flat.substr(0, static_cast<size_t>(g_utf8_offset_to_pointer(flat.c_str(), static_cast<glong>(length)) - flat.c_str())) + "…";
    return flat;
}

inline InsightReport report(const Reading& reading) {
    const auto& t = reading.tracking;
    InsightReport result;
    result.facts = ServerFacts::kept({{"Tracking", t ? (t->enabled ? "On" : "Off") : ""},
        {"Slow query threshold", t ? seconds(t->slowThreshold) + (t->trackSlow ? "" : " (slow queries not kept)") : ""},
        {"Streaming threshold", t ? seconds(t->streamingThreshold) : ""}, {"Slow queries kept", t ? grouped(t->maxSlow) : ""},
        {"Bind variables", t ? (t->trackBindVars ? "Recorded" : "Not recorded") : ""}, {"Query text kept", t ? grouped(t->maxLength) + " characters" : ""},
        {"Running now", grouped(static_cast<long long>(reading.running.size()))}, {"Recent slow", grouped(static_cast<long long>(reading.slow.size()))}});
    // The longest queries first, running ones in copper and finished slow ones in teal.
    auto all = reading.running;
    all.insert(all.end(), reading.slow.begin(), reading.slow.end());
    double longest = 1e-6;
    for (const auto& q : all) longest = std::max(longest, q.seconds);
    auto ordered = all;
    std::ranges::stable_sort(ordered, [](const auto& a, const auto& b) { return a.seconds > b.seconds; });
    std::vector<Figures::BarRow> bars;
    for (const auto& q : ordered) {
        if (bars.size() == 16) break;
        bars.push_back({clip(q.aql, 48), {{q.seconds / longest, q.slow ? "teal" : "accent", std::string(q.slow ? "Slow, finished" : "Running") + " · " + seconds(q.seconds)}},
            seconds(q.seconds), q.id, q.user + " · " + clip(q.aql, 300)});
    }
    if (!bars.empty()) result.figure = Figures::bars(bars, 860, 320, 90);
    auto table = [](const std::vector<Query>& queries) {
        auto listed = Figures::table({"Query", "User", "State", "Run time", "Started", "Bind variables", "AQL"});
        for (const auto& q : queries)
            Figures::addRow(listed, {q.id, q.user, !q.state.empty() ? q.state : q.slow ? "finished" : "running", seconds(q.seconds), q.started,
                q.bindVars.size() > 500 ? q.bindVars.substr(0, 500) + "…" : q.bindVars, clip(q.aql, 1000) + (q.stream ? " (streaming)" : "")});
        return listed;
    };
    auto notes = rightsNote;
    for (const auto& note : reading.notes) notes += " " + note;
    result.caption = all.empty() ? "No queries are running and none were slow recently. " + rightsNote
        : "Each bar is a query's run time: running in copper, finished slow queries in teal. DB Cowboy only reads these lists; it never kills a query.";
    result.sections.push_back({"Running", reading.running.empty() ? "No AQL queries are running in this database. " + notes
        : "AQL queries running now, from /_api/query/current. " + notes, table(reading.running)});
    result.sections.push_back({"Slow", reading.slow.empty() ? "No slow queries are recorded" + (t ? " (threshold " + seconds(t->slowThreshold) + ")" : std::string()) + ". " + notes
        : "Finished queries that ran longer than the threshold, from /_api/query/slow. " + notes, table(reading.slow)});
    return result;
}

// ---- Profile ----

// One step of a profiled plan: where it sits, what it produced, how often it was called, and its own time.
struct ProfiledStep {
    int depth = 0;
    std::string label, detail;
    double estimatedItems = 0, cost = 0;
    bool fullScan = false;
    long long items = 0, calls = 0, filtered = 0;
    double seconds = 0, share = 0;
};
struct Profile {
    std::vector<ProfiledStep> steps;
    std::vector<std::pair<std::string, double>> phases;
    double seconds = 0;
    size_t rows = 0;
    bool more = false;
    long long scannedFull = 0, scannedIndex = 0, filtered = 0, peakMemory = 0;
    std::vector<std::string> rules, indexes, warnings;
};

struct Counted { long long items = 0, calls = 0, filtered = 0; double runtime = 0; };

// The profile's numbers by plan node id, and each node's own time: ArangoDB reports a node's run time including the
// nodes it reads from, so its own time is its run time less its dependencies'.
inline std::pair<std::map<int, Counted>, std::map<int, double>> ownTimes(JsonArray* planNodes, JsonArray* statsNodes) {
    std::map<int, Counted> stats;
    for (guint i = 0; statsNodes && i < json_array_get_length(statsNodes); ++i) {
        auto node = json_array_get_element(statsNodes, i);
        if (!JSON_NODE_HOLDS_OBJECT(node)) continue;
        auto value = json_node_get_object(node);
        stats[static_cast<int>(number(value, "id"))] = {static_cast<long long>(number(value, "items")), static_cast<long long>(number(value, "calls")),
            static_cast<long long>(number(value, "filtered")), number(value, "runtime")};
    }
    std::map<int, double> own;
    for (guint i = 0; planNodes && i < json_array_get_length(planNodes); ++i) {
        auto node = json_array_get_element(planNodes, i);
        if (!JSON_NODE_HOLDS_OBJECT(node)) continue;
        auto value = json_node_get_object(node);
        const auto id = static_cast<int>(number(value, "id"));
        const auto mine = stats.find(id);
        if (mine == stats.end()) continue;
        double before = 0;
        if (auto dependencies = member(value, "dependencies"); dependencies && JSON_NODE_HOLDS_ARRAY(dependencies)) {
            auto list = json_node_get_array(dependencies);
            for (guint j = 0; j < json_array_get_length(list); ++j)
                if (const auto dependency = ArangoCollections::number(json_array_get_element(list, j)))
                    if (const auto found = stats.find(static_cast<int>(*dependency)); found != stats.end()) before += found->second.runtime;
        }
        own[id] = std::max(0.0, mine->second.runtime - before);
    }
    return {stats, own};
}

// What the plan view shows under a profiled step.
inline std::string stepNote(const ProfiledStep& step) {
    if (step.calls == 0) return "Not run.";
    return Figures::format("%.2f", step.seconds * 1000) + " ms here (" + Figures::format("%.0f", step.share * 100) + "% of the run) · " +
        grouped(step.items) + " out, estimated " + grouped(std::llround(step.estimatedItems)) + " · " + grouped(step.calls) + (step.calls == 1 ? " call" : " calls") +
        (step.filtered > 0 ? " · " + grouped(step.filtered) + " filtered" : "");
}

// The phases of a profiled run from extra.profile, in the order ArangoDB reports them.
inline std::vector<std::pair<std::string, double>> phases(JsonObject* profile) {
    std::vector<std::pair<std::string, double>> result;
    if (!profile) return result;
    std::unique_ptr<GList, decltype(&g_list_free)> keys(json_object_get_members(profile), g_list_free);
    for (auto key = keys.get(); key; key = key->next) {
        const std::string name = static_cast<const char*>(key->data);
        if (const auto value = ArangoCollections::number(json_object_get_member(profile, name.c_str()))) result.emplace_back(name, *value);
    }
    return result;
}

// The plan view's summary lines for a profile.
inline std::vector<std::string> summary(const Profile& profile) {
    auto ms = [](double value) { return Figures::format("%.2f", value * 1000) + " ms"; };
    std::string phaseText;
    for (const auto& [phase, time] : profile.phases) phaseText += (phaseText.empty() ? "" : ", ") + phase + " " + ms(time);
    std::vector<std::string> lines{
        "Ran in " + ms(profile.seconds) + " · " + grouped(static_cast<long long>(profile.rows)) + " rows" + (profile.more ? " and more" : "") + " · " +
            grouped(profile.scannedFull + profile.scannedIndex) + " documents scanned" +
            (profile.scannedFull > 0 ? " (" + grouped(profile.scannedFull) + " by full scan)" : "") +
            (profile.filtered > 0 ? " · " + grouped(profile.filtered) + " filtered" : "") +
            (profile.peakMemory > 0 ? " · peak memory " + Figures::bytes(static_cast<double>(profile.peakMemory)) : ""),
        phaseText.empty() ? "" : "Phases: " + phaseText,
        profile.indexes.empty() ? "No index is used." : "Indexes used: " + join(profile.indexes),
        profile.rules.empty() ? "No optimizer rules applied." : "Optimizer rules: " + join(profile.rules)};
    for (const auto& warning : profile.warnings) lines.push_back("Warning: " + warning);
    return lines;
}
}  // namespace ArangoQueries
