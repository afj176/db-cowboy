#pragma once

// The New connection dialog's engine forms (the Trail Map design · Screens · New connection, Connect.dc.html). The dialog
// itself (engine picker, title, Rowdy) is built by the workspace; each form fills its right-hand side: connection
// string, the engine's fields, Name, Remember password, Opens as, Production, TLS and SSH disclosures, the staged
// check strip and Cancel / Test / Connect.

#include "connection_library.hpp"
#include "engine_connections.hpp"
#include "rowdy_art.hpp"
#include "ui_helpers.hpp"

namespace ConnectionEditor {
struct Actions {
    std::function<std::string(SavedConnection&, const std::string&, const std::string&, GCancellable*)> test;
    std::function<std::string(SavedConnection&, const std::string&, const std::string&)> save;
    std::function<std::string(SavedConnection&, const std::string&, const std::string&)> open;
    std::function<void(SavedConnection, std::string, bool)> accepted;
    // Closes the dialog (the form's host).
    std::function<void()> dismiss;
};

inline GtkWidget* fieldBox(const char* title, GtkWidget* control) {
    auto box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    auto caption = gtk_label_new(title);
    gtk_label_set_xalign(GTK_LABEL(caption), 0);
    gtk_widget_add_css_class(caption, "field-label");
    gtk_box_append(GTK_BOX(box), caption);
    gtk_box_append(GTK_BOX(box), control);
    gtk_widget_set_hexpand(control, true);
    gtk_accessible_update_property(GTK_ACCESSIBLE(control), GTK_ACCESSIBLE_PROPERTY_LABEL, title, -1);
    return box;
}

// A segmented control over a hidden drop-down, showing its items in another order (`order` lists item positions).
inline GtkWidget* orderedSegments(GtkWidget* picker, std::initializer_list<std::pair<const char*, guint>> order) {
    auto row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
    gtk_widget_set_visible(picker, false);
    gtk_box_append(GTK_BOX(row), picker);
    for (const auto& [title, position] : order) {
        auto segment = gtk_button_new_with_label(title);
        gtk_widget_set_hexpand(segment, true);
        g_object_set_data(G_OBJECT(segment), "segment-position", GUINT_TO_POINTER(position + 1));
        g_signal_connect(segment, "clicked", G_CALLBACK(+[](GtkButton* button, gpointer data) {
            gtk_drop_down_set_selected(GTK_DROP_DOWN(data), GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(button), "segment-position")) - 1);
        }), picker);
        gtk_box_append(GTK_BOX(row), segment);
    }
    struct Mark {
        static void apply(GtkWidget* row, GtkDropDown* picker) {
            const auto selected = gtk_drop_down_get_selected(picker) + 1;
            for (auto item = gtk_widget_get_first_child(row); item; item = gtk_widget_get_next_sibling(item)) {
                if (GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "segment-position")) == selected)
                    gtk_widget_add_css_class(item, "selected");
                else gtk_widget_remove_css_class(item, "selected");
            }
        }
    };
    g_signal_connect_object(picker, "notify::selected", G_CALLBACK(+[](GObject* source, GParamSpec*, gpointer data) {
        Mark::apply(GTK_WIDGET(data), GTK_DROP_DOWN(source));
    }), row, G_CONNECT_DEFAULT);
    Mark::apply(row, GTK_DROP_DOWN(picker));
    gtk_widget_add_css_class(row, "segmented");
    return row;
}

// The staged check strip: Reached host → TLS verified → Signed in → Opening <database>.
class CheckStrip {
    GtkWidget *strip{}, *steps[4]{};

public:
    enum class State { idle, running, passed, failed };

    GtkWidget* build() {
        strip = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 16);
        gtk_widget_add_css_class(strip, "check-strip");
        const char* titles[] = {"Reached host", "TLS verified", "Signed in", "Opening database"};
        for (int index = 0; index < 4; ++index) {
            auto step = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
            gtk_widget_add_css_class(step, "check-step");
            gtk_box_append(GTK_BOX(step), gtk_image_new_from_icon_name("content-loading-symbolic"));
            auto text = gtk_label_new(titles[index]);
            gtk_box_append(GTK_BOX(step), text);
            gtk_box_append(GTK_BOX(strip), step);
            steps[index] = step;
        }
        return strip;
    }

    void database(const std::string& name) {
        const auto text = "Opening " + (name.empty() ? std::string("database") : name);
        gtk_label_set_text(GTK_LABEL(gtk_widget_get_last_child(steps[3])), text.c_str());
    }

    // `reached` steps passed; the next one failed when `failed`, else it is pending.
    void show(int reached, bool failed) {
        for (int index = 0; index < 4; ++index) {
            auto icon = gtk_widget_get_first_child(steps[index]);
            for (auto style : {"done", "failed"}) gtk_widget_remove_css_class(steps[index], style);
            const char* name = "content-loading-symbolic";
            if (index < reached) {
                gtk_widget_add_css_class(steps[index], "done");
                name = "emblem-ok-symbolic";
            } else if (index == reached && failed) {
                gtk_widget_add_css_class(steps[index], "failed");
                name = "dialog-error-symbolic";
            }
            gtk_image_set_from_icon_name(GTK_IMAGE(icon), name);
        }
    }
};

// The PostgreSQL form: every existing field (host, port, user, password, database, TLS mode and certificate files,
// SSH with host-key confirmation), the staged check, Test and Connect.
class View {
    enum class Action { test, save, open };
    struct Operation {
        SavedConnection candidate;
        std::string password, sshSecret, report;
        Action action;
        std::optional<ConnectionProbeFailure> diagnostic;
    };

    GApplication* app;
    std::optional<SavedConnection> original;
    Actions actions;
    std::optional<std::string> importedAddress;
    std::optional<SshSettings> draftSsh;
    std::optional<ConnectionProbeFailure::Stage> failedStage;
    bool completedTest = false;
    bool syncing = false;
    std::unique_ptr<GCancellable, decltype(&g_object_unref)> probe{nullptr, g_object_unref};
    CheckStrip strip;

public:
    GtkWidget *panel{}, *form{}, *name{}, *host{}, *port{}, *database{}, *user{}, *password{}, *tls{}, *passwordPolicy{};
    GtkWidget *tag{}, *favorite{}, *production{}, *status{}, *test{}, *save{}, *close{}, *open{};
    GtkWidget *technicalDetails{}, *technicalText{}, *copyTechnical{};
    GtkWidget *editFailure{}, *copyDiagnostic{}, *copyFeedback{}, *sshOptions{}, *certificateOptions{};
    GtkWidget *sshEnabled{}, *sshHost{}, *sshPort{}, *sshUser{}, *sshKey{}, *sshSecret{}, *sshRemember{}, *sshTrust{};
    GtkWidget *importSource{}, *rootCertificate{}, *clientCertificate{}, *clientKey{};
    GtkWidget *access{}, *tlsTitle{}, *sshTitle{};
    bool working = false;

private:
    static std::string value(GtkWidget* widget) {
        return gtk_editable_get_text(GTK_EDITABLE(widget));
    }

    bool alive() const { return panel && gtk_widget_get_root(panel) != nullptr; }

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
        if (failure) {
            using Stage = ConnectionProbeFailure::Stage;
            const auto stage = failure->stage;
            strip.show(stage == Stage::ssh || stage == Stage::reach ? 0 : stage == Stage::encryption ? 1 :
                stage == Stage::signIn ? 2 : 3, true);
        } else if (!working) strip.show(0, false);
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
        gdk_clipboard_set_text(gtk_widget_get_clipboard(panel), report.c_str());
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
        refreshDisclosures();
    }

    // The connection string follows the fields (without the password).
    void syncConnectionString() {
        if (syncing) return;
        try {
            const auto address = candidateAddress();
            syncing = true;
            gtk_editable_set_text(GTK_EDITABLE(importSource), address.c_str());
            syncing = false;
        } catch (const std::exception&) {}
    }

    void refreshDisclosures() {
        const auto mode = gtk_drop_down_get_selected(GTK_DROP_DOWN(tls));
        const auto tlsText = std::string("TLS: ") + (mode == 0 ? (original ? "driver default" : "automatic") : Database::sslModes.at(mode));
        gtk_label_set_text(GTK_LABEL(tlsTitle), tlsText.c_str());
        const bool tunnel = gtk_check_button_get_active(GTK_CHECK_BUTTON(sshEnabled));
        const auto sshText = std::string("SSH tunnel: ") + (tunnel ? (value(sshHost).empty() ? "on" : value(sshHost)) : "off");
        gtk_label_set_text(GTK_LABEL(sshTitle), sshText.c_str());
        strip.database(value(database));
    }

public:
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

    // Reads a pasted connection string (URL or key=value) into the fields; the password goes to its own field.
    bool loadConnection(bool quiet = false) {
        if (syncing) return false;
        try {
            auto imported = Database::importConnection(value(importSource));
            const auto fields = Database::connectionFields(imported.address);
            syncing = true;
            const auto mode = std::ranges::find(Database::sslModes, fields.sslMode);
            gtk_drop_down_set_selected(GTK_DROP_DOWN(tls), mode - Database::sslModes.begin());
            const std::pair<GtkWidget*, const std::string*> entries[] = {
                {host, &fields.host}, {port, &fields.port}, {database, &fields.database}, {user, &fields.user},
                {rootCertificate, &fields.rootCertificate},
                {clientCertificate, &fields.clientCertificate}, {clientKey, &fields.clientKey}
            };
            for (const auto& [entry, text] : entries) gtk_editable_set_text(GTK_EDITABLE(entry), text->c_str());
            g_object_set(password, "placeholder-text", "Password", nullptr);
            // A string without a password keeps the one already typed.
            if (!imported.password.empty()) gtk_editable_set_text(GTK_EDITABLE(password), imported.password.c_str());
            importedAddress = std::move(imported.address);
            syncing = false;
            refreshDisclosures();
            showStatus(quiet ? "" : "Connection fields imported.");
            // Show the string without its password once the password has its own field.
            if (!quiet || value(importSource) != candidateAddress()) syncConnectionString();
            return true;
        } catch (const std::exception& error) {
            syncing = false;
            if (!quiet) showStatus(error.what());
            return false;
        }
    }

private:
    void copyConnection() {
        try {
            const auto address = candidateAddress();
            gdk_clipboard_set_text(gtk_widget_get_clipboard(panel), address.c_str());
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
        gtk_widget_add_css_class(choose, "tool");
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
        return fieldBox(title, row);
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
        if (active) strip.show(0, false);
    }

public:
    void run(Action action) {
        if (working) return;
        try {
            auto result = candidate();
            auto operation = new Operation{std::move(result), gtk_editable_get_text(GTK_EDITABLE(password)),
                sshSecret ? gtk_editable_get_text(GTK_EDITABLE(sshSecret)) : "", {}, action};
            if (action == Action::test) probe.reset(g_cancellable_new());
            setWorking(true);
            showStatus(action == Action::save ? "Saving connection…" : "Checking the connection…");
            g_application_hold(app);
            auto task = g_task_new(panel, probe.get(), +[](GObject*, GAsyncResult* async, gpointer data) {
                auto view = static_cast<View*>(data);
                auto task = G_TASK(async);
                auto operation = static_cast<Operation*>(g_task_get_task_data(task));
                auto app = view->app;
                const bool success = g_task_propagate_boolean(task, nullptr);
                const bool cancelled = view->probe && g_cancellable_is_cancelled(view->probe.get());
                view->probe.reset();
                if (view->alive()) {
                    view->setWorking(false);
                    if (success && operation->action != Action::test) {
                        auto accepted = view->actions.accepted;
                        auto candidate = std::move(operation->candidate);
                        auto report = std::move(operation->report);
                        const bool entered = !operation->password.empty();
                        view->actions.dismiss();
                        accepted(std::move(candidate), std::move(report), entered);
                    } else {
                        if (success && operation->candidate.ssh) {
                            view->draftSsh = operation->candidate.ssh;
                            gtk_check_button_set_active(GTK_CHECK_BUTTON(view->sshTrust), FALSE);
                            gtk_widget_set_sensitive(view->sshTrust, view->draftSsh && !view->draftSsh->hostKey.empty());
                        }
                        auto failure = !cancelled && operation->diagnostic ? &*operation->diagnostic : nullptr;
                        view->showStatus(cancelled ? "Connection test cancelled." : operation->report.c_str(), failure);
                        if (success) view->strip.show(4, false);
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

    void runTest() { run(Action::test); }
    void runOpen() { run(Action::open); }

    // Escape, the close button and Cancel: a running test is cancelled first; a save or connect keeps the dialog.
    bool requestClose() {
        if (probe) {
            g_cancellable_cancel(probe.get());
            gtk_widget_set_sensitive(close, false);
            showStatus("Cancelling connection test…");
            return false;
        }
        return !working;
    }

    View(GApplication* app, std::optional<SavedConnection> original, Actions actions)
        : app(app), original(std::move(original)), actions(std::move(actions)),
          draftSsh(this->original ? this->original->ssh : std::nullopt) {}

    // Builds the form; the returned panel owns the view (it is deleted with the panel).
    GtkWidget* build() {
        panel = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
        g_object_set_data_full(G_OBJECT(panel), "connection-editor", this, +[](gpointer data) { delete static_cast<View*>(data); });
        form = gtk_box_new(GTK_ORIENTATION_VERTICAL, 14);
        gtk_widget_add_css_class(form, "dialog-form");
        const auto settings = original ? Database::connectionFields(original->address) : Database::ConnectionFields{};
        auto entry = [](const std::string& text) {
            auto control = gtk_entry_new();
            gtk_editable_set_text(GTK_EDITABLE(control), text.c_str());
            return control;
        };
        // Connection string, parsed both ways.
        auto stringRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        importSource = gtk_entry_new();
        gtk_widget_add_css_class(importSource, "mono");
        g_object_set(importSource, "placeholder-text", "postgresql://user@host:5432/database?sslmode=verify-full", nullptr);
        gtk_widget_set_hexpand(importSource, true);
        gtk_box_append(GTK_BOX(stringRow), importSource);
        auto copy = gtk_button_new_with_label("Copy");
        gtk_widget_add_css_class(copy, "tool");
        gtk_widget_set_tooltip_text(copy, "Copy the PostgreSQL URL without the password");
        g_signal_connect_swapped(copy, "clicked", G_CALLBACK(+[](View* view) { view->copyConnection(); }), this);
        gtk_box_append(GTK_BOX(stringRow), copy);
        gtk_box_append(GTK_BOX(form), fieldBox("Connection string", stringRow));
        gtk_accessible_update_property(GTK_ACCESSIBLE(importSource), GTK_ACCESSIBLE_PROPERTY_LABEL,
            "PostgreSQL URL or connection string", -1);
        // Host, Port / User, Password / Database, Name.
        auto grid = gtk_grid_new();
        gtk_grid_set_column_homogeneous(GTK_GRID(grid), true);
        gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
        gtk_grid_set_row_spacing(GTK_GRID(grid), 12);
        host = entry(settings.host);
        port = entry(settings.port);
        user = entry(settings.user);
        password = gtk_password_entry_new();
        gtk_password_entry_set_show_peek_icon(GTK_PASSWORD_ENTRY(password), true);
        database = entry(settings.database);
        name = entry(original ? original->name : "");
        g_object_set(host, "placeholder-text", "localhost", nullptr);
        g_object_set(port, "placeholder-text", "5432", nullptr);
        gtk_grid_attach(GTK_GRID(grid), fieldBox("Host", host), 0, 0, 4, 1);
        gtk_grid_attach(GTK_GRID(grid), fieldBox("Port", port), 4, 0, 2, 1);
        gtk_grid_attach(GTK_GRID(grid), fieldBox("User", user), 0, 1, 3, 1);
        gtk_grid_attach(GTK_GRID(grid), fieldBox("Password", password), 3, 1, 3, 1);
        gtk_grid_attach(GTK_GRID(grid), fieldBox("Database", database), 0, 2, 3, 1);
        gtk_grid_attach(GTK_GRID(grid), fieldBox("Name", name), 3, 2, 3, 1);
        gtk_box_append(GTK_BOX(form), grid);
        // Remember password and Opens as, as segmented controls.
        auto choices = gtk_grid_new();
        gtk_grid_set_column_homogeneous(GTK_GRID(choices), true);
        gtk_grid_set_column_spacing(GTK_GRID(choices), 16);
        passwordPolicy = gtk_drop_down_new_from_strings(profilePasswordPolicies);
        gtk_drop_down_set_selected(GTK_DROP_DOWN(passwordPolicy), static_cast<guint>(original ? original->passwordPolicy() : ProfilePasswordPolicy::ask));
        gtk_grid_attach(GTK_GRID(choices), fieldBox("Remember password", orderedSegments(passwordPolicy,
            {{"Keyring", 2}, {"This session", 1}, {"Ask", 0}})), 0, 0, 1, 1);
        const char* accessOptions[] = {"Read-only", "Editable", nullptr};
        access = gtk_drop_down_new_from_strings(accessOptions);
        gtk_drop_down_set_selected(GTK_DROP_DOWN(access), original && !original->startsReadOnly ? 1 : 0);
        gtk_grid_attach(GTK_GRID(choices), fieldBox("Opens as", orderedSegments(access, {{"Read-only", 0}, {"Editable", 1}})), 1, 0, 1, 1);
        gtk_box_append(GTK_BOX(form), choices);
        // TLS and SSH as disclosure rows, then Production.
        auto disclosures = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        const char* modes[Database::sslModes.size() + 1]{};
        modes[0] = original ? "Driver default" : "Automatic";
        for (size_t index = 1; index < Database::sslModes.size(); ++index) modes[index] = Database::sslModes[index];
        tls = gtk_drop_down_new_from_strings(modes);
        gtk_accessible_update_property(GTK_ACCESSIBLE(tls), GTK_ACCESSIBLE_PROPERTY_LABEL, "TLS", -1);
        const auto match = std::ranges::find(Database::sslModes, settings.sslMode);
        gtk_drop_down_set_selected(GTK_DROP_DOWN(tls), match == Database::sslModes.end() ? 0 : match - Database::sslModes.begin());
        certificateOptions = gtk_expander_new(nullptr);
        tlsTitle = gtk_label_new("TLS");
        gtk_widget_add_css_class(tlsTitle, "disclosure");
        gtk_expander_set_label_widget(GTK_EXPANDER(certificateOptions), tlsTitle);
        auto certificates = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        gtk_widget_set_margin_top(certificates, 10);
        gtk_widget_set_margin_start(certificates, 18);
        gtk_box_append(GTK_BOX(certificates), fieldBox("TLS mode", tls));
        gtk_box_append(GTK_BOX(certificates), certificateInput("Root CA", settings.rootCertificate, &rootCertificate));
        gtk_box_append(GTK_BOX(certificates), certificateInput("Client certificate", settings.clientCertificate, &clientCertificate));
        gtk_box_append(GTK_BOX(certificates), certificateInput("Client private key", settings.clientKey, &clientKey));
        gtk_expander_set_child(GTK_EXPANDER(certificateOptions), certificates);
        gtk_expander_set_expanded(GTK_EXPANDER(certificateOptions), !settings.rootCertificate.empty() ||
            !settings.clientCertificate.empty() || !settings.clientKey.empty());
        gtk_box_append(GTK_BOX(disclosures), certificateOptions);
        sshOptions = gtk_expander_new(nullptr);
        sshTitle = gtk_label_new("SSH tunnel: off");
        gtk_widget_add_css_class(sshTitle, "disclosure");
        gtk_expander_set_label_widget(GTK_EXPANDER(sshOptions), sshTitle);
        const auto initialSsh = draftSsh.value_or(SshSettings{});
        auto ssh = gtk_grid_new();
        gtk_grid_set_column_homogeneous(GTK_GRID(ssh), true);
        gtk_grid_set_column_spacing(GTK_GRID(ssh), 12);
        gtk_grid_set_row_spacing(GTK_GRID(ssh), 10);
        gtk_widget_set_margin_top(ssh, 10);
        gtk_widget_set_margin_start(ssh, 18);
        sshEnabled = gtk_check_button_new_with_label("Connect through an SSH bastion");
        gtk_check_button_set_active(GTK_CHECK_BUTTON(sshEnabled), draftSsh.has_value());
        gtk_grid_attach(GTK_GRID(ssh), sshEnabled, 0, 0, 6, 1);
        sshHost = entry(initialSsh.host);
        sshPort = entry(std::to_string(initialSsh.port));
        sshUser = entry(initialSsh.user);
        sshKey = entry(initialSsh.keyFile);
        sshSecret = gtk_password_entry_new();
        gtk_grid_attach(GTK_GRID(ssh), fieldBox("SSH host", sshHost), 0, 1, 4, 1);
        gtk_grid_attach(GTK_GRID(ssh), fieldBox("SSH port", sshPort), 4, 1, 2, 1);
        gtk_grid_attach(GTK_GRID(ssh), fieldBox("SSH user", sshUser), 0, 2, 3, 1);
        gtk_grid_attach(GTK_GRID(ssh), fieldBox("SSH password or passphrase", sshSecret), 3, 2, 3, 1);
        gtk_grid_attach(GTK_GRID(ssh), fieldBox("Absolute private key path (optional)", sshKey), 0, 3, 6, 1);
        sshRemember = gtk_check_button_new_with_label("Remember SSH secret in desktop keyring");
        gtk_check_button_set_active(GTK_CHECK_BUTTON(sshRemember), initialSsh.rememberSecret);
        gtk_grid_attach(GTK_GRID(ssh), sshRemember, 0, 4, 3, 1);
        sshTrust = gtk_check_button_new_with_label("Reset recorded host key");
        gtk_widget_set_sensitive(sshTrust, !initialSsh.hostKey.empty());
        gtk_grid_attach(GTK_GRID(ssh), sshTrust, 3, 4, 3, 1);
        gtk_expander_set_child(GTK_EXPANDER(sshOptions), ssh);
        gtk_expander_set_expanded(GTK_EXPANDER(sshOptions), draftSsh.has_value());
        gtk_box_append(GTK_BOX(disclosures), sshOptions);
        auto more = gtk_expander_new(nullptr);
        auto moreTitle = gtk_label_new("Tag");
        gtk_widget_add_css_class(moreTitle, "disclosure");
        gtk_expander_set_label_widget(GTK_EXPANDER(more), moreTitle);
        tag = entry(original ? original->tag : "");
        gtk_widget_set_margin_top(tag, 10);
        gtk_widget_set_margin_start(tag, 18);
        gtk_accessible_update_property(GTK_ACCESSIBLE(tag), GTK_ACCESSIBLE_PROPERTY_LABEL, "Tag", -1);
        gtk_expander_set_child(GTK_EXPANDER(more), tag);
        gtk_box_append(GTK_BOX(disclosures), more);
        // Production and Favorite on one line, before the disclosures (Connect.dc.html).
        auto checks = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 18);
        production = gtk_check_button_new_with_label("Production");
        gtk_check_button_set_active(GTK_CHECK_BUTTON(production), original && original->production);
        favorite = gtk_check_button_new_with_label("Favorite");
        gtk_check_button_set_active(GTK_CHECK_BUTTON(favorite), original && original->favorite);
        gtk_box_append(GTK_BOX(checks), production);
        gtk_box_append(GTK_BOX(checks), favorite);
        gtk_box_append(GTK_BOX(form), checks);
        gtk_box_append(GTK_BOX(form), disclosures);
        auto scroll = gtk_scrolled_window_new();
        gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
        gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), form);
        gtk_widget_set_vexpand(scroll, true);
        gtk_box_append(GTK_BOX(panel), scroll);

        // The staged check, its report and the diagnosis actions.
        gtk_box_append(GTK_BOX(panel), strip.build());
        auto feedback = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
        gtk_widget_set_margin_start(feedback, 28);
        gtk_widget_set_margin_end(feedback, 28);
        gtk_widget_set_margin_top(feedback, 8);
        status = gtk_label_new("");
        gtk_label_set_xalign(GTK_LABEL(status), 0);
        gtk_label_set_wrap(GTK_LABEL(status), true);
        gtk_label_set_selectable(GTK_LABEL(status), true);
        gtk_widget_add_css_class(status, "note");
        gtk_box_append(GTK_BOX(feedback), status);
        auto diagnosisActions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        editFailure = gtk_button_new();
        gtk_widget_add_css_class(editFailure, "tool");
        gtk_widget_set_halign(editFailure, GTK_ALIGN_START);
        gtk_widget_set_visible(editFailure, false);
        g_signal_connect_swapped(editFailure, "clicked", G_CALLBACK(+[](View* view) { view->focusOnFailure(); }), this);
        gtk_box_append(GTK_BOX(diagnosisActions), editFailure);
        copyDiagnostic = gtk_button_new_with_label("Copy diagnostic summary");
        gtk_widget_add_css_class(copyDiagnostic, "tool");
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
        gtk_widget_add_css_class(technicalText, "mono");
        auto detailScroll = gtk_scrolled_window_new();
        gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(detailScroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
        gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(detailScroll), 100);
        gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(detailScroll), true);
        gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(detailScroll), technicalText);
        auto detailBody = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
        gtk_box_append(GTK_BOX(detailBody), detailScroll);
        copyTechnical = gtk_button_new_with_label("Copy technical details");
        gtk_widget_add_css_class(copyTechnical, "tool");
        gtk_widget_set_halign(copyTechnical, GTK_ALIGN_START);
        g_signal_connect_swapped(copyTechnical, "clicked", G_CALLBACK(+[](View* view) { view->copyReport(true); }), this);
        gtk_box_append(GTK_BOX(detailBody), copyTechnical);
        gtk_expander_set_child(GTK_EXPANDER(technicalDetails), detailBody);
        gtk_widget_set_visible(technicalDetails, false);
        gtk_box_append(GTK_BOX(feedback), technicalDetails);
        gtk_box_append(GTK_BOX(panel), feedback);

        // Cancel / Test / Connect; Save without connecting on the left.
        auto footer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
        gtk_widget_add_css_class(footer, "dialog-footer");
        save = gtk_button_new_with_label(original ? "Save changes" : "Save without connecting");
        gtk_widget_add_css_class(save, "flat");
        gtk_box_append(GTK_BOX(footer), save);
        auto fill = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
        gtk_widget_set_hexpand(fill, true);
        gtk_box_append(GTK_BOX(footer), fill);
        close = gtk_button_new_with_label("Cancel");
        test = gtk_button_new_with_label("Test");
        open = gtk_button_new_with_label("Connect");
        for (auto button : {close, test}) gtk_widget_add_css_class(button, "big");
        gtk_widget_add_css_class(open, "suggested-action");
        gtk_widget_add_css_class(open, "big");
        gtk_widget_set_sensitive(open, static_cast<bool>(actions.open));
        for (auto button : {close, test, open}) gtk_box_append(GTK_BOX(footer), button);
        gtk_box_append(GTK_BOX(panel), footer);

        g_signal_connect_swapped(test, "clicked", G_CALLBACK(+[](View* view) { view->run(Action::test); }), this);
        g_signal_connect_swapped(save, "clicked", G_CALLBACK(+[](View* view) { view->run(Action::save); }), this);
        g_signal_connect_swapped(open, "clicked", G_CALLBACK(+[](View* view) { view->run(Action::open); }), this);
        auto invalidateTest = +[](View* view) { view->clearTestResult(); };
        for (auto input : {host, port, database, user, rootCertificate, clientCertificate, clientKey})
            g_signal_connect_swapped(input, "changed", G_CALLBACK(+[](View* view) {
                if (view->syncing) return;
                view->invalidateCredentials();
                view->syncConnectionString();
            }), this);
        g_signal_connect_swapped(importSource, "changed", G_CALLBACK(+[](View* view) {
            if (!view->syncing) view->loadConnection(true);
        }), this);
        g_signal_connect_swapped(importSource, "activate", G_CALLBACK(+[](View* view) { view->loadConnection(); }), this);
        for (auto input : {sshHost, sshPort, sshUser, sshKey})
            g_signal_connect_swapped(input, "changed", G_CALLBACK(+[](View* view) {
                if (gtk_check_button_get_active(GTK_CHECK_BUTTON(view->sshEnabled))) view->invalidateCredentials(true);
                else view->refreshDisclosures();
            }), this);
        for (auto input : {password, sshSecret}) g_signal_connect_swapped(input, "changed", G_CALLBACK(invalidateTest), this);
        g_signal_connect_swapped(sshEnabled, "toggled", G_CALLBACK(+[](View* view) { view->invalidateCredentials(true); }), this);
        g_signal_connect_swapped(sshRemember, "toggled", G_CALLBACK(invalidateTest), this);
        g_signal_connect_swapped(sshTrust, "toggled", G_CALLBACK(+[](View* view) {
            if (gtk_check_button_get_active(GTK_CHECK_BUTTON(view->sshEnabled)) &&
                gtk_check_button_get_active(GTK_CHECK_BUTTON(view->sshTrust))) view->invalidateCredentials(true);
            else view->clearTestResult();
        }), this);
        g_signal_connect_swapped(tls, "notify::selected", G_CALLBACK(+[](View* view, GParamSpec*) {
            if (view->syncing) return;
            view->invalidateCredentials();
            view->syncConnectionString();
        }), this);
        g_signal_connect_swapped(passwordPolicy, "notify::selected", G_CALLBACK(+[](View* view, GParamSpec*) { view->clearTestResult(); }), this);
        g_signal_connect_swapped(close, "clicked", G_CALLBACK(+[](View* view) {
            if (view->requestClose()) view->actions.dismiss();
        }), this);
        if (original) syncConnectionString();
        refreshDisclosures();
        strip.show(0, false);
        return panel;
    }
};

// MongoDB, Redis, SQLite, MySQL/MariaDB, ArangoDB and Cassandra/ScyllaDB: the connection string and its parts, Name,
// Remember password (when the address signs in), Opens as (read-only only) and Production. Connect saves the
// connection (README, Saved connections: no password in the record; the secret per policy) and opens it.
class EngineForm {
public:
    struct Saved {
        EngineConnection item;
        std::string secret;
    };
    using Connect = std::function<void(Saved)>;

private:
    std::string engine;
    EngineAddressRules rules;
    Connect connect;
    std::function<void()> dismiss;
    bool syncing = false;

public:
    GtkWidget *panel{}, *address{}, *host{}, *port{}, *user{}, *password{}, *database{}, *name{}, *policy{}, *policyRow{};
    GtkWidget *production{}, *favorite{}, *status{}, *connectButton{}, *cancel{};

private:
    static std::string value(GtkWidget* widget) { return gtk_editable_get_text(GTK_EDITABLE(widget)); }

    const char* scheme() const {
        if (engine == "mongodb") return "mongodb";
        if (engine == "redis") return "redis";
        if (engine == "mysql") return "mysql";
        if (engine == "arango") return "http";
        if (engine == "cql") return "cassandra";
        return "";
    }

    const char* defaultPort() const {
        if (engine == "mongodb") return "27017";
        if (engine == "redis") return "6379";
        if (engine == "mysql") return "3306";
        if (engine == "arango") return "8529";
        if (engine == "cql") return "9042";
        return "";
    }

    // Connection string -> fields, where GUri can read it (mongodb+srv and seed lists stay in the string).
    void readAddress() {
        if (engine == "sqlite") return;
        const auto text = value(address);
        GError* error = nullptr;
        std::unique_ptr<GUri, decltype(&g_uri_unref)> uri(g_uri_parse(text.c_str(),
            static_cast<GUriFlags>(G_URI_FLAGS_HAS_PASSWORD | G_URI_FLAGS_NON_DNS | G_URI_FLAGS_ENCODED), &error), g_uri_unref);
        g_clear_error(&error);
        if (!uri || !g_uri_get_host(uri.get())) return;
        syncing = true;
        gtk_editable_set_text(GTK_EDITABLE(host), g_uri_get_host(uri.get()));
        const auto number = g_uri_get_port(uri.get());
        gtk_editable_set_text(GTK_EDITABLE(port), number > 0 ? std::to_string(number).c_str() : "");
        const auto unescape = [](const char* text) {
            std::unique_ptr<char, decltype(&g_free)> plain(text ? g_uri_unescape_string(text, nullptr) : nullptr, g_free);
            return std::string(plain ? plain.get() : "");
        };
        gtk_editable_set_text(GTK_EDITABLE(user), unescape(g_uri_get_user(uri.get())).c_str());
        if (const auto secret = g_uri_get_password(uri.get())) gtk_editable_set_text(GTK_EDITABLE(password), unescape(secret).c_str());
        std::string path = g_uri_get_path(uri.get());
        if (path.starts_with("/")) path.erase(0, 1);
        gtk_editable_set_text(GTK_EDITABLE(database), unescape(path.c_str()).c_str());
        syncing = false;
    }

    // Fields -> connection string (never with the password).
    void writeAddress() {
        if (syncing || engine == "sqlite") return;
        const auto hostname = value(host);
        if (hostname.empty()) return;
        std::string text = std::string(scheme()) + "://";
        if (!value(user).empty()) {
            std::unique_ptr<char, decltype(&g_free)> escaped(g_uri_escape_string(value(user).c_str(), nullptr, false), g_free);
            text += std::string(escaped.get()) + "@";
        }
        text += hostname.find(':') != std::string::npos ? "[" + hostname + "]" : hostname;
        if (!value(port).empty()) text += ":" + value(port);
        if (!value(database).empty()) text += "/" + value(database);
        syncing = true;
        // Keep the query string the user typed (tls=…, replicaSet=…).
        const auto previous = value(address);
        const auto query = previous.find('?');
        if (query != std::string::npos) text += previous.substr(query);
        gtk_editable_set_text(GTK_EDITABLE(address), text.c_str());
        syncing = false;
    }

    bool signsIn() const {
        if (engine == "sqlite") return false;
        try { return rules.signsIn(rules.split(value(address)).address) || !value(password).empty(); }
        catch (const std::exception&) { return !value(password).empty(); }
    }

    void refresh() {
        gtk_widget_set_visible(policyRow, signsIn());
        gtk_widget_set_sensitive(connectButton, !value(address).empty());
    }

    void submit() {
        try {
            auto entered = value(address);
            if (entered.empty()) throw std::runtime_error(engine == "sqlite" ? "Choose a SQLite file." : "Enter a connection string.");
            SplitAddress parts = engine == "sqlite" ? SplitAddress{entered, {}} : rules.split(entered);
            Saved saved;
            std::unique_ptr<char, decltype(&g_free)> id(g_uuid_string_random(), g_free);
            saved.item.id = id.get();
            saved.item.engine = engine;
            saved.item.address = parts.address;
            const auto named = SQLLanguage::trim(value(name));
            saved.item.name = named.empty() ? parts.address : named;
            saved.secret = value(password).empty() ? parts.password : value(password);
            saved.item.passwordPolicy = signsIn() ?
                static_cast<ProfilePasswordPolicy>(gtk_drop_down_get_selected(GTK_DROP_DOWN(policy))) : ProfilePasswordPolicy::ask;
            saved.item.production = gtk_check_button_get_active(GTK_CHECK_BUTTON(production));
            saved.item.favorite = gtk_check_button_get_active(GTK_CHECK_BUTTON(favorite));
            gtk_label_set_text(GTK_LABEL(status), "Saving the connection…");
            gtk_widget_set_sensitive(connectButton, false);
            connect(std::move(saved));
        } catch (const std::exception& error) {
            gtk_label_set_text(GTK_LABEL(status), error.what());
        }
    }

public:
    EngineForm(std::string engine, EngineAddressRules rules, Connect connect, std::function<void()> dismiss)
        : engine(std::move(engine)), rules(std::move(rules)), connect(std::move(connect)), dismiss(std::move(dismiss)) {}

    void failed(const std::string& message) {
        gtk_label_set_text(GTK_LABEL(status), message.c_str());
        refresh();
    }

    GtkWidget* build(const std::string& initial = {}) {
        panel = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
        g_object_set_data_full(G_OBJECT(panel), "engine-form", this, +[](gpointer data) { delete static_cast<EngineForm*>(data); });
        auto form = gtk_box_new(GTK_ORIENTATION_VERTICAL, 16);
        gtk_widget_add_css_class(form, "dialog-form");
        auto entry = [](const char* placeholder) {
            auto control = gtk_entry_new();
            if (placeholder && *placeholder) g_object_set(control, "placeholder-text", placeholder, nullptr);
            return control;
        };
        address = gtk_entry_new();
        gtk_widget_add_css_class(address, "mono");
        host = entry("localhost");
        port = entry(defaultPort());
        user = entry("");
        password = gtk_password_entry_new();
        gtk_password_entry_set_show_peek_icon(GTK_PASSWORD_ENTRY(password), true);
        database = entry("");
        name = entry("");
        if (engine == "sqlite") {
            auto row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
            g_object_set(address, "placeholder-text", "~/Documents/field-notes.db", nullptr);
            gtk_box_append(GTK_BOX(row), address);
            gtk_widget_set_hexpand(address, true);
            auto choose = gtk_button_new_with_label("Choose file…");
            gtk_widget_add_css_class(choose, "tool");
            g_signal_connect(choose, "clicked", G_CALLBACK(+[](GtkButton* source, gpointer data) {
                auto picker = gtk_file_dialog_new();
                gtk_file_dialog_set_title(picker, "Open a SQLite file");
                gtk_file_dialog_open(picker, GTK_WINDOW(gtk_widget_get_root(GTK_WIDGET(source))), nullptr,
                    +[](GObject* source, GAsyncResult* result, gpointer data) {
                        auto input = GTK_EDITABLE(data);
                        if (auto file = gtk_file_dialog_open_finish(GTK_FILE_DIALOG(source), result, nullptr)) {
                            if (auto path = g_file_get_path(file)) {
                                gtk_editable_set_text(input, path);
                                g_free(path);
                            }
                            g_object_unref(file);
                        }
                        g_object_unref(input);
                    }, g_object_ref(data));
                g_object_unref(picker);
            }), address);
            gtk_box_append(GTK_BOX(row), choose);
            gtk_box_append(GTK_BOX(form), fieldBox("File", row));
            gtk_box_append(GTK_BOX(form), fieldBox("Name", name));
        } else {
            const auto example = engine == "mongodb" ? "mongodb://user@host:27017/database" : engine == "redis" ? "redis://user@host:6379/0" :
                engine == "mysql" ? "mysql://user@host:3306/database" : engine == "arango" ? "http://user@host:8529/database" :
                "cassandra://user@host:9042/keyspace";
            g_object_set(address, "placeholder-text", example, nullptr);
            gtk_box_append(GTK_BOX(form), fieldBox("Connection string", address));
            auto grid = gtk_grid_new();
            gtk_grid_set_column_homogeneous(GTK_GRID(grid), true);
            gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
            gtk_grid_set_row_spacing(GTK_GRID(grid), 12);
            const auto databaseTitle = engine == "redis" ? "Database number" : engine == "cql" ? "Keyspace" : "Database";
            gtk_grid_attach(GTK_GRID(grid), fieldBox("Host", host), 0, 0, 4, 1);
            gtk_grid_attach(GTK_GRID(grid), fieldBox("Port", port), 4, 0, 2, 1);
            gtk_grid_attach(GTK_GRID(grid), fieldBox("User", user), 0, 1, 3, 1);
            gtk_grid_attach(GTK_GRID(grid), fieldBox("Password", password), 3, 1, 3, 1);
            gtk_grid_attach(GTK_GRID(grid), fieldBox(databaseTitle, database), 0, 2, 3, 1);
            gtk_grid_attach(GTK_GRID(grid), fieldBox("Name", name), 3, 2, 3, 1);
            gtk_box_append(GTK_BOX(form), grid);
        }
        auto choices = gtk_grid_new();
        gtk_grid_set_column_homogeneous(GTK_GRID(choices), true);
        gtk_grid_set_column_spacing(GTK_GRID(choices), 16);
        const char* policies[] = {"Ask", "This session", "Keyring", nullptr};
        policy = gtk_drop_down_new_from_strings(policies);
        gtk_drop_down_set_selected(GTK_DROP_DOWN(policy), static_cast<guint>(ProfilePasswordPolicy::ask));
        policyRow = fieldBox("Remember password", orderedSegments(policy, {{"Keyring", 2}, {"This session", 1}, {"Ask", 0}}));
        gtk_grid_attach(GTK_GRID(choices), policyRow, 0, 0, 1, 1);
        auto readOnly = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
        auto fixed = gtk_label_new("Read-only");
        gtk_widget_add_css_class(fixed, "pill");
        gtk_widget_add_css_class(fixed, "kind-collection");
        gtk_widget_set_halign(fixed, GTK_ALIGN_START);
        gtk_box_append(GTK_BOX(readOnly), fixed);
        auto note = gtk_label_new("This workspace runs browsing and inspection commands only.");
        gtk_widget_add_css_class(note, "note");
        gtk_label_set_xalign(GTK_LABEL(note), 0);
        gtk_label_set_wrap(GTK_LABEL(note), true);
        gtk_box_append(GTK_BOX(readOnly), note);
        gtk_grid_attach(GTK_GRID(choices), fieldBox("Opens as", readOnly), 1, 0, 1, 1);
        gtk_box_append(GTK_BOX(form), choices);
        auto checks = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 18);
        production = gtk_check_button_new_with_label("Production");
        favorite = gtk_check_button_new_with_label("Favorite");
        gtk_box_append(GTK_BOX(checks), production);
        gtk_box_append(GTK_BOX(checks), favorite);
        gtk_box_append(GTK_BOX(form), checks);
        gtk_widget_set_vexpand(form, true);
        gtk_box_append(GTK_BOX(panel), form);
        auto notice = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
        gtk_widget_add_css_class(notice, "check-strip");
        gtk_box_append(GTK_BOX(notice), gtk_image_new_from_icon_name("changes-prevent-symbolic"));
        status = gtk_label_new("Connect saves this connection and opens it read-only. The password is never written to the connection list.");
        gtk_label_set_wrap(GTK_LABEL(status), true);
        gtk_label_set_xalign(GTK_LABEL(status), 0);
        gtk_widget_add_css_class(status, "check-step");
        gtk_box_append(GTK_BOX(notice), status);
        gtk_box_append(GTK_BOX(panel), notice);
        auto footer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
        gtk_widget_add_css_class(footer, "dialog-footer");
        gtk_widget_set_halign(footer, GTK_ALIGN_END);
        cancel = gtk_button_new_with_label("Cancel");
        gtk_widget_add_css_class(cancel, "big");
        connectButton = gtk_button_new_with_label("Connect");
        gtk_widget_add_css_class(connectButton, "suggested-action");
        gtk_widget_add_css_class(connectButton, "big");
        gtk_box_append(GTK_BOX(footer), cancel);
        gtk_box_append(GTK_BOX(footer), connectButton);
        gtk_box_append(GTK_BOX(panel), footer);
        g_signal_connect_swapped(cancel, "clicked", G_CALLBACK(+[](EngineForm* form) { form->dismiss(); }), this);
        g_signal_connect_swapped(connectButton, "clicked", G_CALLBACK(+[](EngineForm* form) { form->submit(); }), this);
        g_signal_connect_swapped(address, "activate", G_CALLBACK(+[](EngineForm* form) { form->submit(); }), this);
        g_signal_connect_swapped(address, "changed", G_CALLBACK(+[](EngineForm* form) {
            if (!form->syncing) form->readAddress();
            form->refresh();
        }), this);
        for (auto input : {host, port, user, database})
            g_signal_connect_swapped(input, "changed", G_CALLBACK(+[](EngineForm* form) {
                form->writeAddress();
                form->refresh();
            }), this);
        g_signal_connect_swapped(password, "changed", G_CALLBACK(+[](EngineForm* form) { form->refresh(); }), this);
        if (!initial.empty()) gtk_editable_set_text(GTK_EDITABLE(address), initial.c_str());
        refresh();
        return panel;
    }
};
}
