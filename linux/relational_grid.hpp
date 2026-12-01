#pragma once

#include "cell_json_preview.hpp"
#include "result_grid.hpp"

#include <gtk/gtk.h>
#include <functional>

inline GtkWidget* presentCellInspector(GtkWindow* parent, const std::string& column, std::optional<std::string> raw,
                                       std::function<void(const std::string&)> copy = {}) {
    auto modal = GTK_WINDOW(gtk_window_new());
    gtk_window_set_title(modal, "Cell value");
    gtk_window_set_default_size(modal, 560, 370);
    gtk_window_set_transient_for(modal, parent);
    gtk_window_set_destroy_with_parent(modal, true);
    gtk_window_set_modal(modal, true);

    auto body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    for (auto pad : {gtk_widget_set_margin_start, gtk_widget_set_margin_end, gtk_widget_set_margin_top, gtk_widget_set_margin_bottom})
        pad(body, 16);
    gtk_window_set_child(modal, body);
    auto caption = gtk_label_new(column.c_str());
    gtk_label_set_xalign(GTK_LABEL(caption), 0);
    gtk_box_append(GTK_BOX(body), caption);

    const auto preview = [](const std::string& value) {
        auto editor = gtk_text_view_new();
        gtk_text_view_set_editable(GTK_TEXT_VIEW(editor), false);
        gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(editor), false);
        gtk_text_view_set_monospace(GTK_TEXT_VIEW(editor), true);
        gtk_accessible_update_property(GTK_ACCESSIBLE(editor), GTK_ACCESSIBLE_PROPERTY_LABEL, "Cell value", -1);
        gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(editor)), value.c_str(), -1);
        auto scroll = gtk_scrolled_window_new();
        gtk_widget_set_vexpand(scroll, true);
        gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), editor);
        return scroll;
    };
    auto rawPreview = preview(raw.value_or("SQL NULL"));
    if (auto formatted = raw ? CellJsonPreview::format(*raw) : std::nullopt) {
        auto views = gtk_notebook_new();
        gtk_widget_set_vexpand(views, true);
        gtk_notebook_append_page(GTK_NOTEBOOK(views), rawPreview, gtk_label_new("Raw"));
        gtk_notebook_append_page(GTK_NOTEBOOK(views), preview(*formatted), gtk_label_new("Formatted JSON"));
        gtk_box_append(GTK_BOX(body), views);
    } else gtk_box_append(GTK_BOX(body), rawPreview);

    auto actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_set_halign(actions, GTK_ALIGN_END);
    if (raw) {
        auto copyButton = gtk_button_new_with_label("Copy value");
        auto action = new std::function<void(GtkWidget*)>([raw = std::move(*raw), copy = std::move(copy)](GtkWidget* button) {
            if (copy) copy(raw);
            else gdk_clipboard_set_text(gtk_widget_get_clipboard(button), raw.c_str());
        });
        g_signal_connect_data(copyButton, "clicked", G_CALLBACK(+[](GtkButton* button, gpointer data) {
            (*static_cast<std::function<void(GtkWidget*)>*>(data))(GTK_WIDGET(button));
        }), action, +[](gpointer data, GClosure*) { delete static_cast<std::function<void(GtkWidget*)>*>(data); }, G_CONNECT_DEFAULT);
        gtk_box_append(GTK_BOX(actions), copyButton);
    }
    auto close = gtk_button_new_with_label("Close");
    g_signal_connect_swapped(close, "clicked", G_CALLBACK(gtk_window_destroy), modal);
    gtk_box_append(GTK_BOX(actions), close);
    gtk_box_append(GTK_BOX(body), actions);
    gtk_window_present(modal);
    return GTK_WIDGET(modal);
}

inline GtkWidget* relationalGrid(const Result& result, ResultGridOptions* options = nullptr) {
    auto items = gtk_string_list_new(nullptr);
    if (!options) for (size_t row = 0; row < result.rows.size(); ++row)
        gtk_string_list_append(items, std::to_string(row).c_str());
    auto selection = options ? GTK_SELECTION_MODEL(gtk_multi_selection_new(G_LIST_MODEL(items))) :
        GTK_SELECTION_MODEL(gtk_no_selection_new(G_LIST_MODEL(items)));
    auto view = GTK_COLUMN_VIEW(gtk_column_view_new(selection));
    gtk_column_view_set_show_row_separators(view, true);
    const std::unique_ptr<GSimpleActionGroup, decltype(&g_object_unref)> actions(g_simple_action_group_new(), g_object_unref);
    gtk_widget_insert_action_group(GTK_WIDGET(view), "result-cell", G_ACTION_GROUP(actions.get()));
    struct CellActions {
        GtkWidget* view;
        const Result& result;
        static void activate(GSimpleAction* action, GVariant* target, gpointer data) {
            auto context = static_cast<CellActions*>(data);
            guint64 row, column;
            g_variant_get(target, "(tt)", &row, &column);
            if (row >= context->result.rows.size() || column >= context->result.rows[row].size()) return;
            const auto missing = context->result.isNull(row, column);
            const auto& value = context->result.rows[row][column];
            if (g_str_equal(g_action_get_name(G_ACTION(action)), "copy")) {
                gdk_clipboard_set_text(gtk_widget_get_clipboard(context->view), missing ? "NULL" : value.c_str());
            } else if (auto root = gtk_widget_get_root(context->view); GTK_IS_WINDOW(root)) {
                presentCellInspector(GTK_WINDOW(root), context->result.columns[column], missing ? std::nullopt : std::optional{value});
            }
        }
    };
    auto cells = new CellActions{GTK_WIDGET(view), result};
    g_object_set_data_full(G_OBJECT(view), "result-cell-actions", cells, +[](gpointer data) { delete static_cast<CellActions*>(data); });
    const GActionEntry cellActions[] = {
        {"inspect", CellActions::activate, "(tt)"},
        {"copy", CellActions::activate, "(tt)"}
    };
    g_action_map_add_action_entries(G_ACTION_MAP(actions.get()), cellActions, G_N_ELEMENTS(cellActions), cells);
    if (options) {
        auto factory = gtk_signal_list_item_factory_new();
        g_signal_connect(factory, "setup", G_CALLBACK(+[](GtkSignalListItemFactory*, GtkListItem* item, gpointer model) {
            auto check = gtk_check_button_new();
            gtk_widget_set_halign(check, GTK_ALIGN_CENTER);
            gtk_accessible_update_property(GTK_ACCESSIBLE(check), GTK_ACCESSIBLE_PROPERTY_LABEL, "Select row", -1);
            gtk_list_item_set_child(item, check);
            g_object_set_data(G_OBJECT(check), "selection-model", model);
            g_object_bind_property(item, "selected", check, "active", G_BINDING_SYNC_CREATE);
            g_signal_connect(check, "toggled", G_CALLBACK(+[](GtkCheckButton* button, gpointer data) {
                auto selection = GTK_SELECTION_MODEL(g_object_get_data(G_OBJECT(button), "selection-model"));
                const auto position = gtk_list_item_get_position(GTK_LIST_ITEM(data));
                if (position == GTK_INVALID_LIST_POSITION) return;
                const bool selected = gtk_check_button_get_active(button);
                if (selected == gtk_selection_model_is_selected(selection, position)) return;
                if (selected) gtk_selection_model_select_item(selection, position, false);
                else gtk_selection_model_unselect_item(selection, position);
            }), item);
        }), selection);
        auto column = gtk_column_view_column_new("Select", factory);
        gtk_column_view_append_column(view, column);
        g_object_unref(column);
    }
    struct Cell {
        const Result& result;
        size_t column;
        bool filterable;

        bool inspect(GtkListItem* item) const {
            auto index = gtk_list_item_get_item(item);
            if (!index) return false;
            const auto row = g_ascii_strtoull(gtk_string_object_get_string(GTK_STRING_OBJECT(index)), nullptr, 10);
            return gtk_widget_activate_action(gtk_list_item_get_child(item), "result-cell.inspect", "(tt)", row, static_cast<guint64>(column));
        }
    };
    for (size_t index = 0; index < result.columns.size(); ++index) {
        auto factory = gtk_signal_list_item_factory_new();
        auto reference = new Cell{result, index, options != nullptr};
        g_object_set_data_full(G_OBJECT(factory), "cell", reference, +[](gpointer data) { delete static_cast<Cell*>(data); });
        g_signal_connect(factory, "setup", G_CALLBACK(+[](GtkSignalListItemFactory*, GtkListItem* row, gpointer data) {
            auto cell = gtk_label_new("");
            gtk_label_set_xalign(GTK_LABEL(cell), 0);
            gtk_label_set_selectable(GTK_LABEL(cell), true);
            gtk_label_set_ellipsize(GTK_LABEL(cell), PANGO_ELLIPSIZE_END);
            gtk_widget_set_margin_start(cell, 6);
            gtk_widget_set_margin_end(cell, 6);
            gtk_list_item_set_child(row, cell);
            g_object_set_data(G_OBJECT(row), "dbcowboy-cell", data);
            auto click = gtk_gesture_click_new();
            gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(click), GTK_PHASE_CAPTURE);
            gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), GDK_BUTTON_PRIMARY);
            g_signal_connect(click, "pressed", G_CALLBACK(+[](GtkGestureClick* gesture, int presses, double, double, gpointer data) {
                auto item = GTK_LIST_ITEM(data);
                auto context = static_cast<Cell*>(g_object_get_data(G_OBJECT(item), "dbcowboy-cell"));
                if (presses == 2 && context->inspect(item)) gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_CLAIMED);
            }), row);
            gtk_widget_add_controller(cell, GTK_EVENT_CONTROLLER(click));
            auto keys = gtk_event_controller_key_new();
            g_signal_connect(keys, "key-pressed", G_CALLBACK(+[](GtkEventControllerKey*, guint key, guint, GdkModifierType modifiers, gpointer data) -> gboolean {
                if ((key != GDK_KEY_Return && key != GDK_KEY_KP_Enter) ||
                    (modifiers & (GDK_CONTROL_MASK | GDK_ALT_MASK | GDK_SHIFT_MASK | GDK_SUPER_MASK))) return false;
                auto item = GTK_LIST_ITEM(data);
                return static_cast<Cell*>(g_object_get_data(G_OBJECT(item), "dbcowboy-cell"))->inspect(item);
            }), row);
            gtk_widget_add_controller(cell, keys);
        }), reference);
        g_signal_connect(factory, "bind", G_CALLBACK(+[](GtkSignalListItemFactory*, GtkListItem* item, gpointer data) {
            const auto cell = static_cast<Cell*>(data);
            auto index = GTK_STRING_OBJECT(gtk_list_item_get_item(item));
            const auto row = static_cast<size_t>(g_ascii_strtoull(gtk_string_object_get_string(index), nullptr, 10));
            if (row >= cell->result.rows.size() || cell->column >= cell->result.rows[row].size()) return;
            const auto content = gtk_list_item_get_child(item);
            const auto null = cell->result.isNull(row, cell->column);
            gtk_label_set_text(GTK_LABEL(content), null ? "∅" : cell->result.rows[row][cell->column].c_str());
            gtk_widget_set_tooltip_text(content, null ? "SQL NULL · Double-click or press Enter to inspect" : "Double-click or press Enter to inspect");
            auto menu = g_menu_new();
            const auto add = [&](const char* title, const char* action) {
                auto item = g_menu_item_new(title, nullptr);
                g_menu_item_set_action_and_target(item, action, "(tt)", static_cast<guint64>(row), static_cast<guint64>(cell->column));
                g_menu_append_item(menu, item);
                g_object_unref(item);
            };
            add("Inspect cell", "result-cell.inspect");
            add("Copy cell", "result-cell.copy");
            if (cell->filterable) add("Filter to this value", "result-cell.filter");
            gtk_label_set_extra_menu(GTK_LABEL(content), G_MENU_MODEL(menu));
            g_object_unref(menu);
        }), reference);
        auto column = gtk_column_view_column_new(result.columns[index].c_str(), factory);
        int width = 155;
        if (options) {
            if (const auto saved = options->columnWidths.find(index); saved != options->columnWidths.end()) width = saved->second;
        }
        gtk_column_view_column_set_fixed_width(column, width);
        gtk_column_view_column_set_resizable(column, true);
        if (options) {
            struct ColumnResize { ResultGridOptions& options; size_t index; };
            g_signal_connect_data(column, "notify::fixed-width", G_CALLBACK(+[](GObject* object, GParamSpec*, gpointer data) {
                auto resize = static_cast<ColumnResize*>(data);
                const int width = gtk_column_view_column_get_fixed_width(GTK_COLUMN_VIEW_COLUMN(object));
                if (width > 0) resize->options.columnWidths[resize->index] = width;
            }), new ColumnResize{*options, index}, +[](gpointer data, GClosure*) { delete static_cast<ColumnResize*>(data); }, G_CONNECT_DEFAULT);
        }
        gtk_column_view_append_column(view, column);
        g_object_unref(column);
    }
    if (!options) return GTK_WIDGET(view);
    struct Model {
        const Result& result;
        ResultGridOptions& options;
        GtkStringList* items;
        GtkSelectionModel* selection;
        GtkLabel* summary;
        GtkWidget* copy;
        std::vector<size_t> visibleRows;

        std::vector<size_t> selectedRows() const {
            std::unique_ptr<GtkBitset, decltype(&gtk_bitset_unref)> picked(gtk_selection_model_get_selection(selection), gtk_bitset_unref);
            std::vector<size_t> rows;
            GtkBitsetIter iterator;
            guint position = 0;
            for (bool found = gtk_bitset_iter_init_first(&iterator, picked.get(), &position); found;
                 found = gtk_bitset_iter_next(&iterator, &position)) {
                if (position < visibleRows.size()) rows.push_back(visibleRows[position]);
            }
            return rows;
        }

        void refresh() {
            const auto picked = selectedRows();
            const std::set<size_t> retain(picked.begin(), picked.end());
            visibleRows = options.visibleRows(result);
            std::vector<std::string> names;
            for (auto index : visibleRows) names.push_back(std::to_string(index));
            std::vector<const char*> additions;
            for (const auto& name : names) additions.push_back(name.c_str());
            additions.push_back(nullptr);
            gtk_selection_model_unselect_all(selection);
            gtk_string_list_splice(items, 0, g_list_model_get_n_items(G_LIST_MODEL(items)), additions.data());
            std::unique_ptr<GtkBitset, decltype(&gtk_bitset_unref)> restored(gtk_bitset_new_empty(), gtk_bitset_unref);
            for (size_t position = 0; position < visibleRows.size(); ++position)
                if (retain.contains(visibleRows[position])) gtk_bitset_add(restored.get(), position);
            if (!gtk_bitset_is_empty(restored.get())) gtk_selection_model_set_selection(selection, restored.get(), restored.get());
            const auto count = std::to_string(visibleRows.size()) + " of " + std::to_string(result.rows.size()) + " loaded";
            gtk_label_set_text(summary, count.c_str());
        }
    };
    auto root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_set_vexpand(root, true);
    auto scroll = gtk_scrolled_window_new();
    gtk_widget_set_vexpand(scroll, true);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), GTK_WIDGET(view));
    if (result.columns.empty()) {
        gtk_box_append(GTK_BOX(root), scroll);
        return root;
    }
    auto search = gtk_search_entry_new();
    gtk_search_entry_set_placeholder_text(GTK_SEARCH_ENTRY(search), "Search loaded rows");
    gtk_widget_set_hexpand(search, true);
    gtk_editable_set_text(GTK_EDITABLE(search), options->search.c_str());
    auto reset = gtk_button_new_with_label("Reset view");
    auto summary = gtk_label_new("");
    auto copy = gtk_button_new_with_label("Copy selection");
    gtk_widget_set_sensitive(copy, false);
    auto model = new Model{result, *options, items, selection, GTK_LABEL(summary), copy};
    g_object_set_data_full(G_OBJECT(root), "relational-grid", model, +[](gpointer data) { delete static_cast<Model*>(data); });
    // The checked rows, as indexes into result.rows, for relationalGridSelection (staged row edits).
    g_object_set_data_full(G_OBJECT(root), "relational-grid-selection", new std::function<std::vector<size_t>()>([model] {
        return model->selectedRows();
    }), +[](gpointer data) { delete static_cast<std::function<std::vector<size_t>()>*>(data); });
    auto searchBar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    for (auto item : {search, summary, copy, reset}) gtk_box_append(GTK_BOX(searchBar), item);
    const auto selectionChanged = +[](GtkSelectionModel*, guint, guint, gpointer data) {
        const auto model = static_cast<Model*>(data);
        const std::unique_ptr<GtkBitset, decltype(&gtk_bitset_unref)> picked(gtk_selection_model_get_selection(model->selection), gtk_bitset_unref);
        gtk_widget_set_sensitive(model->copy, !gtk_bitset_is_empty(picked.get()));
    };
    g_signal_connect(selection, "selection-changed", G_CALLBACK(selectionChanged), model);
    g_signal_connect(copy, "clicked", G_CALLBACK(+[](GtkButton* button, gpointer data) {
        const auto model = static_cast<Model*>(data);
        const auto selected = model->selectedRows();
        if (selected.empty()) return;
        gdk_clipboard_set_text(gtk_widget_get_clipboard(GTK_WIDGET(button)), model->result.clipboardTable(selected).c_str());
    }), model);
    gtk_box_append(GTK_BOX(root), searchBar);
    auto names = gtk_string_list_new(nullptr);
    for (const auto& name : result.columns) gtk_string_list_append(names, name.c_str());
    auto columns = gtk_drop_down_new(G_LIST_MODEL(names), nullptr);
    gtk_accessible_update_property(GTK_ACCESSIBLE(columns), GTK_ACCESSIBLE_PROPERTY_LABEL, "Result column", -1);
    auto filter = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(filter), "Filter column");
    gtk_widget_set_tooltip_text(filter, "Use = for an exact match, or @NULL for SQL NULL.");
    gtk_widget_set_hexpand(filter, true);
    auto ascending = gtk_button_new_from_icon_name("view-sort-ascending-symbolic");
    auto descending = gtk_button_new_from_icon_name("view-sort-descending-symbolic");
    auto original = gtk_button_new_with_label("Original order");
    gtk_widget_set_tooltip_text(ascending, "Sort ascending");
    gtk_widget_set_tooltip_text(descending, "Sort descending");
    gtk_accessible_update_property(GTK_ACCESSIBLE(ascending), GTK_ACCESSIBLE_PROPERTY_LABEL, "Sort ascending", -1);
    gtk_accessible_update_property(GTK_ACCESSIBLE(descending), GTK_ACCESSIBLE_PROPERTY_LABEL, "Sort descending", -1);
    auto columnBar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    for (auto item : {columns, filter, original, ascending, descending}) gtk_box_append(GTK_BOX(columnBar), item);
    gtk_box_append(GTK_BOX(root), columnBar);
    gtk_box_append(GTK_BOX(root), scroll);
    struct Controls {
        Model* model;
        GtkWidget *search, *columns, *filter;
        bool changing = false;
        void showFilter() {
            changing = true;
            const auto column = gtk_drop_down_get_selected(GTK_DROP_DOWN(columns));
            const auto found = model->options.filters.find(column);
            gtk_editable_set_text(GTK_EDITABLE(filter), found == model->options.filters.end() ? "" : found->second.c_str());
            changing = false;
        }
    };
    auto controls = new Controls{model, search, columns, filter};
    g_object_set_data_full(G_OBJECT(root), "relational-grid-controls", controls,
        +[](gpointer data) { delete static_cast<Controls*>(data); });
    const GActionEntry filterCell = {"filter", +[](GSimpleAction*, GVariant* target, gpointer data) {
        auto controls = static_cast<Controls*>(data);
        const auto& result = controls->model->result;
        guint64 row, column;
        g_variant_get(target, "(tt)", &row, &column);
        if (row >= result.rows.size() || column >= result.rows[row].size()) return;
        controls->model->options.filters[column] = result.isNull(row, column) ? "@NULL" : "=" + result.rows[row][column];
        gtk_drop_down_set_selected(GTK_DROP_DOWN(controls->columns), static_cast<guint>(column));
        controls->showFilter();
        controls->model->refresh();
    }, "(tt)"};
    g_action_map_add_action_entries(G_ACTION_MAP(actions.get()), &filterCell, 1, controls);
    g_signal_connect(search, "changed", G_CALLBACK(+[](GtkEditable* entry, gpointer data) {
        auto controls = static_cast<Controls*>(data);
        if (controls->changing) return;
        controls->model->options.search = gtk_editable_get_text(entry);
        controls->model->refresh();
    }), controls);
    g_signal_connect(filter, "changed", G_CALLBACK(+[](GtkEditable* entry, gpointer data) {
        auto controls = static_cast<Controls*>(data);
        if (controls->changing) return;
        const auto column = gtk_drop_down_get_selected(GTK_DROP_DOWN(controls->columns));
        const auto value = gtk_editable_get_text(entry);
        if (*value) controls->model->options.filters[column] = value;
        else controls->model->options.filters.erase(column);
        controls->model->refresh();
    }), controls);
    g_signal_connect(columns, "notify::selected", G_CALLBACK(+[](GObject*, GParamSpec*, gpointer data) {
        static_cast<Controls*>(data)->showFilter();
    }), controls);
    const auto sort = +[](GtkButton* button, gpointer data) {
        auto controls = static_cast<Controls*>(data);
        controls->model->options.sort = ResultGridOptions::Sort{
            gtk_drop_down_get_selected(GTK_DROP_DOWN(controls->columns)),
            g_object_get_data(G_OBJECT(button), "descending") != nullptr};
        controls->model->refresh();
    };
    g_object_set_data(G_OBJECT(descending), "descending", GINT_TO_POINTER(1));
    g_signal_connect(ascending, "clicked", G_CALLBACK(sort), controls);
    g_signal_connect(descending, "clicked", G_CALLBACK(sort), controls);
    g_signal_connect(original, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
        auto controls = static_cast<Controls*>(data);
        controls->model->options.sort.reset();
        controls->model->refresh();
    }), controls);
    g_signal_connect(reset, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
        auto controls = static_cast<Controls*>(data);
        controls->model->options.search.clear();
        controls->model->options.filters.clear();
        controls->model->options.sort.reset();
        controls->changing = true;
        gtk_editable_set_text(GTK_EDITABLE(controls->search), "");
        controls->showFilter();
        controls->model->refresh();
    }), controls);
    controls->showFilter();
    model->refresh();
    return root;
}

// The rows checked in a grid made by relationalGrid with options, as indexes into its result's rows.
inline std::vector<size_t> relationalGridSelection(GtkWidget* grid) {
    if (!grid) return {};
    const auto selected = static_cast<std::function<std::vector<size_t>()>*>(g_object_get_data(G_OBJECT(grid), "relational-grid-selection"));
    return selected ? (*selected)() : std::vector<size_t>{};
}

// Checks or clears one row (by its position in the grid) in a grid made by relationalGrid with options.
inline bool relationalGridSelect(GtkWidget* grid, guint position, bool selected) {
    auto model = grid ? static_cast<void*>(g_object_get_data(G_OBJECT(grid), "relational-grid")) : nullptr;
    if (!model) return false;
    GtkWidget* view = nullptr;
    for (auto child = gtk_widget_get_last_child(grid); child && !view; child = gtk_widget_get_prev_sibling(child))
        if (GTK_IS_SCROLLED_WINDOW(child)) view = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(child));
    if (!view || !GTK_IS_COLUMN_VIEW(view)) return false;
    auto selection = gtk_column_view_get_model(GTK_COLUMN_VIEW(view));
    return selected ? gtk_selection_model_select_item(selection, position, false) : gtk_selection_model_unselect_item(selection, position);
}
