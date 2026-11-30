#pragma once

#include "database.hpp"
#include "server_overview.hpp"

#include <cairo.h>
#include <glib.h>
#include <pango/pangocairo.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <vector>

// A drawn figure the engine views share (README, Engine views): SQLite space, MongoDB schema, MySQL health, Redis
// memory, Cassandra data model and tracing, and the ArangoDB graph. Marks name theme roles rather than colours, so a
// figure draws in light and dark: ink, muted, line, strong, track, accent, teal, soft, warn, ring, on, or series:N.
// Rect and Dot fill the box at (x, y) of size w × h; Line runs from (x, y) to (x + w, y + h); Text starts at (x, y)
// with its top there, clipped to w when w is set; Label is Text centred in w. A mark with a key can be clicked.
struct FigureMark {
    std::string kind;
    double x = 0, y = 0, w = 0, h = 0;
    std::string role, text, key, tip;
    double size = 12;
    bool bold = false;
};

struct Figure {
    double width = 0, height = 0;
    std::vector<FigureMark> marks;
};

struct InsightSection { std::string title, note; Result table; };

// A report the insight window shows: facts, an optional figure with a caption, and tables in named sections.
struct InsightReport {
    std::vector<ServerFact> facts;
    std::optional<Figure> figure;
    std::string caption;
    std::vector<InsightSection> sections;
};

namespace Figures {
inline std::string series(int index) { return "series:" + std::to_string(index); }

inline std::string format(const char* pattern, double value) {
    char text[64];
    g_ascii_formatd(text, sizeof text, pattern, value);
    return text;
}

inline std::string percent(double share) { return format(share >= .1 || share == 0 ? "%.0f" : "%.1f", share * 100) + "%"; }

// "1.4 GB" from a count of bytes.
inline std::string bytes(double count) {
    constexpr std::array units{"bytes", "KB", "MB", "GB", "TB"};
    size_t unit = 0;
    while (count >= 1024 && unit + 1 < units.size()) { count /= 1024; ++unit; }
    if (unit == 0) return std::to_string(static_cast<long long>(count)) + " bytes";
    return format("%.1f", count) + " " + units[unit];
}

// "850 µs", "12.4 ms" or "1.20 s".
inline std::string micros(double value) {
    if (value >= 1'000'000) return format("%.2f", value / 1'000'000) + " s";
    if (value >= 1000) return format("%.1f", value / 1000) + " ms";
    return format("%.0f", value) + " µs";
}

inline Result table(std::vector<std::string> columns) {
    Result result;
    result.columns = std::move(columns);
    return result;
}

inline void addRow(Result& result, std::vector<std::string> row) {
    result.nullColumns.push_back(std::vector<bool>(row.size(), false));
    result.rows.push_back(std::move(row));
}

struct Tile { std::string label; double value = 0; std::string role, key, tip; };
struct Placed { Tile tile; double x, y, w, h; };

// The tile rectangles of a squarified treemap, in the order of the (descending) items.
inline std::vector<Placed> squarify(const std::vector<Tile>& items, double total, double x, double y, double w, double h) {
    std::vector<Placed> placed;
    const double scale = w * h / total;
    size_t start = 0;
    while (start < items.size()) {
        const double side = std::min(w, h);
        auto worst = [&](size_t from, size_t to) {
            double sum = 0, most = 0, least = std::numeric_limits<double>::max();
            for (size_t i = from; i < to; ++i) {
                const auto area = items[i].value * scale;
                sum += area; most = std::max(most, area); least = std::min(least, area);
            }
            return std::max(side * side * most / (sum * sum), sum * sum / (side * side * least));
        };
        size_t end = start + 1;
        while (end < items.size() && worst(start, end + 1) <= worst(start, end)) ++end;
        double rowArea = 0;
        for (size_t i = start; i < end; ++i) rowArea += items[i].value * scale;
        if (w >= h) {
            const double column = side > 0 ? rowArea / h : 0;
            double top = y;
            for (size_t i = start; i < end; ++i) {
                const double cell = column > 0 ? items[i].value * scale / column : 0;
                placed.push_back({items[i], x, top, column, cell});
                top += cell;
            }
            x += column; w -= column;
        } else {
            const double band = side > 0 ? rowArea / w : 0;
            double left = x;
            for (size_t i = start; i < end; ++i) {
                const double cell = band > 0 ? items[i].value * scale / band : 0;
                placed.push_back({items[i], left, y, cell, band});
                left += cell;
            }
            y += band; h -= band;
        }
        start = end;
    }
    return placed;
}

// A squarified treemap: each tile's area is its share of the total, largest first. Small tiles keep their tooltip.
inline Figure treemap(std::vector<Tile> tiles, double width, double height) {
    Figure figure{width, height, {}};
    std::erase_if(tiles, [](const Tile& tile) { return !(tile.value > 0); });
    std::ranges::stable_sort(tiles, std::greater{}, &Tile::value);
    double total = 0;
    for (const auto& tile : tiles) total += tile.value;
    if (total <= 0) { figure.marks.push_back({"Text", 12, 12, 0, 0, "muted", "Nothing to draw."}); return figure; }
    for (const auto& [tile, x, y, w, h] : squarify(tiles, total, 0, 0, width, height)) {
        const auto share = tile.value / total;
        const auto tip = (tile.tip.empty() ? tile.label : tile.tip) + " · " + percent(share);
        figure.marks.push_back({"Rect", x + 1, y + 1, std::max(0.0, w - 2), std::max(0.0, h - 2), tile.role, "", tile.key, tip});
        if (w >= 64 && h >= 34) {
            figure.marks.push_back({"Text", x + 8, y + 6, w - 16, 0, "on", tile.label, tile.key, tip, 12, true});
            figure.marks.push_back({"Text", x + 8, y + 22, w - 16, 0, "on", percent(share), tile.key, tip, 11});
        } else if (w >= 40 && h >= 18) {
            figure.marks.push_back({"Text", x + 4, y + 3, w - 8, 0, "on", tile.label, tile.key, tip, 10});
        }
    }
    return figure;
}

struct Segment { double share = 0; std::string role, tip; };
struct BarRow { std::string label; std::vector<Segment> segments; std::string right, key, tip; };

// One row per item: its label, a bar split into segments (each a share of the full width), and a figure at the right.
inline Figure bars(const std::vector<BarRow>& rows, double width, double labelWidth = 200, double rightWidth = 110) {
    constexpr double rowHeight = 26, top = 6;
    Figure figure{width, top * 2 + rows.size() * rowHeight, {}};
    const double barLeft = labelWidth + 12, barWidth = std::max(60.0, width - barLeft - rightWidth - 12);
    for (size_t i = 0; i < rows.size(); ++i) {
        const auto& row = rows[i];
        const double y = top + i * rowHeight;
        const auto tip = row.tip.empty() ? row.label : row.tip;
        figure.marks.push_back({"Text", 0, y + 4, labelWidth, 0, "ink", row.label, row.key, tip, 12});
        figure.marks.push_back({"Rect", barLeft, y + 6, barWidth, 12, "track", "", row.key, tip});
        double x = barLeft;
        for (const auto& segment : row.segments) {
            const double w = std::clamp(segment.share, 0.0, 1.0) * barWidth;
            if (w <= 0) continue;
            figure.marks.push_back({"Rect", x, y + 6, w, 12, segment.role, "", row.key, segment.tip.empty() ? tip : segment.tip});
            x += w;
        }
        figure.marks.push_back({"Text", barLeft + barWidth + 12, y + 4, rightWidth, 0, "muted", row.right, row.key, tip, 12});
    }
    return figure;
}

struct TimelineEvent { std::string lane; double start = 0, end = 0; std::string label, role = "teal", key; };

// Events on lanes against one time axis in microseconds, one lane per source; each event is a bar from start to end.
inline Figure timeline(const std::vector<TimelineEvent>& events, double width, double labelWidth = 150) {
    constexpr double laneHeight = 26, axis = 24;
    std::vector<std::string> lanes;
    double end = 1;
    for (const auto& event : events) {
        if (std::ranges::find(lanes, event.lane) == lanes.end()) lanes.push_back(event.lane);
        end = std::max({end, event.start, event.end});
    }
    Figure figure{width, axis + lanes.size() * laneHeight + 8, {}};
    const double left = labelWidth + 12, span = std::max(60.0, width - left - 16);
    auto at = [&](double t) { return left + t / end * span; };
    for (int tick = 0; tick <= 4; ++tick) {
        const double t = end * tick / 4, x = at(t);
        figure.marks.push_back({"Line", x, axis - 4, 0, lanes.size() * laneHeight + 6, "line"});
        figure.marks.push_back({"Text", std::min(x, width - 60), 0, 60, 0, "muted", micros(t), "", "", 11});
    }
    for (size_t i = 0; i < lanes.size(); ++i) {
        const double y = axis + i * laneHeight;
        figure.marks.push_back({"Text", 0, y + 5, labelWidth, 0, "ink", lanes[i], "", "", 12});
        for (const auto& event : events) {
            if (event.lane != lanes[i]) continue;
            const double x = at(event.start), w = std::max(3.0, at(event.end) - x);
            figure.marks.push_back({"Rect", x, y + 6, w, 14, event.role, "", event.key,
                event.label + " · at " + micros(event.start) + (event.end > event.start ? ", " + micros(event.end - event.start) : "")});
        }
    }
    return figure;
}

struct GraphNode { std::string id, label; int group = 0; bool center = false; };
struct GraphEdge { std::string from, to, label; };

// Places a graph with a fixed number of force-directed steps from a deterministic start (rings by distance from the
// centre node), so the same graph always draws the same way. Positions are in a unit square.
inline std::map<std::string, std::pair<double, double>> graphLayout(const std::vector<GraphNode>& nodes, const std::vector<GraphEdge>& edges) {
    std::map<std::string, std::pair<double, double>> position;
    if (nodes.empty()) return position;
    std::map<std::string, std::vector<std::string>> neighbors;
    for (const auto& node : nodes) neighbors[node.id];
    std::vector<const GraphEdge*> links;
    for (const auto& edge : edges)
        if (edge.from != edge.to && neighbors.contains(edge.from) && neighbors.contains(edge.to)) {
            links.push_back(&edge);
            neighbors[edge.from].push_back(edge.to);
            neighbors[edge.to].push_back(edge.from);
        }
    std::string center = nodes[0].id;
    for (const auto& node : nodes) if (node.center) { center = node.id; break; }
    std::map<std::string, int> depth{{center, 0}};
    std::deque<std::string> queue{center};
    while (!queue.empty()) {
        const auto id = queue.front();
        queue.pop_front();
        for (const auto& next : neighbors[id]) if (depth.emplace(next, depth[id] + 1).second) queue.push_back(next);
    }
    int outer = 0;
    for (const auto& [_, value] : depth) outer = std::max(outer, value);
    ++outer;
    for (const auto& node : nodes) depth.emplace(node.id, outer);
    std::map<int, std::vector<std::string>> rings;
    for (const auto& node : nodes) rings[depth[node.id]].push_back(node.id);
    for (const auto& [ring, members] : rings)
        for (size_t i = 0; i < members.size(); ++i) {
            const double angle = 2 * G_PI * i / members.size() + ring * .5, radius = ring * .18;
            position[members[i]] = {.5 + radius * std::cos(angle), .5 + radius * std::sin(angle)};
        }
    const double k = std::sqrt(1.0 / nodes.size()) * .6;
    for (int step = 0; step < 220; ++step) {
        const double temperature = .08 * (1 - step / 220.0) + .002;
        std::map<std::string, std::pair<double, double>> move;
        for (const auto& node : nodes) move[node.id] = {0, 0};
        for (size_t i = 0; i < nodes.size(); ++i)
            for (size_t j = i + 1; j < nodes.size(); ++j) {
                const auto [ax, ay] = position[nodes[i].id];
                const auto [bx, by] = position[nodes[j].id];
                const double dx = ax - bx, dy = ay - by, d = std::max(.01, std::hypot(dx, dy)), f = k * k / d;
                move[nodes[i].id].first += dx / d * f; move[nodes[i].id].second += dy / d * f;
                move[nodes[j].id].first -= dx / d * f; move[nodes[j].id].second -= dy / d * f;
            }
        for (const auto* edge : links) {
            const auto [ax, ay] = position[edge->from];
            const auto [bx, by] = position[edge->to];
            const double dx = ax - bx, dy = ay - by, d = std::max(.01, std::hypot(dx, dy)), f = d * d / k;
            move[edge->from].first -= dx / d * f; move[edge->from].second -= dy / d * f;
            move[edge->to].first += dx / d * f; move[edge->to].second += dy / d * f;
        }
        for (const auto& node : nodes) {
            if (node.id == center) continue;
            const auto [mx, my] = move[node.id];
            const double length = std::max(1e-9, std::hypot(mx, my)), limit = std::min(length, temperature);
            auto& [px, py] = position[node.id];
            px = std::clamp(px + mx / length * limit, 0.0, 1.0);
            py = std::clamp(py + my / length * limit, 0.0, 1.0);
        }
        position[center] = {.5, .5};
    }
    return position;
}

// A graph drawn from graphLayout: edges as lines, nodes as dots coloured by group, the centre in the accent colour.
inline Figure graph(const std::vector<GraphNode>& nodes, const std::vector<GraphEdge>& edges, double width, double height,
    const std::string& selected = {}) {
    Figure figure{width, height, {}};
    const auto at = graphLayout(nodes, edges);
    constexpr double pad = 60;
    auto point = [&](const std::string& id) {
        const auto [x, y] = at.at(id);
        return std::pair{pad + x * (width - 2 * pad), pad / 2 + y * (height - pad * 1.5)};
    };
    for (const auto& edge : edges) {
        if (!at.contains(edge.from) || !at.contains(edge.to) || edge.from == edge.to) continue;
        const auto [x1, y1] = point(edge.from);
        const auto [x2, y2] = point(edge.to);
        figure.marks.push_back({"Line", x1, y1, x2 - x1, y2 - y1, "strong", "", "", edge.label});
    }
    for (const auto& node : nodes) {
        const auto [x, y] = point(node.id);
        const double r = node.center ? 11 : 8;
        if (node.id == selected) figure.marks.push_back({"Dot", x - r - 4, y - r - 4, 2 * r + 8, 2 * r + 8, "ring", "", node.id, node.id});
        figure.marks.push_back({"Dot", x - r, y - r, 2 * r, 2 * r, node.center ? "accent" : series(node.group), "", node.id, node.id});
        figure.marks.push_back({"Label", x - 60, y + r + 3, 120, 0, "ink", node.label, node.id, node.id, 11, node.center});
    }
    return figure;
}

// The Trail Map colour for a role, light or dark.
inline unsigned roleColor(const std::string& role, bool dark) {
    if (role.starts_with("series:")) {
        constexpr std::array darkSeries{0x4FC3A1u, 0x8FB3D6u, 0xF0A27Au, 0xED8293u, 0x91C46Du, 0x65AFE6u, 0xE9C971u, 0xC49AB9u};
        constexpr std::array lightSeries{0x1F7A6Au, 0x6E8FB0u, 0xE59A64u, 0xB7415Cu, 0x4D792Du, 0x176EA8u, 0x82631Bu, 0x87517Bu};
        const auto index = static_cast<size_t>(std::max(0, std::atoi(role.c_str() + 7))) % darkSeries.size();
        return dark ? darkSeries[index] : lightSeries[index];
    }
    struct Pair { const char* role; unsigned light, dark; };
    constexpr std::array roles{
        Pair{"ink", 0x17221D, 0xE8EFEA}, Pair{"muted", 0x5B6A62, 0x93A59C}, Pair{"line", 0xE2DED3, 0x1C2B25},
        Pair{"strong", 0xCFCAB9, 0x2E433A}, Pair{"track", 0xEFEDE5, 0x18271F}, Pair{"accent", 0xC2461B, 0xF0A27A},
        Pair{"teal", 0x1F7A6A, 0x4FC3A1}, Pair{"soft", 0xBFD9CF, 0x2D5446}, Pair{"warn", 0x82631B, 0xE9C971},
        Pair{"ring", 0xF2B48F, 0xF2B48F}, Pair{"on", 0xFFFFFF, 0x0F1915}};
    for (const auto& pair : roles) if (role == pair.role) return dark ? pair.dark : pair.light;
    return dark ? 0xA9B8B0 : 0x4B5A52;
}

inline void draw(cairo_t* cr, const Figure& figure, bool dark) {
    for (const auto& mark : figure.marks) {
        const auto color = roleColor(mark.role, dark);
        cairo_set_source_rgb(cr, (color >> 16) / 255.0, (color >> 8 & 255) / 255.0, (color & 255) / 255.0);
        if (mark.kind == "Text" || mark.kind == "Label") {
            auto layout = pango_cairo_create_layout(cr);
            auto font = pango_font_description_from_string("Manrope, Sans");
            pango_font_description_set_absolute_size(font, mark.size * PANGO_SCALE);
            if (mark.bold) pango_font_description_set_weight(font, PANGO_WEIGHT_SEMIBOLD);
            pango_layout_set_font_description(layout, font);
            pango_layout_set_text(layout, mark.text.c_str(), -1);
            pango_layout_set_single_paragraph_mode(layout, true);
            if (mark.w > 0) {
                pango_layout_set_width(layout, static_cast<int>(mark.w * PANGO_SCALE));
                pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
                if (mark.kind == "Label") pango_layout_set_alignment(layout, PANGO_ALIGN_CENTER);
            }
            cairo_move_to(cr, mark.x, mark.y);
            pango_cairo_show_layout(cr, layout);
            pango_font_description_free(font);
            g_object_unref(layout);
        } else if (mark.kind == "Line") {
            cairo_set_line_width(cr, 1.4);
            cairo_move_to(cr, mark.x, mark.y);
            cairo_line_to(cr, mark.x + mark.w, mark.y + mark.h);
            cairo_stroke(cr);
        } else if (mark.kind == "Dot") {
            cairo_save(cr);
            cairo_translate(cr, mark.x + mark.w / 2, mark.y + mark.h / 2);
            cairo_scale(cr, std::max(0.5, mark.w / 2), std::max(0.5, mark.h / 2));
            cairo_arc(cr, 0, 0, 1, 0, 2 * G_PI);
            cairo_restore(cr);
            cairo_fill(cr);
        } else {
            cairo_rectangle(cr, mark.x, mark.y, mark.w, mark.h);
            cairo_fill(cr);
        }
    }
}

// The topmost mark with a key under a point, for clicks and tooltips.
inline const FigureMark* hit(const Figure& figure, double x, double y) {
    for (auto mark = figure.marks.rbegin(); mark != figure.marks.rend(); ++mark) {
        if (mark->key.empty() && mark->tip.empty()) continue;
        if (mark->kind == "Line") continue;
        const double height = mark->kind == "Text" || mark->kind == "Label" ? mark->size * 1.4 : mark->h;
        const double width = mark->w > 0 ? mark->w : 80;
        if (x >= mark->x && x <= mark->x + width && y >= mark->y && y <= mark->y + height) return &*mark;
    }
    return nullptr;
}
}  // namespace Figures
