// Members of struct Workspace (main.cpp). Included inside the struct body; not compiled on its own.
    void loadProfiles() {
        profileStoreReady = false;
        try {
            profiles = store.profiles();
            for (const auto& p : profiles)
                gtk_string_list_append(profileNames(), p.displayName().c_str());
            profileStoreReady = true;
        } catch (const std::exception& error) {
            gtk_label_set_text(GTK_LABEL(status), error.what());
        }
    }

    const SavedConnection* connectedProfile() const {
        auto found = std::find_if(profiles.begin(), profiles.end(), [this](const auto& profile) { return profile.id == activeProfile; });
        return uri.empty() || found == profiles.end() ? nullptr : &*found;
    }

    void pickProfile() {
        if (syncingProfileNames) return;
        auto profile = selectedConnection();
        gtk_editable_set_text(GTK_EDITABLE(entry), profile ? profile->address.c_str() : "");
        gtk_editable_set_text(GTK_EDITABLE(passwordEntry), "");
        configuredSsh = profile ? profile->ssh : std::nullopt;
        const bool reusable = profile && (profile->rememberPassword ||
            !sessionProfilePasswords.password(profile, profile->address, configuredSsh).empty());
        gtk_entry_set_placeholder_text(GTK_ENTRY(passwordEntry), reusable ? "Override saved password" : "Password (optional)");
        enteredSshSecret.clear();
        gtk_button_set_label(GTK_BUTTON(sshButton), configuredSsh ? "SSH on…" : "SSH…");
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
        gtk_drop_down_set_selected(GTK_DROP_DOWN(profilePicker), profile - profiles.begin() + 1);
        pickProfile();
        if (!retryPassword.contains(profile->id) &&
            (profile->rememberPassword || !sessionProfilePasswords.password(&*profile, profile->address, profile->ssh).empty())) open();
        else gtk_widget_grab_focus(passwordEntry);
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

    void replaceProfileLabel(size_t index) {
        const auto previous = gtk_drop_down_get_selected(GTK_DROP_DOWN(profilePicker));
        const auto title = profiles[index].displayName();
        const char* replacement[] = {title.c_str(), nullptr};
        syncingProfileNames = true;
        gtk_string_list_splice(profileNames(), index + 1, 1, replacement);
        gtk_drop_down_set_selected(GTK_DROP_DOWN(profilePicker), previous);
        syncingProfileNames = false;
    }

    GtkWidget* showConnections() {
        if (busy || !profileStoreReady) return nullptr;
        auto modal = queryWindow("Connections", 745, 420);
        ConnectionLibrary::Actions actions;
        actions.connect = [this](std::string id, bool reconnect) { prepareSavedConnection(id, reconnect); };
        actions.disconnect = [this] { disconnect(); };
        actions.remove = [this](std::string id) { confirmRemoveProfile(std::move(id)); };
        actions.create = [this] { showConnectionEditor(); };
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
            replaceProfileLabel(index);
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
            gtk_string_list_append(profileNames(), copy.displayName().c_str());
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

    GtkWidget* showConnectionEditor(std::string id = {}) {
        if (busy || !profileStoreReady) return nullptr;
        std::optional<SavedConnection> original;
        if (!id.empty()) {
            auto profile = std::ranges::find(profiles, id, &SavedConnection::id);
            if (profile == profiles.end()) return nullptr;
            original = *profile;
        }
        std::string priorAddress;
        try {
            if (original) priorAddress = Database::savedAddress(original->address);
        } catch (const std::exception& error) {
            gtk_label_set_text(GTK_LABEL(status), error.what());
            return nullptr;
        }
        auto modal = queryWindow(original ? "Edit PostgreSQL connection" : "New PostgreSQL connection", 590, 520);
        const auto sessionCredential = original ? sessionProfilePasswords.password(&*original, original->address, original->ssh) : "";
        ConnectionEditor::Actions actions;
        const auto approve = askOnMainThread(GTK_WINDOW(modal));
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
                throw std::runtime_error("Enter a password or clear Remember password for this connection.");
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
            const auto position = existing - profiles.begin();
            if (existing == profiles.end()) {
                profiles.push_back(updated);
                gtk_string_list_append(profileNames(), updated.displayName().c_str());
            } else {
                *existing = updated;
                replaceProfileLabel(position);
                if (gtk_drop_down_get_selected(GTK_DROP_DOWN(profilePicker)) == position + 1 && original &&
                    g_strcmp0(gtk_editable_get_text(GTK_EDITABLE(entry)), original->address.c_str()) == 0) pickProfile();
            }
            if (*opening) {
                gtk_drop_down_set_selected(GTK_DROP_DOWN(profilePicker), static_cast<guint>(position + 1));
                pickProfile();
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
                "Profile saved. The active session still uses its earlier endpoint." : "Saved " + updated.name + ".";
            gtk_label_set_text(GTK_LABEL(status), (message + notice).c_str());
            updateControls();
        };
        auto view = new ConnectionEditor::View(GTK_WINDOW(modal), G_APPLICATION(app), original, std::move(actions));
        g_object_set_data_full(G_OBJECT(modal), "connection-editor", view, +[](gpointer data) {
            delete static_cast<ConnectionEditor::View*>(data);
        });
        try {
            view->show();
        } catch (const std::exception& error) {
            gtk_window_destroy(GTK_WINDOW(modal));
            gtk_label_set_text(GTK_LABEL(status), error.what());
            return nullptr;
        }
        return modal;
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
        auto remember = gtk_check_button_new_with_label("Remember SSH secret when saving the profile");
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
            if (form->prior) gtk_editable_set_text(GTK_EDITABLE(form->owner->passwordEntry), "");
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
                gtk_editable_set_text(GTK_EDITABLE(form->owner->passwordEntry), "");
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
            gtk_label_set_text(GTK_LABEL(profileNotice), "Enter a profile name.");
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
                const auto displayName = profile.displayName();
                activeProfile = profile.id;
                activeProduction = profile.production;
                if (isNew) {
                    workspaceWritable = true;
                    gtk_string_list_append(profileNames(), displayName.c_str());
                } else {
                    const char* replacement[] = {displayName.c_str(), nullptr};
                    gtk_string_list_splice(profileNames(), index + 1, 1, replacement);
                }
                gtk_drop_down_set_selected(GTK_DROP_DOWN(profilePicker), index + 1);
                pickProfile();
                gtk_menu_button_popdown(GTK_MENU_BUTTON(profileSave));
                gtk_label_set_text(GTK_LABEL(status), ("Saved " + profile.name + "." + outcome.connectionLabel).c_str());
                flushDrafts();
            }, password, "Saving PostgreSQL profile…");
        } catch (const std::exception& error) {
            gtk_label_set_text(GTK_LABEL(profileNotice), error.what());
        }
    }

    void confirmRemoveProfile(std::string id = {}) {
        auto found = std::ranges::find(profiles, id, &SavedConnection::id);
        const auto target = id.empty() ? selectedConnection() : found == profiles.end() ? nullptr : &*found;
        if (!target || busy || !profileStoreReady) return;
        auto alert = gtk_alert_dialog_new("Remove saved profile?");
        auto details = target->name + " and its remembered password will be removed from the connection list. Saved SQL and the current session are kept.";
        gtk_alert_dialog_set_detail(alert, details.c_str());
        const char* buttons[] = {"Cancel", "Remove profile", nullptr};
        gtk_alert_dialog_set_buttons(alert, buttons);
        gtk_alert_dialog_set_cancel_button(alert, 0);
        gtk_alert_dialog_set_default_button(alert, 0);
        struct Removal { Workspace* owner; std::string id; };
        auto removal = new Removal{this, target->id};
        gtk_menu_button_popdown(GTK_MENU_BUTTON(profileSave));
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
            const auto currentSelection = gtk_drop_down_get_selected(GTK_DROP_DOWN(profilePicker));
            const auto removedSelection = index + 1;
            syncingProfileNames = true;
            profiles = std::move(*saved);
            gtk_string_list_remove(profileNames(), index + 1);
            if (currentSelection != GTK_INVALID_LIST_POSITION) {
                gtk_drop_down_set_selected(GTK_DROP_DOWN(profilePicker),
                    currentSelection == removedSelection ? 0 : currentSelection - (currentSelection > removedSelection));
            }
            syncingProfileNames = false;
            if (currentSelection == removedSelection) pickProfile();
            gtk_label_set_text(GTK_LABEL(status), ("Removed saved profile " + profile.name + "." + outcome.connectionLabel).c_str());
        }, {}, "Removing saved profile…");
    }
