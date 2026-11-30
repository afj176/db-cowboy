#pragma once

#include <gtk/gtk.h>

#include <array>
#include <initializer_list>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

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

// Trail Map building blocks (the Trail Map design): caps labels, pills, inspector facts and segmented view switches.
// Shown in capitals (a Pango text transform) while the label keeps its text.
inline GtkWidget* uppercaseLabel(GtkWidget* widget) {
    auto attributes = pango_attr_list_new();
    pango_attr_list_insert(attributes, pango_attr_text_transform_new(PANGO_TEXT_TRANSFORM_UPPERCASE));
    gtk_label_set_attributes(GTK_LABEL(widget), attributes);
    pango_attr_list_unref(attributes);
    return widget;
}

inline GtkWidget* capsLabel(const std::string& text) {
    auto widget = uppercaseLabel(label(text));
    gtk_widget_add_css_class(widget, "caps");
    return widget;
}

inline GtkWidget* pill(const std::string& text, const char* tone = nullptr) {
    auto widget = gtk_label_new(text.c_str());
    gtk_widget_add_css_class(widget, "pill");
    if (tone) gtk_widget_add_css_class(widget, tone);
    gtk_widget_set_valign(widget, GTK_ALIGN_CENTER);
    return widget;
}

// An inspector fact: a small muted caption over its value, with a row line below.
inline GtkWidget* fact(const std::string& caption, const std::string& value, bool monospace = false) {
    auto box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
    gtk_widget_add_css_class(box, "fact");
    auto title = label(caption);
    gtk_widget_add_css_class(title, "fact-caption");
    gtk_label_set_ellipsize(GTK_LABEL(title), PANGO_ELLIPSIZE_END);
    auto text = label(value);
    gtk_widget_add_css_class(text, "fact-value");
    if (monospace) gtk_widget_add_css_class(text, "mono");
    gtk_label_set_wrap(GTK_LABEL(text), true);
    gtk_label_set_wrap_mode(GTK_LABEL(text), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_selectable(GTK_LABEL(text), true);
    gtk_box_append(GTK_BOX(box), title);
    gtk_box_append(GTK_BOX(box), text);
    return box;
}

// Marks one segment of a segmented control as selected (by position).
inline void selectSegment(GtkWidget* row, guint index) {
    guint position = 0;
    for (auto item = gtk_widget_get_first_child(row); item; item = gtk_widget_get_next_sibling(item), ++position) {
        if (position == index) gtk_widget_add_css_class(item, "selected");
        else gtk_widget_remove_css_class(item, "selected");
    }
}

// A row of plain buttons that switch a view, styled as a segmented control; the last one clicked stays selected.
inline GtkWidget* segmented(GtkWidget* row, int selected = 0) {
    gtk_widget_add_css_class(row, "segmented");
    gtk_box_set_spacing(GTK_BOX(row), 2);
    gtk_widget_set_valign(row, GTK_ALIGN_CENTER);
    gtk_widget_set_halign(row, GTK_ALIGN_START);
    for (auto child = gtk_widget_get_first_child(row); child; child = gtk_widget_get_next_sibling(child)) {
        if (!GTK_IS_BUTTON(child)) continue;
        g_signal_connect(child, "clicked", G_CALLBACK(+[](GtkButton* button, gpointer) {
            auto parent = gtk_widget_get_parent(GTK_WIDGET(button));
            for (auto item = gtk_widget_get_first_child(parent); item; item = gtk_widget_get_next_sibling(item))
                gtk_widget_remove_css_class(item, "selected");
            gtk_widget_add_css_class(GTK_WIDGET(button), "selected");
        }), nullptr);
    }
    if (selected >= 0) selectSegment(row, static_cast<guint>(selected));
    return row;
}

// A toolbar row: a segmented control on the left, tools pushed to the right.
inline GtkWidget* toolbarRow(GtkWidget* switcher, std::initializer_list<GtkWidget*> tools) {
    auto row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_add_css_class(row, "view-row");
    if (switcher) gtk_box_append(GTK_BOX(row), switcher);
    auto spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(spacer, true);
    gtk_box_append(GTK_BOX(row), spacer);
    for (auto tool : tools) {
        auto parent = gtk_widget_get_parent(tool);
        if (parent) {
            g_object_ref(tool);
            gtk_box_remove(GTK_BOX(parent), tool);
            gtk_box_append(GTK_BOX(row), tool);
            g_object_unref(tool);
        } else gtk_box_append(GTK_BOX(row), tool);
    }
    return row;
}

// A segmented control that drives an existing drop-down. The drop-down stays the source of truth, hidden;
// the segments follow its items, selection and sensitivity.
inline GtkWidget* dropDownTabs(GtkWidget* picker) {
    auto tabs = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
    gtk_widget_add_css_class(tabs, "segmented");
    gtk_widget_set_halign(tabs, GTK_ALIGN_START);
    gtk_widget_set_valign(tabs, GTK_ALIGN_CENTER);
    gtk_accessible_update_property(GTK_ACCESSIBLE(tabs), GTK_ACCESSIBLE_PROPERTY_LABEL, "View", -1);
    gtk_widget_set_visible(picker, false);
    g_object_bind_property(picker, "sensitive", tabs, "sensitive", G_BINDING_SYNC_CREATE);
    struct Strip {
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
            selectSegment(tabs, gtk_drop_down_get_selected(picker));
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
        selectSegment(GTK_WIDGET(data), gtk_drop_down_get_selected(GTK_DROP_DOWN(source)));
    }), tabs, G_CONNECT_DEFAULT);
    return tabs;
}

// The same control for a GtkStack's titled pages, in place of a GtkStackSwitcher.
inline GtkWidget* stackTabs(GtkWidget* stack) {
    auto tabs = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
    gtk_widget_add_css_class(tabs, "segmented");
    gtk_widget_set_halign(tabs, GTK_ALIGN_START);
    gtk_widget_set_valign(tabs, GTK_ALIGN_CENTER);
    struct Strip {
        static void mark(GtkWidget* tabs, GtkStack* stack) {
            const char* visible = gtk_stack_get_visible_child_name(stack);
            for (auto tab = gtk_widget_get_first_child(tabs); tab; tab = gtk_widget_get_next_sibling(tab)) {
                if (g_strcmp0(static_cast<const char*>(g_object_get_data(G_OBJECT(tab), "tab-page")), visible) == 0)
                    gtk_widget_add_css_class(tab, "selected");
                else gtk_widget_remove_css_class(tab, "selected");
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
                // A page renamed later (Redis "Entries" -> "Fields") renames its segment.
                g_signal_connect_object(details, "notify::title", G_CALLBACK(+[](GObject* page, GParamSpec*, gpointer data) {
                    const char* title = gtk_stack_page_get_title(GTK_STACK_PAGE(page));
                    if (title) gtk_button_set_label(GTK_BUTTON(data), title);
                }), tab, G_CONNECT_DEFAULT);
                g_signal_connect(tab, "clicked", G_CALLBACK(+[](GtkButton* button, gpointer data) {
                    gtk_stack_set_visible_child_name(GTK_STACK(data), static_cast<const char*>(g_object_get_data(G_OBJECT(button), "tab-page")));
                }), stack);
                gtk_box_append(GTK_BOX(tabs), tab);
            }
            mark(tabs, stack);
        }
    };
    g_object_set_data(G_OBJECT(tabs), "tab-stack", stack);
    // Pages are added after the control is made; rebuild when the stack's pages change.
    // The pages model is only kept while someone holds it, so the control holds it.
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

// Engine badge colours and glyphs (the Trail Map design · Tokens).
inline const char* engineBadgeColor(const std::string& engine) {
    if (engine == "postgresql") return "#3B5B7A";
    if (engine == "mongodb") return "#3E7B4F";
    if (engine == "redis") return "#B23A2E";
    if (engine == "sqlite") return "#2D6E8E";
    if (engine == "mysql") return "#A06A1F";
    if (engine == "arango") return "#5E7D1F";
    if (engine == "cql") return "#5A4E8C";
    return "#4B5A52";
}

// Two uppercase letters: the initials of the first two words, else the first two letters.
inline std::string badgeGlyph(const std::string& name) {
    std::vector<std::string> words;
    std::string current;
    for (const char* cursor = name.c_str(); *cursor; cursor = g_utf8_next_char(cursor)) {
        const auto character = g_utf8_get_char(cursor);
        if (g_unichar_isalnum(character)) {
            char buffer[8]{};
            current.append(buffer, g_unichar_to_utf8(g_unichar_toupper(character), buffer));
        } else if (!current.empty()) {
            words.push_back(std::move(current));
            current.clear();
        }
    }
    if (!current.empty()) words.push_back(std::move(current));
    const auto first = [](const std::string& word, int count) {
        const char* end = word.c_str();
        for (int index = 0; index < count && *end; ++index) end = g_utf8_next_char(end);
        return std::string(word.c_str(), end);
    };
    if (words.empty()) return "DB";
    if (words.size() == 1) return first(words.front(), 2);
    return first(words[0], 1) + first(words[1], 1);
}

// A rounded engine glyph (rail badges, recent connections, the engine picker).
inline GtkWidget* engineGlyph(const std::string& engine, const std::string& text, int size) {
    auto glyph = gtk_label_new(text.c_str());
    gtk_widget_add_css_class(glyph, "glyph");
    gtk_widget_add_css_class(glyph, ("engine-" + engine).c_str());
    gtk_widget_set_size_request(glyph, size, size);
    gtk_widget_set_valign(glyph, GTK_ALIGN_CENTER);
    gtk_widget_set_halign(glyph, GTK_ALIGN_CENTER);
    return glyph;
}
