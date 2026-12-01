/*
 * Chromium engine for the Browser plugin: CEF with off-screen rendering into a GTK4 drawing area.
 * The contract is engine.h. Everything here runs on the GTK main thread, which is CEF's UI thread, except
 * where a comment says IO thread. The few callbacks that CEF runs on the IO thread only touch atomics, a
 * mutex-guarded string, or post a task back to the UI thread.
 */
#include <gtk/gtk.h>
#include <cairo.h>
#include <signal.h>
#include <strings.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <unistd.h>
#include <vector>

#include "blocker.h"
#include "engine.h"
#include "include/cef_app.h"
#include "include/cef_browser.h"
#include "include/cef_client.h"
#include "include/cef_command_line.h"
#include "include/cef_context_menu_handler.h"
#include "include/cef_dialog_handler.h"
#include "include/cef_jsdialog_handler.h"
#include "include/cef_display_handler.h"
#include "include/cef_download_handler.h"
#include "include/cef_download_item.h"
#include "include/cef_find_handler.h"
#include "include/cef_life_span_handler.h"
#include "include/cef_load_handler.h"
#include "include/cef_parser.h"
#include "include/cef_permission_handler.h"
#include "include/cef_render_handler.h"
#include "include/cef_render_process_handler.h"
#include "include/cef_request.h"
#include "include/cef_request_context.h"
#include "include/cef_request_handler.h"
#include "include/cef_resource_handler.h"
#include "include/cef_resource_request_handler.h"
#include "include/cef_response.h"
#include "include/cef_response_filter.h"
#include "include/cef_scheme.h"
#include "include/cef_task.h"
#include "include/cef_urlrequest.h"
#include "include/cef_v8.h"
#include "include/wrapper/cef_message_router.h"

// The sandbox is off until it is fixed. This is the only place that decides it.
constexpr bool kNoSandbox = true;

namespace {

constexpr double kZoomStep = 1.2;          // CEF zoom: factor = 1.2^level
constexpr double kZoomMin = 0.25, kZoomMax = 5.0;
constexpr uint64_t kMediaPermBase = 1ull << 62;
constexpr int kWheelPixelsPerNotch = 40;

// Script the page runs (through the renderer) to fetch the user CSS of its browser into a <style> element.
// It runs in every new document, before the page's own scripts when it can.
const char kCssQueryJs[] =
    "(function(){function ins(c){if(document.getElementById('vibe-user-css'))return;"
    "var s=document.createElement('style');s.id='vibe-user-css';s.textContent=c;"
    "(document.head||document.documentElement).appendChild(s);}"
    "window.cefQuery({request:'vibe-css',persistent:false,onSuccess:function(c){if(!c)return;"
    "(function retry(){if(document.head||document.documentElement)ins(c);else setTimeout(retry,0);})();},"
    "onFailure:function(){}});})();";

// CEF shows no notifications itself, so the page's Notification API is redirected: a shown notification goes to the
// browser process (the "vibe-notify" query), which shows it on the desktop. The permission is still the page's own.
const char kNotifyShimJs[] = R"JS((function(){
  // Runs now and again on the next task: the interface may not exist yet when the context is created.
  var install = function () {
  var O = window.Notification;
  if (!O || window.__vibeNotify) return;
  window.__vibeNotify = 1;
  function N(title, opts) {
    opts = opts || {};
    this.title = String(title);
    this.body = opts.body ? String(opts.body) : '';
    this.tag = opts.tag ? String(opts.tag) : '';
    this.onclick = null; this.onclose = null; this.onerror = null; this.onshow = null;
    if (O.permission === 'granted' && window.cefQuery) {
      window.cefQuery({request: 'vibe-notify ' + encodeURIComponent(this.title) + ' ' + encodeURIComponent(this.body),
                       persistent: false, onSuccess: function () {}, onFailure: function () {}});
    }
  }
  N.prototype.close = function () {};
  N.prototype.addEventListener = function () {};
  N.prototype.removeEventListener = function () {};
  N.prototype.dispatchEvent = function () { return true; };
  Object.defineProperty(N, 'permission', {get: function () { return O.permission; }});
  N.requestPermission = function () { return O.requestPermission.apply(O, arguments); };
  window.Notification = N;
  };
  install();
  setTimeout(install, 0);
})();)JS";

// A credentialed cross-origin request (fetch or XHR with credentials) always fails in this build: the network service
// rejects the renderer's Sec- header ("Forbidden Sec- header from renderer"). Chat images of Zalo and avatars load
// that way from their CDNs. Those CDN requests go out without credentials instead. Only the image CDNs are changed,
// so the login and API requests keep their cookies.
const char kCrossOriginShimJs[] = R"JS((function(){
  if (window.__vibeCrossOrigin || typeof window.fetch !== 'function') return;
  window.__vibeCrossOrigin = 1;
  var origin = location.origin;
  var CDN = /(^|\.)(zadn\.vn|gravatar\.com)$/;
  function isCross(url) {
    try {
      var u = new URL(String(url), location.href);
      return u.origin !== origin && CDN.test(u.hostname);
    } catch (e) { return false; }
  }
  var nativeFetch = window.fetch;
  window.fetch = function (input, init) {
    try {
      var url = typeof input === 'string' ? input : (input && input.url);
      if (isCross(url)) {
        if (init && init.credentials === 'include') {
          init = Object.assign({}, init, {credentials: 'omit'});
        } else if (!init && input && typeof input === 'object' && input.credentials === 'include') {
          input = new Request(input, {credentials: 'omit'});
        }
      }
    } catch (e) {}
    return nativeFetch.call(this, input, init);
  };
  var open = XMLHttpRequest.prototype.open, send = XMLHttpRequest.prototype.send;
  XMLHttpRequest.prototype.open = function (method, url) {
    this.__vibeCross = isCross(url);
    return open.apply(this, arguments);
  };
  XMLHttpRequest.prototype.send = function () {
    if (this.__vibeCross && this.withCredentials) this.withCredentials = false;
    return send.apply(this, arguments);
  };
})();)JS";

// Meta tag that turns scripts off for a document (used when the view has JavaScript disabled).
const char kNoScriptMeta[] = "<meta http-equiv=\"Content-Security-Policy\" content=\"script-src 'none'\">";

bool starts_with(const std::string& s, const char* p) { return s.compare(0, strlen(p), p) == 0; }

std::string url_host(const std::string& url) {
  CefURLParts parts;
  if (!CefParseURL(url, parts)) return std::string();
  return CefString(&parts.host).ToString();
}

// JSON-style string literal, safe inside a JavaScript expression.
std::string js_string(const std::string& s) {
  std::string out = "\"";
  for (unsigned char c : s) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) {
          char b[8];
          snprintf(b, sizeof b, "\\u%04x", c);
          out += b;
        } else {
          out += static_cast<char>(c);
        }
    }
  }
  out += "\"";
  return out;
}

std::string eval_wrapper(int64_t id, const std::string& src) {
  std::string js =
      "(function(){var id=" + std::to_string(id) + ";var p;"
      "try{p=Promise.resolve((0,eval)(" + js_string(src) + "));}catch(e){p=Promise.reject(e);}"
      "function send(tag,s){window.cefQuery({request:'vibe-eval '+tag+' '+id+' '+s,persistent:false,"
      "onSuccess:function(){},onFailure:function(){}});}"
      "p.then(function(v){var s;try{s=v===undefined?'':(typeof v==='string'?v:"
      "(typeof v==='object'&&v!==null?JSON.stringify(v):String(v)));}catch(e){s=String(v);}send('ok',s);},"
      "function(e){send('err',String(e));});})();";
  return js;
}

std::string css_inject_js(const std::string& css) {
  return "(function(c){var s=document.getElementById('vibe-user-css');"
         "if(!c){if(s)s.parentNode.removeChild(s);return;}"
         "if(!s){s=document.createElement('style');s.id='vibe-user-css';"
         "(document.head||document.documentElement).appendChild(s);}"
         "s.textContent=c;})(" + js_string(css) + ");";
}

// Kind of request for the blocker, from CEF's resource type.
int block_kind(cef_resource_type_t t) {
  switch (t) {
    case RT_MAIN_FRAME: return BLK_DOCUMENT;
    case RT_SUB_FRAME: return BLK_SUBDOCUMENT;
    case RT_SCRIPT: return BLK_SCRIPT;
    case RT_IMAGE: return BLK_IMAGE;
    case RT_STYLESHEET: return BLK_STYLESHEET;
    case RT_FONT_RESOURCE: return BLK_FONT;
    case RT_MEDIA: return BLK_MEDIA;
    case RT_XHR: return BLK_XHR;
    default: return BLK_OTHER;
  }
}

// Position in the first chunk of a document where the no-script meta goes: after the doctype, else after
// <head>, else the start (a meta before the doctype would switch the page to quirks mode).
size_t meta_insert_point(const char* s, size_t n) {
  size_t i = 0;
  while (i < n && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) i++;
  if (i + 9 <= n && strncasecmp(s + i, "<!doctype", 9) == 0) {
    const void* e = memchr(s + i, '>', n - i);
    return e ? static_cast<size_t>(static_cast<const char*>(e) - s) + 1 : 0;
  }
  for (size_t k = 0; k + 5 <= n; k++) {
    if (s[k] == '<' && strncasecmp(s + k, "<head", 5) == 0 && (k + 5 == n || !isalnum((unsigned char)s[k + 5]))) {
      const void* e = memchr(s + k, '>', n - k);
      return e ? static_cast<size_t>(static_cast<const char*>(e) - s) + 1 : 0;
    }
  }
  return 0;
}

// Adds the no-script meta to an HTML document (JavaScript off for the view). IO thread.
class NoScriptFilter : public CefResponseFilter {
 public:
  bool InitFilter() override { return true; }

  FilterStatus Filter(void* data_in, size_t data_in_size, size_t& data_in_read, void* data_out,
                      size_t data_out_size, size_t& data_out_written) override {
    data_in_read = 0;
    data_out_written = 0;
    const char* src = static_cast<const char*>(data_in);
    char* dst = static_cast<char*>(data_out);
    if (!started_ && data_in_size > 0) {
      started_ = true;
      insert_at_ = meta_insert_point(src, data_in_size);
    }
    const size_t meta_len = sizeof(kNoScriptMeta) - 1;
    while (data_out_written < data_out_size) {
      if (!inserted_ && data_in_read == insert_at_) {
        size_t n = std::min(meta_len - meta_off_, data_out_size - data_out_written);
        memcpy(dst + data_out_written, kNoScriptMeta + meta_off_, n);
        meta_off_ += n;
        data_out_written += n;
        if (meta_off_ == meta_len) inserted_ = true;
        continue;
      }
      size_t limit = inserted_ ? data_in_size : insert_at_;
      if (data_in_read >= limit) break;
      size_t n = std::min(limit - data_in_read, data_out_size - data_out_written);
      memcpy(dst + data_out_written, src + data_in_read, n);
      data_in_read += n;
      data_out_written += n;
    }
    if (data_in_read < data_in_size || !inserted_) return RESPONSE_FILTER_NEED_MORE_DATA;
    return RESPONSE_FILTER_DONE;
  }

  IMPLEMENT_REFCOUNTING(NoScriptFilter);

 private:
  bool started_ = false;
  bool inserted_ = false;
  size_t insert_at_ = 0;
  size_t meta_off_ = 0;
};

class ViewClient;

struct PendingEval {
  void (*done)(void*, const char*, const char*);
  void* user;
};

// Filled in with the browser's address; read by the IO thread through a mutex.
struct DownloadRec {
  EngineEvents ev;
  std::string path;
  CefRefPtr<CefDownloadItemCallback> cb;  // to cancel it
};

struct PendingPerm {
  int browser_id;
  CefRefPtr<CefMediaAccessCallback> media;
  uint32_t media_bits;
  CefRefPtr<CefPermissionPromptCallback> prompt;
};

// A JavaScript dialog or a file chooser waiting for the UI's answer.
struct PendingDialog {
  CefRefPtr<CefJSDialogCallback> js;
  CefRefPtr<CefFileDialogCallback> file;
};

}  // namespace

// One tab: an OSR browser, the widget that paints it, and its controllers.
struct EngineView {
  CefRefPtr<ViewClient> client;
  GtkWidget* widget = nullptr;
  GtkEventController* controllers[5] = {nullptr, nullptr, nullptr, nullptr, nullptr};
  GtkIMContext* im = nullptr;  // the input method (Telex, pinyin, ...): its composition goes to the page
  bool priv = false;
  bool created = false;
  CefRefPtr<CefRequestContext> ctx;
  std::string pending_url;
  double pointer_x = 0, pointer_y = 0;
  double wheel_x = 0, wheel_y = 0;
  std::string uri, title, last_hover, find_text;
  bool loading = false;
  std::vector<unsigned char> frame;   // BGRA pixels of the last paint, frame_w * frame_h * 4 bytes
  int frame_w = 0, frame_h = 0;
  int frame_scale = 1;
  double pending_zoom = NAN;
  bool load_when_created = false;  // engine_view_load ran before the browser existed
  bool hidden = false;             // not on screen: a background tab or a hidden panel
  int cursor_type = -1;            // the last cursor CEF asked for (skips repeated identical changes)
  bool fullscreen = false;
};

namespace {

std::string download_dir_name();
void start_favicon(ViewClient* c, const std::string& url);
bool map_permission(uint32_t bits, EnginePermission* out);
void cancel_evals(ViewClient* c, const char* reason);

// ---- global state (UI thread unless noted) ----

bool g_initialized = false;
bool g_context_ready = false;
std::string g_data_dir;
std::string g_download_dir;
EngineNavFilter g_nav_filter = nullptr;
void* g_nav_user = nullptr;
EnginePageProvider g_page_provider = nullptr;
void* g_page_user = nullptr;
EngineBlockFilter g_block_filter = nullptr;
void* g_block_user = nullptr;
std::set<std::string> g_allowed_hosts;
std::map<guint64, PendingPerm> g_perms;
std::map<guint64, PendingDialog> g_dialogs;
bool g_dark = false;  // the theme the pages follow (engine_set_dark)
guint64 g_next_dialog = 1;
guint64 g_next_media_perm = kMediaPermBase;
std::map<guint64, DownloadRec> g_downloads;
CefRefPtr<CefRequestContext> g_private_ctx;
int g_private_count = 0;
std::vector<EngineView*> g_pending_views;      // created before CEF's context is ready
std::map<int, ViewClient*> g_clients;          // browser id -> client; entries live from OnAfterCreated to OnBeforeClose
CefRefPtr<CefMessageRouterBrowserSide> g_router_browser;
CefRefPtr<CefMessageRouterRendererSide> g_router_renderer;  // renderer process only
CefRefPtr<CefApp> g_app;


guint64 next_media_perm() { return g_next_media_perm++; }
void perms_add(guint64 id, PendingPerm p) { g_perms[id] = std::move(p); }

std::string canon_internal(const std::string& url);

// The CSS cursor name for a CEF cursor type.
const char* cursor_name(cef_cursor_type_t t) {
  switch (t) {
    case CT_CROSS: return "crosshair";
    case CT_HAND: return "pointer";
    case CT_IBEAM: return "text";
    case CT_WAIT: return "wait";
    case CT_HELP: return "help";
    case CT_EASTRESIZE: return "e-resize";
    case CT_NORTHRESIZE: return "n-resize";
    case CT_NORTHEASTRESIZE: return "ne-resize";
    case CT_NORTHWESTRESIZE: return "nw-resize";
    case CT_SOUTHRESIZE: return "s-resize";
    case CT_SOUTHEASTRESIZE: return "se-resize";
    case CT_SOUTHWESTRESIZE: return "sw-resize";
    case CT_WESTRESIZE: return "w-resize";
    case CT_NORTHSOUTHRESIZE: return "ns-resize";
    case CT_EASTWESTRESIZE: return "ew-resize";
    case CT_NORTHEASTSOUTHWESTRESIZE: return "nesw-resize";
    case CT_NORTHWESTSOUTHEASTRESIZE: return "nwse-resize";
    case CT_COLUMNRESIZE: return "col-resize";
    case CT_ROWRESIZE: return "row-resize";
    case CT_MIDDLEPANNING:
    case CT_MIDDLE_PANNING_VERTICAL:
    case CT_MIDDLE_PANNING_HORIZONTAL: return "all-scroll";
    case CT_MOVE: return "move";
    case CT_VERTICALTEXT: return "vertical-text";
    case CT_CELL: return "cell";
    case CT_CONTEXTMENU: return "context-menu";
    case CT_ALIAS: return "alias";
    case CT_PROGRESS: return "progress";
    case CT_NODROP:
    case CT_DND_NONE: return "no-drop";
    case CT_COPY:
    case CT_DND_COPY: return "copy";
    case CT_NONE: return "none";
    case CT_NOTALLOWED: return "not-allowed";
    case CT_ZOOMIN: return "zoom-in";
    case CT_ZOOMOUT: return "zoom-out";
    case CT_GRAB: return "grab";
    case CT_GRABBING: return "grabbing";
    case CT_DND_MOVE: return "move";
    default: return "default";
  }
}

void set_auto_dark(CefRefPtr<CefBrowser> b, bool on);
bool effective_dark(CefRefPtr<CefBrowser> b);  // the browser's own theme, or the app's

// Puts a browser in the theme: prefers-color-scheme says dark or light, and for dark the engine's automatic dark mode
// darkens the sites that bring no dark style of their own (DevTools protocol, Emulation domain). The browser's own
// pages (vibe:) are already in the theme's colours: the automatic dark mode is kept off for them, or it would darken
// them a second time. UI thread.
void apply_theme(CefRefPtr<CefBrowser> b, bool internal_page) {
  if (!b) return;
  CefRefPtr<CefBrowserHost> host = b->GetHost();
  CefRefPtr<CefDictionaryValue> feature = CefDictionaryValue::Create();
  feature->SetString("name", "prefers-color-scheme");
  const bool dark = effective_dark(b);
  feature->SetString("value", dark ? "dark" : "light");
  CefRefPtr<CefListValue> features = CefListValue::Create();
  features->SetDictionary(0, feature);
  CefRefPtr<CefDictionaryValue> media = CefDictionaryValue::Create();
  media->SetList("features", features);
  host->ExecuteDevToolsMethod(0, "Emulation.setEmulatedMedia", media);
  set_auto_dark(b, dark && !internal_page);
}

std::string uri_encode(const std::string& s) { return CefURIEncode(CefString(s), false).ToString(); }

class ViewClient : public CefClient,
                   public CefLifeSpanHandler,
                   public CefLoadHandler,
                   public CefDisplayHandler,
                   public CefRequestHandler,
                   public CefResourceRequestHandler,
                   public CefRenderHandler,
                   public CefFindHandler,
                   public CefPermissionHandler,
                   public CefDownloadHandler,
                   public CefContextMenuHandler,
                   public CefJSDialogHandler,
                   public CefDialogHandler {
 public:
  ViewClient(EngineView* v, const EngineEvents& events) : view(v), ev(events) {}

  EngineView* view;                    // UI thread; NULL once the view is destroyed
  EngineEvents ev;                     // copy of the events; used for downloads after the view is gone too
  CefRefPtr<CefBrowser> browser;       // UI thread
  int browser_id = 0;
  std::atomic<bool> js_enabled{true};  // read on the IO thread
  std::mutex host_mu;
  const std::string view_url_none;     // an empty address, for a client whose view is gone
  int dark_override = -1;              // this view's own theme: -1 follows the app, 0 light, 1 dark
  int auto_dark = -1;                  // the automatic dark mode last sent to this browser: -1 none, 0 off, 1 on
  std::string page_host;               // written on the UI thread, read on the IO thread
  std::string css;                     // UI thread
  int view_w = 800, view_h = 600, scale = 1;
  std::map<int64_t, PendingEval> evals;
  int64_t next_eval = 1;

  CefRefPtr<CefLifeSpanHandler> GetLifeSpanHandler() override { return this; }
  CefRefPtr<CefLoadHandler> GetLoadHandler() override { return this; }
  CefRefPtr<CefDisplayHandler> GetDisplayHandler() override { return this; }
  CefRefPtr<CefRequestHandler> GetRequestHandler() override { return this; }
  CefRefPtr<CefRenderHandler> GetRenderHandler() override { return this; }
  CefRefPtr<CefFindHandler> GetFindHandler() override { return this; }
  CefRefPtr<CefPermissionHandler> GetPermissionHandler() override { return this; }
  CefRefPtr<CefDownloadHandler> GetDownloadHandler() override { return this; }
  CefRefPtr<CefContextMenuHandler> GetContextMenuHandler() override { return this; }
  CefRefPtr<CefJSDialogHandler> GetJSDialogHandler() override { return this; }
  CefRefPtr<CefDialogHandler> GetDialogHandler() override { return this; }

  bool OnProcessMessageReceived(CefRefPtr<CefBrowser> b, CefRefPtr<CefFrame> f, CefProcessId source,
                                CefRefPtr<CefProcessMessage> message) override;

  // Life span
  void OnAfterCreated(CefRefPtr<CefBrowser> b) override;
  void OnBeforeClose(CefRefPtr<CefBrowser> b) override;
  bool OnBeforePopup(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, int, const CefString& target_url,
                     const CefString&, cef_window_open_disposition_t, bool user_gesture, const CefPopupFeatures&,
                     CefWindowInfo&, CefRefPtr<CefClient>&, CefBrowserSettings&,
                     CefRefPtr<CefDictionaryValue>&, bool*) override {
    EngineView* v = view;
    std::string url = target_url.ToString();
    if (v && ev.new_view_request && !url.empty()) ev.new_view_request(ev.user, v, url.c_str(), user_gesture);
    return true;  // cancelled: the UI opens a tab for the URL
  }

  // Load and display
  void OnLoadingStateChange(CefRefPtr<CefBrowser>, bool is_loading, bool, bool) override {
    EngineView* v = view;
    if (!v) return;
    v->loading = is_loading;
    if (ev.load_changed) ev.load_changed(ev.user, v, is_loading, is_loading ? 0.0 : 1.0);
  }
  void OnLoadingProgressChange(CefRefPtr<CefBrowser>, double progress) override {
    EngineView* v = view;
    if (v && v->loading && ev.load_changed) ev.load_changed(ev.user, v, TRUE, progress);
  }
  void OnAddressChange(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame> frame, const CefString& url) override {
    if (!frame->IsMain()) return;
    std::string u = canon_internal(url.ToString());
    {
      std::lock_guard<std::mutex> g(host_mu);
      page_host = url_host(u);
    }
    EngineView* v = view;
    if (!v) return;
    v->uri = u;
    if (v->widget) gtk_widget_set_tooltip_text(v->widget, nullptr);  // the old page's tooltip must not stay
    if (ev.address_changed) ev.address_changed(ev.user, v, v->uri.c_str());
  }
  void OnTitleChange(CefRefPtr<CefBrowser>, const CefString& title) override {
    EngineView* v = view;
    if (!v) return;
    v->title = title.ToString();
    if (ev.title_changed) ev.title_changed(ev.user, v, v->title.c_str());
  }
  void OnFaviconURLChange(CefRefPtr<CefBrowser>, const std::vector<CefString>& icon_urls) override {
    EngineView* v = view;
    if (!v) return;
    if (icon_urls.empty()) {
      if (ev.favicon) ev.favicon(ev.user, v, nullptr);
      return;
    }
    start_favicon(this, icon_urls[0].ToString());
  }
  void OnStatusMessage(CefRefPtr<CefBrowser>, const CefString& value) override {
    EngineView* v = view;
    if (!v || !ev.link_hover) return;
    std::string s = value.ToString();
    // The status bubble shows the URL of a hovered link; other status text has spaces.
    if (s.find("://") == std::string::npos || s.find(' ') != std::string::npos) s.clear();
    if (s == v->last_hover) return;
    v->last_hover = s;
    ev.link_hover(ev.user, v, s.empty() ? nullptr : s.c_str());
  }

  // Requests
  bool OnBeforeBrowse(CefRefPtr<CefBrowser> b, CefRefPtr<CefFrame> frame, CefRefPtr<CefRequest> request,
                      bool user_gesture, bool) override;
  bool OnCertificateError(CefRefPtr<CefBrowser>, cef_errorcode_t cert_error, const CefString& request_url,
                          CefRefPtr<CefSSLInfo>, CefRefPtr<CefCallback> callback) override;
  CefRefPtr<CefResourceRequestHandler> GetResourceRequestHandler(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>,
                                                                 CefRefPtr<CefRequest>, bool, bool, const CefString&,
                                                                 bool&) override {
    return this;
  }

  // IO thread: the block filter answers at once.
  ReturnValue OnBeforeResourceLoad(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, CefRefPtr<CefRequest> request,
                                   CefRefPtr<CefCallback> callback) override;
  CefRefPtr<CefResponseFilter> GetResourceResponseFilter(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>,
                                                         CefRefPtr<CefRequest> request,
                                                         CefRefPtr<CefResponse> response) override {
    if (js_enabled.load(std::memory_order_relaxed)) return nullptr;
    cef_resource_type_t t = request->GetResourceType();
    if (t != RT_MAIN_FRAME && t != RT_SUB_FRAME) return nullptr;
    if (response->GetMimeType().ToString() != "text/html") return nullptr;
    return new NoScriptFilter();
  }

  // Rendering (CEF calls these on the UI thread)
  void GetViewRect(CefRefPtr<CefBrowser>, CefRect& rect) override { rect = CefRect(0, 0, view_w, view_h); }
  bool GetScreenPoint(CefRefPtr<CefBrowser>, int view_x, int view_y, int& screen_x, int& screen_y) override {
    screen_x = view_x;
    screen_y = view_y;
    return true;
  }
  bool GetScreenInfo(CefRefPtr<CefBrowser>, CefScreenInfo& info) override {
    info.device_scale_factor = static_cast<float>(scale);
    info.depth = 24;
    info.depth_per_component = 8;
    info.is_monochrome = false;
    info.rect = CefRect(0, 0, view_w, view_h);
    info.available_rect = info.rect;
    return true;
  }
  void OnPaint(CefRefPtr<CefBrowser>, PaintElementType type, const RectList& dirty_rects, const void* buffer,
               int width, int height) override;

  // Cursor, tooltip, full screen: the widget shows the page's cursor and tooltip; the UI hides its bars in full screen.
  bool OnCursorChange(CefRefPtr<CefBrowser>, CefCursorHandle, cef_cursor_type_t type, const CefCursorInfo&) override {
    EngineView* v = view;
    if (!v || !v->widget) return true;
    if (v->cursor_type == static_cast<int>(type)) return true;
    v->cursor_type = static_cast<int>(type);
    gtk_widget_set_cursor_from_name(v->widget, cursor_name(type));
    return true;
  }
  bool OnTooltip(CefRefPtr<CefBrowser>, CefString& text) override {
    EngineView* v = view;
    if (!v || !v->widget) return true;
    std::string t = text.ToString();
    gtk_widget_set_tooltip_text(v->widget, t.empty() ? nullptr : t.c_str());
    if (!t.empty()) gtk_widget_trigger_tooltip_query(v->widget);
    return true;
  }
  void OnFullscreenModeChange(CefRefPtr<CefBrowser>, bool fullscreen) override {
    EngineView* v = view;
    if (!v) return;
    v->fullscreen = fullscreen;
    if (ev.fullscreen_changed) ev.fullscreen_changed(ev.user, v, fullscreen);
  }

  // Load errors and a crashed page get our own page (vibe:error), in the same palette as the other pages.
  void OnLoadError(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame> frame, ErrorCode code, const CefString& text,
                   const CefString& failed_url) override {
    if (!frame->IsMain() || code == ERR_ABORTED) return;
    std::string url = failed_url.ToString();
    if (url.compare(0, 5, "vibe:") == 0) return;
    frame->LoadURL(CefString("vibe:error?code=" + std::to_string(static_cast<int>(code)) +
                             "&text=" + uri_encode(text.ToString()) + "&url=" + uri_encode(url)));
  }
  void OnRenderProcessTerminated(CefRefPtr<CefBrowser> b, TerminationStatus, int, const CefString&) override {
    EngineView* v = view;
    if (!v) return;
    CefRefPtr<CefFrame> f = b->GetMainFrame();
    if (f) f->LoadURL(CefString("vibe:error?kind=crash&url=" + uri_encode(v->uri)));
  }

  // JavaScript dialogs: the UI shows them and answers through engine_dialog_answer.
  bool OnJSDialog(CefRefPtr<CefBrowser>, const CefString& origin_url, JSDialogType type, const CefString& message,
                  const CefString& default_prompt, CefRefPtr<CefJSDialogCallback> callback,
                  bool& suppress_message) override {
    EngineView* v = view;
    if (!v || !ev.js_dialog) {
      suppress_message = true;
      return false;
    }
    EngineDialogKind kind = type == JSDIALOGTYPE_CONFIRM  ? ENGINE_DIALOG_CONFIRM
                            : type == JSDIALOGTYPE_PROMPT ? ENGINE_DIALOG_PROMPT
                                                          : ENGINE_DIALOG_ALERT;
    guint64 id = g_next_dialog++;
    g_dialogs[id] = PendingDialog{callback, nullptr};
    std::string o = origin_url.ToString(), m = message.ToString(), d = default_prompt.ToString();
    ev.js_dialog(ev.user, v, kind, o.c_str(), m.c_str(), d.c_str(), id);
    return true;
  }
  bool OnBeforeUnloadDialog(CefRefPtr<CefBrowser>, const CefString& message, bool,
                            CefRefPtr<CefJSDialogCallback> callback) override {
    EngineView* v = view;
    if (!v || !ev.js_dialog) return false;
    guint64 id = g_next_dialog++;
    g_dialogs[id] = PendingDialog{callback, nullptr};
    std::string m = message.ToString();
    ev.js_dialog(ev.user, v, ENGINE_DIALOG_UNLOAD, "", m.c_str(), "", id);
    return true;
  }
  void OnResetDialogState(CefRefPtr<CefBrowser>) override {}

  // File chooser
  bool OnFileDialog(CefRefPtr<CefBrowser>, FileDialogMode mode, const CefString& title, const CefString& default_path,
                    const std::vector<CefString>& filters, const std::vector<CefString>& extensions,
                    const std::vector<CefString>&, CefRefPtr<CefFileDialogCallback> callback) override {
    EngineView* v = view;
    if (!v || !ev.file_dialog) {
      callback->Cancel();
      return true;
    }
    std::vector<std::string> exts;
    for (const CefString& e : extensions) exts.push_back(e.ToString());
    for (const CefString& f : filters) {
      std::string s = f.ToString();
      if (!s.empty() && s[0] == '.') exts.push_back(s);
    }
    std::vector<const char*> list;
    for (const std::string& e : exts) list.push_back(e.c_str());
    list.push_back(nullptr);
    FileDialogMode type = mode;
    EngineFileMode m = type == FILE_DIALOG_OPEN_MULTIPLE ? ENGINE_FILE_OPEN_MULTIPLE
                       : type == FILE_DIALOG_OPEN_FOLDER ? ENGINE_FILE_FOLDER
                       : type == FILE_DIALOG_SAVE        ? ENGINE_FILE_SAVE
                                                         : ENGINE_FILE_OPEN;
    guint64 id = g_next_dialog++;
    g_dialogs[id] = PendingDialog{nullptr, callback};
    std::string t = title.ToString(), d = default_path.ToString();
    ev.file_dialog(ev.user, v, m, t.c_str(), d.c_str(), list.data(), id);
    return true;
  }

  // The page's right-click menu is shown by the UI.
  bool RunContextMenu(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, CefRefPtr<CefContextMenuParams> params,
                      CefRefPtr<CefMenuModel>, CefRefPtr<CefRunContextMenuCallback> callback) override {
    EngineView* v = view;
    if (!v || !ev.context_menu) return false;
    std::string link = params->GetLinkUrl().ToString(), src = params->GetSourceUrl().ToString();
    std::string sel = params->GetSelectionText().ToString();
    int flags = params->GetEditStateFlags();
    EngineContext c = {};
    c.page_uri = v->uri.c_str();
    c.link_url = link.empty() ? nullptr : link.c_str();
    c.image_url = params->GetMediaType() == CM_MEDIATYPE_IMAGE && !src.empty() ? src.c_str() : nullptr;
    c.selection = sel.empty() ? nullptr : sel.c_str();
    c.editable = params->IsEditable();
    c.can_cut = (flags & CM_EDITFLAG_CAN_CUT) != 0;
    c.can_copy = (flags & CM_EDITFLAG_CAN_COPY) != 0;
    c.can_paste = (flags & CM_EDITFLAG_CAN_PASTE) != 0;
    c.can_select_all = (flags & CM_EDITFLAG_CAN_SELECT_ALL) != 0;
    c.x = params->GetXCoord();
    c.y = params->GetYCoord();
    callback->Cancel();
    ev.context_menu(ev.user, v, &c);
    return true;
  }

  // Find
  void OnFindResult(CefRefPtr<CefBrowser>, int, int count, const CefRect&, int active, bool final_update) override {
    EngineView* v = view;
    if (!v || !final_update || !ev.find_result) return;
    ev.find_result(ev.user, v, count > 0 ? count : -1, active);
  }

  // Permissions
  bool OnRequestMediaAccessPermission(CefRefPtr<CefBrowser> b, CefRefPtr<CefFrame>, const CefString& origin,
                                      uint32_t requested, CefRefPtr<CefMediaAccessCallback> callback) override {
    uint32_t bits = requested & (CEF_MEDIA_PERMISSION_DEVICE_AUDIO_CAPTURE | CEF_MEDIA_PERMISSION_DEVICE_VIDEO_CAPTURE);
    EngineView* v = view;
    if (!bits || !v || !ev.permission_request) {
      callback->Cancel();
      return true;
    }
    EnginePermission kind = (bits & CEF_MEDIA_PERMISSION_DEVICE_VIDEO_CAPTURE) ? ENGINE_PERM_CAMERA
                                                                               : ENGINE_PERM_MICROPHONE;
    guint64 id = next_media_perm();
    perms_add(id, PendingPerm{b->GetIdentifier(), callback, bits, nullptr});
    std::string o = origin.ToString();
    ev.permission_request(ev.user, v, kind, o.c_str(), id);
    return true;
  }
  bool OnShowPermissionPrompt(CefRefPtr<CefBrowser> b, uint64_t prompt_id, const CefString& origin,
                              uint32_t requested, CefRefPtr<CefPermissionPromptCallback> callback) override {
    EnginePermission kind;
    if (!map_permission(requested, &kind)) return false;
    EngineView* v = view;
    if (!v || !ev.permission_request) {
      callback->Continue(CEF_PERMISSION_RESULT_DENY);
      return true;
    }
    perms_add(prompt_id, PendingPerm{b->GetIdentifier(), nullptr, 0, callback});
    std::string o = origin.ToString();
    ev.permission_request(ev.user, v, kind, o.c_str(), prompt_id);
    return true;
  }
  void OnDismissPermissionPrompt(CefRefPtr<CefBrowser>, uint64_t prompt_id,
                                 cef_permission_request_result_t) override;

  // Downloads
  bool CanDownload(CefRefPtr<CefBrowser>, const CefString&, const CefString&) override { return true; }
  bool OnBeforeDownload(CefRefPtr<CefBrowser>, CefRefPtr<CefDownloadItem> item, const CefString& suggested_name,
                        CefRefPtr<CefBeforeDownloadCallback> callback) override;
  void OnDownloadUpdated(CefRefPtr<CefBrowser>, CefRefPtr<CefDownloadItem> item,
                         CefRefPtr<CefDownloadItemCallback>) override;

  IMPLEMENT_REFCOUNTING(ViewClient);

};

bool map_permission(uint32_t bits, EnginePermission* out) {
  if (!bits) return false;
  if (bits & CEF_PERMISSION_TYPE_GEOLOCATION) *out = ENGINE_PERM_GEOLOCATION;
  else if (bits & CEF_PERMISSION_TYPE_CAMERA_STREAM) *out = ENGINE_PERM_CAMERA;
  else if (bits & CEF_PERMISSION_TYPE_MIC_STREAM) *out = ENGINE_PERM_MICROPHONE;
  else if (bits & CEF_PERMISSION_TYPE_NOTIFICATIONS) *out = ENGINE_PERM_NOTIFICATIONS;
  else if (bits & CEF_PERMISSION_TYPE_CLIPBOARD) *out = ENGINE_PERM_CLIPBOARD;
  else *out = ENGINE_PERM_OTHER;
  return true;
}

// Browser process message router: answers the page's cefQuery calls (CSS and eval results).
// Undoes encodeURIComponent: %XX bytes, with '+' left as it is.
std::string pct_decode(const std::string& s) {
  std::string out;
  out.reserve(s.size());
  for (size_t i = 0; i < s.size(); i++) {
    if (s[i] == '%' && i + 2 < s.size() && isxdigit(static_cast<unsigned char>(s[i + 1])) &&
        isxdigit(static_cast<unsigned char>(s[i + 2]))) {
      out += static_cast<char>(std::stoi(s.substr(i + 1, 2), nullptr, 16));
      i += 2;
    } else {
      out += s[i];
    }
  }
  return out;
}

class QueryHandler : public CefMessageRouterBrowserSide::Handler {
 public:
  bool OnQuery(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame>, int64_t, const CefString& request, bool,
               CefRefPtr<Callback> callback) override;
};
QueryHandler g_query_handler;

ViewClient* client_for_browser(CefRefPtr<CefBrowser> b) {
  if (!b) return nullptr;
  auto it = g_clients.find(b->GetIdentifier());
  return it == g_clients.end() ? nullptr : it->second;
}

bool QueryHandler::OnQuery(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame>, int64_t, const CefString& request,
                           bool, CefRefPtr<Callback> callback) {
  std::string req = request.ToString();
  ViewClient* c = client_for_browser(browser);
  if (req == "vibe-css") {
    callback->Success(CefString(c ? c->css : std::string()));
    return true;
  }
  if (starts_with(req, "vibe-eval ")) {
    // "vibe-eval ok|err <id> <value>"
    size_t p1 = req.find(' ', 10);
    size_t p2 = p1 == std::string::npos ? std::string::npos : req.find(' ', p1 + 1);
    if (p2 != std::string::npos) {
      bool ok = req.compare(10, p1 - 10, "ok") == 0;
      int64_t id = std::stoll(req.substr(p1 + 1, p2 - p1 - 1));
      std::string value = req.substr(p2 + 1);
      if (c) {
        auto it = c->evals.find(id);
        if (it != c->evals.end()) {
          PendingEval pe = it->second;
          c->evals.erase(it);
          if (pe.done) {
            if (ok) pe.done(pe.user, value.c_str(), nullptr);
            else pe.done(pe.user, nullptr, value.c_str());
          }
        }
      }
    }
    callback->Success(CefString(std::string()));
    return true;
  }
  if (starts_with(req, "vibe-notify ")) {
    // "vibe-notify <title> <body>", both percent-encoded (encodeURIComponent) and separated by one space
    size_t sp = req.find(' ', 12);
    if (sp != std::string::npos && c && c->ev.notification) {
      std::string title = pct_decode(req.substr(12, sp - 12));
      std::string body = pct_decode(req.substr(sp + 1));
      c->ev.notification(c->ev.user, c->view, title.c_str(), body.c_str());
    }
    callback->Success(CefString(std::string()));
    return true;
  }
  return false;
}

// Downloads and favicons ---------------------------------------------------

std::string join_path(const std::string& dir, const std::string& name) {
  gchar* p = g_build_filename(dir.c_str(), name.c_str(), nullptr);
  std::string s = p;
  g_free(p);
  return s;
}

std::string download_dir_name() {
  if (!g_download_dir.empty()) return g_download_dir;
  std::string dir;
  const char* special = g_get_user_special_dir(G_USER_DIRECTORY_DOWNLOAD);
  if (special) {
    dir = special;
  } else {
    dir = join_path(g_get_home_dir(), "Downloads");
  }
  g_mkdir_with_parents(dir.c_str(), 0755);
  return dir;
}

bool path_reserved(const std::string& path) {
  if (g_file_test(path.c_str(), G_FILE_TEST_EXISTS)) return true;
  for (const auto& kv : g_downloads)
    if (kv.second.path == path) return true;
  return false;
}

std::string unique_download_path(const std::string& name) {
  std::string base = name.empty() ? std::string("download") : name;
  for (char& c : base)
    if (c == '/') c = '_';
  std::string stem = base, ext;
  size_t dot = base.rfind('.');
  if (dot != std::string::npos && dot > 0) {
    stem = base.substr(0, dot);
    ext = base.substr(dot);
  }
  std::string dir = download_dir_name();
  std::string path = join_path(dir, base);
  for (int i = 1; path_reserved(path) && i < 10000; i++)
    path = join_path(dir, stem + " (" + std::to_string(i) + ")" + ext);
  return path;
}

class FaviconFetch : public CefURLRequestClient {
 public:
  explicit FaviconFetch(ViewClient* c) : client_(c) {}

  void OnRequestComplete(CefRefPtr<CefURLRequest> request) override {
    GdkTexture* tex = nullptr;
    if (request->GetRequestStatus() == UR_SUCCESS && !data_.empty()) {
      GBytes* bytes = g_bytes_new(data_.data(), data_.size());
      GError* err = nullptr;
      tex = gdk_texture_new_from_bytes(bytes, &err);
      if (err) g_error_free(err);
      g_bytes_unref(bytes);
    }
    EngineView* v = client_->view;
    if (v && client_->ev.favicon) client_->ev.favicon(client_->ev.user, v, tex);
    if (tex) g_object_unref(tex);
    request_ = nullptr;  // breaks the reference cycle with the request
  }
  void OnUploadProgress(CefRefPtr<CefURLRequest>, int64_t, int64_t) override {}
  void OnDownloadProgress(CefRefPtr<CefURLRequest>, int64_t, int64_t) override {}
  void OnDownloadData(CefRefPtr<CefURLRequest>, const void* data, size_t size) override {
    data_.append(static_cast<const char*>(data), size);
  }
  bool GetAuthCredentials(bool, const CefString&, int, const CefString&, const CefString&,
                          CefRefPtr<CefAuthCallback>) override {
    return false;
  }

  CefRefPtr<CefURLRequest> request_;
  IMPLEMENT_REFCOUNTING(FaviconFetch);

 private:
  CefRefPtr<ViewClient> client_;
  std::string data_;
};

class PlainFetch : public CefURLRequestClient {
 public:
  PlainFetch(void (*done)(void*, const char*, gsize), void* user) : done_(done), user_(user) {}
  void OnRequestComplete(CefRefPtr<CefURLRequest> request) override {
    bool ok = request->GetRequestStatus() == UR_SUCCESS && request->GetResponse() && request->GetResponse()->GetStatus() == 200 &&
              !data_.empty();
    if (done_) done_(user_, ok ? data_.data() : nullptr, ok ? data_.size() : 0);
    request_ = nullptr;  // breaks the reference cycle with the request
  }
  void OnUploadProgress(CefRefPtr<CefURLRequest>, int64_t, int64_t) override {}
  void OnDownloadProgress(CefRefPtr<CefURLRequest>, int64_t, int64_t) override {}
  void OnDownloadData(CefRefPtr<CefURLRequest>, const void* data, size_t size) override {
    if (data_.size() + size <= (size_t)8 * 1024 * 1024) data_.append(static_cast<const char*>(data), size);  // bounded
  }
  bool GetAuthCredentials(bool, const CefString&, int, const CefString&, const CefString&,
                          CefRefPtr<CefAuthCallback>) override {
    return false;
  }

  CefRefPtr<CefURLRequest> request_;
  IMPLEMENT_REFCOUNTING(PlainFetch);

 private:
  void (*done_)(void*, const char*, gsize);
  void* user_;
  std::string data_;
};

void start_favicon(ViewClient* c, const std::string& url) {
  if (!c->browser) return;
  CefRefPtr<CefRequest> req = CefRequest::Create();
  req->SetURL(url);
  req->SetMethod("GET");
  CefRefPtr<FaviconFetch> fetch(new FaviconFetch(c));
  fetch->request_ = CefURLRequest::Create(req, fetch, c->browser->GetHost()->GetRequestContext());
}

// Internal pages are "vibe:PATH?QUERY". CEF normalizes them to "vibe://PATH/?QUERY"; this maps both forms to the
// first one, which is what the UI and the page provider use.
std::string canon_internal(const std::string& url) {
  if (url.compare(0, 5, "vibe:") != 0) return url;
  std::string rest = url.substr(5);
  if (rest.compare(0, 2, "//") == 0) rest.erase(0, 2);
  size_t hash = rest.find('#');
  if (hash != std::string::npos) rest.erase(hash);
  size_t q = rest.find('?');
  std::string path = rest.substr(0, q);
  std::string query = q == std::string::npos ? "" : rest.substr(q);
  while (!path.empty() && path.back() == '/') path.pop_back();
  return "vibe:" + path + query;
}

// Shows the "this page was blocked" page for a main-frame request that the block filter cancelled (UI thread).
class BlockedPageTask : public CefTask {
 public:
  BlockedPageTask(CefRefPtr<CefBrowser> b, std::string url) : browser_(b), url_(std::move(url)) {}
  void Execute() override {
    CefRefPtr<CefFrame> f = browser_->GetMainFrame();
    if (f) f->LoadURL(CefString("vibe:error?code=-20&text=ERR_BLOCKED_BY_CLIENT&url=" + uri_encode(url_)));
  }
  IMPLEMENT_REFCOUNTING(BlockedPageTask);

 private:
  CefRefPtr<CefBrowser> browser_;
  std::string url_;
};

ViewClient::ReturnValue ViewClient::OnBeforeResourceLoad(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame>,
                                                         CefRefPtr<CefRequest> request,
                                                         CefRefPtr<CefCallback>) {
  if (!g_block_filter) return RV_CONTINUE;
  std::string url = request->GetURL().ToString();
  cef_resource_type_t t = request->GetResourceType();
  std::string host;
  if (t == RT_MAIN_FRAME) {
    host = url_host(url);
  } else {
    std::lock_guard<std::mutex> g(host_mu);
    host = page_host;
  }
  // Decided right here on the IO thread (the filter is thread-safe): no round trip to the GTK thread.
  if (!g_block_filter(g_block_user, url.c_str(), host.c_str(), block_kind(t))) return RV_CONTINUE;
  // A blocked page itself (not one of its files) must say so: the cancelled load reports only "aborted".
  if (t == RT_MAIN_FRAME && browser) CefPostTask(TID_UI, new BlockedPageTask(browser, url));
  return RV_CANCEL;
}

void ViewClient::OnDismissPermissionPrompt(CefRefPtr<CefBrowser>, uint64_t prompt_id,
                                           cef_permission_request_result_t) {
  auto it = g_perms.find(prompt_id);
  if (it == g_perms.end()) return;
  g_perms.erase(it);
  EngineView* v = view;
  if (v && ev.permission_cancelled) ev.permission_cancelled(ev.user, v, prompt_id);
}

bool ViewClient::OnBeforeDownload(CefRefPtr<CefBrowser>, CefRefPtr<CefDownloadItem> item,
                                  const CefString& suggested_name, CefRefPtr<CefBeforeDownloadCallback> callback) {
  std::string path = unique_download_path(suggested_name.ToString());
  guint64 id = item->GetId();
  DownloadRec rec;
  rec.ev = ev;
  rec.path = path;
  g_downloads[id] = rec;
  if (ev.download_started) {
    gchar* base = g_path_get_basename(path.c_str());
    ev.download_started(ev.user, id, base);
    g_free(base);
  }
  callback->Continue(CefString(path), false);
  return true;
}

void ViewClient::OnDownloadUpdated(CefRefPtr<CefBrowser>, CefRefPtr<CefDownloadItem> item,
                                   CefRefPtr<CefDownloadItemCallback> cb) {
  guint64 id = item->GetId();
  auto it = g_downloads.find(id);
  if (it == g_downloads.end()) return;
  if (item->IsInProgress()) {
    it->second.cb = cb;
    if (it->second.ev.download_progress) {
      int64_t total = item->GetTotalBytes();
      it->second.ev.download_progress(it->second.ev.user, id, item->GetReceivedBytes(), total > 0 ? total : -1,
                                      it->second.path.c_str());
    }
    return;
  }
  bool ok = item->IsComplete();
  EngineEvents e = it->second.ev;
  std::string path = it->second.path;
  g_downloads.erase(it);
  if (e.download_done) e.download_done(e.user, id, ok, ok ? path.c_str() : nullptr);
}

bool ViewClient::OnBeforeBrowse(CefRefPtr<CefBrowser> b, CefRefPtr<CefFrame> frame, CefRefPtr<CefRequest> request,
                                bool user_gesture, bool) {
  if (g_router_browser) g_router_browser->OnBeforeBrowse(b, frame);
  std::string url = canon_internal(request->GetURL().ToString());
  if (frame->IsMain()) set_auto_dark(b, effective_dark(b) && !starts_with(url, "vibe:"));
  EngineView* v = view;
  if (v && g_nav_filter && g_nav_filter(g_nav_user, v, url.c_str(), user_gesture, frame->IsMain())) return true;
  // A web page never loads file: documents.
  if (starts_with(url, "file:")) {
    CefRefPtr<CefFrame> main = b->GetMainFrame();
    std::string cur = main ? main->GetURL().ToString() : std::string();
    if (starts_with(cur, "http:") || starts_with(cur, "https:")) return true;
  }
  return false;
}

bool ViewClient::OnCertificateError(CefRefPtr<CefBrowser>, cef_errorcode_t cert_error, const CefString& request_url,
                                    CefRefPtr<CefSSLInfo>, CefRefPtr<CefCallback> callback) {
  std::string url = request_url.ToString();
  std::string host = url_host(url);
  if (g_allowed_hosts.count(host)) {
    callback->Continue();
    return true;
  }
  EngineView* v = view;
  if (v && ev.tls_error) {
    char msg[64];
    snprintf(msg, sizeof msg, "certificate error %d", static_cast<int>(cert_error));
    ev.tls_error(ev.user, v, url.c_str(), host.c_str(), msg);
  }
  callback->Cancel();
  return true;
}

bool ViewClient::OnProcessMessageReceived(CefRefPtr<CefBrowser> b, CefRefPtr<CefFrame> f, CefProcessId source,
                                          CefRefPtr<CefProcessMessage> message) {
  return g_router_browser && g_router_browser->OnProcessMessageReceived(b, f, source, message);
}

bool effective_dark(CefRefPtr<CefBrowser> b) {
  if (b) {
    auto it = g_clients.find(b->GetIdentifier());
    if (it != g_clients.end() && it->second->dark_override >= 0) return it->second->dark_override == 1;
  }
  return g_dark;
}

void set_auto_dark(CefRefPtr<CefBrowser> b, bool on) {
  if (!b) return;
  auto it = g_clients.find(b->GetIdentifier());
  int want = on ? 1 : 0;
  if (it != g_clients.end()) {
    if (it->second->auto_dark == want) return; /* already so: no message */
    it->second->auto_dark = want;
  }
  CefRefPtr<CefDictionaryValue> params = CefDictionaryValue::Create();
  if (on) params->SetBool("enabled", true);  // no parameter removes the override
  b->GetHost()->ExecuteDevToolsMethod(0, "Emulation.setAutoDarkModeOverride", params);
}

void ViewClient::OnAfterCreated(CefRefPtr<CefBrowser> b) {
  browser = b;
  browser_id = b->GetIdentifier();
  g_clients[browser_id] = this;
  EngineView* v = view;
  apply_theme(b, v && v->pending_url.compare(0, 5, "vibe:") == 0); /* the page the view starts with; OnBeforeBrowse settles later ones */
  if (v && v->hidden) b->GetHost()->WasHidden(true);
  if (v && !std::isnan(v->pending_zoom)) {
    b->GetHost()->SetZoomLevel(std::log(v->pending_zoom) / std::log(kZoomStep));
    v->pending_zoom = NAN;
  }
  if (v && v->load_when_created) {
    v->load_when_created = false;
    CefRefPtr<CefFrame> f = b->GetMainFrame();
    if (f) f->LoadURL(CefString(v->pending_url));
  }
}

void ViewClient::OnBeforeClose(CefRefPtr<CefBrowser> b) {
  if (g_router_browser) g_router_browser->OnBeforeClose(b);
  cancel_evals(this, "the view closed");
  for (auto it = g_perms.begin(); it != g_perms.end();) {
    if (it->second.browser_id == browser_id) {
      if (it->second.media) it->second.media->Cancel();
      if (it->second.prompt) it->second.prompt->Continue(CEF_PERMISSION_RESULT_IGNORE);
      it = g_perms.erase(it);
    } else {
      ++it;
    }
  }
  g_clients.erase(browser_id);
  browser = nullptr;
}

void cancel_evals(ViewClient* c, const char* reason) {
  std::map<int64_t, PendingEval> pending;
  pending.swap(c->evals);
  for (auto& kv : pending)
    if (kv.second.done) kv.second.done(kv.second.user, nullptr, reason);
}

void ViewClient::OnPaint(CefRefPtr<CefBrowser>, PaintElementType type, const RectList& dirty_rects,
                         const void* buffer, int width, int height) {
  EngineView* v = view;
  if (type != PET_VIEW || !v || width <= 0 || height <= 0) return;
  const size_t stride = static_cast<size_t>(width) * 4;
  const unsigned char* src = static_cast<const unsigned char*>(buffer);
  if (v->frame_w != width || v->frame_h != height) {
    v->frame.resize(stride * static_cast<size_t>(height));
    memcpy(v->frame.data(), src, stride * static_cast<size_t>(height));
    v->frame_w = width;
    v->frame_h = height;
  } else {
    for (const CefRect& r : dirty_rects) {
      int x0 = std::max(0, r.x), y0 = std::max(0, r.y);
      int x1 = std::min(width, r.x + r.width), y1 = std::min(height, r.y + r.height);
      if (x1 <= x0 || y1 <= y0) continue;
      for (int y = y0; y < y1; y++) {
        size_t off = static_cast<size_t>(y) * stride + static_cast<size_t>(x0) * 4;
        memcpy(v->frame.data() + off, src + off, static_cast<size_t>(x1 - x0) * 4);
      }
    }
  }
  v->frame_scale = scale;
  gtk_widget_queue_draw(v->widget);
}

// Renderer-side and browser-side app ----------------------------------------

class VibeHandler;
class PageTask : public CefTask {
 public:
  PageTask(CefRefPtr<VibeHandler> h, std::string path, std::string query);
  void Execute() override;
  IMPLEMENT_REFCOUNTING(PageTask);

 private:
  CefRefPtr<VibeHandler> handler_;
  std::string path_, query_;
};

class VibeHandler : public CefResourceHandler {
 public:
  bool ProcessRequest(CefRefPtr<CefRequest> request, CefRefPtr<CefCallback> callback) override {
    std::string canon = canon_internal(request->GetURL().ToString());
    std::string path = canon.substr(5), query;  // "vibe:" is always the prefix here
    size_t q = path.find('?');
    if (q != std::string::npos) {
      query = path.substr(q + 1);
      path.erase(q);
    }
    while (!path.empty() && path[0] == '/') path.erase(0, 1);
    callback_ = callback;
    CefPostTask(TID_UI, new PageTask(this, path, query));
    return true;  // answered when the page provider has run
  }
  void GetResponseHeaders(CefRefPtr<CefResponse> response, int64_t& response_length,
                          CefString& redirectUrl) override {
    response->SetStatus(200);
    response->SetStatusText("OK");
    response->SetMimeType("text/html");
    response->SetHeaderByName("Content-Type", "text/html; charset=utf-8", true);
    response_length = static_cast<int64_t>(data_.size());
    redirectUrl.clear();
  }
  bool ReadResponse(void* data_out, int bytes_to_read, int& bytes_read, CefRefPtr<CefCallback>) override {
    if (pos_ >= data_.size()) {
      bytes_read = 0;
      return false;
    }
    size_t n = std::min(static_cast<size_t>(bytes_to_read), data_.size() - pos_);
    memcpy(data_out, data_.data() + pos_, n);
    pos_ += n;
    bytes_read = static_cast<int>(n);
    return true;
  }
  void Cancel() override {}

  std::string data_;
  CefRefPtr<CefCallback> callback_;
  IMPLEMENT_REFCOUNTING(VibeHandler);

 private:
  size_t pos_ = 0;
};

PageTask::PageTask(CefRefPtr<VibeHandler> h, std::string path, std::string query)
    : handler_(h), path_(std::move(path)), query_(std::move(query)) {}

void PageTask::Execute() {
  char* html = g_page_provider ? g_page_provider(g_page_user, path_.c_str(), query_.c_str()) : nullptr;
  handler_->data_ = html ? std::string(html) : std::string("<!doctype html><title>Not found</title>");
  g_free(html);
  handler_->callback_->Continue();
}

class VibeFactory : public CefSchemeHandlerFactory {
 public:
  CefRefPtr<CefResourceHandler> Create(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, const CefString&,
                                       CefRefPtr<CefRequest>) override {
    return new VibeHandler();
  }
  IMPLEMENT_REFCOUNTING(VibeFactory);
};

class App : public CefApp, public CefBrowserProcessHandler, public CefRenderProcessHandler {
 public:
  CefRefPtr<CefBrowserProcessHandler> GetBrowserProcessHandler() override { return this; }
  CefRefPtr<CefRenderProcessHandler> GetRenderProcessHandler() override { return this; }

  void OnBeforeCommandLineProcessing(const CefString&, CefRefPtr<CefCommandLine> command_line) override {
    // Without Wayland (X11 session or Xvfb) use the X11 backend and no GPU.
    if (!getenv("WAYLAND_DISPLAY")) {
      command_line->AppendSwitchWithValue("ozone-platform", "x11");
      command_line->AppendSwitch("disable-gpu");
    }
  }

  void OnRegisterCustomSchemes(CefRawPtr<CefSchemeRegistrar> registrar) override {
    registrar->AddCustomScheme("vibe", CEF_SCHEME_OPTION_STANDARD | CEF_SCHEME_OPTION_SECURE |
                                           CEF_SCHEME_OPTION_CORS_ENABLED | CEF_SCHEME_OPTION_FETCH_ENABLED);
  }

  void OnContextInitialized() override;
  void OnScheduleMessagePumpWork(int64_t delay_ms) override;

  // Renderer process
  void OnContextCreated(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame,
                        CefRefPtr<CefV8Context> context) override {
    if (!g_router_renderer) g_router_renderer = CefMessageRouterRendererSide::Create(CefMessageRouterConfig());
    g_router_renderer->OnContextCreated(browser, frame, context);
    context->Enter();
    CefRefPtr<CefV8Value> retval;
    CefRefPtr<CefV8Exception> exception;
    context->Eval(kCssQueryJs, CefString(), 1, retval, exception);
    context->Eval(kNotifyShimJs, CefString(), 1, retval, exception);
    context->Eval(kCrossOriginShimJs, CefString(), 1, retval, exception);
    context->Exit();
  }
  void OnContextReleased(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame,
                         CefRefPtr<CefV8Context> context) override {
    if (g_router_renderer) g_router_renderer->OnContextReleased(browser, frame, context);
  }
  bool OnProcessMessageReceived(CefRefPtr<CefBrowser> browser, CefRefPtr<CefFrame> frame,
                                CefProcessId source_process, CefRefPtr<CefProcessMessage> message) override {
    return g_router_renderer && g_router_renderer->OnProcessMessageReceived(browser, frame, source_process, message);
  }

  IMPLEMENT_REFCOUNTING(App);
};

// The message pump. CEF calls OnScheduleMessagePumpWork from any thread to say when CefDoMessageLoopWork must run next.
// One GLib timeout carries the earliest request; the loop work itself always runs on the GTK main thread. Before
// this, a 10 ms timer ran the loop 100 times a second even when nothing happened.
std::mutex g_pump_mu;
guint g_pump_src = 0;
gint64 g_pump_due = 0;  // monotonic microseconds

gboolean pump_run(gpointer) {
  {
    std::lock_guard<std::mutex> g(g_pump_mu);
    g_pump_src = 0;
  }
  if (g_initialized) CefDoMessageLoopWork();
  return G_SOURCE_REMOVE;
}

// A slow safety net: if some wake-up were ever missed, the loop still runs a few times a second.
gboolean pump_safety(gpointer) {
  if (g_initialized) CefDoMessageLoopWork();
  return G_SOURCE_CONTINUE;
}

void App::OnScheduleMessagePumpWork(int64_t delay_ms) {
  if (delay_ms < 0) delay_ms = 0;
  if (delay_ms > 1000) delay_ms = 1000;
  std::lock_guard<std::mutex> g(g_pump_mu);
  gint64 due = g_get_monotonic_time() + delay_ms * 1000;
  if (g_pump_src && g_pump_due <= due) return;  // an earlier wake-up is already waiting
  if (g_pump_src) g_source_remove(g_pump_src);
  g_pump_due = due;
  g_pump_src = g_timeout_add_full(G_PRIORITY_DEFAULT, static_cast<guint>(delay_ms), pump_run, nullptr, nullptr);
}

void App::OnContextInitialized() {
  g_context_ready = true;
  CefRegisterSchemeHandlerFactory("vibe", "", new VibeFactory());
  g_router_browser = CefMessageRouterBrowserSide::Create(CefMessageRouterConfig());
  g_router_browser->AddHandler(&g_query_handler, false);
  std::vector<EngineView*> pending;
  pending.swap(g_pending_views);
  for (EngineView* v : pending) {
    if (v->created || !v->client) continue;
    CefWindowInfo info;
    info.SetAsWindowless(0);
    CefBrowserSettings bs;
    bs.background_color = CefColorSetARGB(255, 255, 255, 255);  // opaque white page background, as in a normal browser
    CefBrowserHost::CreateBrowser(info, v->client, CefString(v->pending_url), bs, nullptr, v->ctx);
    v->created = true;
  }
}

CefRefPtr<CefRequestContext> private_context() {
  if (!g_private_ctx) {
    CefRequestContextSettings settings;  // empty cache path: in memory only
    g_private_ctx = CefRequestContext::CreateContext(settings, nullptr);
    // Scheme handlers registered globally do not reach other request contexts: register the internal pages here too.
    g_private_ctx->RegisterSchemeHandlerFactory("vibe", "", new VibeFactory());
  }
  return g_private_ctx;
}

// Input ----------------------------------------------------------------------

uint32_t cef_modifiers(guint s) {
  uint32_t m = 0;
  if (s & GDK_SHIFT_MASK) m |= EVENTFLAG_SHIFT_DOWN;
  if (s & GDK_LOCK_MASK) m |= EVENTFLAG_CAPS_LOCK_ON;
  if (s & GDK_CONTROL_MASK) m |= EVENTFLAG_CONTROL_DOWN;
  if (s & GDK_ALT_MASK) m |= EVENTFLAG_ALT_DOWN;
  if (s & GDK_BUTTON1_MASK) m |= EVENTFLAG_LEFT_MOUSE_BUTTON;
  if (s & GDK_BUTTON2_MASK) m |= EVENTFLAG_MIDDLE_MOUSE_BUTTON;
  if (s & GDK_BUTTON3_MASK) m |= EVENTFLAG_RIGHT_MOUSE_BUTTON;
  return m;
}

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

CefRefPtr<CefBrowserHost> view_host(EngineView* v) {
  if (!v || !v->client || !v->client->browser) return nullptr;
  return v->client->browser->GetHost();
}

void send_mouse_button(EngineView* v, guint gdk_button, bool up, int count, double x, double y, guint state) {
  CefRefPtr<CefBrowserHost> host = view_host(v);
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
  CefRefPtr<CefBrowserHost> host = view_host(v);
  if (!host) return;
  CefMouseEvent me;
  me.x = static_cast<int>(x);
  me.y = static_cast<int>(y);
  me.modifiers = cef_modifiers(state);
  v->pointer_x = x;
  v->pointer_y = y;
  host->SendMouseMoveEvent(me, leave);
}

void send_key(EngineView* v, guint keyval, guint keycode, guint state, bool down) {
  CefRefPtr<CefBrowserHost> host = view_host(v);
  if (!host) return;
  int vk = vk_for_keyval(keyval);
  guint32 uc = gdk_keyval_to_unicode(keyval);
  if (!vk && uc && uc < 0x7f) vk = static_cast<int>(uc);
  CefKeyEvent e;
  e.size = sizeof(e);
  e.windows_key_code = vk;
  e.native_key_code = static_cast<int>(keycode);
  e.modifiers = cef_modifiers(state);
  e.is_system_key = false;
  e.focus_on_editable_field = false;
  e.type = down ? KEYEVENT_RAWKEYDOWN : KEYEVENT_KEYUP;
  host->SendKeyEvent(e);
  if (!down) return;
  // Text: a CHAR event, unless a Ctrl or Alt chord (those are shortcuts, not text).
  bool chord = (state & (GDK_CONTROL_MASK | GDK_ALT_MASK)) != 0;
  if (uc && !chord && (uc >= 0x20 || uc == 0x09 || uc == 0x0D || uc == 0x08) && uc != 0x7f && uc < 0xFFFF) {
    e.type = KEYEVENT_CHAR;
    e.windows_key_code = static_cast<int>(uc);
    e.character = static_cast<char16_t>(uc);
    e.unmodified_character = static_cast<char16_t>(uc);
    host->SendKeyEvent(e);
  }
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
  CefRefPtr<CefBrowserHost> host = view_host(v);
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
const char* kCopyScript =
    "(function(){var a=document.activeElement;"
    "if(a&&(a.tagName==='INPUT'||a.tagName==='TEXTAREA')){if(a.type==='password')return '';"
    "return a.value.substring(a.selectionStart,a.selectionEnd);}return String(window.getSelection());})()";
const char* kCutScript =
    "(function(){var a=document.activeElement;"
    "if(a&&(a.tagName==='INPUT'||a.tagName==='TEXTAREA')){a.setRangeText('',a.selectionStart,a.selectionEnd,'end');"
    "a.dispatchEvent(new Event('input',{bubbles:true}));return 1;}document.execCommand('delete');return 1;})()";

void on_copy_done(void* user, const char* result, const char* error) {
  GdkClipboard* cb = static_cast<GdkClipboard*>(user);
  if (!error && result && *result) gdk_clipboard_set_text(cb, result);
  g_object_unref(cb);
}

void on_ignore_done(void*, const char*, const char*) {}

// Copies the selection of the view to GTK's clipboard, and removes it too when cut.
void clipboard_copy(EngineView* v, bool cut) {
  if (!v || !v->widget) return;
  GdkClipboard* cb = gtk_widget_get_clipboard(v->widget);
  g_object_ref(cb);
  engine_view_eval(v, kCopyScript, on_copy_done, cb);
  if (cut) engine_view_eval(v, kCutScript, on_ignore_done, nullptr); // runs after the copy: the page keeps the order
}

void on_paste_read(GObject* source, GAsyncResult* res, gpointer user) {
  EngineView* v = static_cast<EngineView*>(user);
  GError* err = nullptr;
  char* text = gdk_clipboard_read_text_finish(GDK_CLIPBOARD(source), res, &err);
  if (err) {
    g_error_free(err);
    return;
  }
  if (!text) return;
  std::string script =
      "(function(t){var a=document.activeElement;"
      "if(a&&(a.tagName==='INPUT'||a.tagName==='TEXTAREA')){var s=a.selectionStart,e=a.selectionEnd;"
      "a.setRangeText(t,s,e,'end');a.dispatchEvent(new Event('input',{bubbles:true}));return 1;}"
      "if(a&&a.isContentEditable){document.execCommand('insertText',false,t);return 1;}return 0;})(" +
      js_literal(text) + ")";
  g_free(text);
  engine_view_eval(v, script.c_str(), on_ignore_done, nullptr);
}

void clipboard_paste(EngineView* v) {
  if (!v || !v->widget) return;
  gdk_clipboard_read_text_async(gtk_widget_get_clipboard(v->widget), nullptr, on_paste_read, v);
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
  send_key(v, keyval, keycode, state, true);
  return TRUE;  // the page gets every other key while the view has focus
}

void on_key_released(GtkEventControllerKey*, guint keyval, guint keycode, GdkModifierType state, gpointer user) {
  send_key(static_cast<EngineView*>(user), keyval, keycode, state, false);
}

void on_focus_enter(GtkEventControllerFocus*, gpointer user) {
  EngineView* v = static_cast<EngineView*>(user);
  CefRefPtr<CefBrowserHost> host = view_host(v);
  if (host) host->SetFocus(true);
  if (v->im) gtk_im_context_focus_in(v->im);
}

void on_focus_leave(GtkEventControllerFocus*, gpointer user) {
  EngineView* v = static_cast<EngineView*>(user);
  CefRefPtr<CefBrowserHost> host = view_host(v);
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
  CefRefPtr<CefBrowserHost> host = view_host(v);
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
  CefRefPtr<CefBrowserHost> host = view_host(static_cast<EngineView*>(user));
  if (host) host->ImeCancelComposition();
}

// The input method finished a character or word: it goes to the page as typed text.
void on_im_commit(GtkIMContext*, const char* text, gpointer user) {
  CefRefPtr<CefBrowserHost> host = view_host(static_cast<EngineView*>(user));
  if (host && text && *text) host->ImeCommitText(CefString(text), CefRange(UINT32_MAX, UINT32_MAX), 0);
}

void draw_cb(GtkDrawingArea*, cairo_t* cr, int w, int h, gpointer user) {
  EngineView* v = static_cast<EngineView*>(user);
  if (v->client && w > 0 && h > 0) {
    int s = gtk_widget_get_scale_factor(v->widget);
    ViewClient* c = v->client.get();
    if (w != c->view_w || h != c->view_h || s != c->scale) {
      c->view_w = w;
      c->view_h = h;
      c->scale = s;
      if (c->browser) {
        CefRefPtr<CefBrowserHost> host = c->browser->GetHost();
        host->NotifyScreenInfoChanged();
        host->WasResized();
      }
    }
  }
  if (v->frame_w == 0 || v->frame.empty()) return;
  cairo_surface_t* s = cairo_image_surface_create_for_data(v->frame.data(), CAIRO_FORMAT_ARGB32, v->frame_w, v->frame_h,
                                                           v->frame_w * 4);
  cairo_surface_set_device_scale(s, v->frame_scale, v->frame_scale);
  cairo_set_source_surface(cr, s, 0, 0);
  cairo_paint(cr);
  cairo_surface_destroy(s);
}

GtkWidget* make_widget(EngineView* v) {
  GtkWidget* area = gtk_drawing_area_new();
  g_object_ref_sink(area);
  gtk_widget_set_focusable(area, TRUE);
  gtk_widget_set_hexpand(area, TRUE);
  gtk_widget_set_vexpand(area, TRUE);
  gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(area), draw_cb, v, nullptr);

  GtkGesture* click = gtk_gesture_click_new();
  gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), 0);
  g_signal_connect(click, "pressed", G_CALLBACK(on_press), v);
  g_signal_connect(click, "released", G_CALLBACK(on_release), v);
  gtk_widget_add_controller(area, GTK_EVENT_CONTROLLER(click));
  v->controllers[0] = GTK_EVENT_CONTROLLER(click);

  GtkEventController* motion = gtk_event_controller_motion_new();
  g_signal_connect(motion, "enter", G_CALLBACK(on_enter), v);
  g_signal_connect(motion, "motion", G_CALLBACK(on_motion), v);
  g_signal_connect(motion, "leave", G_CALLBACK(on_leave), v);
  gtk_widget_add_controller(area, motion);
  v->controllers[1] = motion;

  GtkEventController* scroll = gtk_event_controller_scroll_new(
      static_cast<GtkEventControllerScrollFlags>(GTK_EVENT_CONTROLLER_SCROLL_VERTICAL |
                                                 GTK_EVENT_CONTROLLER_SCROLL_HORIZONTAL));
  g_signal_connect(scroll, "scroll", G_CALLBACK(on_scroll), v);
  gtk_widget_add_controller(area, scroll);
  v->controllers[2] = scroll;

  // The input method sees the keys first: what it composes comes back as preedit and commit, the rest as key presses.
  v->im = gtk_im_multicontext_new();
  gtk_im_context_set_client_widget(v->im, area);
  g_signal_connect(v->im, "commit", G_CALLBACK(on_im_commit), v);
  g_signal_connect(v->im, "preedit-changed", G_CALLBACK(on_im_preedit_changed), v);
  g_signal_connect(v->im, "preedit-end", G_CALLBACK(on_im_preedit_end), v);

  GtkEventController* key = gtk_event_controller_key_new();
  gtk_event_controller_key_set_im_context(GTK_EVENT_CONTROLLER_KEY(key), v->im);
  g_signal_connect(key, "key-pressed", G_CALLBACK(on_key_pressed), v);
  g_signal_connect(key, "key-released", G_CALLBACK(on_key_released), v);
  gtk_widget_add_controller(area, key);
  v->controllers[3] = key;

  GtkEventController* focus = gtk_event_controller_focus_new();
  g_signal_connect(focus, "enter", G_CALLBACK(on_focus_enter), v);
  g_signal_connect(focus, "leave", G_CALLBACK(on_focus_leave), v);
  gtk_widget_add_controller(area, focus);
  v->controllers[4] = focus;
  return area;
}

void create_browser(EngineView* v) {
  CefWindowInfo info;
  info.SetAsWindowless(0);
  CefBrowserSettings bs;
  bs.background_color = CefColorSetARGB(255, 255, 255, 255);
  CefBrowserHost::CreateBrowser(info, v->client, CefString(v->pending_url), bs, nullptr, v->ctx);
  v->created = true;
}

void remove_pending(EngineView* v) {
  for (auto it = g_pending_views.begin(); it != g_pending_views.end(); ++it) {
    if (*it == v) {
      g_pending_views.erase(it);
      return;
    }
  }
}

double zoom_clamp(double z) { return z < kZoomMin ? kZoomMin : (z > kZoomMax ? kZoomMax : z); }

}  // namespace

// ---- public API (engine.h) ----------------------------------------------------

extern "C" {

// Runs the CEF subprocess (renderer, GPU, ...) when this binary was started as one. Returns the exit code
// for a subprocess (>= 0), or -1 in the browser process. The helper executable's main() calls this first.
int engine_subprocess_run(int argc, char **argv) {
  CefMainArgs args(argc, argv);
  CefRefPtr<CefApp> app(new App());
  return CefExecuteProcess(args, app, nullptr);
}

// The profile folder of this process. CEF keeps one profile per folder: a second app that opens "cef-cache" while
// another running app holds it (its SingletonLock symlink names that app's pid) gets "cef-cache-<pid>" instead,
// so it runs the browser with a profile of its own.
static std::string cef_cache_name(const std::string &data_dir) {
  char target[512];
  ssize_t n = readlink(join_path(data_dir, "cef-cache/SingletonLock").c_str(), target, sizeof target - 1);
  if (n > 0) {
    target[n] = 0;  // "host-pid"
    const char *dash = strrchr(target, '-');
    pid_t owner = dash ? (pid_t)atoi(dash + 1) : 0;
    if (owner > 0 && owner != getpid() && kill(owner, 0) == 0) return "cef-cache-" + std::to_string(getpid());
  }
  return "cef-cache";
}

int engine_init(const char *runtime_dir, const char *data_dir) {
  if (g_initialized) return 0;
  if (!runtime_dir || !data_dir) return 1;
  g_data_dir = data_dir;
  g_mkdir_with_parents(data_dir, 0700);
  std::string rt = runtime_dir;

  CefSettings settings;
  settings.no_sandbox = kNoSandbox;
  settings.windowless_rendering_enabled = true;
  settings.multi_threaded_message_loop = false;
  settings.external_message_pump = true; // CEF tells us when to run its loop (App::OnScheduleMessagePumpWork)
  settings.log_severity = LOGSEVERITY_WARNING;
  CefString(&settings.log_file) = join_path(g_data_dir, "cef.log");
  CefString(&settings.browser_subprocess_path) = join_path(rt, "vibe-browser-helper");
  CefString(&settings.resources_dir_path) = rt;
  CefString(&settings.locales_dir_path) = join_path(rt, "locales");
  CefString(&settings.root_cache_path) = join_path(g_data_dir, cef_cache_name(g_data_dir));

  static char arg0[] = "vibe-browser";
  static char *argv[] = {arg0, nullptr};
  CefMainArgs args(1, argv);
  g_app = new App();
  if (!CefInitialize(args, settings, g_app, nullptr)) {
    g_app = nullptr;
    return 1;
  }
  g_initialized = true;
  g_timeout_add(250, pump_safety, nullptr);
  CefDoMessageLoopWork();  // CEF starts its first work from here
  return 0;
}

void engine_pump(void) {
  if (g_initialized) CefDoMessageLoopWork();
}

void engine_shutdown(void) {
  if (!g_initialized) return;
  // CEF needs every browser closed before CefShutdown.
  std::vector<ViewClient *> clients;
  for (auto &kv : g_clients) clients.push_back(kv.second);
  for (ViewClient *c : clients)
    if (c->browser) c->browser->GetHost()->CloseBrowser(true);
  for (int i = 0; i < 5000 && !g_clients.empty(); i++) {
    CefDoMessageLoopWork();
    usleep(1000);
  }
  for (auto &kv : g_perms) {
    if (kv.second.media) kv.second.media->Cancel();
    if (kv.second.prompt) kv.second.prompt->Continue(CEF_PERMISSION_RESULT_IGNORE);
  }
  g_perms.clear();
  g_downloads.clear();
  g_pending_views.clear();
  g_private_ctx = nullptr;
  g_router_browser = nullptr;
  g_router_renderer = nullptr;
  CefShutdown();
  g_app = nullptr;
  g_initialized = false;
  g_context_ready = false;
}

void engine_set_dark(gboolean dark) {
  if (g_dark == (dark != FALSE)) return;
  g_dark = dark != FALSE;
  for (auto &kv : g_clients) {
    ViewClient *c = kv.second;
    if (!c->browser) continue;
    // the address is empty until the first page commits: the page the view was asked to load says what it is
    const std::string &page = c->view ? (c->view->uri.empty() ? c->view->pending_url : c->view->uri) : c->view_url_none;
    apply_theme(c->browser, page.compare(0, 5, "vibe:") == 0);
  }
}

void engine_view_set_dark(EngineView *v, int mode) {
  if (!v || !v->client) return;
  v->client->dark_override = mode < 0 ? -1 : (mode ? 1 : 0);
  if (!v->client->browser) return;
  const std::string &page = v->uri.empty() ? v->pending_url : v->uri;
  apply_theme(v->client->browser, page.compare(0, 5, "vibe:") == 0);
}

int engine_view_dark(EngineView *v) {
  if (v && v->client && v->client->dark_override >= 0) return v->client->dark_override;
  return g_dark ? 1 : 0;
}

void engine_set_nav_filter(EngineNavFilter fn, void *user) {
  g_nav_filter = fn;
  g_nav_user = user;
}

void engine_set_page_provider(EnginePageProvider fn, void *user) {
  g_page_provider = fn;
  g_page_user = user;
}

void engine_set_block_filter(EngineBlockFilter fn, void *user) {
  g_block_filter = fn;
  g_block_user = user;
}

void engine_set_download_dir(const char *dir) { g_download_dir = dir ? dir : ""; }

void engine_download_cancel(guint64 id) {
  auto it = g_downloads.find(id);
  if (it != g_downloads.end() && it->second.cb) it->second.cb->Cancel();
}

void engine_permission_answer(guint64 request_id, gboolean allow) {
  auto it = g_perms.find(request_id);
  if (it == g_perms.end()) return;
  PendingPerm p = it->second;
  g_perms.erase(it);
  if (p.media) {
    if (allow) p.media->Continue(p.media_bits);
    else p.media->Cancel();
  }
  if (p.prompt) p.prompt->Continue(allow ? CEF_PERMISSION_RESULT_ACCEPT : CEF_PERMISSION_RESULT_DENY);
}

void engine_allow_certificate(const char *host) {
  if (host && *host) g_allowed_hosts.insert(host);
}

EngineView *engine_view_new(const EngineEvents *events, gboolean priv, const char *url) {
  if (!g_initialized) return nullptr;
  EngineEvents ev = events ? *events : EngineEvents{};
  EngineView *v = new EngineView();
  v->priv = priv;
  v->pending_url = url && *url ? url : "about:blank";
  v->client = new ViewClient(v, ev);
  v->widget = make_widget(v);
  if (priv) {
    v->ctx = private_context();
    g_private_count++;
  }
  if (g_context_ready) {
    create_browser(v);
  } else {
    g_pending_views.push_back(v);
  }
  return v;
}

GtkWidget *engine_view_widget(EngineView *v) { return v ? v->widget : nullptr; }

void engine_view_destroy(EngineView *v) {
  if (!v) return;
  remove_pending(v);
  ViewClient *c = v->client.get();
  if (c) {
    cancel_evals(c, "the view closed");
    c->view = nullptr;
    if (c->browser) {
      c->browser->GetHost()->CloseBrowser(true);
      c->browser = nullptr;
    }
  }
  GtkWidget *w = v->widget;
  if (w) {
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(w), nullptr, nullptr, nullptr);
    for (GtkEventController *ctl : v->controllers)
      if (ctl) gtk_widget_remove_controller(w, ctl);
    if (v->im) {
      g_object_unref(v->im);
      v->im = nullptr;
    }
    if (gtk_widget_get_parent(w)) gtk_widget_unparent(w);
    g_object_unref(w);
  }
  if (v->priv) {
    if (--g_private_count <= 0) {
      g_private_count = 0;
      g_private_ctx = nullptr;  // the context goes once its last browser is closed
    }
  }
  v->ctx = nullptr;
  v->client = nullptr;
  delete v;
}

void engine_view_load(EngineView *v, const char *url) {
  if (!v || !url) return;
  v->pending_url = url;
  if (v->client && !v->client->browser) {
    v->load_when_created = true;  // the browser is created asynchronously; OnAfterCreated loads the URL
    return;
  }
  if (!v->client || !v->client->browser) return;
  CefRefPtr<CefFrame> f = v->client->browser->GetMainFrame();
  if (f) f->LoadURL(CefString(url));
}

void engine_view_back(EngineView *v) {
  if (v && v->client && v->client->browser) v->client->browser->GoBack();
}

void engine_view_forward(EngineView *v) {
  if (v && v->client && v->client->browser) v->client->browser->GoForward();
}

void engine_view_reload(EngineView *v) {
  if (v && v->client && v->client->browser) v->client->browser->Reload();
}

void engine_view_stop(EngineView *v) {
  if (v && v->client && v->client->browser) v->client->browser->StopLoad();
}

gboolean engine_view_can_back(EngineView *v) {
  return v && v->client && v->client->browser && v->client->browser->CanGoBack();
}

gboolean engine_view_can_forward(EngineView *v) {
  return v && v->client && v->client->browser && v->client->browser->CanGoForward();
}

const char *engine_view_uri(EngineView *v) { return v ? v->uri.c_str() : ""; }

const char *engine_view_title(EngineView *v) { return v ? v->title.c_str() : ""; }

gboolean engine_view_loading(EngineView *v) { return v && v->loading; }

double engine_view_zoom(EngineView *v) {
  if (!v) return 1.0;
  CefRefPtr<CefBrowserHost> host = view_host(v);
  if (!host) return std::isnan(v->pending_zoom) ? 1.0 : v->pending_zoom;
  return std::pow(kZoomStep, host->GetZoomLevel());
}

void engine_view_set_zoom(EngineView *v, double level) {
  if (!v) return;
  double z = zoom_clamp(level);
  CefRefPtr<CefBrowserHost> host = view_host(v);
  if (host) host->SetZoomLevel(std::log(z) / std::log(kZoomStep));
  else v->pending_zoom = z;
}

void engine_view_find(EngineView *v, const char *text, gboolean forward) {
  if (!v || !v->client) return;
  std::string t = text ? text : "";
  CefRefPtr<CefBrowserHost> host = view_host(v);
  if (t.empty()) {
    v->find_text.clear();
    if (host) host->StopFinding(true);
    return;
  }
  bool next = t == v->find_text;
  v->find_text = t;
  if (host) host->Find(CefString(t), forward, false, next);
}

void engine_view_find_stop(EngineView *v) {
  if (!v) return;
  v->find_text.clear();
  CefRefPtr<CefBrowserHost> host = view_host(v);
  if (host) host->StopFinding(true);
}

void engine_view_set_js(EngineView *v, gboolean enabled) {
  if (v && v->client) v->client->js_enabled.store(enabled != FALSE, std::memory_order_relaxed);
}

void engine_view_set_css(EngineView *v, const char *css) {
  if (!v || !v->client) return;
  v->client->css = css ? css : "";
  if (!v->client->browser) return;
  CefRefPtr<CefFrame> f = v->client->browser->GetMainFrame();
  if (f) f->ExecuteJavaScript(CefString(css_inject_js(v->client->css)), CefString("vibe://css"), 0);
}

void engine_view_eval(EngineView *v, const char *script,
                      void (*done)(void *user, const char *result, const char *error), void *user) {
  ViewClient *c = v ? v->client.get() : nullptr;
  if (!c || !c->browser || !c->browser->GetMainFrame()) {
    if (done) done(user, nullptr, "the page is not ready");
    return;
  }
  int64_t id = c->next_eval++;
  c->evals[id] = PendingEval{done, user};
  c->browser->GetMainFrame()->ExecuteJavaScript(CefString(eval_wrapper(id, script ? script : "")),
                                                CefString("vibe://eval"), 0);
}

void engine_fetch(const char *url, void (*done)(void *, const char *, gsize), void *user) {
  CefRefPtr<CefRequest> req = CefRequest::Create();
  req->SetURL(url);
  req->SetMethod("GET");
  CefRefPtr<PlainFetch> fetch(new PlainFetch(done, user));
  fetch->request_ = CefURLRequest::Create(req, fetch, CefRequestContext::GetGlobalContext());
}

void engine_view_screenshot(EngineView *v, const char *png_path, void (*done)(void *user, gboolean ok), void *user) {
  gboolean ok = FALSE;
  if (v && png_path && v->frame_w > 0 && v->frame_h > 0) {
    cairo_surface_t *s = cairo_image_surface_create_for_data(v->frame.data(), CAIRO_FORMAT_ARGB32, v->frame_w,
                                                             v->frame_h, v->frame_w * 4);
    ok = cairo_surface_write_to_png(s, png_path) == CAIRO_STATUS_SUCCESS;
    cairo_surface_destroy(s);
  }
  if (done) done(user, ok);
}

void engine_view_set_hidden(EngineView *v, gboolean hidden) {
  if (!v || v->hidden == (hidden != FALSE)) return;
  v->hidden = hidden != FALSE;
  if (v->client && v->client->browser) v->client->browser->GetHost()->WasHidden(v->hidden);
}

void engine_view_focus(EngineView *v) {
  if (v && v->widget) gtk_widget_grab_focus(v->widget);
}

void engine_dialog_answer(guint64 request_id, gboolean ok, const char *text) {
  auto it = g_dialogs.find(request_id);
  if (it == g_dialogs.end() || !it->second.js) return;
  CefRefPtr<CefJSDialogCallback> cb = it->second.js;
  g_dialogs.erase(it);
  cb->Continue(ok, CefString(text ? text : ""));
}

void engine_file_answer(guint64 request_id, const char *const *paths) {
  auto it = g_dialogs.find(request_id);
  if (it == g_dialogs.end() || !it->second.file) return;
  CefRefPtr<CefFileDialogCallback> cb = it->second.file;
  g_dialogs.erase(it);
  std::vector<CefString> list;
  for (; paths && *paths; paths++) list.push_back(CefString(*paths));
  if (list.empty()) cb->Cancel();
  else cb->Continue(list);
}

void engine_view_edit(EngineView *v, EngineEdit cmd) {
  if (cmd == ENGINE_EDIT_CUT || cmd == ENGINE_EDIT_COPY) return clipboard_copy(v, cmd == ENGINE_EDIT_CUT);
  if (cmd == ENGINE_EDIT_PASTE) return clipboard_paste(v);
  if (!v || !v->client || !v->client->browser) return;
  CefRefPtr<CefFrame> f = v->client->browser->GetFocusedFrame();
  if (!f) f = v->client->browser->GetMainFrame();
  if (f && cmd == ENGINE_EDIT_SELECT_ALL) f->SelectAll();
}

namespace {
class PdfDone : public CefPdfPrintCallback {
 public:
  PdfDone(void (*done)(void*, gboolean), void* user) : done_(done), user_(user) {}
  void OnPdfPrintFinished(const CefString&, bool ok) override {
    if (done_) done_(user_, ok);
  }
  IMPLEMENT_REFCOUNTING(PdfDone);

 private:
  void (*done_)(void*, gboolean);
  void* user_;
};
}  // namespace

void engine_view_print_pdf(EngineView *v, const char *pdf_path, void (*done)(void *user, gboolean ok), void *user) {
  if (!v || !v->client || !v->client->browser || !pdf_path) {
    if (done) done(user, FALSE);
    return;
  }
  CefPdfPrintSettings settings;
  settings.print_background = true;
  v->client->browser->GetHost()->PrintToPDF(CefString(pdf_path), settings, new PdfDone(done, user));
}

void engine_view_devtools(EngineView *v, double x, double y) {
  if (!v || !v->client || !v->client->browser) return;
  CefWindowInfo info;
  CefString(&info.window_name).FromASCII("DevTools");
  info.bounds = CefRect(100, 100, 1100, 700);
  CefBrowserSettings settings;
  v->client->browser->GetHost()->ShowDevTools(info, nullptr, settings,
                                              CefPoint(static_cast<int>(x), static_cast<int>(y)));
}

void engine_view_download(EngineView *v, const char *url) {
  if (!v || !url || !*url || !v->client || !v->client->browser) return;
  v->client->browser->GetHost()->StartDownload(CefString(url));
}

void engine_view_click(EngineView *v, double x, double y, int button) {
  if (!v || !v->client || !v->client->browser) return;
  CefRefPtr<CefBrowserHost> host = v->client->browser->GetHost();
  CefMouseEvent me;
  me.x = static_cast<int>(x);
  me.y = static_cast<int>(y);
  me.modifiers = 0;
  cef_mouse_button_type_t type = button == 3 ? MBT_RIGHT : button == 2 ? MBT_MIDDLE : MBT_LEFT;
  host->SendMouseMoveEvent(me, false);
  host->SendMouseClickEvent(me, type, false, 1);
  host->SendMouseClickEvent(me, type, true, 1);
}

void engine_view_exit_fullscreen(EngineView *v) {
  if (v && v->client && v->client->browser && v->fullscreen) v->client->browser->GetHost()->ExitFullscreen(true);
}

}  // extern "C"
