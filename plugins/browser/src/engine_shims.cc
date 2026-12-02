/* The scripts the engine injects into pages, and the helpers that build them (see engine_shims.h). */
#include "engine_shims.h"

#include <cstdio>
#include <cstring>
#include <string>

#include "include/cef_parser.h"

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

// The same answer protocol as eval_wrapper, but the expression is put in the page as it is, not handed to eval: a page
// whose Content-Security-Policy forbids eval would refuse that. For the engine's own scripts (copy, cut, paste, Space).
std::string eval_inline_wrapper(int64_t id, const std::string& expr) {
  return "(function(){var id=" + std::to_string(id) + ";var p;"
         "try{p=Promise.resolve(" + expr + ");}catch(e){p=Promise.reject(e);}"
         "function send(tag,s){window.cefQuery({request:'vibe-eval '+tag+' '+id+' '+s,persistent:false,"
         "onSuccess:function(){},onFailure:function(){}});}"
         "p.then(function(v){var s;try{s=v===undefined?'':(typeof v==='string'?v:"
         "(typeof v==='object'&&v!==null?JSON.stringify(v):String(v)));}catch(e){s=String(v);}send('ok',s);},"
         "function(e){send('err',String(e));});})();";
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

