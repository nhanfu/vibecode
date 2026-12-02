#define _GNU_SOURCE // dladdr (Dl_info) and realpath are GNU/POSIX names
// The app's native terminal pane: a GTK widget on the app window's overlay, above the page. It draws the screen
// that termcore.zig keeps (libghostty-vt on a PTY) and sends keys and wheel input back to it. The keys the app
// itself uses (F11, Ctrl+Shift+arrows and R) are passed to the page, since the terminal has the focus.

#include <gtk/gtk.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <glib-unix.h>
#include <pango/pangocairo.h>
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "vibe_plugin.h"
#include <math.h>

// The app's table (vibe_plugin.h): the overlay the panel sits on, and running script in the page.
static const vibe_host *host = NULL;
static void *app_overlay(void) { return host ? host->app_overlay() : NULL; }
static void app_eval(const char *script) { if (host) host->app_eval(script); }

// Provided by termcore.zig.
typedef struct {
  uint32_t cp;
  uint8_t fg[3], bg[3];
  uint8_t flags; // 1 bold, 2 italic, 4 underline, 8 inverse, 16 strikethrough, 32 faint
  uint8_t wide;  // 0 narrow, 1 wide, 2 spacer tail
} TcCell;

typedef struct {
  uint16_t cols, rows;
  TcCell *cells;
  uint8_t fg[3], bg[3];
  uint8_t cursor_visible;
  uint16_t cursor_x, cursor_y;
} TcFrame;

int tc_start(uint16_t cols, uint16_t rows, char **argv);
int tc_fd(void);
int tc_pump(void);
int tc_exited(void);
void tc_write(const uint8_t *data, size_t len);
void tc_resize(uint16_t cols, uint16_t rows);
void tc_scroll(int32_t delta);
int tc_mouse_tracking(void);
void tc_paste(char *text, size_t len);
void tc_snapshot(TcFrame *out);

// Kitty graphics (termcore.zig): the placements on screen, and the pixels of one stored image.
typedef struct {
  uint32_t image_id;
  int32_t col, row, z;
  uint32_t px_w, px_h;
  uint32_t src_x, src_y, src_w, src_h;
} KittyPlacement;

typedef struct {
  uint32_t width, height, format; // format: libghostty's (0 RGB, 1 RGBA, 3 gray+alpha, 4 gray)
  const uint8_t *data;
  size_t data_len;
  uint64_t generation;
} KittyImage;

void tc_set_cell_px(uint32_t w, uint32_t h);
void tc_mouse(int action, int button, uint16_t mods, int any_held, float x, float y, uint32_t width, uint32_t height);
void tc_set_herdr_config(const char *path);
uint64_t tc_kitty_generation(void);
// Keys to the program, encoded by libghostty (termcore.zig): 1 when bytes went out.
int tc_key(uint32_t evdev, int action, uint16_t mods, uint16_t consumed, const char *utf8, size_t utf8_len, uint32_t unshifted);

// The keys the terminal has down, by hardware keycode: a press of a key that is already down is a repeat, and its
// release clears it. Cleared when the panel loses focus, so no key stays down there.
static unsigned char key_down[256];

uint32_t tc_kitty_placements(KittyPlacement *out, uint32_t cap, uint32_t *all);
int tc_kitty_image(uint32_t id, KittyImage *out);

// PNG decoding for kitty graphics: gdk-pixbuf here, RGBA8 out (malloc'd).
uint8_t *vibe_png_decode(const uint8_t *data, size_t len, uint32_t *width, uint32_t *height);
void vibe_png_free(void *pixels);

int vibe_plugin_init(const vibe_host *h) {
  if (!h || h->abi != VIBE_NATIVE_ABI) return -1;
  host = h;
  return 0;
}

static GtkWidget *area = NULL;
static GtkWidget *overlay = NULL;
// one text context for measuring and drawing: its font options are set here (grayscale antialiasing, slight
// hinting), as Ghostty's own text rendering uses, instead of whatever the cairo surface defaults to
static PangoContext *text_ctx = NULL;
static char **child_argv = NULL; // the command, copied; NULL-terminated
static PangoFontDescription *fonts[4]; // regular, bold, italic, bold italic
static double cell_w = 10, cell_h = 20;
static double wheel_acc = 0;
static double ptr_x = 0, ptr_y = 0;
static GtkIMContext *im = NULL;
static char preedit[256] = ""; // the text being composed (input method), drawn at the cursor
static int started = 0; // the child was asked to start
static int running = 0; // the terminal exists (the child started), so frames can be drawn
static int exited = 0;

static void measure_cells(void) {
  PangoContext *ctx = text_ctx;
  PangoLayout *l = pango_layout_new(ctx);
  pango_layout_set_font_description(l, fonts[0]);
  pango_layout_set_text(l, "M", -1);
  gint w = 0, h = 0;
  pango_layout_get_size(l, &w, &h);
  // whole pixels for the cells, as Ghostty does: a fractional cell (9.6 px) makes runs of text that start in
  // different places land on different columns when a selection splits them. Glyphs are placed on whole pixels too.
  cell_w = round((double)w / PANGO_SCALE);
  cell_h = ceil((double)h / PANGO_SCALE);
  g_object_unref(l);
}

static void make_text_context(void) {
  text_ctx = pango_font_map_create_context(pango_cairo_font_map_get_default());
  cairo_font_options_t *options = cairo_font_options_create();
  cairo_font_options_set_antialias(options, CAIRO_ANTIALIAS_GRAY);
  cairo_font_options_set_hint_style(options, CAIRO_HINT_STYLE_SLIGHT);
  cairo_font_options_set_hint_metrics(options, CAIRO_HINT_METRICS_OFF);
  pango_cairo_context_set_font_options(text_ctx, options);
  cairo_font_options_destroy(options);
}

static void set_color(cairo_t *cr, const uint8_t c[3], double alpha) {
  cairo_set_source_rgba(cr, c[0] / 255.0, c[1] / 255.0, c[2] / 255.0, alpha);
}

static gboolean same_style(const TcCell *a, const TcCell *b) {
  return a->fg[0] == b->fg[0] && a->fg[1] == b->fg[1] && a->fg[2] == b->fg[2] &&
         a->bg[0] == b->bg[0] && a->bg[1] == b->bg[1] && a->bg[2] == b->bg[2] &&
         a->flags == b->flags;
}

static void cell_colors(const TcCell *c, uint8_t fg[3], uint8_t bg[3]) {
  if (c->flags & 8) {
    memcpy(fg, c->bg, 3);
    memcpy(bg, c->fg, 3);
  } else {
    memcpy(fg, c->fg, 3);
    memcpy(bg, c->bg, 3);
  }
}

static gboolean on_pty(gint fd, GIOCondition cond, gpointer data);

/* ---- input method (IME): Vietnamese typing and other composed input ---- */

// text that is final (a composed word, or a plain key the input method passes on): it goes to the program
static void on_commit(GtkIMContext *c, const char *text, gpointer data) {
  (void)c;
  (void)data;
  if (text && *text) tc_write((const uint8_t *)text, strlen(text));
}

static void on_preedit_changed(GtkIMContext *c, gpointer data) {
  (void)data;
  char *text = NULL;
  PangoAttrList *attrs = NULL;
  gtk_im_context_get_preedit_string(c, &text, &attrs, NULL);
  snprintf(preedit, sizeof preedit, "%s", text ? text : "");
  g_free(text);
  if (attrs) pango_attr_list_unref(attrs);
  if (area) gtk_widget_queue_draw(area);
}

static void on_preedit_end(GtkIMContext *c, gpointer data) {
  (void)c;
  (void)data;
  preedit[0] = 0;
  if (area) gtk_widget_queue_draw(area);
}

static void on_focus_enter(GtkEventControllerFocus *f, gpointer data) {
  (void)f;
  (void)data;
  if (im) gtk_im_context_focus_in(im);
  app_eval("window.__vibeFocusPanel&&window.__vibeFocusPanel('plugin:ghostty')");
}

static void on_focus_leave(GtkEventControllerFocus *f, gpointer data) {
  (void)f;
  (void)data;
  if (im) gtk_im_context_focus_out(im);
  memset(key_down, 0, sizeof key_down); /* no key stays down while the panel is not focused */
}

// Box-drawing lines (U+2500..U+253C, light weight) are drawn as geometry, not from the font, as Ghostty does:
// each line runs from the cell's middle to its edges, so neighbouring cells join into one unbroken line.
// Returns 0 for any other character.
// Arms of a double-line character (U+2550..U+256C), as {left, right, up, down}; 0 none, 1 light, 2 double.
static const uint8_t double_arms[29][4] = {
  {2, 2, 0, 0}, {0, 0, 2, 2}, {0, 2, 0, 1}, {0, 1, 0, 2}, {0, 2, 0, 2}, // ═ ║ ╒ ╓ ╔
  {2, 0, 0, 1}, {1, 0, 0, 2}, {2, 0, 0, 2}, {0, 2, 1, 0}, {0, 1, 2, 0}, // ╕ ╖ ╗ ╘ ╙
  {0, 2, 2, 0}, {2, 0, 1, 0}, {1, 0, 2, 0}, {2, 0, 2, 0},               // ╚ ╛ ╜ ╝
  {0, 2, 1, 1}, {0, 1, 2, 2}, {0, 2, 2, 2}, {2, 0, 1, 1}, {1, 0, 2, 2}, // ╞ ╟ ╠ ╡ ╢
  {2, 0, 2, 2}, {2, 2, 0, 1}, {1, 1, 0, 2}, {2, 2, 0, 2}, {2, 2, 1, 0}, // ╣ ╤ ╥ ╦ ╧
  {1, 1, 2, 0}, {2, 2, 2, 0}, {2, 2, 1, 1}, {1, 1, 2, 2}, {2, 2, 2, 2}, // ╨ ╩ ╪ ╫ ╬
};

// The characters draw_box draws: light lines (U+2500..U+253C but not the heavy U+2503), double lines,
// rounded corners and the half lines.
static int box_geometry(uint32_t cp) {
  if (cp >= 0x2500 && cp <= 0x253C) return cp != 0x2503;
  return (cp >= 0x2550 && cp <= 0x2570) || (cp >= 0x2574 && cp <= 0x2577);
}

// Draws a box-drawing character as geometry. Arms run from the cell's edge to its middle, so neighbouring cells join.
// Returns 0 for characters it does not draw.
static int draw_box(cairo_t *cr, uint32_t cp, double x, double y, double w, double h) {
  int L = 0, R = 0, U = 0, D = 0;
  int arc = 0; // 1 ╭ (right, down), 2 ╮ (left, down), 3 ╰ (right, up), 4 ╯ (left, up)
  if (cp >= 0x2550 && cp <= 0x256C) {
    const uint8_t *a = double_arms[cp - 0x2550];
    L = a[0]; R = a[1]; U = a[2]; D = a[3];
  } else if (cp >= 0x256D && cp <= 0x2570) {
    arc = (int)(cp - 0x256C);
  } else {
    switch (cp) {
      case 0x2500: L = R = 1; break;               // ─
      case 0x2502: U = D = 1; break;               // │
      case 0x250C: R = D = 1; break;               // ┌
      case 0x2510: L = D = 1; break;               // ┐
      case 0x2514: R = U = 1; break;               // └
      case 0x2518: L = U = 1; break;               // ┘
      case 0x251C: U = D = R = 1; break;           // ├
      case 0x2524: U = D = L = 1; break;           // ┤
      case 0x252C: L = R = D = 1; break;           // ┬
      case 0x2534: L = R = U = 1; break;           // ┴
      case 0x253C: L = R = U = D = 1; break;       // ┼
      case 0x2574: L = 1; break;                   // ╴
      case 0x2575: U = 1; break;                   // ╵
      case 0x2576: R = 1; break;                   // ╶
      case 0x2577: D = 1; break;                   // ╷
      default: return 0;
    }
  }

  double mx = floor(x + w / 2) + 0.5, my = floor(y + h / 2) + 0.5;
  const double g = 2.0; // distance of each line of a double pair from the middle
  cairo_set_line_width(cr, 1.0);

  if (arc) {
    // rounded corner: a curve from the middle of one edge to the middle of the next, bending through the corner
    double x0 = 0, y0 = 0, x1 = 0, y1 = 0; // the two ends: the middles of the two edges the corner joins
    if (arc == 1) { x0 = mx; y0 = y + h; x1 = x + w; y1 = my; }
    if (arc == 2) { x0 = x; y0 = my; x1 = mx; y1 = y + h; }
    if (arc == 3) { x0 = mx; y0 = y; x1 = x + w; y1 = my; }
    if (arc == 4) { x0 = x; y0 = my; x1 = mx; y1 = y; }
    cairo_move_to(cr, x0, y0);
    cairo_curve_to(cr, mx, my, mx, my, x1, y1);
    cairo_stroke(cr);
    return 1;
  }

  // Horizontal arms: a double pair if either side is double, else one light line.
  if (L || R) {
    if (L == 2 || R == 2) {
      double x0 = L ? x : mx - g, x1 = R ? x + w : mx + g;
      cairo_move_to(cr, x0, my - g); cairo_line_to(cr, x1, my - g);
      cairo_move_to(cr, x0, my + g); cairo_line_to(cr, x1, my + g);
    } else {
      double x0 = L ? x : mx, x1 = R ? x + w : mx;
      cairo_move_to(cr, x0, my); cairo_line_to(cr, x1, my);
    }
  }
  // Vertical arms, the same way.
  if (U || D) {
    if (U == 2 || D == 2) {
      double y0 = U ? y : my - g, y1 = D ? y + h : my + g;
      cairo_move_to(cr, mx - g, y0); cairo_line_to(cr, mx - g, y1);
      cairo_move_to(cr, mx + g, y0); cairo_line_to(cr, mx + g, y1);
    } else {
      double y0 = U ? y : my, y1 = D ? y + h : my;
      cairo_move_to(cr, mx, y0); cairo_line_to(cr, mx, y1);
    }
  }
  cairo_stroke(cr);
  return 1;
}

// Debug: with VIBE_TERM_DUMP=<file> set, each frame's cells are written to that file (codepoint, width and
// style per cell), so a frame can be compared with what another terminal shows. Off by default.
static const char *dump_path(void) {
  static int checked = 0;
  static const char *path = NULL;
  if (!checked) {
    checked = 1;
    const char *env = getenv("VIBE_TERM_DUMP");
    if (env && *env) path = env;
  }
  return path;
}

static void dump_frame(const TcFrame *f, int width, int height) {
  const char *path = dump_path();
  if (!path) return;
  FILE *out = fopen(path, "w");
  if (!out) return;
  fprintf(out, "widget %dx%d cell %.2fx%.2f grid %dx%d\n", width, height, cell_w, cell_h, f->cols, f->rows);
  for (int y = 0; y < f->rows; y++) {
    fprintf(out, "row %d:", y);
    for (int x = 0; x < f->cols; x++) {
      const TcCell *c = &f->cells[(size_t)y * f->cols + x];
      if (c->wide == 2) continue;
      fprintf(out, " %d=%04X", x, c->cp);
      if (c->wide == 1) fputc('w', out);
      if (c->flags) fprintf(out, "/f%u", c->flags);
    }
    fputc('\n', out);
  }
  fclose(out);
}

/* ---- kitty graphics: images drawn over the cells ----
 * The terminal keeps the images and where they are placed (termcore.zig). Each image is turned into a cairo
 * surface once, and kept while the terminal still shows it (the cache is keyed by the image id and its generation,
 * so a retransmitted image is converted again, and nothing is converted per frame). */

// PNG pixels for libghostty (termcore.zig's decodePng): RGBA8, rows packed, malloc'd. NULL when it is not a PNG.
#define VIBE_MAX_IMAGE_PIXELS (16u * 1024u * 1024u) // a small PNG can expand a lot: refuse huge ones

uint8_t *vibe_png_decode(const uint8_t *data, size_t len, uint32_t *width, uint32_t *height) {
  GdkPixbufLoader *loader = gdk_pixbuf_loader_new_with_type("png", NULL);
  if (!loader) return NULL;
  uint8_t *out = NULL;
  if (gdk_pixbuf_loader_write(loader, data, len, NULL) && gdk_pixbuf_loader_close(loader, NULL)) {
    GdkPixbuf *pb = gdk_pixbuf_loader_get_pixbuf(loader); // owned by the loader
    if (pb && gdk_pixbuf_get_bits_per_sample(pb) == 8) {
      int w = gdk_pixbuf_get_width(pb), h = gdk_pixbuf_get_height(pb), ch = gdk_pixbuf_get_n_channels(pb);
      int stride = gdk_pixbuf_get_rowstride(pb);
      const guchar *px = gdk_pixbuf_get_pixels(pb);
      if (w > 0 && h > 0 && (ch == 3 || ch == 4) && (uint64_t)w * h <= VIBE_MAX_IMAGE_PIXELS) {
        out = malloc((size_t)w * h * 4);
        if (out) {
          for (int y = 0; y < h; y++) {
            const guchar *src = px + (size_t)y * stride;
            uint8_t *dst = out + (size_t)y * w * 4;
            for (int x = 0; x < w; x++, src += ch, dst += 4) {
              dst[0] = src[0];
              dst[1] = src[1];
              dst[2] = src[2];
              dst[3] = ch == 4 ? src[3] : 255;
            }
          }
          *width = (uint32_t)w;
          *height = (uint32_t)h;
        }
      }
    }
  }
  g_object_unref(loader);
  return out;
}

void vibe_png_free(void *pixels) { free(pixels); }

typedef struct {
  uint32_t id;
  uint64_t gen;   // the image's generation when the surface was made
  uint64_t seen;  // the frame that last drew it
  cairo_surface_t *surf; // NULL when the image could not be converted
  KittyPlacement place;  // where it was last placed
  int64_t placed_at;     // when it was last placed (monotonic us); 0 when never
} KittyTex;

static KittyTex *ktex = NULL;
static uint32_t ktex_n = 0, ktex_cap = 0;
static KittyPlacement *kplace = NULL; // the draw list of this frame
static KittyPlacement *kq = NULL;     // the placements the terminal reports this frame
static uint32_t kq_cap = 0;
static int32_t *kidx = NULL;          // for each, its index in ktex
static uint32_t kplace_n = 0, kplace_cap = 0;
static uint64_t kframe = 0;
static uint64_t klast_gen = 0;   // the storage generation at the last query
static uint32_t klast_total = 0; // and how many placements it had
static int kactive = 0;          // this frame queried the terminal (so the cache must be swept)

// The number of channels of an image's pixels, 0 when libghostty gave a format this plugin does not draw.
static int kitty_channels(const KittyImage *img) {
  return img->format == 0 ? 3 : img->format == 1 ? 4 : img->format == 3 ? 2 : img->format == 4 ? 1 : 0;
}

// Writes the image's pixels into `surf` (premultiplied ARGB32, the same size as the image). Opaque pixels, the
// common case for page frames, take a fast path with no multiply.
static void kitty_fill(cairo_surface_t *surf, const KittyImage *img, int channels) {
  cairo_surface_flush(surf);
  int stride = cairo_image_surface_get_stride(surf);
  unsigned char *dst = cairo_image_surface_get_data(surf);
  for (uint32_t y = 0; y < img->height; y++) {
    const uint8_t *src = img->data + (size_t)y * img->width * channels;
    uint32_t *row = (uint32_t *)(dst + (size_t)y * stride);
    if (channels == 4) {
      for (uint32_t x = 0; x < img->width; x++, src += 4) {
        uint32_t a = src[3];
        if (a == 255) {
          row[x] = 0xff000000u | ((uint32_t)src[0] << 16) | ((uint32_t)src[1] << 8) | src[2];
        } else {
          // premultiply, then pack as 0xAARRGGBB (cairo's native order)
          uint32_t r = src[0] * a / 255, g = src[1] * a / 255, b = src[2] * a / 255;
          row[x] = (a << 24) | (r << 16) | (g << 8) | b;
        }
      }
    } else {
      for (uint32_t x = 0; x < img->width; x++, src += channels) {
        uint32_t r, g, b, a;
        if (channels >= 3) { r = src[0]; g = src[1]; b = src[2]; }
        else { r = g = b = src[0]; }
        a = channels == 2 ? src[1] : 255;
        r = r * a / 255; g = g * a / 255; b = b * a / 255;
        row[x] = (a << 24) | (r << 16) | (g << 8) | b;
      }
    }
  }
  cairo_surface_mark_dirty(surf);
}

// An image as a new premultiplied ARGB32 surface. NULL when the pixels are not usable.
static cairo_surface_t *kitty_surface(const KittyImage *img) {
  int channels = kitty_channels(img);
  if (!channels || img->width == 0 || img->height == 0 || !img->data) return NULL;
  if (img->data_len < (size_t)img->width * img->height * channels) return NULL;
  cairo_surface_t *surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, (int)img->width, (int)img->height);
  if (cairo_surface_status(surf) != CAIRO_STATUS_SUCCESS) {
    cairo_surface_destroy(surf);
    return NULL;
  }
  kitty_fill(surf, img, channels);
  return surf;
}

// The index in ktex of the texture for image `id`, made or refreshed when the image changed. -1 when the image is gone.
static int32_t kitty_texture(uint32_t id) {
  KittyImage img;
  if (!tc_kitty_image(id, &img)) return -1;
  for (uint32_t i = 0; i < ktex_n; i++) {
    if (ktex[i].id != id) continue;
    if (ktex[i].gen != img.generation) {
      // a new frame of the same size: its pixels go into the surface already there, no new allocation
      cairo_surface_t *old = ktex[i].surf;
      int channels = kitty_channels(&img);
      if (old && channels && cairo_image_surface_get_width(old) == (int)img.width &&
          cairo_image_surface_get_height(old) == (int)img.height && img.data_len >= (size_t)img.width * img.height * channels) {
        kitty_fill(old, &img, channels);
      } else {
        if (old) cairo_surface_destroy(old);
        ktex[i].surf = kitty_surface(&img);
      }
      ktex[i].gen = img.generation;
    }
    ktex[i].seen = kframe;
    return (int32_t)i;
  }
  if (ktex_n == ktex_cap) {
    uint32_t cap = ktex_cap ? ktex_cap * 2 : 8;
    KittyTex *grown = realloc(ktex, cap * sizeof *grown);
    if (!grown) return -1;
    ktex = grown;
    ktex_cap = cap;
  }
  ktex[ktex_n] = (KittyTex){.id = id, .gen = img.generation, .seen = kframe, .surf = kitty_surface(&img)};
  return (int32_t)ktex_n++;
}

// Drops the textures no placement used this frame.
static void kitty_sweep(void) {
  uint32_t kept = 0;
  for (uint32_t i = 0; i < ktex_n; i++) {
    if (ktex[i].seen == kframe) {
      ktex[kept++] = ktex[i];
    } else if (ktex[i].surf) {
      cairo_surface_destroy(ktex[i].surf);
    }
  }
  ktex_n = kept;
}

// While the program sends an image again, libghostty drops that image's placement until its new pixels have all
// arrived, so a frame drawn in between would have a hole: the image flickers. An image that was placed this recently
// but is not placed now is drawn again from its last placement (per image, so a page of tiles is covered tile by tile).
#define KITTY_HOLD_US 150000

// Refreshes the list of placements to draw: this frame's placements, plus the recently placed images the terminal
// has dropped for the moment. kplace / kidx end up as the draw list.
static void kitty_prepare(void) {
  kactive = 0;
  kplace_n = 0;
  uint64_t gen = tc_kitty_generation();
  if (gen == klast_gen && klast_total == 0 && ktex_n == 0) return; // no images now, none held
  int64_t now = g_get_monotonic_time();
  kframe++;
  kactive = 1;
  uint32_t all = 0;
  uint32_t n = tc_kitty_placements(kq, kq_cap, &all);
  if (all > kq_cap) {
    KittyPlacement *grown = realloc(kq, (size_t)all * sizeof *grown);
    if (!grown) return;
    kq = grown;
    kq_cap = all;
    n = tc_kitty_placements(kq, kq_cap, &all);
  }
  klast_gen = gen;
  klast_total = all;
  for (uint32_t i = 0; i < n; i++) {
    int32_t t = kitty_texture(kq[i].image_id);
    if (t < 0) continue;
    ktex[t].place = kq[i];
    ktex[t].placed_at = now;
  }
  // the draw list: every texture drawn this frame or held from a recent placement
  uint32_t need = ktex_n;
  if (need > kplace_cap) {
    KittyPlacement *grown = realloc(kplace, (size_t)need * sizeof *grown);
    int32_t *grown_idx = realloc(kidx, (size_t)need * sizeof *grown_idx);
    if (!grown || !grown_idx) {
      kplace_cap = 0;
      return;
    }
    kplace = grown;
    kidx = grown_idx;
    kplace_cap = need;
  }
  for (uint32_t j = 0; j < ktex_n; j++) {
    if (!ktex[j].placed_at || now - ktex[j].placed_at >= KITTY_HOLD_US) continue;
    if (ktex[j].seen != kframe) ktex[j].seen = kframe; // held: keep its texture for the sweep
    kplace[kplace_n] = ktex[j].place;
    kidx[kplace_n] = (int32_t)j;
    kplace_n++;
  }
}

// Draws the placements of one layer: below the text (negative z), or above it (z >= 0).
static void kitty_draw(cairo_t *cr, int above) {
  for (uint32_t i = 0; i < kplace_n; i++) {
    const KittyPlacement *p = &kplace[i];
    if ((p->z >= 0) != (above != 0) || kidx[i] < 0) continue;
    cairo_surface_t *surf = ktex[kidx[i]].surf;
    if (!surf || p->src_w == 0 || p->src_h == 0 || p->px_w == 0 || p->px_h == 0) continue;
    // the part of the image shown (source rect) is scaled to the rendered size and placed on its cells
    double dx = p->col * cell_w, dy = p->row * cell_h;
    double sx = (double)p->px_w / p->src_w, sy = (double)p->px_h / p->src_h;
    cairo_save(cr);
    cairo_rectangle(cr, dx, dy, p->px_w, p->px_h);
    cairo_clip(cr);
    cairo_translate(cr, dx - p->src_x * sx, dy - p->src_y * sy);
    cairo_scale(cr, sx, sy);
    cairo_set_source_surface(cr, surf, 0, 0);
    cairo_pattern_set_extend(cairo_get_source(cr), CAIRO_EXTEND_PAD); // the edge pixels stretch, not fade into the background
    cairo_paint(cr);
    cairo_restore(cr);
  }
}

// After the frame: textures that no placement used are freed.
static void kitty_finish(void) {
  if (kactive) kitty_sweep();
  kactive = 0;
}

static void draw_cb(GtkDrawingArea *da, cairo_t *cr, int width, int height, gpointer data) {
  (void)da;
  (void)data;
  if (!running) return;
  uint16_t cols = (uint16_t)(width / cell_w);
  uint16_t rows = (uint16_t)(height / cell_h);
  if (cols < 2) cols = 2;
  if (rows < 1) rows = 1;
  tc_resize(cols, rows);

  TcFrame f;
  tc_snapshot(&f);
  dump_frame(&f, width, height);

  set_color(cr, f.bg, 1.0);
  cairo_paint(cr);
  kitty_prepare();
  kitty_draw(cr, 0); // images below the text, over the background

  PangoLayout *layout = pango_layout_new(text_ctx);
  static char text[6 * 1024];

  for (int y = 0; y < f.rows; y++) {
    TcCell *row = f.cells + (size_t)y * f.cols;
    double base_y = y * cell_h;
    int x = 0;
    while (x < f.cols) {
      TcCell *first = &row[x];
      if (first->wide == 2) { // spacer tail: drawn with its head
        x++;
        continue;
      }
      uint8_t fg[3], bg[3];
      cell_colors(first, fg, bg);
      // a run: same colors and attributes, narrow cells only; a wide cell is a run of its own
      int end = x + 1;
      int is_box = first->wide == 0 && box_geometry(first->cp);
      if (is_box) {
        // a line character is a run of its own
      } else if (first->wide == 0) {
        while (end < f.cols && row[end].wide == 0 && same_style(first, &row[end])) end++;
      } else {
        end = x + 2;
      }
      if (end > f.cols) end = f.cols;
      int run_cols = end - x;
      if (memcmp(bg, f.bg, 3) != 0 || (first->flags & 8)) {
        // edges on whole pixels: neighbouring runs meet without a gap
        double x0 = round(x * cell_w), x1 = round(end * cell_w);
        set_color(cr, bg, 1.0);
        cairo_rectangle(cr, x0, base_y, x1 - x0, cell_h);
        cairo_fill(cr);
      }
      size_t n = 0;
      for (int i = x; i < end; i++) {
        uint32_t cp = row[i].cp ? row[i].cp : ' ';
        n += g_unichar_to_utf8((gunichar)cp, text + n);
      }
      text[n] = 0;
      int font = ((first->flags & 1) ? 1 : 0) | ((first->flags & 2) ? 2 : 0);
      pango_layout_set_font_description(layout, fonts[font]);
      pango_layout_set_text(layout, text, (int)n);
      set_color(cr, fg, (first->flags & 32) ? 0.5 : 1.0);
      if (is_box && draw_box(cr, first->cp, x * cell_w, base_y, cell_w, cell_h)) {
        x = end;
        continue;
      }
      int pixel_w = 0;
      pango_layout_get_pixel_size(layout, &pixel_w, NULL);
      if (first->wide == 0 && pixel_w != run_cols * (int)cell_w) {
        // a glyph from another font (a bullet, a symbol) has its own advance, and would push the rest of the run
        // off the grid: each cell is then drawn on its own column
        for (int i = x; i < end; i++) {
          char one[8];
          size_t m = g_unichar_to_utf8(row[i].cp ? row[i].cp : ' ', one);
          one[m] = 0;
          pango_layout_set_text(layout, one, (int)m);
          cairo_move_to(cr, i * cell_w, base_y);
          pango_cairo_show_layout(cr, layout);
        }
      } else {
        cairo_move_to(cr, x * cell_w, base_y);
        pango_cairo_show_layout(cr, layout);
      }
      if (first->flags & 4) { // underline
        cairo_rectangle(cr, x * cell_w, base_y + cell_h - 1, run_cols * cell_w, 1);
        cairo_fill(cr);
      }
      if (first->flags & 16) { // strikethrough
        cairo_rectangle(cr, x * cell_w, base_y + cell_h / 2, run_cols * cell_w, 1);
        cairo_fill(cr);
      }
      x = end;
    }
  }
  kitty_draw(cr, 1); // images above the text
  kitty_finish();

  if (f.cursor_visible) {
    // a solid block in the text color (as Ghostty draws it), with the character under it in the background color
    set_color(cr, f.fg, 1.0);
    cairo_rectangle(cr, f.cursor_x * cell_w, f.cursor_y * cell_h, cell_w, cell_h);
    cairo_fill(cr);
    const TcCell *under = &f.cells[(size_t)f.cursor_y * f.cols + f.cursor_x];
    if (under->cp > ' ' && under->wide != 2) {
      char glyph[8];
      size_t gn = g_unichar_to_utf8((gunichar)under->cp, glyph);
      glyph[gn] = 0;
      int font = ((under->flags & 1) ? 1 : 0) | ((under->flags & 2) ? 2 : 0);
      pango_layout_set_font_description(layout, fonts[font]);
      pango_layout_set_text(layout, glyph, (int)gn);
      set_color(cr, f.bg, 1.0);
      cairo_move_to(cr, f.cursor_x * cell_w, f.cursor_y * cell_h);
      pango_cairo_show_layout(cr, layout);
    }
    // the composed text sits on the cursor, over the cells it covers, with an underline
    if (preedit[0]) {
      size_t n = strlen(preedit);
      double px = f.cursor_x * cell_w, py = f.cursor_y * cell_h;
      pango_layout_set_font_description(layout, fonts[0]);
      pango_layout_set_text(layout, preedit, (int)n);
      int pw = 0, ph = 0;
      pango_layout_get_pixel_size(layout, &pw, &ph);
      set_color(cr, f.bg, 1.0);
      cairo_rectangle(cr, px, py, pw, cell_h);
      cairo_fill(cr);
      set_color(cr, f.fg, 1.0);
      cairo_move_to(cr, px, py);
      pango_cairo_show_layout(cr, layout);
      cairo_rectangle(cr, px, py + cell_h - 1, pw, 1);
      cairo_fill(cr);
    }
    if (im) {
      GdkRectangle where = {(int)(f.cursor_x * cell_w), (int)(f.cursor_y * cell_h), (int)cell_w, (int)cell_h};
      gtk_im_context_set_cursor_location(im, &where);
    }
  }
  g_object_unref(layout);
}

// ---- the child process

static gboolean on_pty(gint fd, GIOCondition cond, gpointer data) {
  (void)fd;
  (void)cond;
  (void)data;
  if (!area) return G_SOURCE_REMOVE;
  int r = tc_pump();
  if (r < 0 || tc_exited()) {
    exited = 1;
    if (area) gtk_widget_queue_draw(area);
    return G_SOURCE_REMOVE;
  }
  if (r > 0) gtk_widget_queue_draw(area);
  return G_SOURCE_CONTINUE;
}

// ---- input

// Keys the app uses, which the terminal must not take: they are dispatched to the page as key events.
static int is_app_key(guint keyval, GdkModifierType state) {
  if (keyval == GDK_KEY_F11) return 1;
  const GdkModifierType need = GDK_CONTROL_MASK | GDK_SHIFT_MASK;
  if ((state & need) != need || (state & GDK_ALT_MASK)) return 0;
  return keyval == GDK_KEY_Left || keyval == GDK_KEY_Right || keyval == GDK_KEY_r || keyval == GDK_KEY_R;
}

static void pass_to_app(guint keyval, GdkModifierType state) {
  const char *key = NULL;
  const char *code = NULL;
  char letter[2] = {0, 0};
  if (keyval == GDK_KEY_F11) { key = "F11"; code = "F11"; }
  else if (keyval == GDK_KEY_Left) { key = "ArrowLeft"; code = "ArrowLeft"; }
  else if (keyval == GDK_KEY_Right) { key = "ArrowRight"; code = "ArrowRight"; }
  else {
    letter[0] = (keyval == GDK_KEY_R) ? 'R' : 'r';
    key = letter;
    code = "KeyR";
  }
  char script[512];
  snprintf(script, sizeof script,
    "window.dispatchEvent(new KeyboardEvent('keydown',{key:'%s',code:'%s',ctrlKey:%s,shiftKey:%s,altKey:false,metaKey:false,bubbles:true,cancelable:true}));",
    key, code, (state & GDK_CONTROL_MASK) ? "true" : "false", (state & GDK_SHIFT_MASK) ? "true" : "false");
  app_eval(script);
}

// GTK modifier state to libghostty's mods (defined with the mouse code below).
static uint16_t gh_mods(GdkModifierType state);


// What the keyboard layout makes of a key with the modifiers held (GDK translates the hardware keycode in the group
// the event used, so a second layout works): the codepoint of the key without shift, the text it makes with the
// modifiers, and the modifiers that text used up (libghostty's bits).
static void key_meaning(GtkEventController *ctl, guint keycode, GdkModifierType state, uint32_t *unshifted,
                        uint32_t *text, uint16_t *consumed) {
  GdkDisplay *display = gtk_widget_get_display(area);
  GdkEvent *ev = gtk_event_controller_get_current_event(ctl);
  int group = ev ? (int)gdk_key_event_get_layout(ev) : 0; /* the layout group the key event used */
  guint keyval = 0;
  int effective_group = 0, level = 0;
  gdk_display_translate_key(display, keycode, state & ~(GDK_SHIFT_MASK | GDK_LOCK_MASK), group, &keyval,
                            &effective_group, &level, NULL);
  *unshifted = gdk_keyval_to_unicode(keyval);
  GdkModifierType used = 0;
  keyval = 0;
  gdk_display_translate_key(display, keycode, state, group, &keyval, &effective_group, &level, &used);
  *text = gdk_keyval_to_unicode(keyval);
  *consumed = gh_mods(used & (GDK_SHIFT_MASK | GDK_CONTROL_MASK | GDK_ALT_MASK | GDK_SUPER_MASK));
}

// A key of the user goes to the program. libghostty encodes it from the physical key and the terminal's modes (the
// legacy bytes, xterm's modifyOtherKeys, or the kitty keyboard protocol, which Herdr turns on). Returns TRUE when
// bytes went to the program.
static gboolean terminal_key(GtkEventController *ctl, int action, guint keycode, GdkModifierType state) {
  uint32_t unshifted = 0, text = 0;
  uint16_t consumed = 0;
  key_meaning(ctl, keycode, state, &unshifted, &text, &consumed);
  char utf8[8] = "";
  size_t n = 0;
  // A control character is not text: Ctrl+A is the key A with Ctrl, which libghostty encodes itself.
  if (text >= 0x20 && text != 0x7f && !(state & GDK_CONTROL_MASK)) n = (size_t)g_unichar_to_utf8(text, utf8);
  return tc_key((uint32_t)(keycode - 8), action, gh_mods(state), consumed, utf8, n, unshifted) ? TRUE : FALSE;
}

// Ctrl+Shift+V: the clipboard's text goes to the program, as a terminal's paste does (the program gets it framed when it
// asked for bracketed paste, as herdr and shells do).
static void on_paste_read(GObject *source, GAsyncResult *res, gpointer data) {
  (void)data;
  GError *err = NULL;
  char *text = gdk_clipboard_read_text_finish(GDK_CLIPBOARD(source), res, &err);
  if (text) {
    tc_paste(text, strlen(text));
    g_free(text);
  }
  if (err) g_error_free(err);
}

static gboolean is_paste_key(guint keyval, GdkModifierType state) {
  const GdkModifierType need = GDK_CONTROL_MASK | GDK_SHIFT_MASK;
  if ((state & need) != need || (state & GDK_ALT_MASK)) return FALSE;
  return keyval == GDK_KEY_v || keyval == GDK_KEY_V;
}

static gboolean on_key(GtkEventControllerKey *k, guint keyval, guint keycode, GdkModifierType state, gpointer data) {
  (void)data;
  if (is_app_key(keyval, state)) {
    pass_to_app(keyval, state);
    return TRUE;
  }
  if (is_paste_key(keyval, state)) {
    GtkWidget *area = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(k));
    gdk_clipboard_read_text_async(gtk_widget_get_clipboard(area), NULL, on_paste_read, NULL);
    return TRUE;
  }
  if (keycode < 8 || keycode >= 256) return FALSE;
  int action = key_down[keycode] ? 2 : 1; // a repeat of a key still down, else a press
  key_down[keycode] = 1;
  return terminal_key(GTK_EVENT_CONTROLLER(k), action, keycode, state);
}

static void on_key_released(GtkEventControllerKey *k, guint keyval, guint keycode, GdkModifierType state, gpointer data) {
  (void)keyval;
  (void)data;
  if (keycode < 8 || keycode >= 256 || !key_down[keycode]) return; // an app key's release never reaches the program
  key_down[keycode] = 0;
  terminal_key(GTK_EVENT_CONTROLLER(k), 0, keycode, state);
}

// The mouse reports are encoded by libghostty (termcore.zig's tc_mouse): the program's own mode and coordinate
// format, cells or pixels, decide the bytes. A wheel step is a press of button 4 (up) or 5 (down).
static void send_wheel(int button, int count) {
  for (int i = 0; i < count; i++) tc_mouse(0, button, 0, 0, (float)ptr_x, (float)ptr_y, (uint32_t)gtk_widget_get_width(area), (uint32_t)gtk_widget_get_height(area));
}

static gboolean on_scroll(GtkEventControllerScroll *c, gdouble dx, gdouble dy, gpointer data) {
  (void)c;
  (void)dx;
  (void)data;
  wheel_acc += dy; // GTK: one notch is 1.0; touchpads send fractions
  int lines = (int)wheel_acc; // truncates toward zero
  if (lines == 0) return TRUE;
  wheel_acc -= lines;
  if (tc_mouse_tracking()) {
    int count = lines < 0 ? -lines : lines;
    if (count > 50) count = 50;
    send_wheel(lines < 0 ? 4 : 5, count);
  } else {
    tc_scroll(lines);
  }
  gtk_widget_queue_draw(area);
  return TRUE;
}

// GTK button numbers to libghostty's (1 left, 2 right, 3 middle); 0 for the rest.
static int gh_button(guint button) {
  switch (button) {
    case 1: return 1;
    case 2: return 3;
    case 3: return 2;
    default: return 0;
  }
}

// GTK modifier state to libghostty's mods (shift 1, ctrl 2, alt 4, super 8).
static uint16_t gh_mods(GdkModifierType state) {
  return (uint16_t)(((state & GDK_SHIFT_MASK) ? 1 : 0) | ((state & GDK_CONTROL_MASK) ? 2 : 0) |
                    ((state & GDK_ALT_MASK) ? 4 : 0) | ((state & GDK_SUPER_MASK) ? 8 : 0));
}

static int pressed_button = 0; // the libghostty button held down, or 0

// One report for the program at a pixel position: action 0 press, 1 release, 2 motion.
static void send_mouse(int action, int button, GdkModifierType state, double x, double y) {
  tc_mouse(action, button, gh_mods(state), button != 0, (float)x, (float)y, (uint32_t)gtk_widget_get_width(area), (uint32_t)gtk_widget_get_height(area));
}

/* ---- links: a click on a web address opens it in the app's browser panel ---- */

static void app_open_url(const char *url) {
  if (host && host->abi >= 3 && host->app_open_url) host->app_open_url(url);
}

// A character a web address can hold: printable ASCII, and none of the marks that end one in running text.
static int url_char(uint32_t cp) {
  return cp > 0x20 && cp < 0x7f && !strchr("\"'<>()[]{}`\\|^", (int)cp);
}

// The http(s) address under the cell (col, row) of the visible screen, copied into `out`. 0 when there is none.
// An address that wraps to the next line is not found: only the cells of one row are read.
static int url_at(int col, int row, char *out, size_t cap) {
  TcFrame f;
  tc_snapshot(&f);
  if (col < 0 || row < 0 || col >= f.cols || row >= f.rows) return 0;
  const TcCell *line = f.cells + (size_t)row * f.cols;
  if (!url_char(line[col].cp)) return 0; // the click is on a space or a mark: no address there
  int left = col, right = col;
  while (left > 0 && url_char(line[left - 1].cp)) left--;
  while (right + 1 < f.cols && url_char(line[right + 1].cp)) right++;
  size_t len = (size_t)(right - left + 1);
  char token[2048];
  if (len >= sizeof token) return 0;
  for (size_t i = 0; i < len; i++) token[i] = (char)line[left + i].cp;
  token[len] = 0;
  // the address starts at its scheme: "see:https://..." and "(https://...)" both give the address
  char *start = strstr(token, "https://");
  if (!start) start = strstr(token, "http://");
  if (!start) return 0;
  size_t n = strlen(start);
  while (n > 0 && strchr(".,;:!?", start[n - 1])) n--;
  size_t scheme_len = (size_t)(strstr(start, "://") - start) + 3;
  if (n <= scheme_len) return 0; // nothing after the scheme
  if (n + 1 > cap) return 0;
  memcpy(out, start, n);
  out[n] = 0;
  return 1;
}

static void on_pressed(GtkGestureClick *g, int n, double x, double y, gpointer data) {
  (void)n;
  (void)data;
  gtk_widget_grab_focus(area);
  ptr_x = x;
  ptr_y = y;
  int button = gh_button(gtk_gesture_single_get_current_button(GTK_GESTURE_SINGLE(g)));
  if (!button) return;
  // a plain left click on an address opens it, and the click does not go on to the program (it may be a mouse UI)
  GdkModifierType state = gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(g));
  char url[2048];
  if (button == 1 && !(state & (GDK_CONTROL_MASK | GDK_SHIFT_MASK | GDK_ALT_MASK)) &&
      url_at((int)(x / cell_w), (int)(y / cell_h), url, sizeof url)) {
    app_open_url(url);
    return;
  }
  pressed_button = button;
  send_mouse(0, button, gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(g)), x, y);
}

static void on_released(GtkGestureClick *g, int n, double x, double y, gpointer data) {
  (void)n;
  (void)data;
  if (!pressed_button) return;
  send_mouse(1, pressed_button, gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(g)), x, y);
  pressed_button = 0;
}

static void on_motion(GtkEventControllerMotion *m, gdouble x, gdouble y, gpointer data) {
  (void)data;
  ptr_x = x;
  ptr_y = y;
  // a drag reports the held button; without one the program still gets motion if it asked for all motion
  send_mouse(2, pressed_button, gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(m)), x, y);
}

/* ---- the child's herdr config ----
 * The plugin ships herdr/config.toml next to bin/ (build.sh copies it). The child reads it through
 * HERDR_CONFIG_PATH, so the panel's herdr is set up the same way wherever the plugin is installed. A missing
 * file leaves herdr to its own default. */
static void herdr_config_for_child(void) {
  Dl_info info;
  if (!dladdr((void *)vibe_plugin_init, &info) || !info.dli_fname) return;
  char lib[4096];
  if (!realpath(info.dli_fname, lib)) return; // bin/libvibe-terminal.so, resolved
  char *slash = strrchr(lib, '/');
  if (!slash) return;
  *slash = 0; // .../bin
  slash = strrchr(lib, '/');
  if (!slash) return;
  *slash = 0; // the plugin folder
  char cfg[4096];
  if (strlen(lib) + sizeof "/herdr/config.toml" > sizeof cfg) return;
  snprintf(cfg, sizeof cfg, "%s/herdr/config.toml", lib);
  if (access(cfg, R_OK) == 0) tc_set_herdr_config(strdup(cfg));
}

/* The herdr to run as the panel's default: the one bundled in bin/, else one on PATH. Returns 0 when there is none,
 * so the panel falls back to the user's shell. `out` is "herdr" for the PATH case, which the child's execvp finds. */
static int default_herdr(char *out, size_t cap) {
  Dl_info info;
  if (dladdr((void *)vibe_plugin_init, &info) && info.dli_fname) {
    char lib[4096];
    if (realpath(info.dli_fname, lib)) {
      char *slash = strrchr(lib, '/');
      if (slash) {
        *slash = 0; // .../bin
        char bundled[4096];
        if (strlen(lib) + sizeof "/herdr" <= sizeof bundled) {
          snprintf(bundled, sizeof bundled, "%s/herdr", lib);
          if (access(bundled, X_OK) == 0 && strlen(bundled) < cap) {
            snprintf(out, cap, "%s", bundled);
            return 1;
          }
        }
      }
    }
  }
  const char *path = getenv("PATH");
  if (!path) return 0;
  char *copy = strdup(path);
  if (!copy) return 0;
  int found = 0;
  for (char *dir = strtok(copy, ":"); dir && !found; dir = strtok(NULL, ":")) {
    char candidate[4096];
    if (snprintf(candidate, sizeof candidate, "%s/herdr", *dir ? dir : ".") >= (int)sizeof candidate) continue;
    if (access(candidate, X_OK) == 0) found = 1;
  }
  free(copy);
  if (found) snprintf(out, cap, "herdr");
  return found;
}

/* ---- the API the app calls (termpane.zig) ---- */

int vibe_panel_open(char **argv) {
  if (area) return 0;
  overlay = app_overlay();
  if (!overlay) return -1;
  // no command (the plugin's default): herdr, the workspace manager, when it is found; else the user's shell
  char *default_argv[2] = {NULL, NULL};
  char herdr_cmd[4096];
  if (!argv || !argv[0]) {
    if (default_herdr(herdr_cmd, sizeof herdr_cmd)) {
      default_argv[0] = herdr_cmd;
    } else {
      const char *shell = getenv("SHELL");
      default_argv[0] = (char *)(shell && *shell ? shell : "/bin/sh");
    }
    argv = default_argv;
  }
  int n = 0;
  while (argv[n]) n++;
  child_argv = calloc((size_t)n + 1, sizeof(char *));
  if (!child_argv) return -1;
  for (int i = 0; i < n; i++) child_argv[i] = strdup(argv[i]);

  const char *families[4] = {"IBM Plex Mono 12", "IBM Plex Mono Bold 12", "IBM Plex Mono Italic 12", "IBM Plex Mono Bold Italic 12"};
  for (int i = 0; i < 4; i++) fonts[i] = pango_font_description_from_string(families[i]);

  area = gtk_drawing_area_new();
  gtk_widget_set_focusable(area, TRUE);
  gtk_widget_set_halign(area, GTK_ALIGN_START);
  gtk_widget_set_valign(area, GTK_ALIGN_START);
  gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(area), draw_cb, NULL, NULL);
  make_text_context();
  measure_cells();
  tc_set_cell_px((uint32_t)cell_w, (uint32_t)cell_h); // kitty graphics sizes its images in cells of this size
  herdr_config_for_child();

  // the input method sees the keys first: what it composes comes back as "commit", the rest as key presses
  im = gtk_im_multicontext_new();
  gtk_im_context_set_client_widget(im, area);
  g_signal_connect(im, "commit", G_CALLBACK(on_commit), NULL);
  g_signal_connect(im, "preedit-changed", G_CALLBACK(on_preedit_changed), NULL);
  g_signal_connect(im, "preedit-end", G_CALLBACK(on_preedit_end), NULL);

  GtkEventController *key = gtk_event_controller_key_new();
  gtk_event_controller_key_set_im_context(GTK_EVENT_CONTROLLER_KEY(key), im);
  g_signal_connect(key, "key-pressed", G_CALLBACK(on_key), NULL);
  g_signal_connect(key, "key-released", G_CALLBACK(on_key_released), NULL);
  gtk_widget_add_controller(area, key);

  GtkEventController *focus = gtk_event_controller_focus_new();
  g_signal_connect(focus, "enter", G_CALLBACK(on_focus_enter), NULL);
  g_signal_connect(focus, "leave", G_CALLBACK(on_focus_leave), NULL);
  gtk_widget_add_controller(area, focus);

  GtkEventController *scroll = gtk_event_controller_scroll_new(GTK_EVENT_CONTROLLER_SCROLL_VERTICAL);
  g_signal_connect(scroll, "scroll", G_CALLBACK(on_scroll), NULL);
  gtk_widget_add_controller(area, scroll);

  GtkEventController *motion = gtk_event_controller_motion_new();
  g_signal_connect(motion, "motion", G_CALLBACK(on_motion), NULL);
  gtk_widget_add_controller(area, motion);

  GtkGesture *click = gtk_gesture_click_new();
  gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), 0); // every button, not only the primary one
  g_signal_connect(click, "pressed", G_CALLBACK(on_pressed), NULL);
  g_signal_connect(click, "released", G_CALLBACK(on_released), NULL);
  gtk_widget_add_controller(area, GTK_EVENT_CONTROLLER(click));

  gtk_widget_set_visible(area, FALSE);
  gtk_overlay_add_overlay(GTK_OVERLAY(overlay), area);
  return 0;
}

/* The child starts with the first non-empty frame. */
void vibe_panel_frame(double x, double y, double w, double h, int visible) {
  if (!area) return;
  // a negative position (the pane is partly off the window) cannot be placed: it is hidden instead
  if (!visible || w < 1 || h < 1 || x < 0 || y < 0) {
    gtk_widget_set_visible(area, FALSE);
    return;
  }
  gtk_widget_set_margin_start(area, (int)x);
  gtk_widget_set_margin_top(area, (int)y);
  gtk_widget_set_size_request(area, (int)w, (int)h);
  gtk_widget_set_visible(area, TRUE);
  if (!started) {
    started = 1;
    uint16_t cols = (uint16_t)(w / cell_w);
    uint16_t rows = (uint16_t)(h / cell_h);
    if (cols < 2) cols = 2;
    if (rows < 1) rows = 1;
    if (tc_start(cols, rows, child_argv) != 0) {
      fprintf(stderr, "terminal: could not start %s\n", child_argv[0]);
      exited = 1;
      gtk_widget_set_visible(area, FALSE);
      return;
    }
    running = 1;
    g_unix_fd_add(tc_fd(), G_IO_IN | G_IO_HUP | G_IO_ERR, on_pty, NULL);
  }
  gtk_widget_grab_focus(area);
}
