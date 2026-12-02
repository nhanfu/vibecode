#ifndef VIBE_TRAY_H
#define VIBE_TRAY_H

/* Puts VIBE CODE in the system tray (StatusNotifierItem: the Ubuntu AppIndicator extension shows it). Its menu has
 * "New VIBE CODE", which starts another window of the app. Call once, when the app starts. */
void tray_start(void);

#endif
