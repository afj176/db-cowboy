#pragma once

// What an engine workspace (MongoDB, Redis, SQLite, MySQL/MariaDB, ArangoDB, CQL) needs to live as a page in the
// main window's stack instead of in a window of its own.

#include "engine_connections.hpp"
#include "ui_helpers.hpp"

#include <gtk/gtk.h>

#include <functional>
#include <memory>
#include <string>

class EnginePage {
    EngineConnectionLibrary* library;

public:
    // The view's root widget; the main window hosts it in its page stack.
    GtkWidget* pageRoot{};
    // Replaces the old engine window's visibility: false while the user is elsewhere in the main window.
    bool pageShown = true;
    // "outfitters", "localhost:6379 · DB 0"… empty while disconnected.
    std::string connectedIdentity;
    std::function<void()> identityChanged;
    std::unique_ptr<EngineConnectionBar> saved;

    explicit EnginePage(EngineConnectionLibrary* library) : library(library) {}
    EnginePage(const EnginePage&) = delete;
    EnginePage& operator=(const EnginePage&) = delete;

protected:
    void announceConnected(const std::string& address, const std::string& identity) {
        connectedIdentity = identity;
        if (saved) saved->connected(address, identity);
        if (identityChanged) identityChanged();
    }

    void announceDisconnected() {
        connectedIdentity.clear();
        if (saved) saved->disconnected();
        if (identityChanged) identityChanged();
    }

    // Adds the saved-connections controls to the view's connection area (and its notice under it).
    void attachSavedConnections(const char* engine, EngineAddressRules rules, EngineConnectionBar::Connect connect,
                                EngineConnectionBar::Entered entered, GtkWidget* connectionRow, GtkWidget* headerRow) {
        if (!library) return;
        saved = std::make_unique<EngineConnectionBar>(*library, engine, std::move(rules), std::move(connect), std::move(entered));
        gtk_box_append(GTK_BOX(connectionRow), saved->widget());
        if (headerRow) gtk_box_append(GTK_BOX(headerRow), saved->productionBadge());
        auto parent = gtk_widget_get_parent(connectionRow);
        if (GTK_IS_BOX(parent)) gtk_box_insert_child_after(GTK_BOX(parent), saved->message(), connectionRow);
    }
};
