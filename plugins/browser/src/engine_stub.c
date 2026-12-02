/*
 * Placeholder page engine, linked while no src/engine_cef*.cc exists. It lets plugin.c build and load without
 * Chromium: engine_init succeeds, views are empty drawing areas that never load anything, queries answer
 * "nothing", and done callbacks report failure.
 */
#include <stdlib.h>
#include "engine.h"

struct EngineView {
  GtkWidget *widget;
};

int engine_init(const char *runtime_dir, const char *data_dir) {
  (void)runtime_dir; (void)data_dir;
  return 0;
}
void engine_pump(void) {}
void engine_shutdown(void) {}

void engine_set_nav_filter(EngineNavFilter fn, void *user) { (void)fn; (void)user; }
void engine_set_page_provider(EnginePageProvider fn, void *user) { (void)fn; (void)user; }
void engine_set_block_filter(EngineBlockFilter fn, void *user) { (void)fn; (void)user; }
void engine_set_download_dir(const char *dir) { (void)dir; }
void engine_download_cancel(guint64 id) { (void)id; }

void engine_permission_answer(guint64 request_id, gboolean allow) { (void)request_id; (void)allow; }
void engine_allow_certificate(const char *host) { (void)host; }

EngineView *engine_view_new(const EngineEvents *events, gboolean priv, const char *url) {
  (void)events; (void)priv; (void)url;
  EngineView *v = calloc(1, sizeof *v);
  if (v) v->widget = gtk_drawing_area_new();
  return v;
}
GtkWidget *engine_view_widget(EngineView *v) { return v ? v->widget : NULL; }
void engine_view_destroy(EngineView *v) { free(v); }

void engine_view_load(EngineView *v, const char *url) { (void)v; (void)url; }
void engine_view_back(EngineView *v) { (void)v; }
void engine_view_forward(EngineView *v) { (void)v; }
void engine_view_reload(EngineView *v) { (void)v; }
void engine_view_reload_ignore_cache(EngineView *v) { (void)v; }
void engine_view_stop(EngineView *v) { (void)v; }
gboolean engine_view_can_back(EngineView *v) { (void)v; return FALSE; }
gboolean engine_view_can_forward(EngineView *v) { (void)v; return FALSE; }
const char *engine_view_uri(EngineView *v) { (void)v; return ""; }
const char *engine_view_title(EngineView *v) { (void)v; return ""; }
gboolean engine_view_loading(EngineView *v) { (void)v; return FALSE; }

double engine_view_zoom(EngineView *v) { (void)v; return 1.0; }
void engine_view_set_zoom(EngineView *v, double level) { (void)v; (void)level; }

void engine_view_find(EngineView *v, const char *text, gboolean forward) { (void)v; (void)text; (void)forward; }
void engine_view_find_stop(EngineView *v) { (void)v; }

void engine_view_set_js(EngineView *v, gboolean enabled) { (void)v; (void)enabled; }
void engine_view_set_css(EngineView *v, const char *css) { (void)v; (void)css; }

void engine_view_eval(EngineView *v, const char *script,
                      void (*done)(void *user, const char *result, const char *error), void *user) {
  (void)v; (void)script;
  if (done) done(user, NULL, "no page engine in this build");
}
void engine_view_screenshot(EngineView *v, const char *png_path, void (*done)(void *user, gboolean ok), void *user) {
  (void)v; (void)png_path;
  if (done) done(user, FALSE);
}
void engine_fetch(const char *url, void (*done)(void *user, const char *data, gsize len), void *user) {
  (void)url;
  if (done) done(user, NULL, 0);
}
void engine_view_print_pdf(EngineView *v, const char *pdf_path, void (*done)(void *user, gboolean ok), void *user) {
  (void)v; (void)pdf_path;
  if (done) done(user, FALSE);
}
void engine_view_set_dark(EngineView *v, int mode) { (void)v; (void)mode; }
int engine_view_dark(EngineView *v) { (void)v; return 0; }
void engine_view_focus(EngineView *v) { (void)v; }
void engine_dialog_answer(guint64 request_id, gboolean ok, const char *text) { (void)request_id; (void)ok; (void)text; }
void engine_file_answer(guint64 request_id, const char *const *paths) { (void)request_id; (void)paths; }
void engine_view_edit(EngineView *v, EngineEdit cmd) { (void)v; (void)cmd; }
void engine_view_devtools(EngineView *v, double x, double y) { (void)v; (void)x; (void)y; }
void engine_view_download(EngineView *v, const char *url) { (void)v; (void)url; }
void engine_view_exit_fullscreen(EngineView *v) { (void)v; }
void engine_view_click(EngineView *v, double x, double y, int button) { (void)v; (void)x; (void)y; (void)button; }
void engine_view_set_hidden(EngineView *v, gboolean hidden) { (void)v; (void)hidden; }
void engine_set_dark(gboolean dark) { (void)dark; }
