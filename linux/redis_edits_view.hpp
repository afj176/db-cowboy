#pragma once

// Reviewed typed edits in the Redis workspace (README, Redis): the "Enable edits" toggle on the key view, the edit
// buttons for the selected key's type, the edit dialog, the pending line, the review window and the apply. The Redis
// view owns one RedisEditBar and says when the key or the connection changes; staging and applying are in
// redis_edits.hpp. Off, the workspace is exactly the read-only one it was; the console stays read-only.

#include "redis_edits.hpp"
#include "ui_helpers.hpp"

#include <gtk/gtk.h>

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class RedisEditBar {
public:
    using Kind = RedisEdits::Kind;
    using Change = RedisEdits::Change;

    struct Host {
        GtkWindow* window{};
        // The view's one background operation: work(caption, on a worker, then on the main thread).
        std::function<void(const char*, std::function<void(GCancellable*)>, std::function<void()>)> work;
        std::function<bool()> idle;
        std::function<void(const std::string&)> say;
        std::function<std::shared_ptr<const RedisWorkspace>()> session;
        std::function<std::string()> connection;  // "Redis · host:port · DB n"
        std::function<bool()> production;
        std::function<std::optional<std::string>()> key;  // the selected key
        std::function<std::string()> type;                // its type as last read, or ""
        std::function<const RedisWorkspace::Entry*()> entry;  // the selected entry
        // Reads the keys again (rescan) or the selected key, then says the message.
        std::function<void(bool, const std::string&)> reload;
    };

    static constexpr const char* switchBlocked = "Apply or discard staged changes before switching or reconnecting.";

private:
    struct Action { const char* label; Kind kind; std::string type; bool entry; };
    Host host;
    GtkWidget *bar{}, *toggle{}, *flow{}, *note{}, *pendingRow{}, *summary{}, *reviewButton{}, *discardButton{};
    std::vector<std::pair<Action, GtkWidget*>> actions;
    RedisEdits::Batch batch;
    bool cluster = false, quiet = false;
    GtkWidget* reviewWindow{};
    std::shared_ptr<bool> alive = std::make_shared<bool>(true);

    static void onClick(GtkWidget* button, std::function<void()> action) {
        g_signal_connect_data(button, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
            (*static_cast<std::function<void()>*>(data))();
        }), new std::function<void()>(std::move(action)), +[](gpointer data, GClosure*) {
            delete static_cast<std::function<void()>*>(data);
        }, G_CONNECT_DEFAULT);
    }

    static GtkWidget* button(GtkWidget* row, const std::string& caption, std::function<void()> action) {
        auto widget = gtk_button_new_with_label(caption.c_str());
        gtk_box_append(GTK_BOX(row), widget);
        onClick(widget, std::move(action));
        return widget;
    }

    static GtkWidget* text(const std::string& value, bool wrap = true) {
        auto widget = gtk_label_new(value.c_str());
        gtk_label_set_xalign(GTK_LABEL(widget), 0);
        if (wrap) {
            gtk_label_set_wrap(GTK_LABEL(widget), true);
            gtk_label_set_wrap_mode(GTK_LABEL(widget), PANGO_WRAP_WORD_CHAR);
        }
        return widget;
    }

    GtkWindow* dialog(const std::string& title, int width, int height) const {
        auto window = GTK_WINDOW(gtk_window_new());
        gtk_window_set_title(window, title.c_str());
        gtk_window_set_default_size(window, width, height);
        gtk_window_set_transient_for(window, host.window);
        gtk_window_set_destroy_with_parent(window, true);
        gtk_window_set_modal(window, true);
        return window;
    }

    bool idle() const { return host.idle && host.idle(); }
    void say(const std::string& message) const { if (host.say) host.say(message); }

    // A message window with one button.
    GtkWidget* notice(const std::string& title, const std::string& message) const {
        auto window = dialog(title, 480, 160);
        auto body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        pad(body, 16);
        gtk_window_set_child(window, body);
        gtk_box_append(GTK_BOX(body), text(message));
        auto actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_widget_set_halign(actions, GTK_ALIGN_END);
        button(actions, "Close", [window] { gtk_window_destroy(window); });
        gtk_box_append(GTK_BOX(body), actions);
        gtk_window_present(window);
        return GTK_WIDGET(window);
    }

    bool visibleFor(const Action& action, const std::string& type, bool keyed) const {
        if (action.kind == Kind::create) return true;
        if (!keyed || type.empty() || type == "none") return false;
        return action.type.empty() || action.type == type;
    }

public:
    explicit RedisEditBar(Host value) : host(std::move(value)) {}
    ~RedisEditBar() { if (reviewWindow) gtk_window_destroy(GTK_WINDOW(reviewWindow)); }

    bool enabled() const { return toggle && gtk_check_button_get_active(GTK_CHECK_BUTTON(toggle)); }
    bool pending() const { return !batch.changes.empty(); }
    const RedisEdits::Batch& staged() const { return batch; }

    GtkWidget* widget() {
        bar = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
        gtk_widget_add_css_class(bar, "staged-changes");
        toggle = gtk_check_button_new_with_label("Enable edits");
        gtk_widget_set_tooltip_text(toggle, "Stage typed edits to this key, then review the exact commands before they are written in one transaction.");
        gtk_box_append(GTK_BOX(bar), toggle);
        flow = gtk_flow_box_new();
        gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(flow), GTK_SELECTION_NONE);
        gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(flow), 12);
        gtk_flow_box_set_homogeneous(GTK_FLOW_BOX(flow), false);
        for (const auto& action : std::vector<Action>{
                 {"New key…", Kind::create, "", false},
                 {"Set value…", Kind::stringSet, "string", false},
                 {"Set field…", Kind::hashSet, "hash", false}, {"Delete field", Kind::hashDelete, "hash", true},
                 {"Push left…", Kind::listPushLeft, "list", false}, {"Push right…", Kind::listPushRight, "list", false},
                 {"Set element…", Kind::listSet, "list", true}, {"Remove element", Kind::listRemove, "list", true},
                 {"Add member…", Kind::setAdd, "set", false}, {"Remove member", Kind::setRemove, "set", true},
                 {"Set score…", Kind::zsetAdd, "zset", false}, {"Remove member", Kind::zsetRemove, "zset", true},
                 {"Add entry…", Kind::streamAdd, "stream", false}, {"Delete entry", Kind::streamDelete, "stream", true},
                 {"Set JSON path…", Kind::jsonSet, "ReJSON-RL", false},
                 {"Set TTL…", Kind::expire, "", false}, {"Remove TTL", Kind::persist, "", false},
                 {"Rename…", Kind::rename, "", false}, {"Delete key", Kind::remove, "", false}}) {
            auto widget = gtk_button_new_with_label(action.label);
            gtk_widget_add_css_class(widget, "tool");
            gtk_flow_box_append(GTK_FLOW_BOX(flow), widget);
            onClick(widget, [this, kind = action.kind] { begin(kind); });
            actions.emplace_back(action, widget);
        }
        gtk_box_append(GTK_BOX(bar), flow);
        note = text("");
        gtk_widget_add_css_class(note, "note");
        gtk_box_append(GTK_BOX(bar), note);
        pendingRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        summary = text("");
        gtk_widget_add_css_class(summary, "dim-label");
        gtk_widget_set_hexpand(summary, true);
        gtk_box_append(GTK_BOX(pendingRow), summary);
        discardButton = button(pendingRow, "Discard", [this] { confirmDiscard(); });
        gtk_widget_add_css_class(discardButton, "tool");
        reviewButton = button(pendingRow, "Review and apply", [this] { review(); });
        gtk_widget_add_css_class(reviewButton, "suggested-action");
        gtk_box_append(GTK_BOX(bar), pendingRow);
        g_signal_connect_swapped(toggle, "toggled", G_CALLBACK(+[](RedisEditBar* self) {
            if (self->quiet) return;
            if (self->enabled()) self->turnOn();
            else self->refresh();
        }), this);
        refresh();
        return bar;
    }

    // The selected key changed (or none is selected): edits start off again.
    void keyChanged() {
        quiet = true;
        if (toggle) gtk_check_button_set_active(GTK_CHECK_BUTTON(toggle), false);
        quiet = false;
        refresh();
    }

    // A new connection: edits off and the batch, which belonged to the old one, dropped (switching waits for it).
    void connectionChanged() {
        batch.changes.clear();
        cluster = false;
        keyChanged();
        if (reviewWindow) gtk_window_destroy(GTK_WINDOW(reviewWindow));
    }

    void refresh() {
        if (!bar) return;
        const bool connected = host.session && host.session();
        const bool on = enabled(), free = idle();
        const auto key = host.key ? host.key() : std::nullopt;
        const auto type = host.type ? host.type() : std::string{};
        const auto entry = host.entry ? host.entry() : nullptr;
        gtk_widget_set_visible(bar, connected || pending());
        gtk_widget_set_sensitive(toggle, connected && free);
        gtk_widget_set_visible(flow, on);
        for (const auto& [action, widget] : actions) {
            const bool shown = on && visibleFor(action, type, key.has_value());
            gtk_widget_set_visible(gtk_widget_get_parent(widget), shown);
            gtk_widget_set_sensitive(widget, shown && free && connected && (!action.entry || entry));
        }
        std::string why;
        if (on && cluster) why = "This is a Redis Cluster node: one batch can only change keys in one hash slot.";
        gtk_label_set_text(GTK_LABEL(note), why.c_str());
        gtk_widget_set_visible(note, !why.empty());
        gtk_widget_set_visible(pendingRow, pending());
        gtk_label_set_text(GTK_LABEL(summary), batch.summaryText().c_str());
        gtk_button_set_label(GTK_BUTTON(reviewButton), on ? "Review and apply" : "Review changes");
        gtk_widget_set_sensitive(reviewButton, free && pending());
        gtk_widget_set_sensitive(discardButton, free && pending());
    }

    // The startup check: off and offered when the key opened; on, the key type's buttons appear and the status says so;
    // off again, they are hidden. Nothing is staged or applied. wait() waits for the view's operation.
    bool verifyToggle(const auto& wait, const std::string& key, const std::function<std::string()>& message) {
        const auto setField = std::ranges::find_if(actions, [](const auto& a) { return a.first.kind == Kind::hashSet; })->second;
        if (enabled() || !gtk_widget_get_sensitive(toggle) || gtk_widget_get_visible(gtk_widget_get_parent(setField)) || pending()) return false;
        gtk_check_button_set_active(GTK_CHECK_BUTTON(toggle), true);
        const bool on = wait() && enabled() && gtk_widget_get_visible(gtk_widget_get_parent(setField)) && gtk_widget_get_sensitive(setField) &&
            message().starts_with("Edits on for " + key);
        gtk_check_button_set_active(GTK_CHECK_BUTTON(toggle), false);
        return on && !gtk_widget_get_visible(gtk_widget_get_parent(setField)) && !pending();
    }

private:
    void turnOn() {
        const auto session = host.session ? host.session() : nullptr;
        if (!session) { keyChanged(); return; }
        refresh();
        auto result = std::make_shared<std::optional<bool>>();
        auto weak = std::weak_ptr<bool>(alive);
        host.work("Checking what can be edited…", [session, result](GCancellable* cancel) {
            try { *result = RedisEditsAccess::cluster(*session, cancel); }
            catch (const std::exception&) { *result = false; }
        }, [this, weak, result] {
            if (!weak.lock()) return;
            cluster = result->value_or(false);
            refresh();
            if (!enabled()) return;
            const auto key = host.key ? host.key() : std::nullopt;
            say(key ? "Edits on for " + RedisWorkspace::display(*key) + " · nothing is written until you review and apply"
                    : std::string("Edits on · nothing is written until you review and apply"));
        });
    }

    // A change as the buttons make it from the selected key and entry.
    std::optional<Change> draftFor(Kind kind, std::string& problem) const {
        Change draft;
        draft.kind = kind;
        if (kind == Kind::create) return draft;
        const auto key = host.key ? host.key() : std::nullopt;
        if (!key) { problem = "Select a key first."; return std::nullopt; }
        draft.key = *key;
        const auto entry = host.entry ? host.entry() : nullptr;
        if (!entry) return draft;
        switch (kind) {
            case Kind::hashSet: case Kind::hashDelete: case Kind::zsetAdd: case Kind::zsetRemove: case Kind::streamDelete: case Kind::jsonSet:
                draft.part = entry->name; break;
            case Kind::setRemove: draft.part = entry->value; break;
            case Kind::listSet: case Kind::listRemove: {
                char* end = nullptr;
                const auto position = g_ascii_strtoll(entry->name.c_str(), &end, 10);
                if (!end || *end != '\0' || position < 1) { problem = "Select an element of the list."; return std::nullopt; }
                draft.index = position - 1;
                break;
            }
            default: break;
        }
        return draft;
    }

    static bool asksFirst(Kind kind) {
        switch (kind) {
            case Kind::hashDelete: case Kind::listRemove: case Kind::setRemove: case Kind::zsetRemove: case Kind::streamDelete:
            case Kind::persist: case Kind::remove: return false;
            default: return true;
        }
    }

    void begin(Kind kind) {
        if (!enabled() || !idle()) return;
        const auto session = host.session ? host.session() : nullptr;
        if (!session) return;
        std::string problem;
        auto draft = draftFor(kind, problem);
        if (!draft) { notice("Change not staged", problem); return; }
        if (!asksFirst(kind)) { stage(*draft, nullptr); return; }
        const bool prefilled = kind == Kind::stringSet || kind == Kind::listSet || ((kind == Kind::hashSet || kind == Kind::zsetAdd || kind == Kind::jsonSet) && !draft->part.empty());
        if (!prefilled) { openDialog(*draft, std::nullopt, false); return; }
        auto current = std::make_shared<std::optional<std::string>>();
        auto error = std::make_shared<std::string>();
        auto weak = std::weak_ptr<bool>(alive);
        host.work("Reading the key…", [session, current, error, d = *draft](GCancellable* cancel) {
            try { *current = RedisEditsAccess::editText(*session, d.kind, d.key, d.part, d.index, cancel); }
            catch (const std::exception& failure) { *error = failure.what(); }
        }, [this, weak, current, error, d = *draft] {
            if (!weak.lock()) return;
            if (!error->empty()) { notice("Change not staged", *error); return; }
            openDialog(d, *current, true);
        });
    }

    // Stages a checked change, or says why not (in the dialog when there is one).
    void stage(Change draft, GtkWidget* window) {
        const auto session = host.session ? host.session() : nullptr;
        if (!session) return;
        auto staged = std::make_shared<std::optional<Change>>();
        auto error = std::make_shared<std::string>();
        auto weak = std::weak_ptr<bool>(alive);
        auto keep = window ? std::make_shared<GWeakRef>() : nullptr;
        if (keep) g_weak_ref_init(keep.get(), window);
        host.work("Checking the change…", [session, staged, error, draft](GCancellable* cancel) {
            try { *staged = RedisEditsAccess::stage(*session, draft, cancel); }
            catch (const std::exception& failure) { *error = failure.what(); }
        }, [this, weak, staged, error, keep] {
            if (!weak.lock()) return;
            GtkWidget* open = keep ? static_cast<GtkWidget*>(g_weak_ref_get(keep.get())) : nullptr;
            if (keep) g_weak_ref_clear(keep.get());
            std::string problem = *error;
            if (problem.empty() && staged->has_value())
                if (const auto refused = batch.add(**staged, cluster)) problem = *refused;
            if (!problem.empty()) {
                if (open) {
                    gtk_label_set_text(GTK_LABEL(g_object_get_data(G_OBJECT(open), "redis-edit-error")), problem.c_str());
                    gtk_widget_set_visible(GTK_WIDGET(g_object_get_data(G_OBJECT(open), "redis-edit-error")), true);
                    g_object_unref(open);
                } else notice("Change not staged", problem);
                refresh();
                return;
            }
            if (open) { gtk_window_destroy(GTK_WINDOW(open)); g_object_unref(open); }
            refresh();
            say("Changes staged locally · review and apply to commit");
        });
    }

    struct Form {
        RedisEditBar* self;
        Change draft;
        GtkWidget *keyCaption, *keyEntry, *typeCaption, *typeDrop, *partCaption, *partEntry, *scoreCaption, *scoreEntry;
        GtkWidget *valueCaption, *valueText, *fieldsCaption, *fieldsText, *ttlCaption, *ttlEntry, *error;

        std::string type() const {
            if (draft.kind != Kind::create) return {};
            const auto index = gtk_drop_down_get_selected(GTK_DROP_DOWN(typeDrop));
            const auto& types = RedisEdits::creatableTypes();
            return index < types.size() ? types[index].first : "string";
        }

        void layout() {
            const auto kind = draft.kind;
            const auto made = type();
            std::string part, value;
            bool score = false, fields = false, ttl = false;
            switch (kind) {
                case Kind::stringSet: case Kind::listPushLeft: case Kind::listPushRight: case Kind::listSet: value = "Value"; break;
                case Kind::hashSet: part = "Field"; value = "Value"; break;
                case Kind::setAdd: part = "Member"; break;
                case Kind::zsetAdd: part = "Member"; score = true; break;
                case Kind::streamAdd: fields = true; break;
                case Kind::jsonSet: part = "JSON path"; value = "JSON value"; break;
                case Kind::expire: ttl = true; break;
                case Kind::rename: part = "New name"; break;
                case Kind::create:
                    if (made == "string" || made == "list") value = "Value";
                    else if (made == "hash") { part = "Field"; value = "Value"; }
                    else if (made == "set") part = "Member";
                    else if (made == "zset") { part = "Member"; score = true; }
                    else if (made == "stream") fields = true;
                    else value = "JSON value";
                    break;
                default: break;
            }
            const bool creating = kind == Kind::create;
            for (auto w : {keyCaption, keyEntry, typeCaption, typeDrop}) gtk_widget_set_visible(w, creating);
            for (auto w : {partCaption, partEntry}) gtk_widget_set_visible(w, !part.empty());
            gtk_label_set_text(GTK_LABEL(partCaption), part.c_str());
            for (auto w : {scoreCaption, scoreEntry}) gtk_widget_set_visible(w, score);
            for (auto w : {valueCaption, gtk_widget_get_parent(valueText)}) gtk_widget_set_visible(w, !value.empty());
            gtk_label_set_text(GTK_LABEL(valueCaption), value.c_str());
            for (auto w : {fieldsCaption, gtk_widget_get_parent(fieldsText)}) gtk_widget_set_visible(w, fields);
            for (auto w : {ttlCaption, ttlEntry}) gtk_widget_set_visible(w, ttl);
        }
    };

    static std::string entryText(GtkWidget* entry) { return gtk_editable_get_text(GTK_EDITABLE(entry)); }
    static std::string bufferText(GtkWidget* view) {
        GtkTextIter start, end;
        auto buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
        gtk_text_buffer_get_bounds(buffer, &start, &end);
        std::unique_ptr<char, decltype(&g_free)> value(gtk_text_buffer_get_text(buffer, &start, &end, false), g_free);
        return value.get();
    }

    GtkWidget* openDialog(const Change& draft, const std::optional<std::string>& current, bool expected) {
        const auto title = RedisEdits::kindName(draft.kind) + (draft.kind == Kind::create ? std::string{} : " · " + RedisWorkspace::display(draft.key));
        auto window = dialog(title, 560, draft.kind == Kind::streamAdd || draft.kind == Kind::create ? 520 : 400);
        auto body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        pad(body, 16);
        gtk_window_set_child(window, body);
        auto heading = text(title);
        gtk_widget_add_css_class(heading, "title-3");
        gtk_box_append(GTK_BOX(body), heading);
        gtk_box_append(GTK_BOX(body), text("This stages the change locally. Nothing is written until you review and apply."));
        if (expected && !current)
            gtk_box_append(GTK_BOX(body), text("The current value isn't text under 1 MB; enter the new value."));
        const auto caption = [&](const char* value) { auto w = text(value); gtk_widget_add_css_class(w, "fact-caption"); gtk_box_append(GTK_BOX(body), w); return w; };
        const auto entry = [&](const std::string& value) {
            auto w = gtk_entry_new();
            gtk_editable_set_text(GTK_EDITABLE(w), value.c_str());
            gtk_widget_add_css_class(w, "mono");
            gtk_box_append(GTK_BOX(body), w);
            return w;
        };
        const auto area = [&](const std::string& value, int height) {
            auto view = gtk_text_view_new();
            gtk_text_view_set_monospace(GTK_TEXT_VIEW(view), true);
            gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(view), GTK_WRAP_WORD_CHAR);
            gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(view)), value.c_str(), -1);
            auto scroll = gtk_scrolled_window_new();
            gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), view);
            gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(scroll), height);
            gtk_widget_add_css_class(scroll, "value-preview");
            gtk_box_append(GTK_BOX(body), scroll);
            return view;
        };
        auto form = new Form{this, draft, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
            nullptr, nullptr, nullptr, nullptr, nullptr};
        form->keyCaption = caption("Key");
        form->keyEntry = entry("");
        form->typeCaption = caption("Type");
        std::vector<const char*> names;
        for (const auto& [id, shown] : RedisEdits::creatableTypes()) names.push_back(shown.c_str());
        names.push_back(nullptr);
        form->typeDrop = gtk_drop_down_new_from_strings(names.data());
        gtk_box_append(GTK_BOX(body), form->typeDrop);
        form->partCaption = caption("Field");
        form->partEntry = entry(draft.part);
        form->scoreCaption = caption("Score");
        form->scoreEntry = entry(draft.kind == Kind::zsetAdd ? current.value_or("") : "");
        const bool valueKnown = draft.kind == Kind::stringSet || draft.kind == Kind::listSet || draft.kind == Kind::hashSet || draft.kind == Kind::jsonSet;
        form->valueCaption = caption("Value");
        form->valueText = area(valueKnown ? current.value_or("") : "", 80);
        form->fieldsCaption = caption("Fields, one per line as name=value");
        form->fieldsText = area("", 100);
        form->ttlCaption = caption("Time to live in seconds");
        form->ttlEntry = entry("");
        form->error = text("");
        gtk_widget_add_css_class(form->error, "error");
        gtk_widget_set_visible(form->error, false);
        gtk_box_append(GTK_BOX(body), form->error);
        g_object_set_data(G_OBJECT(window), "redis-edit-error", form->error);
        g_object_set_data_full(G_OBJECT(window), "redis-edit-form", form, +[](gpointer data) { delete static_cast<Form*>(data); });
        g_signal_connect_swapped(form->typeDrop, "notify::selected", G_CALLBACK(+[](Form* f) { f->layout(); }), form);
        // The list position and the stream are fixed by the selection; the key by the view.
        if (draft.kind == Kind::listSet) gtk_box_insert_child_after(GTK_BOX(body), text("Element " + RedisEdits::grouped(draft.index + 1)), heading);
        form->layout();
        auto footer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_widget_set_halign(footer, GTK_ALIGN_END);
        button(footer, "Cancel", [window] { gtk_window_destroy(window); });
        auto submit = button(footer, "Stage change", [this, window, form] {
            if (!idle()) return;
            auto change = form->draft;
            std::optional<std::string> problem;
            const auto showProblem = [&](const std::string& message) {
                gtk_label_set_text(GTK_LABEL(form->error), message.c_str());
                gtk_widget_set_visible(form->error, true);
            };
            if (change.kind == Kind::create) { change.key = entryText(form->keyEntry); change.type = form->type(); }
            if (gtk_widget_get_visible(form->partEntry)) change.part = entryText(form->partEntry);
            if (gtk_widget_get_visible(form->scoreEntry)) change.score = entryText(form->scoreEntry);
            if (gtk_widget_get_visible(form->valueCaption)) change.value = bufferText(form->valueText);
            if (gtk_widget_get_visible(form->fieldsCaption)) {
                change.fields = RedisEdits::parseFields(bufferText(form->fieldsText), problem);
                if (problem) { showProblem(*problem); return; }
            }
            if (change.kind == Kind::expire) {
                if (const auto bad = RedisEdits::parseTtl(entryText(form->ttlEntry), change.milliseconds)) { showProblem(*bad); return; }
            }
            if (change.kind == Kind::create && change.key.empty()) { showProblem("Enter a key name."); return; }
            gtk_widget_set_visible(form->error, false);
            stage(std::move(change), GTK_WIDGET(window));
        });
        gtk_widget_add_css_class(submit, "suggested-action");
        gtk_box_append(GTK_BOX(body), footer);
        gtk_window_present(window);
        return GTK_WIDGET(window);
    }

    void discard() {
        batch.changes.clear();
        refresh();
        if (reviewWindow) gtk_window_destroy(GTK_WINDOW(reviewWindow));
        say("Changes discarded");
    }

    // Discard asks first.
    GtkWidget* confirmDiscard() {
        if (!pending() || !idle()) return nullptr;
        auto window = dialog("Discard staged changes?", 440, 150);
        auto body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        pad(body, 16);
        gtk_window_set_child(window, body);
        gtk_box_append(GTK_BOX(body), text("Discard " + RedisEdits::grouped(static_cast<long long>(batch.changes.size())) +
            " local changes? No database writes have been made."));
        auto row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_widget_set_halign(row, GTK_ALIGN_END);
        auto cancel = button(row, "Cancel", [window] { gtk_window_destroy(window); });
        auto confirm = button(row, "Discard", [this, window] {
            gtk_window_destroy(window);
            discard();
        });
        gtk_widget_add_css_class(confirm, "destructive-action");
        gtk_box_append(GTK_BOX(body), row);
        gtk_window_set_focus(window, cancel);
        gtk_window_present(window);
        return GTK_WIDGET(window);
    }

    static std::string applyLabel(size_t count) {
        return "Apply " + RedisEdits::grouped(static_cast<long long>(count)) + (count == 1 ? " change" : " changes");
    }

public:
    GtkWidget* review() {
        if (!pending() || !idle()) return nullptr;
        if (reviewWindow) gtk_window_destroy(GTK_WINDOW(reviewWindow));
        auto window = dialog("Review staged changes", 860, 560);
        reviewWindow = GTK_WIDGET(window);
        g_object_add_weak_pointer(G_OBJECT(window), reinterpret_cast<gpointer*>(&reviewWindow));
        auto body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
        pad(body, 14);
        gtk_window_set_child(window, body);
        auto title = text("Review staged changes");
        gtk_widget_add_css_class(title, "title-2");
        auto top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_box_append(GTK_BOX(top), title);
        if (host.production && host.production()) gtk_box_append(GTK_BOX(top), pill("Production connection", "kind-key"));
        gtk_box_append(GTK_BOX(body), top);
        auto where = text(host.connection ? host.connection() : "");
        gtk_label_set_selectable(GTK_LABEL(where), true);
        gtk_widget_add_css_class(where, "mono");
        gtk_box_append(GTK_BOX(body), where);
        auto guidance = text("");
        gtk_box_append(GTK_BOX(body), guidance);
        auto count = text("");
        gtk_widget_add_css_class(count, "dim-label");
        gtk_box_append(GTK_BOX(body), count);
        auto columns = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
        gtk_widget_set_vexpand(columns, true);
        auto list = gtk_list_box_new();
        gtk_accessible_update_property(GTK_ACCESSIBLE(list), GTK_ACCESSIBLE_PROPERTY_LABEL, "Staged changes", -1);
        auto listScroll = scroller(list);
        gtk_widget_set_size_request(listScroll, 260, -1);
        gtk_paned_set_start_child(GTK_PANED(columns), listScroll);
        gtk_paned_set_shrink_start_child(GTK_PANED(columns), false);
        auto detail = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        pad(detail, 6);
        auto heading = text("");
        gtk_widget_add_css_class(heading, "heading");
        auto values = text("");
        gtk_label_set_selectable(GTK_LABEL(values), true);
        auto stateText = text("");
        gtk_label_set_selectable(GTK_LABEL(stateText), true);
        gtk_widget_add_css_class(stateText, "mono");
        auto commandText = text("");
        gtk_label_set_selectable(GTK_LABEL(commandText), true);
        gtk_widget_add_css_class(commandText, "mono");
        for (auto part : {heading, capsLabel("Before → after"), values, capsLabel("Key when staged"), stateText, capsLabel("Commands that will run"), commandText})
            gtk_box_append(GTK_BOX(detail), part);
        gtk_paned_set_end_child(GTK_PANED(columns), scroller(detail));
        gtk_box_append(GTK_BOX(body), columns);
        auto row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        auto remove = gtk_button_new_with_label("Remove selected change");
        gtk_box_append(GTK_BOX(row), remove);
        gtk_box_append(GTK_BOX(body), row);
        auto footer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
        gtk_widget_set_halign(footer, GTK_ALIGN_END);
        button(footer, "Close", [window] { gtk_window_destroy(window); });
        button(footer, "Discard batch…", [this] { confirmDiscard(); });
        auto apply = button(footer, applyLabel(batch.changes.size()), [this, window] {
            gtk_window_destroy(window);
            applyPending();
        });
        gtk_widget_add_css_class(apply, "suggested-action");
        gtk_box_append(GTK_BOX(body), footer);

        struct Review {
            RedisEditBar* self;
            GtkWidget *list, *heading, *values, *stateText, *commandText, *remove, *apply, *guidance, *count;
            void fill(int select) {
                while (auto child = gtk_widget_get_first_child(list)) gtk_list_box_remove(GTK_LIST_BOX(list), child);
                const auto& pending = self->batch.changes;
                for (size_t i = 0; i < pending.size(); ++i) {
                    auto row = RedisEditBar::text(pending[i].caption(i + 1), false);
                    gtk_label_set_ellipsize(GTK_LABEL(row), PANGO_ELLIPSIZE_END);
                    gtk_widget_set_margin_top(row, 4);
                    gtk_widget_set_margin_bottom(row, 4);
                    gtk_list_box_append(GTK_LIST_BOX(list), row);
                }
                const auto total = pending.size();
                gtk_label_set_text(GTK_LABEL(count), total == 0 ? "No staged changes remain" :
                    (RedisEdits::grouped(static_cast<long long>(total)) + (total == 1 ? " staged change" : " staged changes")).c_str());
                const bool canApply = total > 0 && self->enabled();
                std::string advice = total == 0 ? "" : canApply ?
                    std::string("Redis applies the remaining changes in one MULTI … EXEC transaction. First WATCH and a fresh TYPE and DUMP of each key check that nothing changed since staging; a conflict writes nothing.") +
                        (self->cluster ? " Every key in the batch is in one hash slot." : "") :
                    std::string("You can inspect or remove staged changes. Close this review and enable edits to apply them.");
                gtk_label_set_text(GTK_LABEL(guidance), advice.c_str());
                gtk_button_set_label(GTK_BUTTON(apply), RedisEditBar::applyLabel(total).c_str());
                gtk_widget_set_sensitive(apply, canApply);
                if (total > 0) gtk_list_box_select_row(GTK_LIST_BOX(list), gtk_list_box_get_row_at_index(GTK_LIST_BOX(list), std::clamp(select, 0, static_cast<int>(total) - 1)));
                show();
            }
            void show() {
                const auto row = gtk_list_box_get_selected_row(GTK_LIST_BOX(list));
                const auto index = row ? gtk_list_box_row_get_index(row) : -1;
                gtk_widget_set_sensitive(remove, index >= 0);
                const auto& pending = self->batch.changes;
                if (index < 0 || static_cast<size_t>(index) >= pending.size()) {
                    for (auto label : {heading, values, stateText, commandText}) gtk_label_set_text(GTK_LABEL(label), "");
                    return;
                }
                const auto& change = pending[static_cast<size_t>(index)];
                gtk_label_set_text(GTK_LABEL(heading), change.title().c_str());
                gtk_label_set_text(GTK_LABEL(values), RedisEdits::describe(change).c_str());
                auto state = change.original.review();
                if (change.destination) state += "\nNew name when staged: " + change.destination->review();
                gtk_label_set_text(GTK_LABEL(stateText), state.c_str());
                std::string commands = "MULTI";
                try { for (const auto& command : RedisEdits::commands(change)) commands += "\n" + RedisEdits::show(command); }
                catch (const std::exception& error) { commands += "\n" + std::string(error.what()); }
                commands += "\nEXEC";
                gtk_label_set_text(GTK_LABEL(commandText), commands.c_str());
            }
        };
        auto state = new Review{this, list, heading, values, stateText, commandText, remove, apply, guidance, count};
        g_object_set_data_full(G_OBJECT(window), "redis-review", state, +[](gpointer data) { delete static_cast<Review*>(data); });
        g_signal_connect(list, "row-selected", G_CALLBACK(+[](GtkListBox*, GtkListBoxRow*, gpointer data) {
            static_cast<Review*>(data)->show();
        }), state);
        onClick(remove, [this, state] {
            const auto row = gtk_list_box_get_selected_row(GTK_LIST_BOX(state->list));
            if (!row) return;
            const auto index = gtk_list_box_row_get_index(row);
            if (index < 0 || static_cast<size_t>(index) >= batch.changes.size()) return;
            batch.changes.erase(batch.changes.begin() + index);
            refresh();
            say(batch.changes.empty() ? "Changes discarded" : "Change removed from the batch · nothing has been written yet");
            state->fill(index);
        });
        state->fill(0);
        gtk_window_present(window);
        return GTK_WIDGET(window);
    }

private:
    void applyPending() {
        if (!pending() || !enabled() || !idle()) return;
        const auto session = host.session ? host.session() : nullptr;
        if (!session) return;
        const auto changes = batch.changes;
        struct Outcome { std::string error; std::vector<size_t> written; bool partial = false; };
        auto outcome = std::make_shared<Outcome>();
        auto weak = std::weak_ptr<bool>(alive);
        const auto caption = std::make_shared<std::string>("Applying " + RedisEdits::grouped(static_cast<long long>(changes.size())) +
            (changes.size() == 1 ? " change…" : " changes…"));
        host.work(caption->c_str(), [session, changes, outcome](GCancellable* cancel) {
            try { RedisEditsAccess::apply(*session, changes, cancel); }
            catch (const RedisEdits::PartialApply& partial) { outcome->error = partial.what(); outcome->written = partial.written; outcome->partial = true; }
            catch (const std::exception& failure) { outcome->error = failure.what(); }
            if (g_cancellable_is_cancelled(cancel) && outcome->error.empty()) outcome->error = "Apply cancelled.";
        }, [this, weak, outcome, changes] {
            if (!weak.lock()) return;
            if (!outcome->error.empty()) {
                // Changes Redis wrote leave the batch; the rest stay staged.
                for (auto at = outcome->written.rbegin(); at != outcome->written.rend(); ++at)
                    if (*at < batch.changes.size()) batch.changes.erase(batch.changes.begin() + static_cast<long>(*at));
                refresh();
                say(outcome->error + " The staged changes are kept.");
                notice("Changes not applied", outcome->error + "\n\nThe staged changes are kept, so you can fix them and apply again, or discard them.");
                return;
            }
            const bool rescan = std::ranges::any_of(changes, [](const Change& c) {
                return c.kind == Kind::create || c.kind == Kind::rename || c.kind == Kind::remove;
            });
            batch.changes.clear();
            refresh();
            const auto message = "Committed " + RedisEdits::grouped(static_cast<long long>(changes.size())) + (changes.size() == 1 ? " change" : " changes");
            say(message);
            if (host.reload) host.reload(rescan, message);
        });
        (void)caption;
    }
};
