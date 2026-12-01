/* The methods of ViewClient, the browser view's handler for CEF (declared in engine_internal.h). */
#include "engine_internal.h"

namespace vibe_engine {

ViewClient::ViewClient(EngineView* v, const EngineEvents& events) : view(v), ev(events)
{}

CefRefPtr<CefLifeSpanHandler> ViewClient::GetLifeSpanHandler()
{ return this; }

CefRefPtr<CefLoadHandler> ViewClient::GetLoadHandler()
{ return this; }

CefRefPtr<CefDisplayHandler> ViewClient::GetDisplayHandler()
{ return this; }

CefRefPtr<CefRequestHandler> ViewClient::GetRequestHandler()
{ return this; }

CefRefPtr<CefRenderHandler> ViewClient::GetRenderHandler()
{ return this; }

CefRefPtr<CefFindHandler> ViewClient::GetFindHandler()
{ return this; }

CefRefPtr<CefPermissionHandler> ViewClient::GetPermissionHandler()
{ return this; }

CefRefPtr<CefDownloadHandler> ViewClient::GetDownloadHandler()
{ return this; }

CefRefPtr<CefContextMenuHandler> ViewClient::GetContextMenuHandler()
{ return this; }

CefRefPtr<CefJSDialogHandler> ViewClient::GetJSDialogHandler()
{ return this; }

CefRefPtr<CefDialogHandler> ViewClient::GetDialogHandler()
{ return this; }

bool ViewClient::OnBeforePopup(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, int, const CefString& target_url, const CefString&, cef_window_open_disposition_t, bool user_gesture, const CefPopupFeatures&, CefWindowInfo&, CefRefPtr<CefClient>&, CefBrowserSettings&, CefRefPtr<CefDictionaryValue>&, bool*)
{
    EngineView* v = view;
    std::string url = target_url.ToString();
    if (v && ev.new_view_request && !url.empty()) ev.new_view_request(ev.user, v, url.c_str(), user_gesture);
    return true;  // cancelled: the UI opens a tab for the URL
  }

void ViewClient::OnLoadingStateChange(CefRefPtr<CefBrowser>, bool is_loading, bool, bool)
{
    EngineView* v = view;
    if (!v) return;
    v->loading = is_loading;
    if (ev.load_changed) ev.load_changed(ev.user, v, is_loading, is_loading ? 0.0 : 1.0);
  }

void ViewClient::OnLoadingProgressChange(CefRefPtr<CefBrowser>, double progress)
{
    EngineView* v = view;
    if (v && v->loading && ev.load_changed) ev.load_changed(ev.user, v, TRUE, progress);
  }

void ViewClient::OnAddressChange(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame> frame, const CefString& url)
{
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

void ViewClient::OnTitleChange(CefRefPtr<CefBrowser>, const CefString& title)
{
    EngineView* v = view;
    if (!v) return;
    v->title = title.ToString();
    if (ev.title_changed) ev.title_changed(ev.user, v, v->title.c_str());
  }

void ViewClient::OnFaviconURLChange(CefRefPtr<CefBrowser>, const std::vector<CefString>& icon_urls)
{
    EngineView* v = view;
    if (!v) return;
    if (icon_urls.empty()) {
      if (ev.favicon) ev.favicon(ev.user, v, nullptr);
      return;
    }
    start_favicon(this, icon_urls[0].ToString());
  }

void ViewClient::OnStatusMessage(CefRefPtr<CefBrowser>, const CefString& value)
{
    EngineView* v = view;
    if (!v || !ev.link_hover) return;
    std::string s = value.ToString();
    // The status bubble shows the URL of a hovered link; other status text has spaces.
    if (s.find("://") == std::string::npos || s.find(' ') != std::string::npos) s.clear();
    if (s == v->last_hover) return;
    v->last_hover = s;
    ev.link_hover(ev.user, v, s.empty() ? nullptr : s.c_str());
  }

CefRefPtr<CefResourceRequestHandler> ViewClient::GetResourceRequestHandler(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, CefRefPtr<CefRequest>, bool, bool, const CefString&, bool&)
{
    return this;
  }

CefRefPtr<CefResponseFilter> ViewClient::GetResourceResponseFilter(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, CefRefPtr<CefRequest> request, CefRefPtr<CefResponse> response)
{
    if (js_enabled.load(std::memory_order_relaxed)) return nullptr;
    cef_resource_type_t t = request->GetResourceType();
    if (t != RT_MAIN_FRAME && t != RT_SUB_FRAME) return nullptr;
    if (response->GetMimeType().ToString() != "text/html") return nullptr;
    return new NoScriptFilter();
  }

void ViewClient::GetViewRect(CefRefPtr<CefBrowser>, CefRect& rect)
{ rect = CefRect(0, 0, view_w, view_h); }

bool ViewClient::GetScreenPoint(CefRefPtr<CefBrowser>, int view_x, int view_y, int& screen_x, int& screen_y)
{
    screen_x = view_x;
    screen_y = view_y;
    return true;
  }

bool ViewClient::GetScreenInfo(CefRefPtr<CefBrowser>, CefScreenInfo& info)
{
    info.device_scale_factor = static_cast<float>(scale);
    info.depth = 24;
    info.depth_per_component = 8;
    info.is_monochrome = false;
    info.rect = CefRect(0, 0, view_w, view_h);
    info.available_rect = info.rect;
    return true;
  }

bool ViewClient::OnCursorChange(CefRefPtr<CefBrowser>, CefCursorHandle, cef_cursor_type_t type, const CefCursorInfo&)
{
    EngineView* v = view;
    if (!v || !v->widget) return true;
    if (v->cursor_type == static_cast<int>(type)) return true;
    v->cursor_type = static_cast<int>(type);
    gtk_widget_set_cursor_from_name(v->widget, cursor_name(type));
    return true;
  }

bool ViewClient::OnTooltip(CefRefPtr<CefBrowser>, CefString& text)
{
    EngineView* v = view;
    if (!v || !v->widget) return true;
    std::string t = text.ToString();
    gtk_widget_set_tooltip_text(v->widget, t.empty() ? nullptr : t.c_str());
    if (!t.empty()) gtk_widget_trigger_tooltip_query(v->widget);
    return true;
  }

void ViewClient::OnFullscreenModeChange(CefRefPtr<CefBrowser>, bool fullscreen)
{
    EngineView* v = view;
    if (!v) return;
    v->fullscreen = fullscreen;
    if (ev.fullscreen_changed) ev.fullscreen_changed(ev.user, v, fullscreen);
  }

void ViewClient::OnLoadError(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame> frame, ErrorCode code, const CefString& text, const CefString& failed_url)
{
    if (!frame->IsMain() || code == ERR_ABORTED) return;
    std::string url = failed_url.ToString();
    if (url.compare(0, 5, "vibe:") == 0) return;
    frame->LoadURL(CefString("vibe:error?code=" + std::to_string(static_cast<int>(code)) +
                             "&text=" + uri_encode(text.ToString()) + "&url=" + uri_encode(url)));
  }

void ViewClient::OnRenderProcessTerminated(CefRefPtr<CefBrowser> b, TerminationStatus, int, const CefString&)
{
    EngineView* v = view;
    if (!v) return;
    CefRefPtr<CefFrame> f = b->GetMainFrame();
    if (f) f->LoadURL(CefString("vibe:error?kind=crash&url=" + uri_encode(v->uri)));
  }

bool ViewClient::OnJSDialog(CefRefPtr<CefBrowser>, const CefString& origin_url, JSDialogType type, const CefString& message, const CefString& default_prompt, CefRefPtr<CefJSDialogCallback> callback, bool& suppress_message)
{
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

bool ViewClient::OnBeforeUnloadDialog(CefRefPtr<CefBrowser>, const CefString& message, bool, CefRefPtr<CefJSDialogCallback> callback)
{
    EngineView* v = view;
    if (!v || !ev.js_dialog) return false;
    guint64 id = g_next_dialog++;
    g_dialogs[id] = PendingDialog{callback, nullptr};
    std::string m = message.ToString();
    ev.js_dialog(ev.user, v, ENGINE_DIALOG_UNLOAD, "", m.c_str(), "", id);
    return true;
  }

void ViewClient::OnResetDialogState(CefRefPtr<CefBrowser>)
{}

bool ViewClient::OnFileDialog(CefRefPtr<CefBrowser>, FileDialogMode mode, const CefString& title, const CefString& default_path, const std::vector<CefString>& filters, const std::vector<CefString>& extensions, const std::vector<CefString>&, CefRefPtr<CefFileDialogCallback> callback)
{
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

bool ViewClient::RunContextMenu(CefRefPtr<CefBrowser>, CefRefPtr<CefFrame>, CefRefPtr<CefContextMenuParams> params, CefRefPtr<CefMenuModel>, CefRefPtr<CefRunContextMenuCallback> callback)
{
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

void ViewClient::OnFindResult(CefRefPtr<CefBrowser>, int, int count, const CefRect&, int active, bool final_update)
{
    EngineView* v = view;
    if (!v || !final_update || !ev.find_result) return;
    ev.find_result(ev.user, v, count > 0 ? count : -1, active);
  }

bool ViewClient::OnRequestMediaAccessPermission(CefRefPtr<CefBrowser> b, CefRefPtr<CefFrame>, const CefString& origin, uint32_t requested, CefRefPtr<CefMediaAccessCallback> callback)
{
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

bool ViewClient::OnShowPermissionPrompt(CefRefPtr<CefBrowser> b, uint64_t prompt_id, const CefString& origin, uint32_t requested, CefRefPtr<CefPermissionPromptCallback> callback)
{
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

bool ViewClient::CanDownload(CefRefPtr<CefBrowser>, const CefString&, const CefString&)
{ return true; }

}  // namespace vibe_engine
