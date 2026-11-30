#pragma once

#include "database.hpp"
#include "chart_definition.hpp"
#include <gtk/gtk.h>
#include <cairo-svg.h>
#include <pango/pangocairo.h>

#include <array>
#include <cmath>
#include <functional>
#include <numeric>
#include <optional>
#include <map>
#include <set>
#include <span>

namespace ResultChart {
struct Mapping {
    Kind kind = Kind::bar;
    Aggregate aggregate = Aggregate::sum;
    size_t category = 0;
    std::vector<size_t> measures{1};
    size_t split = std::string::npos;
    Axis axis = Axis::automatic;
    Order order = Order::ascending;
};

struct Point {
    std::string label, series;
    double x = 0, value = 0;
    bool gap = false;
};

struct Dataset {
    std::vector<Point> points;
    Axis axis = Axis::category;
    std::string message;
    bool reverseX = false;
};

inline std::optional<double> number(const std::string& text) {
    const auto* start = text.c_str();
    char* end = nullptr;
    auto value = g_ascii_strtod(start, &end);
    if (end == start || !std::isfinite(value)) return {};
    while (g_ascii_isspace(*end)) ++end;
    return *end ? std::nullopt : std::optional<double>(value);
}

inline std::optional<double> timestamp(std::string text) {
    if (text.size() < 10 || text[4] != '-' || text[7] != '-') return {};
    if (text.size() == 10) text += "T00:00:00Z";
    else if (text[10] == ' ') text[10] = 'T';
    const std::unique_ptr<GTimeZone, decltype(&g_time_zone_unref)> utc(g_time_zone_new_utc(), g_time_zone_unref);
    const std::unique_ptr<GDateTime, decltype(&g_date_time_unref)> date(
        g_date_time_new_from_iso8601(text.c_str(), utc.get()), g_date_time_unref);
    if (!date) return {};
    return static_cast<double>(g_date_time_to_unix(date.get())) + g_date_time_get_microsecond(date.get()) / 1'000'000.0;
}

inline Dataset plot(const Result& result, const Mapping& mapping) {
    auto error = [](std::string message) { return Dataset{{}, Axis::category, std::move(message)}; };
    if (mapping.measures.empty() || std::ranges::any_of(mapping.measures, [&](auto column) { return column >= result.columns.size(); }))
        return error("Choose at least one value column.");
    const auto kind = mapping.kind;
    const auto aggregate = mapping.aggregate;
    if (kind != Kind::number && mapping.category >= result.columns.size()) return error("Choose an X column.");
    if (kind == Kind::donut && (mapping.measures.size() != 1 || mapping.split < result.columns.size() || aggregate == Aggregate::raw))
        return error("Donut requires one aggregated measure and no series split.");
    if (kind == Kind::number && aggregate == Aggregate::raw) return error("Big number requires an aggregation.");
    if (kind == Kind::scatter && aggregate != Aggregate::raw) return error("Scatter requires Raw aggregation.");

    using Split = std::optional<std::string>;
    const bool splitEnabled = mapping.split < result.columns.size() && kind != Kind::number;
    std::map<std::pair<std::string, Split>, std::vector<size_t>> groups;
    std::map<Split, std::vector<size_t>> splitRows;
    std::set<Split> seenSplits;
    std::set<std::string> seenLabels;
    std::vector<Split> splits;
    if (!splitEnabled) splits.push_back(std::nullopt);
    std::vector<std::string> labels;
    size_t observed = 0;
    for (size_t row = 0; row < result.rows.size(); ++row) {
        if (kind != Kind::number && result.isNull(row, mapping.category)) continue;
        const auto label = kind == Kind::number ? "Total" : result.rows[row][mapping.category];
        Split split;
        if (splitEnabled && !result.isNull(row, mapping.split)) split = result.rows[row][mapping.split];
        if (splitEnabled && seenSplits.insert(split).second) splits.push_back(split);
        if (seenLabels.insert(label).second) labels.push_back(label);
        groups[{label, split}].push_back(row);
        splitRows[split].push_back(row);
        ++observed;
    }
    Axis axis = kind == Kind::number ? Axis::category : mapping.axis;
    std::map<std::string, double> coordinates;
    auto resolve = [&](auto convert) {
        coordinates.clear();
        for (const auto& label : labels) {
            auto value = convert(label);
            if (!value) return false;
            coordinates.emplace(label, *value);
        }
        return !labels.empty();
    };
    if (axis == Axis::automatic) {
        if (resolve(number)) axis = Axis::numeric;
        else if (resolve(timestamp)) axis = Axis::time;
        else axis = Axis::category;
    } else if ((axis == Axis::numeric && !resolve(number)) || (axis == Axis::time && !resolve(timestamp))) {
        return error("X contains values incompatible with the selected axis.");
    }
    if (kind == Kind::scatter && axis != Axis::numeric) return error("Scatter requires a numeric X axis.");
    if (mapping.order != Order::result) {
        std::stable_sort(labels.begin(), labels.end(), [&](const auto& a, const auto& b) {
            const auto descending = mapping.order == Order::descending;
            if (axis == Axis::category) return descending ? a > b : a < b;
            return descending ? coordinates.at(a) > coordinates.at(b) : coordinates.at(a) < coordinates.at(b);
        });
    }
    if (axis == Axis::category) {
        coordinates.clear();
        for (size_t i = 0; i < labels.size(); ++i) coordinates.emplace(labels[i], static_cast<double>(i));
    }
    if (splits.size() * mapping.measures.size() > 24)
        return error("More than 24 series. Filter the results or choose a different series column.");
    const auto marks = aggregate == Aggregate::raw ? observed * mapping.measures.size() :
        labels.size() * splits.size() * mapping.measures.size();
    if (marks > 12'000) return error("More than 12,000 plotted values. Aggregate or filter the results.");

    Dataset data{{}, axis, {}, axis != Axis::category && mapping.order == Order::descending};
    auto append = [&](const std::string& label, size_t measure, const std::string& name, std::span<const size_t> rows) {
        long double sum = 0;
        size_t count = 0;
        for (auto row : rows) {
            if (aggregate == Aggregate::count) {
                ++count;
            } else if (!result.isNull(row, measure)) {
                if (auto value = number(result.rows[row][measure])) { sum += *value; ++count; }
            }
        }
        const auto amount = aggregate == Aggregate::count ? static_cast<double>(count) :
            static_cast<double>(sum / (aggregate == Aggregate::average ? std::max<size_t>(count, 1) : 1));
        const auto gap = count == 0 || !std::isfinite(amount);
        data.points.push_back({kind == Kind::number ? result.columns[measure] : label,
            name, coordinates.at(label), gap ? 0 : amount, gap});
    };
    std::set<std::string> seriesNames;
    for (const auto& split : splits) {
        const auto& rows = splitRows[split];
        for (auto measure : mapping.measures) {
            const auto base = result.columns[measure] + (splitEnabled ? " · " + split.value_or("∅") : "");
            auto name = base;
            for (int suffix = 2; !seriesNames.insert(name).second; ++suffix)
                name = base + " (" + std::to_string(suffix) + ")";
            if (aggregate == Aggregate::raw) {
                auto source = rows;
                if (mapping.order != Order::result) {
                    std::stable_sort(source.begin(), source.end(), [&](auto a, auto b) {
                        const auto x1 = coordinates.at(result.rows[a][mapping.category]);
                        const auto x2 = coordinates.at(result.rows[b][mapping.category]);
                        return axis == Axis::category || mapping.order == Order::ascending ? x1 < x2 : x1 > x2;
                    });
                }
                for (auto row : source) append(result.rows[row][mapping.category], measure, name, {&row, 1});
            } else {
                for (const auto& label : labels) append(label, measure, name, groups[{label, split}]);
            }
        }
    }
    if (std::ranges::none_of(data.points, [](const auto& point) { return !point.gap; }))
        return error("No plottable values. Choose numeric measures or Count rows.");
    if (kind == Kind::donut && (std::ranges::any_of(data.points, [](const auto& point) { return point.value < 0; }) ||
        std::ranges::none_of(data.points, [](const auto& point) { return point.value > 0; })))
        return error("Donut requires nonnegative values and a positive total.");
    return data;
}

inline void ink(cairo_t* cr, size_t index, double alpha = 1, Palette choice = Palette::cowboy) {
    // The Trail Map chart colours (Query.dc.html): teal, slate blue, apricot, then plum, copper and steel.
    constexpr std::array cowboy{0x1F7A6A, 0x6E8FB0, 0xE59A64, 0x7A4B9C, 0xC2461B, 0x3B5B7A};
    constexpr std::array ocean{0x236D9C, 0x168477, 0x6F58AA, 0xAC526E, 0x9A7122, 0x3F7D9E};
    const auto& colors = choice == Palette::ocean ? ocean : cowboy;
    const auto color = colors[index % colors.size()];
    cairo_set_source_rgba(cr, (color >> 16) / 255.0, (color >> 8 & 255) / 255.0, (color & 255) / 255.0, alpha);
}

inline std::string numeric(double value) {
    char label[G_ASCII_DTOSTR_BUF_SIZE];
    return g_ascii_formatd(label, sizeof label, "%.5g", value);
}

inline void text(cairo_t* cr, double x, double y, const std::string& value, double size = 13, int width = 0) {
    auto layout = pango_cairo_create_layout(cr);
    auto font = pango_font_description_from_string("Manrope, Sans");
    pango_font_description_set_absolute_size(font, size * PANGO_SCALE);
    pango_layout_set_font_description(layout, font);
    pango_layout_set_text(layout, value.c_str(), -1);
    pango_layout_set_single_paragraph_mode(layout, true);
    pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
    pango_layout_set_width(layout, (width > 0 ? width : size >= 32 ? 500 : 135) * PANGO_SCALE);
    cairo_move_to(cr, x, y);
    pango_cairo_show_layout(cr, layout);
    pango_font_description_free(font);
    g_object_unref(layout);
}

// Paper and ink for the chart surface: the light card (#FFFFFF, ink #4B5A52) or Pine Night (#16241F, ink #A9B8B0).
inline void inkText(cairo_t* cr, bool dark) {
    if (dark) cairo_set_source_rgb(cr, 0.663, 0.722, 0.690);
    else cairo_set_source_rgb(cr, 0.294, 0.353, 0.322);
}

inline void draw(cairo_t* cr, int width, int height, Kind kind, const Dataset& data, const Definition* appearance = nullptr,
                 bool dark = false) {
    const auto& points = data.points;
    if (dark) cairo_set_source_rgb(cr, 0.086, 0.141, 0.122);
    else cairo_set_source_rgb(cr, 1, 1, 1);
    cairo_paint(cr);
    inkText(cr, dark);
    const auto palette = appearance ? appearance->palette : Palette::cowboy;
    const auto showLegend = !appearance || appearance->legend;
    if (appearance) {
        text(cr, 24, 12, appearance->title, 17, std::max(1, width - 190));
        text(cr, width - 145, 14, appearance->unit, 13);
        cairo_translate(cr, 0, 32);
        height -= 32;
    }
    if (points.empty()) {
        auto layout = pango_cairo_create_layout(cr);
        pango_layout_set_text(layout, data.message.c_str(), -1);
        pango_layout_set_width(layout, std::max(width - 48, 1) * PANGO_SCALE);
        pango_layout_set_wrap(layout, PANGO_WRAP_WORD_CHAR);
        cairo_move_to(cr, 24, 26);
        pango_cairo_show_layout(cr, layout);
        g_object_unref(layout);
        return;
    }
    if (kind == Kind::number) {
        const auto columns = std::min<size_t>(std::clamp(width / 150, 1, 4), points.size());
        const auto rows = (points.size() + columns - 1) / columns;
        for (size_t index = 0; index < points.size(); ++index) {
            const auto& point = points[index];
            const auto x = 26 + (width - 52.0) * (index % columns) / columns;
            const auto y = 26 + (height - 52.0) * (index / columns) / rows;
            text(cr, x, y, point.label);
            text(cr, x, y + 19, point.gap ? "∅" : numeric(point.value), points.size() == 1 ? 60 : 24);
        }
        return;
    }
    if (kind == Kind::donut) {
        auto total = std::accumulate(points.begin(), points.end(), 0.0L,
            [](long double sum, const auto& p) { return sum + p.value; });
        if (!(total > 0) || std::any_of(points.begin(), points.end(), [](const auto& p) { return p.value < 0; })) {
            text(cr, 24, 26, "Use positive totals.");
            return;
        }
        auto radius = std::min(width * 0.23, height * 0.34);
        double angle = -G_PI_2;
        cairo_set_line_width(cr, radius * 0.36);
        for (size_t i = 0; i < points.size(); ++i) {
            if (points[i].gap) continue;
            double end = angle + static_cast<double>(points[i].value / total) * 2 * G_PI;
            ink(cr, i, 1, palette);
            cairo_arc(cr, width * 0.34, height * 0.48, radius, angle, end);
            cairo_stroke(cr);
            angle = end;
            if (showLegend && 22 + 19 * static_cast<double>(i) < height - 24)
                text(cr, width * 0.64, 22 + 19 * i, points[i].label + " · " + numeric(points[i].value));
        }
        return;
    }

    std::vector<std::string> categories, series;
    auto addOnce = [](auto& keys, const auto& key) {
        if (std::find(keys.begin(), keys.end(), key) == keys.end()) keys.push_back(key);
    };
    double scale = 1;
    for (const auto& p : points) {
        addOnce(categories, p.label);
        addOnce(series, p.series);
        scale = std::max(scale, std::abs(p.value));
    }
    auto groupIndex = [](const auto& list, const auto& key) {
        return static_cast<size_t>(std::find(list.begin(), list.end(), key) - list.begin());
    };
    std::vector<double> positives(categories.size()), negatives(categories.size());
    double low = 0, high = 0;
    double xmin = points.front().x, xmax = xmin;
    for (const auto& p : points) {
        double value = p.value / scale;
        if (kind == Kind::stacked) {
            auto category = groupIndex(categories, p.label);
            value = (value < 0 ? negatives[category] : positives[category]) += value;
        }
        low = std::min(low, value);
        high = std::max(high, value);
        xmin = std::min(xmin, p.x);
        xmax = std::max(xmax, p.x);
    }
    std::fill(positives.begin(), positives.end(), 0);
    std::fill(negatives.begin(), negatives.end(), 0);
    if (high == low) high = low + 1;
    const double left = 85, right = width - 26, top = 26, bottom = height - 60;
    if (right <= left || bottom <= top) return;
    double step = (right - left) / categories.size();
    auto y = [&](double value) { return bottom - (value - low) / (high - low) * (bottom - top); };
    auto x = [&](const Point& p) {
        if (data.axis == Axis::category) return left + (groupIndex(categories, p.label) + 0.5) * step;
        auto scaleX = std::max({1.0, std::abs(xmin), std::abs(xmax)});
        auto min = static_cast<long double>(xmin) / scaleX;
        auto range = static_cast<long double>(xmax) / scaleX - min;
        const auto margin = kind == Kind::bar || kind == Kind::stacked ? step / 2 : 0;
        const auto position = range == 0 ? 0.5L : (static_cast<long double>(p.x) / scaleX - min) / range;
        return left + margin + static_cast<double>(data.reverseX ? 1 - position : position) * (right - left - 2 * margin);
    };
    for (int tick = 0; tick <= 4; ++tick) {
        auto value = low + (high - low) * tick / 4;
        if (dark) cairo_set_source_rgb(cr, 0.133, 0.204, 0.176);
        else cairo_set_source_rgb(cr, 0.918, 0.906, 0.871);
        cairo_set_line_width(cr, 1);
        cairo_move_to(cr, left, y(value));
        cairo_line_to(cr, right, y(value));
        cairo_stroke(cr);
        inkText(cr, dark);
        const auto real = value * scale;
        text(cr, 12, y(value) - 7, std::isfinite(real) ? numeric(real) : numeric(value) + "×" + numeric(scale), 11);
    }
    for (size_t group = 0; group < series.size(); ++group) {
        std::vector<const Point*> subset;
        for (const auto& p : points) if (p.series == series[group]) subset.push_back(&p);
        ink(cr, group, kind == Kind::area ? 0.35 : 1, palette);
        if (kind == Kind::line || kind == Kind::area) {
            const Point* previous = nullptr;
            auto finish = [&] {
                if (!previous) return;
                if (kind == Kind::area) {
                    cairo_line_to(cr, x(*previous), y(0));
                    cairo_close_path(cr);
                    cairo_fill(cr);
                } else {
                    cairo_set_line_width(cr, 2.5);
                    cairo_stroke(cr);
                }
                previous = nullptr;
            };
            for (auto p : subset) {
                if (p->gap) { finish(); continue; }
                if (!previous) cairo_move_to(cr, x(*p), kind == Kind::area ? y(0) : y(p->value / scale));
                cairo_line_to(cr, x(*p), y(p->value / scale));
                previous = p;
            }
            finish();
            ink(cr, group, 1, palette);
            for (auto p : subset) {
                if (!p->gap) {
                    cairo_arc(cr, x(*p), y(p->value / scale), 2.8, 0, 2 * G_PI);
                    cairo_fill(cr);
                }
            }
            continue;
        }
        for (auto p : subset) {
            if (p->gap) continue;
            double value = p->value / scale;
            double leftX = x(*p), baseline = 0, barWidth = step * 0.72;
            if (kind == Kind::scatter) {
                cairo_arc(cr, leftX, y(value), 4, 0, 2 * G_PI);
            } else {
                if (kind == Kind::stacked) {
                    auto index = groupIndex(categories, p->label);
                    auto& sum = value < 0 ? negatives[index] : positives[index];
                    baseline = sum;
                    sum += value;
                } else {
                    barWidth /= series.size();
                    leftX += (static_cast<double>(group) - (series.size() - 1) / 2.0) * barWidth;
                }
                cairo_rectangle(cr, leftX - barWidth / 2, std::min(y(baseline), y(baseline + value)),
                    barWidth, std::abs(y(baseline) - y(baseline + value)));
            }
            cairo_fill(cr);
        }
    }
    inkText(cr, dark);
    if (kind == Kind::scatter) {
        text(cr, left, bottom + 12, numeric(data.reverseX ? xmax : xmin), 11);
        text(cr, right - 36, bottom + 12, numeric(data.reverseX ? xmin : xmax), 11);
    } else if (data.axis == Axis::category) {
        size_t every = std::max<size_t>(1, static_cast<size_t>(std::ceil(90 / step)));
        for (size_t i = 0; i < categories.size(); i += every)
            text(cr, left + i * step, bottom + 12, categories[i], 11);
    } else {
        std::map<double, std::string> labels;
        for (const auto& point : points) labels.try_emplace(point.x, point.label);
        size_t number = 0;
        const auto stride = std::max<size_t>(1, (labels.size() + 7) / 8);
        double previous = -1'000;
        for (const auto& [position, label] : labels) {
            const auto pixel = x(Point{label, {}, position});
            if (number++ % stride != 0 || std::abs(pixel - previous) < 85) continue;
            previous = pixel;
            text(cr, std::min(pixel - 15, right - 80), bottom + 12, label, 11);
        }
    }
    if (showLegend && !series.empty()) {
        for (size_t i = 0; i < series.size() && left + 130 * i < right - 85; ++i) {
            ink(cr, i, 1, palette);
            text(cr, left + 130 * i, bottom + 34, series[i], 11);
        }
    }
}

struct View {
    Result result;
    GtkWidget *kind, *aggregate, *category, *split, *axis, *order, *plotArea, *window, *measureMenu;
    GtkWidget *png, *svg, *title, *unit, *colors, *legend;
    std::vector<GtkWidget*> measures;
    std::vector<ColumnRef> references;
    Dataset data;
    Definition appearance;
    std::function<void(Definition)> save;

    Definition settings() const {
        auto pick = [](GtkWidget* widget) { return gtk_drop_down_get_selected(GTK_DROP_DOWN(widget)); };
        auto series = pick(split);
        auto x = pick(category);
        auto value = appearance;
        value.kind = static_cast<Kind>(pick(kind));
        value.aggregate = static_cast<Aggregate>(pick(aggregate));
        value.axis = static_cast<Axis>(pick(axis));
        value.order = static_cast<Order>(pick(order));
        value.category = x > 0 && x <= references.size() ? std::optional(references[x - 1]) : std::nullopt;
        value.split = series > 0 && series <= references.size() ? std::optional(references[series - 1]) : std::nullopt;
        std::vector<ColumnRef> active;
        for (size_t index = 0; index < measures.size(); ++index)
            if (gtk_check_button_get_active(GTK_CHECK_BUTTON(measures[index]))) active.push_back(references[index]);
        std::erase_if(value.measures, [&](const auto& column) {
            return std::find(active.begin(), active.end(), column) == active.end();
        });
        for (const auto& column : active)
            if (std::find(value.measures.begin(), value.measures.end(), column) == value.measures.end())
                value.measures.push_back(column);
        value.palette = static_cast<Palette>(pick(colors));
        value.title = gtk_editable_get_text(GTK_EDITABLE(title));
        value.unit = gtk_editable_get_text(GTK_EDITABLE(unit));
        value.legend = gtk_check_button_get_active(GTK_CHECK_BUTTON(legend));
        return value;
    }

    void refresh() {
        appearance = settings();
        auto count = std::to_string(appearance.measures.size());
        gtk_menu_button_set_label(GTK_MENU_BUTTON(measureMenu),
                                  (count + (appearance.measures.size() == 1 ? " value" : " values")).c_str());
        Mapping mapping{appearance.kind, appearance.aggregate, std::string::npos, {}, std::string::npos,
                        appearance.axis, appearance.order};
        std::string missing;
        auto resolve = [&](const ColumnRef& column) {
            auto index = column.index(result.columns);
            if (index == std::string::npos) missing += (missing.empty() ? "" : ", ") + column.name;
            return index;
        };
        if (appearance.category && mapping.kind != Kind::number) mapping.category = resolve(*appearance.category);
        if (appearance.split && mapping.kind != Kind::number && mapping.kind != Kind::donut)
            mapping.split = resolve(*appearance.split);
        for (const auto& column : appearance.measures) mapping.measures.push_back(resolve(column));
        data = missing.empty() ? plot(result, mapping) :
            Dataset{{}, Axis::category, "Missing columns: " + missing + ". Update the mappings."};
        gtk_widget_set_sensitive(png, !data.points.empty());
        gtk_widget_set_sensitive(svg, !data.points.empty());
        gtk_widget_queue_draw(plotArea);
    }
};

inline std::string render(Kind kind, const Dataset& data, bool svg, const Definition* appearance = nullptr) {
    std::string bytes;
    auto writer = +[](void* target, const unsigned char* data, unsigned int size) -> cairo_status_t {
        try {
            static_cast<std::string*>(target)->append(reinterpret_cast<const char*>(data), size);
            return CAIRO_STATUS_SUCCESS;
        } catch (...) {
            return CAIRO_STATUS_WRITE_ERROR;
        }
    };
    constexpr int width = 1200, height = 620;
    auto surface = svg ? cairo_svg_surface_create_for_stream(writer, &bytes, width, height)
        : cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height);
    auto cr = cairo_create(surface);
    draw(cr, width, height, kind, data, appearance);
    cairo_destroy(cr);
    auto status = svg ? CAIRO_STATUS_SUCCESS : cairo_surface_write_to_png_stream(surface, writer, &bytes);
    cairo_surface_finish(surface);
    if (status == CAIRO_STATUS_SUCCESS) status = cairo_surface_status(surface);
    cairo_surface_destroy(surface);
    if (status != CAIRO_STATUS_SUCCESS) throw std::runtime_error(cairo_status_to_string(status));
    return bytes;
}

inline void exportChart(View& view, bool svg) {
    if (view.data.points.empty()) return;
    struct Export {
        std::string bytes;
        GWeakRef parent;
        ~Export() { g_weak_ref_clear(&parent); }
    };
    std::string bytes;
    try {
        bytes = render(view.appearance.kind, view.data, svg, &view.appearance);
    } catch (const std::exception& error) {
        auto alert = gtk_alert_dialog_new("%s", error.what());
        gtk_alert_dialog_show(alert, GTK_WINDOW(view.window));
        g_object_unref(alert);
        return;
    }
    auto request = new Export{std::move(bytes), {}};
    g_weak_ref_init(&request->parent, G_OBJECT(view.window));
    auto dialog = gtk_file_dialog_new();
    gtk_file_dialog_set_title(dialog, "Export result chart");
    gtk_file_dialog_set_initial_name(dialog, svg ? "chart.svg" : "chart.png");
    gtk_file_dialog_save(dialog, GTK_WINDOW(view.window), nullptr,
        +[](GObject* source, GAsyncResult* result, gpointer data) {
            std::unique_ptr<Export> request(static_cast<Export*>(data));
            GError* error = nullptr;
            auto file = gtk_file_dialog_save_finish(GTK_FILE_DIALOG(source), result, &error);
            if (file) {
                g_file_replace_contents(file, request->bytes.data(), request->bytes.size(), nullptr,
                    false, G_FILE_CREATE_NONE, nullptr, nullptr, &error);
                g_object_unref(file);
            }
            if (error && !g_error_matches(error, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_DISMISSED)) {
                if (auto parent = g_weak_ref_get(&request->parent)) {
                    auto alert = gtk_alert_dialog_new("%s", error->message);
                    gtk_alert_dialog_show(alert, GTK_WINDOW(parent));
                    g_object_unref(alert);
                    g_object_unref(parent);
                }
            }
            g_clear_error(&error);
        }, request);
    g_object_unref(dialog);
}

inline GtkWidget* open(GtkWindow* parent, Result result, std::optional<Definition> initial = {},
                       size_t resultSet = 0, std::function<void(Definition)> save = {}) {
    constexpr const char* types[] = {"Bar", "Stacked bar", "Line", "Area", "Scatter", "Donut", "Big number", nullptr};
    constexpr const char* aggregates[] = {"Sum", "Average", "Count", "Raw", nullptr};
    constexpr const char* axes[] = {"Auto", "Category", "Numeric", "Time", nullptr};
    constexpr const char* orders[] = {"X ascending", "X descending", "Result order", nullptr};
    constexpr const char* palettes[] = {"Cowboy", "Ocean", nullptr};
    auto window = gtk_window_new();
    gtk_window_set_title(GTK_WINDOW(window), "Result chart");
    gtk_window_set_transient_for(GTK_WINDOW(window), parent);
    gtk_window_set_modal(GTK_WINDOW(window), true);
    gtk_window_set_destroy_with_parent(GTK_WINDOW(window), true);
    gtk_window_set_default_size(GTK_WINDOW(window), 860, 540);
    auto root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_widget_set_margin_start(root, 14);
    gtk_widget_set_margin_end(root, 14);
    gtk_widget_set_margin_top(root, 14);
    gtk_widget_set_margin_bottom(root, 14);
    gtk_window_set_child(GTK_WINDOW(window), root);
    auto controls = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_append(GTK_BOX(root), controls);
    auto view = new View{std::move(result)};
    view->window = window;
    view->save = std::move(save);
    if (initial) view->appearance = *initial;
    else {
        std::unique_ptr<char, decltype(&g_free)> id(g_uuid_string_random(), g_free);
        view->appearance.id = id.get();
        view->appearance.resultSet = resultSet;
        view->appearance.category = ColumnRef::from(view->result.columns, 0);
    }
    g_object_set_data_full(G_OBJECT(window), "result-chart", view, +[](gpointer data) { delete static_cast<View*>(data); });
    auto add = [](GtkWidget* parent, const char* name, const char* const* choices) {
        auto column = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
        gtk_box_append(GTK_BOX(column), gtk_label_new(name));
        auto picker = gtk_drop_down_new_from_strings(choices);
        gtk_box_append(GTK_BOX(column), picker);
        gtk_box_append(GTK_BOX(parent), column);
        return picker;
    };
    for (size_t index = 0; index < view->result.columns.size(); ++index)
        view->references.push_back(*ColumnRef::from(view->result.columns, index));
    auto include = [&](const ColumnRef& column) {
        if (std::find(view->references.begin(), view->references.end(), column) == view->references.end())
            view->references.push_back(column);
    };
    if (view->appearance.category) include(*view->appearance.category);
    if (view->appearance.split) include(*view->appearance.split);
    for (const auto& column : view->appearance.measures) include(column);
    std::vector<std::string> labels;
    for (const auto& column : view->references) {
        auto name = column.name;
        if (column.occurrence) name += " (" + std::to_string(column.occurrence + 1) + ")";
        if (column.index(view->result.columns) == std::string::npos) name = "Missing · " + name;
        labels.push_back(std::move(name));
    }
    std::vector<const char*> columns{"Choose"};
    for (const auto& name : labels) columns.push_back(name.c_str());
    columns.push_back(nullptr);
    view->kind = add(controls, "Type", types);
    view->aggregate = add(controls, "Aggregate", aggregates);
    view->axis = add(controls, "Axis", axes);
    view->order = add(controls, "Order", orders);
    auto mappings = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_append(GTK_BOX(root), mappings);
    view->category = add(mappings, "X", columns.data());
    auto measureColumn = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_box_append(GTK_BOX(measureColumn), gtk_label_new("Values"));
    view->measureMenu = gtk_menu_button_new();
    gtk_box_append(GTK_BOX(measureColumn), view->measureMenu);
    gtk_box_append(GTK_BOX(mappings), measureColumn);
    auto popover = gtk_popover_new();
    auto choices = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    auto choiceScroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(choiceScroll), 250);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(choiceScroll), true);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(choiceScroll), choices);
    gtk_popover_set_child(GTK_POPOVER(popover), choiceScroll);
    gtk_menu_button_set_popover(GTK_MENU_BUTTON(view->measureMenu), popover);
    std::optional<size_t> first, distinct;
    for (size_t column = 0; column < view->references.size(); ++column) {
        auto toggle = gtk_check_button_new_with_label(labels[column].c_str());
        view->measures.push_back(toggle);
        gtk_box_append(GTK_BOX(choices), toggle);
        if (std::find(view->appearance.measures.begin(), view->appearance.measures.end(),
                      view->references[column]) != view->appearance.measures.end())
            gtk_check_button_set_active(GTK_CHECK_BUTTON(toggle), true);
        if (initial) continue;
        bool found = false, numeric = true;
        for (size_t row = 0; row < view->result.rows.size(); ++row) {
            if (view->result.isNull(row, column)) continue;
            found = true;
            if (!number(view->result.rows[row][column])) { numeric = false; break; }
        }
        if (numeric && found) {
            if (!first) first = column;
            if (!distinct && column != 0) distinct = column;
        }
    }
    if (!initial)
        if (auto selected = distinct ? distinct : first)
            gtk_check_button_set_active(GTK_CHECK_BUTTON(view->measures[*selected]), true);
    columns.front() = "None";
    view->split = add(mappings, "Series", columns.data());
    auto style = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_append(GTK_BOX(root), style);
    auto entry = [style](const char* label, const std::string& value, int limit) {
        auto field = gtk_entry_new();
        gtk_entry_set_placeholder_text(GTK_ENTRY(field), label);
        gtk_accessible_update_property(GTK_ACCESSIBLE(field), GTK_ACCESSIBLE_PROPERTY_LABEL, label, -1);
        gtk_editable_set_text(GTK_EDITABLE(field), value.c_str());
        gtk_entry_set_max_length(GTK_ENTRY(field), limit);
        gtk_box_append(GTK_BOX(style), field);
        return field;
    };
    view->title = entry("Chart title", view->appearance.title, 100);
    gtk_widget_set_hexpand(view->title, true);
    view->unit = entry("Unit", view->appearance.unit, 24);
    gtk_editable_set_width_chars(GTK_EDITABLE(view->unit), 12);
    view->colors = add(style, "Colors", palettes);
    view->legend = gtk_check_button_new_with_label("Legend");
    gtk_check_button_set_active(GTK_CHECK_BUTTON(view->legend), view->appearance.legend);
    gtk_box_append(GTK_BOX(style), view->legend);
    auto indexOf = [&](const std::optional<ColumnRef>& reference) -> guint {
        if (!reference) return 0;
        return std::find(view->references.begin(), view->references.end(), *reference) - view->references.begin() + 1;
    };
    gtk_drop_down_set_selected(GTK_DROP_DOWN(view->kind), static_cast<guint>(view->appearance.kind));
    gtk_drop_down_set_selected(GTK_DROP_DOWN(view->aggregate), static_cast<guint>(view->appearance.aggregate));
    gtk_drop_down_set_selected(GTK_DROP_DOWN(view->axis), static_cast<guint>(view->appearance.axis));
    gtk_drop_down_set_selected(GTK_DROP_DOWN(view->order), static_cast<guint>(view->appearance.order));
    gtk_drop_down_set_selected(GTK_DROP_DOWN(view->category), indexOf(view->appearance.category));
    gtk_drop_down_set_selected(GTK_DROP_DOWN(view->split), indexOf(view->appearance.split));
    gtk_drop_down_set_selected(GTK_DROP_DOWN(view->colors), static_cast<guint>(view->appearance.palette));
    view->plotArea = gtk_drawing_area_new();
    gtk_widget_set_vexpand(view->plotArea, true);
    gtk_box_append(GTK_BOX(root), view->plotArea);
    auto caption = std::to_string(view->result.rows.size()) + " loaded rows" +
        (view->result.truncated ? " · preview limited" : "");
    auto footer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    auto rows = gtk_label_new(caption.c_str());
    gtk_widget_set_hexpand(rows, true);
    gtk_label_set_xalign(GTK_LABEL(rows), 0);
    gtk_box_append(GTK_BOX(footer), rows);
    view->png = gtk_button_new_with_label("Export PNG");
    view->svg = gtk_button_new_with_label("Export SVG");
    gtk_box_append(GTK_BOX(footer), view->png);
    gtk_box_append(GTK_BOX(footer), view->svg);
    if (view->save) {
        auto saveButton = gtk_button_new_with_label("Save chart");
        g_signal_connect_swapped(saveButton, "clicked", G_CALLBACK(+[](View* view) {
            auto action = view->save;
            auto definition = view->appearance;
            gtk_window_destroy(GTK_WINDOW(view->window));
            action(std::move(definition));
        }), view);
        gtk_box_append(GTK_BOX(footer), saveButton);
    }
    gtk_box_append(GTK_BOX(root), footer);
    g_signal_connect_swapped(view->png, "clicked", G_CALLBACK(+[](View* view) { exportChart(*view, false); }), view);
    g_signal_connect_swapped(view->svg, "clicked", G_CALLBACK(+[](View* view) { exportChart(*view, true); }), view);
    for (auto picker : {view->aggregate, view->category, view->split, view->axis, view->order, view->colors}) {
        g_signal_connect_swapped(picker, "notify::selected", G_CALLBACK(+[](View* view) { view->refresh(); }), view);
    }
    g_signal_connect_swapped(view->kind, "notify::selected", G_CALLBACK(+[](View* view) {
        const auto mapping = view->settings();
        if (mapping.kind == Kind::scatter) gtk_drop_down_set_selected(GTK_DROP_DOWN(view->aggregate), static_cast<guint>(Aggregate::raw));
        if ((mapping.kind == Kind::number || mapping.kind == Kind::donut) && mapping.aggregate == Aggregate::raw)
            gtk_drop_down_set_selected(GTK_DROP_DOWN(view->aggregate), static_cast<guint>(Aggregate::sum));
        gtk_widget_set_sensitive(view->aggregate, mapping.kind != Kind::scatter);
        gtk_widget_set_sensitive(view->axis, mapping.kind != Kind::number);
        gtk_widget_set_sensitive(view->order, mapping.kind != Kind::number);
        gtk_widget_set_sensitive(view->category, mapping.kind != Kind::number);
        gtk_widget_set_sensitive(view->split, mapping.kind != Kind::number && mapping.kind != Kind::donut);
        view->refresh();
    }), view);
    for (auto toggle : view->measures)
        g_signal_connect_swapped(toggle, "toggled", G_CALLBACK(+[](View* view) { view->refresh(); }), view);
    g_signal_connect_swapped(view->legend, "toggled", G_CALLBACK(+[](View* view) { view->refresh(); }), view);
    for (auto field : {view->title, view->unit})
        g_signal_connect_swapped(field, "changed", G_CALLBACK(+[](View* view) { view->refresh(); }), view);
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(view->plotArea),
        +[](GtkDrawingArea*, cairo_t* cr, int width, int height, gpointer data) {
            auto state = static_cast<View*>(data);
            draw(cr, width, height, state->appearance.kind, state->data, &state->appearance);
        }, view, nullptr);
    g_object_notify(G_OBJECT(view->kind), "selected");
    gtk_window_present(GTK_WINDOW(window));
    return window;
}

inline void check() {
    Result fixture;
    fixture.columns = {"id", "state", "size"};
    fixture.rows = {{"1", "CO", "5"}, {"2", "CO", "7"}, {"3", "AZ", "NULL"}};
    auto totals = plot(fixture, {Kind::bar, Aggregate::sum, 1, {2}});
    auto count = plot(fixture, {Kind::number, Aggregate::count, 1, {2}});
    auto points = plot(fixture, {Kind::scatter, Aggregate::raw, 0, {2}});
    if (totals.points.size() != 2 || !totals.points[0].gap || totals.points[1].value != 12 ||
            count.points.size() != 1 || count.points[0].value != 3 || points.points.size() != 3 ||
            points.points[0].x != 1 || points.points[1].value != 7 || !points.points[2].gap)
        throw std::runtime_error("Result chart fixture did not match.");
    Result time;
    time.columns = {"date", "a", "b"};
    time.rows = {{"2026-01-10", "3", "8"}, {"2026-01-01 00:00:00+00", "1", "5"}, {"2026-01-02", "NULL", "7"}};
    const auto mapped = plot(time, {Kind::line, Aggregate::sum, 0, {1, 2}});
    if (mapped.axis != Axis::time || mapped.points.size() != 6 || !mapped.points[1].gap ||
        mapped.points[1].x - mapped.points[0].x != 86'400 ||
        mapped.points[2].x - mapped.points[1].x != 691'200 || mapped.points[3].series != "b" ||
        !plot(time, {Kind::line, Aggregate::sum, 0, {1}, std::string::npos, Axis::numeric}).points.empty())
        throw std::runtime_error("Chart mapping lost time spacing, multiple measures, NULL gaps, or axis validation.");
    Result split;
    split.columns = {"x", "y", "tag"};
    split.rows = {{"1", "8", "∅"}, {"1", "9", "NULL"}, {"2", "10", "∅"}, {"3", "10", "NULL"}};
    split.nullColumns = {{}, {false, false, true}, {}, {true, false, true}};
    const auto raw = plot(split, {Kind::scatter, Aggregate::raw, 0, {1}, 2, Axis::numeric, Order::descending});
    if (!raw.reverseX || raw.points.size() != 3 || raw.points[0].x != 2 || raw.points[1].x != 1 ||
        raw.points[1].value != 8 || raw.points[2].value != 9 || raw.points[1].series == raw.points[2].series)
        throw std::runtime_error("Chart mapping merged series or discarded repeated raw coordinates.");
    for (auto kind : {Kind::bar, Kind::stacked, Kind::line, Kind::area, Kind::scatter, Kind::donut, Kind::number}) {
        const auto& values = kind == Kind::scatter ? points : totals;
        if (!render(kind, values, false).starts_with("\x89PNG") ||
                render(kind, values, true).find("<svg") == std::string::npos)
            throw std::runtime_error("Result chart export fixture did not match.");
    }
}
}
