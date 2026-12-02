/* The keys, the mouse, the clipboard and the input method of a view: the engine's GTK side of its input. */
#include "engine_internal.h"

namespace vibe_engine {

constexpr int kWheelPixelsPerNotch = 40;

std::set<EngineView*> g_live_views;

// Windows virtual-key code for a GDK keyval (0 when unknown).
int vk_for_keyval(guint k) {
  if (k >= 'a' && k <= 'z') return static_cast<int>('A' + (k - 'a'));
  if (k >= 'A' && k <= 'Z') return static_cast<int>(k);
  if (k >= '0' && k <= '9') return static_cast<int>(k);
  if (k >= GDK_KEY_KP_0 && k <= GDK_KEY_KP_9) return 0x60 + static_cast<int>(k - GDK_KEY_KP_0);
  if (k >= GDK_KEY_F1 && k <= GDK_KEY_F12) return 0x70 + static_cast<int>(k - GDK_KEY_F1);
  switch (k) {
    case GDK_KEY_space: return 0x20;
    case GDK_KEY_Return:
    case GDK_KEY_KP_Enter: return 0x0D;
    case GDK_KEY_Tab:
    case GDK_KEY_ISO_Left_Tab: return 0x09;
    case GDK_KEY_BackSpace: return 0x08;
    case GDK_KEY_Delete: return 0x2E;
    case GDK_KEY_Insert: return 0x2D;
    case GDK_KEY_Escape: return 0x1B;
    case GDK_KEY_Left: return 0x25;
    case GDK_KEY_Up: return 0x26;
    case GDK_KEY_Right: return 0x27;
    case GDK_KEY_Down: return 0x28;
    case GDK_KEY_Home: return 0x24;
    case GDK_KEY_End: return 0x23;
    case GDK_KEY_Page_Up: return 0x21;
    case GDK_KEY_Page_Down: return 0x22;
    case GDK_KEY_Shift_L:
    case GDK_KEY_Shift_R: return 0x10;
    case GDK_KEY_Control_L:
    case GDK_KEY_Control_R: return 0x11;
    case GDK_KEY_Alt_L:
    case GDK_KEY_Alt_R: return 0x12;
    case GDK_KEY_minus: return 0xBD;
    case GDK_KEY_equal: return 0xBB;
    case GDK_KEY_comma: return 0xBC;
    case GDK_KEY_period: return 0xBE;
    case GDK_KEY_slash: return 0xBF;
    case GDK_KEY_semicolon: return 0xBA;
    case GDK_KEY_apostrophe: return 0xDE;
    case GDK_KEY_bracketleft: return 0xDB;
    case GDK_KEY_bracketright: return 0xDD;
    case GDK_KEY_backslash: return 0xDC;
    case GDK_KEY_grave: return 0xC0;
    default: break;
  }
  return 0;
}


void send_mouse_button(EngineView* v, guint gdk_button, bool up, int count, double x, double y, guint state) {
  CefRefPtr<CefBrowserHost> host = engine_view_host(v);
  if (!host) return;
  cef_mouse_button_type_t btn = gdk_button == 2 ? MBT_MIDDLE : (gdk_button == 3 ? MBT_RIGHT : MBT_LEFT);
  CefMouseEvent me;
  me.x = static_cast<int>(x);
  me.y = static_cast<int>(y);
  me.modifiers = cef_modifiers(state);
  if (!up) {
    if (btn == MBT_LEFT) me.modifiers |= EVENTFLAG_LEFT_MOUSE_BUTTON;
    else if (btn == MBT_MIDDLE) me.modifiers |= EVENTFLAG_MIDDLE_MOUSE_BUTTON;
    else me.modifiers |= EVENTFLAG_RIGHT_MOUSE_BUTTON;
  }
  v->pointer_x = x;
  v->pointer_y = y;
  host->SendMouseClickEvent(me, btn, up, count);
}

void send_mouse_move(EngineView* v, double x, double y, guint state, bool leave) {
  CefRefPtr<CefBrowserHost> host = engine_view_host(v);
  if (!host) return;
  CefMouseEvent me;
  me.x = static_cast<int>(x);
  me.y = static_cast<int>(y);
  me.modifiers = cef_modifiers(state);
  v->pointer_x = x;
  v->pointer_y = y;
  host->SendMouseMoveEvent(me, leave);
}

// The key itself: a key-down or a key-up (the page sees the key, not the text it types).
void send_raw_key(EngineView* v, guint keyval, guint keycode, guint state, bool down) {
  CefRefPtr<CefBrowserHost> host = engine_view_host(v);
  if (!host) return;
  CefKeyEvent e;
  e.size = sizeof(e);
  e.windows_key_code = vk_for_keyval(keyval);
  if (!e.windows_key_code) {
    guint32 uc = gdk_keyval_to_unicode(keyval);
    if (uc && uc < 0x7f) e.windows_key_code = static_cast<int>(uc);
  }
  e.native_key_code = static_cast<int>(keycode);
  e.modifiers = cef_modifiers(state);
  e.is_system_key = false;
  e.focus_on_editable_field = false;
  e.type = down ? KEYEVENT_RAWKEYDOWN : KEYEVENT_KEYUP;
  host->SendKeyEvent(e);
}

// The text a key types: a CHAR event, unless a Ctrl or Alt chord (those are shortcuts, not text).
void send_text(EngineView* v, guint keyval, guint keycode, guint state) {
  CefRefPtr<CefBrowserHost> host = engine_view_host(v);
  if (!host) return;
  guint32 uc = gdk_keyval_to_unicode(keyval);
  bool chord = (state & (GDK_CONTROL_MASK | GDK_ALT_MASK)) != 0;
  if (!uc || chord || !((uc >= 0x20 || uc == 0x09 || uc == 0x0D || uc == 0x08) && uc != 0x7f && uc < 0xFFFF)) return;
  CefKeyEvent e;
  e.size = sizeof(e);
  e.windows_key_code = static_cast<int>(uc);
  e.native_key_code = static_cast<int>(keycode);
  e.modifiers = cef_modifiers(state);
  e.is_system_key = false;
  e.focus_on_editable_field = false;
  e.type = KEYEVENT_CHAR;
  e.character = static_cast<char16_t>(uc);
  e.unmodified_character = static_cast<char16_t>(uc);
  host->SendKeyEvent(e);
}

void send_key(EngineView* v, guint keyval, guint keycode, guint state, bool down) {
  send_raw_key(v, keyval, keycode, state, down);
  if (down) send_text(v, keyval, keycode, state);
}

void on_press(GtkGestureClick* g, gint n, gdouble x, gdouble y, gpointer user) {
  EngineView* v = static_cast<EngineView*>(user);
  guint button = gtk_gesture_single_get_current_button(GTK_GESTURE_SINGLE(g));
  guint state = gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(g));
  if (gtk_widget_get_focusable(v->widget)) gtk_widget_grab_focus(v->widget);
  send_mouse_button(v, button, false, n, x, y, state);
}

void on_release(GtkGestureClick* g, gint n, gdouble x, gdouble y, gpointer user) {
  EngineView* v = static_cast<EngineView*>(user);
  guint button = gtk_gesture_single_get_current_button(GTK_GESTURE_SINGLE(g));
  guint state = gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(g));
  send_mouse_button(v, button, true, n, x, y, state);
}

void on_motion(GtkEventControllerMotion* c, gdouble x, gdouble y, gpointer user) {
  EngineView* v = static_cast<EngineView*>(user);
  send_mouse_move(v, x, y, gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(c)), false);
}

void on_enter(GtkEventControllerMotion* c, gdouble x, gdouble y, gpointer user) {
  on_motion(c, x, y, user);
}

void on_leave(GtkEventControllerMotion* c, gpointer user) {
  EngineView* v = static_cast<EngineView*>(user);
  send_mouse_move(v, v->pointer_x, v->pointer_y, gtk_event_controller_get_current_event_state(GTK_EVENT_CONTROLLER(c)),
                  true);
}

gboolean on_scroll(GtkEventControllerScroll*, gdouble dx, gdouble dy, gpointer user) {
  EngineView* v = static_cast<EngineView*>(user);
  CefRefPtr<CefBrowserHost> host = engine_view_host(v);
  if (!host) return TRUE;
  // GTK reports notches (or fractions for touchpads); CEF wants pixels, positive y is up.
  v->wheel_x += -dx * kWheelPixelsPerNotch;
  v->wheel_y += -dy * kWheelPixelsPerNotch;
  int ix = static_cast<int>(v->wheel_x), iy = static_cast<int>(v->wheel_y);
  v->wheel_x -= ix;
  v->wheel_y -= iy;
  if (ix == 0 && iy == 0) return TRUE;
  CefMouseEvent me;
  me.x = static_cast<int>(v->pointer_x);
  me.y = static_cast<int>(v->pointer_y);
  me.modifiers = 0;
  host->SendMouseWheelEvent(me, ix, iy);
  return TRUE;
}

// ---- the clipboard: Ctrl+C, Ctrl+X, Ctrl+V and the menu's Copy, Cut and Paste use GTK's clipboard. On Wayland Chromium
// cannot write the clipboard for a key press that came through this view ("No serial found for selection"), so the
// selection is read with a script and put on GTK's clipboard, and a paste reads GTK's clipboard into the focused field.

// A JavaScript string literal for text (JSON escapes, which JavaScript reads the same way).
std::string js_literal(const char* s) {
  std::string out = "\"";
  for (const unsigned char* p = reinterpret_cast<const unsigned char*>(s); *p; p++) {
    switch (*p) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (*p < 0x20) {
          char esc[8];
          snprintf(esc, sizeof esc, "\\u%04x", *p);
          out += esc;
        } else {
          out += static_cast<char>(*p);
        }
    }
  }
  return out + "\"";
}

// The text selected: in a focused field its selected part (never a password), else the page's selection.
// One frame's share of a copy: its selected text (or the value of its focused field), marked "F" when the frame has
// the focus. A frame with no text returns "".
const char* kCopyFrameScript =
    "(function(){var f=document.hasFocus()?'F':'N';var a=document.activeElement,t;"
    "if(a&&(a.tagName==='INPUT'||a.tagName==='TEXTAREA')){if(a.type==='password')return '';"
    "t=a.value.substring(a.selectionStart,a.selectionEnd);}else t=String(window.getSelection());"
    "return t?f+t:'';})()";

// A copy asks every frame of the page: a selection can sit in an iframe, which the main frame's script cannot see.
// The frame that has the focus (where the user selected) gives its text; a frame without the focus only when none
// has. Each answer starts with "F" (has the focus) or "N"; a frame with no text answers nothing.
struct CopyJob {
  GdkClipboard* clipboard;
  int waiting;
  bool done;
  char* fallback;
  EngineView* view;
  bool cut;  // a cut: once the text is copied, the page's own Delete removes the selection
};

// The selection is removed the way the user removes it: a Delete key press, which every editor handles (a field, a web
// app's editor, one inside a shadow root). It is sent only after the copy has read the selection.
void delete_selection(EngineView* v) {
  if (g_live_views.count(v) == 0) return;
  send_raw_key(v, GDK_KEY_Delete, 119, 0, true);
  send_raw_key(v, GDK_KEY_Delete, 119, 0, false);
}

void on_copy_frame(void* user, const char* result, const char* error) {
  CopyJob* job = static_cast<CopyJob*>(user);
  if (!job->done && !error && result && *result) {
    if (result[0] == 'F') {
      gdk_clipboard_set_text(job->clipboard, result + 1);
      job->done = true;
      if (job->cut) delete_selection(job->view);
    } else if (!job->fallback) {
      job->fallback = g_strdup(result + 1);
    }
  }
  if (--job->waiting == 0) {
    if (!job->done && job->fallback) {
      gdk_clipboard_set_text(job->clipboard, job->fallback);
      if (job->cut) delete_selection(job->view);
    }
    g_free(job->fallback);
    g_object_unref(job->clipboard);
    delete job;
  }
}

void on_ignore_done(void*, const char*, const char*) {}

// Runs an expression of the engine's own scripts in a frame. It is not handed to eval: a page whose Content-Security-
// Policy forbids eval would refuse it, and then copy, cut, paste and Space would do nothing on that page.
void run_in_frame(EngineView* v, CefRefPtr<CefFrame> frame, const std::string& expr,
                  void (*done)(void*, const char*, const char*), void* user) {
  ViewClient* c = v->client.get();
  int64_t id = c->next_eval++;
  c->evals[id] = PendingEval{done, user};
  frame->ExecuteJavaScript(CefString(eval_inline_wrapper(id, expr)), CefString("vibe://eval"), 0);
}

void run_in_main(EngineView* v, const std::string& expr, void (*done)(void*, const char*, const char*), void* user) {
  if (!v->client || !v->client->browser || !v->client->browser->GetMainFrame()) {
    if (done) done(user, nullptr, "the page is not ready");
    return;
  }
  run_in_frame(v, v->client->browser->GetMainFrame(), expr, done, user);
}

// A space key waiting for the page's answer (see on_key_pressed).
struct SpaceKey {
  EngineView* view;
  guint keycode;
  guint state;
};

// The space key: when a field or a button has the focus the page takes the space as text (or a click); otherwise
// the page scrolls by a screen. The scripts return "field" or "page".
const char* kSpaceScript =
    "(function(){var a=document.activeElement;"
    "if(a&&(a.isContentEditable||/^(INPUT|TEXTAREA|SELECT|BUTTON)$/.test(a.tagName)))return 'field';"
    "window.scrollBy(0,window.innerHeight*0.875);return 'page';})()";
const char* kSpaceBackScript =
    "(function(){var a=document.activeElement;"
    "if(a&&(a.isContentEditable||/^(INPUT|TEXTAREA|SELECT|BUTTON)$/.test(a.tagName)))return 'field';"
    "window.scrollBy(0,-window.innerHeight*0.875);return 'page';})()";

// The space's answer: a field or a button takes the space as text, the page has scrolled already.
void on_space_done(void* user, const char* result, const char* error) {
  SpaceKey* sk = static_cast<SpaceKey*>(user);
  if (!error && result && strcmp(result, "field") == 0 && g_live_views.count(sk->view)) {
    send_text(sk->view, GDK_KEY_space, sk->keycode, sk->state);
  }
  delete sk;
}

// The last key press the view saw, when it was a space: the input method takes the key before the view's own
// controller does, so the space is recorded by a controller that has no input method (see track_keys).
static guint g_space_keycode = 0;
static GdkModifierType g_space_state = (GdkModifierType)0;

static gboolean on_key_seen(GtkEventControllerKey*, guint keyval, guint keycode, GdkModifierType state, gpointer) {
  g_space_keycode = keyval == GDK_KEY_space ? keycode : 0;
  g_space_state = state;
  return FALSE;
}

// The view's key events, seen before its input method takes them. It only records: the events go on as before.
void track_keys(GtkWidget* area) {
  GtkEventController* seen = gtk_event_controller_key_new();
  gtk_event_controller_set_propagation_phase(seen, GTK_PHASE_CAPTURE);
  g_signal_connect(seen, "key-pressed", G_CALLBACK(on_key_seen), nullptr);
  gtk_widget_add_controller(area, seen);
}

// A space key press: the key goes to the page, and the page decides (see on_space_done) what the space does.
void space_key(EngineView* v, guint keycode, guint state) {
  send_raw_key(v, GDK_KEY_space, keycode, state, true);
  SpaceKey* sk = new SpaceKey{v, keycode, state};
  run_in_main(v, (state & GDK_SHIFT_MASK) ? kSpaceBackScript : kSpaceScript, on_space_done, sk);
}



// Copies the selection of the view to GTK's clipboard, and removes it too when cut.
void clipboard_copy(EngineView* v, bool cut) {
  if (!v || !v->widget || !v->client || !v->client->browser) return;
  CefRefPtr<CefBrowser> browser = v->client->browser;
  std::vector<CefString> ids;
  browser->GetFrameIdentifiers(ids);
  std::vector<CefRefPtr<CefFrame>> frames;
  for (const CefString& id : ids) {
    CefRefPtr<CefFrame> frame = browser->GetFrameByIdentifier(id);
    if (frame && frame->IsValid()) frames.push_back(frame);
  }
  if (!frames.empty()) {
    CopyJob* job = new CopyJob{gtk_widget_get_clipboard(v->widget), static_cast<int>(frames.size()), false, nullptr, v, cut};
    g_object_ref(job->clipboard);
    for (CefRefPtr<CefFrame> frame : frames) {
      run_in_frame(v, frame, kCopyFrameScript, on_copy_frame, job);
    }
  }
}

// The views that exist now. A paste read is answered later, and its view may have been closed by then.

void on_paste_read(GObject* source, GAsyncResult* res, gpointer user) {
  EngineView* v = static_cast<EngineView*>(user);
  GError* err = nullptr;
  char* text = gdk_clipboard_read_text_finish(GDK_CLIPBOARD(source), res, &err);
  if (err) {
    g_error_free(err);
    return;
  }
  if (!text) return;
  if (g_live_views.count(v) == 0) {
    g_free(text);
    return;
  }
  // The focused element, looked into shadow roots (a web app's editor often sits in one: its host has the focus, not the
  // editor). A field gets the text directly; an editor gets a paste event carrying it, which the editor reads as a paste
  // (rich editors take it from there), and the text is inserted when the editor does not take the event itself.
  std::string script =
      "(function(t){var a=document.activeElement;"
      "while(a&&a.shadowRoot&&a.shadowRoot.activeElement)a=a.shadowRoot.activeElement;"
      "if(!a)return 0;"
      "if(a.tagName==='INPUT'||a.tagName==='TEXTAREA'){var s=a.selectionStart,e=a.selectionEnd;"
      "a.setRangeText(t,s,e,'end');a.dispatchEvent(new Event('input',{bubbles:true}));return 1;}"
      "if(a.isContentEditable){var dt=new DataTransfer();dt.setData('text/plain',t);"
      "var ev=new ClipboardEvent('paste',{clipboardData:dt,bubbles:true,cancelable:true});a.dispatchEvent(ev);"
      "if(!ev.defaultPrevented)document.execCommand('insertText',false,t);return 1;}return 0;})(" +
      js_literal(text) + ")";
  g_free(text);
  run_in_main(v, script, on_ignore_done, nullptr);
}

// The clipboard holds an image and no text: the page gets it as a paste event whose clipboardData carries the image as
// a file, which is how a browser gives an image to a page's own paste handler.
void on_image_read(GObject* source, GAsyncResult* res, gpointer user) {
  EngineView* v = static_cast<EngineView*>(user);
  GError* err = nullptr;
  GdkTexture* tex = gdk_clipboard_read_texture_finish(GDK_CLIPBOARD(source), res, &err);
  if (err) {
    g_error_free(err);
    return;
  }
  if (!tex) return;
  if (g_live_views.count(v) == 0) {
    g_object_unref(tex);
    return;
  }
  GBytes* png = gdk_texture_save_to_png_bytes(tex);
  g_object_unref(tex);
  gsize len = 0;
  const guchar* data = static_cast<const guchar*>(g_bytes_get_data(png, &len));
  gchar* b64 = g_base64_encode(data, len);
  g_bytes_unref(png);
  std::string script =
      "(function(b){var a=document.activeElement||document.body;var s=atob(b);var u=new Uint8Array(s.length);"
      "for(var i=0;i<s.length;i++)u[i]=s.charCodeAt(i);var dt=new DataTransfer();"
      "dt.items.add(new File([u],'pasted.png',{type:'image/png'}));"
      "a.dispatchEvent(new ClipboardEvent('paste',{clipboardData:dt,bubbles:true,cancelable:true}));return 1;})('" +
      std::string(b64) + "')";
  g_free(b64);
  run_in_main(v, script, on_ignore_done, nullptr);
}

void clipboard_paste(EngineView* v) {
  if (!v || !v->widget) return;
  GdkClipboard* cb = gtk_widget_get_clipboard(v->widget);
  GdkContentFormats* formats = gdk_clipboard_get_formats(cb);
  // An image copied by itself carries no text: its formats are image types (PNG on X11 and Wayland alike).
  bool has_text = gdk_content_formats_contain_gtype(formats, G_TYPE_STRING) ||
                  gdk_content_formats_contain_mime_type(formats, "text/plain") ||
                  gdk_content_formats_contain_mime_type(formats, "text/plain;charset=utf-8") ||
                  gdk_content_formats_contain_mime_type(formats, "UTF8_STRING");
  bool has_image = gdk_content_formats_contain_gtype(formats, GDK_TYPE_TEXTURE) ||
                   gdk_content_formats_contain_mime_type(formats, "image/png");
  if (!has_text && has_image) {
    gdk_clipboard_read_texture_async(cb, nullptr, on_image_read, v);
    return;
  }
  gdk_clipboard_read_text_async(cb, nullptr, on_paste_read, v);
}

gboolean on_key_pressed(GtkEventControllerKey*, guint keyval, guint keycode, GdkModifierType state, gpointer user) {
  EngineView* v = static_cast<EngineView*>(user);
  if ((state & GDK_CONTROL_MASK) && !(state & (GDK_SHIFT_MASK | GDK_ALT_MASK))) {
    switch (gdk_keyval_to_lower(keyval)) {
      case 'c': clipboard_copy(v, false); return TRUE;
      case 'x': clipboard_copy(v, true); return TRUE;
      case 'v': clipboard_paste(v); return TRUE;
      default: break;
    }
  }
  if (keyval == GDK_KEY_space && !(state & GDK_CONTROL_MASK) && !(state & GDK_ALT_MASK)) {
    space_key(v, keycode, state);
    return TRUE;
  }
  send_key(v, keyval, keycode, state, true);
  return TRUE;  // the page gets every other key while the view has focus
}

void on_key_released(GtkEventControllerKey*, guint keyval, guint keycode, GdkModifierType state, gpointer user) {
  send_key(static_cast<EngineView*>(user), keyval, keycode, state, false);
}

void on_focus_enter(GtkEventControllerFocus*, gpointer user) {
  EngineView* v = static_cast<EngineView*>(user);
  CefRefPtr<CefBrowserHost> host = engine_view_host(v);
  if (host) host->SetFocus(true);
  if (v->im) gtk_im_context_focus_in(v->im);
}

void on_focus_leave(GtkEventControllerFocus*, gpointer user) {
  EngineView* v = static_cast<EngineView*>(user);
  CefRefPtr<CefBrowserHost> host = engine_view_host(v);
  if (host) host->SetFocus(false);
  if (v->im) gtk_im_context_focus_out(v->im);
}

// Length of the UTF-8 text [s, end) in UTF-16 units, which is what CEF counts composition ranges in.
uint32_t utf16_units(const char* s, const char* end) {
  uint32_t n = 0;
  for (; s < end; s = g_utf8_next_char(s)) n += g_utf8_get_char(s) > 0xFFFF ? 2 : 1;  // above the BMP: a surrogate pair
  return n;
}

// The input method is composing: CEF shows the text as an underlined composition at the caret.
void on_im_preedit_changed(GtkIMContext* im, gpointer user) {
  EngineView* v = static_cast<EngineView*>(user);
  CefRefPtr<CefBrowserHost> host = engine_view_host(v);
  char* text = nullptr;
  PangoAttrList* attrs = nullptr;
  int cursor = -1;  // in characters
  gtk_im_context_get_preedit_string(im, &text, &attrs, &cursor);
  if (attrs) pango_attr_list_unref(attrs);
  if (host) {
    if (text && *text) {
      uint32_t len = utf16_units(text, text + strlen(text));
      uint32_t caret = len;
      if (cursor >= 0) {
        const char* at = g_utf8_offset_to_pointer(text, cursor);
        caret = utf16_units(text, at);
      }
      std::vector<CefCompositionUnderline> underlines(1);
      underlines[0].range = CefRange(0, len);
      underlines[0].color = 0xFF000000;
      underlines[0].background_color = 0;
      underlines[0].thick = 0;
      underlines[0].style = CEF_CUS_SOLID;
      host->ImeSetComposition(CefString(text), underlines, CefRange(UINT32_MAX, UINT32_MAX),
                              CefRange(caret, caret));
    } else {
      host->ImeCancelComposition();
    }
  }
  g_free(text);
}

void on_im_preedit_end(GtkIMContext*, gpointer user) {
  CefRefPtr<CefBrowserHost> host = engine_view_host(static_cast<EngineView*>(user));
  if (host) host->ImeCancelComposition();
}

// The input method finished a character or word: it goes to the page as typed text.
void on_im_commit(GtkIMContext*, const char* text, gpointer user) {
  EngineView* v = static_cast<EngineView*>(user);
  // An input method (IBus) takes the space key and passes it on as text: then the page never sees a key press, and
  // does not scroll. A lone space is the space key, as the view last saw it (see on_key_seen).
  if (text && strcmp(text, " ") == 0) {
    // The space's keycode is 65 on X11 and Wayland alike, when the view did not see the press itself.
    const guint keycode = g_space_keycode ? g_space_keycode : 65;
    space_key(v, keycode, g_space_state);
    g_space_keycode = 0;
    return;
  }
  CefRefPtr<CefBrowserHost> host = engine_view_host(v);
  if (host && text && *text) host->ImeCommitText(CefString(text), CefRange(UINT32_MAX, UINT32_MAX), 0);
}


}  // namespace vibe_engine
