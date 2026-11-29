#pragma once

#include <algorithm>
#include <optional>
#include <string>
#include <vector>

namespace ResultChart {
enum class Kind { bar, stacked, line, area, scatter, donut, number };
enum class Aggregate { sum, average, count, raw };
enum class Axis { automatic, category, numeric, time };
enum class Order { ascending, descending, result };
enum class Palette { cowboy, ocean };

struct ColumnRef {
    std::string name;
    size_t occurrence = 0;

    static std::optional<ColumnRef> from(const std::vector<std::string>& columns, size_t index) {
        if (index >= columns.size()) return {};
        return ColumnRef{columns[index], static_cast<size_t>(
            std::count(columns.begin(), columns.begin() + index, columns[index]))};
    }

    size_t index(const std::vector<std::string>& columns) const {
        size_t match = 0;
        for (size_t i = 0; i < columns.size(); ++i) {
            if (columns[i] == name && match++ == occurrence) return i;
        }
        return std::string::npos;
    }

    bool operator==(const ColumnRef&) const = default;
};

struct Definition {
    std::string id;
    size_t resultSet = 0;
    Kind kind = Kind::bar;
    Aggregate aggregate = Aggregate::sum;
    Axis axis = Axis::automatic;
    Order order = Order::ascending;
    std::optional<ColumnRef> category;
    std::vector<ColumnRef> measures;
    std::optional<ColumnRef> split;
    std::string title = "Chart", unit;
    Palette palette = Palette::cowboy;
    bool legend = true;

    bool operator==(const Definition&) const = default;
};
}
