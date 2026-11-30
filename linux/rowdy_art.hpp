#pragma once

#include <gtk/gtk.h>
#include <string>

inline GtkWidget* rowdyArt(const char* pose, int size) {
    const auto path = std::string("/com/dbcowboy/App/Rowdy/") + pose + ".png";
    auto pixels = gdk_pixbuf_new_from_resource_at_scale(path.c_str(), size, size, TRUE, nullptr);
    auto texture = pixels ? gdk_texture_new_for_pixbuf(pixels) : nullptr;
    auto image = gtk_image_new_from_paintable(texture ? GDK_PAINTABLE(texture) : nullptr);
    // GtkImage draws paintables at icon size (16px) unless told otherwise; Rowdy is meant to be seen.
    gtk_image_set_pixel_size(GTK_IMAGE(image), size);
    if (texture) g_object_unref(texture);
    if (pixels) g_object_unref(pixels);
    gtk_widget_set_can_target(image, false);
    gtk_accessible_update_state(GTK_ACCESSIBLE(image), GTK_ACCESSIBLE_STATE_HIDDEN, TRUE, -1);
    return image;
}
