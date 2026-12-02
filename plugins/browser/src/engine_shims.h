#ifndef VB_ENGINE_SHIMS_H
#define VB_ENGINE_SHIMS_H

#include <cstdint>
#include <string>

// The page scripts the engine injects (defined in engine_shims.cc).
extern const char kNotifyShimJs[] __attribute__((visibility("hidden")));
extern const char kCrossOriginShimJs[] __attribute__((visibility("hidden")));
extern const char kNoScriptMeta[] __attribute__((visibility("hidden")));

// Helpers that build the injected scripts, and the host of an address.
__attribute__((visibility("hidden"))) std::string url_host(const std::string& url);
__attribute__((visibility("hidden"))) std::string js_string(const std::string& s);
__attribute__((visibility("hidden"))) std::string eval_wrapper(int64_t id, const std::string& src);
__attribute__((visibility("hidden"))) std::string eval_inline_wrapper(int64_t id, const std::string& expr);
__attribute__((visibility("hidden"))) std::string css_inject_js(const std::string& css);

#endif  // VB_ENGINE_SHIMS_H
