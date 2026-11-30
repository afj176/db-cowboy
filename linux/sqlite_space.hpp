#pragma once

#include "figures.hpp"

#include <gio/gio.h>

#include <cstdio>
#include <set>
#include <stack>
#include <stdexcept>

// Where the space in a SQLite file goes (README, SQLite space): every table and index by the pages it uses, read from
// the dbstat virtual table, or, in SQLite builds without dbstat, counted from the file's b-tree pages directly; plus
// the free pages a VACUUM would give back.
namespace SqliteSpace {
struct Item { std::string name, kind, table; long long pages = 0, bytes = 0, unused = 0, payload = 0; };
struct Measure {
    long long pageSize = 0, pageCount = 0, freePages = 0;
    std::string autoVacuum, journal;
    long long fileBytes = 0;
    bool measured = true;
    std::vector<Item> items;
    std::string reason;
};

inline constexpr const char* dbstatQuery = "SELECT name, count(*), sum(pgsize), sum(unused), sum(payload) FROM dbstat('main') GROUP BY name";

inline std::string autoVacuumName(long long mode) { return mode == 1 ? "Full" : mode == 2 ? "Incremental" : "None"; }

// The share of an object's page bytes that is in use.
inline double fill(const Item& item) {
    return item.bytes > 0 ? std::clamp(1 - static_cast<double>(item.unused) / item.bytes, 0.0, 1.0) : 0;
}

inline std::string share(double value) {
    return Figures::format(value > 0 && value < .1 ? "%.1f" : "%.0f", value * 100) + "%";
}

inline InsightReport report(const Measure& space) {
    const long long used = space.pageCount - space.freePages;
    const double freeShare = space.pageCount > 0 ? static_cast<double>(space.freePages) / space.pageCount : 0;
    const Item* largest = nullptr;
    size_t objects = 0;
    for (const auto& item : space.items)
        if (item.kind != "internal") { ++objects; if (!largest || item.bytes > largest->bytes) largest = &item; }
    InsightReport result;
    result.facts = ServerFacts::kept({
        {"File size", Figures::bytes(space.fileBytes)},
        {"Page size", Figures::bytes(space.pageSize)},
        {"Pages in use", std::to_string(used) + " of " + std::to_string(space.pageCount)},
        {"Free pages", std::to_string(space.freePages) + " (" + share(freeShare) + ")"},
        {"Auto-vacuum", space.autoVacuum},
        {"Journal mode", [&] { auto text = space.journal; for (auto& ch : text) ch = g_ascii_toupper(ch); return text; }()},
        {"Largest", largest ? largest->name + " · " + Figures::bytes(largest->bytes) : ""},
        {"Tables and indexes", space.measured ? std::to_string(objects) : ""}});
    std::vector<Figures::Tile> tiles;
    if (!space.measured) tiles.push_back({"Pages in use", static_cast<double>(used * space.pageSize), Figures::series(0), "", "Pages in use"});
    for (const auto& item : space.items)
        tiles.push_back({item.name, static_cast<double>(item.bytes),
            item.kind == "table" ? Figures::series(0) : item.kind == "index" ? Figures::series(1) : "muted", item.table,
            item.name + " (" + item.kind + ") · " + Figures::bytes(item.bytes)});
    tiles.push_back({"Free pages", static_cast<double>(space.freePages * space.pageSize), "accent", "",
        "Free pages · " + Figures::bytes(space.freePages * space.pageSize)});
    result.figure = Figures::treemap(tiles, 860, 260);
    std::string caption = space.measured
        ? "Each tile is a table (green) or index (blue), sized by the pages it uses; free pages are copper. Click a table's tile to open it."
        : !space.reason.empty() ? space.reason : "This SQLite build has no dbstat table, so only the file totals are shown.";
    if (freeShare >= .1)
        caption += " " + share(freeShare) + " of the file (" + Figures::bytes(space.freePages * space.pageSize) +
            ") is free pages. VACUUM would give that space back; DB Cowboy opens files read-only, so run it from a tool that writes.";
    const Item* sparse = nullptr;
    for (const auto& item : space.items)
        if (item.pages >= 64 && fill(item) < .5 && (!sparse || item.bytes > sparse->bytes)) sparse = &item;
    if (sparse)
        caption += " " + sparse->name + " fills only " + share(fill(*sparse)) +
            " of its pages, which usually follows many deletes or random-order inserts.";
    result.caption = caption;
    auto table = Figures::table({"Name", "Kind", "Table", "Size", "Pages", "Share of file", "Fill"});
    auto ordered = space.items;
    std::ranges::stable_sort(ordered, std::greater{}, &Item::bytes);
    for (const auto& item : ordered)
        Figures::addRow(table, {item.name, item.kind, item.table, Figures::bytes(item.bytes), std::to_string(item.pages),
            share(space.pageCount > 0 ? static_cast<double>(item.pages) / space.pageCount : 0), share(fill(item))});
    result.sections.push_back({"Tables and indexes",
        space.measured ? "Fill is the share of each object's page bytes that holds data."
            : !space.reason.empty() ? space.reason : "Per-object sizes need the dbstat virtual table, which this SQLite build leaves out.",
        std::move(table)});
    return result;
}

struct Counted { long long pages = 0, unused = 0, payload = 0; };

// Counts the pages of each b-tree by reading the file in the documented SQLite format: b-tree pages from each root,
// plus the overflow pages their cells spill into, with the same unused-byte rule dbstat uses. The caller holds a read
// transaction so no writer commits meanwhile. Damaged or unexpected pages stop the walk with an error.
inline std::map<long long, Counted> walkPages(FILE* file, long long pageSize, int reserved, const std::vector<long long>& roots,
    long long pageCount, GCancellable* cancel) {
    const long long usable = pageSize - reserved;
    std::vector<unsigned char> page(static_cast<size_t>(pageSize));
    std::set<long long> seen;
    std::map<long long, Counted> result;
    auto load = [&](long long number) {
        if (number < 1 || number > pageCount) throw std::runtime_error("Page " + std::to_string(number) + " is outside the file.");
        if (!seen.insert(number).second) throw std::runtime_error("Page " + std::to_string(number) + " is used twice.");
        if (fseeko(file, static_cast<off_t>((number - 1) * pageSize), SEEK_SET) != 0 ||
            fread(page.data(), 1, page.size(), file) != page.size()) throw std::runtime_error("Could not read the SQLite file.");
    };
    auto u16 = [&](long long at) { return static_cast<long long>(page.at(at)) << 8 | page.at(at + 1); };
    auto u32 = [&](long long at) { return u16(at) << 16 | u16(at + 2); };
    auto varint = [&](long long& at) {
        long long value = 0;
        for (int i = 0; i < 8; ++i) {
            const auto octet = page.at(at++);
            value = value << 7 | (octet & 0x7f);
            if (octet < 0x80) return value;
        }
        return value << 8 | page.at(at++);
    };
    for (const auto root : roots) {
        if (result.contains(root)) continue;
        Counted counted;
        std::stack<long long> pending;
        pending.push(root);
        while (!pending.empty()) {
            if (cancel && g_cancellable_is_cancelled(cancel)) throw std::runtime_error("SQLite read canceled.");
            const auto number = pending.top();
            pending.pop();
            load(number);
            ++counted.pages;
            const long long header = number == 1 ? 100 : 0;
            const auto kind = page.at(header);
            if (kind != 2 && kind != 5 && kind != 10 && kind != 13) throw std::runtime_error("Page " + std::to_string(number) + " is not a b-tree page.");
            const bool interior = kind == 2 || kind == 5, table = kind == 5 || kind == 13;
            const auto cells = u16(header + 3);
            const long long content = u16(header + 5) == 0 ? 65536 : u16(header + 5);
            const long long pointers = header + (interior ? 12 : 8);
            counted.unused += content - pointers - 2 * cells + page.at(header + 7) + reserved;
            for (long long free = u16(header + 1), guard = 0; free != 0 && guard < pageSize; ++guard) {
                counted.unused += u16(free + 2);
                free = u16(free);
            }
            std::vector<std::pair<long long, long long>> overflows;
            for (long long i = 0; i < cells; ++i) {
                long long at = u16(pointers + 2 * i);
                if (interior) { pending.push(u32(at)); at += 4; }
                if (kind == 5) continue;  // table interior cells hold only a key
                const auto size = varint(at);
                if (table) varint(at);
                counted.payload += size;
                const long long most = table ? usable - 35 : (usable - 12) * 64 / 255 - 23, least = (usable - 12) * 32 / 255 - 23;
                if (size <= most) continue;
                const long long spill = least + (size - least) % (usable - 4), local = spill <= most ? spill : least;
                overflows.emplace_back(u32(at + local), size - local);
            }
            if (interior) pending.push(u32(header + 8));
            for (auto [next, left] : overflows) {
                while (next != 0 && left > 0) {
                    if (cancel && g_cancellable_is_cancelled(cancel)) throw std::runtime_error("SQLite read canceled.");
                    load(next);
                    ++counted.pages;
                    const auto here = std::min(left, usable - 4);
                    left -= here;
                    counted.unused += usable - 4 - here + reserved;
                    next = u32(0);
                }
            }
        }
        result[root] = counted;
    }
    return result;
}
}  // namespace SqliteSpace
