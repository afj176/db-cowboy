#pragma once

#include "redis_figures.hpp"
#include "redis_modules.hpp"
#include "server_overview.hpp"

#include <algorithm>
#include <cmath>
#include <set>
#include <string>
#include <string_view>
#include <vector>

// The shape of a key (README, Redis key shape): a sorted set's score distribution as a histogram, a geo set's
// coordinates from GEOPOS as a scatter on plain axes (no map tiles; nothing leaves the app), a HyperLogLog's
// cardinality from PFCOUNT, and a bitmap's set bits from BITCOUNT and its first bytes. Only read commands are used.
namespace RedisTypes {
// Members read for a histogram; a bigger set is sampled with ZRANDMEMBER.
constexpr long long scoreSample = 2000;
constexpr size_t geoLimit = 500;
// Bytes of a bitmap read to list its set bits (8,192 bits).
constexpr long long bitmapBytes = 1024;

struct Shape {
    std::string key, type;
    // zset, geo, hyperloglog, bitmap, or other.
    std::string kind;
    long long count = -1;
    std::vector<std::pair<std::string, double>> scores;
    bool sampled = false;
    std::vector<RedisFigures::Place> places;
    std::string encoding;
    long long bytes = -1, firstSet = -1, firstClear = -1;
    std::vector<long long> setBits;
    long long bitsRead = 0;
    std::string note;
};

// A sorted set looks like a geo set when every score is a whole number of 33 to 52 bits: GEOADD stores a 52-bit
// geohash as each member's score, and ordinary scores are rarely that large and whole.
inline bool looksGeo(const std::vector<double>& scores) {
    return !scores.empty() && std::ranges::all_of(scores, [](double s) { return s == std::floor(s) && s >= 4294967296.0 && s < 4503599627370496.0; });
}

struct Hll { bool hll = false; std::string encoding; };

// A HyperLogLog is a string that starts with the bytes HYLL; byte 4 says dense (0) or sparse (1).
inline Hll hyperloglog(std::string_view head) {
    if (head.size() < 5 || head.substr(0, 4) != "HYLL") return {};
    return {true, head[4] == 0 ? "dense" : head[4] == 1 ? "sparse" : ""};
}

// The offsets of the set bits in these bytes, most significant bit first as SETBIT counts them.
inline std::vector<long long> positions(std::string_view bytes, size_t limit = SIZE_MAX) {
    std::vector<long long> set;
    for (size_t i = 0; i < bytes.size() && set.size() < limit; ++i)
        for (int bit = 0; bit < 8 && set.size() < limit; ++bit)
            if (static_cast<unsigned char>(bytes[i]) & (0x80 >> bit)) set.push_back(static_cast<long long>(i) * 8 + bit);
    return set;
}

inline std::string number(double v) { return std::fabs(v) >= 1000 || v == std::floor(v) ? RedisText::number(v, 2) : RedisText::number(v, 4); }

inline InsightReport report(const Shape& shape) {
    const auto kind = shape.kind == "zset" ? std::string("Sorted set") : shape.kind == "geo" ? "Geo set (a sorted set of geohashes)"
        : shape.kind == "hyperloglog" ? "HyperLogLog (a string)" : shape.kind == "bitmap" ? "Bitmap (a string read bit by bit)" : RedisModules::typeName(shape.type);
    std::vector<double> scores;
    for (const auto& [m, s] : shape.scores) scores.push_back(s);
    std::ranges::sort(scores);
    const auto median = [&] {
        if (scores.empty()) return std::string{};
        const auto n = scores.size();
        return number(n % 2 == 1 ? scores[n / 2] : (scores[n / 2 - 1] + scores[n / 2]) / 2);
    };
    const char* countName = shape.kind == "hyperloglog" ? "Estimated distinct items" : shape.kind == "bitmap" ? "Bits set" : "Members";
    const auto n = static_cast<long long>(scores.size());
    auto facts = ServerFacts::kept({
        {"Key", shape.key}, {"Type", kind},
        {countName, shape.count < 0 ? "" : RedisText::grouped(shape.count)},
        {"Read", (shape.kind == "zset" || shape.kind == "geo") && n > 0 ? (shape.sampled ? RedisText::grouped(n) + " random members" : "All " + RedisText::grouped(n) + " members") : ""},
        {"Score range", shape.kind == "zset" && n > 0 ? number(scores.front()) + " to " + number(scores.back()) + " · median " + median() : ""},
        {"Encoding", shape.encoding},
        {"Length", shape.bytes < 0 ? "" : RedisText::grouped(shape.bytes) + " bytes · " + RedisText::grouped(shape.bytes * 8) + " bits"},
        {"First set bit", shape.kind == "bitmap" ? (shape.firstSet < 0 ? "None" : RedisText::grouped(shape.firstSet)) : ""},
        {"First clear bit", shape.kind == "bitmap" && shape.firstClear >= 0 ? RedisText::grouped(shape.firstClear) : ""}});
    std::optional<Figure> figure;
    std::string caption;
    std::vector<InsightSection> sections;
    if (shape.kind == "zset") {
        const auto binned = RedisFigures::bins(scores);
        figure = RedisFigures::histogram(binned, 860, 220, "members");
        caption = "How the scores spread: each bar counts the members whose score falls in its range, from the lowest score to the highest.";
        if (shape.sampled) caption += " Drawn from " + RedisText::grouped(n) + " members chosen at random with ZRANDMEMBER.";
        auto table = Figures::table({"From", "To", "Members"});
        for (const auto& bin : binned) Figures::addRow(table, {number(bin.low), number(bin.high), RedisText::grouped(bin.count)});
        auto ordered = shape.scores;
        std::ranges::stable_sort(ordered, [](const auto& a, const auto& b) { return a.second > b.second; });
        if (ordered.size() > 200) ordered.resize(200);
        auto members = Figures::table({"Member", "Score"});
        for (const auto& [member, score] : ordered) Figures::addRow(members, {member, number(score)});
        sections.push_back({"Score ranges", "The histogram's bins.", std::move(table)});
        sections.push_back({"Highest scores", "The members with the highest scores read, up to 200.", std::move(members)});
    } else if (shape.kind == "geo") {
        if (!shape.places.empty()) figure = RedisFigures::scatter(shape.places, 860, 300);
        caption = "Each point is a member at its GEOPOS longitude and latitude, on plain axes with a degree the same length both ways. No map is drawn and nothing is fetched.";
        if (shape.count > static_cast<long long>(shape.places.size()))
            caption += " " + RedisText::grouped(static_cast<long long>(shape.places.size())) + " of " + RedisText::grouped(shape.count) + " members are shown.";
        auto table = Figures::table({"Member", "Longitude", "Latitude"});
        for (const auto& p : shape.places) Figures::addRow(table, {p.label, RedisText::number(p.longitude, 6), RedisText::number(p.latitude, 6)});
        sections.push_back({"Positions", "From GEOPOS. Redis stores positions as 52-bit geohashes, so they come back within about half a metre of what was added.", std::move(table)});
    } else if (shape.kind == "hyperloglog") {
        caption = "PFCOUNT estimates how many distinct items were added, with a standard error of 0.81%. A HyperLogLog keeps no items, so there is nothing to list.";
        if (shape.encoding == "sparse") caption += " The sparse encoding is used while the count is small; Redis switches to the 12 KB dense one as it grows.";
    } else if (shape.kind == "bitmap") {
        if (shape.bitsRead > 0) {
            const long long last = shape.setBits.empty() ? 0 : shape.setBits.back();
            figure = RedisFigures::bits(std::set<long long>(shape.setBits.begin(), shape.setBits.end()),
                std::min(shape.bitsRead, std::max(64LL, (last + 64) / 64 * 64)), 860);
        }
        caption = "The first bits of the string, 64 to a row; filled cells are set. BITCOUNT counts the set bits in the whole string.";
        if (shape.bytes > bitmapBytes) caption += " Only the first " + RedisText::grouped(bitmapBytes) + " bytes are read for the positions.";
        auto table = Figures::table({"Bit offset"});
        for (size_t i = 0; i < shape.setBits.size() && i < 2000; ++i) Figures::addRow(table, {RedisText::grouped(shape.setBits[i])});
        sections.push_back({"Set bits", "Offsets of the set bits in the first " + RedisText::grouped(std::min(shape.bytes, bitmapBytes)) +
            " bytes, as SETBIT and GETBIT number them.", std::move(table)});
    } else {
        caption = !shape.note.empty() ? shape.note
            : "Shape covers sorted sets, geo sets, HyperLogLogs and bitmaps; " + shape.key + " is a " + RedisText::lower(RedisModules::typeName(shape.type)) + ".";
    }
    return {std::move(facts), std::move(figure), caption, std::move(sections)};
}
}  // namespace RedisTypes
