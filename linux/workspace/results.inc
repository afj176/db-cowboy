// Members of struct Workspace (main.cpp). Included inside the struct body; not compiled on its own.
    void show(Result result, std::optional<Relation> browsed = std::nullopt, std::optional<Relation> inspected = std::nullopt) {
        gtk_widget_set_visible(planHost, false);
        while (auto child = gtk_widget_get_first_child(planHost))
            gtk_box_remove(GTK_BOX(planHost), child);
        gtk_widget_set_visible(rowPreview, true);
        displayedQueryEditor = nullptr;
        const bool resetOptions = displayed.columns != result.columns;
        displayed = std::move(result);
        gtk_widget_set_visible(resultPicker, false);
        gtk_widget_set_visible(closePlan, false);
        inspectedRelation = inspected ? std::move(inspected) : browsed;
        resultRelation = std::move(browsed);
        selectedRow = noRow;
        checkedRows.clear();
        if (resetOptions) {
            gridOptions = {};
            resultColumnWidths.clear();
            gtk_editable_set_text(GTK_EDITABLE(gridSearch), "");
        }
        renderResult();
        auto message = displayed.columns.empty() ? std::string("Statement completed")
            : std::to_string(displayed.rows.size()) + (displayed.truncated ? "+ rows · preview limited" : " rows");
        gtk_label_set_text(GTK_LABEL(status), (message + "  ·  Read-only").c_str());
    }

    int defaultResultColumnWidth(size_t column) const {
        return std::clamp(static_cast<int>(g_utf8_strlen(displayed.columns[column].c_str(), -1)) * 8 + 70, 140, 260);
    }

    int resultColumnWidth(size_t column) const {
        if (auto width = resultColumnWidths.find(column); width != resultColumnWidths.end()) return width->second;
        return defaultResultColumnWidth(column);
    }

    void resizeResultColumn(size_t column, GtkWidget* columnHeader, int width) {
        resultColumnWidths[column] = std::clamp(width, 80, 800);
        gtk_widget_set_size_request(columnHeader, resultColumnWidths[column], -1);
    }

    GtkWidget* resultHeader(size_t column) {
        auto filter = gridOptions.filters.find(column);
        bool sorted = gridOptions.sort && gridOptions.sort->column == column;
        auto heading = displayed.columns[column];
        if (sorted) heading += gridOptions.sort->descending ? " ↓" : " ↑";
        if (filter != gridOptions.filters.end()) heading += " •";
        auto strip = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
        gtk_widget_add_css_class(strip, "column-heading");
        gtk_widget_set_size_request(strip, resultColumnWidth(column), -1);
        auto header = gtk_menu_button_new();
        // The column name over its type (and PK), as the Trail Map design · Grid.
        auto lines = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
        auto title = label(heading);
        gtk_widget_add_css_class(title, "column-name");
        gtk_label_set_ellipsize(GTK_LABEL(title), PANGO_ELLIPSIZE_END);
        gtk_label_set_max_width_chars(GTK_LABEL(title), 0);
        gtk_box_append(GTK_BOX(lines), title);
        auto type = column < displayed.columnTypes.size() ? displayed.columnTypes[column] : std::string{};
        if (std::ranges::find(displayed.primaryKey, displayed.columns[column]) != displayed.primaryKey.end())
            type += type.empty() ? "PK" : " · PK";
        auto typeLine = label(type.empty() ? " " : type);
        gtk_widget_add_css_class(typeLine, "column-type");
        gtk_label_set_ellipsize(GTK_LABEL(typeLine), PANGO_ELLIPSIZE_END);
        gtk_label_set_max_width_chars(GTK_LABEL(typeLine), 0);
        gtk_box_append(GTK_BOX(lines), typeLine);
        gtk_menu_button_set_child(GTK_MENU_BUTTON(header), lines);
        gtk_widget_set_hexpand(header, true);
        gtk_widget_set_valign(header, GTK_ALIGN_CENTER);
        gtk_widget_add_css_class(header, "flat");
        gtk_widget_set_tooltip_text(header, "Sort or filter this column");
        gtk_box_append(GTK_BOX(strip), header);
        auto grip = gtk_separator_new(GTK_ORIENTATION_VERTICAL);
        gtk_widget_set_size_request(grip, 9, -1);
        gtk_widget_set_focusable(grip, true);
        gtk_widget_set_cursor_from_name(grip, "col-resize");
        gtk_widget_set_tooltip_text(grip, "Drag to resize, or use the arrow keys when focused");
        const auto accessibleName = "Resize column " + displayed.columns[column];
        gtk_accessible_update_property(GTK_ACCESSIBLE(grip), GTK_ACCESSIBLE_PROPERTY_LABEL, accessibleName.c_str(), -1);
        gtk_box_append(GTK_BOX(strip), grip);
        struct Resize { Workspace* workspace; GtkWidget* header; GtkWidget* grip; size_t column; int start = 0; };
        auto resize = new Resize{this, strip, grip, column};
        g_object_set_data_full(G_OBJECT(grip), "column-resize", resize, +[](gpointer data) { delete static_cast<Resize*>(data); });
        auto drag = gtk_gesture_drag_new();
        gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(drag), GDK_BUTTON_PRIMARY);
        gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(drag), GTK_PHASE_CAPTURE);
        g_signal_connect(drag, "drag-begin", G_CALLBACK(+[](GtkGestureDrag* drag, double x, double, gpointer data) {
            auto resize = static_cast<Resize*>(data);
            resize->start = 0;
            const auto edge = gtk_widget_get_width(resize->header) - gtk_widget_get_width(resize->grip);
            if (x < edge) {
                gtk_gesture_set_state(GTK_GESTURE(drag), GTK_EVENT_SEQUENCE_DENIED);
                return;
            }
            gtk_gesture_set_state(GTK_GESTURE(drag), GTK_EVENT_SEQUENCE_CLAIMED);
            resize->start = resize->workspace->resultColumnWidth(resize->column);
        }), resize);
        g_signal_connect(drag, "drag-update", G_CALLBACK(+[](GtkGestureDrag*, double x, double, gpointer data) {
            auto resize = static_cast<Resize*>(data);
            if (resize->start == 0) return;
            resize->workspace->resizeResultColumn(resize->column, resize->header, resize->start + std::lround(x));
        }), resize);
        gtk_widget_add_controller(strip, GTK_EVENT_CONTROLLER(drag));
        auto keys = gtk_event_controller_key_new();
        g_signal_connect(keys, "key-pressed", G_CALLBACK(+[](GtkEventControllerKey*, guint key, guint, GdkModifierType, gpointer data) -> gboolean {
            if (key != GDK_KEY_Left && key != GDK_KEY_Right) return false;
            auto resize = static_cast<Resize*>(data);
            const auto width = resize->workspace->resultColumnWidth(resize->column);
            resize->workspace->resizeResultColumn(resize->column, resize->header, width + (key == GDK_KEY_Left ? -16 : 16));
            return true;
        }), resize);
        gtk_widget_add_controller(grip, keys);

        auto popover = gtk_popover_new();
        auto actions = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        pad(actions, 8);
        gtk_popover_set_child(GTK_POPOVER(popover), actions);
        gtk_menu_button_set_popover(GTK_MENU_BUTTON(header), popover);
        auto columnFilter = gtk_entry_new();
        gtk_entry_set_placeholder_text(GTK_ENTRY(columnFilter), "Contains, =exact, or @NULL");
        gtk_accessible_update_property(GTK_ACCESSIBLE(columnFilter), GTK_ACCESSIBLE_PROPERTY_LABEL,
                                       "Column filter", -1);
        if (filter != gridOptions.filters.end()) gtk_editable_set_text(GTK_EDITABLE(columnFilter), filter->second.c_str());
        struct Action { Workspace* workspace; GtkWidget* entry; size_t column; };
        auto action = new Action{this, columnFilter, column};
        g_object_set_data_full(G_OBJECT(actions), "column-actions", action, +[](gpointer data) {
            delete static_cast<Action*>(data);
        });
        for (int mode = 0; mode < (sorted ? 3 : 2); ++mode) {
            constexpr std::array names{"Sort ascending", "Sort descending", "Clear sort"};
            auto button = gtk_button_new_with_label(names[mode]);
            g_object_set_data(G_OBJECT(button), "sort-mode", GINT_TO_POINTER(mode));
            g_signal_connect(button, "clicked", G_CALLBACK((+[](GtkButton* button, gpointer data) {
                const auto action = *static_cast<Action*>(data);
                const auto mode = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "sort-mode"));
                if (mode == 2) action.workspace->gridOptions.sort.reset();
                else action.workspace->gridOptions.sort = ResultGridOptions::Sort{action.column, mode == 1};
                action.workspace->renderResult();
            })), action);
            gtk_box_append(GTK_BOX(actions), button);
        }
        gtk_box_append(GTK_BOX(actions), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
        gtk_box_append(GTK_BOX(actions), columnFilter);
        auto apply = gtk_button_new_with_label("Apply filter");
        gtk_box_append(GTK_BOX(actions), apply);
        actionButton(actions, "Reset width", [this, column, strip] {
            resultColumnWidths.erase(column);
            gtk_widget_set_size_request(strip, defaultResultColumnWidth(column), -1);
        });
        auto applyFilter = +[](GtkWidget*, gpointer data) {
            const auto action = *static_cast<Action*>(data);
            std::string value = gtk_editable_get_text(GTK_EDITABLE(action.entry));
            if (value.empty()) action.workspace->gridOptions.filters.erase(action.column);
            else action.workspace->gridOptions.filters[action.column] = std::move(value);
            action.workspace->renderResult();
        };
        g_signal_connect(apply, "clicked", G_CALLBACK(applyFilter), action);
        g_signal_connect(columnFilter, "activate", G_CALLBACK(applyFilter), action);
        return strip;
    }

    // Grid (the Trail Map design · Grid): white, a header with the column name over its type, 40px rows with hairlines and the
    // selected row marked by a soft fill and a teal bar.
    void renderResult() {
        closeCellMenu();
        visibleResultRows = gridOptions.visibleRows(displayed);
        if (std::find(visibleResultRows.begin(), visibleResultRows.end(), selectedRow) == visibleResultRows.end())
            selectedRow = noRow;
        const std::set<size_t> visible(visibleResultRows.begin(), visibleResultRows.end());
        std::erase_if(checkedRows, [&](size_t row) { return !visible.contains(row); });
        auto count = visibleResultRows.size() == displayed.rows.size() ?
            std::to_string(displayed.rows.size()) + (displayed.rows.size() == 1 ? " row" : " rows") :
            std::to_string(visibleResultRows.size()) + " of " + std::to_string(displayed.rows.size()) + " loaded rows";
        gtk_label_set_text(GTK_LABEL(gridSummary), count.c_str());
        gtk_label_set_text(GTK_LABEL(resultSummary), displayed.columns.empty() ? "" :
            (std::to_string(displayed.rows.size()) + (displayed.truncated ? "+" : "") + (displayed.rows.size() == 1 ? " row" : " rows")).c_str());
        const auto& data = displayed;
        auto grid = gtk_grid_new();
        gtk_widget_set_halign(grid, GTK_ALIGN_FILL);
        gtk_widget_add_css_class(grid, "result");
        if (!data.columns.empty()) {
            auto gutter = label("");
            gtk_widget_add_css_class(gutter, "result-gutter");
            gtk_widget_add_css_class(gutter, "heading");
            gtk_grid_attach(GTK_GRID(grid), gutter, 0, 0, resultGridFirstDataColumn, 1);
            gtk_accessible_update_property(GTK_ACCESSIBLE(gutter), GTK_ACCESSIBLE_PROPERTY_LABEL, "Select", -1);
        }
        for (size_t column = 0; column < data.columns.size(); ++column) {
            auto header = resultHeader(column);
            gtk_grid_attach(GTK_GRID(grid), header, static_cast<int>(column) + resultGridFirstDataColumn, 0, 1, 1);
        }
        // The last column takes the remaining width so the header band and row lines reach the edge.
        if (!data.columns.empty()) {
            auto filler = label("");
            gtk_widget_add_css_class(filler, "column-heading");
            gtk_widget_set_hexpand(filler, true);
            gtk_grid_attach(GTK_GRID(grid), filler, static_cast<int>(data.columns.size()) + resultGridFirstDataColumn, 0, 1, 1);
        }
        if (visibleResultRows.empty() && !data.rows.empty())
            gtk_grid_attach(GTK_GRID(grid), label("No loaded rows match these filters."), 0, 1,
                            static_cast<int>(data.columns.size()) + resultGridFirstDataColumn, 1);
        for (size_t index = 0; index < visibleResultRows.size(); ++index) {
            const auto row = visibleResultRows[index];
            const auto line = static_cast<int>(index + 1);
            auto check = gtk_check_button_new();
            auto description = "Select row " + std::to_string(row + 1);
            gtk_accessible_update_property(GTK_ACCESSIBLE(check), GTK_ACCESSIBLE_PROPERTY_LABEL, description.c_str(), -1);
            gtk_widget_set_tooltip_text(check, description.c_str());
            gtk_check_button_set_active(GTK_CHECK_BUTTON(check), checkedRows.contains(row));
            g_object_set_data(G_OBJECT(check), "row", GUINT_TO_POINTER(row));
            g_signal_connect(check, "toggled", G_CALLBACK(+[](GtkCheckButton* button, gpointer data) {
                auto self = static_cast<Workspace*>(data);
                const auto row = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(button), "row"));
                if (gtk_check_button_get_active(button)) self->checkedRows.insert(row);
                else self->checkedRows.erase(row);
                self->updateControls();
            }), this);
            gtk_widget_add_css_class(check, "result-gutter");
            g_object_set_data(G_OBJECT(check), "result-row", GUINT_TO_POINTER(row + 1));
            gtk_grid_attach(GTK_GRID(grid), check, 0, line, 1, 1);
            auto select = gtk_button_new_with_label(std::to_string(row + 1).c_str());
            gtk_widget_set_valign(select, GTK_ALIGN_CENTER);
            gtk_widget_set_tooltip_text(select, "Inspect this row");
            g_object_set_data(G_OBJECT(select), "row", GUINT_TO_POINTER(row));
            g_signal_connect(select, "clicked", G_CALLBACK(+[](GtkButton* button, gpointer context) {
                auto self = static_cast<Workspace*>(context);
                self->selectedRow = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(button), "row"));
                self->markSelectedRow();
                self->showInspector(self->selectedRow);
                self->updateControls();
            }), this);
            auto selectCell = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
            gtk_widget_add_css_class(selectCell, "result-gutter");
            g_object_set_data(G_OBJECT(selectCell), "result-row", GUINT_TO_POINTER(row + 1));
            gtk_box_append(GTK_BOX(selectCell), select);
            gtk_grid_attach(GTK_GRID(grid), selectCell, resultGridFirstDataColumn - 1, line, 1, 1);
            for (size_t column = 0; column < data.rows[row].size(); ++column) {
                const auto empty = data.isNull(row, column);
                auto cell = label(empty ? "∅" : data.rows[row][column]);
                gtk_widget_add_css_class(cell, "result-cell");
                if (empty) gtk_widget_add_css_class(cell, "dim-label");
                const auto type = column < data.columnTypes.size() ? data.columnTypes[column] : std::string{};
                if (type.starts_with("int") || type == "numeric" || type.starts_with("float") || type == "uuid" ||
                    type.starts_with("date") || type.starts_with("time") || type == "oid")
                    gtk_widget_add_css_class(cell, "mono");
                gtk_label_set_ellipsize(GTK_LABEL(cell), PANGO_ELLIPSIZE_END);
                gtk_label_set_max_width_chars(GTK_LABEL(cell), 0);
                gtk_label_set_selectable(GTK_LABEL(cell), true);
                g_object_set_data(G_OBJECT(cell), "result-cell-row", GUINT_TO_POINTER(row + 1));
                g_object_set_data(G_OBJECT(cell), "result-cell-column", GUINT_TO_POINTER(column + 1));
                gtk_widget_set_tooltip_text(cell, empty ? "SQL NULL" : data.rows[row][column].c_str());
                gtk_grid_attach(GTK_GRID(grid), cell, static_cast<int>(column) + resultGridFirstDataColumn, line, 1, 1);
            }
            auto filler = label("");
            gtk_widget_add_css_class(filler, "result-cell");
            g_object_set_data(G_OBJECT(filler), "result-row", GUINT_TO_POINTER(row + 1));
            gtk_grid_attach(GTK_GRID(grid), filler, static_cast<int>(data.columns.size()) + resultGridFirstDataColumn, line, 1, 1);
        }
        auto cellClicks = gtk_gesture_click_new();
        gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(cellClicks), 0);
        gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(cellClicks), GTK_PHASE_CAPTURE);
        g_signal_connect(cellClicks, "pressed", G_CALLBACK(+[](GtkGestureClick* click, int count, double x, double y, gpointer data) {
            auto self = static_cast<Workspace*>(data);
            if (self->busy) return;
            const auto button = gtk_gesture_single_get_current_button(GTK_GESTURE_SINGLE(click));
            auto grid = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(click));
            auto cell = gtk_widget_pick(grid, x, y, GTK_PICK_DEFAULT);
            while (cell && cell != grid && !g_object_get_data(G_OBJECT(cell), "result-cell-row"))
                cell = gtk_widget_get_parent(cell);
            if (!cell || cell == grid) return;
            const auto row = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(cell), "result-cell-row")) - 1;
            const auto column = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(cell), "result-cell-column")) - 1;
            // A single click on a cell selects its row for the inspector.
            if (button == GDK_BUTTON_PRIMARY && count == 1) {
                if (self->selectedRow != row) {
                    self->selectedRow = row;
                    self->markSelectedRow();
                    self->showInspector(row);
                    self->updateControls();
                }
                return;
            }
            if (button != GDK_BUTTON_SECONDARY && !(button == GDK_BUTTON_PRIMARY && count == 2)) return;
            gtk_gesture_set_state(GTK_GESTURE(click), GTK_EVENT_SEQUENCE_CLAIMED);
            if (button == GDK_BUTTON_PRIMARY) self->inspectResultCell(row, column);
            else {
                graphene_point_t nearCell;
                graphene_point_t target;
                graphene_point_init(&nearCell, x, y);
                if (gtk_widget_compute_point(grid, self->output, &nearCell, &target))
                    self->showCellMenu(row, column, target.x, target.y);
            }
        }), this);
        gtk_widget_add_controller(grid, GTK_EVENT_CONTROLLER(cellClicks));
        if (auto previous = gtk_widget_get_first_child(output))
            gtk_box_remove(GTK_BOX(output), previous);
        gtk_box_append(GTK_BOX(output), scroller(grid));
        if (data.columns.empty()) {
            auto empty = label(uri.empty() ? "Connect to run SQL and browse tables." : "Run a statement to see its result here.");
            gtk_widget_add_css_class(empty, "output-empty");
            gtk_label_set_xalign(GTK_LABEL(empty), 0.5);
            gtk_grid_attach(GTK_GRID(grid), empty, 0, 0, 1, 1);
            gtk_widget_set_hexpand(empty, true);
        }
        markSelectedRow();
        showInspector(selectedRow);
        if (chartArea) {
            // Until a chart type is picked, the picker shows the automatic choice for this result.
            if (g_object_get_data(G_OBJECT(chartKind), "automatic") && !displayed.columns.empty()) {
                updatingResults = true;
                gtk_drop_down_set_selected(GTK_DROP_DOWN(chartKind), static_cast<guint>(inlineChart().first));
                updatingResults = false;
            }
            gtk_widget_queue_draw(chartArea);
        }
        updateControls();
    }

    void markSelectedRow() {
        auto scroll = gtk_widget_get_first_child(output);
        if (!scroll) return;
        auto viewport = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(scroll));
        auto grid = GTK_IS_VIEWPORT(viewport) ? gtk_viewport_get_child(GTK_VIEWPORT(viewport)) : viewport;
        if (!grid) return;
        for (auto child = gtk_widget_get_first_child(grid); child; child = gtk_widget_get_next_sibling(child)) {
            auto marker = g_object_get_data(G_OBJECT(child), "result-cell-row");
            if (!marker) marker = g_object_get_data(G_OBJECT(child), "result-row");
            if (marker && GPOINTER_TO_UINT(marker) - 1 == selectedRow) gtk_widget_add_css_class(child, "selected-row");
            else gtk_widget_remove_css_class(child, "selected-row");
        }
    }
    void closeCellMenu() {
        auto menu = std::exchange(cellMenu, nullptr);
        if (!menu) return;
        gtk_popover_popdown(GTK_POPOVER(menu));
        gtk_widget_unparent(menu);
    }

    void showCellMenu(size_t row, size_t column, int x, int y) {
        closeCellMenu();
        cellMenu = gtk_popover_new();
        gtk_widget_set_parent(cellMenu, output);
        GdkRectangle anchor{x, y, 1, 1};
        gtk_popover_set_pointing_to(GTK_POPOVER(cellMenu), &anchor);
        auto actions = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
        gtk_popover_set_child(GTK_POPOVER(cellMenu), actions);
        g_signal_connect(cellMenu, "closed", G_CALLBACK(+[](GtkPopover* menu, gpointer data) {
            auto self = static_cast<Workspace*>(data);
            if (self->cellMenu != GTK_WIDGET(menu)) return;
            self->cellMenu = nullptr;
            gtk_widget_unparent(GTK_WIDGET(menu));
        }), this);
        actionButton(actions, "Inspect cell", [this, row, column] {
            closeCellMenu();
            inspectResultCell(row, column);
        });
        actionButton(actions, "Copy cell", [this, row, column] {
            closeCellMenu();
            copyResultCell(displayed.isNull(row, column) ? "NULL" : displayed.rows[row][column]);
        });
        actionButton(actions, "Filter to this value", [this, row, column] {
            closeCellMenu();
            gridOptions.filters[column] = displayed.isNull(row, column) ? "@NULL" : "=" + displayed.rows[row][column];
            renderResult();
        });
        if (resultRelation) actionButton(actions, "Follow foreign key…", [this, row, column] {
            closeCellMenu();
            openReferences(row, displayed.columns[column]);
        });
        gtk_popover_popup(GTK_POPOVER(cellMenu));
    }

    void copyResultCell(const std::string& value) {
        gdk_clipboard_set_text(gtk_widget_get_clipboard(window), value.c_str());
        gtk_label_set_text(GTK_LABEL(status), "Cell value copied.");
    }

    GtkWidget* inspectResultCell(size_t row, size_t column) {
        if (row >= displayed.rows.size() || column >= displayed.rows[row].size()) return nullptr;
        return presentCellInspector(GTK_WINDOW(window), displayed.columns[column],
            displayed.isNull(row, column) ? std::nullopt : std::optional{displayed.rows[row][column]},
            [this](const std::string& raw) { copyResultCell(raw); });
    }

    // Inspector for the PostgreSQL workbench: the selected row's facts, else the database's.
    void showInspector(size_t row) {
        while (auto child = gtk_widget_get_first_child(inspector))
            gtk_box_remove(GTK_BOX(inspector), child);
        if (row >= displayed.rows.size()) {
            gtk_stack_set_visible_child_name(GTK_STACK(pgInspectorStack), "database");
            return;
        }
        gtk_stack_set_visible_child_name(GTK_STACK(pgInspectorStack), "row");
        gtk_box_append(GTK_BOX(inspector), caps("Row"));
        std::string heading = "Row " + std::to_string(row + 1);
        if (resultRelation && !displayed.rows[row].empty() && !displayed.isNull(row, 0)) {
            auto noun = resultRelation->name;
            if (noun.size() > 3 && noun.back() == 's' && noun[noun.size() - 2] != 's') noun.pop_back();
            if (!noun.empty()) noun[0] = g_ascii_toupper(noun[0]);
            heading = noun + " " + displayed.rows[row].front();
        }
        auto title = label(heading);
        gtk_widget_add_css_class(title, "inspector-title");
        gtk_label_set_wrap(GTK_LABEL(title), true);
        gtk_label_set_wrap_mode(GTK_LABEL(title), PANGO_WRAP_WORD_CHAR);
        gtk_box_append(GTK_BOX(inspector), title);
        auto subtitle = label("Selected from " + std::to_string(displayed.rows.size()) + (displayed.rows.size() == 1 ? " row" : " rows") +
            (writeEnabled() ? " · Row changes require review" : ""));
        gtk_widget_add_css_class(subtitle, "inspector-subtitle");
        gtk_box_append(GTK_BOX(inspector), subtitle);
        for (size_t column = 0; column < displayed.columns.size(); ++column) {
            const auto type = column < displayed.columnTypes.size() ? displayed.columnTypes[column] : std::string{};
            const bool mono = type.starts_with("int") || type == "numeric" || type.starts_with("float") ||
                type.starts_with("date") || type.starts_with("time") || type == "uuid";
            gtk_box_append(GTK_BOX(inspector), fact(displayed.columns[column] + (type.empty() ? "" : " · " + type),
                displayed.isNull(row, column) ? "SQL NULL" : displayed.rows[row][column], mono));
        }
        auto actions = gtk_flow_box_new();
        gtk_widget_add_css_class(actions, "inspector-actions");
        gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(actions), GTK_SELECTION_NONE);
        gtk_flow_box_set_column_spacing(GTK_FLOW_BOX(actions), 8);
        gtk_flow_box_set_row_spacing(GTK_FLOW_BOX(actions), 8);
        gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(actions), 2);
        auto add = [&](const char* title, std::function<void()> action) {
            auto holder = hbox(0);
            auto button = actionButton(holder, title, std::move(action));
            gtk_widget_add_css_class(button, "tool");
            gtk_widget_set_sensitive(button, !busy);
            gtk_flow_box_append(GTK_FLOW_BOX(actions), holder);
            gtk_widget_set_focusable(gtk_widget_get_parent(holder), false);
        };
        add("Copy as JSON", [this] { copySelectedRow(); });
        if (resultRelation) add("Open reference…", [this] { openReferences(); });
        gtk_box_append(GTK_BOX(inspector), actions);
    }

    RelationSection selectedTableSection() const {
        if (selection >= 0 && lastRelation) {
            const auto& relation = relations.at(static_cast<size_t>(selection));
            if (relation.schema == lastRelation->schema && relation.name == lastRelation->name)
                return lastRelation->section;
        }
        return RelationSection::rows;
    }

    bool canRefreshTableView() const {
        return !busy && !uri.empty() && selection >= 0 &&
            (selectedTableSection() != RelationSection::rows || pending.empty());
    }

    void refreshTableView() {
        if (!canRefreshTableView()) return;
        switchHome(false);
        inspect(selectedTableSection());
    }

    void inspect(RelationSection page, std::optional<size_t> requestedPage = {}) {
        if (busy || selection < 0) return;
        auto relation = relations.at(static_cast<size_t>(selection));
        const bool browsing = page == RelationSection::rows;
        const auto index = requestedPage.value_or(resultRelation == relation ? tablePage : 0);
        execute(uri, [relation, page, browsing, index](Database& db) {
            return browsing ? db.browse(relation, index) : db.inspect(relation, page);
        }, [this, relation, page, browsing, index](Result result) {
            if (browsing) tablePage = index;
            selectSegment(relationSwitch, static_cast<guint>(page));
            show(std::move(result), browsing ? std::optional(relation) : std::nullopt, relation);
            const auto count = displayed.rows.size();
            const auto meta = browsing ? std::to_string(count) + (displayed.truncated ? "+" : "") + (count == 1 ? " row" : " rows") +
                (index > 0 ? " · page " + std::to_string(index + 1) : "") :
                std::string(relationTitles[static_cast<int>(page)]) + " · " + std::to_string(count);
            rememberTableTab(Database::connectionFields(sourceUri).database + " / " + relation.schema, relation.name,
                relationKind(relation), meta);
            if (browsing) {
                auto text = "Page " + std::to_string(index + 1) + " · " + std::to_string(displayed.rows.size()) +
                    " rows · " + (relation.keyed ? "primary-key order" : "page order can vary");
                gtk_label_set_text(GTK_LABEL(pageSummary), text.c_str());
                gtk_label_set_text(GTK_LABEL(status), sessionModeText());
            }
            auto bookmark = RelationBookmark{relation.schema, relation.name, page};
            if (lastRelation != bookmark || lastOutput != WorkspaceOutput::table) {
                lastOutput = WorkspaceOutput::table;
                lastRelation = std::move(bookmark);
                if (!activeProfile.empty()) queueSave();
            }
        }, std::nullopt, std::make_shared<SQLCancellation>(SQLCancellation::Kind::read));
    }
