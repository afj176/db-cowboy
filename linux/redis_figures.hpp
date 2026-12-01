#pragma once

#include "figures.hpp"
#include "redis_reply.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <string>
#include <vector>

// The figure layouts only the Redis views draw: sparklines for the live server card, a line chart for latency
// history, a histogram of sorted set scores, a scatter of geo set coordinates (plain axes, no map tiles), a grid of
// bitmap bits and the cluster's slot map. Pure layout, drawn by the shared figure drawing.
namespace RedisFigures {
inline std::string number(double value) {
    if (std::isnan(value)) return "";
    return std::fabs(value) >= 100 || value == std::floor(value) ? RedisText::number(value, 2) : RedisText::number(value, 3);
}

inline FigureMark mark(const char* kind, double x, double y, double w, double h, std::string role, std::string text = {},
    std::string key = {}, std::string tip = {}, double size = 12, bool bold = false) {
    return {kind, x, y, w, h, std::move(role), std::move(text), std::move(key), std::move(tip), size, bold};
}

inline Figure nothing(double width) { return {width, 40, {mark("Text", 12, 12, 0, 0, "muted", "Nothing to draw.")}}; }

struct Spark { std::string label; std::vector<double> values; std::string now, role, tip; };

// One row per measure: its name, a line through its recent values scaled to the row's own range, and the latest
// value at the right. A row with one value draws a dot.
inline Figure sparklines(const std::vector<Spark>& rows, double width, double labelWidth = 170, double nowWidth = 150) {
    constexpr double rowHeight = 40, top = 4;
    Figure figure{width, top * 2 + rows.size() * rowHeight, {}};
    const double left = labelWidth + 12, span = std::max(80.0, width - left - nowWidth - 12);
    for (size_t r = 0; r < rows.size(); ++r) {
        const auto& row = rows[r];
        const double y = top + r * rowHeight, bottom = y + rowHeight - 10, height = rowHeight - 16;
        const auto tip = row.tip.empty() ? row.label + ": " + row.now : row.tip;
        figure.marks.push_back(mark("Text", 0, y + 10, labelWidth, 0, "ink", row.label, "", tip, 12));
        figure.marks.push_back(mark("Line", left, bottom, span, 0, "line"));
        std::vector<double> values;
        for (const auto v : row.values) if (std::isfinite(v)) values.push_back(v);
        if (!values.empty()) {
            double low = *std::ranges::min_element(values), high = *std::ranges::max_element(values);
            if (high - low < 1e-9) { low -= 1; high += 1; }
            const auto X = [&](size_t i) { return left + (values.size() == 1 ? span : span * i / (values.size() - 1)); };
            const auto Y = [&](double v) { return bottom - (v - low) / (high - low) * height; };
            for (size_t i = 1; i < values.size(); ++i)
                figure.marks.push_back(mark("Line", X(i - 1), Y(values[i - 1]), X(i) - X(i - 1), Y(values[i]) - Y(values[i - 1]), row.role));
            figure.marks.push_back(mark("Dot", X(values.size() - 1) - 3, Y(values.back()) - 3, 6, 6, row.role, "", "", tip));
        }
        figure.marks.push_back(mark("Text", left + span + 12, y + 10, nowWidth, 0, "ink", row.now, "", tip, 12, true));
    }
    return figure;
}

struct Series { std::string name; std::vector<std::pair<double, double>> points; std::string role; };

// Lines against a shared time axis (x in Unix seconds) and value axis from zero, one per series, with a dot on each
// sample and a legend under the plot.
inline Figure lines(const std::vector<Series>& series, double width, double height, const std::string& unit) {
    constexpr double left = 64, right = 16, top = 10, legend = 26;
    const double bottom = height - legend - 22, plotWidth = std::max(60.0, width - left - right);
    std::vector<std::pair<double, double>> points;
    for (const auto& s : series) points.insert(points.end(), s.points.begin(), s.points.end());
    if (points.empty()) return nothing(width);
    double x0 = points[0].first, x1 = points[0].first, y1 = 1;
    for (const auto& [x, y] : points) { x0 = std::min(x0, x); x1 = std::max(x1, x); y1 = std::max(y1, y); }
    if (x1 - x0 < 1) { x0 -= 30; x1 += 30; }
    const auto X = [&](double x) { return left + (x - x0) / (x1 - x0) * plotWidth; };
    const auto Y = [&](double y) { return bottom - y / y1 * (bottom - top); };
    Figure figure{width, height, {}};
    for (int tick = 0; tick <= 4; ++tick) {
        const double value = y1 * tick / 4, y = Y(value);
        figure.marks.push_back(mark("Line", left, y, plotWidth, 0, tick == 0 ? "strong" : "line"));
        figure.marks.push_back(mark("Text", 0, y - 8, left - 8, 0, "muted", number(value) + " " + unit, "", "", 11));
    }
    for (const auto& [at, align] : {std::pair{x0, 0.0}, std::pair{x1, 1.0}})
        figure.marks.push_back(mark("Text", std::max(0.0, X(at) - align * 110), bottom + 4, 110, 0, "muted", RedisText::clock(at, "%H:%M:%S"), "", "", 11));
    double legendX = left;
    for (const auto& s : series) {
        auto ordered = s.points;
        std::ranges::sort(ordered);
        for (size_t i = 1; i < ordered.size(); ++i)
            figure.marks.push_back(mark("Line", X(ordered[i - 1].first), Y(ordered[i - 1].second), X(ordered[i].first) - X(ordered[i - 1].first),
                Y(ordered[i].second) - Y(ordered[i - 1].second), s.role));
        for (const auto& [x, y] : ordered)
            figure.marks.push_back(mark("Dot", X(x) - 3.5, Y(y) - 3.5, 7, 7, s.role, "", s.name,
                s.name + " · " + number(y) + " " + unit + " at " + RedisText::clock(x, "%H:%M:%S")));
        figure.marks.push_back(mark("Rect", legendX, height - legend + 6, 10, 10, s.role, "", s.name, s.name));
        figure.marks.push_back(mark("Text", legendX + 16, height - legend + 3, 150, 0, "ink", s.name, s.name, s.name, 12));
        legendX += 170;
    }
    return figure;
}

struct Bin { double low = 0, high = 0; long long count = 0; };

// Equal-width bins from the lowest to the highest value; one bin when every value is the same.
inline std::vector<Bin> bins(const std::vector<double>& values, int count = 20) {
    std::vector<double> finite;
    for (const auto v : values) if (std::isfinite(v)) finite.push_back(v);
    if (finite.empty()) return {};
    const double low = *std::ranges::min_element(finite), high = *std::ranges::max_element(finite);
    if (high - low < 1e-12) return {{low, high, static_cast<long long>(finite.size())}};
    std::vector<long long> counts(count, 0);
    for (const auto v : finite) ++counts[std::min(count - 1, static_cast<int>((v - low) / (high - low) * count))];
    std::vector<Bin> result;
    for (int i = 0; i < count; ++i) result.push_back({low + (high - low) * i / count, low + (high - low) * (i + 1) / count, counts[i]});
    return result;
}

// A histogram: one bar per bin, its height the bin's count, with the value range under it.
inline Figure histogram(const std::vector<Bin>& bins, double width, double height, const std::string& what) {
    if (bins.empty()) return nothing(width);
    constexpr double left = 52, top = 8;
    const double bottom = height - 24, plotWidth = std::max(60.0, width - left - 12);
    double most = 1;
    for (const auto& b : bins) most = std::max(most, static_cast<double>(b.count));
    const double barWidth = plotWidth / bins.size();
    Figure figure{width, height, {}};
    figure.marks.push_back(mark("Line", left, bottom, plotWidth, 0, "strong"));
    figure.marks.push_back(mark("Text", 0, top - 2, left - 8, 0, "muted", RedisText::grouped(static_cast<long long>(most)), "", "", 11));
    figure.marks.push_back(mark("Text", 0, bottom - 14, left - 8, 0, "muted", "0", "", "", 11));
    for (size_t i = 0; i < bins.size(); ++i) {
        const auto& bin = bins[i];
        const double h = bin.count / most * (bottom - top), x = left + i * barWidth;
        const auto tip = number(bin.low) + " to " + number(bin.high) + ": " + RedisText::grouped(bin.count) + " " + what;
        figure.marks.push_back(mark("Rect", x + 1, bottom - h, std::max(1.0, barWidth - 2), h, "teal", "", std::to_string(i), tip));
        if (h < 2) figure.marks.push_back(mark("Rect", x + 1, bottom - 2, std::max(1.0, barWidth - 2), 2, "track", "", "", tip));
    }
    figure.marks.push_back(mark("Text", left, bottom + 4, 120, 0, "muted", number(bins.front().low), "", "", 11));
    figure.marks.push_back(mark("Text", left + plotWidth - 120, bottom + 4, 120, 0, "muted", number(bins.back().high), "", "", 11));
    return figure;
}

struct Place { std::string label; double longitude = 0, latitude = 0; };

inline std::string degrees(double value, const char* positive, const char* negative) {
    return RedisText::number(std::fabs(value), 2) + "° " + (value >= 0 ? positive : negative);
}

// Coordinates on plain longitude and latitude axes, one degree the same length both ways, with each point named when
// there are few. No map is drawn and nothing is fetched.
inline Figure scatter(const std::vector<Place>& places, double width, double height) {
    if (places.empty()) return nothing(width);
    constexpr double left = 60, top = 10, right = 16;
    const double bottom = height - 26, plotWidth = width - left - right, plotHeight = bottom - top;
    double lon0 = places[0].longitude, lon1 = lon0, lat0 = places[0].latitude, lat1 = lat0;
    for (const auto& p : places) {
        lon0 = std::min(lon0, p.longitude); lon1 = std::max(lon1, p.longitude);
        lat0 = std::min(lat0, p.latitude); lat1 = std::max(lat1, p.latitude);
    }
    const double spanLon = std::max(0.01, lon1 - lon0) * 1.15, spanLat = std::max(0.01, lat1 - lat0) * 1.15;
    const double scale = std::min(plotWidth / spanLon, plotHeight / spanLat);
    const double midLon = (lon0 + lon1) / 2, midLat = (lat0 + lat1) / 2;
    const auto X = [&](double lon) { return left + plotWidth / 2 + (lon - midLon) * scale; };
    const auto Y = [&](double lat) { return top + plotHeight / 2 - (lat - midLat) * scale; };
    Figure figure{width, height, {}};
    figure.marks.push_back(mark("Line", left, bottom, plotWidth, 0, "strong"));
    figure.marks.push_back(mark("Line", left, top, 0, plotHeight, "strong"));
    const double viewLon0 = midLon - plotWidth / 2 / scale, viewLon1 = midLon + plotWidth / 2 / scale;
    const double viewLat0 = midLat - plotHeight / 2 / scale, viewLat1 = midLat + plotHeight / 2 / scale;
    figure.marks.push_back(mark("Text", left, bottom + 4, 110, 0, "muted", degrees(viewLon0, "E", "W"), "", "", 11));
    figure.marks.push_back(mark("Text", left + plotWidth - 110, bottom + 4, 110, 0, "muted", degrees(viewLon1, "E", "W"), "", "", 11));
    figure.marks.push_back(mark("Text", 0, bottom - 14, left - 6, 0, "muted", degrees(viewLat0, "N", "S"), "", "", 11));
    figure.marks.push_back(mark("Text", 0, top, left - 6, 0, "muted", degrees(viewLat1, "N", "S"), "", "", 11));
    const bool named = places.size() <= 30;
    for (const auto& place : places) {
        const double x = X(place.longitude), y = Y(place.latitude);
        const auto tip = place.label + " · " + RedisText::number(place.longitude, 5) + ", " + RedisText::number(place.latitude, 5);
        figure.marks.push_back(mark("Dot", x - 4.5, y - 4.5, 9, 9, "accent", "", place.label, tip));
        if (named) figure.marks.push_back(mark("Text", x + 8, y - 8, 160, 0, "ink", place.label, place.label, tip, 11));
    }
    return figure;
}

// The first bits of a bitmap as a grid of cells, 64 to a row; set bits are filled.
inline Figure bits(const std::set<long long>& set, long long shown, double width) {
    constexpr int perRow = 64;
    const double cell = std::max(6.0, std::floor((width - 60) / perRow));
    const long long rows = std::max(1LL, (shown + perRow - 1) / perRow);
    Figure figure{width, rows * cell + 4, {}};
    for (long long row = 0; row < rows; ++row) {
        figure.marks.push_back(mark("Text", 0, row * cell + 2, 52, 0, "muted", RedisText::grouped(row * perRow), "", "", 10));
        for (int column = 0; column < perRow && row * perRow + column < shown; ++column) {
            const long long bit = row * perRow + column;
            const bool on = set.contains(bit);
            figure.marks.push_back(mark("Rect", 56 + column * cell, row * cell, cell - 1, cell - 1, on ? "accent" : "track", "", "",
                "Bit " + RedisText::grouped(bit) + " is " + (on ? "1" : "0")));
        }
    }
    return figure;
}

struct SlotRange { int start = 0, end = 0; std::string role, label, key; };

// The 16,384 hash slots as one band, each assigned range filled in its shard's colour and unassigned slots left as
// track, with a legend row per shard.
inline Figure slotMap(const std::vector<SlotRange>& ranges, double width) {
    constexpr double band = 26, left = 0;
    const double span = width - left;
    const auto X = [&](int slot) { return left + slot / 16384.0 * span; };
    Figure figure{width, 0, {}};
    figure.marks.push_back(mark("Rect", left, 0, span, band, "track", "", "", "Unassigned slots"));
    for (const auto& r : ranges)
        figure.marks.push_back(mark("Rect", X(r.start), 0, std::max(1.5, X(r.end + 1) - X(r.start)), band, r.role, "", r.key,
            "Slots " + RedisText::grouped(r.start) + "–" + RedisText::grouped(r.end) + " · " + r.label));
    for (const int slot : {0, 4096, 8192, 12288, 16383})
        figure.marks.push_back(mark("Text", std::min(X(slot), width - 50), band + 4, 50, 0, "muted", RedisText::grouped(slot), "", "", 11));
    struct Legend { std::string label, role, key; long long slots = 0; };
    std::vector<Legend> legend;
    for (const auto& r : ranges) {
        auto found = std::ranges::find_if(legend, [&](const Legend& l) { return l.label == r.label && l.role == r.role; });
        if (found == legend.end()) { legend.push_back({r.label, r.role, r.key, 0}); found = legend.end() - 1; }
        found->slots += r.end - r.start + 1;
    }
    for (size_t i = 0; i < legend.size(); ++i) {
        const double y = band + 26 + i * 22;
        figure.marks.push_back(mark("Rect", left, y + 3, 12, 12, legend[i].role, "", legend[i].key, legend[i].label));
        figure.marks.push_back(mark("Text", left + 20, y, width - 20, 0, "ink", legend[i].label + " · " + RedisText::grouped(legend[i].slots) + " slots",
            legend[i].key, legend[i].label, 12));
    }
    figure.height = band + 30 + legend.size() * 22;
    return figure;
}
}  // namespace RedisFigures
