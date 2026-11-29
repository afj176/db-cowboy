// Members of struct Workspace (main.cpp). Included inside the struct body; not compiled on its own.
    void loadProfiles() {
        profileStoreReady = false;
        try {
            profiles = store.profiles();
            profileStoreReady = true;
        } catch (const std::exception& error) {
            gtk_label_set_text(GTK_LABEL(status), error.what());
        }
    }

    const SavedConnection* connectedProfile() const {
        auto found = std::find_if(profiles.begin(), profiles.end(), [this](const auto& profile) { return profile.id == activeProfile; });
        return uri.empty() || found == profiles.end() ? nullptr : &*found;
    }

    // The saved connection the next Connect uses: its address, SSH route and a cleared password.
    void pickProfile() {
        auto profile = selectedConnection();
        setAddressDraft(profile ? profile->address : "");
        passwordDraft.clear();
        configuredSsh = profile ? profile->ssh : std::nullopt;
        enteredSshSecret.clear();
    }

    void prepareSavedConnection(const std::string& id, bool reconnect = false) {
        if (busy) return;
        auto profile = std::ranges::find(profiles, id, &SavedConnection::id);
        if (profile == profiles.end()) return;
        if (!reconnect && activeProfileSettings && activeProfileSettings->matchesSessionSettings(*profile)) {
            switchHome(false);
            gtk_label_set_text(GTK_LABEL(status), ("Using active session · " + profile->name).c_str());
            resumeWorkspaceTool();
            return;
        }
        if (!pending.empty()) return;
        selectedProfileId = profile->id;
        pickProfile();
        if (!retryPassword.contains(profile->id) &&
            (profile->rememberPassword || !sessionProfilePasswords.password(&*profile, profile->address, profile->ssh).empty())) open();
        else askProfilePassword(*profile);
    }

    // A saved connection that asks for its password (or whose password was just rejected).
    void askProfilePassword(const SavedConnection& profile) {
        if (passwordPrompt) adw_dialog_force_close(ADW_DIALOG(passwordPrompt));
        auto dialog = GTK_WIDGET(adw_alert_dialog_new(("Password for " + profile.displayName()).c_str(), nullptr));
        const auto endpointText = Database::profileEndpoint(profile.address);
        adw_alert_dialog_format_body(ADW_ALERT_DIALOG(dialog), "%s", endpointText.c_str());
        auto input = gtk_password_entry_new();
        gtk_password_entry_set_show_peek_icon(GTK_PASSWORD_ENTRY(input), true);
        gtk_accessible_update_property(GTK_ACCESSIBLE(input), GTK_ACCESSIBLE_PROPERTY_LABEL, "Password", -1);
        g_object_set(input, "activates-default", true, nullptr);
        adw_alert_dialog_set_extra_child(ADW_ALERT_DIALOG(dialog), input);
        adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(dialog), "cancel", "Cancel", "connect", "Connect", nullptr);
        adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(dialog), "connect", ADW_RESPONSE_SUGGESTED);
        adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(dialog), "connect");
        adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(dialog), "cancel");
        struct Prompt { Workspace* workspace; std::string id; GtkWidget* input; };
        g_signal_connect_data(dialog, "response", G_CALLBACK(+[](AdwAlertDialog* source, const char* response, gpointer data) {
            auto prompt = static_cast<Prompt*>(data);
            auto self = prompt->workspace;
            if (self->passwordPrompt == GTK_WIDGET(source)) self->passwordPrompt = nullptr;
            if (g_strcmp0(response, "connect") != 0 || self->closing || self->selectedProfileId != prompt->id) return;
            self->passwordDraft = gtk_editable_get_text(GTK_EDITABLE(prompt->input));
            self->open();
        }), new Prompt{this, profile.id, input}, +[](gpointer data, GClosure*) { delete static_cast<Prompt*>(data); }, GConnectFlags{});
        passwordPrompt = dialog;
        adw_dialog_present(ADW_DIALOG(dialog), window);
        gtk_widget_grab_focus(input);
    }

    void rememberConnected(const std::string& id) {
        if (!profileStoreReady) return;
        auto updated = profiles;
        auto entry = std::ranges::find(updated, id, &SavedConnection::id);
        if (entry == updated.end()) return;
        entry->lastConnected = g_get_real_time();
        try {
            store.saveProfiles(updated);
            profiles = std::move(updated);
        } catch (const std::exception&) {
            gtk_label_set_text(GTK_LABEL(status), "Connected. Could not save the last connected time.");
        }
    }

    GtkWidget* showConnections() {
        if (busy || !profileStoreReady) return nullptr;
        auto modal = queryWindow("Connections", 745, 420);
        ConnectionLibrary::Actions actions;
        actions.connect = [this](std::string id, bool reconnect) { switchHome(false); prepareSavedConnection(id, reconnect); };
        actions.disconnect = [this] { disconnect(); };
        actions.remove = [this](std::string id) { confirmRemoveProfile(std::move(id)); };
        actions.create = [this] { showNewConnection("postgresql"); };
        actions.edit = [this](std::string id) { showConnectionEditor(std::move(id)); };
        actions.save = [this](SavedConnection edited) {
            auto updated = profiles;
            auto current = std::ranges::find(updated, edited.id, &SavedConnection::id);
            if (current == updated.end()) throw std::runtime_error("The saved connection is unavailable.");
            auto index = static_cast<size_t>(current - updated.begin());
            current->name = std::move(edited.name);
            current->tag = std::move(edited.tag);
            current->favorite = edited.favorite;
            current->production = edited.production;
            store.saveProfiles(updated);
            profiles = std::move(updated);
            if (!uri.empty() && activeProfile == profiles[index].id) activeProduction = edited.production;
            updateControls();
            return profiles;
        };
        actions.duplicate = [this](std::string id) {
            auto profile = std::ranges::find(profiles, id, &SavedConnection::id);
            if (profile == profiles.end()) throw std::runtime_error("The saved connection is unavailable.");
            auto copy = ConnectionLibrary::duplicate(*profile);
            auto updated = profiles;
            updated.push_back(copy);
            store.saveProfiles(updated);
            profiles = std::move(updated);
            updateControls();
            return std::make_pair(profiles, copy.id);
        };
        auto view = new ConnectionLibrary::View(GTK_WINDOW(modal), profiles,
            connectedProfile() ? activeProfile : "", activeProfileSettings, connectionFailures, pending.empty(), std::move(actions));
        g_object_set_data_full(G_OBJECT(modal), "connection-library", view, +[](gpointer data) {
            delete static_cast<ConnectionLibrary::View*>(data);
        });
        view->show();
        return modal;
    }

    // The New connection dialog (Connect.dc.html): an engine picker with Rowdy on the left, the engine's form on the
    // right. PostgreSQL saves a connection as before (TLS, SSH with host-key confirmation, the staged check); the other
    // engines save a connection through engine_connections.hpp and open it.
    struct ConnectionDialog {
        Workspace* workspace;
        GtkWidget *dialog, *picker, *heading, *formHost, *panel{};
        std::string engine;
        ConnectionEditor::View* postgres{};
        bool editing = false;
    };

    GtkWidget* showNewConnection(std::string engine = {}, std::string address = {}) {
        return connectionDialog(engine.empty() ? "postgresql" : engine, std::move(address), std::nullopt);
    }

    GtkWidget* showConnectionEditor(std::string id = {}) {
        if (id.empty()) return showNewConnection("postgresql");
        auto profile = std::ranges::find(profiles, id, &SavedConnection::id);
        if (profile == profiles.end()) return nullptr;
        return connectionDialog("postgresql", {}, *profile);
    }

    GtkWidget* connectionDialog(const std::string& engine, std::string address, std::optional<SavedConnection> original) {
        if (busy || (engine == "postgresql" && !profileStoreReady)) return nullptr;
        auto dialog = GTK_WIDGET(adw_dialog_new());
        adw_dialog_set_content_width(ADW_DIALOG(dialog), 980);
        adw_dialog_set_content_height(ADW_DIALOG(dialog), 760);
        adw_dialog_set_title(ADW_DIALOG(dialog), original ? ("Edit " + original->displayName()).c_str() : "New connection");
        auto root = hbox(0, "new-connection");
        auto picker = vbox(2, "engine-picker");
        gtk_widget_set_size_request(picker, 236, -1);
        auto pickerTitle = caps("Engine");
        gtk_widget_set_margin_start(pickerTitle, 10);
        gtk_widget_set_margin_top(pickerTitle, 4);
        gtk_widget_set_margin_bottom(pickerTitle, 10);
        gtk_box_append(GTK_BOX(picker), pickerTitle);
        auto state = new ConnectionDialog{this, dialog, picker, nullptr, nullptr};
        state->editing = original.has_value();
        g_object_set_data_full(G_OBJECT(dialog), "connection-dialog", state, +[](gpointer data) {
            delete static_cast<ConnectionDialog*>(data);
        });
        for (const auto& [key, name] : homeEngines) {
            auto choice = gtk_button_new();
            auto content = hbox(11);
            auto glyph = engineGlyph(key, engineCode(key), 26);
            gtk_widget_add_css_class(glyph, "small");
            gtk_box_append(GTK_BOX(content), glyph);
            gtk_box_append(GTK_BOX(content), label(name));
            gtk_button_set_child(GTK_BUTTON(choice), content);
            gtk_widget_add_css_class(choice, "engine-choice");
            g_object_set_data(G_OBJECT(choice), "engine", const_cast<char*>(key));
            g_signal_connect(choice, "clicked", G_CALLBACK(+[](GtkButton* button, gpointer data) {
                auto state = static_cast<ConnectionDialog*>(data);
                state->workspace->chooseConnectionEngine(*state, static_cast<const char*>(g_object_get_data(G_OBJECT(button), "engine")), {}, std::nullopt);
            }), state);
            gtk_widget_set_sensitive(choice, !original || std::string_view(key) == "postgresql");
            gtk_box_append(GTK_BOX(picker), choice);
        }
        auto fill = vbox(0);
        gtk_widget_set_vexpand(fill, true);
        gtk_box_append(GTK_BOX(picker), fill);
        auto rowdy = rowdyArt("03-connect", 132);
        gtk_widget_set_halign(rowdy, GTK_ALIGN_CENTER);
        gtk_box_append(GTK_BOX(picker), rowdy);
        gtk_box_append(GTK_BOX(root), picker);
        auto right = vbox(0);
        gtk_widget_set_hexpand(right, true);
        auto header = hbox(12);
        gtk_widget_set_margin_start(header, 28);
        gtk_widget_set_margin_end(header, 20);
        gtk_widget_set_margin_top(header, 24);
        gtk_widget_set_margin_bottom(header, 4);
        auto words = vbox(6);
        gtk_widget_set_hexpand(words, true);
        state->heading = label("New connection");
        gtk_widget_add_css_class(state->heading, "dialog-title");
        gtk_box_append(GTK_BOX(words), state->heading);
        auto subtitle = label(original ? "Change the fields and connect. Nothing is saved until you connect or save." :
            "Paste a connection string or fill in the fields. Nothing is saved until you connect.");
        gtk_widget_add_css_class(subtitle, "dialog-subtitle");
        gtk_label_set_wrap(GTK_LABEL(subtitle), true);
        gtk_box_append(GTK_BOX(words), subtitle);
        gtk_box_append(GTK_BOX(header), words);
        auto closeButton = gtk_button_new_from_icon_name("window-close-symbolic");
        gtk_widget_add_css_class(closeButton, "flat");
        gtk_widget_set_valign(closeButton, GTK_ALIGN_START);
        gtk_accessible_update_property(GTK_ACCESSIBLE(closeButton), GTK_ACCESSIBLE_PROPERTY_LABEL, "Close", -1);
        g_signal_connect_swapped(closeButton, "clicked", G_CALLBACK(adw_dialog_close), dialog);
        gtk_box_append(GTK_BOX(header), closeButton);
        gtk_box_append(GTK_BOX(right), header);
        state->formHost = vbox(0);
        gtk_widget_set_vexpand(state->formHost, true);
        gtk_box_append(GTK_BOX(right), state->formHost);
        gtk_box_append(GTK_BOX(root), right);
        adw_dialog_set_child(ADW_DIALOG(dialog), root);
        // Escape and the close button wait for a running save or connect; a running test is cancelled first.
        adw_dialog_set_can_close(ADW_DIALOG(dialog), false);
        g_signal_connect(dialog, "close-attempt", G_CALLBACK(+[](AdwDialog* dialog, gpointer data) {
            auto state = static_cast<ConnectionDialog*>(data);
            if (!state->postgres || state->postgres->requestClose()) adw_dialog_force_close(dialog);
        }), state);
        if (!chooseConnectionEngine(*state, engine, std::move(address), std::move(original))) {
            g_object_ref_sink(dialog);
            g_object_unref(dialog);
            return nullptr;
        }
        adw_dialog_present(ADW_DIALOG(dialog), window);
        return dialog;
    }

    static EngineAddressRules addressRules(const std::string& engine) {
        if (engine == "mongodb") return {MongoWorkspace::splitPassword, MongoWorkspace::withPassword, MongoWorkspace::signsIn};
        if (engine == "redis") return {RedisWorkspace::splitPassword, RedisWorkspace::withPassword, RedisWorkspace::signsIn};
        if (engine == "sqlite") return {SqliteWorkspace::splitPassword, SqliteWorkspace::withPassword, SqliteWorkspace::signsIn};
        if (engine == "mysql") return {MySqlWorkspace::splitPassword, MySqlWorkspace::withPassword, MySqlWorkspace::signsIn};
        if (engine == "arango") return {ArangoWorkspace::splitPassword, ArangoWorkspace::withPassword, ArangoWorkspace::signsIn};
        return {CqlWorkspace::splitPassword, CqlWorkspace::withPassword, CqlWorkspace::signsIn};
    }

    // Shows the chosen engine's form in the dialog. False when the PostgreSQL form could not be built.
    bool chooseConnectionEngine(ConnectionDialog& state, const std::string& engine, std::string address,
                                std::optional<SavedConnection> original) {
        if (state.postgres && state.postgres->working) return true;
        if (state.panel) gtk_box_remove(GTK_BOX(state.formHost), state.panel);
        state.panel = nullptr;
        state.postgres = nullptr;
        state.engine = engine;
        for (auto choice = gtk_widget_get_next_sibling(gtk_widget_get_first_child(state.picker)); choice;
             choice = gtk_widget_get_next_sibling(choice)) {
            const auto key = static_cast<const char*>(g_object_get_data(G_OBJECT(choice), "engine"));
            if (g_strcmp0(key, engine.c_str()) == 0) gtk_widget_add_css_class(choice, "selected");
            else gtk_widget_remove_css_class(choice, "selected");
        }
        const auto heading = original ? "Edit " + original->displayName() : "New " + engineTitle(engine) + " connection";
        gtk_label_set_text(GTK_LABEL(state.heading), heading.c_str());
        auto dialog = state.dialog;
        if (engine != "postgresql") {
            auto holder = std::make_shared<ConnectionEditor::EngineForm*>(nullptr);
            auto form = new ConnectionEditor::EngineForm(engine, addressRules(engine), [this, dialog, holder](ConnectionEditor::EngineForm::Saved saved) {
                auto form = *holder;
                g_object_ref(dialog);
                saveEngineConnection(engineConnections, saved.item, saved.secret, [this, dialog, form, saved](const std::string& error) {
                    std::unique_ptr<GObject, decltype(&g_object_unref)> held(G_OBJECT(dialog), g_object_unref);
                    if (!error.empty()) {
                        auto state = static_cast<ConnectionDialog*>(g_object_get_data(G_OBJECT(dialog), "connection-dialog"));
                        if (state && state->panel && g_object_get_data(G_OBJECT(state->panel), "engine-form") == form) form->failed(error);
                        return;
                    }
                    adw_dialog_force_close(ADW_DIALOG(dialog));
                    if (closing) return;
                    if (auto view = openEngine(saved.item.engine); view && view->saved) view->saved->connectNow(saved.item.id, saved.secret);
                });
            }, [dialog] { adw_dialog_force_close(ADW_DIALOG(dialog)); });
            *holder = form;
            state.panel = form->build(address);
            gtk_box_append(GTK_BOX(state.formHost), state.panel);
            return true;
        }
        std::string priorAddress;
        try {
            if (original) priorAddress = Database::savedAddress(original->address);
        } catch (const std::exception& error) {
            gtk_label_set_text(GTK_LABEL(status), error.what());
            return false;
        }
        const auto sessionCredential = original ? sessionProfilePasswords.password(&*original, original->address, original->ssh) : "";
        ConnectionEditor::Actions actions;
        const auto approve = askOnMainThread(dialog);
        actions.dismiss = [dialog] { adw_dialog_force_close(ADW_DIALOG(dialog)); };
        actions.test = [original, priorAddress, sessionCredential, approve](SavedConnection& candidate,
                                                const std::string& password, const std::string& sshSecret, GCancellable* cancel) {
            auto cancelled = [cancel] { return g_cancellable_is_cancelled(cancel); };
            const auto sameRoute = original && candidate.usesRouteOf(*original);
            const auto reusable = candidate.address == priorAddress && sameRoute && original->rememberPassword && candidate.rememberPassword;
            const auto& entered = password.empty() && candidate.address == priorAddress && sameRoute &&
                candidate.passwordPolicy() == ProfilePasswordPolicy::session ? sessionCredential : password;
            const auto credential = checkedProfileCredential(candidate.address, entered, reusable ? original->passwordKey() : "");
            const auto sshId = original ? rememberedSshProfile(&*original, original->id, candidate.ssh) : "";
            if (cancelled()) throw std::runtime_error("Connection test cancelled.");
            auto transport = checkedConnectTransport(candidate.address, candidate.ssh, sshSecret, sshId, approve);
            auto report = Database::probeConnection(transport.address, credential, cancelled);
            candidate.ssh = std::move(transport.settings);
            return report + (transport.tunnel ? " · SSH" : "");
        };
        actions.save = [workspace = store, saved = profiles, original, priorAddress](SavedConnection& profile,
                                                                                    const std::string& entered,
                                                                                    const std::string& sshSecret) {
            const auto remember = profile.rememberPassword;
            const auto previouslyRemembered = original && original->rememberPassword;
            const auto sameRoute = original && profile.usesRouteOf(*original);
            if (remember && entered.empty() && (profile.address != priorAddress || !sameRoute || !previouslyRemembered))
                throw std::runtime_error("Enter a password or choose another Remember password option.");
            const auto hasNewSecret = remember && !entered.empty();
            if (hasNewSecret) {
                std::unique_ptr<char, decltype(&g_free)> id(g_uuid_string_random(), g_free);
                profile.passwordId = id.get();
            } else if (!remember) {
                profile.passwordId.clear();
            }
            const bool rememberSsh = profile.ssh && profile.ssh->rememberSecret;
            const bool previouslyRememberedSsh = original && original->ssh && original->ssh->rememberSecret;
            if (rememberSsh && sshSecret.empty() && !(previouslyRememberedSsh && sameRoute))
                throw std::runtime_error("Enter the SSH password or passphrase or clear Remember SSH secret.");
            const bool hasNewSshSecret = rememberSsh && !sshSecret.empty();
            if (hasNewSshSecret) {
                std::unique_ptr<char, decltype(&g_free)> id(g_uuid_string_random(), g_free);
                profile.sshSecretId = id.get();
            } else if (!rememberSsh) {
                profile.sshSecretId.clear();
            }
            auto updated = saved;
            auto index = std::ranges::find(updated, profile.id, &SavedConnection::id);
            if (index == updated.end()) updated.push_back(profile);
            else *index = profile;
            std::vector<std::pair<std::string, std::string>> additions;
            if (hasNewSecret) additions.emplace_back(profile.passwordKey(), entered);
            if (hasNewSshSecret) additions.emplace_back(profile.sshSecretKey(), sshSecret);
            const auto removed = ProfilePasswords::saveProfiles(workspace, updated, additions,
                original ? original->credentialKeys() : std::vector<std::string>{});
            return removed ? std::string{} : std::string(" An old credential could not be removed from the desktop keyring.");
        };
        auto opening = std::make_shared<std::optional<PreparedConnection>>();
        if (pending.empty()) {
            actions.open = [persist = actions.save, original, priorAddress, opening, sessionCredential, approve](SavedConnection& candidate,
                    const std::string& password, const std::string& sshSecret) {
                const auto sameRoute = original && candidate.usesRouteOf(*original);
                const auto reusable = candidate.address == priorAddress && sameRoute &&
                    original->rememberPassword && candidate.rememberPassword;
                const auto& entered = password.empty() && candidate.address == priorAddress && sameRoute &&
                    candidate.passwordPolicy() == ProfilePasswordPolicy::session ? sessionCredential : password;
                const auto sshId = original ? rememberedSshProfile(&*original, original->id, candidate.ssh) : "";
                auto prepared = prepareConnection(candidate.address, entered, reusable ? original->passwordKey() : "",
                    candidate.ssh, sshSecret, sshId, approve);
                candidate.ssh = prepared.transport.settings;
                candidate.lastConnected = g_get_real_time();
                auto notice = persist(candidate, password, sshSecret);
                opening->emplace(std::move(prepared));
                return notice;
            };
        }
        actions.accepted = [this, original, priorAddress, opening](SavedConnection updated, std::string notice, bool enteredPassword) {
            if (closing) return;
            connectionFailures.erase(updated.id);
            retryPassword.erase(updated.id);
            const auto sameAddress = priorAddress == updated.address && original && original->ssh == updated.ssh;
            if (updated.passwordPolicy() != ProfilePasswordPolicy::session || priorAddress != updated.address ||
                !original || !updated.usesRouteOf(*original) || enteredPassword)
                sessionProfilePasswords.remove(updated.id);
            auto existing = std::ranges::find(profiles, updated.id, &SavedConnection::id);
            if (existing == profiles.end()) profiles.push_back(updated);
            else {
                *existing = updated;
                if (selectedProfileId == updated.id && original && addressDraft == original->address) pickProfile();
            }
            if (*opening) {
                selectedProfileId = updated.id;
                pickProfile();
                if (leaveEnginePage()) gtk_stack_set_visible_child_name(GTK_STACK(mainPages), "workbench");
                finishConnecting(updated.address, &updated, std::move(**opening), false);
                if (!notice.empty()) {
                    auto message = std::string(gtk_label_get_text(GTK_LABEL(status))) + notice;
                    gtk_label_set_text(GTK_LABEL(status), message.c_str());
                }
                updateControls();
                return;
            }
            if (!uri.empty() && updated.id == activeProfile && sameAddress) activeProduction = updated.production;
            const auto message = !sameAddress && !uri.empty() && updated.id == activeProfile ?
                "Connection saved. The active session still uses its earlier endpoint." : "Saved " + updated.name + ".";
            gtk_label_set_text(GTK_LABEL(status), (message + notice).c_str());
            updateControls();
        };
        auto view = new ConnectionEditor::View(G_APPLICATION(app), original, std::move(actions));
        try {
            state.panel = view->build();
        } catch (const std::exception& error) {
            // The half-built panel owns the view; dropping the panel deletes it.
            if (auto panel = view->panel) {
                g_object_ref_sink(panel);
                g_object_unref(panel);
            } else delete view;
            gtk_label_set_text(GTK_LABEL(status), error.what());
            return false;
        }
        state.postgres = view;
        gtk_box_append(GTK_BOX(state.formHost), state.panel);
        if (!address.empty()) {
            gtk_editable_set_text(GTK_EDITABLE(view->importSource), address.c_str());
            view->loadConnection();
        }
        return true;
    }

    // The PostgreSQL form inside an open connection dialog (the --startup-check and --check fixtures drive it).
    static ConnectionEditor::View* connectionForm(GtkWidget* dialog) {
        auto state = dialog ? static_cast<ConnectionDialog*>(g_object_get_data(G_OBJECT(dialog), "connection-dialog")) : nullptr;
        return state ? state->postgres : nullptr;
    }

    void configureSsh() {
        if (busy) return;
        auto modal = queryWindow("PostgreSQL SSH tunnel", 540, 410);
        auto body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        pad(body, 14);
        gtk_window_set_child(GTK_WINDOW(modal), body);
        gtk_box_append(GTK_BOX(body), label("Connect to PostgreSQL through a bastion. SSH listens on loopback only."));
        struct Form {
            Workspace* owner;
            GtkWidget *modal, *host, *port, *user, *key, *secret, *remember, *trust, *notice;
            std::optional<SshSettings> prior;
        };
        auto fields = gtk_grid_new();
        gtk_grid_set_column_spacing(GTK_GRID(fields), 12);
        gtk_grid_set_row_spacing(GTK_GRID(fields), 8);
        auto field = [fields](int row, const char* title, const std::string& value, bool secret = false) {
            auto entry = gtk_entry_new();
            gtk_entry_set_visibility(GTK_ENTRY(entry), !secret);
            gtk_editable_set_text(GTK_EDITABLE(entry), value.c_str());
            gtk_widget_set_hexpand(entry, true);
            gtk_accessible_update_property(GTK_ACCESSIBLE(entry), GTK_ACCESSIBLE_PROPERTY_LABEL, title, -1);
            gtk_grid_attach(GTK_GRID(fields), label(title), 0, row, 1, 1);
            gtk_grid_attach(GTK_GRID(fields), entry, 1, row, 1, 1);
            return entry;
        };
        const auto settings = configuredSsh.value_or(SshSettings{});
        auto host = field(0, "SSH host", settings.host);
        auto port = field(1, "SSH port", std::to_string(settings.port));
        auto user = field(2, "SSH user", settings.user);
        auto key = field(3, "Private key path (optional)", settings.keyFile);
        auto chooseKey = gtk_button_new_with_label("Choose key…");
        gtk_grid_attach(GTK_GRID(fields), chooseKey, 2, 3, 1, 1);
        g_signal_connect_swapped(chooseKey, "clicked", G_CALLBACK(+[](GtkWidget* key) {
            auto chooser = gtk_file_dialog_new();
            gtk_file_dialog_set_title(chooser, "Choose SSH private key");
            gtk_file_dialog_open(chooser, GTK_WINDOW(gtk_widget_get_root(key)), nullptr,
                +[](GObject* source, GAsyncResult* result, gpointer data) {
                    auto key = GTK_EDITABLE(data);
                    auto file = gtk_file_dialog_open_finish(GTK_FILE_DIALOG(source), result, nullptr);
                    if (file) {
                        auto path = g_file_get_path(file);
                        if (path) gtk_editable_set_text(key, path);
                        g_free(path);
                        g_object_unref(file);
                    }
                    g_object_unref(key);
                }, g_object_ref(key));
            g_object_unref(chooser);
        }), key);
        auto secret = field(4, "SSH password or key passphrase", enteredSshSecret, true);
        gtk_box_append(GTK_BOX(body), fields);
        auto remember = gtk_check_button_new_with_label("Remember SSH secret when saving the connection");
        gtk_check_button_set_active(GTK_CHECK_BUTTON(remember), settings.rememberSecret);
        gtk_box_append(GTK_BOX(body), remember);
        auto trust = gtk_check_button_new_with_label("Reset recorded host key");
        gtk_widget_set_sensitive(trust, !settings.hostKey.empty());
        gtk_box_append(GTK_BOX(body), trust);
        auto notice = label(settings.hostKey.empty() ?
            "The first connection asks you to verify the server's fingerprint, unless ~/.ssh/known_hosts already lists it." :
            "This endpoint has a recorded host key. A different key blocks the connection.");
        gtk_label_set_wrap(GTK_LABEL(notice), true);
        gtk_box_append(GTK_BOX(body), notice);
        auto actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        auto direct = gtk_button_new_with_label("Use direct connection");
        auto cancel = gtk_button_new_with_label("Cancel");
        auto apply = gtk_button_new_with_label("Use SSH tunnel");
        for (auto action : {direct, cancel, apply}) gtk_box_append(GTK_BOX(actions), action);
        gtk_box_append(GTK_BOX(body), actions);
        auto form = new Form{this, modal, host, port, user, key, secret, remember, trust, notice, configuredSsh};
        g_object_set_data_full(G_OBJECT(modal), "ssh-form", form, +[](gpointer data) { delete static_cast<Form*>(data); });
        auto clearSecret = +[](GtkWidget* input) {
            if (!*gtk_editable_get_text(GTK_EDITABLE(input))) return;
            gtk_entry_set_placeholder_text(GTK_ENTRY(input), "Re-enter for this SSH route");
            gtk_editable_set_text(GTK_EDITABLE(input), "");
        };
        for (auto input : {host, port, user, key})
            g_signal_connect_swapped(input, "changed", G_CALLBACK(clearSecret), secret);
        g_signal_connect(trust, "toggled", G_CALLBACK(+[](GtkCheckButton* trust, gpointer data) {
            auto input = GTK_ENTRY(data);
            if (gtk_check_button_get_active(trust) && *gtk_editable_get_text(GTK_EDITABLE(input))) {
                gtk_entry_set_placeholder_text(input, "Re-enter for this SSH route");
                gtk_editable_set_text(GTK_EDITABLE(input), "");
            }
        }), secret);
        g_signal_connect_swapped(cancel, "clicked", G_CALLBACK(gtk_window_destroy), modal);
        g_signal_connect_swapped(direct, "clicked", G_CALLBACK(+[](Form* form) {
            if (form->prior) form->owner->passwordDraft.clear();
            form->owner->configuredSsh.reset();
            form->owner->enteredSshSecret.clear();
            form->owner->updateControls();
            gtk_window_destroy(GTK_WINDOW(form->modal));
        }), form);
        g_signal_connect_swapped(apply, "clicked", G_CALLBACK(+[](Form* form) {
            auto text = [](GtkWidget* field) { return std::string(gtk_editable_get_text(GTK_EDITABLE(field))); };
            const auto port = text(form->port);
            const int value = !port.empty() && port.size() <= 5 && port.find_first_not_of("0123456789") == std::string::npos ? std::stoi(port) : 0;
            SshSettings settings;
            settings.host = text(form->host);
            settings.user = text(form->user);
            settings.port = value;
            settings.keyFile = text(form->key);
            settings.rememberSecret = gtk_check_button_get_active(GTK_CHECK_BUTTON(form->remember));
            if (settings.host.empty() || settings.user.empty() || value < 1 || value > 65535) {
                gtk_label_set_text(GTK_LABEL(form->notice), "Enter an SSH host, user, and port from 1 to 65535.");
                return;
            }
            if (form->prior && form->prior->host == settings.host && form->prior->port == value &&
                !gtk_check_button_get_active(GTK_CHECK_BUTTON(form->trust))) settings.hostKey = form->prior->hostKey;
            if (!form->prior || !settings.matchesAuthentication(*form->prior))
                form->owner->passwordDraft.clear();
            form->owner->configuredSsh = std::move(settings);
            form->owner->enteredSshSecret = text(form->secret);
            form->owner->updateControls();
            gtk_window_destroy(GTK_WINDOW(form->modal));
        }), form);
        gtk_window_present(GTK_WINDOW(modal));
    }

    void saveProfile() {
        if (busy || uri.empty() || !profileStoreReady) return;
        std::unique_ptr<char, decltype(&g_free)> text(g_strdup(gtk_editable_get_text(GTK_EDITABLE(profileName))), g_free);
        if (!*g_strstrip(text.get())) {
            gtk_label_set_text(GTK_LABEL(profileNotice), "Enter a connection name.");
            return;
        }
        try {
            if (const auto existing = connectedProfile(); existing &&
                (Database::savedAddress(sourceUri) != Database::savedAddress(existing->address) ||
                 (existing->ssh ? (!connectedSsh || !connectedSsh->matchesAuthentication(*existing->ssh)) : connectedSsh.has_value())))
                throw std::runtime_error("Reconnect with the saved endpoint to update its credential.");
            bool production = gtk_check_button_get_active(GTK_CHECK_BUTTON(profileProduction));
            const auto policy = static_cast<ProfilePasswordPolicy>(gtk_drop_down_get_selected(GTK_DROP_DOWN(profilePasswordPolicy)));
            const bool remember = policy == ProfilePasswordPolicy::keyring;
            const bool rememberSsh = connectedSsh && connectedSsh->rememberSecret && !sessionSshSecret.empty();
            if (remember && password.empty()) throw std::runtime_error("Connect with a PostgreSQL password before saving it to the desktop keyring.");
            auto updated = profiles;
            auto entry = std::find_if(updated.begin(), updated.end(), [this](const auto& p) { return p.id == activeProfile; });
            auto index = static_cast<guint>(std::distance(updated.begin(), entry));
            bool isNew = entry == updated.end();
            const auto previousCredentials = isNew ? std::vector<std::string>{} : entry->credentialKeys();
            if (isNew) {
                std::unique_ptr<char, decltype(&g_free)> id(g_uuid_string_random(), g_free);
                updated.push_back({id.get(), text.get(), Database::savedAddress(sourceUri), production, remember});
                updated.back().lastConnected = g_get_real_time();
            } else {
                entry->name = text.get();
                entry->production = production;
            }
            updated[index].setPasswordPolicy(policy);
            updated[index].passwordId.clear();
            if (remember && !isNew) {
                std::unique_ptr<char, decltype(&g_free)> id(g_uuid_string_random(), g_free);
                updated[index].passwordId = id.get();
            }
            updated[index].ssh = connectedSsh;
            if (updated[index].ssh) updated[index].ssh->rememberSecret = rememberSsh;
            updated[index].sshSecretId.clear();
            if (rememberSsh && !isNew) {
                std::unique_ptr<char, decltype(&g_free)> id(g_uuid_string_random(), g_free);
                updated[index].sshSecretId = id.get();
            }
            auto saved = std::make_shared<std::vector<SavedConnection>>(std::move(updated));
            perform({}, [saved, index, remember, rememberSsh, previousCredentials,
                         sshSecret = sessionSshSecret, workspace = store](const auto&, const auto& credential) {
                Result outcome;
                const auto& profile = saved->at(index);
                try {
                    std::vector<std::pair<std::string, std::string>> additions;
                    if (remember) additions.emplace_back(profile.passwordKey(), credential);
                    if (rememberSsh) additions.emplace_back(profile.sshSecretKey(), sshSecret);
                    if (!ProfilePasswords::saveProfiles(workspace, *saved, additions, previousCredentials))
                        outcome.connectionLabel = " An old credential could not be removed from the desktop keyring.";
                } catch (const std::exception& error) {
                    outcome.rows = {{error.what()}};
                }
                return outcome;
            }, [this, saved, index, isNew](Result outcome) {
                if (!outcome.rows.empty()) {
                    gtk_label_set_text(GTK_LABEL(profileNotice), outcome.rows.front().front().c_str());
                    gtk_label_set_text(GTK_LABEL(status), outcome.rows.front().front().c_str());
                    return;
                }
                const bool settingsWereCurrent = isNew || (activeProfileSettings && activeProfileSettings->matchesSessionSettings(profiles[index]));
                profiles = std::move(*saved);
                const auto& profile = profiles[index];
                if (settingsWereCurrent) activeProfileSettings = profile;
                if (settingsWereCurrent) { connectionFailures.erase(profile.id); retryPassword.erase(profile.id); }
                sessionProfilePasswords.remember(password, profile, profile.address, connectedSsh);
                activeProfile = profile.id;
                activeProduction = profile.production;
                if (isNew) workspaceWritable = true;
                selectedProfileId = profile.id;
                pickProfile();
                gtk_menu_button_popdown(GTK_MENU_BUTTON(connectionMenu));
                gtk_label_set_text(GTK_LABEL(status), ("Saved " + profile.name + "." + outcome.connectionLabel).c_str());
                flushDrafts();
            }, password, "Saving the connection…");
        } catch (const std::exception& error) {
            gtk_label_set_text(GTK_LABEL(profileNotice), error.what());
        }
    }

    void confirmRemoveProfile(std::string id = {}) {
        auto found = std::ranges::find(profiles, id, &SavedConnection::id);
        const auto target = id.empty() ? selectedConnection() : found == profiles.end() ? nullptr : &*found;
        if (!target || busy || !profileStoreReady) return;
        auto alert = gtk_alert_dialog_new("Remove saved connection?");
        auto details = target->name + " and its remembered password will be removed from the connection list. Saved SQL and the current session are kept.";
        gtk_alert_dialog_set_detail(alert, details.c_str());
        const char* buttons[] = {"Cancel", "Remove connection", nullptr};
        gtk_alert_dialog_set_buttons(alert, buttons);
        gtk_alert_dialog_set_cancel_button(alert, 0);
        gtk_alert_dialog_set_default_button(alert, 0);
        struct Removal { Workspace* owner; std::string id; };
        auto removal = new Removal{this, target->id};
        gtk_menu_button_popdown(GTK_MENU_BUTTON(connectionMenu));
        gtk_alert_dialog_choose(alert, GTK_WINDOW(window), nullptr, +[](GObject* source, GAsyncResult* result, gpointer data) {
            std::unique_ptr<Removal> removal(static_cast<Removal*>(data));
            if (gtk_alert_dialog_choose_finish(GTK_ALERT_DIALOG(source), result, nullptr) == 1)
                removal->owner->removeProfile(removal->id);
        }, removal);
        g_object_unref(alert);
    }

    void removeProfile(const std::string& id) {
        if (busy || !profileStoreReady) return;
        auto found = std::find_if(profiles.begin(), profiles.end(), [&](const auto& profile) { return profile.id == id; });
        if (found == profiles.end()) return;
        auto profile = *found;
        auto index = static_cast<size_t>(found - profiles.begin());
        auto saved = std::make_shared<std::vector<SavedConnection>>(profiles);
        saved->erase(saved->begin() + index);
        perform({}, [saved, profile, workspace = store](const auto&, const auto&) {
            Result outcome;
            if (!ProfilePasswords::saveProfiles(workspace, *saved, {}, profile.credentialKeys()))
                outcome.connectionLabel = " A credential could not be removed from the desktop keyring.";
            return outcome;
        }, [this, saved, profile, index](Result outcome) {
            sessionProfilePasswords.remove(profile.id);
            connectionFailures.erase(profile.id);
            retryPassword.erase(profile.id);
            profiles = std::move(*saved);
            if (selectedProfileId == profile.id) {
                selectedProfileId.clear();
                pickProfile();
            }
            gtk_label_set_text(GTK_LABEL(status), ("Removed saved connection " + profile.name + "." + outcome.connectionLabel).c_str());
            updateControls();
        }, {}, "Removing saved connection…");
    }
