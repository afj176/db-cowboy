#pragma once

#include "connection_library.hpp"
#include "rowdy_art.hpp"

namespace ConnectionEditor {
struct Actions {
    std::function<std::string(SavedConnection&, const std::string&, const std::string&, GCancellable*)> test;
    std::function<std::string(SavedConnection&, const std::string&, const std::string&)> save;
    std::function<std::string(SavedConnection&, const std::string&, const std::string&)> open;
    std::function<void(SavedConnection, std::string, bool)> accepted;
};

class View {
    enum class Action { test, save, open };
    struct Operation {
        SavedConnection candidate;
        std::string password, sshSecret, report;
        Action action;
        std::optional<ConnectionProbeFailure> diagnostic;
    };

    GtkWindow* window;
    GApplication* app;
    std::optional<SavedConnection> original;
    Actions actions;
    GtkWidget *form{}, *name{}, *host{}, *port{}, *database{}, *user{}, *password{}, *tls{}, *passwordPolicy{};
    GtkWidget *tag{}, *favorite{}, *production{}, *status{}, *test{}, *save{}, *close{};
    GtkWidget *technicalDetails{}, *technicalText{};
    GtkWidget *editFailure{}, *copyDiagnostic{}, *copyFeedback{}, *sshOptions{}, *certificateOptions{};
    GtkWidget *sshEnabled{}, *sshHost{}, *sshPort{}, *sshUser{}, *sshKey{}, *sshSecret{}, *sshRemember{}, *sshTrust{};
    GtkWidget *importSource{}, *rootCertificate{}, *clientCertificate{}, *clientKey{};
    GtkWidget *access{}, *open{};
    std::optional<std::string> importedAddress;
    std::optional<SshSettings> draftSsh;
    std::optional<ConnectionProbeFailure::Stage> failedStage;
    bool working = false;
    bool completedTest = false;
    std::unique_ptr<GCancellable, decltype(&g_object_unref)> probe{nullptr, g_object_unref};

    static std::string value(GtkWidget* widget) {
        return gtk_editable_get_text(GTK_EDITABLE(widget));
    }

    void showStatus(const char* message, const ConnectionProbeFailure* failure = nullptr) {
        completedTest = false;
        failedStage = failure ? std::optional(failure->stage) : std::nullopt;
        if (failure) gtk_button_set_label(GTK_BUTTON(editFailure), failure->actionTitle());
        gtk_widget_set_visible(editFailure, failure != nullptr);
        gtk_widget_set_visible(copyDiagnostic, failure != nullptr);
        gtk_label_set_text(GTK_LABEL(copyFeedback), "");
        gtk_expander_set_expanded(GTK_EXPANDER(technicalDetails), false);
        gtk_label_set_text(GTK_LABEL(technicalText), failure ? failure->what() : "");
        gtk_widget_set_visible(technicalDetails, failure && *failure->what());
        const auto diagnostic = failure ? std::string(failure->headline()) + "\n" + failure->advice() : std::string{};
        gtk_label_set_text(GTK_LABEL(status), failure ? diagnostic.c_str() : message);
    }

    void clearTestResult() {
        if (!working && (failedStage || completedTest)) showStatus("");
    }

    void copyReport(bool includeDetails) {
        if (!failedStage) return;
        std::string report = gtk_label_get_text(GTK_LABEL(status));
        if (includeDetails) {
            const auto details = gtk_label_get_text(GTK_LABEL(technicalText));
            if (!*details) return;
            report += "\n\n";
            report += details;
        }
        gdk_clipboard_set_text(gtk_widget_get_clipboard(GTK_WIDGET(window)), report.c_str());
        gtk_label_set_text(GTK_LABEL(copyFeedback), includeDetails ? "Technical details copied" : "Diagnostic summary copied");
    }

    void invalidateCredentials(bool sshChanged = false) {
        if (*gtk_editable_get_text(GTK_EDITABLE(password))) {
            g_object_set(password, "placeholder-text", "Re-enter for this endpoint", nullptr);
            gtk_editable_set_text(GTK_EDITABLE(password), "");
        }
        if (sshChanged && *gtk_editable_get_text(GTK_EDITABLE(sshSecret))) {
            g_object_set(sshSecret, "placeholder-text", "Re-enter for this SSH route", nullptr);
            gtk_editable_set_text(GTK_EDITABLE(sshSecret), "");
        }
        clearTestResult();
    }

    void focusOnFailure() {
        if (!failedStage) return;
        using Stage = ConnectionProbeFailure::Stage;
        switch (*failedStage) {
        case Stage::ssh:
            gtk_expander_set_expanded(GTK_EXPANDER(sshOptions), true);
            gtk_widget_grab_focus(sshHost);
            break;
        case Stage::reach: gtk_widget_grab_focus(host); break;
        case Stage::encryption:
            gtk_expander_set_expanded(GTK_EXPANDER(certificateOptions), true);
            gtk_widget_grab_focus(tls);
            break;
        case Stage::signIn: gtk_widget_grab_focus(password); break;
        case Stage::database: gtk_widget_grab_focus(database); break;
        }
    }

    std::string candidateAddress() const {
        const auto mode = gtk_drop_down_get_selected(GTK_DROP_DOWN(tls));
        Database::ConnectionFields fields{value(host), value(port), value(database), value(user), Database::sslModes.at(mode),
            value(rootCertificate), value(clientCertificate), value(clientKey)};
        return Database::connectionAddress(fields, importedAddress ? importedAddress : (original ? std::optional(original->address) : std::nullopt));
    }

    void loadConnection() {
        try {
            auto imported = Database::importConnection(value(importSource));
            const auto fields = Database::connectionFields(imported.address);
            const auto mode = std::ranges::find(Database::sslModes, fields.sslMode);
            gtk_drop_down_set_selected(GTK_DROP_DOWN(tls), mode - Database::sslModes.begin());
            const std::pair<GtkWidget*, const std::string*> entries[] = {
                {host, &fields.host}, {port, &fields.port}, {database, &fields.database}, {user, &fields.user},
                {rootCertificate, &fields.rootCertificate},
                {clientCertificate, &fields.clientCertificate}, {clientKey, &fields.clientKey}
            };
            for (const auto& [entry, text] : entries) gtk_editable_set_text(GTK_EDITABLE(entry), text->c_str());
            g_object_set(password, "placeholder-text", "Password", nullptr);
            gtk_editable_set_text(GTK_EDITABLE(password), imported.password.c_str());
            gtk_editable_set_text(GTK_EDITABLE(importSource), "");
            importedAddress = std::move(imported.address);
            showStatus("Connection fields imported.");
        } catch (const std::exception& error) {
            showStatus(error.what());
        }
    }

    void copyConnection() {
        try {
            const auto address = candidateAddress();
            gdk_clipboard_set_text(gtk_widget_get_clipboard(GTK_WIDGET(window)), address.c_str());
            showStatus("Copied PostgreSQL URL without the password.");
        } catch (const std::exception& error) {
            showStatus(error.what());
        }
    }

    static GtkWidget* certificateInput(const char* title, const std::string& path, GtkWidget** entry) {
        auto row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        *entry = gtk_entry_new();
        gtk_editable_set_text(GTK_EDITABLE(*entry), path.c_str());
        gtk_widget_set_hexpand(*entry, true);
        gtk_accessible_update_property(GTK_ACCESSIBLE(*entry), GTK_ACCESSIBLE_PROPERTY_LABEL, title, -1);
        gtk_box_append(GTK_BOX(row), *entry);
        auto choose = gtk_button_new_with_label("Choose…");
        auto description = std::string("Choose ") + title;
        gtk_accessible_update_property(GTK_ACCESSIBLE(choose), GTK_ACCESSIBLE_PROPERTY_LABEL, description.c_str(), -1);
        g_object_set_data_full(G_OBJECT(choose), "file-title", g_strdup(description.c_str()), g_free);
        g_signal_connect(choose, "clicked", G_CALLBACK(+[](GtkButton* source, gpointer data) {
            auto input = GTK_EDITABLE(data);
            auto picker = gtk_file_dialog_new();
            gtk_file_dialog_set_title(picker, static_cast<const char*>(g_object_get_data(G_OBJECT(source), "file-title")));
            gtk_file_dialog_open(picker, GTK_WINDOW(gtk_widget_get_root(GTK_WIDGET(source))), nullptr,
                +[](GObject* source, GAsyncResult* result, gpointer data) {
                    auto input = GTK_EDITABLE(data);
                    auto selected = gtk_file_dialog_open_finish(GTK_FILE_DIALOG(source), result, nullptr);
                    if (selected) {
                        auto path = g_file_get_path(selected);
                        if (path) gtk_editable_set_text(input, path);
                        g_free(path);
                        g_object_unref(selected);
                    }
                    g_object_unref(input);
                }, g_object_ref(input));
            g_object_unref(picker);
        }), *entry);
        gtk_box_append(GTK_BOX(row), choose);
        return row;
    }

    SavedConnection candidate() const {
        auto result = original.value_or(SavedConnection{});
        if (!original) {
            std::unique_ptr<char, decltype(&g_free)> id(g_uuid_string_random(), g_free);
            result.id = id.get();
        }
        auto old = original ? std::optional(original->address) : std::nullopt;
        result.address = candidateAddress();
        result.name = SQLLanguage::trim(value(name));
        if (result.name.empty()) result.name = Database::profileEndpoint(result.address);
        result.tag = SQLLanguage::trim(value(tag));
        result.favorite = gtk_check_button_get_active(GTK_CHECK_BUTTON(favorite));
        result.production = gtk_check_button_get_active(GTK_CHECK_BUTTON(production));
        result.setPasswordPolicy(static_cast<ProfilePasswordPolicy>(gtk_drop_down_get_selected(GTK_DROP_DOWN(passwordPolicy))));
        result.startsReadOnly = gtk_drop_down_get_selected(GTK_DROP_DOWN(access)) != 1;
        result.ssh.reset();
        if (gtk_check_button_get_active(GTK_CHECK_BUTTON(sshEnabled))) {
            const auto port = value(sshPort);
            const int number = !port.empty() && port.size() <= 5 && port.find_first_not_of("0123456789") == std::string::npos
                ? std::stoi(port) : 0;
            SshSettings settings{SQLLanguage::trim(value(sshHost)), SQLLanguage::trim(value(sshUser)), value(sshKey),
                                 {}, number, gtk_check_button_get_active(GTK_CHECK_BUTTON(sshRemember)) != 0};
            if (settings.host.empty() || settings.user.empty() || number < 1 || number > 65535)
                throw std::runtime_error("Enter an SSH host, user, and port from 1 to 65535.");
            if (!settings.keyFile.empty() && !std::filesystem::path(settings.keyFile).is_absolute())
                throw std::runtime_error("Enter an absolute path to the SSH private key.");
            if (draftSsh && draftSsh->host == settings.host && draftSsh->port == number &&
                !gtk_check_button_get_active(GTK_CHECK_BUTTON(sshTrust))) settings.hostKey = draftSsh->hostKey;
            Database::tunnelTarget(result.address);
            result.ssh = std::move(settings);
        }
        if (!old || Database::savedAddress(*old) != result.address || original->ssh != result.ssh) result.lastConnected = 0;
        return result;
    }

    void setWorking(bool active) {
        working = active;
        for (auto widget : {form, test, save, close}) gtk_widget_set_sensitive(widget, !active);
        gtk_widget_set_sensitive(open, !active && static_cast<bool>(actions.open));
        gtk_button_set_label(GTK_BUTTON(close), probe ? "Cancel test" : "Cancel");
        if (probe) gtk_widget_set_sensitive(close, !g_cancellable_is_cancelled(probe.get()));
    }

    void run(Action action) {
        if (working) return;
        try {
            auto result = candidate();
            auto operation = new Operation{std::move(result), gtk_editable_get_text(GTK_EDITABLE(password)),
                sshSecret ? gtk_editable_get_text(GTK_EDITABLE(sshSecret)) : "", {}, action};
            if (action == Action::test) probe.reset(g_cancellable_new());
            setWorking(true);
            showStatus(action == Action::save ? "Saving profile…" : "Checking the connection…");
            g_application_hold(app);
            auto task = g_task_new(window, probe.get(), +[](GObject*, GAsyncResult* async, gpointer data) {
                auto view = static_cast<View*>(data);
                auto task = G_TASK(async);
                auto operation = static_cast<Operation*>(g_task_get_task_data(task));
                auto app = view->app;
                const bool success = g_task_propagate_boolean(task, nullptr);
                const bool cancelled = view->probe && g_cancellable_is_cancelled(view->probe.get());
                view->probe.reset();
                if (!gtk_widget_in_destruction(GTK_WIDGET(view->window)) && gtk_widget_get_visible(GTK_WIDGET(view->window))) {
                    view->setWorking(false);
                    if (success && operation->action != Action::test) {
                        auto action = view->actions.accepted;
                        gtk_window_destroy(view->window);
                        action(std::move(operation->candidate), std::move(operation->report), !operation->password.empty());
                    } else {
                        if (success && operation->candidate.ssh) {
                            view->draftSsh = operation->candidate.ssh;
                            gtk_check_button_set_active(GTK_CHECK_BUTTON(view->sshTrust), FALSE);
                            gtk_widget_set_sensitive(view->sshTrust, view->draftSsh && !view->draftSsh->hostKey.empty());
                        }
                        auto failure = !cancelled && operation->diagnostic ? &*operation->diagnostic : nullptr;
                        view->showStatus(cancelled ? "Connection test cancelled." : operation->report.c_str(), failure);
                        view->completedTest = operation->action == Action::test && !cancelled;
                    }
                }
                g_application_release(app);
            }, this);
            g_task_set_task_data(task, operation, +[](gpointer data) { delete static_cast<Operation*>(data); });
            g_object_set_data(G_OBJECT(task), "connection-editor", this);
            g_task_run_in_thread(task, +[](GTask* task, gpointer, gpointer data, GCancellable* cancel) {
                auto& operation = *static_cast<Operation*>(data);
                auto view = static_cast<View*>(g_object_get_data(G_OBJECT(task), "connection-editor"));
                try {
                    if (operation.action == Action::test) {
                        operation.report = view->actions.test(operation.candidate, operation.password, operation.sshSecret, cancel);
                    } else {
                        const auto& action = operation.action == Action::open ? view->actions.open : view->actions.save;
                        operation.report = action(operation.candidate, operation.password, operation.sshSecret);
                    }
                    g_task_return_boolean(task, true);
                } catch (const ConnectionProbeFailure& failure) {
                    operation.diagnostic = failure;
                    g_task_return_boolean(task, false);
                } catch (const std::exception& error) {
                    operation.report = error.what();
                    g_task_return_boolean(task, false);
                }
            });
            g_object_unref(task);
        } catch (const std::exception& error) {
            showStatus(error.what());
        }
    }

public:
    View(GtkWindow* window, GApplication* app, std::optional<SavedConnection> original, Actions actions)
        : window(window), app(app), original(std::move(original)), actions(std::move(actions)),
          draftSsh(this->original ? this->original->ssh : std::nullopt) {}

    void show() {
        auto body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        gtk_widget_set_margin_start(body, 16);
        gtk_widget_set_margin_end(body, 16);
        gtk_widget_set_margin_top(body, 16);
        gtk_widget_set_margin_bottom(body, 16);
        form = gtk_grid_new();
        gtk_grid_set_row_spacing(GTK_GRID(form), 7);
        gtk_grid_set_column_spacing(GTK_GRID(form), 12);
        int row = 0;
        auto field = [&](const char* title, GtkWidget* control) {
            auto label = gtk_label_new(title);
            gtk_label_set_xalign(GTK_LABEL(label), 0);
            gtk_widget_set_hexpand(control, true);
            gtk_accessible_update_property(GTK_ACCESSIBLE(control), GTK_ACCESSIBLE_PROPERTY_LABEL, title, -1);
            gtk_grid_attach(GTK_GRID(form), label, 0, row, 1, 1);
            gtk_grid_attach(GTK_GRID(form), control, 1, row++, 1, 1);
            return control;
        };
        auto entry = [&](const char* title, const std::string& value) {
            auto control = gtk_entry_new();
            gtk_editable_set_text(GTK_EDITABLE(control), value.c_str());
            return field(title, control);
        };
        auto check = [&](const char* label, bool checked) {
            auto control = gtk_check_button_new_with_label(label);
            gtk_check_button_set_active(GTK_CHECK_BUTTON(control), checked);
            gtk_grid_attach(GTK_GRID(form), control, 1, row++, 1, 1);
            return control;
        };
        const auto settings = original ? Database::connectionFields(original->address) : Database::ConnectionFields{};
        name = entry("Connection name", original ? original->name : "");
        host = entry("Host", settings.host);
        port = entry("Port", settings.port);
        database = entry("Database", settings.database);
        user = entry("User", settings.user);
        password = field("Password", gtk_password_entry_new());
        gtk_grid_attach(GTK_GRID(form), rowdyArt("03-connect", 56), 2, 0, 1, 2);
        passwordPolicy = field("Password storage", gtk_drop_down_new_from_strings(profilePasswordPolicies));
        gtk_drop_down_set_selected(GTK_DROP_DOWN(passwordPolicy), static_cast<guint>(original ? original->passwordPolicy() : ProfilePasswordPolicy::ask));
        const char* modes[Database::sslModes.size() + 1]{};
        modes[0] = original ? "Driver default" : "Automatic";
        for (size_t index = 1; index < Database::sslModes.size(); ++index) modes[index] = Database::sslModes[index];
        tls = field("TLS", gtk_drop_down_new_from_strings(modes));
        const auto match = std::ranges::find(Database::sslModes, settings.sslMode);
        gtk_drop_down_set_selected(GTK_DROP_DOWN(tls), match == Database::sslModes.end() ? 0 : match - Database::sslModes.begin());
        tag = entry("Tag", original ? original->tag : "");
        favorite = check("Favorite", original && original->favorite);
        production = check("Production connection", original && original->production);
        sshOptions = gtk_expander_new("SSH tunnel");
        gtk_grid_attach(GTK_GRID(form), sshOptions, 0, row++, 2, 1);
        certificateOptions = gtk_expander_new("TLS certificates");
        gtk_grid_attach(GTK_GRID(form), certificateOptions, 0, row++, 2, 1);
        auto transfer = gtk_expander_new("Import or copy connection string");
        gtk_grid_attach(GTK_GRID(form), transfer, 0, row++, 2, 1);
        const char* accessOptions[] = {"Read-only", "Review writes before applying", nullptr};
        access = field("On connect", gtk_drop_down_new_from_strings(accessOptions));
        gtk_drop_down_set_selected(GTK_DROP_DOWN(access), original && !original->startsReadOnly ? 1 : 0);
        auto fields = form;
        form = gtk_grid_new();
        gtk_grid_set_row_spacing(GTK_GRID(form), 7);
        gtk_grid_set_column_spacing(GTK_GRID(form), 12);
        gtk_expander_set_child(GTK_EXPANDER(sshOptions), form);
        gtk_expander_set_expanded(GTK_EXPANDER(sshOptions), draftSsh.has_value());
        row = 0;
        const auto initialSsh = draftSsh.value_or(SshSettings{});
        sshEnabled = check("Connect through an SSH bastion", draftSsh.has_value());
        sshHost = entry("SSH host", initialSsh.host);
        sshPort = entry("SSH port", std::to_string(initialSsh.port));
        sshUser = entry("SSH user", initialSsh.user);
        sshKey = entry("Absolute private key path (optional)", initialSsh.keyFile);
        sshSecret = field("SSH password or passphrase", gtk_password_entry_new());
        sshRemember = check("Remember SSH secret in desktop keyring", initialSsh.rememberSecret);
        sshTrust = check("Reset recorded SSH host key", false);
        gtk_widget_set_sensitive(sshTrust, !initialSsh.hostKey.empty());
        form = gtk_grid_new();
        gtk_grid_set_row_spacing(GTK_GRID(form), 7);
        gtk_grid_set_column_spacing(GTK_GRID(form), 12);
        gtk_expander_set_child(GTK_EXPANDER(certificateOptions), form);
        gtk_expander_set_expanded(GTK_EXPANDER(certificateOptions), !settings.rootCertificate.empty() ||
            !settings.clientCertificate.empty() || !settings.clientKey.empty());
        row = 0;
        field("Root CA", certificateInput("Root CA", settings.rootCertificate, &rootCertificate));
        field("Client certificate", certificateInput("Client certificate", settings.clientCertificate, &clientCertificate));
        field("Client private key", certificateInput("Client private key", settings.clientKey, &clientKey));
        auto importRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        importSource = gtk_password_entry_new();
        gtk_accessible_update_property(GTK_ACCESSIBLE(importSource), GTK_ACCESSIBLE_PROPERTY_LABEL,
            "PostgreSQL URL or connection string", -1);
        g_object_set(importSource, "placeholder-text", "PostgreSQL URL or connection string", nullptr);
        gtk_widget_set_hexpand(importSource, true);
        auto load = gtk_button_new_with_label("Import");
        auto copy = gtk_button_new_with_label("Copy PostgreSQL URL");
        g_signal_connect_swapped(load, "clicked", G_CALLBACK(+[](View* view) { view->loadConnection(); }), this);
        g_signal_connect_swapped(copy, "clicked", G_CALLBACK(+[](View* view) { view->copyConnection(); }), this);
        for (auto widget : {importSource, load, copy}) gtk_box_append(GTK_BOX(importRow), widget);
        gtk_expander_set_child(GTK_EXPANDER(transfer), importRow);
        form = fields;
        auto scroll = gtk_scrolled_window_new();
        gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
        gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), form);
        gtk_widget_set_vexpand(scroll, true);
        gtk_box_append(GTK_BOX(body), scroll);
        status = gtk_label_new("");
        gtk_label_set_xalign(GTK_LABEL(status), 0);
        gtk_label_set_wrap(GTK_LABEL(status), true);
        gtk_label_set_selectable(GTK_LABEL(status), true);
        auto feedback = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
        gtk_box_append(GTK_BOX(feedback), status);
        auto diagnosisActions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        editFailure = gtk_button_new();
        gtk_widget_set_halign(editFailure, GTK_ALIGN_START);
        gtk_widget_set_visible(editFailure, false);
        g_signal_connect_swapped(editFailure, "clicked", G_CALLBACK(+[](View* view) { view->focusOnFailure(); }), this);
        gtk_box_append(GTK_BOX(diagnosisActions), editFailure);
        copyDiagnostic = gtk_button_new_with_label("Copy diagnostic summary");
        gtk_widget_set_visible(copyDiagnostic, false);
        copyFeedback = gtk_label_new("");
        gtk_box_append(GTK_BOX(diagnosisActions), copyDiagnostic);
        gtk_box_append(GTK_BOX(diagnosisActions), copyFeedback);
        gtk_box_append(GTK_BOX(feedback), diagnosisActions);
        g_signal_connect_swapped(copyDiagnostic, "clicked", G_CALLBACK(+[](View* view) { view->copyReport(false); }), this);
        technicalDetails = gtk_expander_new("Technical details");
        technicalText = gtk_label_new("");
        gtk_label_set_xalign(GTK_LABEL(technicalText), 0);
        gtk_label_set_wrap(GTK_LABEL(technicalText), true);
        gtk_label_set_selectable(GTK_LABEL(technicalText), true);
        gtk_widget_add_css_class(technicalText, "monospace");
        auto detailScroll = gtk_scrolled_window_new();
        gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(detailScroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
        gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(detailScroll), 100);
        gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(detailScroll), true);
        gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(detailScroll), technicalText);
        auto detailBody = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
        gtk_box_append(GTK_BOX(detailBody), detailScroll);
        auto copyTechnical = gtk_button_new_with_label("Copy technical details");
        gtk_widget_set_halign(copyTechnical, GTK_ALIGN_START);
        g_signal_connect_swapped(copyTechnical, "clicked", G_CALLBACK(+[](View* view) { view->copyReport(true); }), this);
        gtk_box_append(GTK_BOX(detailBody), copyTechnical);
        gtk_expander_set_child(GTK_EXPANDER(technicalDetails), detailBody);
        gtk_widget_set_visible(technicalDetails, false);
        gtk_box_append(GTK_BOX(feedback), technicalDetails);
        gtk_box_append(GTK_BOX(body), feedback);
        auto footer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_widget_set_halign(footer, GTK_ALIGN_END);
        test = gtk_button_new_with_label("Test connection");
        close = gtk_button_new_with_label("Cancel");
        save = gtk_button_new_with_label("Save profile");
        open = gtk_button_new_with_label("Save & connect");
        gtk_widget_set_sensitive(open, static_cast<bool>(actions.open));
        gtk_widget_add_css_class(open, "suggested-action");
        for (auto button : {test, close, save, open}) gtk_box_append(GTK_BOX(footer), button);
        gtk_box_append(GTK_BOX(body), footer);
        gtk_window_set_child(window, body);
        g_signal_connect(window, "close-request", G_CALLBACK(+[](GtkWindow*, gpointer data) -> gboolean {
            return static_cast<View*>(data)->working;
        }), this);
        g_signal_connect_swapped(test, "clicked", G_CALLBACK(+[](View* view) { view->run(Action::test); }), this);
        g_signal_connect_swapped(save, "clicked", G_CALLBACK(+[](View* view) { view->run(Action::save); }), this);
        g_signal_connect_swapped(open, "clicked", G_CALLBACK(+[](View* view) { view->run(Action::open); }), this);
        auto invalidateTest = +[](View* view) { view->clearTestResult(); };
        for (auto input : {host, port, database, user, rootCertificate, clientCertificate, clientKey})
            g_signal_connect_swapped(input, "changed", G_CALLBACK(+[](View* view) { view->invalidateCredentials(); }), this);
        for (auto input : {sshHost, sshPort, sshUser, sshKey})
            g_signal_connect_swapped(input, "changed", G_CALLBACK(+[](View* view) {
                if (gtk_check_button_get_active(GTK_CHECK_BUTTON(view->sshEnabled))) view->invalidateCredentials(true);
            }), this);
        for (auto input : {password, sshSecret}) g_signal_connect_swapped(input, "changed", G_CALLBACK(invalidateTest), this);
        g_signal_connect_swapped(sshEnabled, "toggled", G_CALLBACK(+[](View* view) { view->invalidateCredentials(true); }), this);
        g_signal_connect_swapped(sshRemember, "toggled", G_CALLBACK(invalidateTest), this);
        g_signal_connect_swapped(sshTrust, "toggled", G_CALLBACK(+[](View* view) {
            if (gtk_check_button_get_active(GTK_CHECK_BUTTON(view->sshEnabled)) &&
                gtk_check_button_get_active(GTK_CHECK_BUTTON(view->sshTrust))) view->invalidateCredentials(true);
            else view->clearTestResult();
        }), this);
        g_signal_connect_swapped(tls, "notify::selected", G_CALLBACK(+[](View* view, GParamSpec*) { view->invalidateCredentials(); }), this);
        g_signal_connect_swapped(passwordPolicy, "notify::selected", G_CALLBACK(+[](View* view, GParamSpec*) { view->clearTestResult(); }), this);
        g_signal_connect_swapped(close, "clicked", G_CALLBACK(+[](View* view) {
            if (view->probe) {
                g_cancellable_cancel(view->probe.get());
                gtk_widget_set_sensitive(view->close, false);
                view->showStatus("Cancelling connection test…");
            } else if (!view->working) gtk_window_destroy(view->window);
        }), this);
        gtk_window_present(window);
    }
};
}
