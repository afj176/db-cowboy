// Members of struct Workspace (main.cpp). Included inside the struct body; not compiled on its own.
    struct VectorPanel {
        Workspace* owner;
        GWeakRef window;
        bool closed = false;
        GtkWidget *column, *scope, *search, *metric, *load, *find, *coverage, *sample, *neighbors, *notice;
        GtkWidget *health{}, *labels{}, *colorPicker{}, *metadataButton{};
        GtkWidget* draftIndex{};
        GtkWidget *fingerprints{}, *focusFingerprint{}, *referenceFingerprint{}, *referenceFingerprintRow{};
        GtkWidget *display, *details, *visualization;
        GtkWidget *experiments, *quality, *targetSpace, *loadMatches, *counterpart, *compare, *qualityOutput, *pipelineOutput;
        GtkWidget *investigationMenu, *investigationName, *saveInvestigation, *savedInvestigations, *pin, *clearPin, *pinSummary;
        GtkWidget *previousFocus{}, *pastedVector{}, *sampleHeading{}, *exploreNeighbors{}, *findInView{};
        GtkWidget* dimensionPicker{};
        std::vector<VectorColumnInfo> columns;
        std::vector<VectorLens::Dimension> dimensions;
        VectorInspection inspection;
        VectorColorGroups colors;
        std::vector<std::string> colorKeys;
        std::string colorBy;
        std::vector<std::string> otherSpaces;
        Result candidates;
        bool changing = false;
        bool working = false;
        bool sampleLoaded = false;
        bool neighborsLoaded = false;
        Result rankedNeighbors;
        std::optional<VectorRankedSearch> neighborSearch, rankedSearch;
        guint investigationTimer = 0;
        std::optional<size_t> pinnedRow;
        std::optional<int> focusedRow;
        std::vector<int> focusHistory;
        std::string profileID;
        VectorInvestigations investigations;
        bool investigationsWritable = true;
        ~VectorPanel() {
            if (investigationTimer) g_source_remove(investigationTimer);
            g_weak_ref_clear(&window);
        }

        void clearNeighbors() {
            neighborsLoaded = false;
            rankedNeighbors = {};
            neighborSearch.reset();
            gtk_widget_set_sensitive(exploreNeighbors, false);
            while (auto child = gtk_widget_get_first_child(neighbors)) gtk_box_remove(GTK_BOX(neighbors), child);
        }

        const std::vector<std::string>* anchor() const {
            auto row = gtk_list_box_get_selected_row(GTK_LIST_BOX(sample));
            if (!row) return nullptr;
            auto index = gtk_list_box_row_get_index(row);
            return index >= 0 && static_cast<size_t>(index) < inspection.rows.rows.size() ? &inspection.rows.rows[index] : nullptr;
        }

        bool hasPastedVector() const {
            return editorContents(pastedVector).find_first_not_of(" \t\r\n") != std::string::npos;
        }

        void refreshFind() const {
            gtk_widget_set_sensitive(pastedVector, sampleLoaded && !working);
            gtk_widget_set_sensitive(find, sampleLoaded && !working && (anchor() || hasPastedVector()));
            gtk_widget_set_sensitive(findInView, sampleLoaded && !working && anchor());
        }

        struct FingerprintStrip {
            std::vector<VectorLens::Band> bands;
            double magnitude;
        };

        static GtkWidget* fingerprintStrip(const char* title, GtkWidget* parent) {
            gtk_box_append(GTK_BOX(parent), label(title));
            auto area = gtk_drawing_area_new();
            gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(area), 14);
            gtk_widget_set_has_tooltip(area, true);
            gtk_accessible_update_property(GTK_ACCESSIBLE(area), GTK_ACCESSIBLE_PROPERTY_LABEL, title, -1);
            gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(area), +[](GtkDrawingArea* area, cairo_t* cr, int width, int height, gpointer) {
                auto strip = static_cast<FingerprintStrip*>(g_object_get_data(G_OBJECT(area), "fingerprint"));
                if (!strip || strip->bands.empty()) return;
                const double step = width / static_cast<double>(strip->bands.size());
                for (size_t index = 0; index < strip->bands.size(); ++index) {
                    const auto mean = strip->bands[index].mean;
                    const auto strength = strip->magnitude > 0 ? std::abs(mean) / strip->magnitude : 0;
                    if (mean < 0) cairo_set_source_rgba(cr, .86, .46, .19, .18 + .82 * strength);
                    else cairo_set_source_rgba(cr, .16, .58, .56, .18 + .82 * strength);
                    cairo_rectangle(cr, step * index, 0, std::max(0.0, step - 1), height);
                    cairo_fill(cr);
                }
            }, nullptr, nullptr);
            g_signal_connect(area, "query-tooltip", G_CALLBACK(+[](GtkWidget* area, int x, int, gboolean keyboard, GtkTooltip* tooltip, gpointer) -> gboolean {
                auto strip = static_cast<FingerprintStrip*>(g_object_get_data(G_OBJECT(area), "fingerprint"));
                if (!strip || strip->bands.empty()) return false;
                const auto width = gtk_widget_get_width(area);
                if (keyboard || width <= 0 || x < 0 || x >= width) {
                    gtk_tooltip_set_text(tooltip, "Signed mean by component band. Selected and pinned vectors share the same scale.");
                } else {
                    const auto& band = strip->bands[x * strip->bands.size() / width];
                    const auto text = "Components " + std::to_string(band.start + 1) + "–" + std::to_string(band.end) +
                        " · mean " + ResultChart::numeric(band.mean);
                    gtk_tooltip_set_text(tooltip, text.c_str());
                }
                return true;
            }), nullptr);
            gtk_box_append(GTK_BOX(parent), area);
            return area;
        }

        void updateFingerprint(const std::vector<double>& selected, const std::vector<double>& reference) const {
            gtk_widget_set_visible(fingerprints, !selected.empty());
            gtk_widget_set_visible(referenceFingerprintRow, !reference.empty());
            auto focus = VectorLens::fingerprint(selected), pinned = VectorLens::fingerprint(reference);
            double magnitude = 0;
            for (const auto* bands : {&focus, &pinned})
                for (const auto& band : *bands) magnitude = std::max(magnitude, std::abs(band.mean));
            auto update = [magnitude](GtkWidget* area, std::vector<VectorLens::Band> bands) {
                g_object_set_data_full(G_OBJECT(area), "fingerprint", new FingerprintStrip{std::move(bands), magnitude},
                    +[](gpointer data) { delete static_cast<FingerprintStrip*>(data); });
                gtk_widget_queue_draw(area);
            };
            update(focusFingerprint, std::move(focus));
            update(referenceFingerprint, std::move(pinned));
        }

        void refreshPin() const {
            const auto row = anchor();
            const auto index = row ? static_cast<size_t>(row - inspection.rows.rows.data()) : colors.metadata.size();
            gtk_widget_set_sensitive(metadataButton, !working && index < colors.metadata.size() && !colors.metadata[index].empty());
            const bool hasPin = pinnedRow && *pinnedRow < inspection.rows.rows.size();
            const auto a = row ? VectorLens::components((*row)[1]) : std::vector<double>{};
            const auto b = hasPin ? VectorLens::components(inspection.rows.rows[*pinnedRow][1]) : std::vector<double>{};
            updateFingerprint(a, b);
            gtk_widget_set_sensitive(pin, !working && row && (!hasPin || row != &inspection.rows.rows[*pinnedRow]));
            gtk_widget_set_sensitive(clearPin, !working && hasPin);
            if (!hasPin) {
                gtk_label_set_text(GTK_LABEL(pinSummary), "");
                return;
            }
            const auto& reference = inspection.rows.rows[*pinnedRow];
            auto message = "Reference · " + reference[0];
            if (row) {
                if ((*row)[2] != reference[2] || a.empty() || a.size() != b.size()) {
                    message += " · select an embedding in the same space and dimension";
                } else {
                    double l2 = 0;
                    for (size_t i = 0; i < a.size(); ++i) l2 += (a[i] - b[i]) * (a[i] - b[i]);
                    const auto dot = std::inner_product(a.begin(), a.end(), b.begin(), 0.0);
                    const auto norms = std::sqrt(std::inner_product(a.begin(), a.end(), a.begin(), 0.0)) *
                        std::sqrt(std::inner_product(b.begin(), b.end(), b.begin(), 0.0));
                    message += " · cosine " + (norms > 0 ? ResultChart::numeric(std::clamp(dot / norms, -1.0, 1.0)) : "—") +
                        " · L2 " + ResultChart::numeric(std::sqrt(l2));
                }
            }
            gtk_label_set_text(GTK_LABEL(pinSummary), message.c_str());
        }

        static void clearOutput(GtkWidget* box) {
            while (auto child = gtk_widget_get_first_child(box)) gtk_box_remove(GTK_BOX(box), child);
        }

        void refreshExperiments() const {
            const auto row = anchor();
            gtk_widget_set_sensitive(quality, !working && row && (*row)[3] != "NULL");
            gtk_widget_set_sensitive(targetSpace, !working && !otherSpaces.empty());
            auto target = gtk_drop_down_get_selected(GTK_DROP_DOWN(targetSpace));
            gtk_widget_set_sensitive(loadMatches, !working && row && target > 0 && target <= otherSpaces.size());
            gtk_widget_set_sensitive(counterpart, !working && !candidates.rows.empty());
            gtk_widget_set_sensitive(compare, !working && row && gtk_drop_down_get_selected(GTK_DROP_DOWN(counterpart)) < candidates.rows.size());
        }

        void setCandidates(Result result = {}) {
            candidates = std::move(result);
            auto names = gtk_string_list_new(nullptr);
            for (size_t i = 0; i < candidates.rows.size(); ++i) {
                const auto& row = candidates.rows[i];
                auto name = std::to_string(i + 1) + ". " + row[0] + " · " + row[1].substr(0, 52);
                gtk_string_list_append(names, name.c_str());
            }
            gtk_drop_down_set_model(GTK_DROP_DOWN(counterpart), G_LIST_MODEL(names));
            g_object_unref(names);
            gtk_drop_down_set_selected(GTK_DROP_DOWN(counterpart), candidates.rows.size() == 1 ? 0 : GTK_INVALID_LIST_POSITION);
            clearOutput(pipelineOutput);
            refreshExperiments();
        }

        void resetExperiments() {
            const auto row = anchor();
            clearOutput(qualityOutput);
            auto spaces = gtk_string_list_new(nullptr);
            gtk_string_list_append(spaces, "Choose another space");
            otherSpaces.clear();
            if (row && (*row)[4] != "NULL") {
                for (const auto& entry : inspection.scopes.rows) {
                    if (entry[0] == (*row)[2]) continue;
                    gtk_string_list_append(spaces, entry[1].empty() ? "Unlabeled space" : entry[1].c_str());
                    otherSpaces.push_back(entry[0]);
                }
            }
            gtk_drop_down_set_model(GTK_DROP_DOWN(targetSpace), G_LIST_MODEL(spaces));
            g_object_unref(spaces);
            gtk_drop_down_set_selected(GTK_DROP_DOWN(targetSpace), 0);
            setCandidates();
            if (!row) gtk_box_append(GTK_BOX(qualityOutput), label("Select an embedding to run an experiment."));
            else if ((*row)[3] == "NULL") gtk_box_append(GTK_BOX(qualityOutput), label("Search quality requires a readable primary key."));
            if (row && (*row)[4] == "NULL") gtk_box_append(GTK_BOX(pipelineOutput), label("Pipeline comparison requires a readable record or foreign key."));
            else if (row && otherSpaces.empty()) gtk_box_append(GTK_BOX(pipelineOutput), label("This column has one visible embedding space."));
        }

        void clear() {
            sampleLoaded = false;
            gtk_label_set_text(GTK_LABEL(sampleHeading), "Embeddings");
            pinnedRow.reset();
            focusedRow.reset();
            focusHistory.clear();
            gtk_widget_set_sensitive(previousFocus, false);
            inspection.rows = {};
            dimensions.clear();
            gtk_widget_set_visible(dimensionPicker, false);
            inspection.ranked = false;
            rankedSearch.reset();
            colors.fields.clear();
            colorKeys.clear();
            gtk_widget_set_visible(colorPicker, false);
            gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(pastedVector)), "", 0);
            while (auto child = gtk_widget_get_first_child(sample)) gtk_list_box_remove(GTK_LIST_BOX(sample), child);
            clearNeighbors();
            resetExperiments();
            gtk_label_set_text(GTK_LABEL(coverage), "");
            while (auto child = gtk_widget_get_first_child(visualization)) gtk_box_remove(GTK_BOX(visualization), child);
            refreshFind();
            refreshPin();
        }

        void busy(bool value) {
            working = value;
            for (auto widget : {column, metric, investigationMenu})
                gtk_widget_set_sensitive(widget, !value);
            const auto selected = gtk_drop_down_get_selected(GTK_DROP_DOWN(column));
            const bool hasColumn = selected < columns.size();
            const bool explorable = hasColumn && columns[selected].canExplore();
            for (auto widget : {scope, search, load, health, sample, display})
                gtk_widget_set_sensitive(widget, !value && explorable);
            gtk_widget_set_sensitive(labels, !value && !inspection.labels.empty());
            gtk_widget_set_sensitive(colorPicker, !value && explorable);
            gtk_widget_set_sensitive(dimensionPicker, !value && explorable);
            refreshFind();
            gtk_widget_set_sensitive(exploreNeighbors, !value && !rankedNeighbors.rows.empty());
            gtk_widget_set_sensitive(previousFocus, !value && !focusHistory.empty());
            if (hasColumn && !explorable)
                gtk_label_set_text(GTK_LABEL(coverage), "Sparse vector index workspace");
            const bool unindexed = hasColumn && columns[selected].canDraftIndex();
            gtk_widget_set_visible(draftIndex, unindexed);
            gtk_widget_set_sensitive(draftIndex, unindexed && !working);
            refreshExperiments();
            refreshPin();
        }

        bool alive() {
            if (closed) return false;
            auto modal = g_weak_ref_get(&window);
            if (!modal) return false;
            g_object_unref(modal);
            return true;
        }
    };

    bool vectorLabInstalled() const {
        return std::ranges::find(installedDestinations, "vector", &ExtensionInsight::Destination::name) != installedDestinations.end();
    }

    void openVectorLab() {
        if (uri.empty() || busy) return;
        auto inventory = std::make_shared<std::vector<VectorColumnInfo>>();
        auto schema = std::make_shared<std::string>();
        execute(uri, [inventory, schema](Database& db) {
            *inventory = db.vectorInventory(true);
            if (inventory->empty()) {
                const auto extensions = db.extensionInventory();
                const auto installed = std::ranges::find(extensions, "vector", &ExtensionInfo::name);
                if (installed != extensions.end() && !installed->installed.empty()) *schema = installed->schema;
            }
            return Result{};
        }, [this, inventory, schema](Result) {
            if (vectorLabInstalled()) rememberWorkspaceOutput(WorkspaceOutput::vectorLab);
            showVectorLab(std::move(*inventory), *schema);
        });
    }

    void openVectorDraft(const std::string& name, std::string sql) {
        switchHome(false);
        addTab(SQLDraft{name, std::move(sql)});
        gtk_widget_grab_focus(queryTabs.back().editor);
        gtk_label_set_text(GTK_LABEL(status), "Vector SQL draft opened.");
    }

    GtkWidget* showVectorLab(std::vector<VectorColumnInfo> columns, const std::string& extensionSchema = {}) {
        auto modal = queryWindow("Vector Lab", 900, 580);
        auto root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        pad(root, 14);
        gtk_window_set_child(GTK_WINDOW(modal), root);
        auto heading = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_box_append(GTK_BOX(heading), rowdyArt("05-vector-exploration", 48));
        auto identity = label(std::string(gtk_label_get_text(GTK_LABEL(endpoint))) + " · Read-only");
        gtk_widget_set_hexpand(identity, true);
        gtk_box_append(GTK_BOX(heading), identity);
        gtk_box_append(GTK_BOX(root), heading);
        if (columns.empty()) {
            gtk_box_append(GTK_BOX(root), label("No readable pgvector columns were reported."));
            if (!extensionSchema.empty()) actionButton(root, "Draft vector table", [this, modal, extensionSchema] {
                auto owner = this;
                auto sql = Database::vectorTableDraft(extensionSchema);
                gtk_window_destroy(GTK_WINDOW(modal));
                owner->openVectorDraft("Vector table", std::move(sql));
            });
            gtk_window_present(GTK_WINDOW(modal));
            return modal;
        }
        auto panel = std::make_shared<VectorPanel>();
        panel->owner = this;
        panel->columns = std::move(columns);
        if (const auto profile = connectedProfile()) panel->profileID = profile->id;
        g_weak_ref_init(&panel->window, G_OBJECT(modal));
        using PanelRef = std::shared_ptr<VectorPanel>;
        auto handle = new PanelRef(panel);
        g_object_set_data_full(G_OBJECT(modal), "vector-panel", handle,
            +[](gpointer data) { delete static_cast<PanelRef*>(data); });
        g_signal_connect(modal, "close-request", G_CALLBACK(+[](GtkWindow*, gpointer data) -> gboolean {
            const auto& panel = *static_cast<PanelRef*>(data);
            if (panel->working) return true;
            panel->owner->rememberVectorInvestigation(panel);
            panel->closed = true;
            return false;
        }), handle);
        panel->draftIndex = actionButton(heading, "Draft index", [this, panel, modal] {
            if (busy || panel->working) return;
            const auto selected = gtk_drop_down_get_selected(GTK_DROP_DOWN(panel->column));
            if (selected >= panel->columns.size() || !panel->columns[selected].canDraftIndex()) return;
            const auto& column = panel->columns[selected];
            const auto name = "Index " + column.table + "." + column.column;
            const auto metric = static_cast<VectorMetric>(gtk_drop_down_get_selected(GTK_DROP_DOWN(panel->metric)));
            auto sql = Database::vectorIndexDraft(column, metric);
            rememberVectorInvestigation(panel);
            panel->closed = true;
            auto owner = this;
            gtk_window_destroy(GTK_WINDOW(modal));
            owner->openVectorDraft(name, std::move(sql));
        });
        panel->investigationMenu = gtk_menu_button_new();
        gtk_menu_button_set_label(GTK_MENU_BUTTON(panel->investigationMenu), "Investigations");
        auto popover = gtk_popover_new();
        auto management = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        pad(management, 8);
        panel->investigationName = gtk_entry_new();
        gtk_entry_set_placeholder_text(GTK_ENTRY(panel->investigationName), "Investigation name");
        panel->saveInvestigation = gtk_button_new_with_label("Save investigation");
        panel->savedInvestigations = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
        gtk_box_append(GTK_BOX(management), panel->investigationName);
        gtk_box_append(GTK_BOX(management), panel->saveInvestigation);
        gtk_box_append(GTK_BOX(management), panel->savedInvestigations);
        gtk_popover_set_child(GTK_POPOVER(popover), management);
        gtk_menu_button_set_popover(GTK_MENU_BUTTON(panel->investigationMenu), popover);
        gtk_box_append(GTK_BOX(heading), panel->investigationMenu);
        g_signal_connect(popover, "notify::visible", G_CALLBACK(+[](GObject* widget, GParamSpec*, gpointer data) {
            if (!gtk_widget_get_visible(GTK_WIDGET(widget))) return;
            auto panel = *static_cast<PanelRef*>(data);
            panel->owner->showSavedInvestigations(panel);
        }), handle);
        g_signal_connect(panel->saveInvestigation, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            panel->owner->saveVectorInvestigation(panel);
        }), handle);
        auto titleBar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        auto names = gtk_string_list_new(nullptr);
        for (const auto& column : panel->columns) gtk_string_list_append(names, column.label().c_str());
        panel->column = gtk_drop_down_new(G_LIST_MODEL(names), nullptr);
        const char* spaces[] = {"All spaces", nullptr};
        panel->scope = gtk_drop_down_new_from_strings(spaces);
        const char* automaticLabels[] = {"Automatic labels", nullptr};
        panel->labels = gtk_drop_down_new_from_strings(automaticLabels);
        gtk_widget_set_sensitive(panel->labels, false);
        gtk_accessible_update_property(GTK_ACCESSIBLE(panel->labels), GTK_ACCESSIBLE_PROPERTY_LABEL, "Embedding labels", -1);
        panel->search = gtk_search_entry_new();
        gtk_accessible_update_property(GTK_ACCESSIBLE(panel->search), GTK_ACCESSIBLE_PROPERTY_LABEL, "Filter labels", -1);
        panel->load = gtk_button_new_with_label("Load sample");
        panel->health = gtk_button_new_with_label("Column health");
        for (auto control : {panel->column, panel->scope, panel->labels, panel->search, panel->load, panel->health})
            gtk_box_append(GTK_BOX(titleBar), control);
        gtk_box_append(GTK_BOX(root), titleBar);
        panel->coverage = label("");
        gtk_box_append(GTK_BOX(root), panel->coverage);
        auto split = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
        gtk_widget_set_vexpand(split, true);
        gtk_paned_set_position(GTK_PANED(split), 400);
        gtk_box_append(GTK_BOX(root), split);
        auto samplePane = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        panel->sampleHeading = label("Embeddings");
        gtk_box_append(GTK_BOX(samplePane), panel->sampleHeading);
        panel->dimensionPicker = gtk_drop_down_new(nullptr, nullptr);
        gtk_accessible_update_property(GTK_ACCESSIBLE(panel->dimensionPicker), GTK_ACCESSIBLE_PROPERTY_LABEL, "Dimensions", -1);
        gtk_widget_set_visible(panel->dimensionPicker, false);
        gtk_box_append(GTK_BOX(samplePane), panel->dimensionPicker);
        panel->sample = gtk_list_box_new();
        gtk_list_box_set_filter_func(GTK_LIST_BOX(panel->sample), +[](GtkListBoxRow* row, gpointer data) -> gboolean {
            const auto& panel = **static_cast<PanelRef*>(data);
            const auto group = gtk_drop_down_get_selected(GTK_DROP_DOWN(panel.dimensionPicker));
            if (panel.dimensions.size() < 2 || group >= panel.dimensions.size()) return true;
            const auto& rows = panel.dimensions[group].rows;
            return std::ranges::binary_search(rows, static_cast<size_t>(gtk_list_box_row_get_index(row)));
        }, handle, nullptr);
        g_signal_connect(panel->dimensionPicker, "notify::selected", G_CALLBACK(+[](GObject*, GParamSpec*, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            const auto group = gtk_drop_down_get_selected(GTK_DROP_DOWN(panel->dimensionPicker));
            if (panel->changing || panel->working || group >= panel->dimensions.size()) return;
            panel->focusHistory.clear();
            gtk_list_box_unselect_all(GTK_LIST_BOX(panel->sample));
            auto first = applyVectorDimension(*panel, group);
            gtk_list_box_select_row(GTK_LIST_BOX(panel->sample), first);
        }), handle);
        gtk_box_append(GTK_BOX(samplePane), scroller(panel->sample));
        auto pins = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        panel->previousFocus = gtk_button_new_from_icon_name("go-previous-symbolic");
        gtk_widget_set_tooltip_text(panel->previousFocus, "Back to the previous focus");
        gtk_accessible_update_property(GTK_ACCESSIBLE(panel->previousFocus), GTK_ACCESSIBLE_PROPERTY_LABEL, "Previous focus", -1);
        gtk_widget_set_sensitive(panel->previousFocus, false);
        gtk_box_append(GTK_BOX(pins), panel->previousFocus);
        g_signal_connect(panel->previousFocus, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            if (panel->working || panel->focusHistory.empty()) return;
            const auto previous = panel->focusHistory.back();
            panel->focusHistory.pop_back();
            panel->focusedRow.reset();
            gtk_list_box_select_row(GTK_LIST_BOX(panel->sample),
                                    gtk_list_box_get_row_at_index(GTK_LIST_BOX(panel->sample), previous));
        }), handle);
        panel->pin = gtk_button_new_with_label("Pin as reference");
        panel->clearPin = gtk_button_new_with_label("Clear pin");
        panel->pinSummary = label("");
        gtk_label_set_wrap(GTK_LABEL(panel->pinSummary), true);
        gtk_box_append(GTK_BOX(pins), panel->pin);
        gtk_box_append(GTK_BOX(pins), panel->clearPin);
        panel->metadataButton = gtk_menu_button_new();
        gtk_menu_button_set_label(GTK_MENU_BUTTON(panel->metadataButton), "Metadata");
        gtk_box_append(GTK_BOX(pins), panel->metadataButton);
        gtk_menu_button_set_create_popup_func(GTK_MENU_BUTTON(panel->metadataButton), +[](GtkMenuButton* button, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            panel->owner->showVectorMetadata(panel, button);
        }, handle, nullptr);
        gtk_box_append(GTK_BOX(samplePane), pins);
        gtk_box_append(GTK_BOX(samplePane), panel->pinSummary);
        panel->fingerprints = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
        gtk_box_append(GTK_BOX(panel->fingerprints), label("Vector fingerprint"));
        panel->focusFingerprint = VectorPanel::fingerprintStrip("Selected", panel->fingerprints);
        panel->referenceFingerprintRow = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
        panel->referenceFingerprint = VectorPanel::fingerprintStrip("Pinned reference", panel->referenceFingerprintRow);
        gtk_box_append(GTK_BOX(panel->fingerprints), panel->referenceFingerprintRow);
        gtk_box_append(GTK_BOX(samplePane), panel->fingerprints);
        g_signal_connect(panel->pin, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            if (auto row = panel->anchor()) panel->pinnedRow = static_cast<size_t>(row - panel->inspection.rows.rows.data());
            panel->refreshPin();
            panel->owner->scheduleVectorInvestigation(panel);
        }), handle);
        g_signal_connect(panel->clearPin, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            panel->pinnedRow.reset();
            panel->refreshPin();
            panel->owner->scheduleVectorInvestigation(panel);
        }), handle);
        gtk_paned_set_start_child(GTK_PANED(split), samplePane);
        auto neighborPane = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        gtk_box_append(GTK_BOX(neighborPane), label("Exact nearest neighbors"));
        gtk_box_append(GTK_BOX(neighborPane), label("Paste vector JSON"));
        panel->pastedVector = gtk_text_view_new();
        gtk_text_view_set_monospace(GTK_TEXT_VIEW(panel->pastedVector), true);
        gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(panel->pastedVector), GTK_WRAP_CHAR);
        gtk_widget_set_tooltip_text(panel->pastedVector, "Search the selected embedding space using a pasted vector.");
        gtk_accessible_update_property(GTK_ACCESSIBLE(panel->pastedVector), GTK_ACCESSIBLE_PROPERTY_LABEL, "Paste vector JSON", -1);
        auto seedScroll = gtk_scrolled_window_new();
        gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(seedScroll), 56);
        gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(seedScroll), panel->pastedVector);
        gtk_box_append(GTK_BOX(neighborPane), seedScroll);
        auto actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        const char* metrics[] = {"Cosine distance", "L2 distance", "Negative inner product", nullptr};
        panel->metric = gtk_drop_down_new_from_strings(metrics);
        panel->find = gtk_button_new_with_label("Find neighbors");
        panel->exploreNeighbors = gtk_button_new_with_label("Explore results");
        gtk_widget_set_sensitive(panel->exploreNeighbors, false);
        gtk_box_append(GTK_BOX(actions), panel->find);
        gtk_box_append(GTK_BOX(actions), panel->exploreNeighbors);
        g_signal_connect(panel->exploreNeighbors, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            panel->owner->exploreVectorNeighbors(panel);
        }), handle);
        gtk_box_append(GTK_BOX(neighborPane), actions);
        panel->neighbors = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
        gtk_box_append(GTK_BOX(neighborPane), scroller(panel->neighbors));
        g_signal_connect(gtk_text_view_get_buffer(GTK_TEXT_VIEW(panel->pastedVector)), "changed",
                G_CALLBACK(+[](GtkTextBuffer*, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            panel->clearNeighbors();
            panel->refreshFind();
            panel->owner->scheduleVectorInvestigation(panel);
        }), handle);
        auto rightPane = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        const char* displays[] = {"Nearest rows", "Constellation", "PCA atlas", "Similarity matrix", "Search experiments", nullptr};
        panel->display = gtk_drop_down_new_from_strings(displays);
        panel->findInView = gtk_button_new_with_label("Find neighbors in view");
        gtk_widget_set_visible(panel->findInView, false);
        g_signal_connect(panel->findInView, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            auto mode = gtk_drop_down_get_selected(GTK_DROP_DOWN(panel->display));
            if (mode > 0 && mode < 4) panel->owner->findVectorNeighbors(panel, mode);
        }), handle);
        const char* defaultColors[] = {"Single color", nullptr};
        panel->colorPicker = gtk_drop_down_new_from_strings(defaultColors);
        gtk_accessible_update_property(GTK_ACCESSIBLE(panel->colorPicker), GTK_ACCESSIBLE_PROPERTY_LABEL, "Color by", -1);
        gtk_widget_set_visible(panel->colorPicker, false);
        panel->details = gtk_stack_new();
        gtk_widget_set_vexpand(panel->details, true);
        panel->visualization = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        panel->experiments = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        panel->quality = gtk_button_new_with_label("Check search quality");
        panel->qualityOutput = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        panel->targetSpace = gtk_drop_down_new(nullptr, nullptr);
        gtk_accessible_update_property(GTK_ACCESSIBLE(panel->targetSpace), GTK_ACCESSIBLE_PROPERTY_LABEL, "Other embedding space", -1);
        panel->loadMatches = gtk_button_new_with_label("Find matching embeddings");
        panel->counterpart = gtk_drop_down_new(nullptr, nullptr);
        gtk_accessible_update_property(GTK_ACCESSIBLE(panel->counterpart), GTK_ACCESSIBLE_PROPERTY_LABEL, "Matching embedding", -1);
        panel->compare = gtk_button_new_with_label("Compare nearest records");
        panel->pipelineOutput = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        for (auto widget : {panel->quality, panel->qualityOutput, gtk_separator_new(GTK_ORIENTATION_HORIZONTAL),
                            label("Compare pipelines"), panel->targetSpace, panel->loadMatches, panel->counterpart,
                            panel->compare, panel->pipelineOutput}) gtk_box_append(GTK_BOX(panel->experiments), widget);
        gtk_stack_add_named(GTK_STACK(panel->details), neighborPane, "neighbors");
        gtk_stack_add_named(GTK_STACK(panel->details), panel->visualization, "visualization");
        gtk_stack_add_named(GTK_STACK(panel->details), scroller(panel->experiments), "experiments");
        auto displayActions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        gtk_box_append(GTK_BOX(displayActions), panel->display);
        gtk_box_append(GTK_BOX(displayActions), panel->metric);
        gtk_box_append(GTK_BOX(displayActions), panel->findInView);
        gtk_box_append(GTK_BOX(displayActions), panel->colorPicker);
        gtk_box_append(GTK_BOX(rightPane), displayActions);
        gtk_box_append(GTK_BOX(rightPane), panel->details);
        gtk_paned_set_end_child(GTK_PANED(split), rightPane);
        panel->notice = label("Choose a column to inspect.");
        gtk_label_set_wrap(GTK_LABEL(panel->notice), true);
        gtk_box_append(GTK_BOX(root), panel->notice);
        panel->resetExperiments();
        panel->busy(false);
        g_signal_connect(panel->quality, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            panel->owner->checkVectorQuality(panel);
        }), handle);
        g_signal_connect(panel->loadMatches, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            panel->owner->loadVectorCounterparts(panel);
        }), handle);
        g_signal_connect(panel->compare, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            panel->owner->compareVectorPipelines(panel);
        }), handle);
        g_signal_connect(panel->targetSpace, "notify::selected", G_CALLBACK(+[](GObject*, GParamSpec*, gpointer data) {
            (*static_cast<PanelRef*>(data))->setCandidates();
        }), handle);
        g_signal_connect(panel->counterpart, "notify::selected", G_CALLBACK(+[](GObject*, GParamSpec*, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            panel->clearOutput(panel->pipelineOutput);
            panel->refreshExperiments();
        }), handle);
        g_signal_connect(panel->load, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            panel->owner->inspectVectors(panel);
        }), handle);
        g_signal_connect(panel->health, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            panel->owner->loadVectorHealth(panel);
        }), handle);
        g_signal_connect(panel->find, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            panel->owner->findVectorNeighbors(panel);
        }), handle);
        g_signal_connect(panel->sample, "row-selected", G_CALLBACK(+[](GtkListBox*, GtkListBoxRow* row, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            if (row) {
                const auto index = gtk_list_box_row_get_index(row);
                if (panel->focusedRow && *panel->focusedRow != index) {
                    if (panel->focusHistory.size() == 50) panel->focusHistory.erase(panel->focusHistory.begin());
                    panel->focusHistory.push_back(*panel->focusedRow);
                }
                panel->focusedRow = index;
            } else panel->focusedRow.reset();
            gtk_widget_set_sensitive(panel->previousFocus, !panel->working && !panel->focusHistory.empty());
            gtk_menu_button_set_popover(GTK_MENU_BUTTON(panel->metadataButton), nullptr);
            if (row && gtk_text_buffer_get_char_count(gtk_text_view_get_buffer(GTK_TEXT_VIEW(panel->pastedVector))) > 0)
                gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(panel->pastedVector)), "", 0);
            panel->refreshFind();
            panel->clearNeighbors();
            panel->resetExperiments();
            panel->refreshPin();
            panel->owner->scheduleVectorInvestigation(panel);
            if (row) panel->owner->updateVectorLens(panel);
        }), handle);
        g_signal_connect(panel->metric, "notify::selected", G_CALLBACK(+[](GObject*, GParamSpec*, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            panel->clearNeighbors();
            panel->clearOutput(panel->qualityOutput);
            panel->clearOutput(panel->pipelineOutput);
            panel->owner->scheduleVectorInvestigation(panel);
        }), handle);
        g_signal_connect(panel->search, "changed", G_CALLBACK(+[](GtkEditable*, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            panel->clearNeighbors();
            panel->clearOutput(panel->qualityOutput);
            panel->owner->scheduleVectorInvestigation(panel);
        }), handle);
        g_signal_connect(panel->display, "notify::selected", G_CALLBACK(+[](GObject*, GParamSpec*, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            panel->owner->scheduleVectorInvestigation(panel);
            panel->owner->updateVectorLens(panel);
        }), handle);
        g_signal_connect(panel->colorPicker, "notify::selected", G_CALLBACK(+[](GObject*, GParamSpec*, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            if (panel->changing) return;
            const auto index = gtk_drop_down_get_selected(GTK_DROP_DOWN(panel->colorPicker));
            panel->colorBy = index > 0 && index <= panel->colorKeys.size() ? panel->colorKeys[index - 1] : "";
            panel->owner->scheduleVectorInvestigation(panel);
            panel->owner->updateVectorLens(panel);
        }), handle);
        g_signal_connect(panel->column, "notify::selected", G_CALLBACK(+[](GObject*, GParamSpec*, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            if (panel->changing) return;
            panel->changing = true;
            panel->colorBy.clear();
            panel->inspection = {};
            auto names = gtk_string_list_new(nullptr);
            gtk_string_list_append(names, "All spaces");
            gtk_drop_down_set_model(GTK_DROP_DOWN(panel->scope), G_LIST_MODEL(names));
            g_object_unref(names);
            auto labels = gtk_string_list_new(nullptr);
            gtk_string_list_append(labels, "Automatic labels");
            gtk_drop_down_set_model(GTK_DROP_DOWN(panel->labels), G_LIST_MODEL(labels));
            g_object_unref(labels);
            gtk_widget_set_sensitive(panel->labels, false);
            panel->clear();
            panel->changing = false;
            panel->busy(panel->working);
        }), handle);
        g_signal_connect(panel->scope, "notify::selected", G_CALLBACK(+[](GObject*, GParamSpec*, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            if (!panel->changing) panel->clear();
        }), handle);
        g_signal_connect(panel->labels, "notify::selected", G_CALLBACK(+[](GObject*, GParamSpec*, gpointer data) {
            auto panel = *static_cast<PanelRef*>(data);
            if (!panel->changing) panel->owner->inspectVectors(panel);
        }), handle);
        gtk_window_present(GTK_WINDOW(modal));
        if (!panel->profileID.empty()) {
            try {
                panel->investigations = store.vectorInvestigations(panel->profileID);
                if (panel->investigations.last) openVectorInvestigation(panel, *panel->investigations.last);
            } catch (const std::exception& error) {
                panel->investigationsWritable = false;
                gtk_label_set_text(GTK_LABEL(panel->notice), ("Could not read saved investigations. " + std::string(error.what())).c_str());
            }
        }
        return modal;
    }

    void updateVectorLens(const std::shared_ptr<VectorPanel>& panel) {
        if (busy) return;
        auto mode = gtk_drop_down_get_selected(GTK_DROP_DOWN(panel->display));
        gtk_widget_set_visible(panel->findInView, mode > 0 && mode < 4);
        gtk_widget_set_visible(panel->colorPicker, (mode == 1 || mode == 2) && !panel->colorKeys.empty());
        gtk_stack_set_visible_child_name(GTK_STACK(panel->details), mode == 0 ? "neighbors" : mode == 4 ? "experiments" : "visualization");
        while (auto child = gtk_widget_get_first_child(panel->visualization)) gtk_box_remove(GTK_BOX(panel->visualization), child);
        if (mode == 0 || mode == 4) return;
        auto row = gtk_list_box_get_selected_row(GTK_LIST_BOX(panel->sample));
        if (!row) {
            gtk_box_append(GTK_BOX(panel->visualization), label("Select an embedding to explore the sample."));
            return;
        }
        auto anchor = static_cast<size_t>(gtk_list_box_row_get_index(row));
        const auto& sample = panel->inspection.rows.rows;
        if (anchor >= sample.size()) return;
        auto rows = std::make_shared<const std::vector<std::vector<std::string>>>(sample);
        std::shared_ptr<const VectorColorGroups::Grouping> groups;
        if (const auto grouping = panel->colors.fields.find(panel->colorBy); grouping != panel->colors.fields.end())
            groups = std::make_shared<const VectorColorGroups::Grouping>(grouping->second);
        auto computed = std::make_shared<std::optional<VectorLens>>();
        panel->busy(true);
        gtk_box_append(GTK_BOX(panel->visualization), label("Computing sample analysis…"));
        perform({}, [rows, computed, anchor](const auto&, const auto&) {
            Result outcome;
            try { computed->emplace(*rows, anchor); }
            catch (const std::exception& error) { outcome.rows = {{error.what()}}; }
            return outcome;
        }, [panel, rows, computed, mode, anchor, groups](Result outcome) {
            if (!panel->alive()) return;
            panel->busy(false);
            gtk_box_remove(GTK_BOX(panel->visualization), gtk_widget_get_first_child(panel->visualization));
            if (!*computed) {
                gtk_box_append(GTK_BOX(panel->visualization), label(outcome.rows.front().front()));
                return;
            }
            const auto& lens = computed->value();
            const auto& sample = *rows;
            if (mode == 3) {
                auto comparison = label(lens.matrix.empty() ? "Choose a nonzero vector to compare cosine similarity." :
                                                             "Pairwise cosine · choose a cell to compare");
                gtk_label_set_wrap(GTK_LABEL(comparison), true);
                gtk_box_append(GTK_BOX(panel->visualization), comparison);
                auto grid = gtk_grid_new();
                gtk_grid_set_column_spacing(GTK_GRID(grid), 3);
                gtk_grid_set_row_spacing(GTK_GRID(grid), 3);
                for (size_t i = 0; i < lens.matrix.size(); ++i) {
                    auto left = sample[lens.neighbors[i].row][0];
                    auto heading = label(std::to_string(i + 1) + "  " + left);
                    gtk_label_set_max_width_chars(GTK_LABEL(heading), 20);
                    gtk_label_set_ellipsize(GTK_LABEL(heading), PANGO_ELLIPSIZE_END);
                    gtk_grid_attach(GTK_GRID(grid), heading, 0, i + 1, 1, 1);
                    gtk_grid_attach(GTK_GRID(grid), label(std::to_string(i + 1)), i + 1, 0, 1, 1);
                    for (size_t j = 0; j < lens.matrix[i].size(); ++j) {
                        char score[32];
                        g_ascii_formatd(score, sizeof score, "%.3f", lens.matrix[i][j]);
                        auto caption = left + " ↔ " + sample[lens.neighbors[j].row][0] + " · " + score;
                        auto cell = gtk_button_new_with_label(score);
                        gtk_widget_set_tooltip_text(cell, caption.c_str());
                        gtk_accessible_update_property(GTK_ACCESSIBLE(cell), GTK_ACCESSIBLE_PROPERTY_LABEL, caption.c_str(), -1);
                        g_object_set_data_full(G_OBJECT(cell), "comparison", g_strdup(caption.c_str()), g_free);
                        g_signal_connect(cell, "clicked", G_CALLBACK(+[](GtkButton* button, gpointer data) {
                            auto description = static_cast<const char*>(g_object_get_data(G_OBJECT(button), "comparison"));
                            gtk_label_set_text(GTK_LABEL(data), description);
                        }), comparison);
                        gtk_grid_attach(GTK_GRID(grid), cell, j + 1, i + 1, 1, 1);
                    }
                }
                gtk_box_append(GTK_BOX(panel->visualization), scroller(grid));
                return;
            }
            auto plot = gtk_drawing_area_new();
            gtk_widget_set_vexpand(plot, true);
            gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(plot), 220);
            auto caption = mode == 2 ? "PC1 × PC2 · " + std::to_string(lens.points.size()) + " comparable rows · " +
                std::to_string(static_cast<int>(std::round(lens.variance * 100))) + "% variance" :
                "Cosine similarity · " + sample[anchor][0] + " · nearest 6 in the loaded sample";
            gtk_box_append(GTK_BOX(panel->visualization), label(caption));
            if (groups) {
                auto legend = gtk_flow_box_new();
                gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(legend), GTK_SELECTION_NONE);
                gtk_flow_box_set_column_spacing(GTK_FLOW_BOX(legend), 6);
                for (size_t index = 0; index < groups->values.size(); ++index) {
                    const auto& value = groups->values[index];
                    std::unique_ptr<char, decltype(&g_free)> escaped(g_markup_escape_text(value ? value->c_str() : "Missing", -1), g_free);
                    auto item = label("");
                    const auto markup = std::string("<span foreground=\"") + vectorGroupColor(value.has_value(), index) + "\">●</span> " + escaped.get();
                    gtk_label_set_markup(GTK_LABEL(item), markup.c_str());
                    gtk_label_set_max_width_chars(GTK_LABEL(item), 24);
                    gtk_label_set_ellipsize(GTK_LABEL(item), PANGO_ELLIPSIZE_END);
                    gtk_widget_set_tooltip_text(item, value ? value->c_str() : "Missing");
                    gtk_flow_box_append(GTK_FLOW_BOX(legend), item);
                }
                gtk_box_append(GTK_BOX(panel->visualization), legend);
            }
            struct Plot {
                std::shared_ptr<std::optional<VectorLens>> lens;
                std::shared_ptr<const VectorColorGroups::Grouping> groups;
                std::shared_ptr<const std::vector<std::vector<std::string>>> rows;
                size_t anchor;
                bool atlas;
                double extent = 1e-30;
                GtkWidget *area{}, *viewport{}, *list{}, *summary{}, *clear{};
                double baseWidth = 0, baseHeight = 0;
                bool selecting = false;
                std::optional<std::array<double, 4>> drag;
                std::optional<std::vector<size_t>> selection;

                std::pair<double, double> position(const VectorLens::Point& point, int width, int height) const {
                    const double scale = .42 * std::min(width, height) / extent;
                    return {width / 2.0 + point.x * scale, height / 2.0 - point.y * scale};
                }

                void showSelection() const {
                    std::string text;
                    if (selection) {
                        text = std::to_string(selection->size()) + " embeddings selected";
                        for (size_t i = 0; i < std::min<size_t>(15, selection->size()); ++i) {
                            const auto& title = (*rows)[(*selection)[i]][0];
                            text += "\n" + title;
                        }
                    } else if (selecting) text = "Drag over the map to select embeddings.";
                    gtk_label_set_text(GTK_LABEL(summary), text.c_str());
                    gtk_widget_set_visible(summary, !text.empty());
                    gtk_widget_set_sensitive(clear, selection.has_value());
                    gtk_widget_queue_draw(area);
                }

                void focus(size_t row) const {
                    gtk_list_box_select_row(GTK_LIST_BOX(list), gtk_list_box_get_row_at_index(GTK_LIST_BOX(list), row));
                }
            };
            auto state = new Plot{computed, groups, rows, anchor, mode == 2};
            state->area = plot;
            state->list = panel->sample;
            g_object_set_data_full(G_OBJECT(plot), "vector-plot", state, +[](gpointer data) { delete static_cast<Plot*>(data); });
            if (state->atlas) {
                for (const auto& point : lens.points) state->extent = std::max({state->extent, std::abs(point.x), std::abs(point.y)});
                auto controls = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
                auto region = gtk_toggle_button_new_with_label("Select region");
                auto clear = gtk_button_new_with_label("Clear selection");
                gtk_widget_set_sensitive(clear, false);
                auto zoom = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 1, 4, .25);
                gtk_widget_set_hexpand(zoom, true);
                gtk_scale_set_draw_value(GTK_SCALE(zoom), true);
                gtk_scale_set_digits(GTK_SCALE(zoom), 2);
                gtk_accessible_update_property(GTK_ACCESSIBLE(zoom), GTK_ACCESSIBLE_PROPERTY_LABEL, "Atlas zoom", -1);
                auto reset = gtk_button_new_with_label("Reset zoom");
                for (auto control : {region, clear, zoom, reset}) gtk_box_append(GTK_BOX(controls), control);
                gtk_box_append(GTK_BOX(panel->visualization), controls);
                auto viewport = scroller(plot);
                gtk_widget_set_size_request(viewport, -1, 160);
                gtk_box_append(GTK_BOX(panel->visualization), viewport);
                auto summary = label("");
                gtk_label_set_selectable(GTK_LABEL(summary), true);
                gtk_label_set_wrap(GTK_LABEL(summary), true);
                auto summaryScroll = gtk_scrolled_window_new();
                gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(summaryScroll), true);
                gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(summaryScroll), 90);
                gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(summaryScroll), summary);
                gtk_box_append(GTK_BOX(panel->visualization), summaryScroll);
                gtk_widget_set_visible(summary, false);
                state->viewport = viewport;
                state->summary = summary;
                state->clear = clear;
                g_signal_connect_object(region, "toggled", G_CALLBACK(+[](GtkToggleButton* button, GtkWidget* area) {
                    auto plot = static_cast<Plot*>(g_object_get_data(G_OBJECT(area), "vector-plot"));
                    plot->selecting = gtk_toggle_button_get_active(button);
                    plot->drag.reset();
                    plot->showSelection();
                }), plot, G_CONNECT_DEFAULT);
                g_signal_connect_object(clear, "clicked", G_CALLBACK(+[](GtkButton*, GtkWidget* area) {
                    auto plot = static_cast<Plot*>(g_object_get_data(G_OBJECT(area), "vector-plot"));
                    plot->selection.reset();
                    plot->showSelection();
                }), plot, G_CONNECT_DEFAULT);
                g_signal_connect_object(reset, "clicked", G_CALLBACK(+[](GtkButton*, GtkRange* zoom) {
                    gtk_range_set_value(zoom, 1);
                }), zoom, G_CONNECT_DEFAULT);
                g_signal_connect_object(zoom, "value-changed", G_CALLBACK(+[](GtkRange* range, GtkWidget* area) {
                    auto plot = static_cast<Plot*>(g_object_get_data(G_OBJECT(area), "vector-plot"));
                    const auto scale = gtk_range_get_value(range);
                    if (plot->baseWidth == 0 || scale == 1) {
                        plot->baseWidth = std::max(240, gtk_widget_get_width(plot->viewport));
                        plot->baseHeight = std::max(160, gtk_widget_get_height(plot->viewport));
                    }
                    gtk_drawing_area_set_content_width(GTK_DRAWING_AREA(area), scale == 1 ? 0 : plot->baseWidth * scale);
                    gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(area), scale == 1 ? 160 : plot->baseHeight * scale);
                }), plot, G_CONNECT_DEFAULT);
                auto click = gtk_gesture_click_new();
                gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), GDK_BUTTON_PRIMARY);
                g_signal_connect(click, "released", G_CALLBACK(+[](GtkGestureClick*, int, double x, double y, gpointer data) {
                    auto plot = static_cast<Plot*>(data);
                    if (plot->selecting) return;
                    const auto width = gtk_widget_get_width(plot->area);
                    const auto height = gtk_widget_get_height(plot->area);
                    std::optional<size_t> nearest;
                    double limit = 9;
                    for (const auto& point : plot->lens->value().points) {
                        const auto position = plot->position(point, width, height);
                        const auto distance = std::hypot(position.first - x, position.second - y);
                        if (distance < limit) { nearest = point.row; limit = distance; }
                    }
                    if (!nearest) return;
                    plot->selection.reset();
                    plot->showSelection();
                    plot->focus(*nearest);
                }), state);
                gtk_widget_add_controller(plot, GTK_EVENT_CONTROLLER(click));
                auto drag = gtk_gesture_drag_new();
                gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(drag), GDK_BUTTON_PRIMARY);
                g_signal_connect(drag, "drag-begin", G_CALLBACK((+[](GtkGestureDrag* gesture, double x, double y, gpointer data) {
                    auto plot = static_cast<Plot*>(data);
                    if (!plot->selecting) {
                        gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_DENIED);
                        return;
                    }
                    plot->drag = std::array{x, y, x, y};
                })), state);
                g_signal_connect(drag, "drag-update", G_CALLBACK(+[](GtkGestureDrag*, double x, double y, gpointer data) {
                    auto plot = static_cast<Plot*>(data);
                    if (!plot->drag) return;
                    (*plot->drag)[2] = (*plot->drag)[0] + x;
                    (*plot->drag)[3] = (*plot->drag)[1] + y;
                    gtk_widget_queue_draw(plot->area);
                }), state);
                g_signal_connect(drag, "drag-end", G_CALLBACK(+[](GtkGestureDrag*, double x, double y, gpointer data) {
                    auto plot = static_cast<Plot*>(data);
                    if (!plot->drag) return;
                    const auto startX = (*plot->drag)[0];
                    const auto startY = (*plot->drag)[1];
                    plot->drag.reset();
                    if (std::hypot(x, y) < 3) { gtk_widget_queue_draw(plot->area); return; }
                    const auto width = gtk_widget_get_width(plot->area);
                    const auto height = gtk_widget_get_height(plot->area);
                    std::vector<size_t> selected;
                    for (const auto& point : plot->lens->value().points) {
                        const auto position = plot->position(point, width, height);
                        if (position.first >= std::min(startX, startX + x) && position.first <= std::max(startX, startX + x) &&
                            position.second >= std::min(startY, startY + y) && position.second <= std::max(startY, startY + y))
                            selected.push_back(point.row);
                    }
                    if (selected.size() == 1) {
                        plot->selection.reset();
                        plot->showSelection();
                        plot->focus(selected.front());
                    } else {
                        plot->selection = std::move(selected);
                        plot->showSelection();
                    }
                }), state);
                gtk_widget_add_controller(plot, GTK_EVENT_CONTROLLER(drag));
            } else {
                gtk_box_append(GTK_BOX(panel->visualization), plot);
            }
            gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(plot), +[](GtkDrawingArea* area, cairo_t* cr, int w, int h, gpointer data) {
                auto& plot = *static_cast<Plot*>(data);
                const auto& lens = plot.lens->value();
                GdkRGBA foreground;
                gtk_widget_get_color(GTK_WIDGET(area), &foreground);
                const double cx = w / 2.0, cy = h / 2.0;
                auto dot = [&](double x, double y, size_t row) {
                    const bool focus = row == plot.anchor;
                    const bool highlighted = plot.selection ? std::ranges::find(*plot.selection, row) != plot.selection->end() : focus;
                    const auto alpha = !plot.selection || highlighted ? 1.0 : .35;
                    if (plot.groups && row < plot.groups->rowGroups.size()) {
                        const auto bucket = plot.groups->rowGroups[row];
                        GdkRGBA color;
                        gdk_rgba_parse(&color, vectorGroupColor(plot.groups->values[bucket].has_value(), bucket));
                        cairo_set_source_rgba(cr, color.red, color.green, color.blue, alpha);
                    } else cairo_set_source_rgba(cr, focus ? .92 : .19, focus ? .49 : .65, focus ? .22 : .64, alpha);
                    cairo_arc(cr, x, y, highlighted ? 6 : 4, 0, 2 * G_PI);
                    if (highlighted) {
                        cairo_fill_preserve(cr);
                        cairo_set_source_rgb(cr, foreground.red, foreground.green, foreground.blue);
                        cairo_set_line_width(cr, 1.5);
                        cairo_stroke(cr);
                    } else cairo_fill(cr);
                };
                cairo_set_source_rgba(cr, foreground.red, foreground.green, foreground.blue, .32);
                if (plot.atlas) {
                    cairo_move_to(cr, 0, cy); cairo_line_to(cr, w, cy);
                    cairo_move_to(cr, cx, 0); cairo_line_to(cr, cx, h); cairo_stroke(cr);
                    for (const auto& point : lens.points) {
                        const auto [x, y] = plot.position(point, w, h);
                        dot(x, y, point.row);
                    }
                    if (plot.drag) {
                        const auto [x, y, endX, endY] = *plot.drag;
                        cairo_rectangle(cr, std::min(x, endX), std::min(y, endY), std::abs(endX - x), std::abs(endY - y));
                        cairo_set_source_rgba(cr, .88, .52, .21, .18);
                        cairo_fill_preserve(cr);
                        cairo_set_source_rgba(cr, .88, .52, .21, .9);
                        cairo_set_line_width(cr, 1);
                        cairo_stroke(cr);
                    }
                } else {
                    const size_t count = lens.neighbors.empty() ? 0 : std::min<size_t>(6, lens.neighbors.size() - 1);
                    for (size_t i = 0; i < count; ++i) {
                        const double angle = 2 * G_PI * i / count;
                        const double x = cx + std::cos(angle) * w * .36, y = cy + std::sin(angle) * h * .36;
                        cairo_set_source_rgba(cr, foreground.red, foreground.green, foreground.blue, .45);
                        cairo_move_to(cr, cx, cy); cairo_line_to(cr, x, y); cairo_stroke(cr);
                        dot(x, y, lens.neighbors[i + 1].row);
                        cairo_set_source_rgb(cr, foreground.red, foreground.green, foreground.blue);
                        cairo_move_to(cr, x + 8, y + 4); cairo_show_text(cr, std::to_string(i + 1).c_str());
                    }
                    dot(cx, cy, plot.anchor);
                }
            }, state, nullptr);
            if (mode == 1 && lens.neighbors.size() < 2)
                gtk_box_append(GTK_BOX(panel->visualization), label("No comparable nonzero neighbors in this sample."));
            if (mode != 1 || lens.neighbors.size() < 2) return;
            for (size_t i = 1; i < std::min<size_t>(7, lens.neighbors.size()); ++i) {
                const auto& neighbor = lens.neighbors[i];
                char score[32];
                g_ascii_formatd(score, sizeof score, "%.3f", neighbor.cosine);
                auto item = gtk_button_new_with_label((std::to_string(i) + "  " + sample[neighbor.row][0] + " · " + score).c_str());
                g_object_set_data(G_OBJECT(item), "sample-row", GUINT_TO_POINTER(neighbor.row));
                g_signal_connect(item, "clicked", G_CALLBACK(+[](GtkButton* button, gpointer data) {
                    auto list = GTK_LIST_BOX(data);
                    auto index = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(button), "sample-row"));
                    gtk_list_box_select_row(list, gtk_list_box_get_row_at_index(list, index));
                }), panel->sample);
                gtk_box_append(GTK_BOX(panel->visualization), item);
            }
        }, {});
    }

    void showVectorMetadata(const std::shared_ptr<VectorPanel>& panel, GtkMenuButton* button) {
        const auto embedding = panel->anchor();
        if (busy || !embedding) return;
        const auto index = static_cast<size_t>(embedding - panel->inspection.rows.rows.data());
        if (index >= panel->colors.metadata.size() || panel->colors.metadata[index].empty()) return;
        const auto& metadata = panel->colors.metadata[index];
        auto root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        pad(root, 10);
        auto heading = label(embedding->front());
        gtk_label_set_wrap(GTK_LABEL(heading), true);
        gtk_widget_add_css_class(heading, "heading");
        gtk_box_append(GTK_BOX(root), heading);
        auto values = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        for (const auto& [key, title] : panel->inspection.labels) {
            const auto field = metadata.find(key);
            if (field == metadata.end()) continue;
            auto name = label(title);
            gtk_widget_add_css_class(name, "dim-label");
            gtk_box_append(GTK_BOX(values), name);
            auto value = label(field->second.displayText());
            gtk_label_set_wrap_mode(GTK_LABEL(value), PANGO_WRAP_WORD_CHAR);
            gtk_label_set_wrap(GTK_LABEL(value), true);
            gtk_label_set_selectable(GTK_LABEL(value), true);
            gtk_box_append(GTK_BOX(values), value);
        }
        auto scroll = scroller(values);
        gtk_widget_set_size_request(scroll, 310, 240);
        gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
        gtk_box_append(GTK_BOX(root), scroll);
        auto popover = gtk_popover_new();
        gtk_popover_set_child(GTK_POPOVER(popover), root);
        gtk_menu_button_set_popover(button, popover);
    }

    void loadVectorHealth(const std::shared_ptr<VectorPanel>& panel) {
        const auto columnIndex = gtk_drop_down_get_selected(GTK_DROP_DOWN(panel->column));
        if (busy || uri.empty() || columnIndex >= panel->columns.size()) return;
        const auto column = panel->columns[columnIndex];
        if (!column.canExplore()) return;
        const auto space = gtk_drop_down_get_selected(GTK_DROP_DOWN(panel->scope));
        const bool selected = space > 0 && space <= panel->inspection.scopes.rows.size();
        const auto key = selected ? panel->inspection.scopes.rows[space - 1][0] : std::string{};
        auto scopeLabel = selected ? panel->inspection.scopes.rows[space - 1][1] : "All spaces";
        if (scopeLabel.empty()) scopeLabel = "Unlabeled space";
        auto report = std::make_shared<VectorColumnHealth>();
        panel->busy(true);
        gtk_label_set_text(GTK_LABEL(panel->notice), "Reading column health…");
        perform(uri, [report, key, column](const auto& address, const auto& credential) {
            Result outcome;
            try { *report = Database(address, credential).vectorHealth(column, key); }
            catch (const std::exception& error) { outcome.rows = {{error.what()}}; }
            return outcome;
        }, [this, panel, report, column, scopeLabel](Result outcome) {
            if (!panel->alive()) return;
            panel->busy(false);
            if (!outcome.rows.empty()) {
                gtk_label_set_text(GTK_LABEL(panel->notice), outcome.rows.front().front().c_str());
                return;
            }
            gtk_label_set_text(GTK_LABEL(panel->notice), "Column health snapshot ready.");
            showVectorHealth(panel, column, scopeLabel, *report);
        }, password);
    }

    void showVectorHealth(const std::shared_ptr<VectorPanel>& panel, const VectorColumnInfo& column,
                          const std::string& scope, const VectorColumnHealth& report) {
        auto parent = static_cast<GtkWindow*>(g_weak_ref_get(&panel->window));
        if (!parent) return;
        auto modal = GTK_WINDOW(queryWindow("Column health", 640, report.spaces.size() > 1 ? 465 : 260));
        gtk_window_set_transient_for(modal, parent);
        g_object_unref(parent);
        auto root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 9);
        pad(root, 16);
        gtk_window_set_child(modal, root);
        auto heading = label("Column health");
        gtk_widget_add_css_class(heading, "title-2");
        gtk_box_append(GTK_BOX(root), heading);
        gtk_box_append(GTK_BOX(root), label(column.label() + " · Read-only snapshot"));
        auto facts = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 15);
        gtk_box_set_homogeneous(GTK_BOX(facts), true);
        auto fact = [&](const std::string& name, const std::string& value) {
            auto tile = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
            gtk_box_append(GTK_BOX(tile), label(name));
            auto metric = label(value);
            gtk_widget_add_css_class(metric, "heading");
            gtk_box_append(GTK_BOX(tile), metric);
            gtk_box_append(GTK_BOX(facts), tile);
        };
        auto decimal = [](double value, const char* format) {
            char buffer[G_ASCII_DTOSTR_BUF_SIZE];
            return std::string(g_ascii_formatd(buffer, sizeof buffer, format, value));
        };
        const auto counts = report.linked ? report.linked->counts : report.totals;
        fact("Coverage", counts.rows ? decimal(100.0 * counts.embedded / counts.rows, "%.1f") + "%" : "—");
        fact("Missing", std::to_string(counts.missing()));
        fact("Zero vectors", report.sampleCount ? std::to_string(report.zeroCount) : "—");
        fact("Norm range", report.norms ? decimal(report.norms->first, "%.3f") + "–" + decimal(report.norms->second, "%.3f") : "—");
        gtk_box_append(GTK_BOX(root), facts);
        if (report.linked) {
            auto context = label(std::to_string(counts.embedded) + " of " + std::to_string(counts.rows) + " rows in " +
                report.linked->relation + " have an embedding in " + scope + ". Each linked record counts once.");
            gtk_label_set_wrap(GTK_LABEL(context), true);
            gtk_box_append(GTK_BOX(root), context);
        }
        gtk_box_append(GTK_BOX(root), label("Whole column · " + std::to_string(report.totals.rows) + " rows · " +
            std::to_string(report.totals.embedded) + " embedded · " + std::to_string(report.totals.missing()) + " missing"));
        auto sample = scope + " · " + std::to_string(report.sampleCount) + " vectors sampled (up to 500)";
        for (const auto& [dimensions, count] : report.dimensions)
            sample += " · " + std::to_string(dimensions) + "D: " + std::to_string(count);
        auto sampleLabel = label(sample);
        gtk_label_set_wrap(GTK_LABEL(sampleLabel), true);
        gtk_box_append(GTK_BOX(root), sampleLabel);
        if (report.spaces.size() > 1) {
            gtk_box_append(GTK_BOX(root), label("Embedding sets"));
            auto spaces = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
            for (const auto& space : report.spaces) {
                auto row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
                auto summary = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
                gtk_widget_set_hexpand(summary, true);
                gtk_box_append(GTK_BOX(summary), label(space.label));
                gtk_box_append(GTK_BOX(summary), label(std::to_string(space.counts.rows) + " rows · " + std::to_string(space.counts.embedded) + " embedded · " +
                    std::to_string(space.counts.missing()) + " missing"));
                auto bar = gtk_progress_bar_new();
                gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(bar), static_cast<double>(space.counts.rows) / report.spaces.front().counts.rows);
                gtk_box_append(GTK_BOX(summary), bar);
                gtk_box_append(GTK_BOX(row), summary);
                auto explore = actionButton(row, "Explore", [this, panel, modal, key = space.key] {
                    gtk_window_destroy(modal);
                    gtk_editable_set_text(GTK_EDITABLE(panel->search), "");
                    inspectVectors(panel, {}, key);
                });
                gtk_widget_set_valign(explore, GTK_ALIGN_CENTER);
                gtk_widget_set_sensitive(explore, space.counts.embedded > 0);
                gtk_box_append(GTK_BOX(spaces), row);
            }
            gtk_box_append(GTK_BOX(root), scroller(spaces));
        }
        auto close = actionButton(root, "Close", [modal] { gtk_window_destroy(modal); });
        gtk_widget_set_halign(close, GTK_ALIGN_END);
        gtk_window_present(modal);
    }

    void inspectVectors(const std::shared_ptr<VectorPanel>& panel, std::optional<VectorInvestigation> restore = {},
                        std::optional<std::string> requestedScope = {}) {
        const auto columnIndex = gtk_drop_down_get_selected(GTK_DROP_DOWN(panel->column));
        if (busy || columnIndex >= panel->columns.size() || !panel->columns[columnIndex].canExplore()) return;
        auto column = panel->columns[columnIndex];
        auto index = gtk_drop_down_get_selected(GTK_DROP_DOWN(panel->scope));
        auto scope = requestedScope ? *requestedScope : restore ? restore->scope :
            index > 0 && index <= panel->inspection.scopes.rows.size() ? panel->inspection.scopes.rows[index - 1][0] : "";
        const auto choice = gtk_drop_down_get_selected(GTK_DROP_DOWN(panel->labels));
        const auto labelChoice = choice > 0 && choice <= panel->inspection.labels.size() ? panel->inspection.labels[choice - 1].first : std::string{};
        std::string search = gtk_editable_get_text(GTK_EDITABLE(panel->search));
        auto inspected = std::make_shared<VectorInspection>();
        panel->busy(true);
        gtk_label_set_text(GTK_LABEL(panel->notice), "Reading vector coverage and sample…");
        perform(uri, [column, scope, search, inspected, restore, labelChoice](const auto& address, const auto& credential) {
            Result outcome;
            try { *inspected = Database(address, credential).vectorInspect(column, scope, search, restore ? &*restore : nullptr, labelChoice); }
            catch (const std::exception& error) { outcome.rows = {{error.what()}}; }
            return outcome;
        }, [this, panel, inspected, restore](Result result) {
            if (!panel->alive()) return;
            panel->clear();
            if (!result.rows.empty()) {
                gtk_label_set_text(GTK_LABEL(panel->notice), result.rows.front().front().c_str());
                panel->busy(false);
                return;
            }
            panel->inspection = std::move(*inspected);
            if (panel->inspection.ranked && restore) panel->rankedSearch = restore->rankedSearch;
            panel->sampleLoaded = true;
            panel->changing = true;
            auto names = gtk_string_list_new(nullptr);
            gtk_string_list_append(names, "All spaces");
            guint index = 0, position = 0;
            for (const auto& entry : panel->inspection.scopes.rows) {
                gtk_string_list_append(names, entry[1].empty() ? "Unlabeled space" : entry[1].c_str());
                ++position;
                if (entry[0] == panel->inspection.appliedScope) index = position;
            }
            gtk_drop_down_set_model(GTK_DROP_DOWN(panel->scope), G_LIST_MODEL(names));
            gtk_drop_down_set_selected(GTK_DROP_DOWN(panel->scope), index);
            g_object_unref(names);
            auto labels = gtk_string_list_new(nullptr);
            gtk_string_list_append(labels, "Automatic labels");
            guint appliedLabel = 0;
            for (guint index = 0; index < panel->inspection.labels.size(); ++index) {
                const auto& [key, title] = panel->inspection.labels[index];
                gtk_string_list_append(labels, title.c_str());
                if (key == panel->inspection.appliedLabel) appliedLabel = index + 1;
            }
            gtk_drop_down_set_model(GTK_DROP_DOWN(panel->labels), G_LIST_MODEL(labels));
            gtk_drop_down_set_selected(GTK_DROP_DOWN(panel->labels), appliedLabel);
            g_object_unref(labels);
            auto focus = populateVectorSample(*panel);
            panel->changing = false;
            if (panel->inspection.ranked) {
                gtk_label_set_text(GTK_LABEL(panel->sampleHeading), "Exact neighbors");
                if (!focus) focus = gtk_list_box_get_row_at_index(GTK_LIST_BOX(panel->sample), 0);
            }
            if (!panel->inspection.coverage.rows.empty()) {
                auto counts = panel->inspection.coverage.rows.front();
                gtk_label_set_text(GTK_LABEL(panel->coverage),
                    (counts[1] + " of " + counts[0] + " embedded · " + counts[2] + " missing").c_str());
            }
            if (!panel->inspection.notice.empty()) gtk_label_set_text(GTK_LABEL(panel->notice), panel->inspection.notice.c_str());
            else if (restore) gtk_label_set_text(GTK_LABEL(panel->notice), ("Restored " + restore->name + ".").c_str());
            else gtk_label_set_text(GTK_LABEL(panel->notice), panel->inspection.rows.truncated ?
                "Sample limited to 500 rows. Select an anchor to find neighbors in its space." :
                "Select an anchor to find neighbors in its space.");
            panel->busy(false);
            if (focus) gtk_list_box_select_row(GTK_LIST_BOX(panel->sample), focus);
            if (focus && restore && !restore->rankedSearch && restore->restoreNeighbors && panel->inspection.notice.empty())
                findVectorNeighbors(panel);
            scheduleVectorInvestigation(panel);
        }, password);
    }

    static GtkListBoxRow* applyVectorDimension(VectorPanel& panel, guint group) {
        const auto& rows = panel.dimensions[group].rows;
        gtk_list_box_invalidate_filter(GTK_LIST_BOX(panel.sample));
        if (!panel.inspection.ranked) {
            const auto heading = "Embeddings · " + std::to_string(rows.size()) + " of " +
                std::to_string(panel.inspection.rows.rows.size()) + " sampled";
            gtk_label_set_text(GTK_LABEL(panel.sampleHeading), heading.c_str());
        }
        return gtk_list_box_get_row_at_index(GTK_LIST_BOX(panel.sample), rows.front());
    }

    static GtkListBoxRow* populateVectorSample(VectorPanel& panel) {
        panel.colors = VectorColorGroups(panel.inspection.rows.rows);
        auto names = gtk_string_list_new(nullptr);
        gtk_string_list_append(names, "Single color");
        guint appliedColor = 0;
        for (const auto& [key, title] : panel.inspection.labels) {
            if (!panel.colors.fields.contains(key)) continue;
            panel.colorKeys.push_back(key);
            gtk_string_list_append(names, title.c_str());
            if (key == panel.colorBy) appliedColor = panel.colorKeys.size();
        }
        if (appliedColor == 0) panel.colorBy.clear();
        gtk_drop_down_set_model(GTK_DROP_DOWN(panel.colorPicker), G_LIST_MODEL(names));
        gtk_drop_down_set_selected(GTK_DROP_DOWN(panel.colorPicker), appliedColor);
        g_object_unref(names);
        const auto mode = gtk_drop_down_get_selected(GTK_DROP_DOWN(panel.display));
        gtk_widget_set_visible(panel.colorPicker, (mode == 1 || mode == 2) && !panel.colorKeys.empty());
        GtkListBoxRow* focus = nullptr;
        for (size_t i = 0; i < panel.inspection.rows.rows.size(); ++i) {
            const auto& row = panel.inspection.rows.rows[i];
            auto heading = panel.inspection.ranked ? std::to_string(i + 1) + ". " + row[0] + " · Distance " + row[6] : row[0];
            auto item = label(heading + "\n" + row[1]);
            gtk_label_set_ellipsize(GTK_LABEL(item), PANGO_ELLIPSIZE_END);
            pad(item, 6);
            gtk_list_box_append(GTK_LIST_BOX(panel.sample), item);
            if (row[3] == panel.inspection.restoredFocus) focus = gtk_list_box_get_row_at_index(GTK_LIST_BOX(panel.sample), i);
            if (row[3] == panel.inspection.restoredPin) panel.pinnedRow = i;
        }
        panel.dimensions = VectorLens::dimensions(panel.inspection.rows.rows);
        if (panel.dimensions.size() > 1) {
            auto sizes = gtk_string_list_new(nullptr);
            guint selected = 0;
            for (guint index = 0; index < panel.dimensions.size(); ++index) {
                const auto& group = panel.dimensions[index];
                const auto title = std::to_string(group.size) + "D · " + std::to_string(group.rows.size()) + " rows";
                gtk_string_list_append(sizes, title.c_str());
                if (focus && std::ranges::binary_search(group.rows, static_cast<size_t>(gtk_list_box_row_get_index(focus))))
                    selected = index;
            }
            gtk_drop_down_set_model(GTK_DROP_DOWN(panel.dimensionPicker), G_LIST_MODEL(sizes));
            g_object_unref(sizes);
            gtk_drop_down_set_selected(GTK_DROP_DOWN(panel.dimensionPicker), selected);
            gtk_widget_set_visible(panel.dimensionPicker, true);
            auto first = applyVectorDimension(panel, selected);
            if (!focus) focus = first;
        }
        return focus;
    }

    void exploreVectorNeighbors(const std::shared_ptr<VectorPanel>& panel, guint destination = 2) {
        if (busy || panel->working || panel->rankedNeighbors.rows.empty()) return;
        auto ranked = Database::vectorNeighborSample(panel->rankedNeighbors);
        const std::string coverage = gtk_label_get_text(GTK_LABEL(panel->coverage));
        auto search = std::move(panel->neighborSearch);
        panel->clear();
        panel->sampleLoaded = true;
        panel->inspection.rows = std::move(ranked);
        panel->inspection.ranked = true;
        panel->rankedSearch = std::move(search);
        panel->inspection.restoredFocus.clear();
        panel->inspection.restoredPin.clear();
        panel->changing = true;
        populateVectorSample(*panel);
        panel->changing = false;
        gtk_label_set_text(GTK_LABEL(panel->sampleHeading), "Exact neighbors");
        gtk_label_set_text(GTK_LABEL(panel->coverage), coverage.c_str());
        gtk_label_set_text(GTK_LABEL(panel->notice),
            ("Exploring " + std::to_string(panel->inspection.rows.rows.size()) + " exact neighbors ranked by distance.").c_str());
        gtk_drop_down_set_selected(GTK_DROP_DOWN(panel->display), destination);
        gtk_list_box_select_row(GTK_LIST_BOX(panel->sample), gtk_list_box_get_row_at_index(GTK_LIST_BOX(panel->sample), 0));
    }

    std::optional<VectorInvestigation> captureVectorInvestigation(const VectorPanel& panel, const std::string& name) const {
        auto index = gtk_drop_down_get_selected(GTK_DROP_DOWN(panel.column));
        if (!panel.sampleLoaded || index >= panel.columns.size()) return {};
        const auto& column = panel.columns[index];
        auto bookmark = [&](const std::vector<std::string>* row) -> std::optional<VectorBookmark> {
            if (!row || panel.inspection.primaryKey.empty() || (*row)[3] == "NULL") return {};
            return VectorBookmark{panel.inspection.primaryKey, (*row)[3]};
        };
        const auto pin = panel.pinnedRow && *panel.pinnedRow < panel.inspection.rows.rows.size() ?
            &panel.inspection.rows.rows[*panel.pinnedRow] : nullptr;
        return VectorInvestigation{"", name, column.schema, column.table, column.column, panel.inspection.appliedScope,
            gtk_editable_get_text(GTK_EDITABLE(panel.search)), static_cast<int>(gtk_drop_down_get_selected(GTK_DROP_DOWN(panel.display))),
            static_cast<int>(gtk_drop_down_get_selected(GTK_DROP_DOWN(panel.metric))), bookmark(panel.anchor()), bookmark(pin),
            !panel.rankedSearch && gtk_drop_down_get_selected(GTK_DROP_DOWN(panel.display)) == 0 &&
                panel.neighborsLoaded && !panel.hasPastedVector(),
            panel.inspection.appliedLabel, panel.colorBy, panel.rankedSearch};
    }

    void scheduleVectorInvestigation(const std::shared_ptr<VectorPanel>& panel) {
        if (panel->profileID.empty() || !panel->investigationsWritable) return;
        if (panel->investigationTimer) g_source_remove(panel->investigationTimer);
        using BookmarkOwner = std::weak_ptr<VectorPanel>;
        panel->investigationTimer = g_timeout_add_full(G_PRIORITY_DEFAULT, 300, +[](gpointer data) -> gboolean {
            if (auto panel = static_cast<BookmarkOwner*>(data)->lock()) {
                panel->investigationTimer = 0;
                if (!panel->working && panel->alive()) panel->owner->rememberVectorInvestigation(panel);
            }
            return G_SOURCE_REMOVE;
        }, new BookmarkOwner(panel), +[](gpointer data) { delete static_cast<BookmarkOwner*>(data); });
    }

    void rememberVectorInvestigation(const std::shared_ptr<VectorPanel>& panel) {
        if (panel->profileID.empty() || !panel->investigationsWritable) return;
        auto view = captureVectorInvestigation(*panel, "Last investigation");
        if (!view) return;
        if (panel->investigations.last) {
            view->id = panel->investigations.last->id;
            view->name = panel->investigations.last->name;
            if (*view == *panel->investigations.last) return;
        }
        try {
            auto next = store.vectorInvestigations(panel->profileID);
            next.last = std::move(view);
            store.saveVectorInvestigations(panel->profileID, next);
            panel->investigations = std::move(next);
        }
        catch (const std::exception& error) {
            gtk_label_set_text(GTK_LABEL(status), ("Could not remember the Vector Lab view. " + std::string(error.what())).c_str());
        }
    }

    void showSavedInvestigations(const std::shared_ptr<VectorPanel>& panel) {
        const auto allowed = !panel->profileID.empty() && panel->investigationsWritable && panel->sampleLoaded && !panel->working;
        gtk_widget_set_sensitive(panel->saveInvestigation, allowed);
        gtk_widget_set_sensitive(panel->investigationName, allowed);
        if (allowed) {
            auto anchor = panel->anchor();
            const auto& column = panel->columns.at(gtk_drop_down_get_selected(GTK_DROP_DOWN(panel->column)));
            auto search = std::string(gtk_editable_get_text(GTK_EDITABLE(panel->search)));
            auto name = column.table + " · " + (search.empty() ? (anchor ? (*anchor)[0] : "Sample") : search);
            gtk_editable_set_text(GTK_EDITABLE(panel->investigationName), name.c_str());
        }
        panel->clearOutput(panel->savedInvestigations);
        if (panel->profileID.empty()) {
            gtk_box_append(GTK_BOX(panel->savedInvestigations), label("Save this connection as a profile to keep investigations."));
        } else if (panel->investigations.saved.empty()) {
            gtk_box_append(GTK_BOX(panel->savedInvestigations), label("No saved investigations"));
        }
        struct OpenSaved { std::weak_ptr<VectorPanel> panel; VectorInvestigation view; };
        for (const auto& view : panel->investigations.saved) {
            auto button = gtk_button_new_with_label(view.name.c_str());
            auto command = new OpenSaved {panel, view};
            g_signal_connect_data(button, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
                auto& command = *static_cast<OpenSaved*>(data);
                if (auto panel = command.panel.lock()) {
                    auto view = command.view;
                    gtk_menu_button_popdown(GTK_MENU_BUTTON(panel->investigationMenu));
                    panel->owner->openVectorInvestigation(panel, view);
                }
            }), command, +[](gpointer data, GClosure*) { delete static_cast<OpenSaved*>(data); }, G_CONNECT_DEFAULT);
            gtk_box_append(GTK_BOX(panel->savedInvestigations), button);
        }
    }

    void saveVectorInvestigation(const std::shared_ptr<VectorPanel>& panel) {
        if (panel->working || panel->profileID.empty() || !panel->investigationsWritable) return;
        std::unique_ptr<char, decltype(&g_free)> name(g_strdup(gtk_editable_get_text(GTK_EDITABLE(panel->investigationName))), g_free);
        auto view = captureVectorInvestigation(*panel, g_strstrip(name.get()));
        if (!view) return;
        if (view->name.empty()) {
            gtk_label_set_text(GTK_LABEL(panel->notice), "Enter a name for the investigation.");
            return;
        }
        try {
            auto next = store.vectorInvestigations(panel->profileID);
            auto old = std::find_if(next.saved.begin(), next.saved.end(), [&](const auto& saved) {
                return saved.name == view->name && saved.schema == view->schema && saved.table == view->table && saved.column == view->column;
            });
            if (old != next.saved.end()) {
                view->id = old->id;
                next.saved.erase(old);
            } else {
                std::unique_ptr<char, decltype(&g_free)> id(g_uuid_string_random(), g_free);
                view->id = id.get();
            }
            next.saved.insert(next.saved.begin(), *view);
            next.last = *view;
            store.saveVectorInvestigations(panel->profileID, next);
            panel->investigations = std::move(next);
            gtk_menu_button_popdown(GTK_MENU_BUTTON(panel->investigationMenu));
            gtk_label_set_text(GTK_LABEL(panel->notice), panel->inspection.ranked && !view->rankedSearch ?
                "Investigation saved. Restoring ranked results requires a seed row with a readable primary key." :
                ((panel->anchor() && !view->focus) || (panel->pinnedRow && !view->pin)) ?
                    "Investigation saved. Restoring selected rows requires a readable primary key." : "Investigation saved locally.");
        } catch (const std::exception& error) { gtk_label_set_text(GTK_LABEL(panel->notice), error.what()); }
    }

    void openVectorInvestigation(const std::shared_ptr<VectorPanel>& panel, const VectorInvestigation& view) {
        if (busy || panel->working) return;
        auto source = std::find_if(panel->columns.begin(), panel->columns.end(), [&](const auto& column) {
            return column.schema == view.schema && column.table == view.table && column.column == view.column;
        });
        if (source == panel->columns.end()) {
            gtk_label_set_text(GTK_LABEL(panel->notice), "The saved vector column is unavailable.");
            return;
        }
        panel->clear();
        panel->changing = true;
        panel->colorBy = view.colorBy;
        gtk_drop_down_set_selected(GTK_DROP_DOWN(panel->column), source - panel->columns.begin());
        gtk_drop_down_set_selected(GTK_DROP_DOWN(panel->metric), std::clamp(view.metric, 0, 2));
        gtk_drop_down_set_selected(GTK_DROP_DOWN(panel->display), std::clamp(view.display, 0, 4));
        gtk_editable_set_text(GTK_EDITABLE(panel->search), view.filter.c_str());
        panel->changing = false;
        inspectVectors(panel, view);
    }

    void findVectorNeighbors(const std::shared_ptr<VectorPanel>& panel, std::optional<guint> destination = {}) {
        if (busy || panel->working || !panel->sampleLoaded) return;
        auto seed = destination ? "" : editorContents(panel->pastedVector);
        const auto pasted = seed.find_first_not_of(" \t\r\n") != std::string::npos;
        const auto row = panel->anchor();
        if (!pasted && !row) return;
        if (!pasted) seed = (*row)[1];
        const auto scope = pasted ? panel->inspection.appliedScope : (*row)[2];
        const auto anchor = pasted ? "pasted vector" : (*row)[0];
        auto column = panel->columns.at(gtk_drop_down_get_selected(GTK_DROP_DOWN(panel->column)));
        auto metric = static_cast<VectorMetric>(gtk_drop_down_get_selected(GTK_DROP_DOWN(panel->metric)));
        std::string search = pasted ? "" : gtk_editable_get_text(GTK_EDITABLE(panel->search));
        std::optional<VectorRankedSearch> bookmark;
        if (!pasted && !panel->inspection.primaryKey.empty() && (*row)[3] != "NULL") {
            bookmark = VectorRankedSearch{VectorBookmark{panel->inspection.primaryKey, (*row)[3]},
                scope, search, static_cast<int>(metric)};
        }
        panel->busy(true);
        gtk_label_set_text(GTK_LABEL(panel->notice), "Searching PostgreSQL…");
        perform(uri, [column, scope, seed = std::move(seed), metric, search, label = panel->inspection.appliedLabel](const auto& address, const auto& credential) {
            try { return Database(address, credential).vectorNeighbors(column, scope, search, seed, metric, label); }
            catch (const std::exception& error) {
                Result outcome;
                outcome.rows = {{error.what()}};
                return outcome;
            }
        }, [this, panel, anchor, destination, bookmark = std::move(bookmark)](Result result) {
            if (!panel->alive()) return;
            panel->clearNeighbors();
            if (result.columns.empty() && !result.rows.empty()) {
                gtk_label_set_text(GTK_LABEL(panel->notice), result.rows.front().front().c_str());
            } else {
                panel->neighborsLoaded = true;
                for (const auto& row : result.rows)
                    gtk_box_append(GTK_BOX(panel->neighbors), label(row[0] + " · " + row[1]));
                panel->rankedNeighbors = std::move(result);
                panel->neighborSearch = bookmark;
                gtk_label_set_text(GTK_LABEL(panel->notice),
                    (std::to_string(panel->rankedNeighbors.rows.size()) + " results · anchor " + anchor).c_str());
            }
            panel->busy(false);
            if (destination && !panel->rankedNeighbors.rows.empty()) exploreVectorNeighbors(panel, *destination);
            scheduleVectorInvestigation(panel);
        }, password);
    }

    void checkVectorQuality(const std::shared_ptr<VectorPanel>& panel) {
        auto anchor = panel->anchor();
        if (busy || !anchor || (*anchor)[3] == "NULL") return;
        auto column = panel->columns.at(gtk_drop_down_get_selected(GTK_DROP_DOWN(panel->column)));
        auto metric = static_cast<VectorMetric>(gtk_drop_down_get_selected(GTK_DROP_DOWN(panel->metric)));
        std::string filter = gtk_editable_get_text(GTK_EDITABLE(panel->search));
        auto measured = std::make_shared<VectorSearchQuality>();
        panel->busy(true);
        panel->clearOutput(panel->qualityOutput);
        gtk_label_set_text(GTK_LABEL(panel->notice), "Comparing PostgreSQL search plans…");
        perform(uri, [column, row = *anchor, metric, filter, measured, label = panel->inspection.appliedLabel](const auto& address, const auto& credential) {
            Result outcome;
            try { *measured = Database(address, credential).vectorSearchQuality(column, row, filter, metric, label); }
            catch (const std::exception& error) { outcome.rows = {{error.what()}}; }
            return outcome;
        }, [panel, measured](Result outcome) {
            if (!panel->alive()) return;
            panel->busy(false);
            if (!outcome.rows.empty()) {
                gtk_label_set_text(GTK_LABEL(panel->notice), outcome.rows.front().front().c_str());
                return;
            }
            auto output = GTK_BOX(panel->qualityOutput);
            auto line = [output](const std::string& message) {
                auto text = label(message);
                gtk_label_set_wrap(GTK_LABEL(text), true);
                gtk_label_set_selectable(GTK_LABEL(text), true);
                gtk_box_append(output, text);
            };
            const auto& report = *measured;
            auto rows = report.exact.rows.size();
            if (!report.planned.approximate) line("PostgreSQL chose an exact search plan.");
            else if (!rows) line("The exact baseline returned no neighbors.");
            else line(std::to_string(report.shared) + " of " + std::to_string(rows) + " exact neighbors returned · " +
                ResultChart::numeric(100.0 * report.shared / rows) + "% overlap");
            line("Planned " + ResultChart::numeric(report.planned.milliseconds) + " ms · " + std::to_string(report.planned.rows.size()) + " rows");
            line("Exact " + ResultChart::numeric(report.exact.milliseconds) + " ms · " + std::to_string(rows) + " rows");
            for (const auto& [schema, name] : report.planned.indexes) line("Index · " + (schema.empty() ? name : schema + "." + name));
            line("One read-only snapshot. Both searches use the selected space and current label filter. Timings can vary, and ties can change the top 25.");
            std::set<std::string> found;
            for (const auto& row : report.planned.rows) found.insert(row[3]);
            for (const auto& row : report.exact.rows) if (!found.contains(row[3])) line("Missed · " + row[0] + " · " + row[1]);
            auto expander = gtk_expander_new("Query plans");
            auto plans = label("PLANNED\n" + report.planned.plan + "\n\nEXACT\n" + report.exact.plan);
            gtk_label_set_selectable(GTK_LABEL(plans), true);
            gtk_label_set_wrap(GTK_LABEL(plans), true);
            gtk_label_set_wrap_mode(GTK_LABEL(plans), PANGO_WRAP_WORD_CHAR);
            gtk_widget_add_css_class(plans, "monospace");
            gtk_expander_set_child(GTK_EXPANDER(expander), plans);
            gtk_box_append(output, expander);
            gtk_label_set_text(GTK_LABEL(panel->notice), "Search quality measured in a read-only snapshot.");
        }, password);
    }

    void loadVectorCounterparts(const std::shared_ptr<VectorPanel>& panel) {
        auto anchor = panel->anchor();
        auto index = gtk_drop_down_get_selected(GTK_DROP_DOWN(panel->targetSpace));
        if (busy || !anchor || index == 0 || index > panel->otherSpaces.size()) return;
        auto column = panel->columns.at(gtk_drop_down_get_selected(GTK_DROP_DOWN(panel->column)));
        auto target = panel->otherSpaces[index - 1];
        panel->busy(true);
        panel->setCandidates();
        gtk_label_set_text(GTK_LABEL(panel->notice), "Looking for the same record in the selected space…");
        perform(uri, [column, target, key = (*anchor)[4], label = panel->inspection.appliedLabel](const auto& address, const auto& credential) {
            try { return Database(address, credential).vectorCounterparts(column, key, target, label); }
            catch (const std::exception& error) {
                Result outcome;
                outcome.rows = {{error.what()}};
                return outcome;
            }
        }, [this, panel, target](Result result) {
            if (!panel->alive()) return;
            panel->busy(false);
            if (result.columns.empty()) {
                gtk_label_set_text(GTK_LABEL(panel->notice), result.rows.front().front().c_str());
                return;
            }
            auto message = result.rows.empty() ? "This record has no embedding in the selected space." :
                std::to_string(result.rows.size()) + " matching embeddings" + (result.truncated ? " · preview limited" : ".");
            panel->setCandidates(std::move(result));
            if (panel->candidates.rows.empty()) {
                actionButton(panel->pipelineOutput, "Explore other space", [this, panel, target] {
                    if (busy || panel->working) return;
                    gtk_editable_set_text(GTK_EDITABLE(panel->search), "");
                    gtk_drop_down_set_selected(GTK_DROP_DOWN(panel->display), 0);
                    inspectVectors(panel, {}, target);
                });
            }
            gtk_label_set_text(GTK_LABEL(panel->notice), message.c_str());
        }, password);
    }

    void compareVectorPipelines(const std::shared_ptr<VectorPanel>& panel) {
        auto anchor = panel->anchor();
        auto row = gtk_drop_down_get_selected(GTK_DROP_DOWN(panel->counterpart));
        if (busy || !anchor || row >= panel->candidates.rows.size()) return;
        auto column = panel->columns.at(gtk_drop_down_get_selected(GTK_DROP_DOWN(panel->column)));
        auto metric = static_cast<VectorMetric>(gtk_drop_down_get_selected(GTK_DROP_DOWN(panel->metric)));
        auto ranks = std::make_shared<std::vector<VectorRankChange>>();
        panel->busy(true);
        panel->clearOutput(panel->pipelineOutput);
        gtk_label_set_text(GTK_LABEL(panel->notice), "Comparing nearest records across embedding spaces…");
        perform(uri, [column, left = *anchor, right = panel->candidates.rows[row], metric, ranks, label = panel->inspection.appliedLabel](const auto& address, const auto& credential) {
            Result outcome;
            try { *ranks = Database(address, credential).vectorComparePipelines(column, left, right, metric, label); }
            catch (const std::exception& error) { outcome.rows = {{error.what()}}; }
            return outcome;
        }, [panel, ranks](Result outcome) {
            if (!panel->alive()) return;
            panel->busy(false);
            if (!outcome.rows.empty()) {
                gtk_label_set_text(GTK_LABEL(panel->notice), outcome.rows.front().front().c_str());
                return;
            }
            auto output = GTK_BOX(panel->pipelineOutput);
            auto leftOnly = std::count_if(ranks->begin(), ranks->end(), [](const auto& item) { return item.right == 0; });
            auto rightOnly = std::count_if(ranks->begin(), ranks->end(), [](const auto& item) { return item.left == 0; });
            gtk_box_append(output, label(std::to_string(ranks->size() - leftOnly - rightOnly) + " shared · " +
                std::to_string(leftOnly) + " left only · " + std::to_string(rightOnly) + " right only"));
            auto note = label("Up to 25 embedding rows per space, grouped by underlying record. The anchor record is excluded.");
            gtk_label_set_wrap(GTK_LABEL(note), true);
            gtk_box_append(output, note);
            auto grid = gtk_grid_new();
            gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
            gtk_grid_set_row_spacing(GTK_GRID(grid), 4);
            const char* headings[] = {"Record", "Left", "Right"};
            for (int i = 0; i < 3; ++i) gtk_grid_attach(GTK_GRID(grid), label(headings[i]), i, 0, 1, 1);
            for (size_t i = 0; i < ranks->size(); ++i) {
                const auto& item = (*ranks)[i];
                gtk_grid_attach(GTK_GRID(grid), label(item.label), 0, i + 1, 1, 1);
                gtk_grid_attach(GTK_GRID(grid), label(item.left ? std::to_string(item.left) : "—"), 1, i + 1, 1, 1);
                gtk_grid_attach(GTK_GRID(grid), label(item.right ? std::to_string(item.right) : "—"), 2, i + 1, 1, 1);
            }
            gtk_box_append(output, grid);
            gtk_label_set_text(GTK_LABEL(panel->notice), "Pipeline comparison measured in a read-only snapshot.");
        }, password);
    }
