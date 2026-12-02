#ifndef VB_BROWSER_INTERNAL_H
#define VB_BROWSER_INTERNAL_H

/* Shared by the browser plugin's sources. Every function and variable here has hidden visibility, so none of
 * them is exported from libvibe-browser.so (the app loads it into its own process). */
#define VB_HIDDEN __attribute__((visibility("hidden")))
#define VB_UNUSED __attribute__((unused))

#define _GNU_SOURCE
#include <dlfcn.h>
#include <gtk/gtk.h>
#include <gio/gio.h>
#include <glib/gstdio.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <cairo.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "blocker.h"
#include "engine.h"
#include "store.h"
#include "vibe_plugin.h"
#define MAX_CLOSED 20
#define BG_KEEP 8

VB_HIDDEN extern const vibe_host *host ;
VB_HIDDEN void *app_overlay(void);
VB_HIDDEN void app_eval(const char *script);
const char *browser_data_dir(void);
typedef struct Tab {
  char *name;                       /* the stack child name */
  EngineView *view;
  EngineEvents events;              /* the callbacks of this view; user is the Tab */
  gboolean priv;
  /* The site state last applied to the view (see tab_apply_site): the host and its switches. */
  gboolean site_known, site_ads, site_js, site_domain;
  char *site_host;
  GtkWidget *strip_box;             /* the box in the tab strip: toggle + close */
  GtkWidget *toggle;                /* unused: the tab is strip_box */
  GtkWidget *toggle_label;
  GtkWidget *priv_icon;             /* shield shown for private tabs */
  GtkWidget *icon;                  /* the favicon */
  GtkWidget *tabw;                  /* the tab: overlay of the drawn shape and the content */
  GtkWidget *shape;                 /* drawing area: the tab shape */
  GtkWidget *close_btn;
  GtkWidget *spinner;
  gboolean active, hovered, sep_right, pinned;
  double sel_mix;                   /* 0 = inactive look, 1 = active look; eased by a tick callback */
  guint sel_tick;                   /* the tick callback id while the fade runs, else 0 */
  int drop_edge;                    /* a tab is being dragged over the strip: 1 = marker at this tab's left edge, 2 = right */
  gboolean was_loading;             /* the load state last seen: a progress tick does not change it */
  GtkWidget *menu_pop;              /* the open right-click menu of this tab, or NULL */
  char *tls_uri;                    /* the page that failed TLS, for "Continue anyway" */
  char *tls_host;
  int theme_mode;                   /* the page theme of this tab: 0 follows the app, 1 dark, 2 light (the button in the toolbar) */
  char *source_uri;                 /* a view-source tab: the page it shows (the engine reports that address) */
  gboolean headless;                /* the agent's tab: not in the strip, not in the history, not kept in the session */
  char *pending;                    /* a tab of the last run: the address it loads when it is first shown, else NULL */
} Tab;
VB_HIDDEN extern GPtrArray *tabs ;
VB_HIDDEN extern Tab *cur ;
VB_HIDDEN extern GQueue closed ;
VB_HIDDEN extern gboolean strip_busy ;
VB_HIDDEN extern char *generic_css ;
VB_HIDDEN extern GHashTable *cosmetic_table ;
VB_HIDDEN char *css_for_host(const char *host);
VB_HIDDEN extern gboolean ads_on ;
VB_HIDDEN extern GtkWidget *panel ;
VB_HIDDEN extern GtkWidget *overlay ;
VB_HIDDEN extern GtkWidget *stack ;
VB_HIDDEN extern GtkWidget *strip ;
VB_HIDDEN extern GtkWidget *entry ;
VB_HIDDEN extern GtkWidget *back_btn , *forward_btn , *reload_btn ;
VB_HIDDEN extern GtkWidget *lock_btn , *star_btn ;
VB_HIDDEN extern GtkWidget *shield_pop , *shield_ads , *shield_js , *shield_ignore , *shield_conn ;
VB_HIDDEN extern GtkWidget *progress ;
VB_HIDDEN extern GtkWidget *find_bar , *find_entry , *find_status ;
VB_HIDDEN extern GtkWidget *suggest_pop , *suggest_box ;
VB_HIDDEN extern GtkWidget *downloads_box ;
VB_HIDDEN extern GtkWidget *menu_pop ;
VB_HIDDEN extern GtkWidget *zoom_label ;
VB_HIDDEN extern gboolean bar_typing ;   /* the user is typing in the address bar (not the page) */
VB_HIDDEN extern GtkWidget *tabrow_widget , *strip_scroll ;
static VB_UNUSED const int tab_space = 56; /* the new-tab button and the strip padding */
static VB_UNUSED const int tab_foot = 10, tab_radius = 12, tab_pad = 18;
VB_HIDDEN extern gint host_theme ; /* the app's theme as it told us: 0 not told yet, 1 light, 2 dark */
VB_HIDDEN extern gboolean look_dark ;
VB_HIDDEN void refresh_tab_flags(void);
VB_HIDDEN void relayout_tabs(void);
VB_HIDDEN void tab_redraw_all(void);
VB_HIDDEN void tab_update_loading(Tab *t);
VB_HIDDEN extern GtkWidget *status ;
VB_HIDDEN extern GtkWidget *bm_holder , *bm_probe , *bm_more , *bm_more_box ; /* the bar's frame, its width probe, the ">>" button and its list */
VB_HIDDEN extern GtkWidget *bm_bar ;             /* the bookmarks bar under the toolbar */
VB_HIDDEN extern GtkWidget *toolbar_widget ;     /* the navigation bar */
VB_HIDDEN extern Tab *fullscreen_tab ;           /* the tab whose page is full screen: the bars are hidden meanwhile */
VB_HIDDEN extern gboolean panel_shown ;          /* the panel is on screen: only then does a page paint */
VB_HIDDEN void set_bars_visible(gboolean on);
VB_HIDDEN void refresh_bookmarks_bar(void);
VB_HIDDEN void bm_apply(void);
VB_HIDDEN void session_save(void);
VB_HIDDEN void session_save_soon(void);
VB_HIDDEN void on_tab_context(GtkGestureClick *g, int n, double x, double y, gpointer data);
static VB_UNUSED const int pin_width = 36;             /* a pinned tab: its icon only */
typedef struct { char *name; char *path; gboolean ok; gint64 when; } DoneDl;
VB_HIDDEN extern GPtrArray *done_downloads ;
VB_HIDDEN gboolean uri_is_internal(const char *uri);
VB_HIDDEN char *error_page_url(const char *uri);
VB_HIDDEN gboolean restorable_page(const char *uri);
VB_HIDDEN char *host_of(const char *uri);
VB_HIDDEN void update_placeholder(void);
VB_HIDDEN const char *engine_template(void);
VB_HIDDEN gboolean looks_like_address(const char *t, gboolean *local);
VB_HIDDEN char *to_url(const char *text);
VB_HIDDEN Tab *tab_at(guint i);
VB_HIDDEN Tab *tab_of_view(EngineView *v);
VB_HIDDEN const char *view_uri(EngineView *v);
VB_HIDDEN const char *view_title(EngineView *v);
VB_HIDDEN void set_status(const char *text);
VB_HIDDEN const char *tab_address(Tab *t);
VB_HIDDEN char *title_or_url(Tab *t);
VB_HIDDEN char *plugin_root(void);
VB_HIDDEN extern GMutex block_mu;
VB_HIDDEN gboolean on_block(void *user, const char *url, const char *page_host, int kind);
VB_HIDDEN void tab_apply_site(Tab *t, const char *uri);
VB_HIDDEN void tab_load(Tab *t, const char *uri);
VB_HIDDEN void apply_site_all(void);
VB_HIDDEN char *css_for_host(const char *host);
VB_HIDDEN void load_cosmetic(void);
VB_HIDDEN void blocklist_start(void);
VB_HIDDEN void blocklist_restart(void);
/* plugins_panel.c: the Plugins page and the app commands it uses (host ABI 4). */
VB_HIDDEN char *app_command_json(const char *name, const char *payload);
VB_HIDDEN gboolean adblock_enabled(void);
VB_HIDDEN void plugins_refresh_registry(void);
VB_HIDDEN void plugins_action(const char *act, GHashTable *params);
VB_HIDDEN void page_plugins(GString *o, const char *query);
VB_HIDDEN void append_escaped(GString *out, const char *s);
VB_HIDDEN extern const char *PAGE_STYLE ;
VB_HIDDEN char *day_label(gint64 when);
VB_HIDDEN void day_bounds(gint64 when, gint64 *lo, gint64 *hi);
VB_HIDDEN void append_link_row(GString *o, Item *it, const char *extra);
VB_HIDDEN gboolean tab_valid(Tab *t);
VB_HIDDEN char *thumb_path(const char *host);
typedef struct { Tab *tab; char *uri; char *host; char *png; } ThumbReq;
VB_HIDDEN void thumb_free(ThumbReq *r);
VB_HIDDEN void thumb_done(void *user, gboolean ok);
VB_HIDDEN gboolean thumb_timeout(gpointer data);
VB_HIDDEN void thumb_schedule(Tab *t, const char *uri);
typedef struct { char *host, *url, *title; int n; } Site;
VB_HIDDEN void site_free(gpointer p);
VB_HIDDEN gint site_cmp(gconstpointer a, gconstpointer b);
VB_HIDDEN GPtrArray *most_visited(guint max);
VB_HIDDEN char *thumb_data_uri(const char *host);
VB_HIDDEN char *bg_dir(void);
typedef struct { char *date, *url, *copy; } BgItem;
VB_HIDDEN void bg_item_free(gpointer p);
VB_HIDDEN extern GQueue bg_jobs ;   /* BgItem: pictures still to download */
VB_HIDDEN extern gboolean bg_first ;       /* nothing was cached when this round began: the open New Tab is reloaded at once */
VB_HIDDEN void bg_next(void);
VB_HIDDEN gint name_cmp(gconstpointer a, gconstpointer b);
VB_HIDDEN void bg_img_done(void *user, const char *data, gsize len);
VB_HIDDEN void bg_next(void);
VB_HIDDEN char *json_next(const char **pos, const char *key);
VB_HIDDEN void bg_json_done(void *user, const char *data, gsize len);
VB_HIDDEN gboolean bg_refresh_timeout(gpointer d);
VB_HIDDEN char *bg_data_uri(char **caption);
VB_HIDDEN char *page_html(const char *name, const char *query);
VB_HIDDEN char *error_page_html(const char *query_raw);
VB_HIDDEN char *on_page(void *user, const char *path, const char *query_raw);
typedef struct {
  GtkWidget *row;
  GtkWidget *label;
  GtkWidget *bar;
  GtkWidget *cancel_btn, *open_btn, *folder_btn;
  guint64 id;          /* the engine's download id; the key in downloads */
  char *path;          /* the saved file, once done */
  gboolean cancelled;
} DlRow;
VB_HIDDEN extern GHashTable *downloads ; /* download id -> DlRow, for the rows still shown */
VB_HIDDEN void dl_row_update(DlRow *r, const char *text, double fraction);
VB_HIDDEN DlRow *dl_row_for(guint64 id);
VB_HIDDEN void on_dl_close(GtkButton *b, gpointer data);
VB_HIDDEN void on_dl_cancel(GtkButton *b, gpointer data);
VB_HIDDEN void dl_launch(const char *path, gboolean folder);
VB_HIDDEN void on_dl_open(GtkButton *b, gpointer data);
VB_HIDDEN void on_dl_folder(GtkButton *b, gpointer data);
VB_HIDDEN void on_download_started(void *user, guint64 id, const char *file_name);
VB_HIDDEN void on_download_progress(void *user, guint64 id, gint64 received, gint64 total, const char *path);
VB_HIDDEN void done_dl_free(gpointer p);
VB_HIDDEN void on_download_done(void *user, guint64 id, gboolean ok, const char *path);
VB_HIDDEN char *origin_host(const char *origin);
typedef struct { guint64 id; EnginePermission kind; char *host; char *what; } PermReq;
VB_HIDDEN extern GQueue perm_queue ;
VB_HIDDEN extern PermReq *perm_cur ;
VB_HIDDEN extern GtkWidget *perm_pop , *perm_label , *perm_remember ;
VB_HIDDEN void perm_free(PermReq *r);
VB_HIDDEN char *perm_list(const char *verb, EnginePermission kind);
VB_HIDDEN void perm_show_next(void);
VB_HIDDEN void perm_answer(gboolean allow);
VB_HIDDEN void on_perm_allow(GtkButton *b, gpointer d);
VB_HIDDEN void on_perm_block(GtkButton *b, gpointer d);
VB_HIDDEN void perm_build(void);
VB_HIDDEN void on_notification(void *user, EngineView *v, const char *title, const char *body);
VB_HIDDEN void on_permission(void *user, EngineView *v, EnginePermission kind, const char *origin, guint64 request_id);
VB_HIDDEN void on_permission_cancelled(void *user, EngineView *v, guint64 request_id);
typedef struct { guint64 id; EngineDialogKind kind; } DialogReq;
VB_HIDDEN void on_dialog_answer(GObject *src, GAsyncResult *res, gpointer data);
typedef struct { guint64 id; GtkWidget *win; GtkWidget *entry; gboolean answered; } PromptReq;
VB_HIDDEN void prompt_finish(PromptReq *r, gboolean ok);
VB_HIDDEN void on_prompt_ok(GtkButton *b, gpointer d);
VB_HIDDEN void on_prompt_entry(GtkEntry *e, gpointer d);
VB_HIDDEN void on_prompt_cancel(GtkButton *b, gpointer d);
VB_HIDDEN gboolean on_prompt_close(GtkWindow *w, gpointer d);
VB_HIDDEN void on_prompt_destroy(GtkWidget *w, gpointer d);
VB_HIDDEN void show_prompt(const char *title, const char *message, const char *def, guint64 id);
VB_HIDDEN void on_js_dialog(void *user, EngineView *v, EngineDialogKind kind, const char *origin, const char *message,
                         const char *def, guint64 id);
typedef struct { guint64 id; EngineFileMode mode; } FileReq;
VB_HIDDEN void on_file_chosen(GObject *src, GAsyncResult *res, gpointer data);
VB_HIDDEN void on_file_dialog(void *user, EngineView *v, EngineFileMode mode, const char *title, const char *def,
                           const char *const *exts, guint64 id);
enum { CTX_BACK = 1, CTX_FORWARD, CTX_RELOAD, CTX_OPEN_LINK, CTX_COPY_LINK, CTX_SAVE_LINK, CTX_OPEN_IMAGE,
       CTX_COPY_IMAGE, CTX_SAVE_IMAGE, CTX_CUT, CTX_COPY, CTX_PASTE, CTX_SELECT_ALL, CTX_SEARCH, CTX_SOURCE, CTX_INSPECT };
typedef struct { EngineView *view; gboolean priv; double x, y; char *page_uri; } CtxState; /* freed with the popover */
VB_HIDDEN void ctx_state_free(gpointer p);
VB_HIDDEN void open_view_source(const char *uri, gboolean priv);
VB_HIDDEN void on_ctx_item(GtkButton *b, gpointer d);
VB_HIDDEN void ctx_item(GtkWidget *box, CtxState *c, const char *label, int act, const char *str, gboolean enabled);
VB_HIDDEN void ctx_sep(GtkWidget *box);
VB_HIDDEN gboolean ctx_unparent_idle(gpointer data);
VB_HIDDEN void on_ctx_closed(GtkPopover *p, gpointer d);
VB_HIDDEN void on_context_menu(void *user, EngineView *v, const EngineContext *ctx);
VB_HIDDEN void set_bars_visible(gboolean on);
VB_HIDDEN void on_fullscreen_changed(void *user, EngineView *v, gboolean on);
VB_HIDDEN void tab_refresh_strip(Tab *t);
VB_HIDDEN void tab_select(Tab *t);
VB_HIDDEN void sync_toolbar(void);
VB_HIDDEN void decorate_entry(void);
VB_HIDDEN void zoom_indicator(void);
VB_HIDDEN void theme_btn_update(void);
VB_HIDDEN void on_tab_pressed(GtkGestureClick *g, int n, double x, double y, gpointer data);
VB_HIDDEN void tab_close(Tab *t);
VB_HIDDEN gboolean on_tab_key(GtkEventControllerKey *c, guint keyval, guint code, GdkModifierType st, gpointer data);
VB_HIDDEN void on_tab_close(GtkButton *b, gpointer data);
VB_HIDDEN gboolean close_tab_idle(gpointer data);
VB_HIDDEN void on_tab_middle(GtkGestureClick *g, int n, double x, double y, gpointer data);
VB_HIDDEN void on_load_changed(void *user, EngineView *v, gboolean loading, double fraction);
VB_HIDDEN void on_address_changed(void *user, EngineView *v, const char *uri);
VB_HIDDEN void on_title_changed(void *user, EngineView *v, const char *title);
VB_HIDDEN void on_favicon(void *user, EngineView *v, GdkTexture *tex);
VB_HIDDEN void on_find_result(void *user, EngineView *v, int matches, int active);
VB_HIDDEN void on_tls_error(void *user, EngineView *v, const char *uri, const char *host, const char *error);
VB_HIDDEN void on_link_hover(void *user, EngineView *v, const char *uri);
VB_HIDDEN gboolean on_nav(void *user, EngineView *v, const char *uri, gboolean user_gesture, gboolean main_frame);
VB_HIDDEN void set_hex_a(cairo_t *cr, const char *hex, double a);
VB_HIDDEN void set_hex(cairo_t *cr, const char *hex);
VB_HIDDEN const char *tab_color(const char *light, const char *dark);
VB_HIDDEN gboolean tab_fade_step(GtkWidget *widget, GdkFrameClock *clock, gpointer data);
VB_HIDDEN void tab_start_fade(Tab *t);
VB_HIDDEN void draw_tab(GtkDrawingArea *area, cairo_t *cr, int w, int h, gpointer data);
VB_HIDDEN void tab_redraw_all(void);
VB_HIDDEN void refresh_tab_flags(void);
VB_HIDDEN void relayout_tabs(void);
VB_HIDDEN void on_tab_enter(GtkEventControllerMotion *m, double x, double y, gpointer data);
VB_HIDDEN void on_tab_leave(GtkEventControllerMotion *m, gpointer data);
VB_HIDDEN void tab_update_loading(Tab *t);
VB_HIDDEN GdkContentProvider *tab_drag_prepare(GtkDragSource *src, double x, double y, gpointer data);
VB_HIDDEN gboolean tab_valid(Tab *t);
VB_HIDDEN void tab_move(Tab *t, guint to);
VB_HIDDEN guint strip_target_at(double x, double y);
VB_HIDDEN void drop_marker_clear(void);
VB_HIDDEN GdkDragAction on_strip_motion(GtkDropTarget *dt, double x, double y, gpointer data);
VB_HIDDEN void on_strip_leave(GtkDropTarget *dt, gpointer data);
VB_HIDDEN void tab_drag_begin(GtkDragSource *src, GdkDrag *drag, gpointer data);
VB_HIDDEN gboolean on_strip_drop(GtkDropTarget *dt, const GValue *value, double x, double y, gpointer data);
VB_HIDDEN gboolean popup_note_clear(gpointer data);
VB_HIDDEN void on_new_view(void *user, EngineView *v, const char *uri, gboolean user_gesture);
VB_HIDDEN Tab *tab_create(gboolean priv);
VB_HIDDEN void tab_attach(Tab *t);
VB_HIDDEN Tab *tab_new(const char *uri, gboolean priv, gboolean select);
VB_HIDDEN Tab *tab_restore(const char *uri);
VB_HIDDEN extern Tab *agent ;
VB_HIDDEN Tab *agent_tab(void);
VB_HIDDEN void tab_close(Tab *t);
VB_HIDDEN Tab *current(void);
VB_HIDDEN extern GtkWidget *theme_btn ; /* in the toolbar: the theme of the current tab's pages, a click switches it */
VB_HIDDEN void theme_btn_update(void);
VB_HIDDEN void on_theme_tab(GtkButton *b, gpointer d);
VB_HIDDEN void sync_toolbar(void);
VB_HIDDEN void on_back(GtkButton *b, gpointer d);
VB_HIDDEN void on_forward(GtkButton *b, gpointer d);
VB_HIDDEN void on_reload(GtkButton *b, gpointer d);
VB_HIDDEN void on_entry_pressed(GtkGestureClick *g, int n, double x, double y, gpointer d);
VB_HIDDEN extern GPtrArray *suggest_rows ; /* the rows of the dropdown, in order */
VB_HIDDEN extern int suggest_sel ;           /* the row the arrow keys chose, -1 for none */
VB_HIDDEN void suggest_set_sel(int i);
VB_HIDDEN void open_from_bar(const char *url);
VB_HIDDEN extern gboolean entry_focused ;
VB_HIDDEN void decorate_entry(void);
VB_HIDDEN void on_entry_bar_entered(GtkEventControllerFocus *f, gpointer d);
VB_HIDDEN void on_entry_bar_left(GtkEventControllerFocus *f, gpointer d);
VB_HIDDEN void on_entry_activate(GtkEntry *e, gpointer d);
VB_HIDDEN void suggest_pick(GtkButton *b, gpointer d);
VB_HIDDEN gboolean on_entry_key(GtkEventControllerKey *c, guint keyval, guint keycode, GdkModifierType state, gpointer d);
VB_HIDDEN void markup_match(GString *out, const char *text, const char *needle);
VB_HIDDEN GtkWidget *suggest_row_ex(const char *icon, const char *title_text, const char *sub, const char *target, const char *typed);
VB_HIDDEN GtkWidget *suggest_row(Item *it, gboolean bookmark, const char *typed);
VB_HIDDEN char *plain_address(const char *u);
VB_HIDDEN extern GtkWidget *omni_widget ; /* the rounded address bar: the dropdown is as wide as it is */
VB_HIDDEN extern gboolean completing ;   /* the bar's text is being set by the inline completion */
VB_HIDDEN extern int typed_len ;             /* the length of the text at the last change: completion only when it grows */
VB_HIDDEN void suggest_place(void);
typedef struct { char *typed, *full; } CompleteReq;
VB_HIDDEN gboolean complete_idle(gpointer data);
VB_HIDDEN void on_entry_changed(GtkEditable *e, gpointer d);
VB_HIDDEN void on_star(GtkButton *b, gpointer d);
VB_HIDDEN void on_shield_ads(GtkCheckButton *c, gpointer d);
VB_HIDDEN void on_shield_js(GtkCheckButton *c, gpointer d);
VB_HIDDEN void find_show(gboolean on);
VB_HIDDEN void on_find_changed(GtkEditable *e, gpointer d);
VB_HIDDEN void find_step(gboolean forward);
VB_HIDDEN gboolean on_find_key(GtkEventControllerKey *c, guint keyval, guint code, GdkModifierType st, gpointer d);
VB_HIDDEN void on_find_next(GtkButton *b, gpointer d);
VB_HIDDEN void on_find_prev(GtkButton *b, gpointer d);
VB_HIDDEN void on_find_close(GtkButton *b, gpointer d);
VB_HIDDEN extern GtkWidget *zoom_ind ; /* in the address bar: shown while the page is not at 100% */
VB_HIDDEN void zoom_indicator(void);
VB_HIDDEN double zoom_view(EngineView *v, double delta);
VB_HIDDEN void zoom(double delta);
VB_HIDDEN void open_internal(const char *page);
VB_HIDDEN gboolean on_tab_key(GtkEventControllerKey *c, guint keyval, guint code, GdkModifierType st, gpointer data);
VB_HIDDEN char *downloads_dir(void);
typedef struct { guint64 id; char *path; } PrintReq;
VB_HIDDEN extern guint64 next_print_id ;
VB_HIDDEN void print_done(void *user, gboolean ok);
VB_HIDDEN void print_page(Tab *t);
VB_HIDDEN void select_tab_at(guint i);
VB_HIDDEN void next_tab(int step);
VB_HIDDEN void reopen_closed(void);
VB_HIDDEN void pass_to_app(guint keyval, GdkModifierType state);
VB_HIDDEN gboolean is_app_key(guint keyval, GdkModifierType state);
VB_HIDDEN void on_focus_enter(GtkEventControllerFocus *f, gpointer data);
VB_HIDDEN guint latin_key(guint keyval, guint keycode);
VB_HIDDEN gboolean on_key(GtkEventControllerKey *c, guint keyval, guint keycode, GdkModifierType state, gpointer d);
VB_HIDDEN extern const char *LIGHT_COLORS ;
VB_HIDDEN extern const char *DARK_COLORS ;
VB_HIDDEN extern const char *LOOK_RULES ;
VB_HIDDEN extern GtkCssProvider *look_provider ;
VB_HIDDEN extern GSettings *scheme_settings ;
VB_HIDDEN gboolean system_prefers_dark(void);
VB_HIDDEN void apply_look(void);
VB_HIDDEN void on_scheme_changed(GSettings *s, const char *key, gpointer data);
VB_HIDDEN extern int strip_width ;
VB_HIDDEN void draw_spacer(GtkDrawingArea *area, cairo_t *cr, int width, int height, gpointer data);
VB_HIDDEN GtkWidget *icon_button(const char *icon, const char *tip, GCallback cb, gpointer data);
VB_HIDDEN void on_plus(GtkButton *b, gpointer d);
enum { ACT_NEWTAB = 1, ACT_PRIVATE, ACT_HISTORY, ACT_BOOKMARKS, ACT_SETTINGS, ACT_FIND, ACT_REOPEN, ACT_DOWNLOADS, ACT_PRINT, ACT_PLUGINS };
VB_HIDDEN void menu_act(GtkButton *b, gpointer d);
VB_HIDDEN GtkWidget *menu_item(const char *label, const char *accel, const char *icon, int act);
VB_HIDDEN void on_zoom_in(GtkButton *b, gpointer d);
VB_HIDDEN void on_zoom_out(GtkButton *b, gpointer d);
VB_HIDDEN void on_zoom_reset(GtkButton *b, gpointer d);
VB_HIDDEN GtkWidget *zoom_row(void);
VB_HIDDEN void on_menu_show(GtkPopover *p, gpointer d);
VB_HIDDEN GtkWidget *menu_sep(void);
VB_HIDDEN GtkWidget *dots_icon(void);
VB_HIDDEN void tab_place(Tab *t, guint at);
VB_HIDDEN void tab_set_pinned(Tab *t, gboolean on);
VB_HIDDEN void on_tab_menu_pin(GtkButton *b, gpointer data);
VB_HIDDEN void on_tab_menu_close(GtkButton *b, gpointer data);
VB_HIDDEN void on_tab_menu_closed(GtkPopover *p, gpointer data);
VB_HIDDEN void on_tab_context(GtkGestureClick *g, int n, double x, double y, gpointer data);
VB_HIDDEN void on_bm_open(GtkButton *b, gpointer data);
VB_HIDDEN void bm_apply(void);
VB_HIDDEN gboolean bm_remove_idle(gpointer data);
VB_HIDDEN void bm_menu_act(GtkButton *b, gpointer d);
VB_HIDDEN void on_bm_popover_closed(GtkPopover *p, gpointer d);
VB_HIDDEN void on_bm_right(GtkGestureClick *g, int n, double x, double y, gpointer url);
VB_HIDDEN GdkContentProvider *bm_drag_prepare(GtkDragSource *src, double x, double y, gpointer data);
VB_HIDDEN void refresh_bookmarks_bar(void);
VB_HIDDEN void bm_layout(int width);
VB_HIDDEN void on_bm_probe_resize(GtkDrawingArea *a, int w, int h, gpointer d);
VB_HIDDEN gboolean on_bm_drop(GtkDropTarget *dt, const GValue *value, double x, double y, gpointer d);
VB_HIDDEN void refresh_bookmarks_bar(void);
VB_HIDDEN extern gboolean restoring ;
VB_HIDDEN extern char *session_last ;
VB_HIDDEN extern guint session_timer ;
VB_HIDDEN gboolean session_timer_fire(gpointer data);
VB_HIDDEN void session_save_soon(void);
VB_HIDDEN void session_save(void);
VB_HIDDEN void session_restore(void);
VB_HIDDEN void on_strip_click(GtkGestureClick *g, int n, double x, double y, gpointer data);
VB_HIDDEN GtkWidget *build_ui(void);
VB_HIDDEN extern GSocketService *control ;
VB_HIDDEN extern char *control_path ;
typedef struct {
  GSocketConnection *conn;
  GDataInputStream *in;
} Client;
VB_HIDDEN void client_free(Client *c);
VB_HIDDEN void reply(Client *c, const char *status_word, const char *payload);
VB_HIDDEN void reply_err(Client *c, const char *message);
VB_HIDDEN void on_js_done(void *user, const char *result, const char *error);
VB_HIDDEN void on_snapshot_done(void *user, gboolean ok);
VB_HIDDEN void cmd_state(Client *c, Tab *target, EngineView *v, const char *arg);
VB_HIDDEN void cmd_navigate(Client *c, Tab *target, EngineView *v, const char *arg);
VB_HIDDEN void cmd_back(Client *c, Tab *target, EngineView *v, const char *arg);
VB_HIDDEN void cmd_forward(Client *c, Tab *target, EngineView *v, const char *arg);
VB_HIDDEN void cmd_reload(Client *c, Tab *target, EngineView *v, const char *arg);
VB_HIDDEN void cmd_stop(Client *c, Tab *target, EngineView *v, const char *arg);
VB_HIDDEN void cmd_text(Client *c, Tab *target, EngineView *v, const char *arg);
VB_HIDDEN void cmd_eval(Client *c, Tab *target, EngineView *v, const char *arg);
VB_HIDDEN void cmd_screenshot(Client *c, Tab *target, EngineView *v, const char *arg);
VB_HIDDEN void cmd_tabs(Client *c, Tab *target, EngineView *v, const char *arg);
VB_HIDDEN void cmd_newtab(Client *c, Tab *target, EngineView *v, const char *arg);
VB_HIDDEN void cmd_site(Client *c, Tab *target, EngineView *v, const char *arg);
VB_HIDDEN void cmd_move(Client *c, Tab *target, EngineView *v, const char *arg);
VB_HIDDEN void cmd_privatetab(Client *c, Tab *target, EngineView *v, const char *arg);
VB_HIDDEN void cmd_closetab(Client *c, Tab *target, EngineView *v, const char *arg);
VB_HIDDEN void cmd_select(Client *c, Tab *target, EngineView *v, const char *arg);
VB_HIDDEN void cmd_zoom(Client *c, Tab *target, EngineView *v, const char *arg);
VB_HIDDEN void cmd_find(Client *c, Tab *target, EngineView *v, const char *arg);
VB_HIDDEN void cmd_click(Client *c, Tab *target, EngineView *v, const char *arg);
VB_HIDDEN void cmd_theme(Client *c, Tab *target, EngineView *v, const char *arg);
VB_HIDDEN void cmd_type(Client *c, Tab *target, EngineView *v, const char *arg);
VB_HIDDEN void cmd_devtools(Client *c, Tab *target, EngineView *v, const char *arg);
VB_HIDDEN void cmd_print(Client *c, Tab *target, EngineView *v, const char *arg);
VB_HIDDEN void cmd_viewsource(Client *c, Tab *target, EngineView *v, const char *arg);
VB_HIDDEN void cmd_bookmark(Client *c, Tab *target, EngineView *v, const char *arg);
VB_HIDDEN void cmd_history(Client *c, Tab *target, EngineView *v, const char *arg);
typedef void (*CommandFn)(Client *c, Tab *target, EngineView *v, const char *arg);
VB_HIDDEN void run_command(Client *c, const char *cmd, const char *arg);
VB_HIDDEN void on_line(GObject *src, GAsyncResult *res, gpointer data);
VB_HIDDEN gboolean on_incoming(GSocketService *service, GSocketConnection *conn, GObject *source, gpointer data);
VB_HIDDEN void start_control(void);
int vibe_plugin_open_url(const char *url);
int vibe_plugin_init(const vibe_host *h);
VB_HIDDEN gboolean theme_idle(gpointer data);
void vibe_plugin_set_theme(int dark);
VB_HIDDEN char *downloads_dir(void);
int vibe_panel_open(char **argv);
void vibe_panel_frame(double x, double y, double w, double h, int visible);

#endif
