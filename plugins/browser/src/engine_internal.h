#ifndef VB_ENGINE_INTERNAL_H
#define VB_ENGINE_INTERNAL_H

/* The engine's own sources share these: the view structures, and the input, clipboard and IME functions that
 * work on a view. The vibe_engine namespace and the functions in it have hidden visibility: none is exported. */
#define VB_HIDDEN __attribute__((visibility("hidden")))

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

#include "engine_shims.h"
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
#include "engine_shims.h"
#include <set>

namespace vibe_engine {

class ViewClient;

struct PendingEval {
  void (*done)(void*, const char*, const char*);
  void* user;
};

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

struct PendingDialog {
  CefRefPtr<CefJSDialogCallback> js;
  CefRefPtr<CefFileDialogCallback> file;
};

}  // namespace vibe_engine

using namespace vibe_engine;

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

namespace vibe_engine {

// The engine's own functions and variables the view classes use (defined in engine_cef.cc).
VB_HIDDEN extern std::map<guint64, PendingDialog> g_dialogs;
VB_HIDDEN extern guint64 g_next_dialog;
VB_HIDDEN extern guint64 g_next_media_perm;
VB_HIDDEN guint64 next_media_perm();
VB_HIDDEN void perms_add(guint64 id, PendingPerm p);
VB_HIDDEN std::string uri_encode(const std::string& s);
VB_HIDDEN std::string canon_internal(const std::string& url);
VB_HIDDEN bool map_permission(uint32_t bits, EnginePermission* out);
VB_HIDDEN size_t meta_insert_point(const char* s, size_t n);
VB_HIDDEN const char* cursor_name(cef_cursor_type_t t);
VB_HIDDEN void start_favicon(ViewClient* c, const std::string& url);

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
    const size_t meta_len = strlen(kNoScriptMeta);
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
    ViewClient(EngineView* v, const EngineEvents& events);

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
  int64_t next_eval = 1;  CefRefPtr<CefLifeSpanHandler> GetLifeSpanHandler();  CefRefPtr<CefLoadHandler> GetLoadHandler();  CefRefPtr<CefDisplayHandler> GetDisplayHandler();  CefRefPtr<CefRequestHandler> GetRequestHandler();  CefRefPtr<CefRenderHandler> GetRenderHandler();  CefRefPtr<CefFindHandler> GetFindHandler();  CefRefPtr<CefPermissionHandler> GetPermissionHandler();  CefRefPtr<CefDownloadHandler> GetDownloadHandler();  CefRefPtr<CefContextMenuHandler> GetContextMenuHandler();  CefRefPtr<CefJSDialogHandler> GetJSDialogHandler();  CefRefPtr<CefDialogHandler> GetDialogHandler();

  bool OnProcessMessageReceived(CefRefPtr<CefBrowser> b, CefRefPtr<CefFrame> f, CefProcessId source,
                                CefRefPtr<CefProcessMessage> message) override;

  // Life span
  void OnAfterCreated(CefRefPtr<CefBrowser> b) override;
  void OnBeforeClose(CefRefPtr<CefBrowser> b) override;  bool OnBeforePopup(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, int, const CefString& target_url,
                     const CefString&, cef_window_open_disposition_t, bool user_gesture, const CefPopupFeatures&,
                     CefWindowInfo&, CefRefPtr<CefClient>&, CefBrowserSettings&,
                     CefRefPtr<CefDictionaryValue>&, bool*);  void OnLoadingStateChange(CefRefPtr<CefBrowser>, bool is_loading, bool, bool);  void OnLoadingProgressChange(CefRefPtr<CefBrowser>, double progress);  void OnAddressChange(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame> frame, const CefString& url);  void OnTitleChange(CefRefPtr<CefBrowser>, const CefString& title);  void OnFaviconURLChange(CefRefPtr<CefBrowser>, const std::vector<CefString>& icon_urls);  void OnStatusMessage(CefRefPtr<CefBrowser>, const CefString& value);

  // Requests
  bool OnBeforeBrowse(CefRefPtr<CefBrowser> b, CefRefPtr<CefFrame> frame, CefRefPtr<CefRequest> request,
                      bool user_gesture, bool) override;
  bool OnCertificateError(CefRefPtr<CefBrowser>, cef_errorcode_t cert_error, const CefString& request_url,
                          CefRefPtr<CefSSLInfo>, CefRefPtr<CefCallback> callback) override;  CefRefPtr<CefResourceRequestHandler> GetResourceRequestHandler(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>,
                                                                 CefRefPtr<CefRequest>, bool, bool, const CefString&,
                                                                 bool&);

  // IO thread: the block filter answers at once.
  ReturnValue OnBeforeResourceLoad(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, CefRefPtr<CefRequest> request,
                                   CefRefPtr<CefCallback> callback) override;  CefRefPtr<CefResponseFilter> GetResourceResponseFilter(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>,
                                                         CefRefPtr<CefRequest> request,
                                                         CefRefPtr<CefResponse> response);  void GetViewRect(CefRefPtr<CefBrowser>, CefRect& rect);  bool GetScreenPoint(CefRefPtr<CefBrowser>, int view_x, int view_y, int& screen_x, int& screen_y);  bool GetScreenInfo(CefRefPtr<CefBrowser>, CefScreenInfo& info);
  void OnPaint(CefRefPtr<CefBrowser>, PaintElementType type, const RectList& dirty_rects, const void* buffer,
               int width, int height) override;  bool OnCursorChange(CefRefPtr<CefBrowser>, CefCursorHandle, cef_cursor_type_t type, const CefCursorInfo&);  bool OnTooltip(CefRefPtr<CefBrowser>, CefString& text);  void OnFullscreenModeChange(CefRefPtr<CefBrowser>, bool fullscreen);  void OnLoadError(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame> frame, ErrorCode code, const CefString& text,
                   const CefString& failed_url);  void OnRenderProcessTerminated(CefRefPtr<CefBrowser> b, TerminationStatus, int, const CefString&);  bool OnJSDialog(CefRefPtr<CefBrowser>, const CefString& origin_url, JSDialogType type, const CefString& message,
                  const CefString& default_prompt, CefRefPtr<CefJSDialogCallback> callback,
                  bool& suppress_message);  bool OnBeforeUnloadDialog(CefRefPtr<CefBrowser>, const CefString& message, bool,
                            CefRefPtr<CefJSDialogCallback> callback);  void OnResetDialogState(CefRefPtr<CefBrowser>);  bool OnFileDialog(CefRefPtr<CefBrowser>, FileDialogMode mode, const CefString& title, const CefString& default_path,
                    const std::vector<CefString>& filters, const std::vector<CefString>& extensions,
                    const std::vector<CefString>&, CefRefPtr<CefFileDialogCallback> callback);  bool RunContextMenu(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, CefRefPtr<CefContextMenuParams> params,
                      CefRefPtr<CefMenuModel>, CefRefPtr<CefRunContextMenuCallback> callback);  void OnFindResult(CefRefPtr<CefBrowser>, int, int count, const CefRect&, int active, bool final_update);  bool OnRequestMediaAccessPermission(CefRefPtr<CefBrowser> b, CefRefPtr<CefFrame>, const CefString& origin,
                                      uint32_t requested, CefRefPtr<CefMediaAccessCallback> callback);  bool OnShowPermissionPrompt(CefRefPtr<CefBrowser> b, uint64_t prompt_id, const CefString& origin,
                              uint32_t requested, CefRefPtr<CefPermissionPromptCallback> callback);
  void OnDismissPermissionPrompt(CefRefPtr<CefBrowser>, uint64_t prompt_id,
                                 cef_permission_request_result_t) override;  bool CanDownload(CefRefPtr<CefBrowser>, const CefString&, const CefString&);
  bool OnBeforeDownload(CefRefPtr<CefBrowser>, CefRefPtr<CefDownloadItem> item, const CefString& suggested_name,
                        CefRefPtr<CefBeforeDownloadCallback> callback) override;
  void OnDownloadUpdated(CefRefPtr<CefBrowser>, CefRefPtr<CefDownloadItem> item,
                         CefRefPtr<CefDownloadItemCallback>) override;

  IMPLEMENT_REFCOUNTING(ViewClient);

};

extern std::set<EngineView*> g_live_views;

VB_HIDDEN uint32_t cef_modifiers(guint s);
VB_HIDDEN int vk_for_keyval(guint k);
VB_HIDDEN void send_mouse_button(EngineView* v, guint gdk_button, bool up, int count, double x, double y, guint state);
VB_HIDDEN void send_mouse_move(EngineView* v, double x, double y, guint state, bool leave);
VB_HIDDEN void send_key(EngineView* v, guint keyval, guint keycode, guint state, bool down);
VB_HIDDEN void on_press(GtkGestureClick* g, gint n, gdouble x, gdouble y, gpointer user);
VB_HIDDEN void on_release(GtkGestureClick* g, gint n, gdouble x, gdouble y, gpointer user);
VB_HIDDEN void on_motion(GtkEventControllerMotion* c, gdouble x, gdouble y, gpointer user);
VB_HIDDEN void on_enter(GtkEventControllerMotion* c, gdouble x, gdouble y, gpointer user);
VB_HIDDEN void on_leave(GtkEventControllerMotion* c, gpointer user);
VB_HIDDEN gboolean on_scroll(GtkEventControllerScroll*, gdouble dx, gdouble dy, gpointer user);
VB_HIDDEN std::string js_literal(const char* s);
VB_HIDDEN void on_copy_done(void* user, const char* result, const char* error);
VB_HIDDEN void clipboard_copy(EngineView* v, bool cut);
VB_HIDDEN void on_paste_read(GObject* source, GAsyncResult* res, gpointer user);
VB_HIDDEN void clipboard_paste(EngineView* v);
VB_HIDDEN gboolean on_key_pressed(GtkEventControllerKey*, guint keyval, guint keycode, GdkModifierType state, gpointer user);
VB_HIDDEN void on_key_released(GtkEventControllerKey*, guint keyval, guint keycode, GdkModifierType state, gpointer user);
VB_HIDDEN void on_focus_enter(GtkEventControllerFocus*, gpointer user);
VB_HIDDEN void on_focus_leave(GtkEventControllerFocus*, gpointer user);
VB_HIDDEN uint32_t utf16_units(const char* s, const char* end);
VB_HIDDEN void on_im_preedit_changed(GtkIMContext* im, gpointer user);
VB_HIDDEN void on_im_preedit_end(GtkIMContext*, gpointer user);
VB_HIDDEN void on_im_commit(GtkIMContext*, const char* text, gpointer user);
VB_HIDDEN void track_keys(GtkWidget* area);
VB_HIDDEN CefRefPtr<CefBrowserHost> engine_view_host(EngineView* v);

}  // namespace vibe_engine

#endif  // VB_ENGINE_INTERNAL_H
