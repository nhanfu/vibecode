// The icons of the title bar and the settings, declared as SVG. To change an icon, edit its line here: the name is
// what the code and a plugin's plugin.json ("panel": { "icon": ... }) use, the SVG is drawn as it is.
//
// Rules for an SVG here:
//   - a 24 x 24 viewBox, drawn with strokes (stroke-width 2) and no fill, so it matches the others
//   - stroke='currentColor': it is replaced by the theme's icon color when the icon is made (icon_color)
//   - a name missing from this table gets the "puzzle" icon (the one for a plugin with no icon of its own)
#include <string.h>
#include <gtk/gtk.h>
#include "icons.h"

/* Light strokes on the dark theme, dark strokes on the light one: the icons read clearly on both. */
int vibe_app_prefers_dark(void);
static const char *icon_color(void) {
    return vibe_app_prefers_dark() ? "#d3d8e0" : "#3f454e";
}

#define SVG_OPEN "<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 24 24' fill='none' stroke='currentColor' stroke-width='2' stroke-linecap='round' stroke-linejoin='round'>"
#define SVG_CLOSE "</svg>"

typedef struct {
    const char *name;
    const char *svg;
} IconDef;

static const IconDef ICONS[] = {
    /* panels (plugin.json "panel": "icon"): a terminal, a database, a web browser, code, a folder, a bot */
    {"terminal", SVG_OPEN "<polyline points='4 17 10 11 4 5'/><line x1='12' y1='19' x2='20' y2='19'/>" SVG_CLOSE},
    {"database", SVG_OPEN "<ellipse cx='12' cy='5' rx='9' ry='3'/><path d='M3 5v14a9 3 0 0 0 18 0V5'/><path d='M3 12a9 3 0 0 0 18 0'/>" SVG_CLOSE},
    {"globe", SVG_OPEN "<circle cx='12' cy='12' r='10'/><path d='M2 12h20'/><path d='M12 2a15.3 15.3 0 0 1 4 10 15.3 15.3 0 0 1-4 10 15.3 15.3 0 0 1-4-10 15.3 15.3 0 0 1 4-10z'/>" SVG_CLOSE},
    {"code", SVG_OPEN "<polyline points='16 18 22 12 16 6'/><polyline points='8 6 2 12 8 18'/>" SVG_CLOSE},
    {"folder", SVG_OPEN "<path d='M20 20a2 2 0 0 0 2-2V8a2 2 0 0 0-2-2h-7.9a2 2 0 0 1-1.69-.9L9.6 3.9A2 2 0 0 0 7.93 3H4a2 2 0 0 0-2 2v13a2 2 0 0 0 2 2Z'/>" SVG_CLOSE},
    {"bot", SVG_OPEN "<rect x='3' y='11' width='18' height='10' rx='2'/><circle cx='12' cy='5' r='2'/><path d='M12 7v4'/><path d='M8 16h.01M16 16h.01'/>" SVG_CLOSE},
    /* the fallback: a puzzle piece, the plugin with no icon of its own */
    {"puzzle", SVG_OPEN "<path d='M19.439 7.85c-.049.322.059.648.289.878l1.568 1.568c.47.47.706 1.087.706 1.704s-.235 1.233-.706 1.704l-1.611 1.611a.98.98 0 0 1-.837.276c-.47-.07-.802-.48-.968-.925a2.501 2.501 0 1 0-3.214 3.214c.446.166.855.497.925.968a.979.979 0 0 1-.276.837l-1.61 1.61a2.404 2.404 0 0 1-1.705.707 2.402 2.402 0 0 1-1.704-.706l-1.568-1.568a1.026 1.026 0 0 0-.877-.29c-.493.074-.84.504-1.02.968a2.5 2.5 0 1 1-3.237-3.237c.464-.18.894-.527.967-1.02a1.026 1.026 0 0 0-.289-.877l-1.568-1.568A2.402 2.402 0 0 1 1.998 12c0-.617.236-1.234.706-1.704L4.23 8.77c.24-.24.581-.353.917-.303.515.077.877.528 1.073 1.01a2.5 2.5 0 1 0 3.259-3.259c-.482-.196-.933-.558-1.01-1.073-.05-.336.062-.676.303-.917l1.525-1.525A2.402 2.402 0 0 1 12 1.998c.617 0 1.234.236 1.704.706l1.568 1.568c.23.23.556.338.878.29.493-.074.84-.504 1.02-.968a2.5 2.5 0 1 1 3.237 3.237c-.464.18-.894.527-.967 1.02Z'/>" SVG_CLOSE},

    /* the title bar: the settings gear, the theme (a sun in the light theme, a moon in the dark one), the meters */
    {"settings", SVG_OPEN "<path d='M12.22 2h-.44a2 2 0 0 0-2 2v.18a2 2 0 0 1-1 1.73l-.43.25a2 2 0 0 1-2 0l-.15-.08a2 2 0 0 0-2.73.73l-.22.38a2 2 0 0 0 .73 2.73l.15.1a2 2 0 0 1 1 1.72v.51a2 2 0 0 1-1 1.74l-.15.09a2 2 0 0 0-.73 2.73l.22.38a2 2 0 0 0 2.73.73l.15-.08a2 2 0 0 1 2 0l.43.25a2 2 0 0 1 1 1.73V20a2 2 0 0 0 2 2h.44a2 2 0 0 0 2-2v-.18a2 2 0 0 1 1-1.73l.43-.25a2 2 0 0 1 2 0l.15.08a2 2 0 0 0 2.73-.73l.22-.39a2 2 0 0 0-.73-2.73l-.15-.08a2 2 0 0 1-1-1.74v-.5a2 2 0 0 1 1-1.74l.15-.09a2 2 0 0 0 .73-2.73l-.22-.38a2 2 0 0 0-2.73-.73l-.15.08a2 2 0 0 1-2 0l-.43-.25a2 2 0 0 1-1-1.73V4a2 2 0 0 0-2-2z'/><circle cx='12' cy='12' r='3'/>" SVG_CLOSE},
    {"sun", SVG_OPEN "<circle cx='12' cy='12' r='4'/><path d='M12 2v2M12 20v2M4.93 4.93l1.41 1.41M17.66 17.66l1.41 1.41M2 12h2M20 12h2M6.34 17.66l-1.41 1.41M19.07 4.93l-1.41 1.41'/>" SVG_CLOSE},
    {"moon", SVG_OPEN "<path d='M12 3a6 6 0 0 0 9 9 9 9 0 1 1-9-9Z'/>" SVG_CLOSE},
    {"cpu", SVG_OPEN "<rect x='4' y='4' width='16' height='16' rx='2'/><rect x='9' y='9' width='6' height='6'/><path d='M9 1v3M15 1v3M9 20v3M15 20v3M20 9h3M20 14h3M1 9h3M1 14h3'/>" SVG_CLOSE},
    {"memory", SVG_OPEN "<rect x='2' y='7' width='20' height='10' rx='2'/><path d='M6 11v2M10 11v2M14 11v2M18 11v2M6 17v3M18 17v3'/>" SVG_CLOSE},

    /* the settings' sections: plugins (the puzzle), keyboard shortcuts, processes (activity) */
    {"keyboard", SVG_OPEN "<rect x='2' y='6' width='20' height='12' rx='2'/><path d='M6 10h.01M10 10h.01M14 10h.01M18 10h.01M7 14h10'/>" SVG_CLOSE},
    {"file-text", SVG_OPEN "<path d='M15 2H6a2 2 0 0 0-2 2v16a2 2 0 0 0 2 2h12a2 2 0 0 0 2-2V7Z'/><path d='M14 2v4a2 2 0 0 0 2 2h4'/><path d='M8 13h8M8 17h8'/>" SVG_CLOSE},
    {"activity", SVG_OPEN "<path d='M22 12h-4l-3 9L9 3l-3 9H2'/>" SVG_CLOSE},
};

static const IconDef *find_icon(const char *name) {
    for (size_t i = 0; i < sizeof ICONS / sizeof ICONS[0]; i++) {
        if (name && !strcmp(ICONS[i].name, name)) return &ICONS[i];
    }
    for (size_t i = 0; i < sizeof ICONS / sizeof ICONS[0]; i++) {
        if (!strcmp(ICONS[i].name, "puzzle")) return &ICONS[i];
    }
    return &ICONS[0];
}

// The SVG with its currentColor replaced by ICON_COLOR (a new string, freed by the caller).
static char *svg_with_color(const char *svg) {
    const char *key = "currentColor";
    GString *out = g_string_new(NULL);
    const char *p = svg, *hit;
    while ((hit = strstr(p, key)) != NULL) {
        g_string_append_len(out, p, hit - p);
        g_string_append(out, icon_color());
        p = hit + strlen(key);
    }
    g_string_append(out, p);
    return g_string_free(out, FALSE);
}

// The icon as a texture, drawn at twice the size (the screen may be HiDPI). NULL if it cannot be drawn.
static GdkTexture *icon_texture(const char *name, int size) {
    const IconDef *def = find_icon(name);
    char *svg = svg_with_color(def->svg);
    GBytes *bytes = g_bytes_new_take(svg, strlen(svg));
    GInputStream *in = g_memory_input_stream_new_from_bytes(bytes);
    GError *err = NULL;
    GdkPixbuf *pixbuf = gdk_pixbuf_new_from_stream_at_scale(in, size * 2, size * 2, TRUE, NULL, &err);
    g_object_unref(in);
    g_bytes_unref(bytes);
    if (!pixbuf) {
        fprintf(stderr, "icon %s: %s\n", def->name, err ? err->message : "not drawn");
        g_clear_error(&err);
        return NULL;
    }
    GdkTexture *texture = gdk_texture_new_for_pixbuf(pixbuf);
    g_object_unref(pixbuf);
    return texture;
}

GtkWidget *icon_image(const char *name, int size) {
    GdkTexture *texture = icon_texture(name, size);
    GtkWidget *img = texture ? gtk_image_new_from_paintable(GDK_PAINTABLE(texture)) : gtk_image_new();
    if (texture) g_object_unref(texture);
    gtk_image_set_pixel_size(GTK_IMAGE(img), size);
    /* the name and size are kept, so icons_refresh can draw the icon again in the other theme's color */
    g_object_set_data_full(G_OBJECT(img), "icon-name", g_strdup(name), g_free);
    g_object_set_data(G_OBJECT(img), "icon-size", GINT_TO_POINTER(size));
    return img;
}

void icon_set(GtkWidget *image, const char *name, int size) {
    GdkTexture *texture = icon_texture(name, size);
    if (texture) {
        gtk_image_set_from_paintable(GTK_IMAGE(image), GDK_PAINTABLE(texture));
        g_object_unref(texture);
    }
    gtk_image_set_pixel_size(GTK_IMAGE(image), size);
}

/* Draws again every icon under this widget (its children, the popovers too) in the theme's color. */
void icons_refresh(GtkWidget *root) {
    for (GtkWidget *child = gtk_widget_get_first_child(root); child; child = gtk_widget_get_next_sibling(child)) {
        icons_refresh(child);
    }
    const char *name = g_object_get_data(G_OBJECT(root), "icon-name");
    if (GTK_IS_IMAGE(root) && name) icon_set(root, name, GPOINTER_TO_INT(g_object_get_data(G_OBJECT(root), "icon-size")));
}
