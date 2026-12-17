#pragma once

#include <string>

namespace lfs_android {

// Installs async-signal-safe handlers for fatal native signals (SIGSEGV,
// SIGABRT, SIGBUS, SIGFPE, SIGILL) plus a std::terminate hook. Each fatal
// event is persisted to <dir>/crash_native_<timestamp>.txt (backtrace,
// /proc/self/maps) before the default handler is chained so the platform
// tombstone is still produced. Safe to call more than once.
void install_crash_handler(const std::string& dir);

} // namespace lfs_android
