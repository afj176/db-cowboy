#pragma once

#include <gtk/gtk.h>

#include <array>
#include <initializer_list>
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

// designs/*.html inspector "Write actions": a lock, the heading, a muted note and the write buttons, all insensitive.
// Engine pages are read-only, so nothing here is ever clickable; it shows what the session would allow.
inline GtkWidget* lockedWriteActions(std::initializer_list<const char*> actions) {
    auto block = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_widget_add_css_class(block, "write-actions");
    gtk_widget_set_margin_top(block, 12);
    auto heading = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_append(GTK_BOX(heading), gtk_image_new_from_icon_name("changes-prevent-symbolic"));
    auto title = gtk_label_new("Write actions");
    gtk_widget_add_css_class(title, "write-actions-title");
    gtk_box_append(GTK_BOX(heading), title);
    gtk_box_append(GTK_BOX(block), heading);
    auto note = gtk_label_new("Disabled for this read-only session.");
    gtk_label_set_xalign(GTK_LABEL(note), 0);
    gtk_label_set_wrap(GTK_LABEL(note), true);
    gtk_widget_add_css_class(note, "write-actions-note");
    gtk_box_append(GTK_BOX(block), note);
    auto buttons = gtk_flow_box_new();
    gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(buttons), GTK_SELECTION_NONE);
    gtk_flow_box_set_column_spacing(GTK_FLOW_BOX(buttons), 4);
    gtk_flow_box_set_row_spacing(GTK_FLOW_BOX(buttons), 4);
    // Two per line, as the designs lay them out, at their natural width.
    gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(buttons), 2);
    gtk_widget_set_halign(buttons, GTK_ALIGN_START);
    for (auto action : actions) {
        auto button = gtk_button_new_with_label(action);
        gtk_widget_set_sensitive(button, false);
        gtk_widget_set_halign(button, GTK_ALIGN_START);
        gtk_widget_set_tooltip_text(button, "Disabled for this read-only session");
        gtk_flow_box_append(GTK_FLOW_BOX(buttons), button);
        gtk_widget_set_focusable(gtk_widget_get_parent(button), false);
    }
    gtk_flow_box_set_min_children_per_line(GTK_FLOW_BOX(buttons), 2);
    gtk_box_append(GTK_BOX(block), buttons);
    return block;
}

// A designs/*.html tab strip ("survey-tabs", as the PostgreSQL relation tabs) that drives an existing drop-down.
// The drop-down stays the source of truth, hidden; the tabs follow its items, selection and sensitivity.
inline GtkWidget* dropDownTabs(GtkWidget* picker) {
    auto tabs = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_add_css_class(tabs, "survey-tabs");
    gtk_widget_add_css_class(tabs, "mode-tabs");
    gtk_accessible_update_property(GTK_ACCESSIBLE(tabs), GTK_ACCESSIBLE_PROPERTY_LABEL, "View", -1);
    gtk_widget_set_visible(picker, false);
    g_object_bind_property(picker, "sensitive", tabs, "sensitive", G_BINDING_SYNC_CREATE);
    struct Strip {
        static void mark(GtkWidget* tabs, GtkDropDown* picker) {
            const auto selected = gtk_drop_down_get_selected(picker);
            guint index = 0;
            for (auto tab = gtk_widget_get_first_child(tabs); tab; tab = gtk_widget_get_next_sibling(tab), ++index) {
                if (index == selected) gtk_widget_add_css_class(tab, "active-tab");
                else gtk_widget_remove_css_class(tab, "active-tab");
            }
        }
        static void build(GtkWidget* tabs, GtkDropDown* picker) {
            while (auto child = gtk_widget_get_first_child(tabs)) gtk_box_remove(GTK_BOX(tabs), child);
            auto model = gtk_drop_down_get_model(picker);
            const auto count = model ? g_list_model_get_n_items(model) : 0;
            for (guint index = 0; index < count; ++index) {
                auto item = G_OBJECT(g_list_model_get_item(model, index));
                const char* text = GTK_IS_STRING_OBJECT(item) ? gtk_string_object_get_string(GTK_STRING_OBJECT(item)) : "";
                auto tab = gtk_button_new_with_label(text);
                g_object_unref(item);
                g_object_set_data(G_OBJECT(tab), "tab-index", GUINT_TO_POINTER(index));
                g_signal_connect(tab, "clicked", G_CALLBACK(+[](GtkButton* button, gpointer data) {
                    gtk_drop_down_set_selected(GTK_DROP_DOWN(data), GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(button), "tab-index")));
                }), picker);
                gtk_box_append(GTK_BOX(tabs), tab);
            }
            mark(tabs, picker);
        }
    };
    Strip::build(tabs, GTK_DROP_DOWN(picker));
    if (auto model = gtk_drop_down_get_model(GTK_DROP_DOWN(picker)))
        g_signal_connect_object(model, "items-changed", G_CALLBACK(+[](GListModel*, guint, guint, guint, gpointer data) {
            auto tabs = GTK_WIDGET(data);
            Strip::build(tabs, GTK_DROP_DOWN(g_object_get_data(G_OBJECT(tabs), "tab-picker")));
        }), tabs, G_CONNECT_DEFAULT);
    g_object_set_data(G_OBJECT(tabs), "tab-picker", picker);
    g_signal_connect_object(picker, "notify::selected", G_CALLBACK(+[](GObject* source, GParamSpec*, gpointer data) {
        Strip::mark(GTK_WIDGET(data), GTK_DROP_DOWN(source));
    }), tabs, G_CONNECT_DEFAULT);
    return tabs;
}

// The same strip for a GtkStack's titled pages, in place of a GtkStackSwitcher.
inline GtkWidget* stackTabs(GtkWidget* stack) {
    auto tabs = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_add_css_class(tabs, "survey-tabs");
    gtk_widget_add_css_class(tabs, "mode-tabs");
    struct Strip {
        static void mark(GtkWidget* tabs, GtkStack* stack) {
            const char* visible = gtk_stack_get_visible_child_name(stack);
            for (auto tab = gtk_widget_get_first_child(tabs); tab; tab = gtk_widget_get_next_sibling(tab)) {
                if (g_strcmp0(static_cast<const char*>(g_object_get_data(G_OBJECT(tab), "tab-page")), visible) == 0)
                    gtk_widget_add_css_class(tab, "active-tab");
                else gtk_widget_remove_css_class(tab, "active-tab");
            }
        }
        static void build(GtkWidget* tabs, GtkStack* stack) {
            while (auto child = gtk_widget_get_first_child(tabs)) gtk_box_remove(GTK_BOX(tabs), child);
            for (auto page = gtk_widget_get_first_child(GTK_WIDGET(stack)); page; page = gtk_widget_get_next_sibling(page)) {
                auto details = gtk_stack_get_page(stack, page);
                const char* name = gtk_stack_page_get_name(details);
                if (!name) continue;
                auto tab = gtk_button_new_with_label(gtk_stack_page_get_title(details) ? gtk_stack_page_get_title(details) : name);
                g_object_set_data_full(G_OBJECT(tab), "tab-page", g_strdup(name), g_free);
                g_signal_connect(tab, "clicked", G_CALLBACK(+[](GtkButton* button, gpointer data) {
                    gtk_stack_set_visible_child_name(GTK_STACK(data), static_cast<const char*>(g_object_get_data(G_OBJECT(button), "tab-page")));
                }), stack);
                gtk_box_append(GTK_BOX(tabs), tab);
            }
            mark(tabs, stack);
        }
    };
    g_object_set_data(G_OBJECT(tabs), "tab-stack", stack);
    // Pages are added after the strip is made; rebuild when the stack's pages change.
    // The pages model is only kept while someone holds it, so the strip holds it.
    auto pages = gtk_stack_get_pages(GTK_STACK(stack));
    g_object_set_data_full(G_OBJECT(tabs), "tab-pages", pages, g_object_unref);
    g_signal_connect_object(pages, "items-changed",
        G_CALLBACK(+[](GListModel*, guint, guint, guint, gpointer data) {
            auto tabs = GTK_WIDGET(data);
            Strip::build(tabs, GTK_STACK(g_object_get_data(G_OBJECT(tabs), "tab-stack")));
        }), tabs, G_CONNECT_DEFAULT);
    g_signal_connect_object(stack, "notify::visible-child-name", G_CALLBACK(+[](GObject* source, GParamSpec*, gpointer data) {
        Strip::mark(GTK_WIDGET(data), GTK_STACK(source));
    }), tabs, G_CONNECT_DEFAULT);
    Strip::build(tabs, GTK_STACK(stack));
    return tabs;
}
