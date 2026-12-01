#pragma once

// Saved connections for MongoDB, Redis, SQLite, MySQL/MariaDB, ArangoDB and Cassandra/ScyllaDB
// (README, Saved connections): the shared library and the connection-area controls each engine page embeds.

#include "engine_uri.hpp"
#include "profile_passwords.hpp"
#include "workspace_store.hpp"

#include <adwaita.h>
#include <gtk/gtk.h>

#include <algorithm>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <string>
#include <thread>
#include <vector>

inline const char* engineDisplayName(const std::string& engine, const std::string& address = {}) {
    if (engine == "mongodb") return "MongoDB";
    if (engine == "redis") return "Redis";
    if (engine == "sqlite") return "SQLite";
    if (engine == "mysql") return address.starts_with("mariadb:") ? "MariaDB" : "MySQL";
    if (engine == "arango") return "ArangoDB";
    if (engine == "cql") return address.starts_with("scylla:") ? "ScyllaDB" : "Cassandra";
    return "Database";
}

class EngineConnectionLibrary {
    const WorkspaceStore* store{};
    std::vector<EngineConnection> items;
    std::map<std::string, std::string> sessionSecrets;
    std::map<int, std::function<void()>> listeners;
    int nextListener = 1;

    void changed() const {
        const auto current = listeners;
        for (const auto& [id, listener] : current) listener();
    }

public:
    std::string loadError;

    void attach(const WorkspaceStore& settings) {
        store = &settings;
        try {
            items = store->engineConnections();
            loadError.clear();
        } catch (const std::exception& error) {
            items.clear();
            loadError = std::string("Could not read saved connections. ") + error.what();
        }
        changed();
    }

    bool ready() const { return store && loadError.empty(); }

    // The local settings the library reads from, for other local lists such as recent SQLite files.
    const WorkspaceStore* settings() const { return store; }

    // Queries saved by name for one engine, by name.
    std::vector<EngineSavedQuery> saved(const std::string& engine) const {
        std::vector<EngineSavedQuery> result;
        if (!store) return result;
        try {
            for (auto& item : store->engineSavedQueries()) if (item.engine == engine) result.push_back(std::move(item));
        } catch (const std::exception&) {}
        std::ranges::sort(result, [](const auto& a, const auto& b) { return g_utf8_collate(a.name.c_str(), b.name.c_str()) < 0; });
        return result;
    }

    // Throws when the file can't be written or read, so the caller can say why.
    void save(const EngineSavedQuery& query) const {
        if (!store) throw std::runtime_error("Saved queries are unavailable.");
        store->saveEngineQuery(query);
    }

    void deleteSaved(const std::string& engine, const std::string& name) const {
        if (!store) throw std::runtime_error("Saved queries are unavailable.");
        store->deleteEngineQuery(engine, name);
    }

    // Recent queries for one engine connection, newest first.
    std::vector<EngineQuery> history(const std::string& engine, const std::string& identity) const {
        std::vector<EngineQuery> result;
        if (!store) return result;
        try {
            for (auto& item : store->engineHistory())
                if (item.engine == engine && item.identity == identity) result.push_back(std::move(item));
        } catch (const std::exception&) {}
        return result;
    }

    // Records a query that ran; returns the connection's recent queries afterwards.
    std::vector<EngineQuery> record(const EngineQuery& query) const {
        if (store) { try { store->addEngineQuery(query); } catch (const std::exception&) {} }
        return history(query.engine, query.identity);
    }

    // Favorites first, then the most recently connected, then by name.
    std::vector<EngineConnection> forEngine(const std::string& engine) const {
        std::vector<EngineConnection> result;
        for (const auto& item : items) if (item.engine == engine) result.push_back(item);
        std::ranges::stable_sort(result, [](const auto& a, const auto& b) {
            if (a.favorite != b.favorite) return a.favorite;
            if (a.lastConnected != b.lastConnected) return a.lastConnected > b.lastConnected;
            return a.name < b.name;
        });
        return result;
    }

    const std::vector<EngineConnection>& all() const { return items; }

    std::vector<EngineConnection> recent() const {
        std::vector<EngineConnection> result;
        for (const auto& item : items) if (item.lastConnected > 0) result.push_back(item);
        std::ranges::stable_sort(result, std::greater{}, &EngineConnection::lastConnected);
        return result;
    }

    std::optional<EngineConnection> find(const std::string& id) const {
        auto match = std::ranges::find(items, id, &EngineConnection::id);
        return match == items.end() ? std::nullopt : std::optional(*match);
    }

    // Publishes a record whose secret (if any) was already staged by stageSecret().
    void put(EngineConnection item) {
        if (!store) throw std::runtime_error("Saved connections are unavailable.");
        auto updated = items;
        auto match = std::ranges::find(updated, item.id, &EngineConnection::id);
        if (match != updated.end()) *match = item;
        else updated.push_back(item);
        store->saveEngineConnections(updated);
        items = std::move(updated);
        if (item.passwordPolicy != ProfilePasswordPolicy::session) sessionSecrets.erase(item.id);
        changed();
    }

    void erase(const std::string& id) {
        if (!store) throw std::runtime_error("Saved connections are unavailable.");
        auto updated = items;
        std::erase_if(updated, [&](const auto& item) { return item.id == id; });
        store->saveEngineConnections(updated);
        items = std::move(updated);
        sessionSecrets.erase(id);
        changed();
    }

    void markConnected(const std::string& id) {
        auto match = std::ranges::find(items, id, &EngineConnection::id);
        if (match == items.end()) return;
        auto item = *match;
        item.lastConnected = g_get_real_time();
        try { put(std::move(item)); } catch (const std::exception&) {}
    }

    std::optional<std::string> sessionSecret(const std::string& id) const {
        auto match = sessionSecrets.find(id);
        return match == sessionSecrets.end() ? std::nullopt : std::optional(match->second);
    }

    void rememberForSession(const std::string& id, const std::string& secret) { sessionSecrets[id] = secret; }

    int subscribe(std::function<void()> listener) {
        listeners.emplace(nextListener, std::move(listener));
        return nextListener++;
    }

    void unsubscribe(int id) { listeners.erase(id); }
};

// Saves a connection made in the New connection dialog (README, Saved connections): the secret goes to the
// desktop keyring first when the policy keeps it there, then the record (never the password) is published.
// `done` runs on the GTK main thread with an empty string on success, else the reason.
inline void saveEngineConnection(EngineConnectionLibrary& library, EngineConnection item, std::string secret,
                                 std::function<void(const std::string&)> done) {
    struct Job { EngineConnectionLibrary* library; EngineConnection item; std::string secret, error; std::function<void(const std::string&)> done; };
    auto job = new Job{&library, std::move(item), std::move(secret), {}, std::move(done)};
    std::thread([job] {
        try {
            if (job->item.passwordPolicy == ProfilePasswordPolicy::keyring && !job->secret.empty())
                EngineConnectionPasswords::write(job->item.id, job->secret);
        } catch (const std::exception& error) { job->error = error.what(); }
        g_idle_add(+[](gpointer data) -> gboolean {
            std::unique_ptr<Job> finished(static_cast<Job*>(data));
            if (finished->error.empty()) {
                try {
                    finished->library->put(finished->item);
                    if (finished->item.passwordPolicy == ProfilePasswordPolicy::session && !finished->secret.empty())
                        finished->library->rememberForSession(finished->item.id, finished->secret);
                } catch (const std::exception& error) {
                    finished->error = std::string("Could not save the connection. ") + error.what();
                }
            }
            finished->done(finished->error);
            return G_SOURCE_REMOVE;
        }, job);
    }).detach();
}

// How one engine splits, restores and recognises passwords in its own addresses (each workspace class's parser).
struct EngineAddressRules {
    std::function<SplitAddress(const std::string&)> split;
    std::function<std::string(const std::string&, const std::string&)> withPassword;
    std::function<bool(const std::string&)> signsIn;
};

// The Saved connections picker, Save connection… and Remove, plus the Production badge, for one engine page.
class EngineConnectionBar {
public:
    using Connect = std::function<void(const std::string& address)>;
    using Entered = std::function<std::string()>;

private:
    EngineConnectionLibrary& library;
    std::string engine;
    EngineAddressRules rules;
    Connect connect;
    Entered entered;
    GtkWidget *box{}, *picker{}, *saveButton{}, *removeButton{}, *notice{};
    std::vector<std::string> shown;  // picker position - 1 -> id
    int listener = 0;
    bool syncing = false;
    std::string pendingId, pendingAddress, pendingSecret;
    bool pendingFromStore = false;
    std::string activeId, connectedAddress, connectedIdentity;
    std::shared_ptr<bool> alive = std::make_shared<bool>(true);

    // Keyring calls can block on an unlock prompt: run them off the GTK main thread.
    template<class Work, class Done>
    void background(Work work, Done done) {
        struct Job { std::weak_ptr<bool> alive; Work work; Done done; std::string error; decltype(work()) value{}; };
        auto job = new Job{alive, std::move(work), std::move(done), {}, {}};
        std::thread([job] {
            try { job->value = job->work(); }
            catch (const std::exception& error) { job->error = error.what(); if (job->error.empty()) job->error = "Unknown error."; }
            g_idle_add(+[](gpointer data) -> gboolean {
                std::unique_ptr<Job> finished(static_cast<Job*>(data));
                if (finished->alive.lock()) finished->done(std::move(finished->value), finished->error);
                return G_SOURCE_REMOVE;
            }, job);
        }).detach();
    }

    void say(const std::string& text) const { gtk_label_set_text(GTK_LABEL(notice), text.c_str()); gtk_widget_set_visible(notice, !text.empty()); }

    std::string selectedId() const {
        const auto position = gtk_drop_down_get_selected(GTK_DROP_DOWN(picker));
        return position >= 1 && position <= shown.size() ? shown[position - 1] : std::string{};
    }

    void populate() {
        const auto keep = selectedId().empty() ? activeId : selectedId();
        const auto items = library.forEngine(engine);
        auto names = gtk_string_list_new(nullptr);
        gtk_string_list_append(names, items.empty() ? "No saved connections" : "Saved connections");
        shown.clear();
        guint selected = 0;
        for (const auto& item : items) {
            const auto title = (item.favorite ? "★ " : "") + item.name + (item.production ? " · Production" : "");
            gtk_string_list_append(names, title.c_str());
            shown.push_back(item.id);
            if (item.id == keep) selected = static_cast<guint>(shown.size());
        }
        syncing = true;
        gtk_drop_down_set_model(GTK_DROP_DOWN(picker), G_LIST_MODEL(names));
        gtk_drop_down_set_selected(GTK_DROP_DOWN(picker), selected);
        syncing = false;
        g_object_unref(names);
        if (!activeId.empty() && !library.find(activeId)) activeId.clear();
        refresh();
    }

    void refresh() const {
        gtk_widget_set_sensitive(picker, library.ready() && !shown.empty());
        gtk_widget_set_sensitive(saveButton, library.ready());
        gtk_widget_set_sensitive(removeButton, library.ready() && !selectedId().empty());
        if (!library.loadError.empty()) say(library.loadError);
    }

    static GtkWidget* field(GtkWidget* box, const char* title, GtkWidget* input) {
        auto caption = gtk_label_new(title);
        gtk_label_set_xalign(GTK_LABEL(caption), 0);
        gtk_widget_add_css_class(caption, "caps");
        gtk_box_append(GTK_BOX(box), caption);
        gtk_box_append(GTK_BOX(box), input);
        return input;
    }

    void connectWith(const EngineConnection& item, const std::string& secret, bool stored = false) {
        pendingId = item.id;
        pendingSecret = secret;
        pendingFromStore = stored;
        pendingAddress = secret.empty() ? item.address : rules.withPassword(item.address, secret);
        say("");
        connect(pendingAddress);
    }

    void askPassword(const EngineConnection& item) {
        auto dialog = adw_alert_dialog_new(("Password for " + item.name).c_str(), nullptr);
        adw_alert_dialog_format_body(ADW_ALERT_DIALOG(dialog), "%s", item.address.c_str());
        auto entry = gtk_password_entry_new();
        gtk_password_entry_set_show_peek_icon(GTK_PASSWORD_ENTRY(entry), true);
        gtk_accessible_update_property(GTK_ACCESSIBLE(entry), GTK_ACCESSIBLE_PROPERTY_LABEL, "Password", -1);
        g_object_set(entry, "activates-default", true, nullptr);
        adw_alert_dialog_set_extra_child(ADW_ALERT_DIALOG(dialog), entry);
        adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(dialog), "cancel", "Cancel", "connect", "Connect", nullptr);
        adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(dialog), "connect", ADW_RESPONSE_SUGGESTED);
        adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(dialog), "connect");
        adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(dialog), "cancel");
        struct Prompt { EngineConnectionBar* bar; std::weak_ptr<bool> alive; EngineConnection item; GtkWidget* entry; };
        g_signal_connect_data(dialog, "response", G_CALLBACK(+[](AdwAlertDialog*, const char* response, gpointer data) {
            auto prompt = static_cast<Prompt*>(data);
            if (!prompt->alive.lock() || g_strcmp0(response, "connect") != 0) return;
            prompt->bar->connectWith(prompt->item, gtk_editable_get_text(GTK_EDITABLE(prompt->entry)));
        }), new Prompt{this, alive, item, entry}, +[](gpointer data, GClosure*) { delete static_cast<Prompt*>(data); },
            GConnectFlags{});
        adw_dialog_present(ADW_DIALOG(dialog), box);
        gtk_widget_grab_focus(entry);
    }

    void showSave() {
        const bool tested = !connectedAddress.empty();
        const auto source = tested ? connectedAddress : entered();
        if (source.empty()) {
            say("Enter an address first, then save it.");
            return;
        }
        SplitAddress parts;
        try { parts = rules.split(source); }
        catch (const std::exception& error) { say(error.what()); return; }
        const auto existing = activeId.empty() || !tested ? std::nullopt : library.find(activeId);
        auto dialog = adw_alert_dialog_new("Save connection", nullptr);
        adw_alert_dialog_format_body(ADW_ALERT_DIALOG(dialog), "%s%s", parts.address.c_str(),
            tested ? "" : "\n\nThis address has not connected successfully yet. You can still save it.");
        auto form = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        auto name = gtk_entry_new();
        gtk_editable_set_text(GTK_EDITABLE(name), existing ? existing->name.c_str() :
            (!connectedIdentity.empty() && tested ? connectedIdentity : parts.address).c_str());
        g_object_set(name, "activates-default", true, nullptr);
        field(form, "Name", name);
        const char* policies[] = {"Ask when connecting", "This app session", "Save in desktop keyring", nullptr};
        auto policy = gtk_drop_down_new_from_strings(policies);
        gtk_drop_down_set_selected(GTK_DROP_DOWN(policy), static_cast<guint>(existing ? existing->passwordPolicy :
            ProfilePasswordPolicy::ask));
        bool signsIn = false;
        try { signsIn = engine != "sqlite" && rules.signsIn(parts.address); } catch (const std::exception&) {}
        if (signsIn) field(form, "Password", policy);
        auto favorite = gtk_check_button_new_with_label("Favorite");
        gtk_check_button_set_active(GTK_CHECK_BUTTON(favorite), existing && existing->favorite);
        auto production = gtk_check_button_new_with_label("Production");
        gtk_check_button_set_active(GTK_CHECK_BUTTON(production), existing && existing->production);
        gtk_box_append(GTK_BOX(form), favorite);
        gtk_box_append(GTK_BOX(form), production);
        adw_alert_dialog_set_extra_child(ADW_ALERT_DIALOG(dialog), form);
        adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(dialog), "cancel", "Cancel", "save", "Save", nullptr);
        adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(dialog), "save", ADW_RESPONSE_SUGGESTED);
        adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(dialog), "save");
        adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(dialog), "cancel");
        struct Form {
            EngineConnectionBar* bar; std::weak_ptr<bool> alive; EngineConnection item; std::string secret;
            GtkWidget *name, *policy, *favorite, *production; bool signsIn;
        };
        EngineConnection item;
        if (existing) item = *existing;
        else {
            std::unique_ptr<char, decltype(&g_free)> id(g_uuid_string_random(), g_free);
            item.id = id.get();
            item.engine = engine;
        }
        item.address = parts.address;
        if (tested && !existing) item.lastConnected = g_get_real_time();
        g_signal_connect_data(dialog, "response", G_CALLBACK(+[](AdwAlertDialog*, const char* response, gpointer data) {
            auto form = static_cast<Form*>(data);
            if (!form->alive.lock() || g_strcmp0(response, "save") != 0) return;
            auto item = form->item;
            std::string name = gtk_editable_get_text(GTK_EDITABLE(form->name));
            item.name = name.empty() ? item.address : name;
            item.passwordPolicy = form->signsIn ?
                static_cast<ProfilePasswordPolicy>(gtk_drop_down_get_selected(GTK_DROP_DOWN(form->policy))) : ProfilePasswordPolicy::ask;
            item.favorite = gtk_check_button_get_active(GTK_CHECK_BUTTON(form->favorite));
            item.production = gtk_check_button_get_active(GTK_CHECK_BUTTON(form->production));
            form->bar->save(std::move(item), form->secret);
        }), new Form{this, alive, item, parts.password, name, policy, favorite, production, signsIn},
            +[](gpointer data, GClosure*) { delete static_cast<Form*>(data); }, GConnectFlags{});
        adw_dialog_present(ADW_DIALOG(dialog), box);
    }

    void save(EngineConnection item, std::string secret) {
        const auto previous = library.find(item.id);
        const bool keyring = item.passwordPolicy == ProfilePasswordPolicy::keyring;
        const bool dropKeyring = previous && previous->passwordPolicy == ProfilePasswordPolicy::keyring && !keyring;
        say("Saving connection…");
        // Stage the secret before publishing the record; retire a keyring item the new policy no longer uses.
        background([id = item.id, secret, keyring, dropKeyring] {
            if (keyring && !secret.empty()) EngineConnectionPasswords::write(id, secret);
            if (dropKeyring) EngineConnectionPasswords::remove(id);
            return true;
        }, [this, item, secret, isNew = !previous](bool, const std::string& error) {
            if (!error.empty()) { say(error); return; }
            try {
                library.put(item);
            } catch (const std::exception& failure) {
                if (isNew && item.passwordPolicy == ProfilePasswordPolicy::keyring)
                    background([id = item.id] { EngineConnectionPasswords::remove(id); return true; }, [](bool, const std::string&) {});
                say(std::string("Could not save the connection. ") + failure.what());
                return;
            }
            if (item.passwordPolicy == ProfilePasswordPolicy::session && !secret.empty()) library.rememberForSession(item.id, secret);
            if (!connectedAddress.empty() && rules.split(connectedAddress).address == item.address) activeId = item.id;
            populate();
            say("Saved " + item.name + ".");
        });
    }

    void confirmRemove() {
        const auto item = library.find(selectedId());
        if (!item) return;
        auto dialog = adw_alert_dialog_new("Remove saved connection?", nullptr);
        adw_alert_dialog_format_body(ADW_ALERT_DIALOG(dialog), "%s\n%s\n\nIts stored password is removed too.",
            item->name.c_str(), item->address.c_str());
        adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(dialog), "cancel", "Cancel", "remove", "Remove", nullptr);
        adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(dialog), "remove", ADW_RESPONSE_DESTRUCTIVE);
        adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(dialog), "cancel");
        adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(dialog), "cancel");
        struct Removal { EngineConnectionBar* bar; std::weak_ptr<bool> alive; std::string id; };
        g_signal_connect_data(dialog, "response", G_CALLBACK(+[](AdwAlertDialog*, const char* response, gpointer data) {
            auto removal = static_cast<Removal*>(data);
            if (removal->alive.lock() && g_strcmp0(response, "remove") == 0) removal->bar->remove(removal->id);
        }), new Removal{this, alive, item->id}, +[](gpointer data, GClosure*) { delete static_cast<Removal*>(data); },
            GConnectFlags{});
        adw_dialog_present(ADW_DIALOG(dialog), box);
    }

public:
    EngineConnectionBar(EngineConnectionLibrary& library, std::string engine, EngineAddressRules rules, Connect connect, Entered entered)
        : library(library), engine(std::move(engine)), rules(std::move(rules)), connect(std::move(connect)), entered(std::move(entered)) {
        box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        gtk_widget_add_css_class(box, "saved-connections");
        picker = gtk_drop_down_new(nullptr, nullptr);
        gtk_accessible_update_property(GTK_ACCESSIBLE(picker), GTK_ACCESSIBLE_PROPERTY_LABEL, "Saved connections", -1);
        gtk_widget_set_tooltip_text(picker, "Saved connections");
        gtk_box_append(GTK_BOX(box), picker);
        saveButton = gtk_button_new_with_label("Save connection…");
        gtk_box_append(GTK_BOX(box), saveButton);
        removeButton = gtk_button_new_with_label("Remove");
        gtk_widget_set_tooltip_text(removeButton, "Remove the selected saved connection");
        gtk_box_append(GTK_BOX(box), removeButton);
        notice = gtk_label_new("");
        gtk_label_set_xalign(GTK_LABEL(notice), 0);
        gtk_label_set_wrap(GTK_LABEL(notice), true);
        gtk_widget_add_css_class(notice, "dim-label");
        gtk_widget_set_visible(notice, false);
        g_signal_connect(picker, "notify::selected", G_CALLBACK(+[](GObject*, GParamSpec*, gpointer data) {
            auto bar = static_cast<EngineConnectionBar*>(data);
            if (bar->syncing) return;
            bar->refresh();
            if (const auto id = bar->selectedId(); !id.empty()) bar->choose(id);
        }), this);
        g_signal_connect_swapped(saveButton, "clicked", G_CALLBACK(+[](EngineConnectionBar* bar) { bar->showSave(); }), this);
        g_signal_connect_swapped(removeButton, "clicked", G_CALLBACK(+[](EngineConnectionBar* bar) { bar->confirmRemove(); }), this);
        listener = library.subscribe([this] { populate(); });
        populate();
    }

    ~EngineConnectionBar() {
        *alive = false;
        library.unsubscribe(listener);
    }

    EngineConnectionBar(const EngineConnectionBar&) = delete;
    EngineConnectionBar& operator=(const EngineConnectionBar&) = delete;

    GtkWidget* widget() const { return box; }
    GtkWidget* message() const { return notice; }
    const std::string& activeConnection() const { return activeId; }

    // Fills the address and connects, asking for the password only when the policy requires it.
    void choose(const std::string& id) {
        const auto item = library.find(id);
        if (!item) return;
        if (const auto position = std::ranges::find(shown, id); position != shown.end() && selectedId() != id) {
            syncing = true;
            gtk_drop_down_set_selected(GTK_DROP_DOWN(picker), static_cast<guint>(position - shown.begin() + 1));
            syncing = false;
            refresh();
        }
        bool signsIn = false;
        try { signsIn = item->engine != "sqlite" && rules.signsIn(item->address); } catch (const std::exception&) {}
        if (!signsIn) return connectWith(*item, {});
        if (item->passwordPolicy == ProfilePasswordPolicy::session) {
            if (auto secret = library.sessionSecret(id)) return connectWith(*item, *secret, true);
            return askPassword(*item);
        }
        if (item->passwordPolicy == ProfilePasswordPolicy::ask) return askPassword(*item);
        say("Reading the password from the desktop keyring…");
        background([id] { return EngineConnectionPasswords::read(id); },
            [this, id](std::optional<std::string> secret, const std::string& error) {
                const auto current = library.find(id);
                if (!current) return;
                say(error.empty() ? "" : error);
                if (secret && !secret->empty()) connectWith(*current, *secret, true);
                else askPassword(*current);
            });
    }

    // The New connection dialog: connect with the connection it just saved and the password typed there.
    void connectNow(const std::string& id, const std::string& secret) {
        const auto item = library.find(id);
        if (!item) return;
        populate();
        if (const auto position = std::ranges::find(shown, id); position != shown.end()) {
            syncing = true;
            gtk_drop_down_set_selected(GTK_DROP_DOWN(picker), static_cast<guint>(position - shown.begin() + 1));
            syncing = false;
            refresh();
        }
        bool signsIn = false;
        try { signsIn = item->engine != "sqlite" && rules.signsIn(item->address); } catch (const std::exception&) {}
        if (signsIn && secret.empty()) return choose(id);
        connectWith(*item, secret);
    }

    // The engine page reports each successful connection with the exact address it used.
    void connected(const std::string& address, const std::string& identity) {
        connectedAddress = address;
        connectedIdentity = identity;
        if (!pendingId.empty() && address == pendingAddress && library.find(pendingId)) {
            activeId = pendingId;
            const auto item = *library.find(activeId);
            if (!pendingSecret.empty() && item.passwordPolicy == ProfilePasswordPolicy::session)
                library.rememberForSession(activeId, pendingSecret);
            if (!pendingSecret.empty() && !pendingFromStore && item.passwordPolicy == ProfilePasswordPolicy::keyring)
                background([id = activeId, secret = pendingSecret] { EngineConnectionPasswords::write(id, secret); return true; },
                    [](bool, const std::string&) {});
            library.markConnected(activeId);
        } else activeId.clear();
        pendingId.clear();
        pendingAddress.clear();
        pendingSecret.clear();
        refresh();
    }

    void disconnected() {
        connectedAddress.clear();
        connectedIdentity.clear();
        activeId.clear();
        refresh();
    }

    void remove(const std::string& id) {
        const auto item = library.find(id);
        if (!item) return;
        say("Removing saved connection…");
        // A keyring item must go with the record; for other policies a missing keyring is not a reason to keep it.
        const bool keyring = item->passwordPolicy == ProfilePasswordPolicy::keyring;
        background([id, keyring] {
            try { EngineConnectionPasswords::remove(id); }
            catch (const std::exception&) { if (keyring) throw; }
            return true;
        }, [this, id](bool, const std::string& error) {
            if (!error.empty()) { say(error + " The saved connection was kept."); return; }
            try { library.erase(id); }
            catch (const std::exception& failure) { say(std::string("Could not remove the saved connection. ") + failure.what()); return; }
            if (activeId == id) activeId.clear();
            populate();
            say("Saved connection removed.");
        });
    }
};
