# WebView2 SDK (vendored)

- Package: Microsoft.Web.WebView2 **1.0.4191.47** (NuGet), stable.
- `include/WebView2.h`, `include/WebView2EnvironmentOptions.h`: the C API headers.
- `WebView2Loader.dll`: the loader; `native/ui/win/win_webview.c` loads it at run time from the app's folder.
  `zig build win-ui` copies it next to `vibe-ui.exe`.
- `LICENSE.txt`, `NOTICE.txt`: from the package, as Microsoft ships them.

The Edge WebView2 Runtime must be on the machine (it ships with Windows 10 and 11 and with Edge).

To update: download the package from NuGet, replace the files above, and record the version here.

`compat/EventToken.h` is not from the package: it is a stand-in for the Windows SDK's `EventToken.h` (WinRT), which
`WebView2.h` includes and MinGW does not ship. Its one definition is the SDK's (`EventRegistrationToken`, a 64-bit
value). It is found first by the include path in `build.zig`.
