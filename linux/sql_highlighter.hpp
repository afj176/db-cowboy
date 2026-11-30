#pragma once

#include "aql_language.hpp"
#include "sql_language.hpp"

#include <gtk/gtk.h>
#include <array>
#include <memory>

class SQLHighlighter {
    static constexpr auto dataKey = "dbcowboy-sql-highlighter";
    static constexpr std::array names{"sql-keyword", "sql-string", "sql-comment", "sql-number", "sql-identifier"};

    GtkTextBuffer* buffer;
    std::array<GtkTextTag*, names.size()> tags{};
    guint timer = 0;
    bool aql = false;

    explicit SQLHighlighter(GtkTextBuffer* buffer, bool aql) : buffer(buffer), aql(aql) {
        for (size_t index = 0; index < names.size(); ++index)
            tags[index] = gtk_text_buffer_create_tag(buffer, names[index], nullptr);
    }

    void schedule() {
        if (timer) g_source_remove(timer);
        timer = g_timeout_add(65, +[](gpointer data) -> gboolean {
            auto highlighter = static_cast<SQLHighlighter*>(data);
            highlighter->timer = 0;
            highlighter->highlight();
            return G_SOURCE_REMOVE;
        }, this);
    }

public:
    ~SQLHighlighter() {
        if (timer) g_source_remove(timer);
    }

    static SQLHighlighter* forBuffer(GtkTextBuffer* buffer) {
        return static_cast<SQLHighlighter*>(g_object_get_data(G_OBJECT(buffer), dataKey));
    }

    // Colors SQL, or AQL when `aql` is set.
    static void attach(GtkTextBuffer* buffer, bool dark, bool highContrast, bool aql = false) {
        auto highlighter = new SQLHighlighter(buffer, aql);
        g_object_set_data_full(G_OBJECT(buffer), dataKey, highlighter, +[](gpointer data) {
            delete static_cast<SQLHighlighter*>(data);
        });
        g_signal_connect_swapped(buffer, "changed", G_CALLBACK(+[](SQLHighlighter* highlighter) {
            highlighter->schedule();
        }), highlighter);
        highlighter->setAppearance(dark, highContrast);
        highlighter->highlight();
    }

    void setAppearance(bool dark, bool highContrast) const {
        static constexpr std::array light{"#6a3c9f", "#246f45", "#536675", "#99581b", "#1e6090"};
        static constexpr std::array night{"#c9a3ff", "#94d1a6", "#a2b9ca", "#edbc79", "#7cc8e7"};
        const auto& palette = dark ? night : light;
        for (size_t index = 0; index < tags.size(); ++index) {
            GdkRGBA color;
            gdk_rgba_parse(&color, palette[index]);
            g_object_set(tags[index], "foreground-rgba", &color, "foreground-set", !highContrast, nullptr);
        }
    }

    void highlight() const {
        GtkTextIter start, end;
        gtk_text_buffer_get_bounds(buffer, &start, &end);
        for (auto tag : tags) gtk_text_buffer_remove_tag(buffer, tag, &start, &end);
        std::unique_ptr<char, decltype(&g_free)> sql(gtk_text_buffer_get_text(buffer, &start, &end, true), g_free);
        const auto* byte = sql.get();
        int character = 0;
        auto offset = [&](size_t target) {
            const auto* boundary = sql.get() + target;
            while (byte < boundary) {
                byte = g_utf8_next_char(byte);
                ++character;
            }
            return character;
        };
        for (const auto& span : aql ? AqlLanguage::highlights(sql.get()) : SQLLanguage::highlights(sql.get())) {
            GtkTextIter first, last;
            gtk_text_buffer_get_iter_at_offset(buffer, &first, offset(span.start));
            gtk_text_buffer_get_iter_at_offset(buffer, &last, offset(span.end));
            gtk_text_buffer_apply_tag(buffer, tags.at(static_cast<size_t>(span.syntax)), &first, &last);
        }
    }
};
