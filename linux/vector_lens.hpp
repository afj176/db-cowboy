#pragma once

#include <glib.h>
#include <json-glib/json-glib.h>

#include <algorithm>
#include <cmath>
#include <numeric>
#include <stdexcept>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

struct VectorColorGroups {
    struct Field {
        std::optional<std::string> value;
        bool truncated = false;
        std::string displayText() const { return value ? *value + (truncated ? "…" : "") : "SQL NULL"; }
    };

    struct Grouping {
        std::vector<std::optional<std::string>> values;
        std::vector<size_t> rowGroups;
    };

    std::map<std::string, Grouping> fields;
    std::vector<std::map<std::string, Field>> metadata;

    explicit VectorColorGroups(const std::vector<std::vector<std::string>>& rows = {}) : metadata(rows.size()) {
        std::set<std::string> keys;
        std::set<std::string> oversized;
        std::unique_ptr<JsonParser, decltype(&g_object_unref)> parser(json_parser_new(), g_object_unref);
        for (size_t row = 0; row < rows.size(); ++row) {
            if (rows[row].size() <= 5 || !json_parser_load_from_data(parser.get(), rows[row][5].c_str(), -1, nullptr)) continue;
            const auto root = json_parser_get_root(parser.get());
            if (!root || !JSON_NODE_HOLDS_OBJECT(root)) continue;
            auto object = json_node_get_object(root);
            auto names = json_object_get_members(object);
            for (auto name = names; name; name = name->next) {
                auto key = static_cast<const char*>(name->data);
                auto value = json_object_get_member(object, key);
                if (JSON_NODE_HOLDS_VALUE(value) && json_node_get_value_type(value) == G_TYPE_STRING) {
                    auto content = json_node_get_string(value);
                    metadata[row].emplace(key, Field{content});
                    keys.insert(key);
                    if (g_utf8_strlen(content, -1) > 160) oversized.insert(key);
                } else if (JSON_NODE_HOLDS_ARRAY(value) && json_array_get_length(json_node_get_array(value)) == 1) {
                    auto preview = json_array_get_element(json_node_get_array(value), 0);
                    if (JSON_NODE_HOLDS_VALUE(preview) && json_node_get_value_type(preview) == G_TYPE_STRING) {
                        metadata[row].emplace(key, Field{json_node_get_string(preview), true});
                        oversized.insert(key);
                    }
                } else if (JSON_NODE_HOLDS_NULL(value)) {
                    metadata[row].emplace(key, Field{});
                }
            }
            g_list_free(names);
        }
        for (const auto& key : keys) {
            if (oversized.contains(key)) continue;
            std::vector<std::optional<std::string>> byRow;
            for (const auto& record : metadata) {
                const auto value = record.find(key);
                byRow.push_back(value == record.end() ? std::nullopt : value->second.value);
            }
            std::set<std::optional<std::string>> distinct(byRow.begin(), byRow.end());
            if (distinct.size() <= 1 || distinct.size() > 20) continue;
            Grouping grouping;
            const auto missing = distinct.erase(std::nullopt);
            grouping.values.assign(distinct.begin(), distinct.end());
            if (missing) grouping.values.push_back(std::nullopt);
            for (const auto& value : byRow)
                grouping.rowGroups.push_back(std::ranges::find(grouping.values, value) - grouping.values.begin());
            fields.emplace(key, std::move(grouping));
        }
    }
};

struct VectorLens {
    struct Dimension {
        size_t size;
        std::vector<size_t> rows;
    };

    static std::vector<Dimension> dimensions(const std::vector<std::vector<std::string>>& sample) {
        std::map<size_t, std::vector<size_t>> bySize;
        for (size_t index = 0; index < sample.size(); ++index) {
            if (sample[index].size() < 2) continue;
            const auto size = components(sample[index][1]).size();
            if (size) bySize[size].push_back(index);
        }
        std::vector<Dimension> groups;
        for (auto& [size, rows] : bySize) groups.push_back({size, std::move(rows)});
        std::stable_sort(groups.begin(), groups.end(), [](const auto& a, const auto& b) {
            return a.rows.size() > b.rows.size();
        });
        return groups;
    }

    struct Band {
        size_t start, end;
        double mean;
        bool operator==(const Band&) const = default;
    };

    static std::vector<Band> fingerprint(const std::vector<double>& vector) {
        const auto count = std::min<size_t>(64, vector.size());
        std::vector<Band> bands;
        bands.reserve(count);
        for (size_t index = 0; index < count; ++index) {
            const auto start = index * vector.size() / count;
            const auto end = (index + 1) * vector.size() / count;
            const auto mean = std::accumulate(vector.begin() + start, vector.begin() + end, 0.0) / (end - start);
            bands.push_back({start, end, mean});
        }
        return bands;
    }

    struct Point { size_t row; double x, y; };
    struct Neighbor { size_t row; double cosine; };
    std::vector<Point> points;
    std::vector<Neighbor> neighbors;
    std::vector<std::vector<double>> matrix;
    double variance = 0;

    static std::vector<double> components(const std::string& input) {
        const auto start = input.find_first_not_of(" \t\r\n");
        const auto last = input.find_last_not_of(" \t\r\n");
        if (start == std::string::npos || last - start < 2 || input[start] != '[' || input[last] != ']') return {};
        std::vector<double> vector;
        auto cursor = input.c_str() + start + 1;
        while (*cursor) {
            char* end = nullptr;
            double value = g_ascii_strtod(cursor, &end);
            if (cursor == end || !std::isfinite(value)) return {};
            vector.push_back(value);
            while (g_ascii_isspace(*end)) ++end;
            if (end == input.c_str() + last) return vector;
            if (*end != ',') return {};
            cursor = end + 1;
        }
        return {};
    }

    VectorLens(const std::vector<std::vector<std::string>>& rows, size_t anchor) {
        const auto seed = components(rows.at(anchor)[1]);
        if (seed.empty()) return;
        const auto& space = rows[anchor][2];
        const auto dot = [](const auto& a, const auto& b) {
            return std::inner_product(a.begin(), a.end(), b.begin(), 0.0);
        };
        const auto cosine = [&](const auto& a, const auto& b, double denominator) {
            return std::clamp(dot(a, b) / denominator, -1.0, 1.0);
        };
        std::vector<std::vector<double>> centered;
        std::vector<size_t> ids;
        std::vector<double> norms(rows.size());
        const auto seedNorm = std::sqrt(dot(seed, seed));
        for (size_t i = 0; i < rows.size(); ++i) {
            if (rows[i][2] != space) continue;
            auto vector = components(rows[i][1]);
            if (vector.size() != seed.size()) continue;
            norms[i] = std::sqrt(dot(vector, vector));
            if (seedNorm > 0 && norms[i] > 0)
                neighbors.push_back({i, cosine(vector, seed, norms[i] * seedNorm)});
            ids.push_back(i);
            centered.push_back(std::move(vector));
        }
        std::stable_sort(neighbors.begin(), neighbors.end(), [&](const auto& a, const auto& b) {
            if (a.row == anchor || b.row == anchor) return a.row == anchor && b.row != anchor;
            return a.cosine > b.cosine;
        });
        if (neighbors.size() > 16) neighbors.resize(16);
        std::vector<std::vector<double>> nearby;
        for (const auto& neighbor : neighbors) nearby.push_back(components(rows[neighbor.row][1]));
        for (size_t i = 0; i < nearby.size(); ++i) {
            std::vector<double> scores;
            for (size_t j = 0; j < nearby.size(); ++j)
                scores.push_back(cosine(nearby[i], nearby[j], norms[neighbors[i].row] * norms[neighbors[j].row]));
            matrix.push_back(std::move(scores));
        }
        std::vector<double> mean(seed.size());
        for (const auto& row : centered)
            for (size_t j = 0; j < mean.size(); ++j) mean[j] += row[j] / centered.size();
        double total = 0;
        for (auto& row : centered) {
            for (size_t j = 0; j < mean.size(); ++j) row[j] -= mean[j];
            total += dot(row, row);
        }
        const auto component = [&](const std::vector<double>& prior, double phase) {
            std::vector<double> axis(mean.size());
            for (size_t j = 0; j < axis.size(); ++j) axis[j] = std::sin((j + 1) * phase);
            for (int iteration = 0; iteration < 40; ++iteration) {
                std::vector<double> next(mean.size());
                for (const auto& vector : centered) {
                    auto projection = dot(vector, axis);
                    for (size_t j = 0; j < next.size(); ++j) next[j] += projection * vector[j];
                }
                auto overlap = prior.empty() ? 0 : dot(next, prior);
                for (size_t j = 0; j < prior.size(); ++j) next[j] -= overlap * prior[j];
                auto norm = std::sqrt(dot(next, next));
                if (norm <= total * 1e-12 || norm == 0) return std::vector<double>(mean.size());
                for (size_t j = 0; j < axis.size(); ++j) axis[j] = next[j] / norm;
            }
            return axis;
        };
        const auto first = component({}, 1.71);
        const auto second = component(first, 2.43);
        double projected = 0;
        for (size_t i = 0; i < centered.size(); ++i) {
            const auto x = dot(centered[i], first), y = dot(centered[i], second);
            points.push_back({ids[i], x, y});
            projected += x * x + y * y;
        }
        if (total > 0) variance = std::min(1.0, projected / total);
    }

    static void check() {
        const auto groups = dimensions({{"a", "[1,2,3]"}, {"b", "[1,2]"}, {"c", "[0,0,0]"}, {"d", "[1]"}, {"e", "invalid"}});
        if (groups.size() != 3 || groups[0].size != 3 || groups[0].rows != std::vector<size_t>{0, 2} ||
            groups[1].size != 1 || groups[1].rows != std::vector<size_t>{3} ||
            groups[2].size != 2 || groups[2].rows != std::vector<size_t>{1})
            throw std::runtime_error("Vector dimension groups lost source indices or changed their default order.");
        std::vector<double> values(65, 1);
        values.back() = -3;
        const auto bands = fingerprint(values);
        if (!fingerprint({}).empty() || bands.size() != 64 || bands.front().mean != 1 ||
            bands.back() != Band{63, 65, -1} || fingerprint({0}).front().mean != 0)
            throw std::runtime_error("Vector fingerprint band boundaries or signed means changed.");
        const VectorColorGroups previews({{"", "", "", "", "", R"({"row:note":["Long text"],"row:state":null})"},
            {"", "", "", "", "", R"({"row:note":"Short text","row:state":"NULL"})"}});
        if (previews.metadata[0].at("row:note").displayText() != "Long text…" ||
            previews.metadata[0].at("row:state").displayText() != "SQL NULL" ||
            previews.metadata[1].at("row:state").displayText() != "NULL" || previews.fields.contains("row:note"))
            throw std::runtime_error("Vector metadata did not preserve previews and nulls independently of coloring.");
        VectorLens lens({{"Anchor", "[1,0]", "a"}, {"Near", "[0.8,0.6]", "a"}, {"Far", "[-1,0]", "a"},
                         {"Zero", "[0,0]", "a"}, {"Different space", "[1,0]", "b"},
                         {"Different dimension", "[1]", "a"}}, 0);
        if (lens.neighbors.size() != 3 || lens.neighbors[1].row != 1 || lens.neighbors[2].row != 2 ||
            lens.points.size() != 4 || std::abs(lens.matrix[0][1] - 0.8) > 1e-8 || lens.matrix[0][2] != -1 ||
            lens.variance <= 0.999)
            throw std::runtime_error("Vector Lens comparison or projection fixture failed.");
    }
};
