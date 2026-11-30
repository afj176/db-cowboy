#include <gdk-pixbuf/gdk-pixbuf.h>

int main(int argc, char **argv) {
    gint64 pixels;
    if (argc != 4 || !g_ascii_string_to_signed(argv[2], 10, 1, 1024, &pixels, NULL)) {
        g_printerr("Usage: package_icon source.png size output.png\n");
        return 1;
    }

    g_autoptr(GError) error = NULL;
    g_autoptr(GdkPixbuf) source = gdk_pixbuf_new_from_file(argv[1], &error);
    if (source == NULL) {
        g_printerr("%s\n", error->message);
        return 1;
    }
    if (gdk_pixbuf_get_width(source) != gdk_pixbuf_get_height(source)) {
        g_printerr("The launcher icon must be square.\n");
        return 1;
    }

    g_autoptr(GdkPixbuf) icon = gdk_pixbuf_scale_simple(source, (int)pixels, (int)pixels, GDK_INTERP_HYPER);
    if (icon == NULL || !gdk_pixbuf_save(icon, argv[3], "png", &error, NULL)) {
        g_printerr("%s\n", error == NULL ? "Could not resize the launcher icon." : error->message);
        return 1;
    }
    return 0;
}
