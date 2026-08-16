#pragma once

#include <boost/json.hpp>
#include <string_view>

namespace pmdata {

enum class LogLevel : int { kTrace = 0, kDebug = 1, kInfo = 2, kWarn = 3, kError = 4, kOff = 5 };

struct LogOptions {
  LogLevel level = LogLevel::kInfo;
  bool json = false;   // one JSON object per line, for machine consumption
  bool colour = true;  // ignored when json is set
};

void log_init(const LogOptions& options);
LogLevel log_level();

// Structured event log. `event` is a stable snake_case identifier
// ("market_discovered", "websocket_reconnected", "sequence_gap"); `fields`
// carries the payload. Logging goes to stderr so stdout stays clean for
// machine-readable command output.
void log_event(LogLevel level, std::string_view event, boost::json::object fields = {});

inline void log_trace(std::string_view e, boost::json::object f = {}) { log_event(LogLevel::kTrace, e, std::move(f)); }
inline void log_debug(std::string_view e, boost::json::object f = {}) { log_event(LogLevel::kDebug, e, std::move(f)); }
inline void log_info(std::string_view e, boost::json::object f = {}) { log_event(LogLevel::kInfo, e, std::move(f)); }
inline void log_warn(std::string_view e, boost::json::object f = {}) { log_event(LogLevel::kWarn, e, std::move(f)); }
inline void log_error(std::string_view e, boost::json::object f = {}) { log_event(LogLevel::kError, e, std::move(f)); }

}  // namespace pmdata
