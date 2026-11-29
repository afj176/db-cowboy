#pragma once

#include <gtk/gtk.h>

inline void bindWorkspaceShortcuts(GtkWindow* window, GtkWidget* run, GtkWidget* cancel) {
    auto controller = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(controller, GTK_PHASE_CAPTURE);
    g_object_set_data_full(G_OBJECT(controller), "run-button", g_object_ref(run), g_object_unref);
    g_object_set_data_full(G_OBJECT(controller), "cancel-button", g_object_ref(cancel), g_object_unref);
    g_signal_connect(controller, "key-pressed", G_CALLBACK(+[](
        GtkEventControllerKey* keys, guint key, guint, GdkModifierType state, gpointer) -> gboolean {
        const auto modifiers = state & gtk_accelerator_get_default_mod_mask();
        const char* action = nullptr;
        if (modifiers == GDK_CONTROL_MASK && (key == GDK_KEY_Return || key == GDK_KEY_KP_Enter)) action = "run-button";
        if (modifiers == 0 && key == GDK_KEY_Escape) action = "cancel-button";
        if (!action) return false;
        auto button = GTK_WIDGET(g_object_get_data(G_OBJECT(keys), action));
        if (!gtk_widget_is_sensitive(button) || !gtk_widget_is_visible(button)) return false;
        g_signal_emit_by_name(button, "clicked");
        return true;
    }), nullptr);
    gtk_widget_add_controller(GTK_WIDGET(window), controller);
    gtk_widget_set_tooltip_text(run, "Ctrl+Enter");
    gtk_widget_set_tooltip_text(cancel, "Esc");
}
