// Members of struct Workspace (main.cpp). Included inside the struct body; not compiled on its own.
    // docs/engine-connections.md, SSH host-key confirmation. Before any credential is sent to a bastion whose key
    // is not recorded yet: trust a key the user's ~/.ssh/known_hosts already lists, otherwise fetch the key without
    // authenticating and ask. Returns true when the connection continues later (or was cancelled).
    bool settleSshHostKey(void (Workspace::*resume)()) {
        if (!configuredSsh || !configuredSsh->hostKey.empty()) return false;
        const auto settings = *configuredSsh;
        auto probe = std::make_shared<SshHostKeyProbe>();
        perform({}, [probe, settings](const auto&, const auto&) {
            *probe = SshHostKeys::probe(settings.host, settings.port);
            return Result{};
        }, [this, probe, settings, resume](Result) {
            const auto sameRoute = [this, settings] {
                return configuredSsh && configuredSsh->host == settings.host && configuredSsh->port == settings.port &&
                    configuredSsh->user == settings.user && configuredSsh->hostKey.empty();
            };
            if (!sameRoute()) return;
            if (probe->listedByUser) {
                configuredSsh->hostKey = probe->key.recorded();
                (this->*resume)();
                return;
            }
            confirmSshHostKey(GTK_WINDOW(window), settings, *probe, [this, sameRoute, key = probe->key, resume](bool trusted) {
                if (!trusted) {
                    gtk_label_set_text(GTK_LABEL(status), "SSH connection cancelled. No host key was recorded.");
                    return;
                }
                if (!sameRoute() || busy) return;
                configuredSsh->hostKey = key.recorded();
                (this->*resume)();
            });
        }, {}, "Checking the SSH server's host key…");
        return true;
    }

    // An AdwAlertDialog: inside the main window, or over the connection editor that asked. Escape, Cancel or the
    // parent going away all answer "not trusted", so a waiting worker thread always gets an answer.
    static void confirmSshHostKey(GtkWindow* parent, const SshSettings& settings, const SshHostKeyProbe& probe,
                                  std::function<void(bool)> decided) {
        auto dialog = adw_alert_dialog_new("Verify the SSH server", nullptr);
        const auto endpoint = settings.user + "@" + (settings.host.find(':') != std::string::npos ? "[" + settings.host + "]" : settings.host) +
            ":" + std::to_string(settings.port);
        const auto detail = "DB Cowboy has not connected to " + endpoint + " before. Check that this fingerprint matches "
            "the server's before you trust it.\n\n" + probe.fingerprint.display();
        adw_alert_dialog_set_body(ADW_ALERT_DIALOG(dialog), detail.c_str());
        adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(dialog), "cancel", "Cancel", "trust", "Trust and connect", nullptr);
        adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(dialog), "cancel");
        adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(dialog), "cancel");
        struct Decision {
            std::function<void(bool)> decided;
            bool answered = false;
            void answer(bool trusted) {
                if (answered) return;
                answered = true;
                decided(trusted);
            }
        };
        g_signal_connect_data(dialog, "response", G_CALLBACK(+[](AdwAlertDialog*, const char* response, gpointer data) {
            static_cast<Decision*>(data)->answer(g_strcmp0(response, "trust") == 0);
        }), new Decision{std::move(decided)}, +[](gpointer data, GClosure*) {
            std::unique_ptr<Decision> decision(static_cast<Decision*>(data));
            decision->answer(false);
        }, GConnectFlags{});
        const bool shown = parent && gtk_widget_get_visible(GTK_WIDGET(parent));
        adw_dialog_present(ADW_DIALOG(dialog), shown ? GTK_WIDGET(parent) : nullptr);
    }

    // The same question from a worker thread (the connection editor tests and opens on one): ask on the GTK main
    // thread and wait for the answer. The parent window is kept alive until the answer arrives.
    using HostKeyApproval = std::function<bool(const SshSettings&, const SshHostKeyProbe&)>;
    static HostKeyApproval askOnMainThread(GtkWindow* parent) {
        return [parent](const SshSettings& settings, const SshHostKeyProbe& probe) {
            struct Question { GtkWindow* parent; SshSettings settings; SshHostKeyProbe probe; std::promise<bool> answer; };
            auto question = new Question{GTK_WINDOW(g_object_ref(parent)), settings, probe, {}};
            auto answer = question->answer.get_future();
            g_idle_add(+[](gpointer data) -> gboolean {
                auto question = static_cast<Question*>(data);
                confirmSshHostKey(question->parent, question->settings, question->probe, [question](bool trusted) {
                    std::unique_ptr<Question> done(question);
                    g_object_unref(done->parent);
                    done->answer.set_value(trusted);
                });
                return G_SOURCE_REMOVE;
            }, question);
            return answer.get();
        };
    }

    void open() {
        if (busy || !pending.empty()) return;
        std::string address = gtk_editable_get_text(GTK_EDITABLE(entry));
        if (address.empty()) return;
        if (settleSshHostKey(&Workspace::open)) return;
        std::string entered = gtk_editable_get_text(GTK_EDITABLE(passwordEntry));
        auto selected = selectedConnection();
        const auto profile = selected && selected->address == address ? std::optional(*selected) : std::nullopt;
        const bool savedRoute = profile && profile->acceptsRoute(configuredSsh);
        if (entered.empty() && savedRoute && retryPassword.contains(profile->id)) {
            gtk_label_set_text(GTK_LABEL(status), "Enter a password to retry this connection.");
            gtk_widget_grab_focus(passwordEntry);
            return;
        }
        if (entered.empty()) entered = sessionProfilePasswords.password(profile ? &*profile : nullptr, address, configuredSsh);
        auto passwordKey = profile && profile->acceptsRoute(configuredSsh) && profile->rememberPassword
            ? profile->passwordKey() : "";
        auto prepared = std::make_shared<PreparedConnection>();
        const auto config = configuredSsh;
        const auto sshSecret = enteredSshSecret;
        const auto storedSshId = profile ? rememberedSshProfile(&*profile, profile->id, config) : "";
        perform(address, [passwordKey, prepared, config, sshSecret, storedSshId](const auto& address, const auto& entered) {
                *prepared = prepareConnection(address, entered, passwordKey, config, sshSecret, storedSshId);
                return Result{};
            }, [this, address, profile, prepared](Result) {
                finishConnecting(address, profile ? &*profile : nullptr, std::move(*prepared));
            }, std::move(entered), "Connecting to PostgreSQL…", {}, {},
            [this, id = savedRoute ? profile->id : std::string{}](const auto& failure) {
                if (!id.empty()) {
                    connectionFailures[id] = failure ? std::string(failure->headline()) + ". " + failure->advice() :
                        "Could not open the saved connection. Review its endpoint settings.";
                    if (failure && failure->stage == ConnectionProbeFailure::Stage::signIn) retryPassword.insert(id);
                }
                if (!uri.empty()) {
                    const auto message = std::string(gtk_label_get_text(GTK_LABEL(status))) + "\nThe active PostgreSQL session is still open.";
                    gtk_label_set_text(GTK_LABEL(status), message.c_str());
                }
            });
    }

    struct ConnectionTransport {
        std::string address, secret;
        std::optional<SshSettings> settings;
        std::shared_ptr<SshTunnel> tunnel;
    };

    struct PreparedConnection {
        Result catalogue;
        std::vector<std::string> extensions;
        std::string credential;
        ConnectionTransport transport;
    };

    static PreparedConnection prepareConnection(const std::string& address, const std::string& entered, const std::string& passwordKey,
                                                 const std::optional<SshSettings>& config, const std::string& sshSecret,
                                                 const std::string& storedSshId, const HostKeyApproval& approve = {}) {
        auto credential = checkedProfileCredential(address, entered, passwordKey);
        auto transport = checkedConnectTransport(address, config, sshSecret, storedSshId, approve);
        std::vector<std::string> extensions;
        auto catalogue = Database(transport.address, credential).workspaceCatalogue(extensions);
        return {std::move(catalogue), std::move(extensions), std::move(credential), std::move(transport)};
    }

    void finishConnecting(const std::string& address, const SavedConnection* profile, PreparedConnection prepared, bool recordRecent = true) {
        const auto id = profile ? profile->id : std::string{};
        const bool switched = activeProfile != id;
        if (switched) flushDrafts();
        auto& transport = prepared.transport;
        const auto reviewedWrites = profile && profile->allowsReviewedWrites(transport.settings);
        sourceUri = address;
        uri = std::move(transport.address);
        resetHomeSnapshot();
        setInstalledExtensions(prepared.extensions);
        tunnel = std::move(transport.tunnel);
        connectedSsh = std::move(transport.settings);
        activeProfileSettings = profile && profile->address == address && profile->acceptsRoute(connectedSsh) ?
            std::optional(*profile) : std::nullopt;
        if (activeProfileSettings) { connectionFailures.erase(id); retryPassword.erase(id); }
        configuredSsh = connectedSsh;
        sessionSshSecret = std::move(transport.secret);
        enteredSshSecret.clear();
        activeProduction = profile && profile->production;
        password = std::move(prepared.credential);
        if (profile && profile->acceptsRoute(connectedSsh))
            sessionProfilePasswords.remember(password, *profile, address, connectedSsh);
        gtk_label_set_text(GTK_LABEL(endpoint), (prepared.catalogue.connectionLabel + (tunnel ? " · SSH" : "")).c_str());
        gtk_editable_set_text(GTK_EDITABLE(passwordEntry), "");
        if (!profile) gtk_editable_set_text(GTK_EDITABLE(entry), "");
        clearResults();
        gtk_check_button_set_active(GTK_CHECK_BUTTON(readOnlySQL), !reviewedWrites);
        gtk_check_button_set_active(GTK_CHECK_BUTTON(writeToggle), reviewedWrites);
        gtk_editable_set_text(GTK_EDITABLE(explorerSearch), "");
        fillRelations(prepared.catalogue);
        gtk_label_set_text(GTK_LABEL(title), "Select a relation or run SQL");
        auto message = std::string(reviewedWrites ? "PostgreSQL · Writes require review" : "PostgreSQL · Read-only");
        if (prepared.catalogue.truncated) message += " · Showing the first 2,000 relations";
        if (prepared.catalogue.rows.empty()) message += " · No readable tables or views for this role";
        gtk_label_set_text(GTK_LABEL(status), message.c_str());
        if (profile && recordRecent) rememberConnected(id);
        if (switched) restoreDrafts(id);
        if (!profile) lastRelation.reset();
        else resumeWorkspaceOutput();
    }

    static std::string rememberedSshProfile(const SavedConnection* profile, const std::string& id,
                                           const std::optional<SshSettings>& settings) {
        if (id.empty() || !profile || !profile->ssh || !settings || !profile->ssh->rememberSecret) return {};
        const auto& saved = *profile->ssh;
        return settings->matchesAuthentication(saved) ? (profile->sshSecretId.empty() ? id : profile->sshSecretId) : "";
    }

    // With an approval callback, an unrecorded bastion key is settled here (known_hosts, else ask) before any
    // credential is read or sent; without one, the tunnel refuses an unrecorded key.
    static ConnectionTransport connectTransport(const std::string& address, std::optional<SshSettings> settings,
                                                std::string secret, const std::string& rememberedId,
                                                const HostKeyApproval& approve = {}) {
        if (!settings) return {address, {}, std::nullopt, {}};
        if (settings->hostKey.empty() && approve) {
            const auto probe = SshHostKeys::probe(settings->host, settings->port);
            if (!probe.listedByUser && !approve(*settings, probe))
                throw std::runtime_error("SSH connection cancelled. No host key was recorded.");
            settings->hostKey = probe.key.recorded();
        }
        if (secret.empty() && !rememberedId.empty()) {
            auto saved = ProfilePasswords::read(rememberedId + ":ssh");
            if (!saved || saved->empty()) throw std::runtime_error("Enter the SSH password or passphrase. Its desktop keyring item is missing.");
            secret = std::move(*saved);
        }
        const auto target = Database::tunnelTarget(address);
        auto tunnel = SshTunnel::open(*settings, secret, target.destination, target.port);
        settings->hostKey = tunnel->recordedKey();
        return {Database::tunneledAddress(address, tunnel->port()), std::move(secret), std::move(settings), std::move(tunnel)};
    }

    static std::string profileCredential(const std::string& address, const std::string& entered, const std::string& rememberedId) {
        auto credential = entered.empty() ? Database::urlPassword(address) : entered;
        if (!credential.empty() || rememberedId.empty()) return credential;
        auto saved = ProfilePasswords::read(rememberedId);
        if (!saved || saved->empty())
            throw std::runtime_error("Enter a password. This profile's desktop keyring item is missing.");
        return std::move(*saved);
    }

    static std::string checkedProfileCredential(const std::string& address, const std::string& entered,
                                                const std::string& rememberedId) {
        try { return profileCredential(address, entered, rememberedId); }
        catch (const std::exception& error) { throw ConnectionProbeFailure(ConnectionProbeFailure::Stage::signIn, error.what()); }
    }

    static ConnectionTransport checkedConnectTransport(const std::string& address, const std::optional<SshSettings>& config,
                                                        const std::string& secret, const std::string& rememberedId,
                                                        const HostKeyApproval& approve = {}) {
        try { return connectTransport(address, config, secret, rememberedId, approve); }
        catch (const std::exception& error) { throw ConnectionProbeFailure(ConnectionProbeFailure::Stage::ssh, error.what()); }
    }

    void testConnection() {
        if (busy) return;
        std::string address = gtk_editable_get_text(GTK_EDITABLE(entry));
        if (address.empty()) {
            gtk_label_set_text(GTK_LABEL(profileNotice), "Enter a PostgreSQL connection URL.");
            return;
        }
        if (settleSshHostKey(&Workspace::testConnection)) return;
        auto selected = selectedConnection();
        std::string storedId = selected && selected->acceptsRoute(configuredSsh) && selected->rememberPassword &&
            selected->address == address ? selected->passwordKey() : "";
        std::string sshId = selected && selected->address == address ? selected->id : "";
        auto storedSshId = rememberedSshProfile(selected, sshId, configuredSsh);
        std::string entered = gtk_editable_get_text(GTK_EDITABLE(passwordEntry));
        if (entered.empty()) entered = sessionProfilePasswords.password(selected, address, configuredSsh);
        auto transport = std::make_shared<ConnectionTransport>();
        gtk_menu_button_popdown(GTK_MENU_BUTTON(profileSave));
        perform(address, [storedId, storedSshId, transport, config = configuredSsh, secret = enteredSshSecret](const auto& address, const auto& entered) {
            *transport = connectTransport(address, config, secret, storedSshId);
            return Database(transport->address, profileCredential(address, entered, storedId)).query("SELECT current_user", 1);
        }, [this, transport](Result result) {
            auto actor = result.rows.empty() ? "unknown" : result.rows.front().front();
            if (transport->settings) configuredSsh = transport->settings;
            gtk_label_set_text(GTK_LABEL(status), ("Connected to " + result.connectionLabel + " as " + actor +
                (transport->settings ? " through SSH." : ".")).c_str());
        }, std::move(entered), "Testing PostgreSQL connection…");
    }

    void fillRelations(const Result& result) {
        selection = -1;
        relations.clear();
        while (auto child = gtk_list_box_get_row_at_index(GTK_LIST_BOX(objects), 0))
            gtk_list_box_remove(GTK_LIST_BOX(objects), GTK_WIDGET(child));
        for (const auto& row : result.rows) {
            relations.push_back(Database::catalogueRelation(row));
            insertExplorerRow(relations.back());
        }
    }

    void insertExplorerRow(const Relation& relation, int position = -1) {
        auto row = gtk_list_box_row_new();
        auto name = label(relation.name);
        pad(name, 7);
        gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), name);
        g_object_set_data_full(G_OBJECT(row), "schema", g_strdup(relation.schema.c_str()), g_free);
        const auto qualified = relation.schema + "." + relation.name;
        g_object_set_data_full(G_OBJECT(row), "qualified-name", g_strdup(qualified.c_str()), g_free);
        gtk_widget_set_tooltip_text(row, qualified.c_str());
        gtk_accessible_update_property(GTK_ACCESSIBLE(row), GTK_ACCESSIBLE_PROPERTY_LABEL, qualified.c_str(), -1);
        gtk_list_box_insert(GTK_LIST_BOX(objects), row, position);
    }

    void refreshSchema(std::string committed = {}) {
        if (busy || uri.empty()) return;
        const auto selected = selection < 0 ? std::nullopt : std::optional(relations.at(selection));
        std::vector<Relation> targets;
        if (selected) targets.push_back(*selected);
        if (inspectedRelation && inspectedRelation != selected) targets.push_back(*inspectedRelation);
        for (const auto& change : pending)
            if (std::ranges::find(targets, change.relation) == targets.end()) targets.push_back(change.relation);
        auto extensions = std::make_shared<std::vector<std::string>>();
        auto cancellation = std::make_shared<SQLCancellation>(SQLCancellation::Kind::read);
        auto progress = committed.empty() ? std::string("Refreshing schema…") : committed + " Refreshing schema…";
        perform(uri, [extensions, targets = std::move(targets), cancellation, committed](const auto& address, const auto& credential) {
            try {
                cancellation->checkpoint();
                Database db(address, credential);
                return db.cancellableOperation(*cancellation, [&](Database& database) { return database.workspaceCatalogue(*extensions, targets); });
            } catch (const std::exception& error) {
                if (committed.empty()) throw;
                throw std::runtime_error(committed + " Schema refresh did not finish. " + error.what());
            }
        }, [this, selected, extensions, committed](Result catalogue) {
            setInstalledExtensions(*extensions);
            fillRelations(catalogue);
            if (selected) {
                auto current = std::ranges::find_if(relations, [&](const Relation& relation) {
                    return relation.schema == selected->schema && relation.name == selected->name;
                });
                if (current != relations.end()) {
                    restoringRelationSelection = true;
                    gtk_list_box_select_row(GTK_LIST_BOX(objects), gtk_list_box_get_row_at_index(GTK_LIST_BOX(objects), current - relations.begin()));
                    restoringRelationSelection = false;
                }
            }
            const bool invalidated = inspectedRelation && std::ranges::find(relations, *inspectedRelation) == relations.end();
            if (invalidated) {
                show({});
                gtk_label_set_text(GTK_LABEL(title), "Select a relation or run SQL");
            }
            auto message = catalogue.truncated ? std::string("Schema refreshed · Preview limited") :
                "Schema refreshed · " + std::to_string(relations.size()) + (relations.size() == 1 ? " relation" : " relations");
            if (invalidated) message += " · The inspected relation changed or is no longer readable";
            if (!committed.empty()) message = committed + " " + message;
            gtk_label_set_text(GTK_LABEL(status), message.c_str());
        }, password, progress.c_str(), cancellation);
    }

    void clearResults() {
        displayedQueryEditor = nullptr;
        closeCellMenu();
        if (auto previous = gtk_widget_get_first_child(output))
            gtk_box_remove(GTK_BOX(output), previous);
        displayed = {};
        gridOptions = {};
        resultColumnWidths.clear();
        visibleResultRows.clear();
        gtk_editable_set_text(GTK_EDITABLE(gridSearch), "");
        resultRelation.reset();
        inspectedRelation.reset();
        selectedRow = noRow;
        checkedRows.clear();
        gtk_check_button_set_active(GTK_CHECK_BUTTON(writeToggle), false);
        for (auto& tab : queryTabs) {
            tab.result = {};
            tab.plans.clear();
            tab.selectedPlan.reset();
            tab.selectedResult = 0;
            tab.heading = "Query results";
            tab.batch.clear();
        }
        gtk_widget_set_visible(resultPicker, false);
        showInspector(selectedRow);
        selection = -1;
        relations.clear();
        while (auto child = gtk_list_box_get_row_at_index(GTK_LIST_BOX(objects), 0))
            gtk_list_box_remove(GTK_LIST_BOX(objects), GTK_WIDGET(child));
    }

    void disconnect() {
        if (busy || !pending.empty()) return;
        flushDrafts();
        uri.clear();
        resetHomeSnapshot();
        setInstalledExtensions({});
        sourceUri.clear();
        tunnel.reset();
        connectedSsh.reset();
        activeProfileSettings.reset();
        sessionSshSecret.clear();
        enteredSshSecret.clear();
        activeProduction = false;
        password.clear();
        gtk_check_button_set_active(GTK_CHECK_BUTTON(readOnlySQL), true);
        gtk_editable_set_text(GTK_EDITABLE(passwordEntry), "");
        clearResults();
        gtk_label_set_text(GTK_LABEL(endpoint), "");
        gtk_label_set_text(GTK_LABEL(title), "Connect to PostgreSQL");
        gtk_label_set_text(GTK_LABEL(status), "Disconnected");
        updateControls();
    }
