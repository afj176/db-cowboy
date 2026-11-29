#pragma once

#include <gtk/gtk.h>

#include <array>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

inline const char* vectorGroupColor(bool present, size_t index) {
    constexpr std::array palette{
        "#4285d4", "#bc5033", "#399453", "#9663c7", "#ba8118", "#218994", "#bb4477", "#527d30", "#a96339", "#5163b3",
        "#2a9dcc", "#d15427", "#718c27", "#ad559e", "#2d7b61", "#9d653d", "#7664d0", "#c64f51", "#2b9c8a", "#8e812a"
    };
    return present ? palette.at(index) : "#7e7e84";
}

inline std::string decodeSQLFile(std::string_view bytes) {
    const std::pair<std::string_view, const char*> encodings[] = {
        {std::string_view("\xFF\xFE\x00\x00", 4), "UTF-32LE"}, {std::string_view("\x00\x00\xFE\xFF", 4), "UTF-32BE"},
        {"\xFF\xFE", "UTF-16LE"}, {"\xFE\xFF", "UTF-16BE"}, {"\xEF\xBB\xBF", "UTF-8"}
    };
    std::unique_ptr<char, decltype(&g_free)> converted(nullptr, g_free);
    for (const auto& [signature, encoding] : encodings) {
        if (!bytes.starts_with(signature)) continue;
        bytes.remove_prefix(signature.size());
        gsize written{};
        if (std::string_view(encoding) != "UTF-8" && !bytes.empty()) {
            gsize read{};
            converted.reset(g_convert(bytes.data(), bytes.size(), "UTF-8", encoding, &read, &written, nullptr));
            if (!converted || read != bytes.size())
                throw std::runtime_error("This file does not contain valid SQL text. Use UTF-8 or a Unicode file with a byte-order mark.");
            bytes = {converted.get(), written};
        }
        break;
    }
    if (!bytes.empty() && !g_utf8_validate(bytes.data(), bytes.size(), nullptr))
        throw std::runtime_error("This file does not contain valid SQL text. Use UTF-8 or a Unicode file with a byte-order mark.");
    return std::string(bytes);
}

inline void limitSQLFileDialog(GtkFileDialog* dialog) {
    auto filters = g_list_store_new(GTK_TYPE_FILE_FILTER);
    auto filter = gtk_file_filter_new();
    gtk_file_filter_set_name(filter, "SQL files");
    gtk_file_filter_add_suffix(filter, "sql");
    g_list_store_append(filters, filter);
    gtk_file_dialog_set_filters(dialog, G_LIST_MODEL(filters));
    gtk_file_dialog_set_default_filter(dialog, filter);
    g_object_unref(filter);
    g_object_unref(filters);
}

inline GtkWidget* label(const std::string& text) {
    auto widget = gtk_label_new(text.c_str());
    gtk_label_set_xalign(GTK_LABEL(widget), 0);
    return widget;
}

inline GtkWidget* scroller(GtkWidget* child) {
    auto scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), child);
    gtk_widget_set_vexpand(scroll, true);
    return scroll;
}

inline void pad(GtkWidget* widget, int amount) {
    gtk_widget_set_margin_start(widget, amount);
    gtk_widget_set_margin_end(widget, amount);
    gtk_widget_set_margin_top(widget, amount);
    gtk_widget_set_margin_bottom(widget, amount);
}
