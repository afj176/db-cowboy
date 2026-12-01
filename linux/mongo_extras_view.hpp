#pragma once

#include "insight_window.hpp"
#include "mongo_extras.hpp"

#include <gtk/gtk.h>

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

// The sidebar buttons and windows for the MongoDB views in mongo_extras.hpp (README, MongoDB views): change stream,
// time series, validation rules, GridFS files and index health. Each window reads with its own client on a worker
// thread, like Schema and Search.
namespace MongoExtrasView {
struct Target { std::string address, database, collection; bool view = false; };
using Selected = std::function<std::optional<Target>()>;

template <typename T>
void hold(GtkWidget* widget, const char* key, std::shared_ptr<T> value) {
    g_object_set_data_full(G_OBJECT(widget), key, new std::shared_ptr<T>(std::move(value)),
        +[](gpointer data) { delete static_cast<std::shared_ptr<T>*>(data); });
}

template <typename T>
std::shared_ptr<T> held(gpointer object, const char* key) {
    auto value = static_cast<std::shared_ptr<T>*>(g_object_get_data(G_OBJECT(object), key));
    return value ? *value : nullptr;
}

// Lists strings in a drop-down, keeping the chosen one selected, without reporting the change as a choice.
inline void fill(GtkWidget* picker, const std::vector<std::string>& items, const std::string& chosen, bool& filling) {
    auto model = gtk_drop_down_get_model(GTK_DROP_DOWN(picker));
    const auto current = model ? g_list_model_get_n_items(model) : 0;
    bool same = current == items.size();
    for (guint i = 0; same && i < current; ++i) same = items[i] == gtk_string_list_get_string(GTK_STRING_LIST(model), i);
    filling = true;
    if (!same) {
        auto list = gtk_string_list_new(nullptr);
        for (const auto& item : items) gtk_string_list_append(list, item.c_str());
        gtk_drop_down_set_model(GTK_DROP_DOWN(picker), G_LIST_MODEL(list));
        g_object_unref(list);
    }
    for (guint i = 0; i < items.size(); ++i)
        if (items[i] == chosen) gtk_drop_down_set_selected(GTK_DROP_DOWN(picker), i);
    gtk_widget_set_visible(picker, !items.empty());
    filling = false;
}

inline std::string selectedText(GtkWidget* picker) {
    auto model = gtk_drop_down_get_model(GTK_DROP_DOWN(picker));
    const auto index = gtk_drop_down_get_selected(GTK_DROP_DOWN(picker));
    return model && index != GTK_INVALID_LIST_POSITION && index < g_list_model_get_n_items(model)
        ? gtk_string_list_get_string(GTK_STRING_LIST(model), index) : "";
}

// ---- Change stream: Start and Stop; while watching, a read every second or so adds what arrived ----
struct Watch {
    Target target;
    std::atomic<bool> wanted{false};
    // Used on the worker thread only; reads never overlap.
    std::unique_ptr<MongoChanges::Stream> stream;
    std::vector<MongoChanges::Event> events;
    std::optional<int64_t> since;
    std::string note;
    bool checked = false;
    std::weak_ptr<InsightWindow::State> window;
    GtkWidget* button{};
};

inline void openChanges(GtkWindow* parent, const Target& target) {
    auto watch = std::make_shared<Watch>();
    watch->target = target;
    auto tools = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    watch->button = gtk_button_new_with_label("Start watching");
    gtk_widget_add_css_class(watch->button, "suggested-action");
    gtk_accessible_update_property(GTK_ACCESSIBLE(watch->button), GTK_ACCESSIBLE_PROPERTY_LABEL, "Start or stop watching the change stream", -1);
    gtk_box_append(GTK_BOX(tools), watch->button);
    auto state = InsightWindow::open(parent, "MongoDB change stream", target.collection + " · inserts, updates and deletes as they happen",
        [watch](GCancellable* cancel) {
            auto& w = *watch;
            if (!w.checked) {
                MongoWorkspace workspace(w.target.address, w.target.database);
                w.note = MongoChanges::note(workspace);
                w.checked = true;
            }
            if (w.wanted && !w.stream && w.note != MongoChanges::needsReplicaSet) {
                try {
                    w.stream = std::make_unique<MongoChanges::Stream>(w.target.address, w.target.database, w.target.collection, cancel);
                    w.since = g_get_real_time() / 1000;
                    w.note.clear();
                } catch (const std::exception& error) { w.note = error.what(); w.wanted = false; }
            }
            if (!w.wanted && w.stream) w.stream.reset();
            if (w.stream) {
                try { MongoChanges::keep(w.events, w.stream->next(cancel)); }
                catch (const std::exception& error) { w.stream.reset(); w.wanted = false; w.note = error.what(); }
            }
            const std::string status = w.note == MongoChanges::needsReplicaSet ? "Needs a replica set" : w.stream ? "Watching" : "Stopped";
            return MongoChanges::report(w.target.collection, w.events, status, w.since, w.note);
        }, {}, tools);
    watch->window = state;
    state->after = [watch](const std::shared_ptr<InsightWindow::State>&) {
        gtk_button_set_label(GTK_BUTTON(watch->button), watch->wanted ? "Stop" : "Start watching");
        gtk_widget_set_sensitive(watch->button, watch->note != MongoChanges::needsReplicaSet);
    };
    hold(watch->button, "mongo-watch", watch);
    g_signal_connect(watch->button, "clicked", G_CALLBACK(+[](GtkButton* button, gpointer) {
        auto watch = held<Watch>(button, "mongo-watch");
        if (!watch) return;
        watch->wanted = !watch->wanted;
        gtk_button_set_label(button, watch->wanted ? "Stop" : "Start watching");
        if (auto state = watch->window.lock()) InsightWindow::read(state);
    }), nullptr);
    // While watching, read again whenever the last read is done.
    g_timeout_add_full(G_PRIORITY_DEFAULT, 1000, +[](gpointer data) -> gboolean {
        auto watch = static_cast<std::weak_ptr<Watch>*>(data)->lock();
        auto state = watch ? watch->window.lock() : nullptr;
        if (!state || !state->window) return G_SOURCE_REMOVE;
        if (watch->wanted && !state->pending) InsightWindow::read(state);
        return G_SOURCE_CONTINUE;
    }, new std::weak_ptr<Watch>(watch), +[](gpointer data) { delete static_cast<std::weak_ptr<Watch>*>(data); });
}

// ---- Time series: a measure picker; choosing one reads again ----
struct Measures {
    std::mutex lock;
    std::string chosen;
    std::vector<std::string> listed;
    bool filling = false;
    GtkWidget* picker{};
    std::weak_ptr<InsightWindow::State> window;
};

inline void openTimeSeries(GtkWindow* parent, const Target& target) {
    auto measures = std::make_shared<Measures>();
    auto tools = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    measures->picker = gtk_drop_down_new(G_LIST_MODEL(gtk_string_list_new(nullptr)), nullptr);
    gtk_accessible_update_property(GTK_ACCESSIBLE(measures->picker), GTK_ACCESSIBLE_PROPERTY_LABEL, "Measure", -1);
    gtk_widget_set_tooltip_text(measures->picker, "The numeric field to draw");
    gtk_widget_set_size_request(measures->picker, 220, -1);
    gtk_widget_set_visible(measures->picker, false);
    gtk_box_append(GTK_BOX(tools), measures->picker);
    auto state = InsightWindow::open(parent, "MongoDB time series", target.collection + " · measurements over time",
        [measures, target](GCancellable* cancel) {
            std::string chosen;
            { std::lock_guard guard(measures->lock); chosen = measures->chosen; }
            MongoWorkspace workspace(target.address, target.database);
            const auto reading = MongoTimeSeries::load(workspace, target.collection, chosen, cancel);
            { std::lock_guard guard(measures->lock); measures->listed = reading.measures; measures->chosen = reading.measure; }
            return MongoTimeSeries::report(reading);
        }, {}, tools, 320);
    measures->window = state;
    state->after = [measures](const std::shared_ptr<InsightWindow::State>&) {
        std::vector<std::string> listed;
        std::string chosen;
        { std::lock_guard guard(measures->lock); listed = measures->listed; chosen = measures->chosen; }
        fill(measures->picker, listed, chosen, measures->filling);
    };
    hold(measures->picker, "mongo-measures", measures);
    g_signal_connect(measures->picker, "notify::selected", G_CALLBACK(+[](GtkDropDown* picker, GParamSpec*, gpointer) {
        auto measures = held<Measures>(picker, "mongo-measures");
        if (!measures || measures->filling) return;
        { std::lock_guard guard(measures->lock); measures->chosen = selectedText(GTK_WIDGET(picker)); }
        if (auto state = measures->window.lock()) InsightWindow::read(state);
    }), nullptr);
}

// ---- GridFS: a bucket picker, the files as bars (click one to preview it), and an image preview ----
struct Files {
    std::mutex lock;
    std::string near, bucket, chosen;  // chosen: the previewed file's chunk filter
    std::vector<std::string> buckets;
    std::vector<MongoGridFs::FileEntry> files;
    std::optional<MongoGridFs::Preview> preview;
    bool filling = false;
    GtkWidget *picker{}, *picture{}, *pictureNote{};
    std::weak_ptr<InsightWindow::State> window;
};

inline void showPicture(Files& files) {
    std::optional<MongoGridFs::Preview> preview;
    { std::lock_guard guard(files.lock); preview = files.preview; }
    const bool image = preview && !preview->bytes.empty() &&
        (preview->kind == "png" || preview->kind == "jpeg" || preview->kind == "gif" || preview->kind == "webp");
    gtk_picture_set_paintable(GTK_PICTURE(files.picture), nullptr);
    gtk_label_set_text(GTK_LABEL(files.pictureNote), "");
    gtk_widget_set_visible(files.picture, image);
    gtk_widget_set_visible(files.pictureNote, image);
    if (!image) return;
    std::unique_ptr<GBytes, decltype(&g_bytes_unref)> bytes(g_bytes_new(preview->bytes.data(), preview->bytes.size()), g_bytes_unref);
    GError* error = nullptr;
    auto texture = gdk_texture_new_from_bytes(bytes.get(), &error);
    if (!texture) {
        gtk_label_set_text(GTK_LABEL(files.pictureNote), "GTK couldn't decode this image here; a GIF or WebP image needs the matching gdk-pixbuf loader.");
        gtk_widget_set_visible(files.picture, false);
        if (error) g_error_free(error);
        return;
    }
    gtk_picture_set_paintable(GTK_PICTURE(files.picture), GDK_PAINTABLE(texture));
    const auto size = std::to_string(gdk_texture_get_width(texture)) + " × " + std::to_string(gdk_texture_get_height(texture)) + " pixels";
    gtk_label_set_text(GTK_LABEL(files.pictureNote), size.c_str());
    g_object_unref(texture);
}

inline void openGridFs(GtkWindow* parent, const Target& target) {
    auto files = std::make_shared<Files>();
    const auto& name = target.collection;
    if (name.ends_with(".files") || name.ends_with(".chunks")) files->near = name.substr(0, name.rfind('.'));
    auto tools = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    files->picker = gtk_drop_down_new(G_LIST_MODEL(gtk_string_list_new(nullptr)), nullptr);
    gtk_accessible_update_property(GTK_ACCESSIBLE(files->picker), GTK_ACCESSIBLE_PROPERTY_LABEL, "Bucket", -1);
    gtk_widget_set_tooltip_text(files->picker, "GridFS bucket");
    gtk_widget_set_size_request(files->picker, 220, -1);
    gtk_widget_set_halign(files->picker, GTK_ALIGN_START);
    gtk_widget_set_visible(files->picker, false);
    gtk_box_append(GTK_BOX(tools), files->picker);
    files->picture = gtk_picture_new();
    gtk_accessible_update_property(GTK_ACCESSIBLE(files->picture), GTK_ACCESSIBLE_PROPERTY_LABEL, "GridFS image preview", -1);
    gtk_picture_set_can_shrink(GTK_PICTURE(files->picture), true);
#if GTK_CHECK_VERSION(4, 8, 0)
    gtk_picture_set_content_fit(GTK_PICTURE(files->picture), GTK_CONTENT_FIT_SCALE_DOWN);
#endif
    gtk_widget_set_size_request(files->picture, -1, 200);
    gtk_widget_set_halign(files->picture, GTK_ALIGN_START);
    gtk_widget_set_visible(files->picture, false);
    gtk_box_append(GTK_BOX(tools), files->picture);
    files->pictureNote = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(files->pictureNote), 0);
    gtk_label_set_wrap(GTK_LABEL(files->pictureNote), true);
    gtk_widget_add_css_class(files->pictureNote, "dim-label");
    gtk_widget_set_visible(files->pictureNote, false);
    gtk_box_append(GTK_BOX(tools), files->pictureNote);
    auto state = InsightWindow::open(parent, "MongoDB GridFS", target.database + " · GridFS files",
        [files, target](GCancellable* cancel) {
            std::string bucket, chosen, near;
            { std::lock_guard guard(files->lock); bucket = files->bucket; chosen = files->chosen; near = files->near; }
            MongoWorkspace workspace(target.address, target.database);
            const auto buckets = MongoGridFs::buckets(workspace, cancel);
            if (std::ranges::find(buckets, bucket) == buckets.end())
                bucket = std::ranges::find(buckets, near) != buckets.end() ? near : buckets.empty() ? "" : buckets.front();
            const auto listed = bucket.empty() ? std::vector<MongoGridFs::FileEntry>{} : MongoGridFs::files(workspace, bucket, cancel);
            const auto file = std::ranges::find(listed, chosen, &MongoGridFs::FileEntry::filter);
            std::optional<MongoGridFs::Preview> preview;
            if (!chosen.empty() && file != listed.end()) preview = MongoGridFs::preview(workspace, bucket, *file, cancel);
            auto report = MongoGridFs::report(bucket, buckets, listed, file == listed.end() ? nullptr : &*file, preview ? &*preview : nullptr);
            std::lock_guard guard(files->lock);
            files->buckets = buckets;
            files->bucket = bucket;
            files->files = listed;
            files->preview = std::move(preview);
            return report;
        },
        [files](const std::shared_ptr<InsightWindow::State>& state, const std::string& key) {
            // A click on a file's bar previews it.
            {
                std::lock_guard guard(files->lock);
                const auto index = static_cast<size_t>(g_ascii_strtoull(key.c_str(), nullptr, 10));
                if (index >= files->files.size()) return;
                files->chosen = files->files[index].filter;
            }
            state->section = 0;
            InsightWindow::read(state);
        }, tools);
    files->window = state;
    state->after = [files](const std::shared_ptr<InsightWindow::State>&) {
        std::vector<std::string> buckets;
        std::string bucket;
        { std::lock_guard guard(files->lock); buckets = files->buckets; bucket = files->bucket; }
        fill(files->picker, buckets, bucket, files->filling);
        showPicture(*files);
    };
    hold(files->picker, "mongo-files", files);
    g_signal_connect(files->picker, "notify::selected", G_CALLBACK(+[](GtkDropDown* picker, GParamSpec*, gpointer) {
        auto files = held<Files>(picker, "mongo-files");
        if (!files || files->filling) return;
        { std::lock_guard guard(files->lock); files->bucket = selectedText(GTK_WIDGET(picker)); files->chosen.clear(); }
        if (auto state = files->window.lock()) InsightWindow::read(state);
    }), nullptr);
}

// The five buttons, under Search in the sidebar. selected gives the session and collection, or nothing when there's
// no session; the views that need a collection do nothing without one.
inline void append(GtkWidget* box, GtkWindow* parent, Selected selected) {
    struct Entry { const char* label; const char* tip; int which; };
    static constexpr Entry entries[] = {
        {"Change stream", "Inserts, updates and deletes on this collection as they happen, newest first", 0},
        {"Time series", "A time series collection's newest measurements over its time field, one line per meta field value", 1},
        {"Validation rules", "The $jsonSchema validator as fields with their types and rules, plus the validation level and action", 2},
        {"GridFS files", "GridFS buckets, their files, and a preview of text or an image read from the chunks", 3},
        {"Index health", "Each index's size from $collStats and its use since the counters started from $indexStats, with unused indexes flagged", 4},
    };
    auto shared = std::make_shared<Selected>(std::move(selected));
    for (const auto& entry : entries) {
        auto button = gtk_button_new_with_label(entry.label);
        gtk_widget_add_css_class(button, "flat");
        gtk_widget_set_tooltip_text(button, entry.tip);
        gtk_box_append(GTK_BOX(box), button);
        hold(button, "mongo-selected", shared);
        g_object_set_data(G_OBJECT(button), "mongo-parent", parent);
        g_object_set_data(G_OBJECT(button), "mongo-view", GINT_TO_POINTER(entry.which));
        g_signal_connect(button, "clicked", G_CALLBACK(+[](GtkButton* button, gpointer) {
            auto selected = held<Selected>(button, "mongo-selected");
            auto parent = static_cast<GtkWindow*>(g_object_get_data(G_OBJECT(button), "mongo-parent"));
            const auto which = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "mongo-view"));
            const auto target = selected ? (*selected)() : std::nullopt;
            if (!target) return;
            if (which == 3) { openGridFs(parent, *target); return; }
            if (target->collection.empty() || target->view) return;
            switch (which) {
            case 0: openChanges(parent, *target); break;
            case 1: openTimeSeries(parent, *target); break;
            case 2:
                InsightWindow::open(parent, "MongoDB validation rules", target->collection + " · its validator as fields",
                    [target = *target](GCancellable* cancel) {
                        MongoWorkspace workspace(target.address, target.database);
                        return MongoValidation::report(MongoValidation::load(workspace, target.collection, cancel));
                    });
                break;
            default:
                InsightWindow::open(parent, "MongoDB index health", target->collection + " · index sizes and use",
                    [target = *target](GCancellable* cancel) {
                        MongoWorkspace workspace(target.address, target.database);
                        return MongoIndexHealth::report(MongoIndexHealth::load(workspace, target.collection, cancel));
                    });
            }
        }), nullptr);
    }
}
}  // namespace MongoExtrasView
