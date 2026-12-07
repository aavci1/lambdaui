#pragma once

#include <Lambda/Debug/DebugFlags.hpp>

#include <chrono>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

namespace lambdaui::detail {

inline bool resizeTraceEnabled() {
  static bool const enabled = debug::envNonZero(std::getenv("LAMBDA_RESIZE_TRACE"));
  return enabled;
}

inline std::uint64_t resizeTraceTimestampNanoseconds() {
  auto const now = std::chrono::steady_clock::now().time_since_epoch();
  return static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(now).count());
}

inline bool resizeTraceMirrorStderr() {
  static bool const mirror = [] {
    char const* value = std::getenv("LAMBDA_RESIZE_TRACE_STDERR");
    return !value || debug::envNonZero(value);
  }();
  return mirror;
}

inline bool resizeTraceMetadataEnabled() {
  return resizeTraceEnabled();
}

inline FILE* resizeTraceLogFile() {
  struct LogHandle {
    FILE* fp = nullptr;
    LogHandle() {
      char const* path = std::getenv("LAMBDA_RESIZE_TRACE_LOG");
      if (!path || !*path) {
        path = "/tmp/lambda-resize-trace.log";
      }
      fp = std::fopen(path, "a");
    }
    ~LogHandle() {
      if (fp) {
        std::fclose(fp);
      }
    }
  };
  static LogHandle handle{};
  return handle.fp;
}

inline void resizeTrace(char const* prefix, char const* format, ...) {
  if (!resizeTraceEnabled()) return;
  if (!prefix || !*prefix) prefix = "resize";
  std::uint64_t const now = resizeTraceTimestampNanoseconds();

  auto write = [&](FILE* file, va_list args) {
    std::fprintf(file, "resize-trace: %.3fms %s: ", static_cast<double>(now) / 1'000'000.0, prefix);
    std::vfprintf(file, format, args);
    std::fflush(file);
  };

  va_list args;
  va_start(args, format);
  if (resizeTraceMirrorStderr()) {
    va_list stderrArgs;
    va_copy(stderrArgs, args);
    write(stderr, stderrArgs);
    va_end(stderrArgs);
  }
  if (FILE* file = resizeTraceLogFile()) {
    write(file, args);
  }
  va_end(args);
}

} // namespace lambdaui::detail

#define LAMBDA_RESIZE_TRACE(...)                   \
  do {                                             \
    if (::lambdaui::detail::resizeTraceEnabled()) { \
      ::lambdaui::detail::resizeTrace(__VA_ARGS__); \
    }                                              \
  } while (false)
