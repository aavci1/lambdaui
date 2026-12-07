#pragma once

#include <cstdlib>
#include <cstring>

namespace lambdaui::debug {

inline bool envNonZero(char const* value) {
  return value && value[0] != '\0' && std::strcmp(value, "0") != 0 &&
         std::strcmp(value, "false") != 0 && std::strcmp(value, "FALSE") != 0 &&
         std::strcmp(value, "off") != 0 && std::strcmp(value, "OFF") != 0 &&
         std::strcmp(value, "no") != 0 && std::strcmp(value, "NO") != 0;
}

inline bool envTruthy(char const* value) {
  return envNonZero(value);
}

inline bool inputEnabled() {
  static bool const cached = envTruthy(std::getenv("LAMBDA_DEBUG_INPUT"));
  return cached;
}

inline bool inputVerbose() {
  static bool const cached = envTruthy(std::getenv("LAMBDA_DEBUG_INPUT_VERBOSE"));
  return cached;
}

inline bool layoutEnabled() {
  static bool const cached = envTruthy(std::getenv("LAMBDA_DEBUG_LAYOUT"));
  return cached;
}

inline bool perfEnabled() {
  static bool const cached = envTruthy(std::getenv("LAMBDA_DEBUG_PERF"));
  return cached;
}

inline int perfLevel() {
  static int const cached = []() -> int {
    char const* value = std::getenv("LAMBDA_DEBUG_PERF");
    if (!envTruthy(value)) {
      return 0;
    }
    if (std::strcmp(value, "2") == 0 || std::strcmp(value, "verbose") == 0) {
      return 2;
    }
    if (std::strcmp(value, "anomaly") == 0 || std::strcmp(value, "quiet") == 0) {
      return -1;
    }
    return 1;
  }();
  return cached;
}

inline bool perfVerbose() {
  return perfLevel() >= 2;
}

inline bool perfAnomalyOnly() {
  return perfLevel() < 0;
}

} // namespace lambdaui::debug
