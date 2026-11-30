#pragma once

// What an engine workspace (MongoDB, Redis, SQLite, MySQL/MariaDB, ArangoDB, CQL) needs to live inside the main
// window's shell (the Trail Map design · Layout): its object list goes in the shell sidebar, its content in the page stack,
// its inspector in the inspector column, its messages and Cancel in the status bar, and its connection controls in
// the sidebar's connection menu.

#include "engine_connections.hpp"
#include "ui_helpers.hpp"

#include <gtk/gtk.h>

#include <functional>
#include <memory>
#include <string>

class EnginePage {
    EngineConnectionLibrary* library;

public:
    // The view's content; the main window hosts it in its page stack.
    GtkWidget* pageRoot{};
    // The object list (keys, collections, tables) for the shell sidebar, under the connection header.
    GtkWidget* sidebarRoot{};
    // Facts about the selected object for the inspector column. Optional.
    GtkWidget* inspectorRoot{};
    // Address, Connect, Disconnect and the saved-connection controls, shown from the sidebar's connection menu.
    GtkWidget* connectionRoot{};
    // The view's progress and result messages; the status bar shows the latest one.
    GtkWidget* noticeLabel{};
    // The view's Cancel button; the status bar offers it while an operation runs.
    GtkWidget* cancelButton{};
    // Replaces the old engine window's visibility: false while the user is elsewhere in the main window.
    bool pageShown = true;
    // "outfitters", "localhost:6379 · DB 0"… empty while disconnected.
    std::string connectedIdentity;
    std::function<void()> identityChanged;
    std::unique_ptr<EngineConnectionBar> saved;

    // The object header above the content: breadcrumb, title, type pill and a short meta line.
    struct ObjectHeader {
        std::string crumb, title, kind, meta;
        bool monospace = false;
        bool operator==(const ObjectHeader&) const = default;
    };
    ObjectHeader object;
    std::function<void()> objectChanged;

    explicit EnginePage(EngineConnectionLibrary* library) : library(library) {}
    EnginePage(const EnginePage&) = delete;
    EnginePage& operator=(const EnginePage&) = delete;

protected:
    EngineConnectionLibrary* connectionLibrary() const { return library; }

    void announceConnected(const std::string& address, const std::string& identity) {
        connectedIdentity = identity;
        if (saved) saved->connected(address, identity);
        if (identityChanged) identityChanged();
    }

    void announceDisconnected() {
        connectedIdentity.clear();
        if (saved) saved->disconnected();
        announceObject({});
        if (identityChanged) identityChanged();
    }

    void announceObject(ObjectHeader header) {
        if (header == object) return;
        object = std::move(header);
        if (objectChanged) objectChanged();
    }

    // The connection controls: a line saying what is connected, the address row, then the saved connections.
    GtkWidget* connectionArea(GtkWidget* identity, GtkWidget* connectionRow) {
        auto area = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
        gtk_widget_add_css_class(area, "connection-area");
        if (identity) {
            gtk_widget_add_css_class(identity, "dim-label");
            gtk_box_append(GTK_BOX(area), identity);
        }
        gtk_box_append(GTK_BOX(area), connectionRow);
        connectionRoot = area;
        return area;
    }

    // Adds the saved-connections controls under the view's connection row (and its notice under them).
    void attachSavedConnections(const char* engine, EngineAddressRules rules, EngineConnectionBar::Connect connect,
                                EngineConnectionBar::Entered entered, GtkWidget* connectionRow) {
        if (!library) return;
        saved = std::make_unique<EngineConnectionBar>(*library, engine, std::move(rules), std::move(connect), std::move(entered));
        auto parent = gtk_widget_get_parent(connectionRow);
        if (GTK_IS_BOX(parent)) {
            gtk_box_insert_child_after(GTK_BOX(parent), saved->widget(), connectionRow);
            gtk_box_insert_child_after(GTK_BOX(parent), saved->message(), saved->widget());
        } else gtk_box_append(GTK_BOX(connectionRow), saved->widget());
    }

    // Messages go to the status bar; the label stays as the view's own record of the latest one.
    void adoptNotice(GtkWidget* notice) {
        noticeLabel = notice;
        gtk_widget_set_visible(notice, false);
    }
};
