/* A stand-in for the Windows SDK's EventToken.h (WinRT), which WebView2.h includes. MinGW does not ship it. The
 * definition is the SDK's: an event registration token is one 64-bit value. */
#ifndef VIBE_COMPAT_EVENTTOKEN_H
#define VIBE_COMPAT_EVENTTOKEN_H

typedef struct EventRegistrationToken {
    __int64 value;
} EventRegistrationToken;

#endif
