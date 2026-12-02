/*
 * The terminal panel on Windows: a child window of the app's window, drawn with GDI. It draws the screen that
 * termcore.zig keeps (libghostty-vt on a ConPTY) and sends keys, clicks and wheel input back to it. The GTK panel
 * (plugin.c) is the same plugin on Linux: the same termcore, the same key and mouse encoding, another view.
 *
 * Not in this version: kitty graphics (images are not drawn), input methods (composed text), the app's own keys
 * (F11 and Ctrl+Shift+arrows, which the GTK panel passes to the page), and herdr (it is not built for Windows: the
 * panel runs PowerShell unless the command says otherwise).
 */
#define UNICODE
#define _UNICODE
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vibe_plugin.h"

#define WM_APP_PTY (WM_APP + 7)
#define FONT_HEIGHT (-16) /* 12 pt at 96 dpi, as the GTK panel's IBM Plex Mono 12 */

/* ---- the termcore API (termcore.zig) ---- */

typedef struct {
  uint32_t cp;
  uint8_t fg[3], bg[3];
  uint8_t flags; /* 1 bold, 2 italic, 4 underline, 8 inverse, 16 strikethrough, 32 faint */
  uint8_t wide;  /* 0 narrow, 1 wide, 2 spacer tail */
} TcCell;

typedef struct {
  uint16_t cols, rows;
  TcCell *cells;
  uint8_t fg[3], bg[3];
  uint8_t cursor_visible;
  uint16_t cursor_x, cursor_y;
} TcFrame;

int tc_start(uint16_t cols, uint16_t rows, char **argv);
int tc_pump(void);
int tc_exited(void);
void tc_write(const uint8_t *data, size_t len);
void tc_resize(uint16_t cols, uint16_t rows);
void tc_scroll(int32_t delta);
int tc_mouse_tracking(void);
void tc_paste(char *text, size_t len);
void tc_snapshot(TcFrame *out);
void tc_set_cell_px(uint32_t w, uint32_t h);
void tc_set_notify(void (*f)(void));
void tc_mouse(int action, int button, uint16_t mods, int any_held, float x, float y, uint32_t width, uint32_t height);
int tc_key(uint32_t evdev, int action, uint16_t mods, uint16_t consumed, const char *utf8, size_t utf8_len, uint32_t unshifted);

/* PNG decoding is for kitty graphics, which this panel does not draw yet: nothing decodes. */
uint8_t *vibe_png_decode(const uint8_t *data, size_t len, uint32_t *width, uint32_t *height) {
  (void)data; (void)len; (void)width; (void)height;
  return NULL;
}
void vibe_png_free(void *pixels) { free(pixels); }

/* ---- state ---- */

static const vibe_host *host = NULL;
static HWND g_panel = NULL;      /* the child window */
static HFONT g_fonts[4];         /* regular, bold, italic, bold italic */
static int g_cell_w = 10, g_cell_h = 20;
static char *g_argv_copy[16];    /* the command, copied; NULL-terminated */
static int g_started = 0;        /* the child was started (on the first visible frame) */
static int g_running = 0;        /* the child is running (its output is pumped) */
static int g_exited = 0;
static int g_focused = 0;
static double g_wheel_acc = 0;
static int g_pressed_button = 0;
static int g_skip_char = 0;      /* the next WM_CHAR is the text of a key already sent (or the paste's control code) */
static unsigned char g_key_down[256]; /* keys the panel has pressed (by scan code), so a repeat and a release are known */
static WCHAR g_high_surrogate = 0;

/* ---- host and panel creation ---- */

static void on_pty_notify(void) {
  if (g_panel) PostMessageW(g_panel, WM_APP_PTY, 0, 0);
}

static HFONT make_font(int bold, int italic) {
  return CreateFontW(FONT_HEIGHT, 0, 0, 0, bold ? FW_BOLD : FW_NORMAL, italic, 0, 0, DEFAULT_CHARSET,
                     OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas");
}

static void measure_cells(HDC dc) {
  TEXTMETRICW tm;
  SIZE m;
  SelectObject(dc, g_fonts[0]);
  GetTextMetricsW(dc, &tm);
  GetTextExtentPoint32W(dc, L"M", 1, &m);
  g_cell_w = m.cx > 0 ? m.cx : 10;
  g_cell_h = tm.tmHeight > 0 ? tm.tmHeight : 20;
}

static COLORREF rgb3(const uint8_t c[3]) { return RGB(c[0], c[1], c[2]); }

/* ---- drawing ---- */

/* The colours of one cell as drawn: inverse swaps, faint mixes the text half-way into the background. */
static void cell_colors(const TcCell *c, const TcFrame *f, COLORREF *fg, COLORREF *bg) {
  uint8_t fc[3] = {c->fg[0], c->fg[1], c->fg[2]};
  uint8_t bc[3] = {c->bg[0], c->bg[1], c->bg[2]};
  if (c->flags & 8) {
    memcpy(fc, c->bg, 3);
    memcpy(bc, c->fg, 3);
  }
  if (c->flags & 32) {
    for (int i = 0; i < 3; i++) fc[i] = (uint8_t)((fc[i] + bc[i]) / 2);
  }
  (void)f;
  *fg = rgb3(fc);
  *bg = rgb3(bc);
}

static int run_font(const TcCell *c) { return ((c->flags & 1) ? 1 : 0) + ((c->flags & 2) ? 2 : 0); }

static void paint_screen(HDC dc, int width, int height) {
  TcFrame f;
  tc_snapshot(&f);
  HBRUSH back = CreateSolidBrush(rgb3(f.bg));
  RECT all = {0, 0, width, height};
  FillRect(dc, &all, back);
  DeleteObject(back);
  SetBkMode(dc, OPAQUE);

  for (int y = 0; y < f.rows; y++) {
    const TcCell *row = f.cells + (size_t)y * f.cols;
    int top = y * g_cell_h;
    int x = 0;
    while (x < f.cols) {
      const TcCell *first = &row[x];
      if (first->wide == 2) { /* the right half of a wide cell: drawn with its left half */
        x++;
        continue;
      }
      COLORREF fg, bg;
      cell_colors(first, &f, &fg, &bg);
      int font = run_font(first);
      int underline = (first->flags & 4) != 0;
      int strike = (first->flags & 16) != 0;
      /* a run: the cells after this one that look the same and are narrow (a wide cell stands alone) */
      WCHAR text[512];
      int n = 0;
      int end = x;
      while (end < f.cols && n < 500) {
        const TcCell *c = &row[end];
        if (c->wide == 2) break;
        COLORREF cfg, cbg;
        cell_colors(c, &f, &cfg, &cbg);
        if (cfg != fg || cbg != bg || run_font(c) != font || ((c->flags & 4) != 0) != underline || ((c->flags & 16) != 0) != strike) break;
        if (end > x && (first->wide == 1 || c->wide == 1)) break;
        uint32_t cp = c->cp ? c->cp : ' ';
        if (cp >= 0x10000) {
          cp -= 0x10000;
          text[n++] = (WCHAR)(0xD800 + (cp >> 10));
          text[n++] = (WCHAR)(0xDC00 + (cp & 0x3FF));
        } else {
          text[n++] = (WCHAR)cp;
        }
        end++;
        if (first->wide == 1) break; /* a wide cell is one glyph */
      }
      int left = x * g_cell_w;
      int right = end * g_cell_w;
      if (bg != rgb3(f.bg)) {
        RECT r = {left, top, right, top + g_cell_h};
        HBRUSH b = CreateSolidBrush(bg);
        FillRect(dc, &r, b);
        DeleteObject(b);
      }
      SelectObject(dc, g_fonts[font]);
      SetTextColor(dc, fg);
      SetBkMode(dc, TRANSPARENT);
      TextOutW(dc, left, top, text, n);
      SetBkMode(dc, OPAQUE);
      if (underline) {
        HPEN pen = CreatePen(PS_SOLID, 1, fg);
        HGDIOBJ old = SelectObject(dc, pen);
        MoveToEx(dc, left, top + g_cell_h - 2, NULL);
        LineTo(dc, right, top + g_cell_h - 2);
        SelectObject(dc, old);
        DeleteObject(pen);
      }
      if (strike) {
        HPEN pen = CreatePen(PS_SOLID, 1, fg);
        HGDIOBJ old = SelectObject(dc, pen);
        MoveToEx(dc, left, top + g_cell_h / 2, NULL);
        LineTo(dc, right, top + g_cell_h / 2);
        SelectObject(dc, old);
        DeleteObject(pen);
      }
      x = end;
    }
  }

  /* the cursor: a block when the panel has the focus, an outline otherwise */
  if (f.cursor_visible && f.cursor_x < f.cols && f.cursor_y < f.rows) {
    RECT r = {f.cursor_x * g_cell_w, f.cursor_y * g_cell_h, (f.cursor_x + 1) * g_cell_w, (f.cursor_y + 1) * g_cell_h};
    if (g_focused) {
      HBRUSH b = CreateSolidBrush(rgb3(f.fg));
      FillRect(dc, &r, b);
      DeleteObject(b);
      const TcCell *under = &f.cells[(size_t)f.cursor_y * f.cols + f.cursor_x];
      if (under->cp > 0x20 && under->wide != 2) {
        WCHAR one = (WCHAR)under->cp;
        SelectObject(dc, g_fonts[run_font(under)]);
        SetTextColor(dc, rgb3(f.bg));
        SetBkMode(dc, TRANSPARENT);
        TextOutW(dc, r.left, r.top, &one, 1);
        SetBkMode(dc, OPAQUE);
      }
    } else {
      HBRUSH b = CreateSolidBrush(rgb3(f.fg));
      FrameRect(dc, &r, b);
      DeleteObject(b);
    }
  }
  if (g_exited) {
    SelectObject(dc, g_fonts[0]);
    SetTextColor(dc, rgb3(f.fg));
    SetBkMode(dc, TRANSPARENT);
    const WCHAR *msg = L"[the process has exited]";
    TextOutW(dc, g_cell_w, g_cell_h, msg, (int)wcslen(msg));
    SetBkMode(dc, OPAQUE);
  }
}

static void paint(HWND hwnd) {
  PAINTSTRUCT ps;
  HDC screen = BeginPaint(hwnd, &ps);
  RECT rc;
  GetClientRect(hwnd, &rc);
  int w = rc.right - rc.left, h = rc.bottom - rc.top;
  if (w > 0 && h > 0) {
    /* drawn off screen, then copied: no flicker while the screen is repainted */
    HDC mem = CreateCompatibleDC(screen);
    HBITMAP bmp = CreateCompatibleBitmap(screen, w, h);
    HGDIOBJ old = SelectObject(mem, bmp);
    if (g_running && !g_exited) {
      paint_screen(mem, w, h);
    } else {
      HBRUSH b = CreateSolidBrush(RGB(0x28, 0x2c, 0x34));
      FillRect(mem, &(RECT){0, 0, w, h}, b);
      DeleteObject(b);
    }
    BitBlt(screen, 0, 0, w, h, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
  }
  EndPaint(hwnd, &ps);
}

/* ---- input ---- */

/* libghostty's modifiers: shift 1, ctrl 2, alt 4, super 8. */
static uint16_t current_mods(void) {
  uint16_t m = 0;
  if (GetKeyState(VK_SHIFT) < 0) m |= 1;
  if (GetKeyState(VK_CONTROL) < 0) m |= 2;
  if (GetKeyState(VK_MENU) < 0) m |= 4;
  if (GetKeyState(VK_LWIN) < 0 || GetKeyState(VK_RWIN) < 0) m |= 8;
  return m;
}

/* A key's physical position, as a Linux keycode (evdev), which tc_key takes. Windows gives the PS/2 scan code, the
 * same number for most keys; the extended keys (the navigation block, the right-hand Ctrl and Alt) have their own. */
static int evdev_of(LPARAM lp) {
  int scan = (int)((lp >> 16) & 0xFF);
  int extended = (int)((lp >> 24) & 1);
  if (!extended) return scan;
  switch (scan) {
    case 0x1C: return 96;   /* keypad enter */
    case 0x1D: return 97;   /* right ctrl */
    case 0x35: return 98;   /* keypad / */
    case 0x37: return 99;   /* print screen */
    case 0x38: return 100;  /* right alt */
    case 0x47: return 102;  /* home */
    case 0x48: return 103;  /* up */
    case 0x49: return 104;  /* page up */
    case 0x4B: return 105;  /* left */
    case 0x4D: return 106;  /* right */
    case 0x4F: return 107;  /* end */
    case 0x50: return 108;  /* down */
    case 0x51: return 109;  /* page down */
    case 0x52: return 110;  /* insert */
    case 0x53: return 111;  /* delete */
    case 0x5B: return 125;  /* left win */
    case 0x5C: return 126;  /* right win */
    case 0x5D: return 127;  /* menu */
    default: return -1;
  }
}

/* The keys that are text (their characters come as WM_CHAR) and the rest, which go to libghostty as keys. */
static int is_text_key(UINT vk) {
  return (vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z') || (vk >= VK_NUMPAD0 && vk <= VK_DIVIDE) ||
         (vk >= VK_OEM_1 && vk <= VK_OEM_102) || vk == VK_SPACE;
}

static void send_key(WPARAM vk, LPARAM lp, int action) {
  int evdev = evdev_of(lp);
  if (evdev < 0) return;
  tc_key((uint32_t)evdev, action, current_mods(), 0, "", 0, 0);
  (void)vk;
}

/* Ctrl+Shift+V: the clipboard's text goes to the program, framed for bracketed paste when the program asked for it. */
static void paste_clipboard(HWND hwnd) {
  if (!OpenClipboard(hwnd)) return;
  HANDLE data = GetClipboardData(CF_UNICODETEXT);
  if (data) {
    const WCHAR *wide = GlobalLock(data);
    if (wide) {
      int n = WideCharToMultiByte(CP_UTF8, 0, wide, -1, NULL, 0, NULL, NULL);
      if (n > 1) {
        char *utf8 = (char *)malloc((size_t)n);
        if (utf8) {
          WideCharToMultiByte(CP_UTF8, 0, wide, -1, utf8, n, NULL, NULL);
          tc_paste(utf8, (size_t)(n - 1));
          free(utf8);
        }
      }
      GlobalUnlock(data);
    }
  }
  CloseClipboard();
}

static void on_key_down(HWND hwnd, WPARAM vk, LPARAM lp) {
  int ctrl = GetKeyState(VK_CONTROL) < 0;
  int shift = GetKeyState(VK_SHIFT) < 0;
  int alt = GetKeyState(VK_MENU) < 0;
  if (vk == 'V' && ctrl && shift && !alt) {
    paste_clipboard(hwnd);
    g_skip_char = 1; /* the control code of the V must not be typed too */
    return;
  }
  if (is_text_key((UINT)vk)) return; /* its character comes as WM_CHAR */
  int scan = (int)((lp >> 16) & 0xFF);
  if (scan < 256) {
    int repeat = g_key_down[scan];
    g_key_down[scan] = 1;
    send_key(vk, lp, repeat ? 2 : 1);
  }
  /* Enter, Backspace, Tab and Escape also make a character: that one is already sent as the key */
  if (vk == VK_RETURN || vk == VK_BACK || vk == VK_TAB || vk == VK_ESCAPE) g_skip_char = 1;
}

static void on_key_up(WPARAM vk, LPARAM lp) {
  if (is_text_key((UINT)vk)) return;
  int scan = (int)((lp >> 16) & 0xFF);
  if (scan >= 256 || !g_key_down[scan]) return; /* a key the panel did not see go down */
  g_key_down[scan] = 0;
  send_key(vk, lp, 0);
}

static void on_char(WCHAR ch) {
  if (g_skip_char) {
    g_skip_char = 0;
    return;
  }
  if (!g_running) return;
  /* a surrogate pair: the high half waits for the low one */
  if (ch >= 0xD800 && ch <= 0xDBFF) {
    g_high_surrogate = ch;
    return;
  }
  WCHAR pair[2];
  int n = 0;
  if (ch >= 0xDC00 && ch <= 0xDFFF) {
    if (!g_high_surrogate) return;
    pair[n++] = g_high_surrogate;
    pair[n++] = ch;
    g_high_surrogate = 0;
  } else {
    g_high_surrogate = 0;
    pair[n++] = ch;
  }
  char utf8[16];
  int len = WideCharToMultiByte(CP_UTF8, 0, pair, n, utf8, sizeof utf8, NULL, NULL);
  if (len <= 0) return;
  /* Alt sends the character after an Escape (not AltGr, which is Ctrl+Alt and makes a character) */
  int alt = GetKeyState(VK_MENU) < 0 && !(GetKeyState(VK_CONTROL) < 0);
  if (alt && ch >= 0x20) {
    uint8_t esc = 0x1b;
    tc_write(&esc, 1);
  }
  /* a control code the keys did not send (Ctrl+letter) goes as it is */
  tc_write((const uint8_t *)utf8, (size_t)len);
}

/* A mouse report for the program at a pixel position: action 0 press, 1 release, 2 motion. */
static void send_mouse(int action, int button, int x, int y, RECT *rc) {
  int width = rc->right - rc->left, height = rc->bottom - rc->top;
  tc_mouse(action, button, current_mods(), button != 0, (float)x, (float)y, (uint32_t)width, (uint32_t)height);
}

static int button_of(UINT msg) {
  switch (msg) {
    case WM_LBUTTONDOWN: case WM_LBUTTONUP: return 1;
    case WM_RBUTTONDOWN: case WM_RBUTTONUP: return 2;
    case WM_MBUTTONDOWN: case WM_MBUTTONUP: return 3;
    default: return 0;
  }
}

/* Web addresses: a click on one opens it in the app's browser panel (the same rules as the GTK panel). */
static int url_char(uint32_t cp) {
  return cp > 0x20 && cp < 0x7f && !strchr("\"'<>()[]{}`\\|^", (int)cp);
}

static int url_at(int col, int row, char *out, size_t cap) {
  TcFrame f;
  tc_snapshot(&f);
  if (col < 0 || row < 0 || col >= f.cols || row >= f.rows) return 0;
  const TcCell *line = f.cells + (size_t)row * f.cols;
  if (!url_char(line[col].cp)) return 0;
  int left = col, right = col;
  while (left > 0 && url_char(line[left - 1].cp)) left--;
  while (right + 1 < f.cols && url_char(line[right + 1].cp)) right++;
  size_t len = (size_t)(right - left + 1);
  char token[2048];
  if (len >= sizeof token) return 0;
  for (size_t i = 0; i < len; i++) token[i] = (char)line[left + i].cp;
  token[len] = 0;
  char *start = strstr(token, "https://");
  if (!start) start = strstr(token, "http://");
  if (!start) return 0;
  size_t n = strlen(start);
  while (n > 0 && strchr(".,;:!?", start[n - 1])) n--;
  size_t scheme_len = (size_t)(strstr(start, "://") - start) + 3;
  if (n <= scheme_len || n + 1 > cap) return 0;
  memcpy(out, start, n);
  out[n] = 0;
  return 1;
}

static void send_wheel(int button, int count, int x, int y, RECT *rc) {
  for (int i = 0; i < count; i++) send_mouse(0, button, x, y, rc);
}

static void app_open_url(const char *url) {
  if (host && host->abi >= 3 && host->app_open_url) host->app_open_url(url);
}

/* ---- the child ---- */

static void start_child(RECT *rc) {
  int width = rc->right - rc->left, height = rc->bottom - rc->top;
  uint16_t cols = (uint16_t)(width / g_cell_w);
  uint16_t rows = (uint16_t)(height / g_cell_h);
  if (cols < 2) cols = 2;
  if (rows < 1) rows = 1;
  if (tc_start(cols, rows, g_argv_copy) != 0) {
    fprintf(stderr, "terminal: could not start %s\n", g_argv_copy[0]);
    g_exited = 1;
    return;
  }
  g_running = 1;
  tc_set_notify(on_pty_notify);
}

static LRESULT CALLBACK panel_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  RECT rc;
  switch (msg) {
    case WM_ERASEBKGND:
      return 1;
    case WM_PAINT:
      paint(hwnd);
      return 0;
    case WM_APP_PTY: {
      int r = 0;
      do {
        r = tc_pump();
        if (r < 0 || tc_exited()) {
          g_exited = 1;
          InvalidateRect(hwnd, NULL, FALSE);
          return 0;
        }
      } while (r > 0);
      InvalidateRect(hwnd, NULL, FALSE);
      return 0;
    }
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
      if (g_running && !g_exited) on_key_down(hwnd, wp, lp);
      return 0;
    case WM_KEYUP:
    case WM_SYSKEYUP:
      if (g_running && !g_exited) on_key_up(wp, lp);
      return 0;
    case WM_CHAR:
      if (!g_exited) on_char((WCHAR)wp);
      return 0;
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN:
    case WM_MBUTTONDOWN: {
      SetFocus(hwnd);
      SetCapture(hwnd);
      int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
      int button = button_of(msg);
      GetClientRect(hwnd, &rc);
      /* a plain left click on an address opens it, and the click does not go on to the program */
      char url[2048];
      if (button == 1 && !(GetKeyState(VK_CONTROL) < 0) && !(GetKeyState(VK_SHIFT) < 0) && !(GetKeyState(VK_MENU) < 0) &&
          url_at(x / g_cell_w, y / g_cell_h, url, sizeof url)) {
        app_open_url(url);
        return 0;
      }
      g_pressed_button = button;
      if (g_running && !g_exited) send_mouse(0, button, x, y, &rc);
      return 0;
    }
    case WM_LBUTTONUP:
    case WM_RBUTTONUP:
    case WM_MBUTTONUP: {
      ReleaseCapture();
      if (!g_pressed_button) return 0;
      GetClientRect(hwnd, &rc);
      if (g_running && !g_exited) send_mouse(1, g_pressed_button, (short)LOWORD(lp), (short)HIWORD(lp), &rc);
      g_pressed_button = 0;
      return 0;
    }
    case WM_MOUSEMOVE: {
      GetClientRect(hwnd, &rc);
      /* a drag reports the held button; without one the program still gets motion if it asked for all motion */
      if (g_running && !g_exited) send_mouse(2, g_pressed_button, (short)LOWORD(lp), (short)HIWORD(lp), &rc);
      return 0;
    }
    case WM_MOUSEWHEEL: {
      /* one notch is 120 units; the wheel up is a negative amount, as GTK's scroll down is positive */
      int notch = GET_WHEEL_DELTA_WPARAM(wp);
      g_wheel_acc += -(double)notch / 120.0;
      int lines = (int)g_wheel_acc;
      if (lines == 0) return 0;
      g_wheel_acc -= lines;
      GetClientRect(hwnd, &rc);
      POINT p = {(short)LOWORD(lp), (short)HIWORD(lp)};
      ScreenToClient(hwnd, &p);
      if (g_running && !g_exited) {
        if (tc_mouse_tracking()) {
          int count = lines < 0 ? -lines : lines;
          if (count > 50) count = 50;
          send_wheel(lines < 0 ? 4 : 5, count, p.x, p.y, &rc);
        } else {
          tc_scroll(lines);
        }
      }
      InvalidateRect(hwnd, NULL, FALSE);
      return 0;
    }
    case WM_SETFOCUS:
      g_focused = 1;
      InvalidateRect(hwnd, NULL, FALSE);
      return 0;
    case WM_KILLFOCUS:
      g_focused = 0;
      memset(g_key_down, 0, sizeof g_key_down); /* no key stays down while the panel has no focus */
      InvalidateRect(hwnd, NULL, FALSE);
      return 0;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

static int register_class(void) {
  static int registered = 0;
  if (registered) return 0;
  WNDCLASSEXW wc;
  memset(&wc, 0, sizeof wc);
  wc.cbSize = sizeof wc;
  wc.lpfnWndProc = panel_proc;
  wc.hInstance = GetModuleHandleW(NULL);
  wc.hCursor = LoadCursorW(NULL, IDC_IBEAM);
  wc.lpszClassName = L"VibeTerminalPanel";
  if (!RegisterClassExW(&wc)) return -1;
  registered = 1;
  return 0;
}

/* ---- the API the app calls (native_plugins.zig, with the ABI in vibe_plugin.h) ---- */

int vibe_plugin_init(const vibe_host *h) {
  if (!h || h->abi != VIBE_NATIVE_ABI) return -1;
  host = h;
  return 0;
}

int vibe_panel_open(char **argv) {
  if (g_panel) return 0;
  HWND parent = host ? (HWND)host->app_overlay() : NULL;
  if (!parent) return -1;
  /* no command: PowerShell, the user's shell on Windows */
  static char *default_argv[] = {"powershell.exe", "-NoLogo", NULL};
  char **src = (argv && argv[0]) ? argv : default_argv;
  int n = 0;
  while (src[n] && n < 15) {
    g_argv_copy[n] = _strdup(src[n]);
    n++;
  }
  g_argv_copy[n] = NULL;

  if (register_class() != 0) return -1;
  g_fonts[0] = make_font(0, 0);
  g_fonts[1] = make_font(1, 0);
  g_fonts[2] = make_font(0, 1);
  g_fonts[3] = make_font(1, 1);
  HDC dc = GetDC(parent);
  measure_cells(dc);
  ReleaseDC(parent, dc);
  tc_set_cell_px((uint32_t)g_cell_w, (uint32_t)g_cell_h); /* kitty graphics sizes its images in cells of this size */

  g_panel = CreateWindowExW(0, L"VibeTerminalPanel", L"", WS_CHILD | WS_CLIPCHILDREN, 0, 0, 0, 0, parent, NULL,
                            GetModuleHandleW(NULL), NULL);
  if (!g_panel) return -1;
  ShowWindow(g_panel, SW_HIDE);
  return 0;
}

/* The child starts with the first non-empty frame. */
void vibe_panel_frame(double x, double y, double w, double h, int visible) {
  if (!g_panel) return;
  /* a negative position (the pane is partly off the window) cannot be placed: it is hidden instead */
  if (!visible || w < 1 || h < 1 || x < 0 || y < 0) {
    ShowWindow(g_panel, SW_HIDE);
    return;
  }
  MoveWindow(g_panel, (int)x, (int)y, (int)w, (int)h, TRUE);
  ShowWindow(g_panel, SW_SHOW);
  RECT rc = {0, 0, (int)w, (int)h};
  if (!g_started) {
    g_started = 1;
    start_child(&rc);
  } else if (g_running && !g_exited) {
    uint16_t cols = (uint16_t)(rc.right / g_cell_w), rows = (uint16_t)(rc.bottom / g_cell_h);
    if (cols < 2) cols = 2;
    if (rows < 1) rows = 1;
    tc_resize(cols, rows);
  }
  InvalidateRect(g_panel, NULL, FALSE);
  SetFocus(g_panel);
}
