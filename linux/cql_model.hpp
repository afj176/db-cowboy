#pragma once

#include "figures.hpp"

#include <regex>

// A Cassandra or ScyllaDB table's data model (README, Cassandra data model): how rows are grouped into partitions by
// the partition key and sorted inside them by the clustering columns, drawn as a card, with the queries the table can
// answer. check() reads a SELECT's WHERE clause against the keys and explains what the server would refuse before it
// does.
namespace CqlModel {
struct Column { std::string name, kind; int position = 0; std::string type, order; };

struct Model {
    std::string table;
    std::vector<Column> columns;
    std::vector<std::string> indexed;

    std::vector<Column> ofKind(const char* kind, bool byPosition) const {
        std::vector<Column> result;
        for (const auto& column : columns) if (column.kind == kind) result.push_back(column);
        if (byPosition) std::ranges::stable_sort(result, {}, &Column::position);
        else std::ranges::stable_sort(result, {}, &Column::name);
        return result;
    }
    std::vector<Column> partition() const { return ofKind("partition_key", true); }
    std::vector<Column> clustering() const { return ofKind("clustering", true); }
    std::vector<Column> statics() const { return ofKind("static", false); }
    std::vector<Column> regular() const { return ofKind("regular", false); }
    bool isIndexed(const std::string& name) const { return std::ranges::find(indexed, name) != indexed.end(); }
};

inline std::string unquote(std::string name) {
    if (name.size() > 1 && name.front() == '"' && name.back() == '"') {
        name = name.substr(1, name.size() - 2);
        for (size_t at = 0; (at = name.find("\"\"", at)) != std::string::npos; ++at) name.erase(at, 1);
    }
    return name;
}

// An identifier as Cassandra stores it: unquoted names fold to lower case.
inline std::string normalize(std::string name) {
    while (!name.empty() && g_ascii_isspace(name.front())) name.erase(name.begin());
    while (!name.empty() && g_ascii_isspace(name.back())) name.pop_back();
    if (name.size() > 1 && name.front() == '"' && name.back() == '"') return unquote(name);
    for (auto& ch : name) ch = static_cast<char>(g_ascii_tolower(ch));
    return name;
}

// The column an index covers, from its target option: values(tags), keys(m), full(f) or a plain name.
inline std::string indexTarget(const std::string& target) {
    static const std::regex wrapped(R"(^(?:values|keys|entries|full)\((.+)\)$)", std::regex::icase);
    std::smatch match;
    const auto trimmed = normalize(target) == target ? target : target;
    if (std::regex_match(trimmed, match, wrapped)) return unquote(match[1].str());
    return unquote(trimmed);
}

inline std::string quote(const std::string& name) {
    static const std::regex plain("^[a-z][a-z0-9_]*$");
    if (std::regex_match(name, plain)) return name;
    std::string quoted = "\"";
    for (const char ch : name) { if (ch == '"') quoted += '"'; quoted += ch; }
    return quoted + "\"";
}

inline std::string arrow(const Column& column) { return g_ascii_strcasecmp(column.order.c_str(), "desc") == 0 ? "↓" : "↑"; }

template <typename Range, typename Format>
std::string join(const Range& items, const char* separator, Format format) {
    std::string text;
    for (const auto& item : items) text += (text.empty() ? "" : separator) + format(item);
    return text;
}

inline std::string restrict(const std::vector<Column>& columns) {
    return join(columns, " AND ", [](const Column& column) { return quote(column.name) + " = ?"; });
}

// The query that reads one partition, for the editor.
inline std::string partitionQuery(const Model& model) { return "SELECT * FROM " + quote(model.table) + " WHERE " + restrict(model.partition()); }

inline InsightReport report(const Model& model, int defaultTtl, int graceSeconds) {
    const auto partition = model.partition(), clustering = model.clustering(), statics = model.statics(), regular = model.regular();
    auto names = [](const std::vector<Column>& columns) { return join(columns, ", ", [](const Column& c) { return c.name; }); };
    InsightReport result;
    result.facts = ServerFacts::kept({
        {"Table", model.table},
        {"Partition key", join(partition, ", ", [](const Column& c) { return c.name + " " + c.type; })},
        {"Clustering", clustering.empty() ? "None: one row per partition" : join(clustering, ", ", [](const Column& c) { return c.name + " " + arrow(c); })},
        {"Static columns", names(statics)},
        {"Other columns", std::to_string(regular.size())},
        {"Indexed", join(model.indexed, ", ", [](const std::string& name) { return name; })},
        {"Default TTL", defaultTtl > 0 ? ServerFacts::uptime(defaultTtl) : ""},
        {"Tombstones kept for", graceSeconds > 0 ? ServerFacts::uptime(graceSeconds) : ""}});
    // The card: the partition key above a partition holding its rows, sorted by the clustering columns.
    Figure figure{860, 0, {}};
    auto& marks = figure.marks;
    const double width = 860;
    marks.push_back({"Text", 0, 0, 0, 0, "muted", "Partition key", "", "", 11});
    double x = 96;
    for (const auto& c : partition) {
        const double w = std::max(90.0, (c.name.size() + c.type.size()) * 7.0 + 24);
        marks.push_back({"Rect", x, -3, w, 22, "accent", "", "query", "Partition key column " + c.name + " (" + c.type + "). Click to put a one-partition query in the editor."});
        marks.push_back({"Text", x + 8, 0, w - 12, 0, "on", c.name + " " + c.type, "query", "", 12, true});
        x += w + 8;
    }
    const double top = 30, rowHeight = 30;
    const int rows = clustering.empty() ? 1 : 3;
    const double boxHeight = 34 + (statics.empty() ? 0 : 34) + rows * (rowHeight + 6) + 8;
    marks.push_back({"Rect", 0, top, width, boxHeight, "track", "", "query", "One partition: every row with the same partition key, stored together on the same replicas."});
    marks.push_back({"Text", 12, top + 8, 600, 0, "ink", "One partition per " + (partition.size() == 1 ? partition[0].name : "(" + names(partition) + ")") +
        (clustering.empty() ? std::string(" · one row each") : " · rows sorted by " + join(clustering, ", ", [](const Column& c) { return c.name + " " + arrow(c); })),
        "query", "", 12.5, true});
    double y = top + 34;
    if (!statics.empty()) {
        marks.push_back({"Rect", 12, y, width - 24, 26, Figures::series(3), "", "", "Static columns hold one value per partition, shared by all its rows."});
        marks.push_back({"Text", 22, y + 5, width - 44, 0, "on", "Static: " + names(statics) + " · one value per partition", "", "", 12});
        y += 34;
    }
    const auto rest = names(regular);
    for (int row = 0; row < rows; ++row) {
        marks.push_back({"Rect", 12, y, width - 24, rowHeight, "soft", "", "", rows > 1 ? "Row " + std::to_string(row + 1) + " in clustering order" : "The partition's only row"});
        double cx = 20;
        for (const auto& c : clustering) {
            const auto label = c.name + " " + arrow(c);
            const double w = std::max(70.0, g_utf8_strlen(label.c_str(), -1) * 7.0 + 18);
            marks.push_back({"Rect", cx, y + 4, w, rowHeight - 8, Figures::series(0), "", "",
                "Clustering column " + c.name + " (" + c.type + "), " + (arrow(c) == "↓" ? "descending" : "ascending")});
            marks.push_back({"Text", cx + 8, y + 8, w - 12, 0, "on", label, "", "", 11.5, true});
            cx += w + 6;
        }
        marks.push_back({"Text", cx + 6, y + 8, width - cx - 40, 0, "muted", row == rows - 1 && rows > 1 ? "…" : rest.empty() ? "(no other columns)" : rest, "", "", 11.5});
        y += rowHeight + 6;
    }
    if (!model.indexed.empty())
        marks.push_back({"Text", 0, top + boxHeight + 8, width, 0, "muted", "Indexed: " + join(model.indexed, ", ", [](const std::string& n) { return n; }), "", "", 11.5});
    figure.height = top + boxHeight + (model.indexed.empty() ? 8 : 30);
    result.figure = std::move(figure);
    result.caption = "A partition holds every row with the same partition key and lives on the same replicas; inside it rows are kept in clustering order. Click the partition to put a one-partition query in the editor.";
    auto queries = Figures::table({"Query", "Works", "Why"});
    const auto keyed = restrict(partition), from = "SELECT * FROM " + quote(model.table);
    const auto sorted = clustering.empty() ? std::string() : " Rows come back sorted by " + join(clustering, ", ", [](const Column& c) { return c.name + " " + arrow(c); }) + ".";
    Figures::addRow(queries, {from + " WHERE " + keyed, "Yes", "Reads one partition from its replicas." + sorted});
    for (size_t i = 0; i < clustering.size(); ++i) {
        std::string equal;
        for (size_t j = 0; j < i; ++j) equal += " AND " + quote(clustering[j].name) + " = ?";
        std::string fixed;
        for (size_t j = 0; j < i; ++j) fixed += (j ? ", " : "") + clustering[j].name;
        Figures::addRow(queries, {from + " WHERE " + keyed + equal + " AND " + quote(clustering[i].name) + " > ?", "Yes",
            i == 0 ? "Reads a slice of one partition by " + clustering[0].name + "." : "Reads a slice: " + fixed + " fixed, then a range on " + clustering[i].name + "."});
    }
    if (clustering.size() >= 2)
        Figures::addRow(queries, {from + " WHERE " + keyed + " AND " + quote(clustering[1].name) + " = ?", "Needs ALLOW FILTERING",
            clustering[1].name + " can only be restricted once " + clustering[0].name + " is."});
    if (!clustering.empty())
        Figures::addRow(queries, {from + " WHERE " + keyed + " ORDER BY " + join(clustering, ", ", [](const Column& c) { return quote(c.name) + (arrow(c) == "↑" ? " DESC" : " ASC"); }),
            "Yes", "Clustering order can be reversed as a whole, within one partition."});
    if (partition.size() >= 2)
        Figures::addRow(queries, {from + " WHERE " + quote(partition[0].name) + " = ?", "Needs ALLOW FILTERING",
            "Every partition key column (" + names(partition) + ") is needed to find the partition."});
    if (!clustering.empty())
        Figures::addRow(queries, {from + " WHERE " + quote(clustering[0].name) + " = ?", "Needs ALLOW FILTERING",
            "Without the partition key every partition on every node has to be read."});
    for (const auto& name : model.indexed)
        Figures::addRow(queries, {from + " WHERE " + quote(name) + " = ?", "Yes, through the index", "The index finds the rows, but without the partition key it asks every node."});
    for (const auto& c : regular)
        if (!model.isIndexed(c.name)) {
            Figures::addRow(queries, {from + " WHERE " + quote(c.name) + " = ?", "Needs an index or ALLOW FILTERING", c.name + " isn't part of the primary key and has no index."});
            break;
        }
    auto columns = Figures::table({"Column", "Kind", "Position", "Type", "Order"});
    for (const auto* group : {&partition, &clustering, &statics, &regular})
        for (const auto& c : *group) {
            auto kind = c.kind;
            std::ranges::replace(kind, '_', ' ');
            auto order = c.order;
            for (auto& ch : order) ch = static_cast<char>(g_ascii_toupper(ch));
            Figures::addRow(columns, {c.name, kind, c.kind == "partition_key" || c.kind == "clustering" ? std::to_string(c.position + 1) : "", c.type,
                c.kind == "clustering" ? order : ""});
        }
    result.sections.push_back({"Queries", "What this table can answer without scanning, and what the server would refuse.", std::move(queries)});
    result.sections.push_back({"Columns", "", std::move(columns)});
    return result;
}

// Blanks out string contents and comments, so keywords inside them aren't read.
inline std::string stripComments(const std::string& text) {
    std::string output;
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\'') {
            size_t end = i + 1;
            while (end < text.size() && !(text[end] == '\'' && (end + 1 >= text.size() || text[end + 1] != '\''))) end += text[end] == '\'' ? 2 : 1;
            output += '\'';
            output.append(std::min(end, text.size()) - i - 1, ' ');
            output += '\'';
            i = end;
            continue;
        }
        if (i + 1 < text.size() && ((text[i] == '-' && text[i + 1] == '-') || (text[i] == '/' && text[i + 1] == '/'))) {
            while (i < text.size() && text[i] != '\n') ++i;
            output += ' ';
            continue;
        }
        if (i + 1 < text.size() && text[i] == '/' && text[i + 1] == '*') {
            const auto end = text.find("*/", i + 2);
            i = end == std::string::npos ? text.size() : end + 1;
            output += ' ';
            continue;
        }
        output += text[i];
    }
    return output;
}

inline std::pair<std::string, std::string> split(const std::string& written) {
    bool quoted = false;
    for (size_t i = 0; i < written.size(); ++i) {
        if (written[i] == '"') quoted = !quoted;
        else if (written[i] == '.' && !quoted) return {normalize(written.substr(0, i)), normalize(written.substr(i + 1))};
    }
    return {"", normalize(written)};
}

inline const std::regex& fromPattern() {
    static const std::regex pattern(R"re(\bFROM\s+((?:"(?:[^"]|"")+"|[A-Za-z_][A-Za-z0-9_]*)(?:\.(?:"(?:[^"]|"")+"|[A-Za-z_][A-Za-z0-9_]*))?))re", std::regex::icase);
    return pattern;
}

// The keyspace (empty when not written) and table a query reads, as Cassandra stores their names.
inline std::pair<std::string, std::string> target(const std::string& query) {
    const auto text = stripComments(query);
    std::smatch match;
    if (!std::regex_search(text, match, fromPattern())) return {"", ""};
    return split(match[1].str());
}

// Reads a SELECT's WHERE clause against the table's keys and explains what Cassandra would refuse, or returns empty
// when the query reads the table the way it is laid out (or says ALLOW FILTERING, or uses token()).
inline std::string check(const Model& model, const std::string& query) {
    const auto text = stripComments(query);
    std::smatch from;
    if (!std::regex_search(text, from, fromPattern()) || split(from[1].str()).second != model.table) return "";
    static const std::regex allow(R"(\bALLOW\s+FILTERING\b)", std::regex::icase);
    if (std::regex_search(text, allow)) return "";
    // ECMAScript has no lookbehind and no single-line flag, so find WHERE and cut at the first clause that ends it.
    static const std::regex where(R"(\bWHERE\s+)", std::regex::icase);
    std::smatch start;
    if (!std::regex_search(text, start, where)) return "";
    auto clause = text.substr(static_cast<size_t>(start.position(0) + start.length(0)));
    static const std::regex end(R"(\s+(?:GROUP\s+BY|ORDER\s+BY|PER\s+PARTITION\s+LIMIT|LIMIT|ALLOW\s+FILTERING)\b|\s*;)", std::regex::icase);
    std::smatch stop;
    if (std::regex_search(clause, stop, end)) clause = clause.substr(0, static_cast<size_t>(stop.position(0)));
    std::vector<std::string> conditions;
    int depth = 0;
    size_t begin = 0;
    for (size_t i = 0; i < clause.size(); ++i) {
        if (clause[i] == '(') ++depth;
        else if (clause[i] == ')') --depth;
        else if (depth == 0 && i + 5 <= clause.size() && g_ascii_strncasecmp(clause.c_str() + i, " AND ", 5) == 0) {
            conditions.push_back(clause.substr(begin, i - begin));
            begin = i + 5;
            i += 4;
        }
    }
    conditions.push_back(clause.substr(begin));
    static const std::regex condition(R"re(^\s*("(?:[^"]|"")+"|[A-Za-z_][A-Za-z0-9_]*)\s*(=|<=|>=|<|>|\bIN\b|\bCONTAINS\s+KEY\b|\bCONTAINS\b|\bLIKE\b))re", std::regex::icase);
    std::map<std::string, std::string> restricted;
    for (const auto& part : conditions) {
        std::smatch match;
        if (!std::regex_search(part, match, condition)) return "";   // token(), tuples and other forms: leave them to the server
        auto op = match[2].str();
        std::erase(op, ' ');
        for (auto& ch : op) ch = static_cast<char>(g_ascii_toupper(ch));
        restricted[normalize(match[1].str())] = op;
    }
    auto equality = [](const std::string& op) { return op == "=" || op == "IN"; };
    const auto partition = model.partition(), clustering = model.clustering();
    std::vector<std::string> missing, unindexed;
    bool otherIndexed = false;
    for (const auto& c : partition) if (!restricted.contains(c.name) || !equality(restricted[c.name])) missing.push_back(c.name);
    for (const auto& [name, _] : restricted)
        for (const auto& c : model.columns)
            if (c.name == name && (c.kind == "regular" || c.kind == "static") && !model.isIndexed(name)) unindexed.push_back(name);
    for (const auto& [name, _] : restricted) if (model.isIndexed(name)) otherIndexed = true;
    auto names = [](const std::vector<std::string>& items, const char* separator) { return join(items, separator, [](const std::string& n) { return n; }); };
    auto partitionNames = join(partition, ", ", [](const Column& c) { return c.name; });
    if (!unindexed.empty()) {
        const bool one = unindexed.size() == 1;
        return names(unindexed, ", ") + (one ? " isn't" : " aren't") + " part of the primary key and " + (one ? "has" : "have") +
            " no index, so the server would have to read every row to filter on " + (one ? "it" : "them") + ". Restrict the partition key (" + partitionNames +
            ") and clustering columns instead, add an index, or add ALLOW FILTERING if a full scan is acceptable.";
    }
    if (otherIndexed) return "";   // an indexed column: the index serves the query
    if (!missing.empty() && missing.size() < partition.size())
        return "The partition key needs every column: " + names(missing, ", ") + (missing.size() == 1 ? " is" : " are") +
            " missing, so the server can't tell which partition to read. Restrict " + names(missing, " and ") + " with = or IN too.";
    std::vector<std::string> clusteringUsed;
    for (const auto& c : clustering) if (restricted.contains(c.name)) clusteringUsed.push_back(c.name);
    if (missing.size() == partition.size() && !clusteringUsed.empty())
        return "Without the partition key (" + partitionNames + ") the server would read every partition on every node to filter on " + names(clusteringUsed, ", ") +
            ". Restrict the partition key first.";
    std::string gap, range;
    for (const auto& c : clustering) {
        if (!restricted.contains(c.name)) { if (gap.empty()) gap = c.name; continue; }
        if (!gap.empty()) return c.name + " comes after " + gap + " in the clustering order, so " + gap + " has to be restricted before " + c.name + " can be.";
        if (!range.empty()) return "After a range on " + range + ", later clustering columns like " + c.name + " can't be restricted. Use = on " + range + ", or drop the condition on " + c.name + ".";
        if (!equality(restricted[c.name])) range = c.name;
    }
    return "";
}
}  // namespace CqlModel
