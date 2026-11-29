// Members of struct Workspace (main.cpp). Included inside the struct body; not compiled on its own.
    static const char* extensionActionName(ExtensionAction action) {
        if (action == ExtensionAction::install) return "Install";
        if (action == ExtensionAction::update) return "Update";
        return "Remove";
    }

    struct ExtensionPanel {
        Workspace* owner;
        GtkWidget *window, *picker, *details, *editable, *search, *category, *filter, *docs, *summary, *notice, *reload;
        std::vector<ExtensionInfo> items;
        std::vector<ExtensionGuide::Row> guide;
        std::vector<size_t> matches;
        bool online = false;
        bool loading = false;
        std::array<GtkWidget*, 3> actions{};
        GtkWidget* insight{};
        GtkWidget* footprint{};
        static constexpr std::array<ExtensionAction, 3> verbs = {
            ExtensionAction::install, ExtensionAction::update, ExtensionAction::remove};

        const ExtensionGuide::Row* chosen() const {
            size_t index = gtk_drop_down_get_selected(GTK_DROP_DOWN(picker));
            return index < matches.size() ? &guide[matches[index]] : nullptr;
        }
        const ExtensionInfo* selected() const { const auto row = chosen(); return row ? &row->server : nullptr; }

        ExtensionGuide::Status filterStatus() const {
            const auto index = gtk_drop_down_get_selected(GTK_DROP_DOWN(filter));
            if (index == GTK_INVALID_LIST_POSITION) return ExtensionGuide::Status::all;
            return !online && index == 1 ? ExtensionGuide::Status::visual :
                static_cast<ExtensionGuide::Status>(std::min(index, 4u));
        }

        void refresh() {
            const auto* row = chosen();
            const auto* item = selected();
            std::string detail = "No extensions match these filters.";
            if (row) {
                detail = row->title() + "\n" + item->name + " · " + row->category() + "\n\n" + row->summary();
                if (row->guide && row->guide->preload) detail += "\nRequires server preload";
                if (online) detail += "\n\nInstalled " + (item->installed.empty() ? "—" : item->installed) +
                    "  ·  Available " + (item->available.empty() ? "—" : item->available);
                if (!item->schema.empty()) detail += "\nSchema " + item->schema;
                if (!item->requiresExtensions.empty()) {
                    detail += "\nDependencies";
                    for (const auto& extension : item->requiresExtensions) detail += " · " + extension;
                }
            }
            gtk_label_set_text(GTK_LABEL(details), detail.c_str());
            const bool hasDocs = row && row->guide && !row->guide->docs.empty();
            if (hasDocs) gtk_link_button_set_uri(GTK_LINK_BUTTON(docs), row->guide->docs.c_str());
            gtk_widget_set_visible(docs, hasDocs);
            bool allowed = online && !loading && owner->pending.empty() && gtk_check_button_get_active(GTK_CHECK_BUTTON(editable));
            gtk_widget_set_visible(editable, online);
            gtk_widget_set_sensitive(editable, !loading && owner->pending.empty());
            gtk_widget_set_sensitive(reload, !loading && !owner->uri.empty());
            gtk_widget_set_visible(insight, false);
            gtk_widget_set_visible(footprint, online && row && row->installed());
            gtk_widget_set_sensitive(footprint, !loading && !owner->busy);
            if (online && item && !item->installed.empty()) {
                const bool vector = item->name == "vector" || item->name == "vectorscale";
                auto page = ExtensionInsight::page(item->name);
                if (vector || page) {
                    gtk_button_set_label(GTK_BUTTON(insight), ("Open " + (vector ? std::string("Vector Lab") : page->title)).c_str());
                    gtk_widget_set_visible(insight, true);
                }
            }
            for (size_t i = 0; i < verbs.size(); ++i) {
                gtk_widget_set_visible(actions[i], online);
                gtk_widget_set_sensitive(actions[i], item && allowed &&
                    Database::extensionPlan(verbs[i], item->name, items).has_value());
            }
        }

        void applyFilters(const std::string& preserve = {}) {
            const auto previous = preserve.empty() && selected() ? selected()->name : preserve;
            std::unique_ptr<char, decltype(&g_free)> query(g_strdup(gtk_editable_get_text(GTK_EDITABLE(search))), g_free);
            g_strstrip(query.get());
            std::unique_ptr<char, decltype(&g_free)> folded(g_utf8_casefold(query.get(), -1), g_free);
            const auto state = filterStatus();
            auto categoryItem = gtk_drop_down_get_selected_item(GTK_DROP_DOWN(category));
            const std::string chosenCategory = categoryItem && gtk_drop_down_get_selected(GTK_DROP_DOWN(category)) != 0 ?
                gtk_string_object_get_string(GTK_STRING_OBJECT(categoryItem)) : "";
            auto strings = gtk_string_list_new(nullptr);
            matches.clear();
            guint selectedIndex = 0;
            for (size_t index = 0; index < guide.size(); ++index) {
                const auto& row = guide[index];
                if (!ExtensionGuide::matches(row, folded.get(), chosenCategory, state, online)) continue;
                if (row.server.name == previous) selectedIndex = matches.size();
                matches.push_back(index);
                const auto text = row.title() + " · " + row.label(online);
                gtk_string_list_append(strings, text.c_str());
            }
            gtk_drop_down_set_model(GTK_DROP_DOWN(picker), G_LIST_MODEL(strings));
            gtk_drop_down_set_selected(GTK_DROP_DOWN(picker), matches.empty() ? GTK_INVALID_LIST_POSITION : selectedIndex);
            g_object_unref(strings);
            refresh();
        }

        void showInventory(std::vector<ExtensionInfo> next, bool serverOnline, const std::string& message) {
            const auto previous = selected() ? selected()->name : "";
            const auto previousFilter = filterStatus();
            matches.clear();
            items = std::move(next);
            guide = ExtensionGuide::catalogue(items);
            online = serverOnline;
            auto statuses = gtk_string_list_new(nullptr);
            gtk_string_list_append(statuses, "All");
            if (online) for (auto title : {"Installed", "Ready to install", "Not on this server"})
                gtk_string_list_append(statuses, title);
            gtk_string_list_append(statuses, "Has a visual");
            gtk_drop_down_set_model(GTK_DROP_DOWN(filter), G_LIST_MODEL(statuses));
            gtk_drop_down_set_selected(GTK_DROP_DOWN(filter), online ? static_cast<guint>(previousFilter) :
                previousFilter == ExtensionGuide::Status::visual ? 1 : 0);
            g_object_unref(statuses);
            gtk_label_set_text(GTK_LABEL(notice), message.c_str());
            if (online) {
                const auto installed = std::ranges::count_if(guide, &ExtensionGuide::Row::installed);
                const auto ready = std::ranges::count_if(guide, [](const auto& row) { return row.available() && !row.installed(); });
                const auto updates = std::ranges::count_if(guide, &ExtensionGuide::Row::outdated);
                const auto visuals = std::ranges::count_if(guide, [](const auto& row) { return row.installed() && row.visual(); });
                gtk_label_set_text(GTK_LABEL(summary), (std::to_string(installed) + " installed · " +
                    std::to_string(ready) + " ready to install · " + std::to_string(updates) +
                    " updates · " + std::to_string(visuals) + " with a visual").c_str());
            } else gtk_label_set_text(GTK_LABEL(summary), "Built-in extension guide");
            applyFilters(previous);
        }
    };

    GtkWidget* showExtensionInventory(std::vector<ExtensionInfo> items, const std::string& message, bool online = true) {
        auto modal = queryWindow("PostgreSQL extensions", 750, 490);
        auto root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        pad(root, 14);
        gtk_window_set_child(GTK_WINDOW(modal), root);
        gtk_box_append(GTK_BOX(root), label(gtk_label_get_text(GTK_LABEL(endpoint))));
        auto summary = label("");
        gtk_box_append(GTK_BOX(root), summary);
        auto filters = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        auto search = gtk_search_entry_new();
        gtk_search_entry_set_placeholder_text(GTK_SEARCH_ENTRY(search), "Search extensions");
        gtk_widget_set_hexpand(search, true);
        gtk_box_append(GTK_BOX(filters), search);
        auto filter = gtk_drop_down_new(nullptr, nullptr);
        gtk_accessible_update_property(GTK_ACCESSIBLE(filter), GTK_ACCESSIBLE_PROPERTY_LABEL, "Filter by status", -1);
        gtk_box_append(GTK_BOX(filters), filter);
        auto categories = gtk_string_list_new(nullptr);
        gtk_string_list_append(categories, "All categories");
        std::set<std::string> categoryNames{"Other"};
        for (const auto& entry : ExtensionGuide::entries()) categoryNames.insert(entry.category);
        for (const auto& category : categoryNames) gtk_string_list_append(categories, category.c_str());
        auto category = gtk_drop_down_new(G_LIST_MODEL(categories), nullptr);
        gtk_accessible_update_property(GTK_ACCESSIBLE(category), GTK_ACCESSIBLE_PROPERTY_LABEL, "Filter by category", -1);
        gtk_box_append(GTK_BOX(filters), category);
        auto reload = gtk_button_new_with_label("Refresh inventory");
        gtk_box_append(GTK_BOX(filters), reload);
        gtk_box_append(GTK_BOX(root), filters);
        auto picker = gtk_drop_down_new(nullptr, nullptr);
        gtk_accessible_update_property(GTK_ACCESSIBLE(picker), GTK_ACCESSIBLE_PROPERTY_LABEL, "Extensions", -1);
        gtk_box_append(GTK_BOX(root), picker);
        auto details = label("");
        gtk_label_set_wrap(GTK_LABEL(details), true);
        gtk_label_set_selectable(GTK_LABEL(details), true);
        gtk_box_append(GTK_BOX(root), scroller(details));
        auto docs = gtk_link_button_new_with_label("", "Documentation");
        gtk_widget_set_halign(docs, GTK_ALIGN_START);
        gtk_box_append(GTK_BOX(root), docs);
        auto notice = label(message);
        gtk_label_set_wrap(GTK_LABEL(notice), true);
        gtk_box_append(GTK_BOX(root), notice);
        auto editable = gtk_check_button_new_with_label("Enable extension changes");
        gtk_widget_set_sensitive(editable, pending.empty());
        gtk_box_append(GTK_BOX(root), editable);
        auto buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        auto panel = new ExtensionPanel{this, modal, picker, details, editable, search, category, filter, docs, summary, notice, reload};
        g_object_set_data_full(G_OBJECT(modal), "extension-panel", panel,
            +[](gpointer data) { delete static_cast<ExtensionPanel*>(data); });
        for (size_t i = 0; i < panel->verbs.size(); ++i) {
            auto button = gtk_button_new_with_label((std::string(extensionActionName(panel->verbs[i])) + "…").c_str());
            panel->actions[i] = button;
            g_object_set_data(G_OBJECT(button), "verb", GSIZE_TO_POINTER(i));
            g_signal_connect(button, "clicked", G_CALLBACK(+[](GtkButton* button, gpointer data) {
                auto panel = static_cast<ExtensionPanel*>(data);
                auto selected = panel->selected();
                if (!selected || !panel->online || panel->loading || !panel->owner->pending.empty() ||
                    !gtk_check_button_get_active(GTK_CHECK_BUTTON(panel->editable))) return;
                auto index = GPOINTER_TO_SIZE(g_object_get_data(G_OBJECT(button), "verb"));
                auto plan = Database::extensionPlan(panel->verbs[index], selected->name, panel->items);
                if (plan) panel->owner->confirmExtension(std::move(*plan), GTK_WINDOW(panel->window));
            }), panel);
            gtk_box_append(GTK_BOX(buttons), button);
        }
        panel->insight = gtk_button_new_with_label("Open view");
        gtk_box_append(GTK_BOX(buttons), panel->insight);
        g_signal_connect_swapped(panel->insight, "clicked", G_CALLBACK(+[](ExtensionPanel* panel) {
            const auto* selected = panel->selected();
            if (!selected || selected->installed.empty() || panel->owner->busy) return;
            if (selected->name == "vector" || selected->name == "vectorscale") {
                auto owner = panel->owner;
                gtk_window_destroy(GTK_WINDOW(panel->window));
                owner->openVectorLab();
            } else if (auto page = ExtensionInsight::page(selected->name)) {
                panel->owner->showExtensionInsight(panel->window, selected->name, std::move(*page));
            }
        }), panel);
        panel->footprint = gtk_button_new_with_label("Footprint and settings");
        gtk_box_append(GTK_BOX(buttons), panel->footprint);
        g_signal_connect_swapped(panel->footprint, "clicked", G_CALLBACK(+[](ExtensionPanel* panel) {
            const auto row = panel->chosen();
            if (panel->online && !panel->loading && row && row->installed())
                panel->owner->showExtensionDiagnostics(GTK_WINDOW(panel->window), row->server.name);
        }), panel);
        auto close = gtk_button_new_with_label("Close");
        gtk_box_append(GTK_BOX(buttons), close);
        gtk_box_append(GTK_BOX(root), buttons);
        g_signal_connect_swapped(close, "clicked", G_CALLBACK(gtk_window_destroy), modal);
        g_signal_connect_swapped(editable, "toggled", G_CALLBACK(+[](ExtensionPanel* panel) { panel->refresh(); }), panel);
        g_signal_connect(picker, "notify::selected", G_CALLBACK(+[](GObject*, GParamSpec*, gpointer data) {
            static_cast<ExtensionPanel*>(data)->refresh();
        }), panel);
        g_signal_connect_swapped(reload, "clicked", G_CALLBACK(+[](ExtensionPanel* panel) {
            panel->owner->refreshExtensionInventory(GTK_WINDOW(panel->window));
        }), panel);
        g_signal_connect_swapped(search, "changed", G_CALLBACK(+[](ExtensionPanel* panel) { panel->applyFilters(); }), panel);
        for (auto choice : {category, filter})
            g_signal_connect(choice, "notify::selected", G_CALLBACK(+[](GObject*, GParamSpec*, gpointer data) {
                static_cast<ExtensionPanel*>(data)->applyFilters();
            }), panel);
        panel->showInventory(std::move(items), online, message);
        gtk_window_present(GTK_WINDOW(modal));
        return modal;
    }

    void refreshExtensionInventory(GtkWindow* modal, std::string message = {}) {
        if (uri.empty() || busy) return;
        auto panel = static_cast<ExtensionPanel*>(g_object_get_data(G_OBJECT(modal), "extension-panel"));
        panel->loading = true;
        gtk_check_button_set_active(GTK_CHECK_BUTTON(panel->editable), false);
        panel->refresh();
        gtk_label_set_text(GTK_LABEL(panel->notice), "Reading PostgreSQL extensions…");
        auto items = std::make_shared<std::vector<ExtensionInfo>>();
        auto failure = std::make_shared<std::string>();
        std::shared_ptr<GtkWindow> keep(GTK_WINDOW(g_object_ref(modal)), g_object_unref);
        execute(uri, [items, failure](Database& db) {
            try { *items = db.extensionInventory(); }
            catch (const std::exception& error) { *failure = error.what(); }
            return Result{};
        }, [this, items, failure, keep, panel, message = std::move(message)](Result) {
            if (failure->empty()) {
                std::vector<std::string> installed;
                for (const auto& item : *items) if (!item.installed.empty()) installed.push_back(item.name);
                setInstalledExtensions(installed);
            }
            if (!gtk_widget_get_visible(GTK_WIDGET(keep.get()))) return;
            panel->loading = false;
            panel->showInventory(std::move(*items), failure->empty(),
                failure->empty() ? message : "Could not load server extensions. " + *failure);
        });
    }

    void showExtensionDiagnostics(GtkWindow* parent, const std::string& name) {
        if (busy || uri.empty()) return;
        const auto heading = name + " · Footprint and settings";
        const auto modal = GTK_WINDOW(queryWindow(heading.c_str(), 740, 485));
        gtk_window_set_transient_for(modal, parent);
        auto root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        pad(root, 14);
        gtk_window_set_child(modal, root);
        gtk_box_append(GTK_BOX(root), label("Read only"));
        auto progress = label("Reading PostgreSQL…");
        gtk_box_append(GTK_BOX(root), progress);
        auto tabs = gtk_notebook_new();
        gtk_widget_set_vexpand(tabs, true);
        gtk_widget_set_visible(tabs, false);
        gtk_box_append(GTK_BOX(root), tabs);
        auto close = actionButton(root, "Close", [modal] { gtk_window_destroy(modal); });
        gtk_widget_set_halign(close, GTK_ALIGN_END);
        gtk_window_present(modal);

        struct Report { ExtensionFootprint footprint; Result settings; std::string footprintError, settingsError; };
        auto report = std::make_shared<Report>();
        std::shared_ptr<GtkWindow> keep(GTK_WINDOW(g_object_ref(modal)), g_object_unref);
        perform(uri, [report, name](const auto& address, const auto& credential) {
            try { report->footprint = Database(address, credential).extensionFootprint(name); }
            catch (const std::exception& error) { report->footprintError = error.what(); }
            try { report->settings = Database(address, credential).extensionSettings(name); }
            catch (const std::exception& error) { report->settingsError = error.what(); }
            return Result{};
        }, [report, keep, tabs, progress, name](Result) {
            if (!gtk_widget_get_visible(GTK_WIDGET(keep.get()))) return;
            const auto append = [&](const char* title, Result rows, const std::string& error, const char* empty) {
                auto section = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
                pad(section, 10);
                if (!error.empty() || rows.rows.empty()) {
                    auto message = label(error.empty() ? empty : error);
                    gtk_label_set_wrap(GTK_LABEL(message), true);
                    gtk_label_set_selectable(GTK_LABEL(message), true);
                    gtk_box_append(GTK_BOX(section), message);
                } else {
                    if (rows.truncated) gtk_box_append(GTK_BOX(section), label("Showing the first 200 rows."));
                    auto data = new Result(std::move(rows));
                    auto grid = relationalGrid(*data);
                    g_object_set_data_full(G_OBJECT(grid), "extension-rows", data, +[](gpointer value) {
                        delete static_cast<Result*>(value);
                    });
                    gtk_box_append(GTK_BOX(section), scroller(grid));
                }
                gtk_notebook_append_page(GTK_NOTEBOOK(tabs), section, label(title));
            };
            append("Objects", std::move(report->footprint.counts), report->footprintError, "No objects are recorded for this extension.");
            append("Columns", std::move(report->footprint.columns), report->footprintError, "No readable columns use this extension’s types.");
            if (name == "vector" || name == "vectorscale") {
                auto sizes = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
                pad(sizes, 10);
                double largest = 0;
                size_t shown = 0;
                for (const auto& row : report->footprint.indexes.rows) {
                    if (row[2] != "hnsw" && row[2] != "ivfflat" && row[2] != "diskann") continue;
                    if (shown == 15) break;
                    const auto bytes = std::stod(row[4]);
                    if (shown++ == 0) {
                        largest = std::max(1.0, bytes);
                        gtk_box_append(GTK_BOX(sizes), label("Largest approximate vector indexes"));
                    }
                    const auto title = row[1] + " · " + row[0];
                    auto bar = gtk_progress_bar_new();
                    gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(bar), bytes / largest);
                    gtk_progress_bar_set_show_text(GTK_PROGRESS_BAR(bar), true);
                    gtk_progress_bar_set_text(GTK_PROGRESS_BAR(bar), row[3].c_str());
                    gtk_accessible_update_property(GTK_ACCESSIBLE(bar), GTK_ACCESSIBLE_PROPERTY_LABEL, title.c_str(),
                        GTK_ACCESSIBLE_PROPERTY_VALUE_TEXT, row[3].c_str(), -1);
                    gtk_box_append(GTK_BOX(sizes), label(title));
                    gtk_box_append(GTK_BOX(sizes), bar);
                    auto detail = label(row[2] + " · " + row[5] + " · " + row[6] + " · " + row[7] + " · " + row[8] + " scans");
                    gtk_label_set_wrap(GTK_LABEL(detail), true);
                    gtk_box_append(GTK_BOX(sizes), detail);
                }
                if (!shown)
                    gtk_box_append(GTK_BOX(sizes), label(report->footprintError.empty() ?
                        "No readable tables have an approximate vector index." : report->footprintError));
                gtk_notebook_append_page(GTK_NOTEBOOK(tabs), scroller(sizes), label("Index size"));
            }
            append("Indexes", std::move(report->footprint.indexes), report->footprintError, "No readable tables have an index that uses this extension.");
            append("Settings", std::move(report->settings), report->settingsError, "There are no registered settings for this extension in this session.");
            gtk_widget_set_visible(progress, false);
            gtk_widget_set_visible(tabs, true);
        }, password);
    }

    struct InsightPanel {
        Workspace* owner;
        GWeakRef window;
        std::string name;
        ExtensionInsight page;
        GtkWidget *mode{}, *load{}, *first{}, *second{}, *body{}, *notice{}, *plot{};
        bool closed = false;

        ~InsightPanel() { g_weak_ref_clear(&window); }

        bool alive() {
            if (closed) return false;
            auto modal = g_weak_ref_get(&window);
            if (!modal) return false;
            g_object_unref(modal);
            return true;
        }

        void busy(bool value) const {
            for (auto widget : {mode, load, first, second, body})
                if (widget) gtk_widget_set_sensitive(widget, !value);
        }

        void clear() {
            while (auto child = gtk_widget_get_first_child(body)) gtk_box_remove(GTK_BOX(body), child);
            plot = nullptr;
        }
    };

    void showExtensionInsight(GtkWidget* inventory, std::string name, ExtensionInsight page) {
        auto modal = queryWindow(page.title.c_str(), 910, 590);
        gtk_window_set_transient_for(GTK_WINDOW(modal), GTK_WINDOW(inventory));
        auto panel = std::make_shared<InsightPanel>();
        panel->owner = this;
        panel->name = std::move(name);
        panel->page = std::move(page);
        g_weak_ref_init(&panel->window, G_OBJECT(modal));
        using PanelRef = std::shared_ptr<InsightPanel>;
        auto handle = new PanelRef(panel);
        g_object_set_data_full(G_OBJECT(modal), "extension-insight", handle,
            +[](gpointer data) { delete static_cast<PanelRef*>(data); });
        g_signal_connect(modal, "close-request", G_CALLBACK(+[](GtkWindow*, gpointer data) -> gboolean {
            (*static_cast<PanelRef*>(data))->closed = true;
            return false;
        }), handle);
        auto root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        pad(root, 14);
        gtk_window_set_child(GTK_WINDOW(modal), root);
        gtk_box_append(GTK_BOX(root), label(std::string(gtk_label_get_text(GTK_LABEL(endpoint))) + " · Read-only"));
        auto note = label(panel->page.note);
        gtk_label_set_wrap(GTK_LABEL(note), true);
        gtk_box_append(GTK_BOX(root), note);
        auto controls = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        if (panel->page.sections.size() > 1) {
            auto titles = gtk_string_list_new(nullptr);
            for (const auto& section : panel->page.sections) gtk_string_list_append(titles, section.title.c_str());
            panel->mode = gtk_drop_down_new(G_LIST_MODEL(titles), nullptr);
            gtk_box_append(GTK_BOX(controls), panel->mode);
            g_signal_connect(panel->mode, "notify::selected", G_CALLBACK(+[](GObject*, GParamSpec*, gpointer data) {
                auto panel = *static_cast<PanelRef*>(data);
                panel->owner->loadExtensionInsight(panel);
            }), handle);
        }
        if (panel->name == "pg_trgm") {
            panel->first = gtk_entry_new();
            panel->second = gtk_entry_new();
            for (auto field : {panel->first, panel->second}) {
                gtk_entry_set_max_length(GTK_ENTRY(field), 200);
                gtk_box_append(GTK_BOX(controls), field);
            }
            gtk_entry_set_placeholder_text(GTK_ENTRY(panel->first), "First text");
            gtk_entry_set_placeholder_text(GTK_ENTRY(panel->second), "Second text");
            gtk_editable_set_text(GTK_EDITABLE(panel->first), "postgres");
            gtk_editable_set_text(GTK_EDITABLE(panel->second), "postgers");
        }
        panel->load = gtk_button_new_with_label(panel->first ? "Compare" : "Refresh");
        gtk_box_append(GTK_BOX(controls), panel->load);
        g_signal_connect(panel->load, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            panel->owner->loadExtensionInsight(panel);
        }), handle);
        gtk_box_append(GTK_BOX(root), controls);
        panel->notice = label("");
        gtk_label_set_wrap(GTK_LABEL(panel->notice), true);
        gtk_label_set_selectable(GTK_LABEL(panel->notice), true);
        gtk_box_append(GTK_BOX(root), panel->notice);
        panel->body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        gtk_box_append(GTK_BOX(root), scroller(panel->body));
        gtk_window_present(GTK_WINDOW(modal));
        loadExtensionInsight(panel);
    }

    void loadExtensionInsight(const std::shared_ptr<InsightPanel>& panel) {
        if (busy || uri.empty()) return;
        size_t mode = panel->mode ? gtk_drop_down_get_selected(GTK_DROP_DOWN(panel->mode)) : 0;
        if (mode >= panel->page.sections.size()) return;
        std::string first = panel->first ? gtk_editable_get_text(GTK_EDITABLE(panel->first)) : "";
        std::string second = panel->second ? gtk_editable_get_text(GTK_EDITABLE(panel->second)) : "";
        panel->busy(true);
        panel->clear();
        gtk_label_set_text(GTK_LABEL(panel->notice), "Reading PostgreSQL…");
        struct InsightRefresh {
            std::optional<std::vector<std::string>> installed;
            bool removed = false;
            std::string error;
        };
        auto refresh = std::make_shared<InsightRefresh>();
        perform(uri, [name = panel->name, mode, first, second, refresh](const auto& address, const auto& credential) {
            try {
                auto result = Database(address, credential).refreshExtensionInsight(name, mode, first, second, refresh->installed);
                if (result) return std::move(*result);
                refresh->removed = true;
            } catch (const std::runtime_error& error) {
                refresh->error = error.what();
            }
            return Result{};
        }, [this, panel, mode, refresh](Result result) {
            if (refresh->installed) setInstalledExtensions(*refresh->installed);
            if (!panel->alive()) return;
            if (refresh->removed) {
                auto modal = GTK_WINDOW(g_weak_ref_get(&panel->window));
                auto inventory = gtk_window_get_transient_for(modal);
                const auto notice = panel->name + " is no longer installed in this database.";
                panel->closed = true;
                gtk_window_destroy(modal);
                g_object_unref(modal);
                if (inventory && g_object_get_data(G_OBJECT(inventory), "extension-panel")) {
                    refreshExtensionInventory(inventory, notice);
                } else openExtensions(notice);
                return;
            }
            panel->busy(false);
            if (!refresh->error.empty()) {
                gtk_label_set_text(GTK_LABEL(panel->notice), refresh->error.c_str());
            } else if (result.rows.empty()) {
                gtk_label_set_text(GTK_LABEL(panel->notice), "No rows visible in this view.");
            } else {
                gtk_label_set_text(GTK_LABEL(panel->notice), "");
                if (panel->name == "pg_trgm") showTrigrams(*panel, result.rows.front());
                else showInsightTable(panel, mode, std::move(result));
            }
        }, password);
    }

    void showInsightTable(const std::shared_ptr<InsightPanel>& panel, size_t mode, Result result) {
        if (const auto& chart = panel->page.sections[mode].chart) {
            const auto bars = chart->bars(result.rows);
            if (!bars.empty()) {
                const auto peak = std::max(1e-9, std::ranges::max(bars, {}, &ExtensionInsight::Chart::Bar::value).value);
                auto expander = gtk_expander_new(chart->title.c_str());
                gtk_expander_set_expanded(GTK_EXPANDER(expander), true);
                auto list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
                for (const auto& bar : bars) {
                    auto name = label(bar.label);
                    gtk_label_set_single_line_mode(GTK_LABEL(name), true);
                    gtk_label_set_ellipsize(GTK_LABEL(name), PANGO_ELLIPSIZE_END);
                    gtk_widget_set_tooltip_text(name, bar.label.c_str());
                    auto indicator = gtk_progress_bar_new();
                    gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(indicator), bar.value / peak);
                    gtk_progress_bar_set_show_text(GTK_PROGRESS_BAR(indicator), true);
                    gtk_progress_bar_set_text(GTK_PROGRESS_BAR(indicator), bar.display.c_str());
                    gtk_accessible_update_property(GTK_ACCESSIBLE(indicator), GTK_ACCESSIBLE_PROPERTY_LABEL, bar.label.c_str(),
                        GTK_ACCESSIBLE_PROPERTY_VALUE_TEXT, bar.display.c_str(), -1);
                    gtk_box_append(GTK_BOX(list), name);
                    gtk_box_append(GTK_BOX(list), indicator);
                }
                auto scroll = scroller(list);
                gtk_widget_set_vexpand(scroll, false);
                gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroll), true);
                gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scroll), 200);
                gtk_expander_set_child(GTK_EXPANDER(expander), scroll);
                gtk_box_append(GTK_BOX(panel->body), expander);
            }
        }
        auto grid = gtk_grid_new();
        gtk_grid_set_column_spacing(GTK_GRID(grid), 10);
        gtk_grid_set_row_spacing(GTK_GRID(grid), 6);
        gtk_box_append(GTK_BOX(panel->body), grid);
        for (size_t i = 0; i < result.columns.size(); ++i) {
            auto title = label(result.columns[i]);
            gtk_widget_add_css_class(title, "column-heading");
            gtk_grid_attach(GTK_GRID(grid), title, i + 1, 0, 1, 1);
        }
        struct RowAction { std::weak_ptr<InsightPanel> panel; std::vector<std::string> row; };
        for (size_t i = 0; i < result.rows.size(); ++i) {
            auto& row = result.rows[i];
            for (size_t j = 0; j < row.size(); ++j) {
                auto text = label(row[j]);
                gtk_label_set_selectable(GTK_LABEL(text), true);
                gtk_label_set_max_width_chars(GTK_LABEL(text), j == 0 ? 64 : 32);
                gtk_label_set_ellipsize(GTK_LABEL(text), PANGO_ELLIPSIZE_END);
                gtk_widget_set_tooltip_text(text, row[j].c_str());
                gtk_grid_attach(GTK_GRID(grid), text, j + 1, i + 1, 1, 1);
            }
            const bool spatial = panel->name == "postgis";
            const bool queryDraft = panel->name == "pg_stat_statements" && mode == 0 && row[0] != "NULL" &&
                row[0] != "<insufficient privilege>" && !row[0].empty();
            if (!spatial && !queryDraft) continue;
            auto action = gtk_button_new_with_label(spatial ? "Plot sample" : "Open SQL draft");
            auto command = new RowAction{panel, std::move(row)};
            g_object_set_data_full(G_OBJECT(action), "extension-row", command,
                +[](gpointer data) { delete static_cast<RowAction*>(data); });
            g_signal_connect(action, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
                auto& command = *static_cast<RowAction*>(data);
                auto panel = command.panel.lock();
                if (!panel || !panel->alive() || panel->owner->busy) return;
                if (panel->name == "postgis") panel->owner->plotSpatialInsight(panel, command.row);
                else {
                    panel->owner->addTab(SQLDraft{"Tracked statement", "-- Replace any PostgreSQL parameter placeholders before running.\n" + command.row[0]});
                    auto modal = static_cast<GtkWindow*>(g_weak_ref_get(&panel->window));
                    if (modal) {
                        auto parent = gtk_window_get_transient_for(modal);
                        gtk_window_destroy(modal);
                        if (parent) gtk_window_destroy(parent);
                        g_object_unref(modal);
                    }
                }
            }), command);
            gtk_grid_attach(GTK_GRID(grid), action, 0, i + 1, 1, 1);
        }
    }

    void showTrigrams(const InsightPanel& panel, const std::vector<std::string>& row) {
        gtk_box_append(GTK_BOX(panel.body), label("Similarity " + row[0] + " · Word similarity " + row[1] +
            " · " + row[6] + " shared trigrams"));
        if (row[2] != "NULL") gtk_box_append(GTK_BOX(panel.body), label(
            (row[3] == "t" ? "Meets the match threshold of " : "Below the match threshold of ") + row[2] + "."));
        std::unique_ptr<char*, decltype(&g_strfreev)> left(g_strsplit(row[4].c_str(), "\x1f", -1), g_strfreev);
        std::unique_ptr<char*, decltype(&g_strfreev)> right(g_strsplit(row[5].c_str(), "\x1f", -1), g_strfreev);
        auto chips = [body = panel.body](const char* heading, char** values, char** other) {
            gtk_box_append(GTK_BOX(body), label(heading));
            auto line = gtk_flow_box_new();
            gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(line), GTK_SELECTION_NONE);
            gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(line), 12);
            for (; *values; ++values) {
                std::string token;
                for (const char* letter = *values; *letter; ++letter) token += *letter == ' ' ? "·" : std::string(1, *letter);
                bool shared = g_strv_contains(const_cast<const char* const*>(other), *values);
                auto chip = label(token);
                gtk_widget_add_css_class(chip, "monospace");
                if (shared) gtk_widget_add_css_class(chip, "success");
                gtk_accessible_update_property(GTK_ACCESSIBLE(chip), GTK_ACCESSIBLE_PROPERTY_LABEL,
                    (token + (shared ? ", shared" : "")).c_str(), -1);
                pad(chip, 5);
                gtk_flow_box_append(GTK_FLOW_BOX(line), chip);
            }
            gtk_box_append(GTK_BOX(body), line);
        };
        chips("First text", left.get(), right.get());
        chips("Second text", right.get(), left.get());
    }

    void plotSpatialInsight(const std::shared_ptr<InsightPanel>& panel, const std::vector<std::string>& layer) {
        if (panel->plot) {
            gtk_box_remove(GTK_BOX(panel->body), panel->plot);
            panel->plot = nullptr;
        }
        panel->busy(true);
        gtk_label_set_text(GTK_LABEL(panel->notice), "Reading PostGIS sample…");
        perform(uri, [layer](const auto& address, const auto& credential) {
            try { return Database(address, credential).spatialSample(layer); }
            catch (const std::runtime_error& error) {
                Result outcome;
                outcome.rows = {{error.what()}};
                return outcome;
            }
        }, [panel, srid = layer[4]](Result result) {
            if (!panel->alive()) return;
            panel->busy(false);
            if (result.columns.empty()) {
                gtk_label_set_text(GTK_LABEL(panel->notice), result.rows.front().front().c_str());
                return;
            }
            std::vector<ResultChart::Point> points;
            for (const auto& row : result.rows) {
                auto x = ResultChart::number(row[0]), y = ResultChart::number(row[1]);
                if (x && y) points.push_back({row[0], {}, *x, *y});
            }
            if (points.empty()) {
                gtk_label_set_text(GTK_LABEL(panel->notice), "No non-empty geometries in this sample.");
                return;
            }
            auto caption = std::to_string(points.size()) + " centroids · SRID " + srid + " · first 1,000 non-NULL rows";
            gtk_label_set_text(GTK_LABEL(panel->notice), caption.c_str());
            panel->plot = gtk_drawing_area_new();
            gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(panel->plot), 200);
            gtk_accessible_update_property(GTK_ACCESSIBLE(panel->plot), GTK_ACCESSIBLE_PROPERTY_LABEL, caption.c_str(), -1);
            gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(panel->plot), +[](GtkDrawingArea*, cairo_t* cr, int width, int height, gpointer data) {
                auto& sample = *static_cast<std::vector<ResultChart::Point>*>(data);
                auto [minX, maxX] = std::minmax_element(sample.begin(), sample.end(), [](const auto& a, const auto& b) { return a.x < b.x; });
                auto [minY, maxY] = std::minmax_element(sample.begin(), sample.end(), [](const auto& a, const auto& b) { return a.value < b.value; });
                const double centerX = std::midpoint(minX->x, maxX->x), centerY = std::midpoint(minY->value, maxY->value);
                const double spanX = std::max(maxX->x - minX->x, 1e-12), spanY = std::max(maxY->value - minY->value, 1e-12);
                const double scale = std::min(std::max(width - 24.0, 1.0) / spanX, std::max(height - 24.0, 1.0) / spanY);
                ResultChart::ink(cr, 0, .8);
                for (const auto& point : sample) {
                    cairo_arc(cr, width / 2.0 + (point.x - centerX) * scale, height / 2.0 - (point.value - centerY) * scale, 3, 0, 2 * G_PI);
                    cairo_fill(cr);
                }
            }, new std::vector<ResultChart::Point>(std::move(points)), +[](gpointer data) {
                delete static_cast<std::vector<ResultChart::Point>*>(data);
            });
            gtk_box_prepend(GTK_BOX(panel->body), panel->plot);
        }, password);
    }

    void confirmExtension(ExtensionPlan plan, GtkWindow* modal) {
        const char* verb = extensionActionName(plan.action);
        auto alert = gtk_alert_dialog_new("%s %s?", verb, plan.target.name.c_str());
        auto detail = std::string(gtk_label_get_text(GTK_LABEL(endpoint))) + "\n\n" + plan.sql;
        if (activeProduction) detail = "Production connection\n" + detail;
        if (!plan.missing.empty()) {
            detail += "\n\nPostgreSQL will install the missing dependencies";
            for (const auto& extension : plan.missing) detail += " · " + extension;
            detail += "\nTransitive dependencies may also be installed.";
        }
        if (plan.action == ExtensionAction::remove)
            detail += "\n\nPostgreSQL refuses removal when other objects depend on the extension.";
        gtk_alert_dialog_set_detail(alert, detail.c_str());
        const char* buttons[] = {"Cancel", verb, nullptr};
        gtk_alert_dialog_set_buttons(alert, buttons);
        gtk_alert_dialog_set_cancel_button(alert, 0);
        gtk_alert_dialog_set_default_button(alert, 0);
        struct Confirmation {
            Workspace* owner;
            GtkWindow* modal;
            ExtensionPlan plan;
        };
        auto payload = new Confirmation{this, GTK_WINDOW(g_object_ref(modal)), std::move(plan)};
        gtk_alert_dialog_choose(alert, modal, nullptr, +[](GObject* source, GAsyncResult* result, gpointer data) {
            std::unique_ptr<Confirmation> state(static_cast<Confirmation*>(data));
            if (gtk_alert_dialog_choose_finish(GTK_ALERT_DIALOG(source), result, nullptr) == 1 &&
                    state->owner->pending.empty() && !state->owner->closing) {
                gtk_window_destroy(state->modal);
                state->owner->applyExtension(state->plan);
            }
            g_object_unref(state->modal);
        }, payload);
        g_object_unref(alert);
    }

    void applyExtension(const ExtensionPlan& plan) {
        auto cancellation = std::make_shared<SQLCancellation>(SQLCancellation::Kind::extensionChange);
        auto outcome = std::make_shared<std::string>();
        auto extensions = std::make_shared<std::vector<std::string>>();
        perform(uri, [this, plan, outcome, extensions, cancellation](const auto& address, const auto& credential) {
            Database::applyExtension(address, credential, plan, cancellation.get(), [this, cancellation] {
                showCommitInProgress(cancellation, "Committing extension change…");
            });
            try {
                return Database(address, credential).workspaceCatalogue(*extensions);
            } catch (const std::exception& error) {
                *outcome = error.what();
                return Result{};
            }
        }, [this, outcome, plan, extensions](Result catalog) {
            resultRelation.reset();
            resetHomeSnapshot();
            if (outcome->empty()) {
                fillRelations(catalog);
                setInstalledExtensions(*extensions);
            }
            auto notice = std::string(extensionActionName(plan.action)) + " completed for " + plan.target.name + ".";
            if (!outcome->empty()) notice += " Schema refresh failed. " + *outcome;
            openExtensions(notice);
        }, password, "Applying extension change…", cancellation);
    }
