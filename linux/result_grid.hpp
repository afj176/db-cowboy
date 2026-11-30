#pragma once

#include "database.hpp"

#include <charconv>
#include <map>
#include <optional>
#include <ranges>

struct ResultGridOptions {
    struct Sort { size_t column; bool descending; };
    std::string search;
    std::map<size_t, std::string> filters;
    std::optional<Sort> sort;
    std::map<size_t, int> columnWidths;

    static std::string fold(const std::string& text) {
        std::unique_ptr<char, decltype(&g_free)> value(g_utf8_casefold(text.c_str(), -1), g_free);
        return value.get();
    }

    struct Number {
        int sign;
        int64_t power;
        std::string digits;

        int compare(const Number& other) const {
            if (sign != other.sign) return sign < other.sign ? -1 : 1;
            const auto order = power != other.power ? (power < other.power ? -1 : 1) : digits.compare(other.digits);
            return sign * (order < 0 ? -1 : order > 0 ? 1 : 0);
        }

        static std::optional<Number> parse(std::string_view text) {
            if (text.empty()) return {};
            const int sign = text.front() == '-' ? -1 : 1;
            if (text.front() == '+' || text.front() == '-') text.remove_prefix(1);
            std::string digits;
            std::optional<size_t> decimalPoint;
            int32_t exponent = 0;
            for (size_t i = 0; i < text.size(); ++i) {
                const auto character = text[i];
                if (character >= '0' && character <= '9') digits.push_back(character);
                else if (character == '.' && !decimalPoint) decimalPoint = digits.size();
                else if (character == 'e' || character == 'E') {
                    auto power = text.substr(i + 1);
                    if (power.starts_with('+')) {
                        power.remove_prefix(1);
                        if (power.starts_with('-')) return {};
                    }
                    const auto end = power.data() + power.size();
                    const auto parsed = std::from_chars(power.data(), end, exponent);
                    if (parsed.ec != std::errc{} || parsed.ptr != end) return {};
                    break;
                } else return {};
            }
            if (digits.empty()) return {};
            const auto first = digits.find_first_not_of('0');
            if (first == std::string::npos) return Number{0, 0, ""};
            const auto last = digits.find_last_not_of('0');
            return Number{sign, static_cast<int64_t>(exponent) + static_cast<int64_t>(decimalPoint.value_or(digits.size())) -
                static_cast<int64_t>(first), digits.substr(first, last - first + 1)};
        }
    };

    struct SortKey {
        bool missing = true;
        std::optional<Number> number;
        std::string text;

        int compare(const SortKey& other) const {
            if (missing || other.missing) return missing == other.missing ? 0 : missing ? -1 : 1;
            if (number && other.number) return number->compare(*other.number);
            if (number || other.number) return number ? -1 : 1;
            return text.compare(other.text);
        }
    };

    std::vector<size_t> visibleRows(const Result& result) const {
        auto first = search.find_first_not_of(" \t\r\n");
        auto last = search.find_last_not_of(" \t\r\n");
        auto find = first == std::string::npos ? std::string{} : fold(search.substr(first, last - first + 1));
        std::map<size_t, std::string> foldedFilters;
        for (const auto& [column, filter] : filters)
            if (filter != "@NULL" && !filter.starts_with('=')) foldedFilters.emplace(column, fold(filter));
        std::vector<size_t> visible;
        for (size_t row = 0; row < result.rows.size(); ++row) {
            const auto& cells = result.rows[row];
            auto columns = std::views::iota(size_t{0}, cells.size());
            if (!find.empty() && !std::ranges::any_of(columns, [&](size_t column) {
                return !result.isNull(row, column) && fold(cells[column]).find(find) != std::string::npos;
            })) continue;
            auto matches = std::ranges::all_of(filters, [&](const auto& item) {
                const auto& [column, filter] = item;
                if (column >= cells.size()) return true;
                const auto empty = result.isNull(row, column);
                if (filter == "@NULL") return empty;
                if (empty) return false;
                if (filter.starts_with('=')) return cells[column] == std::string_view(filter).substr(1);
                return fold(cells[column]).find(foldedFilters.at(column)) != std::string::npos;
            });
            if (matches) visible.push_back(row);
        }
        if (sort && sort->column < result.columns.size()) {
            const auto column = sort->column;
            std::vector<SortKey> keys(result.rows.size());
            for (const auto row : visible) {
                if (result.isNull(row, column)) continue;
                const auto& value = result.rows[row][column];
                auto number = Number::parse(value);
                auto text = number ? std::string{} : fold(value);
                keys[row] = {false, std::move(number), std::move(text)};
            }
            std::stable_sort(visible.begin(), visible.end(), [&](size_t firstRow, size_t secondRow) {
                const auto order = keys[firstRow].compare(keys[secondRow]);
                return sort->descending ? order > 0 : order < 0;
            });
        }
        return visible;
    }

    static Result select(const Result& result, const std::vector<size_t>& indices) {
        Result visible;
        visible.columns = result.columns;
        visible.truncated = result.truncated;
        visible.connectionLabel = result.connectionLabel;
        visible.affected = result.affected;
        visible.committed = result.committed;
        for (auto index : indices) {
            visible.rows.push_back(result.rows[index]);
            visible.nullColumns.push_back(index < result.nullColumns.size() ? result.nullColumns[index] : std::vector<bool>{});
            if (result.snapshots.size() == result.rows.size()) visible.snapshots.push_back(result.snapshots[index]);
        }
        return visible;
    }

    Result projected(const Result& result) const {
        return select(result, visibleRows(result));
    }
};
