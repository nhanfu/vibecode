/*
 * Request blocking for the Browser plugin, from the converted filter lists (adblock plugin's filters/NAME.json, WebKit
 * content-rule format, see plugins/adblock/tools/filtergen.zig). The blocker reads the rules once and answers each request quickly.
 * Called from the GTK main thread only.
 */
#ifndef VIBE_BLOCKER_H
#define VIBE_BLOCKER_H

#include <glib.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Kinds of request, matching the resource-type names of the rules. */
typedef enum {
  BLK_OTHER = 0,
  BLK_DOCUMENT,
  BLK_SCRIPT,
  BLK_IMAGE,
  BLK_STYLESHEET,
  BLK_FONT,
  BLK_MEDIA,
  BLK_XHR,
  BLK_SUBDOCUMENT
} BlockerKind;

/* Loads the lists named in dir/lists.txt (each name is dir/NAME.json). Returns the number of rules, or -1. */
int blocker_load(const char *dir);

/* TRUE when the request must be blocked. page_host is the host of the top page ("" when unknown). */
gboolean blocker_match(const char *url, const char *page_host, BlockerKind kind);

/* Exceptions are part of the rules (ignore-previous-rules); nothing else is needed from the caller. */

#ifdef __cplusplus
}
#endif

#endif
