#pragma once

#include "insight_window.hpp"
#include "redis_workspace.hpp"

#include <gtk/gtk.h>

#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

// The windows of the Redis slow log and latency, live server, streams, Pub/Sub, console, cluster and key shape views.
// Each is the shared insight window with tools of its own under the header; the live views read again on a timer while
// their window is open.
namespace RedisWindows {
using Session = std::shared_ptr<const RedisWorkspace>;
using Weak = std::weak_ptr<InsightWindow::State>;

// Keeps a value alive as long as a widget.
template <typename T> void keep(GtkWidget* widget, const char* name, std::shared_ptr<T> value) {
    g_object_set_data_full(G_OBJECT(widget), name, new std::shared_ptr<T>(std::move(value)), +[](gpointer data) { delete static_cast<std::shared_ptr<T>*>(data); });
}

// Reads the window again every so many seconds while it is open (and while keepGoing says so).
inline void every(const std::shared_ptr<InsightWindow::State>& state, unsigned seconds, std::function<bool()> keepGoing = {}) {
    struct Tick { Weak state; std::function<bool()> keepGoing; };
    g_timeout_add_seconds_full(G_PRIORITY_DEFAULT, seconds, +[](gpointer data) -> gboolean {
        auto tick = static_cast<Tick*>(data);
        auto state = tick->state.lock();
        if (!state || !state->window) return G_SOURCE_REMOVE;
        if (!tick->keepGoing || tick->keepGoing()) InsightWindow::read(state);
        return G_SOURCE_CONTINUE;
    }, new Tick{state, std::move(keepGoing)}, +[](gpointer data) { delete static_cast<Tick*>(data); });
}

inline std::string trimmed(const std::string& text) {
    const auto first = text.find_first_not_of(" \t\r\n"), last = text.find_last_not_of(" \t\r\n");
    return first == std::string::npos ? "" : text.substr(first, last - first + 1);
}

// The text the next read uses, set on the main thread before each read.
struct Input {
    std::mutex lock;
    std::string text;
    Weak window;
    GtkWidget* entry{};
    std::string get() { std::lock_guard guard(lock); return text; }
};

// Reads again with the entry's text, unless a read is running.
inline void startInput(GtkWidget* widget) {
    auto held = static_cast<std::shared_ptr<Input>*>(g_object_get_data(G_OBJECT(widget), "redis-input"));
    if (!held) return;
    auto& in = **held;
    auto state = in.window.lock();
    if (!state || state->pending) return;
    {
        std::lock_guard guard(in.lock);
        in.text = gtk_editable_get_text(GTK_EDITABLE(in.entry));
    }
    InsightWindow::read(state);
}

// An entry and a button under the header; Enter or the button reads again with the entry's text.
inline GtkWidget* entryTools(const std::shared_ptr<Input>& input, const char* placeholder, const char* action, const char* accessible) {
    auto tools = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    input->entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(input->entry), placeholder);
    gtk_widget_add_css_class(input->entry, "mono");
    gtk_widget_set_hexpand(input->entry, true);
    gtk_accessible_update_property(GTK_ACCESSIBLE(input->entry), GTK_ACCESSIBLE_PROPERTY_LABEL, accessible, -1);
    gtk_box_append(GTK_BOX(tools), input->entry);
    auto button = gtk_button_new_with_label(action);
    gtk_widget_add_css_class(button, "suggested-action");
    gtk_box_append(GTK_BOX(tools), button);
    for (auto widget : {button, input->entry}) keep(widget, "redis-input", input);
    g_signal_connect(button, "clicked", G_CALLBACK(+[](GtkButton* b, gpointer) { startInput(GTK_WIDGET(b)); }), nullptr);
    g_signal_connect(input->entry, "activate", G_CALLBACK(+[](GtkEntry* e, gpointer) { startInput(GTK_WIDGET(e)); }), nullptr);
    return tools;
}

// Slow log and latency (README, Redis slow log and latency).
inline void slowLog(GtkWindow* parent, Session session) {
    InsightWindow::open(parent, "Redis slow log", "Slow log and latency",
        [session](GCancellable* cancel) { return RedisLatency::report(session->latency(cancel)); });
}

// The live server card (README, Redis live server): INFO every two seconds while the window is open.
inline void liveServer(GtkWindow* parent, Session session) {
    struct History { std::mutex lock; std::vector<RedisLive::Sample> samples; };
    auto history = std::make_shared<History>();
    auto state = InsightWindow::open(parent, "Redis live server", "Live server", [session, history](GCancellable* cancel) {
        auto sample = session->liveSample(cancel);
        std::lock_guard guard(history->lock);
        history->samples = RedisLive::add(std::move(history->samples), std::move(sample));
        return RedisLive::report(history->samples);
    }, {}, nullptr, 260);
    every(state, RedisLive::intervalSeconds);
}

// Streams and consumer groups (README, Redis streams): a picker of the streams in a sample of keys.
inline void streams(GtkWindow* parent, Session session) {
    struct Picker { std::mutex lock; std::string chosen; std::vector<std::string> targets; GtkWidget* dropdown{}; bool filling = false; };
    auto picker = std::make_shared<Picker>();
    auto tools = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    picker->dropdown = gtk_drop_down_new(G_LIST_MODEL(gtk_string_list_new(nullptr)), nullptr);
    gtk_widget_set_size_request(picker->dropdown, 320, -1);
    gtk_accessible_update_property(GTK_ACCESSIBLE(picker->dropdown), GTK_ACCESSIBLE_PROPERTY_LABEL, "Stream", -1);
    gtk_box_append(GTK_BOX(tools), picker->dropdown);
    auto state = InsightWindow::open(parent, "Redis streams", "Streams and consumer groups", [session, picker](GCancellable* cancel) {
        std::string chosen;
        {
            std::lock_guard guard(picker->lock);
            chosen = picker->chosen;
        }
        const std::string prefix = RedisStreams::targetName("");
        const auto reading = session->streams(chosen.starts_with(prefix) ? chosen.substr(prefix.size()) : "", cancel);
        std::vector<std::string> targets;
        for (const auto& [key, length] : reading.streams) targets.push_back(RedisStreams::targetName(key));
        std::lock_guard guard(picker->lock);
        picker->targets = std::move(targets);
        picker->chosen = reading.key.empty() ? "" : RedisStreams::targetName(reading.key);
        return RedisStreams::report(reading);
    }, {}, tools, 240);
    state->after = [picker](const std::shared_ptr<InsightWindow::State>&) {
        std::vector<std::string> targets;
        std::string chosen;
        {
            std::lock_guard guard(picker->lock);
            targets = picker->targets;
            chosen = picker->chosen;
        }
        picker->filling = true;
        auto list = gtk_string_list_new(nullptr);
        guint keepAt = GTK_INVALID_LIST_POSITION;
        for (guint i = 0; i < targets.size(); ++i) {
            gtk_string_list_append(list, targets[i].c_str());
            if (targets[i] == chosen) keepAt = i;
        }
        gtk_drop_down_set_model(GTK_DROP_DOWN(picker->dropdown), G_LIST_MODEL(list));
        g_object_unref(list);
        gtk_drop_down_set_selected(GTK_DROP_DOWN(picker->dropdown), keepAt);
        picker->filling = false;
    };
    struct Link { std::shared_ptr<Picker> picker; Weak state; };
    g_signal_connect_data(picker->dropdown, "notify::selected", G_CALLBACK(+[](GtkDropDown* dropdown, GParamSpec*, gpointer data) {
        auto link = static_cast<Link*>(data);
        if (link->picker->filling) return;
        auto state = link->state.lock();
        if (!state || state->pending) return;
        auto model = gtk_drop_down_get_model(dropdown);
        const auto index = gtk_drop_down_get_selected(dropdown);
        if (!model || index == GTK_INVALID_LIST_POSITION || index >= g_list_model_get_n_items(model)) return;
        {
            std::lock_guard guard(link->picker->lock);
            link->picker->chosen = gtk_string_list_get_string(GTK_STRING_LIST(model), index);
        }
        InsightWindow::read(state);
    }), new Link{picker, state}, +[](gpointer data, GClosure*) { delete static_cast<Link*>(data); }, G_CONNECT_DEFAULT);
}

// Pub/Sub (README, Redis Pub/Sub): channels and subscriber counts, and a live view of a channel or pattern. The
// listener runs on a thread and connection of its own until Stop or the window closes.
inline void pubSub(GtkWindow* parent, Session session) {
    struct Listening {
        std::mutex lock;
        std::shared_ptr<RedisPubSub::Feed> feed;
        GCancellable* cancel{};
        GtkWidget *entry{}, *listen{}, *stop{};
        Weak window;
        void halt() {
            std::lock_guard guard(lock);
            if (cancel) { g_cancellable_cancel(cancel); g_object_unref(cancel); cancel = nullptr; }
            if (feed) feed->stop();
        }
        ~Listening() { halt(); }
    };
    auto listening = std::make_shared<Listening>();
    auto tools = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    listening->entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(listening->entry), "news   or   orders:*   (several, separated by spaces)");
    gtk_widget_add_css_class(listening->entry, "mono");
    gtk_widget_set_hexpand(listening->entry, true);
    gtk_accessible_update_property(GTK_ACCESSIBLE(listening->entry), GTK_ACCESSIBLE_PROPERTY_LABEL, "Channels or patterns to listen to", -1);
    gtk_box_append(GTK_BOX(tools), listening->entry);
    listening->listen = gtk_button_new_with_label("Listen");
    gtk_widget_add_css_class(listening->listen, "suggested-action");
    gtk_box_append(GTK_BOX(tools), listening->listen);
    listening->stop = gtk_button_new_with_label("Stop");
    gtk_widget_set_sensitive(listening->stop, false);
    gtk_box_append(GTK_BOX(tools), listening->stop);
    auto state = InsightWindow::open(parent, "Redis Pub/Sub", "Pub/Sub channels and messages", [session, listening](GCancellable* cancel) {
        std::shared_ptr<RedisPubSub::Feed> feed;
        {
            std::lock_guard guard(listening->lock);
            feed = listening->feed;
        }
        return RedisPubSub::report(session->pubSub(cancel), feed.get());
    }, {}, tools, 240);
    listening->window = state;
    keep(state->window, "redis-pubsub", listening);
    // A closed window stops the listener; the destroy happens before the data above is released.
    g_signal_connect_data(state->window, "destroy", G_CALLBACK(+[](GtkWidget*, gpointer data) { (*static_cast<std::shared_ptr<Listening>*>(data))->halt(); }),
        new std::shared_ptr<Listening>(listening), +[](gpointer data, GClosure*) { delete static_cast<std::shared_ptr<Listening>*>(data); }, G_CONNECT_DEFAULT);
    struct Start { std::shared_ptr<Listening> listening; Session session; };
    const auto begin = +[](GtkWidget*, gpointer data) {
        auto start = static_cast<Start*>(data);
        auto& l = *start->listening;
        auto state = l.window.lock();
        if (!state) return;
        RedisPubSub::Targets targets;
        try { targets = RedisPubSub::targets(gtk_editable_get_text(GTK_EDITABLE(l.entry))); }
        catch (const std::exception& error) { gtk_label_set_text(GTK_LABEL(state->updated), error.what()); return; }
        l.halt();
        auto feed = std::make_shared<RedisPubSub::Feed>(trimmed(gtk_editable_get_text(GTK_EDITABLE(l.entry))));
        GCancellable* cancel = g_cancellable_new();
        {
            std::lock_guard guard(l.lock);
            l.feed = feed;
            l.cancel = cancel;
        }
        g_object_ref(cancel);
        std::thread([session = start->session, feed, cancel, targets, window = l.window] {
            try { session->listen(targets, *feed, cancel); }
            catch (const std::exception& error) { feed->fail(error.what()); }
            feed->stop();
            g_object_unref(cancel);
            // One more read shows why the listener ended, if it failed.
            if (!feed->problem().empty())
                g_idle_add_full(G_PRIORITY_DEFAULT, +[](gpointer data) -> gboolean {
                    if (auto state = static_cast<Weak*>(data)->lock(); state && state->window) InsightWindow::read(state);
                    return G_SOURCE_REMOVE;
                }, new Weak(window), +[](gpointer data) { delete static_cast<Weak*>(data); });
        }).detach();
        gtk_widget_set_sensitive(l.stop, true);
        InsightWindow::read(state);
    };
    const auto end = +[](GtkWidget*, gpointer data) {
        auto start = static_cast<Start*>(data);
        start->listening->halt();
        gtk_widget_set_sensitive(start->listening->stop, false);
        if (auto state = start->listening->window.lock()) InsightWindow::read(state);
    };
    const auto destroyStart = +[](gpointer data, GClosure*) { delete static_cast<Start*>(data); };
    g_signal_connect_data(listening->listen, "clicked", G_CALLBACK(begin), new Start{listening, session}, destroyStart, G_CONNECT_DEFAULT);
    g_signal_connect_data(listening->entry, "activate", G_CALLBACK(begin), new Start{listening, session}, destroyStart, G_CONNECT_DEFAULT);
    g_signal_connect_data(listening->stop, "clicked", G_CALLBACK(end), new Start{listening, session}, destroyStart, G_CONNECT_DEFAULT);
    std::weak_ptr<Listening> weak = listening;
    every(state, 1, [weak] {
        auto l = weak.lock();
        if (!l) return false;
        std::lock_guard guard(l->lock);
        return l->feed && l->feed->isListening();
    });
}

// The command console (README, Redis console): completion from COMMAND LIST, syntax help from COMMAND DOCS, and only
// commands the server flags as reads are sent.
inline void console(GtkWindow* parent, Session session) {
    struct Console {
        std::mutex lock;
        std::set<std::string> names;
        GtkWidget *hint{};
        Session session;
        std::vector<std::string> completions;
    };
    auto input = std::make_shared<Input>();
    auto shared = std::make_shared<Console>();
    shared->session = session;
    auto tools = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_box_append(GTK_BOX(tools), entryTools(input, "GET shipment:summary", "Run", "Redis command"));
    shared->hint = gtk_label_new("Type a command; Tab completes it, and its syntax shows here.");
    gtk_label_set_xalign(GTK_LABEL(shared->hint), 0);
    gtk_label_set_wrap(GTK_LABEL(shared->hint), true);
    gtk_label_set_selectable(GTK_LABEL(shared->hint), true);
    gtk_widget_add_css_class(shared->hint, "dim-label");
    gtk_widget_add_css_class(shared->hint, "mono");
    gtk_box_append(GTK_BOX(tools), shared->hint);
    auto state = InsightWindow::open(parent, "Redis console", "Command console", [session, input](GCancellable* cancel) {
        const auto line = input->get();
        if (trimmed(line).empty())
            return InsightReport{{}, std::nullopt, "Enter a command such as GET shipment:summary. Only commands the server flags as reads are sent; "
                "writes, administrative commands and ones that change the connection are refused. Search commands (FT.*) run on database 0.", {}};
        return RedisConsole::report(session->runCommand(line, cancel));
    }, {}, tools, 120);
    input->window = state;
    keep(input->entry, "redis-console", shared);
    // The command names arrive in the background; until then completion offers nothing.
    std::thread([shared] {
        std::set<std::string> names;
        try { names = shared->session->commandNames(nullptr); } catch (const std::exception&) {}
        std::lock_guard guard(shared->lock);
        shared->names = std::move(names);
    }).detach();
    struct Help { std::shared_ptr<Console> console; std::string line, text; GtkWidget* entry; };
    g_signal_connect(input->entry, "changed", G_CALLBACK(+[](GtkEditable* editable, gpointer) {
        auto held = static_cast<std::shared_ptr<Console>*>(g_object_get_data(G_OBJECT(editable), "redis-console"));
        if (!held) return;
        auto shared = *held;
        const std::string line = gtk_editable_get_text(editable);
        std::set<std::string> names;
        {
            std::lock_guard guard(shared->lock);
            names = shared->names;
        }
        const auto completions = RedisConsole::complete(line, names);
        const bool typingName = line.find_first_not_of(' ') != std::string::npos && std::ranges::count(trimmed(line), ' ') <= 1 && !line.ends_with(' ');
        shared->completions = typingName ? completions : std::vector<std::string>{};
        if (typingName && !completions.empty()) {
            std::string text = "Tab completes: ";
            for (size_t i = 0; i < completions.size(); ++i) text += (i ? ", " : "") + completions[i];
            gtk_label_set_text(GTK_LABEL(shared->hint), text.c_str());
        }
        if (trimmed(line).empty()) return;
        // Syntax help for the command typed so far, from COMMAND DOCS (cached by the workspace).
        g_object_ref(editable);
        std::thread([shared, line, entry = GTK_WIDGET(editable)] {
            std::string text;
            try { text = shared->session->commandHelp(line, nullptr); } catch (const std::exception&) {}
            g_idle_add(+[](gpointer data) -> gboolean {
                auto help = static_cast<Help*>(data);
                if (!help->text.empty() && gtk_widget_get_root(help->entry) && help->line == gtk_editable_get_text(GTK_EDITABLE(help->entry)) &&
                    help->console->completions.size() <= 1)
                    gtk_label_set_text(GTK_LABEL(help->console->hint), help->text.c_str());
                g_object_unref(help->entry);
                delete help;
                return G_SOURCE_REMOVE;
            }, new Help{shared, line, text, entry});
        }).detach();
    }), nullptr);
    auto keys = gtk_event_controller_key_new();
    g_signal_connect(keys, "key-pressed", G_CALLBACK(+[](GtkEventControllerKey* controller, guint key, guint, GdkModifierType, gpointer) -> gboolean {
        if (key != GDK_KEY_Tab) return false;
        auto entry = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(controller));
        auto held = static_cast<std::shared_ptr<Console>*>(g_object_get_data(G_OBJECT(entry), "redis-console"));
        if (!held || (*held)->completions.empty()) return false;
        const auto completed = (*held)->completions.front() + " ";
        gtk_editable_set_text(GTK_EDITABLE(entry), completed.c_str());
        gtk_editable_set_position(GTK_EDITABLE(entry), -1);
        return true;
    }), nullptr);
    gtk_widget_add_controller(input->entry, keys);
}

// Redis Cluster (README, Redis cluster): shards, slots and nodes, and a key's slot and owner.
inline void cluster(GtkWindow* parent, Session session) {
    auto input = std::make_shared<Input>();
    auto tools = entryTools(input, "A key, such as {cargo}:north", "Find slot", "Key to find the slot of");
    auto state = InsightWindow::open(parent, "Redis cluster", "Cluster shards and slots",
        [session, input](GCancellable* cancel) { return RedisCluster::report(session->clusterState(input->get(), cancel)); }, {}, tools, 260);
    input->window = state;
}

// A key's shape (README, Redis key shape).
inline void shape(GtkWindow* parent, Session session, const std::string& key) {
    InsightWindow::open(parent, "Redis key shape", "Shape of " + RedisWorkspace::display(key),
        [session, key](GCancellable* cancel) { return RedisTypes::report(session->shape(key, cancel)); });
}
}  // namespace RedisWindows
