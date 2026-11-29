/*
 * CEF subprocess entry point. The browser process starts this executable for its renderer, GPU, utility and
 * zygote processes. It must be a real file in the same folder as libcef.so and icudtl.dat (build.sh puts it in
 * bin/). It is linked with engine_cef.cc, because the subprocesses need the same CefApp.
 */
#include "engine.h"

int main(int argc, char *argv[]) {
  return engine_subprocess_run(argc, argv);
}
